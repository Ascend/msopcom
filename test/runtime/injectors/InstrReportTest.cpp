/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2025 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * ------------------------------------------------------------------------- */


#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <future>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>
#include <cstring>
#include <random>
#include <string>

#include "acl_rt_impl/AscendclImplOrigin.h"
#include "core/Communication.h"
#include "core/DomainSocket.h"
#include "core/FuncSelector.h"
#include "core/HijackedLayerManager.h"
#include "core/LocalProcess.h"
#include "acl.h"
#include "mockcpp/mockcpp.hpp"
#define private public
#include "runtime/inject_helpers/DevMemManager.h"
#include "runtime/inject_helpers/KernelContext.h"
#include "runtime/inject_helpers/ConfigManager.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#undef private
#include "runtime/inject_helpers/InstrReport.h"
#include "runtime/inject_helpers/LaunchInitFinalize.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/InteractHelper.h"

#include "helper/MockHelper.h"

using namespace std;

namespace {

class InstrReportTest : public testing::Test {
public:
    void SetUp() override
    {
        server_.reset(new Server(CommType::SOCKET));
        MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    }
    void TearDown() override
    {
        GlobalMockObject::verify();
    }

    std::shared_ptr<Server> server_;
};

uint64_t RandUint(uint64_t min, uint64_t max)
{
    static std::mt19937_64 mersenneEngine(std::random_device{}());
    std::uniform_int_distribution<uint64_t> dist(min, max);
    return dist(mersenneEngine);
}

aclError MemoryMallocStub(DevMemManager *, void **memPtr, uint64_t memSize)
{
    static int stubObject;
    *memPtr = &stubObject;
    return ACL_SUCCESS;
}

static KernelContext::RegisterEvent g_registerEvent;

bool GetRegisterEventStub(KernelContext *, uint64_t regId, KernelContext::RegisterEvent &event)
{
    event = g_registerEvent;
    return true;
}

aclError MemcpyNoRecordStub(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind)
{
    RecordBlockHead recordBlockHead {};
    *static_cast<RecordBlockHead*>(dst) = recordBlockHead;
    return ACL_SUCCESS;
}

aclError MemcpyStub(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind)
{
    copy_n(static_cast<const uint8_t*>(src), count, static_cast<uint8_t*>(dst));
    return RT_ERROR_NONE;
}

aclError MallocOriginStub(void **devPtr, size_t size, aclrtMemMallocPolicy policy)
{
    if (devPtr == nullptr) {
        return ACL_ERROR_BAD_ALLOC;
    }
    *devPtr = malloc(size);
    return ACL_SUCCESS;
}

aclError MallocMemoryStub(DevMemManager *, void **memPtr, uint64_t size)
{
    *memPtr = malloc(size);
    return ACL_SUCCESS;
}
aclError MemcpySomeRecordStub(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind)
{
    RecordBlockHead recordBlockHead {};
    constexpr uint64_t blockHeadOffset = 123;
    constexpr uint64_t blockHeadWriteOffset = 123;
    constexpr uint64_t blockHeadRecordCount = 10;
    constexpr uint64_t blockHeadRecordWriteCount = 10;
    constexpr uint64_t totalBlockDim = 5;
    recordBlockHead.offset = blockHeadOffset;
    recordBlockHead.writeOffset = blockHeadWriteOffset;
    recordBlockHead.recordCount = blockHeadRecordCount;
    recordBlockHead.recordWriteCount = blockHeadRecordWriteCount;
    *static_cast<RecordBlockHead*>(dst) = recordBlockHead;
    return ACL_SUCCESS;
}

aclError GetDeviceOriginStub(int32_t *devId)
{
    static int curDevId = 0;
    *devId = ++curDevId;
    return ACL_SUCCESS;
}

std::string g_finalizedPacket;
const void *g_hostInfoSource = nullptr;
size_t g_hostInfoCopied = 0;
size_t g_deviceToHostCopyCount = 0;
size_t g_failDeviceToHostCopyAt = 0;
aclError CopyFinalizeRecord(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind) {
    if (destMax < count) {
        return ACL_ERROR_BAD_ALLOC;
    }
    if (kind == ACL_MEMCPY_DEVICE_TO_HOST && ++g_deviceToHostCopyCount == g_failDeviceToHostCopyAt) {
        return ACL_ERROR_BAD_ALLOC;
    }
    if (src == g_hostInfoSource) {
        g_hostInfoCopied = count;
    }
    std::memcpy(dst, src, count);
    return ACL_SUCCESS;
}

int CaptureFinalizePacket(LocalProcess *, std::string message) {
    g_finalizedPacket = message;
    return message.size();
}

void MockFinalizeIO(uint32_t cacheSize, bool successfulLastBlockResponse = false) {
    SanitizerConfig config{};
    config.cacheSize = cacheSize;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(CopyFinalizeRecord));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(CaptureFinalizePacket));
    if (successfulLastBlockResponse) {
        MockHelper::Instance().SetMsg(Serialize(PacketType::KERNEL_RECORD_RESPONSE,
            KernelRecordResponse{1, ResponseStatus::SUCCESS}));
        MOCKER(&LocalDevice::Wait).stubs().will(invoke(MockHelper::WaitMockFuncF));
    } else {
        MOCKER(&LocalDevice::Wait).stubs().will(returnValue(0));
    }
    g_finalizedPacket.clear();
    g_deviceToHostCopyCount = 0;
    g_failDeviceToHostCopyAt = 0;
}

