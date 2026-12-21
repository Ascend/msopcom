/* Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved. */
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <gtest/gtest.h>
#define private public
#include "utils/InjectLogger.h"
#undef private
#include "mockcpp/mockcpp.hpp"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "runtime/inject_helpers/ThreadContext.h"
#include "runtime/inject_helpers/KernelContext.h"
#include "runtime/inject_helpers/RegisterContext.h"
#include "runtime/inject_helpers/LaunchContext.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/ConfigManager.h"
#include "runtime/inject_helpers/InteractHelper.h"
#include "runtime/RuntimeOrigin.h"
#include "core/HijackedLayerManager.h"
#define private public
#include "runtime/inject_helpers/LaunchInitFinalize.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/DevMemManager.h"
#undef private
#include "runtime/inject_helpers/InstrReport.h"

namespace {
int copyNumber;
int failCopy;
bool failMemset;
int frees;
int32_t activeDeviceId = 640;
aclError Copy(void *dst, size_t capacity, const void *src, size_t size, aclrtMemcpyKind) {
    if (++copyNumber == failCopy || size > capacity) {
        return ACL_ERROR_INTERNAL_ERROR;
    }
    std::memcpy(dst, src, size);
    return ACL_SUCCESS;
}
aclError Fill(void *dst, size_t capacity, int32_t value, size_t size) {
    if (failMemset || size > capacity) {
        return ACL_ERROR_INTERNAL_ERROR;
    }
    std::memset(dst, value, size);
    return ACL_SUCCESS;
}
aclError Allocate(void **ptr, size_t size, aclrtMemMallocPolicy) {
    *ptr = std::malloc(size);
    return *ptr ? ACL_SUCCESS : ACL_ERROR_BAD_ALLOC;
}
aclError Release(void *ptr) {
    ++frees;
    std::free(ptr);
    return ACL_SUCCESS;
}
aclError Device(int32_t *id) {
    *id = activeDeviceId;
    return ACL_SUCCESS;
}
}

class PeerOnlineLaunch : public testing::Test {
protected:
    SanitizerLaunchInit launch;
    void SetUp() override {
        copyNumber = 0;
        failCopy = -1;
        failMemset = false;
        frees = 0;
        activeDeviceId = 640;
        MOCKER(aclrtGetDeviceImplOrigin).stubs().will(invoke(Device));
        ThreadContext::Instance().SetDeviceId(640);
        MemoryManage::Instance().Reset();
        KernelContext::Instance().GetOpMemInfo() = {};
        MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(Copy));
        MOCKER(aclrtMemsetImplOrigin).stubs().will(invoke(Fill));
        MOCKER(aclrtMallocImplOrigin).stubs().will(invoke(Allocate));
        MOCKER(aclrtFreeImplOrigin).stubs().will(invoke(Release));
        DevMemManager::Instance().Free();
        frees = 0;
        DevMemManager::Instance().SetSkipKernelFlag(false);
        DevMemManager::Instance().SetMemoryInitFlag(false);
    }
    void TearDown() override {
        activeDeviceId = 640;
        DevMemManager::Instance().Free();
        MemoryManage::Instance().Reset();
        GlobalMockObject::verify();
    }
    void Prepare(uint32_t locals, uint32_t peers, uint32_t blocks) {
        launch.hostMemoryNum_ = locals;
        for (uint32_t i = 0; i < locals; ++i) {
            MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x1000 + i * 128, MemInfoSrc::ACL, 64);
        }
        for (uint32_t i = 0; i < peers; ++i) {
            launch.peerMemories_.push_back({0x8000 + i * 128, 64, 3, static_cast<int32_t>(641 + i % 2)});
        }
        auto &head = launch.globalHead_;
        head.supportSimt = true;
        head.checkParms.checkBlockId = CHECK_ALL_BLOCK;
        head.checkParms.cacheSize = 4;
        head.kernelInfo.totalBlockDim = blocks;
        head.kernelInfo.totalCacheSize = blocks * 4;
        const uint64_t raw = sizeof(RecordBlockHead) + locals * sizeof(HostMemoryInfo) + peers * sizeof(PeerMemoryInfo);
        head.offsetInfo.blockHeadSize = (raw + 63) / 64 * 64;
        head.offsetInfo.simtErrorInfo.offset = head.offsetInfo.blockHeadSize;
        head.offsetInfo.simtErrorInfo.size = 64;
    }
};