std::vector<uint8_t> MakeFinalizeRecord(bool withInstructions) {
    constexpr size_t cacheBytes = MB_TO_BYTES;
    std::vector<uint8_t> deviceMemory(sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) + cacheBytes);
    RecordGlobalHead globalHead{};
    globalHead.kernelInfo.totalBlockDim = 1;
    globalHead.checkParms.cacheSize = 1;
    globalHead.offsetInfo.blockHeadSize = sizeof(RecordBlockHead);
    std::memset(&globalHead.registers[0], 0x5A, sizeof(Register));
    std::memcpy(deviceMemory.data(), &globalHead, sizeof(globalHead));
    RecordBlockHead blockHead{};
    if (withInstructions) {
        blockHead.offset = 16;
        blockHead.writeOffset = 16;
        blockHead.recordCount = 1;
        blockHead.recordWriteCount = 1;
        std::memset(deviceMemory.data() + sizeof(globalHead) + sizeof(blockHead), 0x7B, 16);
    }
    std::memcpy(deviceMemory.data() + sizeof(globalHead), &blockHead, sizeof(blockHead));
    return deviceMemory;
}

}  // namespace [Dummy]

TEST_F(InstrReportTest, init_with_invalid_block_dim_expect_return_nullptr)
{
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig()));
    ASSERT_EQ(__sanitizer_init(0), nullptr);
    ASSERT_EQ(__sanitizer_init(MAX_BLOCKDIM_NUMS + 1), nullptr);
}

TEST_F(InstrReportTest, init_with_rtMalloc_failed_expect_return_nullptr)
{
    MOCKER(&DevMemManager::MallocMemory).stubs().will(returnValue(ACL_ERROR_BAD_ALLOC));
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    ASSERT_EQ(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_rtMemcpy_failed_expect_return_nullptr)
{
    MOCKER(&DevMemManager::MallocMemory).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_ERROR_BAD_ALLOC));
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    ASSERT_EQ(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_initialized_memory_expect_return_resued_memory)
{
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&rtGetL2CacheOffsetOrigin).stubs().will(returnValue(ACL_SUCCESS));
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_rtMemset_success_expect_return_valid_memory)
{
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&rtGetL2CacheOffsetOrigin).stubs().will(returnValue(ACL_SUCCESS));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    ASSERT_TRUE(DevMemManager::Instance().IsMemoryInit());
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_different_kernel_type_expect_return_correct_memory_size)
{
    MOCKER(&KernelContext::GetRegisterEvent).stubs().will(invoke(&GetRegisterEventStub));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&rtGetL2CacheOffsetOrigin).stubs().will(returnValue(ACL_SUCCESS));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    g_registerEvent.bin.magic = RT_DEV_BINARY_MAGIC_ELF_AICPU;
    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    g_registerEvent.bin.magic = RT_DEV_BINARY_MAGIC_ELF;
    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    g_registerEvent.bin.magic = RT_DEV_BINARY_MAGIC_ELF_AIVEC;
    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    g_registerEvent.bin.magic = RT_DEV_BINARY_MAGIC_ELF_AICUBE;
    ASSERT_NE(__sanitizer_init(MAX_BLOCKDIM_NUMS), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, finalize_with_uninitalized_memory_expect_return)
{
    DevMemManager::Instance().SetMemoryInitFlag(false);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    __sanitizer_finalize(nullptr, MAX_BLOCKDIM_NUMS);
}

TEST_F(InstrReportTest, finalize_with_invalid_block_dim_expect_return)
{
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    __sanitizer_finalize(nullptr, MAX_BLOCKDIM_NUMS + 1);
}

TEST_F(InstrReportTest, finalize_with_rtMemcpy_block_head_failed_expect_return)
{
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_ERROR_BAD_ALLOC));
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));

    __sanitizer_finalize(nullptr, MAX_BLOCKDIM_NUMS);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, finalize_with_blocks_of_no_record_expect_return)
{
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyNoRecordStub));
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));

    __sanitizer_finalize(nullptr, 1);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, finalize_with_blocks_of_records_expect_return)
{
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpySomeRecordStub));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    std::string msg {"response"};
    MockHelper::Instance().SetMsg(msg);
    MOCKER(&LocalDevice::Wait)
        .stubs()
        .will(invoke(MockHelper::WaitMockFuncF));
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig ()));

    __sanitizer_finalize(nullptr, 1);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, finalize_preserves_registers_and_includes_written_instructions) {
    MockFinalizeIO(1);
    for (bool withInstructions : {false, true}) {
        g_finalizedPacket.clear();
        auto record = MakeFinalizeRecord(withInstructions);
        SanitizerLaunchFinalize finalize;
        finalize.Init(record.data(), 1);
        finalize.Process();
        EXPECT_NE(g_finalizedPacket.find(std::string(sizeof(Register), static_cast<char>(0x5A))),
            std::string::npos);
        EXPECT_GT(g_finalizedPacket.size(), sizeof(RecordGlobalHead) + sizeof(RecordBlockHead));
        if (withInstructions) {
            EXPECT_NE(g_finalizedPacket.find(std::string(16, static_cast<char>(0x7B))), std::string::npos);
        }
    }
}

TEST_F(InstrReportTest, finalize_simt_block_reads_host_memory_description) {
    MockFinalizeIO(3);
    auto record = MakeFinalizeRecord(false);
    record.resize(sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) + 3 * MB_TO_BYTES);
    auto *globalHead = reinterpret_cast<RecordGlobalHead *>(record.data());
    globalHead->supportSimt = true;
    globalHead->offsetInfo.blockHeadSize = sizeof(RecordBlockHead) + sizeof(HostMemoryInfo);
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(record.data() + sizeof(RecordGlobalHead));
    blockHead->hostMemoryNum = 1;
    HostMemoryInfo hostInfo{};
    hostInfo.addr = 0x12340000;
    hostInfo.size = 64;
    auto *hostInfoData = record.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
    std::memcpy(hostInfoData, &hostInfo, sizeof(hostInfo));
    g_hostInfoSource = hostInfoData;
    g_hostInfoCopied = 0;
    SanitizerLaunchFinalize finalize;
    finalize.Init(record.data(), 1);
    finalize.Process();
    EXPECT_EQ(g_hostInfoCopied, sizeof(HostMemoryInfo));
    EXPECT_FALSE(g_finalizedPacket.empty());
    g_hostInfoSource = nullptr;
}

// 测试场景：单块没有指令记录，头部回拷成功且末块收到成功响应。
// 测试预期：finalize 完整成功，并且只标记一次 kernel report 完成。
TEST_F(InstrReportTest, finalize_without_instructions_completes_kernel_report_after_successful_response) {
    MockFinalizeIO(1, true);
    auto record = MakeFinalizeRecord(false);
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(once());

    __sanitizer_finalize(record.data(), 1);
}