// 测试场景：CU-10，同一进程在两个逻辑设备上保存寄存器快照
// 测试预期：不同设备使用独立快照，同一设备的后续更新复用本设备快照
TEST_F(PeerOnlineLaunch, CU_10_register_snapshots_are_isolated_by_device)
{
    const std::string previousSoc640 = DeviceContext::Instance(640).GetSocVersion();
    const std::string previousSoc641 = DeviceContext::Instance(641).GetSocVersion();
    DeviceContext::Instance(640).SetSocVersion("UnknownSoc");
    DeviceContext::Instance(641).SetSocVersion("UnknownSoc");
    SanitizerLaunchInit init;
    activeDeviceId = 640;
    ASSERT_TRUE(init.AssignGlobalHead());
    RecordGlobalHead previous640 = init.globalHead_;
    activeDeviceId = 641;
    ASSERT_TRUE(init.AssignGlobalHead());
    RecordGlobalHead previous641 = init.globalHead_;

    RecordGlobalHead heads[2]{};
    SanitizerLaunchFinalize finalize;
    finalize.globalHead_ = &heads[0];

    activeDeviceId = 640;
    heads[0].registers[0].fmatrix = 640;
    ASSERT_TRUE(finalize.RegistersD2H());
    activeDeviceId = 641;
    heads[1].registers[0].fmatrix = 641;
    finalize.globalHead_ = &heads[1];
    ASSERT_TRUE(finalize.RegistersD2H());

    activeDeviceId = 640;
    ASSERT_TRUE(init.AssignGlobalHead());
    EXPECT_EQ(init.globalHead_.registers[0].fmatrix, 640U);
    activeDeviceId = 641;
    ASSERT_TRUE(init.AssignGlobalHead());
    EXPECT_EQ(init.globalHead_.registers[0].fmatrix, 641U);

    finalize.globalHead_ = &previous640;
    activeDeviceId = 640;
    ASSERT_TRUE(finalize.RegistersD2H());
    finalize.globalHead_ = &previous641;
    activeDeviceId = 641;
    ASSERT_TRUE(finalize.RegistersD2H());
    DeviceContext::Instance(640).SetSocVersion(previousSoc640);
    DeviceContext::Instance(641).SetSocVersion(previousSoc641);
}

TEST_F(PeerOnlineLaunch, RealHostWriterKeepsAllBlocksRangesAndPointersInsideTheirBlock) {
    for (uint32_t locals : {0U, 1U, 3U}) {
        for (uint32_t peers : {0U, 1U, 17U}) {
            SCOPED_TRACE(std::to_string(locals) + "/" + std::to_string(peers));
            MemoryManage::Instance().Reset();
            launch = SanitizerLaunchInit{};
            Prepare(locals, peers, 3);
            const size_t stride = launch.globalHead_.offsetInfo.blockHeadSize + 4 * MB_TO_BYTES;
            const size_t size = sizeof(RecordGlobalHead) + 3 * stride;
            std::vector<uint8_t> bytes(size + 64, 0xa5);
            ASSERT_TRUE(launch.BlockHeadsH2D(bytes.data()));
            for (size_t block = 0; block < 3; ++block) {
                auto *base = bytes.data() + sizeof(RecordGlobalHead) + block * stride;
                auto *head = reinterpret_cast<RecordBlockHead *>(base);
                EXPECT_EQ(head->hostMemoryNum, locals);
                EXPECT_EQ(head->peerMemoryNum, peers);
                EXPECT_EQ(head->hostMemoryInfoPtr, locals ? reinterpret_cast<HostMemoryInfo *>(head + 1) : nullptr);
                EXPECT_EQ(head->peerMemoryInfoPtr,
                    peers ? reinterpret_cast<PeerMemoryInfo *>(
                                base + sizeof(RecordBlockHead) + locals * sizeof(HostMemoryInfo))
                          : nullptr);
                for (uint32_t i = 0; i < peers; ++i) {
                    EXPECT_EQ(head->peerMemoryInfoPtr[i].addr, launch.peerMemories_[i].addr);
                    EXPECT_EQ(head->peerMemoryInfoPtr[i].deviceId, launch.peerMemories_[i].deviceId);
                    EXPECT_EQ(head->peerMemoryInfoPtr[i].permission, launch.peerMemories_[i].permission);
                }
                EXPECT_EQ(base[stride - 1], 0xa5); // 没有覆盖下一个 block 的缓存边界。
            }
            EXPECT_TRUE(std::all_of(bytes.begin() + size, bytes.end(), [](uint8_t b) { return b == 0xa5; }));
        }
    }
}

TEST_F(PeerOnlineLaunch, EachH2dFailureAndSimtMemsetFailurePropagatesAndReleasesAllocation) {
    Prepare(1, 1, 2);
    MOCKER(&SanitizerLaunchInit::AssignGlobalHead).stubs().will(returnValue(true));
    // global、block0、本地0、远端0、block1、本地1、远端1。
    for (int failure = 1; failure <= 7; ++failure) {
        SCOPED_TRACE(failure);
        copyNumber = 0;
        failCopy = failure;
        const int before = frees;
        EXPECT_EQ(launch.Process(), nullptr);
        EXPECT_EQ(frees, before + 1);
        EXPECT_EQ(DevMemManager::Instance().memPtr_, nullptr);
        EXPECT_FALSE(DevMemManager::Instance().IsMemoryInit());
    }
    failCopy = -1;
    failMemset = true;
    EXPECT_EQ(launch.Process(), nullptr);
    EXPECT_EQ(DevMemManager::Instance().memPtr_, nullptr);
    failMemset = false;
    EXPECT_NE(launch.Process(), nullptr); // 失败后可重新初始化，不保留半份快照。
    EXPECT_TRUE(DevMemManager::Instance().IsMemoryInit());
}

TEST_F(PeerOnlineLaunch, AllocationFailureDoesNotCopyOrMarkInitialized) {
    Prepare(1, 1, 1);
    MOCKER(&SanitizerLaunchInit::AssignGlobalHead).stubs().will(returnValue(true));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(returnValue(ACL_ERROR_BAD_ALLOC));
    EXPECT_EQ(launch.Process(), nullptr);
    EXPECT_EQ(copyNumber, 0);
    EXPECT_FALSE(DevMemManager::Instance().IsMemoryInit());
}

TEST_F(PeerOnlineLaunch, InitRefreshesAuthorizedSnapshotWithoutChangingCurrentDevice) {
    auto &state = PeerAccessState::Instance();
    auto &memory = MemoryManage::Instance(641);
    state.Apply(640, -1, PeerAccessOp::RESET);
    memory.Reset();
    MOCKER(&SanitizerLaunchInit::InitKernelType).stubs();
    memory.CacheMemory<MemoryOpType::MALLOC>(0x8000, MemInfoSrc::ACL, 128);
    launch.Init(3);
    EXPECT_TRUE(launch.peerMemories_.empty());
    state.Apply(640, 641, PeerAccessOp::ENABLE);
    launch.Init(3);
    ASSERT_EQ(launch.peerMemories_.size(), 1);
    const auto first = launch.peerMemories_;
    memory.CacheMemory<MemoryOpType::FREE>(0x8000, MemInfoSrc::ACL);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x8000, MemInfoSrc::ACL, 32);
    launch.Init(3);
    ASSERT_EQ(launch.peerMemories_.size(), 1);
    EXPECT_EQ(launch.peerMemories_[0].size, 32);
    EXPECT_EQ(first[0].size, 128);
    state.Apply(640, 641, PeerAccessOp::DISABLE);
    launch.Init(3);
    EXPECT_TRUE(launch.peerMemories_.empty());
    EXPECT_EQ(ThreadContext::Instance().GetDeviceId(), 640);
    memory.Reset();
    state.Apply(640, -1, PeerAccessOp::RESET);
}