// 测试场景：全局记录头设备到主机回拷失败。
// 测试预期：finalize 不标记 kernel report 完成。
TEST_F(InstrReportTest, finalize_global_head_copy_failure_does_not_complete_kernel_report) {
    MockFinalizeIO(1);
    auto record = MakeFinalizeRecord(false);
    g_failDeviceToHostCopyAt = 1;
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(never());

    __sanitizer_finalize(record.data(), 1);
}

// 测试场景：全局头成功，但 block head 设备到主机回拷失败。
// 测试预期：块回传不完整，不标记 kernel report 完成。
TEST_F(InstrReportTest, finalize_block_head_copy_failure_does_not_complete_kernel_report) {
    MockFinalizeIO(1);
    auto record = MakeFinalizeRecord(false);
    g_failDeviceToHostCopyAt = 2;
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(never());

    __sanitizer_finalize(record.data(), 1);
}

// 测试场景：单块记录已发送，但末块响应读取失败。
// 测试预期：finalize 不标记 kernel report 完成。
TEST_F(InstrReportTest, finalize_last_block_response_failure_does_not_complete_kernel_report) {
    MockFinalizeIO(1);
    auto record = MakeFinalizeRecord(false);
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(never());

    __sanitizer_finalize(record.data(), 1);
}

// 测试场景：主线逐次下发参数入口成功回传单块记录并收到末块响应
// 测试预期：保留记录数据，且仅在完整回传后标记本次组完成
TEST_F(InstrReportTest, finalize_with_launch_params_completes_kernel_report_after_successful_response) {
    MockFinalizeIO(1, true);
    auto record = MakeFinalizeRecord(true);
    LaunchRecordParams params{};
    params.deviceId = 0;
    params.launchId = 17;
    params.kernelName = "q4_scan_params";
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(once());

    FinalizeSanitizerLaunch(record.data(), 1, &params);

    EXPECT_NE(g_finalizedPacket.find(std::string(16, static_cast<char>(0x7B))), std::string::npos);
}

// 测试场景：主线逐次下发参数入口在读取块头时失败
// 测试预期：不发送指令块，不将未完成的回传组标记为成功
TEST_F(InstrReportTest, finalize_with_launch_params_block_copy_failure_does_not_complete_kernel_report) {
    MockFinalizeIO(1, true);
    auto record = MakeFinalizeRecord(true);
    LaunchRecordParams params{};
    params.deviceId = 0;
    params.launchId = 18;
    params.kernelName = "q4_scan_params";
    g_failDeviceToHostCopyAt = 2;
    DevMemManager::Instance().SetMemoryInitFlag(true);
    MOCKER(&LocalProcess::CompleteKernelReport).expects(never());

    FinalizeSanitizerLaunch(record.data(), 1, &params);

    EXPECT_TRUE(g_finalizedPacket.empty());
}

TEST_F(InstrReportTest, mixed_binary_selects_kernel_type_from_registered_kernel_names) {
    KernelContext::RegisterEvent registration{};
    registration.bin.magic = RT_DEV_BINARY_MAGIC_ELF;
    KernelContext::LaunchEvent launch{};
    launch.kernelName = "op_mix_aic";
    registration.kernelNames = {"op_mix_aic"};
    EXPECT_EQ(GetKernelType(registration, launch), KernelType::AICUBE);
    registration.kernelNames = {"op_mix_aiv"};
    EXPECT_EQ(GetKernelType(registration, launch), KernelType::AIVEC);
    registration.kernelNames = {"op_mix_aic", "op_mix_aiv"};
    EXPECT_EQ(GetKernelType(registration, launch), KernelType::MIX);
}