TEST_F(PeerOnlineLaunch, UnrepresentableHeaderSizeMustBeRejectedBeforeAllocation) {
    // 只设置数量，不创建几十 GB 的 vector，也不申请设备内存。
    MOCKER(GetDeviceTypeBySocVersion).stubs().will(returnValue(DeviceType::ASCEND_950DT_950x));
    SanitizerConfig config{};
    config.cacheSize = 1;
    config.checkBlockId = CHECK_ALL_BLOCK;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    launch.blockDim_ = 1;
    launch.hostMemoryNum_ = UINT32_MAX;
    EXPECT_FALSE(launch.AssignGlobalHead()); // blockHeadSize 是 uint32_t，不能截断后报告成功。
}

TEST_F(PeerOnlineLaunch, SelectedBlockUsesItsOwnRangesAndLeavesOtherSimtAreasUntouched) {
    MOCKER(GetDeviceTypeBySocVersion).stubs().will(returnValue(DeviceType::ASCEND_950DT_950x));
    Prepare(1, 2, 3);
    auto &global = launch.globalHead_;
    global.checkParms.cacheSize = 4;
    global.checkParms.checkBlockId = 1;
    const size_t small = global.offsetInfo.blockHeadSize + MB_TO_BYTES;
    const size_t large = global.offsetInfo.blockHeadSize + 4 * MB_TO_BYTES;
    std::vector<uint8_t> bytes(sizeof(RecordGlobalHead) + 2 * small + large, 0xa5);
    ASSERT_TRUE(launch.BlockHeadsH2D(bytes.data()));
    size_t offset = sizeof(RecordGlobalHead);
    for (size_t b = 0; b < 3; ++b) {
        auto *head = reinterpret_cast<RecordBlockHead *>(bytes.data() + offset);
        ASSERT_EQ(head->peerMemoryNum, 2);
        EXPECT_EQ(head->peerMemoryInfoPtr[1].addr, launch.peerMemories_[1].addr);
        EXPECT_EQ(bytes[offset + global.offsetInfo.simtErrorInfo.offset], b == 1 ? 0 : 0xa5);
        offset += b == 1 ? large : small;
    }
    EXPECT_EQ(offset, bytes.size());
}

TEST_F(PeerOnlineLaunch, LegacyLaunchWithoutSnapshotWritesZeroFieldsAndWarnsOnMissingParaBase) {
    SanitizerConfig config{};
    config.defaultCheck = true;
    config.memCheck = true;
    config.cacheSize = 32;
    config.checkBlockId = CHECK_ALL_BLOCK;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    MOCKER(GetDeviceTypeBySocVersion).stubs().will(returnValue(DeviceType::ASCEND_950DT_950x));
    MOCKER(GetCurrentKernelType).stubs().will(returnValue(KernelType::AIVEC));
    MOCKER((InteractHelper::Interact<std::string, KernelRecordResponse, 600>)).stubs().will(returnValue(true));
    MOCKER((InteractHelper::Notify<std::string>)).stubs();

    auto *bytes = __sanitizer_init(1);
    ASSERT_NE(bytes, nullptr);
    auto *head = reinterpret_cast<RecordGlobalHead *>(bytes);
    auto *block = reinterpret_cast<RecordBlockHead *>(head + 1);
    ASSERT_TRUE(head->supportSimt);
    EXPECT_EQ(head->kernelInfo.kernelParamNum, 0U);
    EXPECT_EQ(head->simtInfo.ubBound, 0U);
    EXPECT_EQ(block->paraBase.size, 0U);

    block->paraBase.addr = 0x4000;
    block->recordCount = block->recordWriteCount = 1U;
    block->offset = block->writeOffset = 4U;
    std::memset(reinterpret_cast<uint8_t *>(block) + head->offsetInfo.blockHeadSize, 0, block->writeOffset);

    auto &logger = InjectLogger::Instance();
    const auto originalLevel = logger.GetLogLv();
    logger.lv_ = LogLv::WARN;
    testing::internal::CaptureStdout();
    __sanitizer_finalize(bytes, 1);
    const auto output = testing::internal::GetCapturedStdout();
    logger.lv_ = originalLevel;
    EXPECT_NE(output.find("has SIMD records but para base is not registered"), std::string::npos);
}