TEST_F(InstrReportTest, input_valid_soc_info_expect_correct_arch_name)
{
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig()));
    vector<tuple<KernelType, string, string>> testCases{
        {KernelType::AIVEC, "Ascend910B", "dav-c220-vec"},
        {KernelType::AICUBE, "Ascend910B", "dav-c220-cube"},
        {KernelType::MIX, "Ascend910B", "dav-c220"},
        {KernelType::AIVEC, "Ascend310P", "dav-m200-vec"},
        {KernelType::MIX, "Ascend310P", "dav-m200"},
        {KernelType::AIVEC, "Ascend960DT_968B7", "dav-920r1-vec"},
        {KernelType::AICUBE, "Ascend960DT_968B7", "dav-920r1-cube"},
        {KernelType::MIX, "Ascend960DT_968B7", "dav-920r1"},
    };
    for (const auto &[kernelType, soc, expect]: testCases) {
        string answer = GetArchName(kernelType, soc);
        EXPECT_EQ(answer, expect);
    }
}

TEST_F(InstrReportTest, input_invalid_soc_info_expect_correct_arch_name)
{
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(SanitizerConfig()));
    vector<tuple<KernelType, string, string>> testCases{
        {KernelType::AIVEC, "Invalid", ""},
        {KernelType::INVALID, "Ascend910B", ""},
        {KernelType::MIX, "Ascend910", ""},
        {KernelType::AICUBE, "Ascend310P", ""},
        {KernelType::MIX, "Ascend310", ""},
        {KernelType::AIVEC, "Ascend960PR", ""},
    };
    for (const auto &[kernelType, soc, expect]: testCases) {
        string answer = GetArchName(kernelType, soc);
        EXPECT_EQ(answer, expect);
    }
}


TEST_F(InstrReportTest, init_with_invalid_zero_cache_size_expect_return_nullptr)
{
    MOCKER(&KernelContext::GetRegisterEvent).stubs().will(invoke(&GetRegisterEventStub));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(&GetDeviceOriginStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    SanitizerConfig config{};
    config.cacheSize = 0;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));

    DevMemManager::Instance().SetMemoryInitFlag(false);
    ASSERT_EQ(__sanitizer_init(1), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_ascend310p_single_check_and_invalid_max_cache_size_expect_return_nullptr)
{
    MOCKER(&KernelContext::GetRegisterEvent).stubs().will(invoke(&GetRegisterEventStub));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(&GetDeviceOriginStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&DeviceContext::GetSocVersion).stubs().will(returnValue(string("Ascend310P3")));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    SanitizerConfig config{};
    config.checkBlockId = 0;
    config.cacheSize = MAX_RECORD_BUF_SIZE_EACH_BLOCK + 1;
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));

    DevMemManager::Instance().SetMemoryInitFlag(false);
    ASSERT_EQ(__sanitizer_init(1), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_ascend910b_single_check_and_invalid_max_cache_size_expect_return_nullptr)
{
    MOCKER(&KernelContext::GetRegisterEvent).stubs().will(invoke(&GetRegisterEventStub));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(&GetDeviceOriginStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&DeviceContext::GetSocVersion).stubs().will(returnValue(string("Ascend910B1")));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    constexpr int16_t chkBlkIdx = 5;
    SanitizerConfig config{};
    config.checkBlockId = chkBlkIdx;
    config.cacheSize = MAX_RECORD_BUF_SIZE_EACH_BLOCK + 1;

    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    ASSERT_EQ(__sanitizer_init(1), nullptr);
    GlobalMockObject::verify();
}