// 使用真实初始化和结束处理，验证各类启动的能力、快照和参数区生命周期。
TEST_F(PeerOnlineLaunch, C220And950VfSimtAndFusionLaunchLifecycle) {
    SanitizerConfig config{};
    config.defaultCheck = true;
    config.memCheck = true;
    // 32 MB 能容纳 2048 个 SIMT 线程头，使用合法的在线检测缓存配置
    config.cacheSize = 32;
    config.checkBlockId = CHECK_ALL_BLOCK;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    MOCKER(rtGetL2CacheOffsetOrigin).stubs().will(returnValue(RT_ERROR_NONE));
    static DeviceType deviceType;
    MOCKER(GetDeviceTypeBySocVersion).stubs().will(invoke(+[](const std::string &) { return deviceType; }));
    MOCKER(&SanitizerLaunchInit::InitKernelType).stubs().will(invoke(+[](SanitizerLaunchInit *self) {
        self->kernelType_ = KernelType::AIVEC;
    }));
    // 只替代记录传输，初始化和参数区的注册/释放仍走真实 Host 实现
    MOCKER((InteractHelper::Interact<std::string, KernelRecordResponse, 600>)).stubs().will(returnValue(true));
    MOCKER((InteractHelper::Notify<std::string>)).stubs();
    static std::vector<std::pair<uint64_t, uint64_t>> allocations;
    static std::vector<uint64_t> released;
    MOCKER(ReportMalloc).stubs().will(invoke(+[](uint64_t addr, uint64_t size, MemInfoSrc, MemInfoDesc, uint64_t) {
        allocations.emplace_back(addr, size);
    }));
    MOCKER(ReportMemset).stubs();
    MOCKER(ReportFree).stubs().will(invoke(+[](uint64_t addr, MemInfoSrc, MemInfoDesc, uint64_t) {
        released.push_back(addr);
    }));
    for (int entry = 0; entry < 10; ++entry) {
        SCOPED_TRACE(entry);
        allocations.clear();
        released.clear();
        deviceType = entry == 0 ? DeviceType::ASCEND_910B1 : DeviceType::ASCEND_950DT_950x;
        const bool fusion = entry >= 4;
        LayerGuard layer(HijackedLayerManager::Instance(),
            fusion ? "rtFusionLaunch"
                   : (entry == 3 ? "aclrtLaunchSIMTKernelWithHostArgsImpl" : "aclrtLaunchKernelImpl"));
        const uint32_t argsSize = fusion ? (entry == 9 ? 0U : 112U) : 64U;
        const LaunchRecordParams params{argsSize, fusion && argsSize != 0 ? 14U : 0U, entry == 2 ? 129U : 0U, 640, 42,
            fusion ? "fusion" : "ordinary", KernelType::AIVEC};
        launch = SanitizerLaunchInit(params);
        auto &state = PeerAccessState::Instance();
        state.Apply(640, -1, PeerAccessOp::RESET);
        MemoryManage::Instance().Reset();
        MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 64);
        MemoryManage::Instance(641).Reset();
        MemoryManage::Instance(641).CacheMemory<MemoryOpType::MALLOC>(0x8000, MemInfoSrc::ACL, 64);
        state.Apply(640, 641, PeerAccessOp::ENABLE);
        LaunchManager::Local().SetSimtUbDynamicSize(entry == 2 ? 129 : 0);
        LaunchManager::Local().SetSimtUbBound(entry == 2 ? UB_DC_MAX_SIZE : UB_BOUND_NONE);
        launch.Init(1);
        ASSERT_EQ(launch.peerMemories_.size(), 1U);
        auto *bytes = launch.Process();
        ASSERT_NE(bytes, nullptr);
        auto *head = reinterpret_cast<RecordGlobalHead *>(bytes);
        EXPECT_EQ(head->supportSimt, entry != 0);
        EXPECT_EQ(head->kernelInfo.kernelType, KernelType::AIVEC);
        EXPECT_EQ(head->simtInfo.ubBound, entry == 2 ? UB_DC_MAX_SIZE : 0U);
        auto *block = reinterpret_cast<RecordBlockHead *>(head + 1);
        ASSERT_EQ(block->paraBase.size, argsSize);
        if (fusion) {
            EXPECT_EQ(head->kernelInfo.kernelParamNum, params.kernelParamNum);
        }
        ASSERT_EQ(block->peerMemoryNum, 1U);
        if (entry != 0) {
            EXPECT_EQ(block->peerMemoryInfoPtr[0].addr, 0x8000U);
            EXPECT_EQ(block->peerMemoryInfoPtr[0].permission, 3U);
        }
        // 模拟 kernel 写回的参数基址和一条普通记录，使 finalize 实际执行参数区生命周期
        block->paraBase.addr = entry == 7 ? ILLEGAL_ADDR : 0x4000;
        block->paraBase.size = entry == 5 ? 0U : (entry == 6 ? 96U : block->paraBase.size);
        block->recordCount = block->recordWriteCount = entry == 8 ? 0U : 1U;
        block->offset = block->writeOffset = 4U;
        if (fusion) {
            testing::internal::CaptureStdout();
        }
        {
            SanitizerLaunchFinalize finalize;
            finalize.Init(bytes, 1);
            finalize.Process(&params);
        }
        if (fusion) {
            const auto output = testing::internal::GetCapturedStdout();
            if (InjectLogger::Instance().GetLogLv() <= LogLv::WARN) {
                if (entry == 5 || entry == 6 || entry == 7) {
                    const std::string warning = entry == 6 ? "para base size mismatch" : "para base is not registered";
                    const std::string registeredSize = entry == 6 ? "96" : "0";
                    EXPECT_NE(output.find(warning + ": device=640 launch=42 kernel=fusion expectedSize=112 "
                        "registeredSize=" + registeredSize), std::string::npos);
                } else {
                    EXPECT_EQ(output.find("[WARN] para base "), std::string::npos);
                }
            }
        }
        using Allocations = std::vector<std::pair<uint64_t, uint64_t>>;
        Allocations expected;
        std::vector<uint64_t> expectedReleased;
        if (entry == 3) {
            expected.emplace_back(0x3fe0, 32);
            expectedReleased.push_back(0x3fe0);
        }
        if (entry != 5 && entry != 7 && entry != 8 && entry != 9) {
            expected.emplace_back(0x4000, block->paraBase.size);
            expectedReleased.push_back(0x4000);
        }
        EXPECT_EQ(allocations, expected);
        EXPECT_EQ(released, expectedReleased);
        EXPECT_FALSE(DevMemManager::Instance().IsMemoryInit());
        const int before = frees;
        DevMemManager::Instance().Free();
        EXPECT_EQ(frees, before + 1);
        EXPECT_EQ(DevMemManager::Instance().memPtr_, nullptr);
        MemoryManage::Instance(641).Reset();
        state.Apply(640, -1, PeerAccessOp::RESET);
    }
}

TEST_F(PeerOnlineLaunch, Ascend960UsesTwoSlotsAndEnablesSimt) {
    struct SocVersionGuard {
        std::string prev;
        ~SocVersionGuard() { DeviceContext::Local().SetSocVersion(prev); }
    } socGuard{DeviceContext::Local().GetSocVersion()};
    DeviceContext::Local().SetSocVersion("Ascend960DT_966B8");
    MOCKER(GetDeviceTypeBySocVersion)
        .stubs()
        .will(returnValue(DeviceType::ASCEND_960DT_966B8));
    MOCKER(&SanitizerLaunchInit::InitKernelType).stubs().will(invoke(+[](SanitizerLaunchInit *self) {
        self->kernelType_ = KernelType::MIX;
    }));
    // 全核检测：blockDim=3 展开为 6 槽且开启 SIMT
    SanitizerConfig allCfg{};
    allCfg.defaultCheck = true;
    allCfg.raceCheck = true;
    allCfg.cacheSize = 32;
    allCfg.checkBlockId = CHECK_ALL_BLOCK;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(allCfg));
    launch = SanitizerLaunchInit();
    launch.Init(3);
    auto *bytes = launch.Process();
    ASSERT_NE(bytes, nullptr);
    auto *head = reinterpret_cast<RecordGlobalHead *>(bytes);
    EXPECT_TRUE(head->supportSimt);
    EXPECT_EQ(head->kernelInfo.totalBlockDim, 6U);
    EXPECT_EQ(head->kernelInfo.totalCacheSize, 6U * 32U);
    DevMemManager::Instance().Free();

    // 单核检测 checkBlockId=1：槽 2(AIV1) 和槽 3(AIC1) 分配 32MB，其余 4 槽各 1MB
    GlobalMockObject::verify();
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(invoke(Device));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(Copy));
    MOCKER(aclrtMemsetImplOrigin).stubs().will(invoke(Fill));
    MOCKER(aclrtMallocImplOrigin).stubs().will(invoke(Allocate));
    MOCKER(aclrtFreeImplOrigin).stubs().will(invoke(Release));
    MOCKER(GetDeviceTypeBySocVersion)
        .stubs()
        .will(returnValue(DeviceType::ASCEND_960DT_966B8));
    MOCKER(&SanitizerLaunchInit::InitKernelType).stubs().will(invoke(+[](SanitizerLaunchInit *self) {
        self->kernelType_ = KernelType::MIX;
    }));
    SanitizerConfig singleCfg = allCfg;
    singleCfg.checkBlockId = 1;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(singleCfg));
    launch = SanitizerLaunchInit();
    launch.Init(3);
    bytes = launch.Process();
    ASSERT_NE(bytes, nullptr);
    head = reinterpret_cast<RecordGlobalHead *>(bytes);
    EXPECT_TRUE(head->supportSimt);
    EXPECT_EQ(head->kernelInfo.totalBlockDim, 6U);
    EXPECT_EQ(head->kernelInfo.totalCacheSize, 2U * 32U + 4U * SINGLE_CHECK_OTHER_BLOCK_CACHE_SIZE);
    // 逐槽校验：仅槽 2(AIV1) 和槽 3(AIC1) 获得完整 cacheSize 并初始化 SIMT 区域
    const size_t smallSlot = head->offsetInfo.blockHeadSize + SINGLE_CHECK_OTHER_BLOCK_CACHE_SIZE * MB_TO_BYTES;
    const size_t largeSlot = head->offsetInfo.blockHeadSize + 32U * MB_TO_BYTES;
    std::vector<uint8_t> slotBuf(sizeof(RecordGlobalHead) + 4U * smallSlot + 2U * largeSlot, 0xa5);
    ASSERT_TRUE(launch.BlockHeadsH2D(slotBuf.data()));
    size_t offset = sizeof(RecordGlobalHead);
    for (size_t b = 0; b < 6U; ++b) {
        const bool isTarget = (b == 2U || b == 3U);
        const auto *blkHead = reinterpret_cast<const RecordBlockHead *>(slotBuf.data() + offset);
        EXPECT_EQ(blkHead->recordCount, 0U);
        if (isTarget) {
            EXPECT_EQ(slotBuf[offset + head->offsetInfo.simtErrorInfo.offset], 0U);
        } else {
            EXPECT_EQ(slotBuf[offset + head->offsetInfo.blockHeadSize], 0xa5U);
        }
        offset += isTarget ? largeSlot : smallSlot;
    }
    EXPECT_EQ(offset, slotBuf.size());
    DevMemManager::Instance().Free();
}