TEST_F(InstrReportTest, init_with_valid_cache_size_expect_return_success)
{
    MOCKER(&KernelContext::GetRegisterEvent).stubs().will(invoke(&GetRegisterEventStub));
    MOCKER(&DevMemManager::MallocMemory).stubs().will(invoke(&MemoryMallocStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(&GetDeviceOriginStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&rtGetL2CacheOffsetOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&DeviceContext::GetSocVersion).stubs().will(returnValue(string("Ascend310P3")));
    DevMemManager::Instance().SetMemoryInitFlag(false);

    SanitizerConfig config{};
    constexpr uint64_t upLimBlkId = 100;
    config.checkBlockId = RandUint(0, upLimBlkId);
    config.cacheSize = RandUint(1, MAX_RECORD_BUF_SIZE_EACH_BLOCK);

    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    DevMemManager::Instance().SetMemoryInitFlag(false);
    ASSERT_NE(__sanitizer_init(1), nullptr);
    GlobalMockObject::verify();
}

/**
 * | 用例集  | InstrReportTest
 * | 测试函数 | __sanitizer_finalize → ReportParaBase
 * | 用例名  | finalize_with_simt_launch_stack_expect_register_implicit_param
 * | 用例描述 | 当处于 SIMT launch 调用栈（LayerGuard 含 aclrtLaunchSIMTKernelWithHostArgsImpl）时，
 * |          | paraBase.addr 有效，ReportParaBase 应额外注册 32B 隐式参数区：
 * |          | ReportMalloc 调 2 次（隐式参数区 + paraBase 本体），ReportMemset 同，
 * |          | ReportFree 调 2 次（隐式参数区 + paraBase 本体）。
 */
/**
 * | 用例集  | InstrReportTest
 * | 测试函数 | __sanitizer_finalize → ReportParaBase (IsSimtLaunchCallStack)
 * | 用例名  | simt_launch_stack_in_call_stack_expect_true
 * | 用例描述 | 当处于 SIMT launch 调用栈（LayerGuard 含 aclrtLaunchSIMTKernelWithHostArgsImpl）时，
 * |          | HijackedLayerManager::InCallStack 应返回 true，
 * |          | 从而使 ReportParaBase 走 32B 隐式参数补偿分支。
 * |          | 注：ReportParaBase 在 LaunchInitFinalize.cpp 匿名 namespace 内，跨编译单元 mock ReportMalloc
 * |          | 不可行，故此处验证 IsSimtLaunchCallStack 的判定依据——HijackedLayerManager 栈状态。
 */
TEST_F(InstrReportTest, simt_launch_stack_in_call_stack_expect_true)
{
    auto &layerMgr = HijackedLayerManager::Instance();
    layerMgr.Layers().clear();
    layerMgr.Push("aclrtLaunchSIMTKernelWithHostArgsImpl");
    ASSERT_TRUE(layerMgr.InCallStack("aclrtLaunchSIMTKernelWithHostArgsImpl"));
    ASSERT_TRUE(layerMgr.InCallStack("aclrtLaunchSIMTKernelWithArgsArrayImpl") == false);
    layerMgr.Pop();
    ASSERT_FALSE(layerMgr.InCallStack("aclrtLaunchSIMTKernelWithHostArgsImpl"));
}

/**
 * | 用例集  | InstrReportTest
 * | 测试函数 | __sanitizer_finalize → ReportParaBase (IsSimtLaunchCallStack)
 * | 用例名  | non_simt_launch_stack_in_call_stack_expect_false
 * | 用例描述 | 当处于非 SIMT launch 调用栈（LayerGuard 含 aclrtLaunchKernelImpl，C310 设备）时，
 * |          | HijackedLayerManager::InCallStack 对两个 SIMT launch 接口名均返回 false，
 * |          | 从而使 ReportParaBase 不走 32B 隐式参数补偿分支。
 * |          | 回归 isSimtLaunch 与 supportSimt 解耦：C310 设备但走普通 launch，不应触发 32B 补偿。
 */
TEST_F(InstrReportTest, non_simt_launch_stack_in_call_stack_expect_false)
{
    auto &layerMgr = HijackedLayerManager::Instance();
    layerMgr.Layers().clear();
    layerMgr.Push("aclrtLaunchKernelImpl");
    ASSERT_FALSE(layerMgr.InCallStack("aclrtLaunchSIMTKernelWithHostArgsImpl"));
    ASSERT_FALSE(layerMgr.InCallStack("aclrtLaunchSIMTKernelWithArgsArrayImpl"));
    ASSERT_TRUE(layerMgr.InCallStack("aclrtLaunchKernelImpl"));
    layerMgr.Pop();
}

namespace {

class LaunchFilterDeathTest : public InstrReportTest {
public:
    void SetUp() override
    {
        InstrReportTest::SetUp();
        // Re-exec so every test, including a shuffled repeat, starts with a fresh process counter.
        ::testing::FLAGS_gtest_death_test_style = "threadsafe";
    }
};

bool CheckLaunchDecisions(uint64_t skip, uint64_t count,
    std::initializer_list<std::pair<const char *, bool>> decisions)
{
    SanitizerConfig config{};
    config.launchSkip = skip;
    config.launchCount = count;
    std::strcpy(config.kernelName, "target");
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
    for (const auto &decision : decisions) {
        if (SkipSanitizerLaunch(decision.first, nullptr, false) != decision.second) {
            return false;
        }
    }
    return true;
}

TEST_F(LaunchFilterDeathTest, CU_01_skip_only_ignores_other_kernel_names)
{
    EXPECT_EXIT(std::_Exit(CheckLaunchDecisions(1, 0,
        {{"target", true}, {"other", true}, {"target", false}, {"target", false}}) ? 0 : 1),
        testing::ExitedWithCode(0), "");
}

TEST_F(LaunchFilterDeathTest, CU_02_count_only_stops_at_limit)
{
    EXPECT_EXIT(std::_Exit(CheckLaunchDecisions(0, 2,
        {{"target", false}, {"target", false}, {"target", true}}) ? 0 : 1),
        testing::ExitedWithCode(0), "");
}

TEST_F(LaunchFilterDeathTest, CU_03_skip_and_count_select_only_the_window)
{
    EXPECT_EXIT(std::_Exit(CheckLaunchDecisions(1, 1,
        {{"target", true}, {"target", false}, {"other", true}, {"target", true}}) ? 0 : 1),
        testing::ExitedWithCode(0), "");
}

TEST_F(LaunchFilterDeathTest, CU_04_parallel_threads_share_one_window)
{
    EXPECT_EXIT(([] {
        SanitizerConfig config{};
        config.launchSkip = 64;
        config.launchCount = 1;
        MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));
        std::promise<void> release;
        auto start = release.get_future().share();
        std::array<std::array<uint64_t, 32>, 2> ordinals{};
        auto work = [&](size_t i) {
            start.wait();
            for (auto &ordinal : ordinals[i]) {
                ordinal = LocalProcess::ReserveSanitizerLaunchOrdinal();
            }
        };
        std::thread first(work, 0);
        std::thread second(work, 1);
        release.set_value();
        first.join();
        second.join();
        std::vector<uint64_t> sorted(ordinals[0].begin(), ordinals[0].end());
        sorted.insert(sorted.end(), ordinals[1].begin(), ordinals[1].end());
        std::sort(sorted.begin(), sorted.end());
        for (size_t i = 0; i < sorted.size(); ++i) {
            if (sorted[i] != i + 1) {
                std::_Exit(1);
            }
        }
        // The real filter must continue after all ordinals already submitted by both threads.
        std::_Exit(!SkipSanitizerLaunch("target", nullptr, false) &&
            SkipSanitizerLaunch("target", nullptr, false) ? 0 : 1);
    }()), testing::ExitedWithCode(0), "");
}

aclError GetDeviceZero(int32_t *device)
{
    *device = 0;
    return ACL_SUCCESS;
}

TEST_F(LaunchFilterDeathTest, CU_12_fork_child_is_rejected_before_waiting_for_parent_launch_lock)
{
    EXPECT_EXIT(([] {
        FuncSelector::Instance().Set(ToolType::SANITIZER);
        MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(GetDeviceZero));
        SanitizerLaunchGuard parent;
        if (parent.ShouldBypass() || LocalProcess::ReserveSanitizerLaunchOrdinal() != 1) {
            std::_Exit(2);
        }
        const pid_t child = fork();
        if (child == 0) {
            alarm(3);
            SanitizerLaunchGuard inherited;
            std::_Exit(3);
        }
        int status = 0;
        const bool rejected = child > 0 && waitpid(child, &status, 0) == child &&
            WIFEXITED(status) && WEXITSTATUS(status) == EXIT_FAILURE;
        std::_Exit(rejected && LocalProcess::ReserveSanitizerLaunchOrdinal() == 2 ? 0 : 4);
    }()), testing::ExitedWithCode(0), "forked child cannot reuse device connections inherited");
}
} // namespace
