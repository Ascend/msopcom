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

#include <array>
#include <cstring>
#include <elf.h>
#include <memory>
#include <random>
#include <utility>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <thread>
#include <condition_variable>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdlib>

#include "core/DomainSocket.h"
#include "core/FuncSelector.h"
#include "runtime.h"
#include "mockcpp/mockcpp.hpp"
#include "runtime/inject_helpers/KernelContext.h"
#include "runtime/inject_helpers/LocalDevice.h"
#include "runtime/inject_helpers/MsTx.h"
#define private public
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/DeviceContext.h"
#undef private
#include "runtime/inject_helpers/ArgsManager.h"
#include "runtime/inject_helpers/RegisterContext.h"
#include "runtime/RuntimeOrigin.h"
#include "runtime/HijackedFunc.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "acl_rt_impl/HijackedFunc.h"
#include "stub/FakeElf.h"
#include "utils/Protocol.h"
#include "utils/Serialize.h"
#include <cstring>

constexpr uint64_t ADDR0 = 0x12;
constexpr uint64_t ADDR1 = 0x34;
constexpr uint64_t ADDR2 = 0x56;
constexpr uint64_t ADDR3 = 0x78;
constexpr uint64_t SIZE0 = 12;
constexpr uint64_t SIZE1 = 34;
constexpr uint64_t SIZE2 = 56;
constexpr uint64_t SIZE3 = 78;

static std::string g_received;

namespace {

uint64_t RandNum(uint64_t min, uint64_t max)
{
    static std::mt19937_64 mersenneEngine(std::random_device{}());
    std::uniform_int_distribution<uint64_t> dist(min, max);
    return dist(mersenneEngine);
}

static int g_testMc2DevId = RandNum(0, 3);

static int StubNotify(LocalProcess*, std::string const &msg)
{
    g_received.append(msg);
    return g_received.size();
}

// 这些用例比较业务载荷；进程级流水号由 LocalDevice 单独测试。
std::string WithoutOrderIds(std::string message) {
    constexpr size_t packetSize = sizeof(PacketHead) + sizeof(HostMemRecord);
    for (size_t offset = 0; offset + packetSize <= message.size(); offset += packetSize) {
        PacketHead head{};
        std::memcpy(&head, message.data() + offset, sizeof(head));
        head.orderId = 0;
        std::memcpy(&message[offset], &head, sizeof(head));
    }
    return message;
}

aclError AclrtMallocHostStub(void **hostPtr, size_t size) {
    *hostPtr = malloc(size);
    return ACL_SUCCESS;
}

aclError AclrtFreeHostStub(void *hostPtr) {
    free(hostPtr);
    return ACL_SUCCESS;
}

rtError_t RtMemcpyStubFunc(void *dst, uint64_t destMax, const void *src, uint64_t cnt, rtMemcpyKind_t kind)
{
    std::copy_n(static_cast<const uint8_t*>(src), cnt, static_cast<uint8_t*>(dst));
    return RT_ERROR_NONE;
}

aclError MemcpyStub(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind)
{
    std::copy_n(static_cast<const uint8_t*>(src), count, static_cast<uint8_t*>(dst));
    return ACL_SUCCESS;
}

aclError GetDeviceOriginStub(int32_t *devId)
{
    *devId = g_testMc2DevId;
    return ACL_SUCCESS;
}

RTS_API rtError_t RtMallocHostStubFunc(void **hostPtr, uint64_t size, uint16_t moduleId)
{
    *hostPtr = malloc(size);
    return RT_ERROR_NONE;
}

rtError_t RtFreeHostStubFunc(void *hostPtr)
{
    free(hostPtr);
    return RT_ERROR_NONE;
}

inline HostMemRecord CreateHostMemRecord(MemOpType type, MemInfoSrc memInfoSrc)
{
    HostMemRecord record{};
    record.type = type;
    record.infoSrc = memInfoSrc;
    record.dstAddr = ADDR0;
    record.memSize = SIZE0;
    return record;
}

inline KernelContext::OpMemInfo CreateOpMemInfo()
{
    KernelContext::OpMemInfo opMemInfo;
    opMemInfo.inputParamsAddrInfos.push_back({0x00, SIZE0});
    opMemInfo.inputParamsAddrInfos.push_back({0x00, SIZE1});
    opMemInfo.inputNum = 0;
    opMemInfo.skipNum = 0;
    return opMemInfo;
}

inline OpMemInfo CreateOpMemInfoFunc()
{
    OpMemInfo opMemInfo;
    opMemInfo.inputParamsAddrInfos.push_back({0x00, SIZE0});
    opMemInfo.inputParamsAddrInfos.push_back({0x00, SIZE1});
    opMemInfo.inputNum = 3;
    opMemInfo.skipNum = 0;
    opMemInfo.secondPtrAddrInfos[1] = {};
    return opMemInfo;
}

inline std::vector<uint64_t> CreateSecondPtrInfos()
{
    std::vector<uint64_t> infos;
    uint64_t ptrOffset = 64;
    infos.push_back(ptrOffset);
    uint32_t dim1 = 3;
    uint32_t cnt1 = 1;
    uint64_t dimCntVal1 = (static_cast<uint64_t>(cnt1) << 32) | static_cast<uint64_t>(dim1);
    infos.push_back(dimCntVal1);
    // push 一级指针dim
    for (size_t i = 0; i < dim1; ++i) {
        infos.push_back(100 * (i + 1));
    }
    uint32_t dim2 = 2;
    uint32_t cnt2 = 1;
    uint64_t dimCntVal2 = (static_cast<uint64_t>(cnt2) << 32) | static_cast<uint64_t>(dim2);
    infos.push_back(dimCntVal2);
    // push 一级指针dim
    for (size_t i = 0; i < dim2; ++i) {
        infos.push_back(50 * (i + 1));
    }
    // push 一级指针地址
    infos.insert(infos.end(), {0x100, 0x200});
    return infos;
}

inline std::vector<rtHostInputInfo_t> CreateHostInputInfos()
{
    return {
        {0, 24},
    };
}

inline std::vector<HostMemoryInfo> SetToVec(std::set<HostMemoryInfo> &setInfo)
{
    std::vector<HostMemoryInfo> vecInfo;
    for (const auto &info : setInfo) {
        vecInfo.push_back(info);
    }
    return vecInfo;
}

} // namespace [Dummy]

TEST(MemoryDataCollect, report_malloc_expect_recieve_correct_message)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    g_received.clear();
    ReportMalloc(ADDR0, SIZE0, MemInfoSrc::EXTRA);
    GlobalMockObject::verify();

    PacketHead head = { PacketType::MEMORY_RECORD };
    HostMemRecord record = CreateHostMemRecord(MemOpType::MALLOC, MemInfoSrc::EXTRA);
    ASSERT_EQ(WithoutOrderIds(g_received), Serialize(head, record));
}

TEST(MemoryDataCollect, report_free_expect_recieve_correct_message)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    g_received.clear();
    ReportFree(ADDR0, MemInfoSrc::EXTRA);
    GlobalMockObject::verify();

    PacketHead head = { PacketType::MEMORY_RECORD };
    HostMemRecord record = CreateHostMemRecord(MemOpType::FREE, MemInfoSrc::EXTRA);
    // free should never care about memSize
    record.memSize = 0;
    ASSERT_EQ(WithoutOrderIds(g_received), Serialize(head, record));
}

TEST(MemoryDataCollect, report_memset_expect_recieve_correct_message)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    g_received.clear();
    ReportMemset(ADDR0, SIZE0, MemInfoSrc::EXTRA);
    GlobalMockObject::verify();

    PacketHead head = { PacketType::MEMORY_RECORD };
    HostMemRecord record = CreateHostMemRecord(MemOpType::STORE, MemInfoSrc::EXTRA);
    ASSERT_EQ(WithoutOrderIds(g_received), Serialize(head, record));
}

TEST(MemoryDataCollect, memcpy_hooks_report_only_device_accesses_in_row_order) {
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    constexpr uint64_t dstPitch = 32;
    constexpr uint64_t srcPitch = 64;
    auto dst = reinterpret_cast<void *>(ADDR0);
    auto src = reinterpret_cast<const void *>(ADDR1);
    g_received.clear();
    HijackedFuncOfMemcpy().Pre(dst, SIZE0, src, SIZE0, RT_MEMCPY_HOST_TO_DEVICE);
    HijackedFuncOfAclrtMemcpyImpl().Pre(dst, SIZE0, src, SIZE0, ACL_MEMCPY_DEVICE_TO_HOST);
    HijackedFuncOfAclrtMemcpyAsyncImpl().Pre(dst, SIZE0, src, SIZE0, ACL_MEMCPY_HOST_TO_HOST, nullptr);
    HijackedFuncOfAclrtMemcpy2dImpl().Pre(dst, dstPitch, src, srcPitch, SIZE0, 2, ACL_MEMCPY_DEVICE_TO_DEVICE);
    HijackedFuncOfAclrtMemcpy2dAsyncImpl().Pre(
        dst, dstPitch, src, srcPitch, SIZE0, 2, ACL_MEMCPY_DEVICE_TO_HOST, nullptr);
    GlobalMockObject::verify();

    PacketHead head = {PacketType::MEMORY_RECORD};
    std::string expected;
    auto append = [&](MemOpType type, MemInfoSrc source, uint64_t addr) {
        auto record = CreateHostMemRecord(type, source);
        record.dstAddr = addr;
        expected += Serialize(head, record);
    };
    append(MemOpType::STORE, MemInfoSrc::RT, ADDR0);
    append(MemOpType::LOAD, MemInfoSrc::ACL, ADDR1);
    append(MemOpType::STORE, MemInfoSrc::ACL, ADDR0);
    append(MemOpType::LOAD, MemInfoSrc::ACL, ADDR1);
    append(MemOpType::STORE, MemInfoSrc::ACL, ADDR0 + dstPitch);
    append(MemOpType::LOAD, MemInfoSrc::ACL, ADDR1 + srcPitch);
    append(MemOpType::LOAD, MemInfoSrc::ACL, ADDR1);
    append(MemOpType::LOAD, MemInfoSrc::ACL, ADDR1 + srcPitch);
    EXPECT_EQ(WithoutOrderIds(g_received), expected);
}

TEST(MemoryDataCollect, memcpy2d_skips_overflowing_rows_per_endpoint) {
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    constexpr size_t dstPitch = uint64_t{1} << 63;
    constexpr size_t srcPitch = 16;
    constexpr uint64_t srcAddr = UINT64_MAX - 4 * srcPitch + 1;
    g_received.clear();
    ReportMemcpy({reinterpret_cast<void *>(ADDR0), MemSpace::DEVICE, dstPitch},
        {reinterpret_cast<void *>(srcAddr), MemSpace::DEVICE, srcPitch}, SIZE0, MemInfoSrc::ACL, 5);
    GlobalMockObject::verify();

    PacketHead head = {PacketType::MEMORY_RECORD};
    std::string expected;
    auto append = [&](MemOpType type, uint64_t addr) {
        auto record = CreateHostMemRecord(type, MemInfoSrc::ACL);
        record.dstAddr = addr;
        expected += Serialize(head, record);
    };
    append(MemOpType::STORE, ADDR0);
    append(MemOpType::LOAD, srcAddr);
    append(MemOpType::STORE, ADDR0 + dstPitch);
    append(MemOpType::LOAD, srcAddr + srcPitch);
    append(MemOpType::LOAD, srcAddr + 2 * srcPitch);
    append(MemOpType::LOAD, srcAddr + 3 * srcPitch);
    EXPECT_EQ(WithoutOrderIds(g_received), expected);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_null_args_info_expect_do_nothing)
{
    KernelContext::OpMemInfo opMemInfo;
    ReportOpMallocInfo(nullptr, opMemInfo);
    ASSERT_TRUE(opMemInfo.inputParamsAddrInfos.empty());

    rtArgsEx_t argsInfo {};
    ReportOpMallocInfo(&argsInfo, opMemInfo);
    ASSERT_TRUE(opMemInfo.inputParamsAddrInfos.empty());
}

TEST(MemoryDataCollect, report_op_malloc_info_with_null_launch_args_info_expect_do_nothing)
{
    OpMemInfo opMemInfo;
    AclrtLaunchArgsInfo launchArgs{};
    ReportOpMallocInfo(launchArgs, opMemInfo);
    ASSERT_TRUE(opMemInfo.inputParamsAddrInfos.empty());
}

TEST(MemoryDataCollect, report_op_malloc_info_with_regular_tensor_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // create regular tensor memInfo size
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    // create tensor addr
    rtArgsEx_t argsInfo {};
    std::string args = Serialize(ADDR0, ADDR1);
    argsInfo.args = const_cast<char *>(args.data());
    argsInfo.argsSize = args.size();

    ReportOpMallocInfo(&argsInfo, opMemInfo);
    GlobalMockObject::verify();

    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].addr, ADDR0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].addr, ADDR1);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].length, SIZE1);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_launch_args_tiling_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    OpMemInfo opMemInfo = CreateOpMemInfoFunc();
    std::array<uint64_t, 3 + SIZE2 / sizeof(uint64_t)> args{ADDR0, ADDR1, ADDR2};
    // Put the tiling placeholder before the tensor placeholder to verify selection by slot offset.
    aclrtPlaceHolderInfo placeholders[] = {{2 * sizeof(uint64_t), 3 * sizeof(uint64_t)}, {}};
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = args.data();
    launchArgs.argsSize = sizeof(args);
    launchArgs.placeHolderArray = placeholders;
    launchArgs.placeHolderNum = 2;

    ReportOpMallocInfo(launchArgs, opMemInfo);
    GlobalMockObject::verify();

    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 3UL);
    EXPECT_EQ(opMemInfo.uniqueAddrInfos.front().addr, ADDR2);
    EXPECT_EQ(opMemInfo.uniqueAddrInfos.front().length, 64UL);
}

TEST(MemoryDataCollect, report_op_malloc_info_reads_tiling_at_declared_byte_offset)
{
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER_CPP(&DeviceContext::NeedOverflowStatus).stubs().will(returnValue(false));

    constexpr uint32_t byteOffset = 1;
    uint8_t args[byteOffset + sizeof(uint64_t) + 32]{};
    const uint64_t address = ADDR2;
    std::memcpy(args + byteOffset, &address, sizeof(address));
    aclrtPlaceHolderInfo placeholder{byteOffset, byteOffset + sizeof(uint64_t)};
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = args;
    launchArgs.tilingAddrOffset = byteOffset;
    for (bool withPlaceholder : {true, false}) {
        launchArgs.argsSize = withPlaceholder ? sizeof(args) : placeholder.dataOffset;
        launchArgs.placeHolderArray = withPlaceholder ? &placeholder : nullptr;
        launchArgs.placeHolderNum = withPlaceholder ? 1 : 0;
        OpMemInfo opMemInfo;
        opMemInfo.tilingDataSize = withPlaceholder ? 0 : 32;
        ReportOpMallocInfo(launchArgs, opMemInfo);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 1UL);
        EXPECT_EQ(opMemInfo.uniqueAddrInfos.front().addr, address);
        EXPECT_EQ(opMemInfo.uniqueAddrInfos.front().length, 32UL);
    }
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_op_malloc_info_skips_empty_placeholder_ranges)
{
    MOCKER(ReportMalloc).expects(exactly(4));
    MOCKER(ReportMemset).expects(exactly(4));
    MOCKER_CPP(&DeviceContext::NeedOverflowStatus).stubs().will(returnValue(false));

    uint64_t args[]{ADDR0, ADDR1, 0, 0};
    aclrtPlaceHolderInfo placeholder{2 * sizeof(uint64_t), 3 * sizeof(uint64_t)};
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = args;
    launchArgs.argsSize = sizeof(args);
    launchArgs.placeHolderArray = &placeholder;
    launchArgs.placeHolderNum = 1;
    auto opMemInfo = CreateOpMemInfoFunc();
    ReportOpMallocInfo(launchArgs, opMemInfo);
    EXPECT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);

    args[2] = ADDR2;
    placeholder.dataOffset = sizeof(args);
    opMemInfo = CreateOpMemInfoFunc();
    ReportOpMallocInfo(launchArgs, opMemInfo);
    EXPECT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_op_malloc_info_skips_invalid_tiling_without_losing_tensors)
{
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER_CPP(&DeviceContext::NeedOverflowStatus).stubs().will(returnValue(true));

    uint64_t args[]{ADDR0, ADDR1, ADDR2, 0};
    constexpr uint32_t tilingSlot = 2 * sizeof(uint64_t);
    constexpr uint32_t dataOffset = 3 * sizeof(uint64_t);
    const aclrtPlaceHolderInfo invalidPlaceholders[] = {
        {sizeof(args), dataOffset},
        {sizeof(args) - 1, 2 * sizeof(uint64_t)},
        {tilingSlot, sizeof(args) + 1},
        {tilingSlot, sizeof(args)},
    };
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = args;
    launchArgs.argsSize = sizeof(args);
    launchArgs.placeHolderNum = 1;
    for (auto placeholder : invalidPlaceholders) {
        launchArgs.placeHolderArray = &placeholder;
        OpMemInfo opMemInfo = CreateOpMemInfoFunc();
        ReportOpMallocInfo(launchArgs, opMemInfo);
        EXPECT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);
    }

    launchArgs.placeHolderArray = nullptr;
    OpMemInfo opMemInfo = CreateOpMemInfoFunc();
    ReportOpMallocInfo(launchArgs, opMemInfo);
    EXPECT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_op_malloc_info_with_tiling_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // create regular tensor memInfo size with tiling
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    // create tensor addr
    rtArgsEx_t argsInfo {};
    std::string args = Serialize(ADDR0, ADDR1, ADDR2);
    argsInfo.args = const_cast<char *>(args.data());
    argsInfo.argsSize = args.size() + SIZE2;
    argsInfo.hasTiling = 1;
    argsInfo.tilingAddrOffset = sizeof(uint64_t) + sizeof(uint64_t);
    argsInfo.tilingDataOffset = args.size();

    ReportOpMallocInfo(&argsInfo, opMemInfo);
    GlobalMockObject::verify();

    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 3UL);
    // tiling 信息保存时被插入到最前面
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].addr, ADDR2);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].length, (SIZE2 + 31U) / 32U * 32U); // tiling size需要加31向上对齐到32字节
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].addr, ADDR0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[2].addr, ADDR1);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[2].length, SIZE1);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_launch_args_tiling_by_offset_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // 模拟 ArgsArray 路径：无 placeholder，但通过 tilingAddrOffset 指明 tiling 指针位置
    OpMemInfo opMemInfo = CreateOpMemInfoFunc();
    opMemInfo.tilingDataSize = SIZE2;
    // hostArgs 布局：[input0指针][input1指针][tiling指针]，tiling 在偏移 16 字节处
    std::string args = Serialize(ADDR0, ADDR1, ADDR2);
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = const_cast<char *>(args.data());
    launchArgs.argsSize = args.size();
    launchArgs.placeHolderArray = nullptr;
    launchArgs.placeHolderNum = 0;
    launchArgs.tilingAddrOffset = sizeof(uint64_t) * 2; // 第 3 个参数（偏移 16）

    ReportOpMallocInfo(launchArgs, opMemInfo);
    GlobalMockObject::verify();

    // 2 个 input + 1 个 tiling，tiling 插入到最前面
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 3UL);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].addr, ADDR2);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].length, (SIZE2 + 31U) / 32U * 32U);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].memInfoDesc, MemInfoDesc::TILING);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_launch_args_no_tiling_offset_expect_skip_tiling)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // 无 placeholder 且未填 tilingAddrOffset，即使 tilingDataSize 非零也不应上报 tiling
    OpMemInfo opMemInfo = CreateOpMemInfoFunc();
    opMemInfo.tilingDataSize = SIZE2;
    std::string args = Serialize(ADDR0, ADDR1);
    AclrtLaunchArgsInfo launchArgs{};
    launchArgs.hostArgs = const_cast<char *>(args.data());
    launchArgs.argsSize = args.size();
    launchArgs.placeHolderNum = 0;
    launchArgs.tilingAddrOffset = 0;

    ReportOpMallocInfo(launchArgs, opMemInfo);
    GlobalMockObject::verify();

    // 仅 2 个 input，无 tiling
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 2UL);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_empty_host_input_info_expect_get_zero_mem_size)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // create tensor memInfo with second ptr info map
    KernelContext::OpMemInfo opMemInfo{};
    opMemInfo.inputParamsAddrInfos.resize(2);
    opMemInfo.secondPtrAddrInfos.insert({0, {}});
    opMemInfo.secondPtrAddrInfos.insert({1, {}});
    // create tensor addr
    rtArgsEx_t argsInfo {};
    std::string args = Serialize(ADDR0, ADDR1);
    argsInfo.args = const_cast<char *>(args.data());
    argsInfo.argsSize = args.size();

    ReportOpMallocInfo(&argsInfo, opMemInfo);
    GlobalMockObject::verify();

    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 0UL);
}

TEST(MemoryDataCollect, report_op_malloc_info_with_shape_info_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();

    // create tensor memInfo with second ptr info map
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    // 插入两个二级指针，对应的index为0和1
    SecondPtrInfo secondPtrInfo{};
    secondPtrInfo.dtypeBytes = 2;
    opMemInfo.secondPtrAddrInfos.insert({0, secondPtrInfo});
    // create tensor addr
    rtArgsEx_t argsInfo {};
    // 第一个二级指针地址为1UL，第二个二级指针地址为
    std::vector<uint64_t> args{1UL, ADDR0, ADDR1};
    auto secondPtrInfos = CreateSecondPtrInfos();
    args.insert(args.end(), secondPtrInfos.begin(), secondPtrInfos.end());
    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);
    argsInfo.hostInputInfoNum = 1;
    // create host input infos
    auto hostInputInfos = CreateHostInputInfos();
    argsInfo.hostInputInfoPtr = const_cast<rtHostInputInfo_t*>(hostInputInfos.data());

    ReportOpMallocInfo(&argsInfo, opMemInfo);
    GlobalMockObject::verify();

    // 排布顺序为：二级指针/一级指针/二级指针中的一级指针/级指针中的一级指针
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 4UL);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].addr, 1UL);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[0].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].addr, ADDR0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[1].length, SIZE1);
    /// 二级指针中的一级指针信息
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[2].addr, 0x100);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[2].length, 12000000);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[3].addr, 0x200);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[3].length, 10000);
}

TEST(MemoryDataCollect, report_op_free_info_with_expect_get_correct_mem_info)
{
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(StubNotify));

    // create tensor memInfo with uniqueAddrInfos
    KernelContext::OpMemInfo opMemInfo;
    opMemInfo.uniqueAddrInfos.push_back({ADDR0, SIZE0, MemInfoSrc::EXTRA});
    opMemInfo.uniqueAddrInfos.push_back({ADDR1, SIZE1, MemInfoSrc::EXTRA});

    // report op free info
    g_received.clear();
    ReportOpFreeInfo(opMemInfo);
    std::string opFreeMsg = g_received;

    // report free manually
    g_received.clear();
    ReportFree(ADDR0, MemInfoSrc::EXTRA);
    ReportFree(ADDR1, MemInfoSrc::EXTRA);
    std::string manualFreeMsg = g_received;

    GlobalMockObject::verify();

    ASSERT_EQ(WithoutOrderIds(opFreeMsg), WithoutOrderIds(manualFreeMsg));
}

TEST(MemoryDataCollect, get_section_headers_from_dev_binary_with_null_data_expect_return_false)
{
    rtDevBinary_t binary {};
    std::map<std::string, Elf64_Shdr> headers;
    ASSERT_FALSE(GetSectionHeaders(binary, headers));
}

TEST(MemoryDataCollect, get_section_headers_from_dev_binary_with_invalid_elf_expect_return_false)
{
    rtDevBinary_t binary {};
    Buffer elf = {'1', '2', '3'};
    binary.data = elf.data();
    std::map<std::string, Elf64_Shdr> headers;
    ASSERT_FALSE(GetSectionHeaders(binary, headers));
}

TEST(MemoryDataCollect, get_section_headers_from_valid_elf_expect_return_true_and_get_correct_headers)
{
    rtDevBinary_t binary {};
    Buffer elf = CreateValidElf();
    binary.data = elf.data();
    binary.length = elf.size();
    std::map<std::string, Elf64_Shdr> headers;
    ASSERT_TRUE(GetSectionHeaders(binary, headers));
    ASSERT_NE(headers.find(".shstrtab"), headers.cend());
    ASSERT_NE(headers.find(".dummy"), headers.cend());
}

TEST(MemoryDataCollect, get_alloc_section_headers_expect_return_correct_headers)
{
    std::map<std::string, Elf64_Shdr> headers;
    Elf64_Shdr header {};
    headers.emplace(".nonalloc", header);
    header.sh_flags = SHF_ALLOC;
    header.sh_size = 100;
    headers.emplace(".alloc", header);
    auto allocHeaders = GetAllocSectionHeaders(headers);
    ASSERT_EQ(allocHeaders.size(), 1UL);
    ASSERT_TRUE(static_cast<bool>(allocHeaders[0].sh_flags & SHF_ALLOC));
}

TEST(MemoryDataCollect, report_sections_malloc_with_invalid_pcstart_addr_expect_report_nothing)
{
    ReportSectionsMalloc(0x00, {});
}

TEST(MemoryDataCollect, report_sections_malloc_with_valid_pcstart_addr_expect_report_correct)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));

    Elf64_Shdr header {};
    header.sh_flags = SHF_ALLOC;
    std::vector<Elf64_Shdr> allocHeaders(2, header);
    ReportSectionsMalloc(0x10, allocHeaders);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_sections_free_with_invalid_pcstart_addr_expect_report_nothing)
{
    ReportSectionsFree(0x00, {});
}

TEST(MemoryDataCollect, report_sections_free_with_valid_pcstart_addr_expect_report_correct)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));

    Elf64_Shdr header {};
    header.sh_flags = SHF_ALLOC;
    std::vector<Elf64_Shdr> allocHeaders(2, header);
    ReportSectionsFree(0x10, allocHeaders);
    GlobalMockObject::verify();
}

inline HcclCombinOpParam CreateHcclCombineOpParams(uint32_t rankId, uint32_t rankNum)
{
    HcclCombinOpParam opParam{};
    opParam.rankId = rankId;
    opParam.rankNum = rankNum;
    opParam.winSize = 200;
    for (size_t i = 0; i < opParam.rankNum; ++i) {
        opParam.windowsIn[i] = 0x100 * (i + 1);
        opParam.windowsOut[i] = 0x3100 * (i + 1);
    }
    return opParam;
}

inline std::pair<std::unique_ptr<HcclOpResParam>, std::vector<HcclRankRelationResV2>> CreateHcclOpResParam(
    uint32_t localUsrRankId, uint32_t rankSize) {
    std::unique_ptr<HcclOpResParam> opParam(new HcclOpResParam());
    opParam->localUsrRankId = localUsrRankId;
    opParam->rankSize = rankSize;
    opParam->winSize = 200;
    std::vector<HcclRankRelationResV2> rankRels(rankSize);
    for (size_t i = 0; i < rankSize; ++i) {
        rankRels[i].windowsIn = 0x100 * (i + 1);
        opParam->remoteRes[i].nextDevicePtr = reinterpret_cast<uint64_t>(&rankRels[i]);
    }
    return std::make_pair(std::move(opParam), std::move(rankRels));
}

TEST(MemoryDataCollect, report_mc2_op_malloc_with_adump_info_expect_get_correct_addr_info)
{
    ArgsManager::Instance().Clear();
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER(&rtMemcpyOrigin).stubs().will(invoke(RtMemcpyStubFunc));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(GetDeviceOriginStub));
    MOCKER(&aclrtMallocHostImplOrigin).stubs().will(invoke(AclrtMallocHostStub));
    MOCKER(&aclrtFreeHostImplOrigin).stubs().will(invoke(AclrtFreeHostStub));
    MOCKER(&rtMallocHostOrigin).stubs().will(invoke(RtMallocHostStubFunc));
    MOCKER(&rtFreeHostOrigin).stubs().will(invoke(RtFreeHostStubFunc));
    // SetSocVersion需在aclrtGetDeviceImplOrigin桩函数设置之后，保证Local()解析到的deviceId与读取时一致
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    opMemInfo.hasMc2Ctx = true;
    // create tensor addr
    rtArgsEx_t argsInfo {};
    uint32_t rankNum = RandNum(4, 8);
    uint32_t rankId = g_testMc2DevId;
    HcclCombinOpParam opParam = CreateHcclCombineOpParams(rankId, rankNum);
    uint64_t mc2ContextAddr = reinterpret_cast<uint64_t>(&opParam);
    std::vector<uint64_t> args{mc2ContextAddr, 0x256};

    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);

    ReportOpMallocInfo(&argsInfo, opMemInfo);

    /// 排布顺序：windowsIn/windowsOut/.../二级指针/一级指针
    size_t windowsNum = 2;
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 2 + 2 * rankNum);
    size_t baseIdx = 0;
    for (size_t i = 0; i < rankNum; ++i) {
        baseIdx = i * windowsNum;
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].addr, opParam.windowsIn[i]);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].memInfoSrc, MemInfoSrc::EXTRA);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx + 1].addr, opParam.windowsOut[i]);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx + 1].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].memInfoSrc, MemInfoSrc::EXTRA);
    }
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankNum * windowsNum].addr, mc2ContextAddr);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankNum * windowsNum].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankNum * windowsNum + 1].addr, 0x256);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankNum * windowsNum + 1].length, SIZE1);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_mc2_op_malloc_with_no_adump_info_expect_get_correct_addr_info)
{
    ArgsManager::Instance().Clear();
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    ArgsManager::Instance().SetThroughAdumpFlag(false);
    MOCKER(&rtMemcpyOrigin).stubs().will(invoke(RtMemcpyStubFunc));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(invoke(GetDeviceOriginStub));
    MOCKER(&aclrtMallocHostImplOrigin).stubs().will(invoke(AclrtMallocHostStub));
    MOCKER(&aclrtFreeHostImplOrigin).stubs().will(invoke(AclrtFreeHostStub));
    MOCKER(&rtMallocHostOrigin).stubs().will(invoke(RtMallocHostStubFunc));
    MOCKER(&rtFreeHostOrigin).stubs().will(invoke(RtFreeHostStubFunc));
    // SetSocVersion需在aclrtGetDeviceImplOrigin桩函数设置之后，保证Local()解析到的deviceId与读取时一致
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    opMemInfo.hasMc2Ctx = true;
    // create tensor addr
    rtArgsEx_t argsInfo {};
    uint32_t rankNum = RandNum(4, 8);
    uint32_t rankId = g_testMc2DevId;
    HcclCombinOpParam opParam = CreateHcclCombineOpParams(rankId, rankNum);
    uint64_t mc2ContextAddr = reinterpret_cast<uint64_t>(&opParam);
    std::vector<uint64_t> args{mc2ContextAddr, 0x256};

    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);

    ReportOpMallocInfo(&argsInfo, opMemInfo);

    /// 排布顺序：windowsIn/windowsOut/.../一级指针
    size_t windowsNum = 2;
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), 1 + windowsNum * rankNum - windowsNum);
    for (size_t i = 0; i < rankNum; ++i) {
        size_t baseIdx = 0;
        if (i < rankId) {
            baseIdx = i * windowsNum;
        } else if (i == rankId) {
            continue;
        } else {
            baseIdx = i * windowsNum - windowsNum;
        }
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].addr, opParam.windowsIn[i]);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].memInfoSrc, MemInfoSrc::BYPASS);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx + 1].addr, opParam.windowsOut[i]);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx + 1].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[baseIdx].memInfoSrc, MemInfoSrc::BYPASS);
    }
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[windowsNum * rankNum - windowsNum].addr, 0x256);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[windowsNum * rankNum - windowsNum].length, SIZE1);
    GlobalMockObject::verify();

}

TEST(MemoryDataCollect, report_mc2_op_malloc_910c_with_adump_info_expect_get_correct_addr_info) {
    ArgsManager::Instance().Clear();
    DeviceContext::Local().SetSocVersion("Ascend910_9391");
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtMallocHostImplOrigin).stubs().will(invoke(AclrtMallocHostStub));
    MOCKER(&aclrtFreeHostImplOrigin).stubs().will(invoke(AclrtFreeHostStub));
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    opMemInfo.hasMc2Ctx = true;
    rtArgsEx_t argsInfo{};
    uint32_t rankSize = RandNum(4, 8);
    uint32_t localUsrRankId = g_testMc2DevId;
    auto opRes = CreateHcclOpResParam(localUsrRankId, rankSize);
    auto &opParam = opRes.first;
    auto &rankRels = opRes.second;
    uint64_t mc2ContextAddr = reinterpret_cast<uint64_t>(opParam.get());
    std::vector<uint64_t> args{mc2ContextAddr, 0x256};

    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);

    ReportOpMallocInfo(&argsInfo, opMemInfo);

    /// 经过adump接口时不下发自身卡的共享内存，910C每个rank仅上报windowsIn；ProcessMc2CtxAddr返回true会缓存mc2_context地址
    /// 排布顺序：windowsIn[0]/windowsIn[1]/.../windowsIn[rankSize-1]/mc2_context/0x256
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), rankSize + 2);
    for (size_t i = 0; i < rankSize; ++i) {
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[i].addr, rankRels[i].windowsIn);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[i].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[i].memInfoSrc, MemInfoSrc::EXTRA);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[i].memInfoDesc, MemInfoDesc::HCCL_MC2_CONTEXT);
    }
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize].addr, mc2ContextAddr);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize + 1].addr, 0x256);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize + 1].length, SIZE1);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_mc2_op_malloc_910c_without_adump_info_expect_get_correct_addr_info) {
    ArgsManager::Instance().Clear();
    ArgsManager::Instance().SetThroughAdumpFlag(false);
    DeviceContext::Local().SetSocVersion("Ascend910_9391");
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtMallocHostImplOrigin).stubs().will(invoke(AclrtMallocHostStub));
    MOCKER(&aclrtFreeHostImplOrigin).stubs().will(invoke(AclrtFreeHostStub));
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    opMemInfo.hasMc2Ctx = true;
    rtArgsEx_t argsInfo{};
    uint32_t rankSize = RandNum(4, 8);
    uint32_t localUsrRankId = g_testMc2DevId;
    auto opRes = CreateHcclOpResParam(localUsrRankId, rankSize);
    auto &opParam = opRes.first;
    auto &rankRels = opRes.second;
    uint64_t mc2ContextAddr = reinterpret_cast<uint64_t>(opParam.get());
    std::vector<uint64_t> args{mc2ContextAddr, 0x256};

    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);

    ReportOpMallocInfo(&argsInfo, opMemInfo);

    /// 未经过adump接口时跳过localUsrRankId，ProcessMc2CtxAddr返回false不缓存mc2_context地址
    /// 排布顺序：windowsIn(跳过localUsrRankId)/.../0x256
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), rankSize);
    size_t idx = 0;
    for (size_t i = 0; i < rankSize; ++i) {
        if (i == localUsrRankId) {
            continue;
        }
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].addr, rankRels[i].windowsIn);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].memInfoSrc, MemInfoSrc::BYPASS);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].memInfoDesc, MemInfoDesc::HCCL_MC2_CONTEXT);
        idx++;
    }
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize - 1].addr, 0x256);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize - 1].length, SIZE1);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, report_mc2_op_malloc_910c_with_null_next_device_ptr_expect_skip_rank) {
    ArgsManager::Instance().Clear();
    DeviceContext::Local().SetSocVersion("Ascend910_9391");
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(ReportMalloc).stubs();
    MOCKER(ReportMemset).stubs();
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtMallocHostImplOrigin).stubs().will(invoke(AclrtMallocHostStub));
    MOCKER(&aclrtFreeHostImplOrigin).stubs().will(invoke(AclrtFreeHostStub));
    KernelContext::OpMemInfo opMemInfo = CreateOpMemInfo();
    opMemInfo.hasMc2Ctx = true;
    rtArgsEx_t argsInfo{};
    uint32_t rankSize = RandNum(4, 8);
    uint32_t localUsrRankId = g_testMc2DevId;
    auto opRes = CreateHcclOpResParam(localUsrRankId, rankSize);
    auto &opParam = opRes.first;
    auto &rankRels = opRes.second;
    // 选取一个非本地rank将其nextDevicePtr置0，期望该rank被跳过
    uint32_t nullRank = (localUsrRankId + 1) % rankSize;
    opParam->remoteRes[nullRank].nextDevicePtr = 0U;
    uint64_t mc2ContextAddr = reinterpret_cast<uint64_t>(opParam.get());
    std::vector<uint64_t> args{mc2ContextAddr, 0x256};

    argsInfo.args = args.data();
    argsInfo.argsSize = args.size() * sizeof(args[0]);

    ReportOpMallocInfo(&argsInfo, opMemInfo);

    /// adump场景不跳过localUsrRankId，但nextDevicePtr为0的rank被跳过
    /// 排布顺序：windowsIn(跳过nullRank)/.../mc2_context/0x256
    ASSERT_EQ(opMemInfo.uniqueAddrInfos.size(), rankSize + 1);
    size_t idx = 0;
    for (size_t i = 0; i < rankSize; ++i) {
        if (i == nullRank) {
            continue;
        }
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].addr, rankRels[i].windowsIn);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].length, 200);
        ASSERT_EQ(opMemInfo.uniqueAddrInfos[idx].memInfoSrc, MemInfoSrc::EXTRA);
        idx++;
    }
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize - 1].addr, mc2ContextAddr);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize - 1].length, SIZE0);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize].addr, 0x256);
    ASSERT_EQ(opMemInfo.uniqueAddrInfos[rankSize].length, SIZE1);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, get_mc2_addr_infos_from_arg_addr_with_unsupported_soc_expect_empty) {
    ArgsManager::Instance().Clear();
    const std::string previousSoc = DeviceContext::Local().GetSocVersion();
    // 不支持的系列不能按 910B/93 布局读取参数，避免错误分支返回空而掩盖误判。
    MOCKER(&aclrtMallocHostImplOrigin).expects(never());
    MOCKER(&aclrtMemcpyImplOrigin).expects(never());
    HcclCombinOpParam opParam = CreateHcclCombineOpParams(0, 4);
    for (const auto *soc : {"Ascend310P3", "Ascend950PR_9589", "Ascend950PR_958x", "Ascend950DT_959x", "UnknownSoc"}) {
        SCOPED_TRACE(soc);
        DeviceContext::Local().SetSocVersion(soc);
        auto addrs = ArgsManager::Instance().GetMc2AddrInfosFromArgAddr(reinterpret_cast<uint64_t>(&opParam));
        EXPECT_TRUE(addrs.empty());
    }
    DeviceContext::Local().SetSocVersion(previousSoc);
    GlobalMockObject::verify();
}

TEST(MemoryDataCollect, memory_manage_process_mstx_heap_mem_expect_success)
{
    MemoryManage::Instance().Reset();
    MemoryManage::AddrsSet addrsSet;
    addrsSet.insert({0x100, 100});
    addrsSet.insert({0x200, 100});
    KernelContext::AddrInfo addrInfo1{0x164, 156, MemInfoSrc::MSTX_HEAP};
    MemoryManage::Instance().ProcessMstxHeapMem(addrsSet, addrInfo1);
    ASSERT_EQ(addrsSet.size(), 2);
    KernelContext::AddrInfo addrInfo2{0x200, 100, MemInfoSrc::MSTX_HEAP};
    MemoryManage::Instance().ProcessMstxHeapMem(addrsSet, addrInfo2);
    ASSERT_EQ(addrsSet.size(), 1);
    KernelContext::AddrInfo addrInfo3{0x120, 50, MemInfoSrc::MSTX_HEAP};
    MemoryManage::Instance().ProcessMstxHeapMem(addrsSet, addrInfo3);
    ASSERT_EQ(addrsSet.size(), 2);
    std::vector<HostMemoryInfo> vecInfo = SetToVec(addrsSet);
    ASSERT_EQ(vecInfo[0].addr, 0x100);
    ASSERT_EQ(vecInfo[0].size, 32);
    ASSERT_EQ(vecInfo[1].addr, 0x120 + 50);
    ASSERT_EQ(vecInfo[1].size, 18);
    MemoryManage::Instance().Reset();
}

TEST(PeerAccessState, SnapshotTracksAuthorizedDeviceAndCurrentAllocation) {
    constexpr int32_t accessor = 510;
    constexpr int32_t peer = 511;
    auto &relations = PeerAccessState::Instance();
    auto &memory = MemoryManage::Instance(peer);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x9000, MemInfoSrc::ACL, 128);

    EXPECT_TRUE(relations.Snapshot(accessor).empty());
    relations.Apply(accessor, peer, PeerAccessOp::ENABLE);
    auto first = relations.Snapshot(accessor);
    ASSERT_EQ(first.size(), 1);
    EXPECT_EQ(first[0].deviceId, peer);
    EXPECT_EQ(first[0].addr, 0x9000);
    EXPECT_EQ(first[0].size, 128);

    memory.SetPermission(0x9000, 128, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
    auto permissionSnapshot = relations.Snapshot(accessor);
    ASSERT_EQ(permissionSnapshot.size(), 1);
    EXPECT_EQ(permissionSnapshot[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);

    memory.CacheMemory<MemoryOpType::FREE>(0x9000, MemInfoSrc::ACL);
    EXPECT_TRUE(relations.Snapshot(accessor).empty());
    EXPECT_EQ(first[0].addr, 0x9000); // 旧 kernel 的快照不随 FREE 改写。
    relations.Apply(accessor, peer, PeerAccessOp::DISABLE);
    relations.Apply(accessor, peer, PeerAccessOp::RESET);
}

TEST(PeerAccessState, DisableAndResetOnlyRemoveAffectedDirections) {
    constexpr int32_t a = 520;
    constexpr int32_t b = 521;
    constexpr int32_t c = 522;
    auto &relations = PeerAccessState::Instance();
    MemoryManage::Instance(b).CacheMemory<MemoryOpType::MALLOC>(0xa000, MemInfoSrc::ACL, 64);
    MemoryManage::Instance(c).CacheMemory<MemoryOpType::MALLOC>(0xb000, MemInfoSrc::ACL, 64);
    relations.Apply(a, b, PeerAccessOp::ENABLE);
    relations.Apply(a, c, PeerAccessOp::ENABLE);
    relations.Apply(c, b, PeerAccessOp::ENABLE);
    ASSERT_EQ(relations.Snapshot(a).size(), 2);

    relations.Apply(a, b, PeerAccessOp::DISABLE);
    ASSERT_EQ(relations.Snapshot(a).size(), 1);
    EXPECT_EQ(relations.Snapshot(a)[0].deviceId, c);
    ASSERT_EQ(relations.Snapshot(c).size(), 1);
    relations.Apply(b, -1, PeerAccessOp::RESET);
    EXPECT_TRUE(relations.Snapshot(c).empty());
    ASSERT_EQ(relations.Snapshot(a).size(), 1);
    relations.Apply(a, -1, PeerAccessOp::RESET);
    EXPECT_TRUE(relations.Snapshot(a).empty());
    MemoryManage::Instance(b).CacheMemory<MemoryOpType::FREE>(0xa000, MemInfoSrc::ACL);
    MemoryManage::Instance(c).CacheMemory<MemoryOpType::FREE>(0xb000, MemInfoSrc::ACL);
}

TEST(PeerAccessState, SnapshotDuringPeerAllocationUpdates) {
    constexpr int32_t accessor = 530;
    constexpr int32_t peer = 531;
    auto &relations = PeerAccessState::Instance();
    auto &memory = MemoryManage::Instance(peer);
    relations.Apply(accessor, peer, PeerAccessOp::ENABLE);
    std::thread writer([&memory] {
        for (int i = 0; i < 200; ++i) {
            memory.CacheMemory<MemoryOpType::MALLOC>(0xc000, MemInfoSrc::ACL, 64);
            memory.CacheMemory<MemoryOpType::FREE>(0xc000, MemInfoSrc::ACL);
        }
    });
    for (int i = 0; i < 200; ++i) {
        const auto snapshot = relations.Snapshot(accessor);
        EXPECT_LE(snapshot.size(), 1);
        if (!snapshot.empty()) {
            EXPECT_EQ(snapshot[0].addr, 0xc000);
            EXPECT_EQ(snapshot[0].size, 64);
            EXPECT_EQ(snapshot[0].deviceId, peer);
        }
    }
    writer.join();
    EXPECT_TRUE(relations.Snapshot(accessor).empty());
    relations.Apply(accessor, peer, PeerAccessOp::RESET);
}

TEST(MemoryDataCollect, memory_manage_extract_extra_mem_expect_success)
{
    MemoryManage::Instance().Reset();
    std::set<KernelContext::AddrInfo> addrsSet;
    addrsSet.insert({0x100, 100, MemInfoSrc::RT});
    addrsSet.insert({0x200, 100, MemInfoSrc::EXTRA});
    addrsSet.insert({0x300, 100, MemInfoSrc::HAL});
    addrsSet.insert({0x400, 100, MemInfoSrc::EXTRA});
    addrsSet.insert({0x500, 100, MemInfoSrc::ACL});
    addrsSet.insert({0x600, 100, MemInfoSrc::EXTRA});
    addrsSet.insert({0x700, 100, MemInfoSrc::MSTX_HEAP});
    addrsSet.insert({0x800, 100, MemInfoSrc::BYPASS});
    addrsSet.insert({0x900, 100, MemInfoSrc::MSTX_REGION});
    addrsSet.insert({0x1000, 100, MemInfoSrc::BYPASS});
    addrsSet.insert({0x1100, 100, MemInfoSrc::MANUAL});
    MemoryManage::AddrsVec extrAddrs = MemoryManage::Instance().ExtractValidMems(addrsSet);
    ASSERT_EQ(extrAddrs.size(), 6);
    ASSERT_EQ(extrAddrs[0].addr, 0x200);
    ASSERT_EQ(extrAddrs[1].addr, 0x400);
    ASSERT_EQ(extrAddrs[2].addr, 0x600);
    ASSERT_EQ(extrAddrs[3].addr, 0x800);
    ASSERT_EQ(extrAddrs[4].addr, 0x1000);
    ASSERT_EQ(extrAddrs[5].addr, 0x1100);
    MemoryManage::Instance().Reset();
}

TEST(MemoryDataCollect, memory_manage_extract_rt_mem_expect_success)
{
    MemoryManage::Instance().Reset();
    std::set<KernelContext::AddrInfo> addrsSet;
    addrsSet.insert({0x100, 100, MemInfoSrc::RT});
    addrsSet.insert({0x200, 100, MemInfoSrc::ACL});
    addrsSet.insert({0x200, 100, MemInfoSrc::MSTX_HEAP});
    addrsSet.insert({0x300, 100, MemInfoSrc::RT});
    addrsSet.insert({0x400, 100, MemInfoSrc::BYPASS});
    addrsSet.insert({0x500, 100, MemInfoSrc::MSTX_REGION});
    addrsSet.insert({0x600, 100, MemInfoSrc::BYPASS});
    addrsSet.insert({0x700, 100, MemInfoSrc::MANUAL});
    MemoryManage::AddrsVec extrAddrs = MemoryManage::Instance().ExtractValidMems(addrsSet);
    ASSERT_EQ(extrAddrs.size(), 6);
    ASSERT_EQ(extrAddrs[0].addr, 0x400);
    ASSERT_EQ(extrAddrs[1].addr, 0x500);
    ASSERT_EQ(extrAddrs[2].addr, 0x600);
    ASSERT_EQ(extrAddrs[3].addr, 0x700);
    ASSERT_EQ(extrAddrs[4].addr, 0x100);
    ASSERT_EQ(extrAddrs[5].addr, 0x300);
    MemoryManage::Instance().Reset();
}

TEST(MemoryDataCollect, memory_manage_merge_rt_mem_expect_success)
{
    MemoryManage::Instance().Reset();
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x400, MemInfoSrc::MSTX_REGION, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x100, MemInfoSrc::RT, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x200, MemInfoSrc::ACL, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x110, MemInfoSrc::RT, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x300, MemInfoSrc::BYPASS, 256);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x600, MemInfoSrc::BYPASS, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x200, MemInfoSrc::MSTX_HEAP, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x600, MemInfoSrc::RT, 100);
    MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x500, MemInfoSrc::MANUAL, 256);
    MemoryManage::AddrsVec extrAddrs = MemoryManage::Instance().MergeHostMems();
    ASSERT_EQ(extrAddrs.size(), 9);
    ASSERT_EQ(extrAddrs[0].addr, 0x100);
    ASSERT_EQ(extrAddrs[0].size, 116);
    ASSERT_EQ(extrAddrs[1].addr, 0x300);
    ASSERT_EQ(extrAddrs[1].size, 356);
    ASSERT_EQ(extrAddrs[2].addr, 0x500);
    ASSERT_EQ(extrAddrs[2].size, 356);
    for (size_t i = 3; i < extrAddrs.size(); ++i) {
        ASSERT_EQ(extrAddrs[i].addr, 0);
        ASSERT_EQ(extrAddrs[i].size, 0);
    }
    MemoryManage::Instance().Reset();
}

// 950 在线快照：每个测试使用专属设备号，退出时清理，支持单独过滤和重复运行。
class PeerOnlineSnapshot : public testing::Test {
protected:
    static constexpr int32_t A = 610, B = 611, C = 612;
    PeerAccessState &state = PeerAccessState::Instance();
    void SetUp() override { Clear(); }
    void TearDown() override { Clear(); }
    void Clear() {
        for (int32_t dev : {A, B, C}) {
            state.Apply(dev, -1, PeerAccessOp::RESET);
            MemoryManage::Instance(dev).Reset();
        }
    }
};

constexpr int32_t PeerOnlineSnapshot::A;
constexpr int32_t PeerOnlineSnapshot::B;
constexpr int32_t PeerOnlineSnapshot::C;

TEST_F(PeerOnlineSnapshot, ExplicitDirectionsAreNotTransitiveOrReflexive) {
    for (int32_t dev : {A, B, C}) {
        MemoryManage::Instance(dev).CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 64);
    }
    state.Apply(A, B, PeerAccessOp::ENABLE);
    state.Apply(A, B, PeerAccessOp::ENABLE);
    state.Apply(B, C, PeerAccessOp::ENABLE);
    state.Apply(A, A, PeerAccessOp::ENABLE);
    state.Apply(A, -1, PeerAccessOp::ENABLE);
    auto a = state.Snapshot(A);
    ASSERT_EQ(a.size(), 1);
    EXPECT_EQ(a[0].deviceId, B);
    EXPECT_TRUE(state.Snapshot(C).empty());
    state.Apply(B, A, PeerAccessOp::ENABLE);
    ASSERT_EQ(state.Snapshot(B).size(), 2);
    state.Apply(A, B, PeerAccessOp::DISABLE);
    state.Apply(A, B, PeerAccessOp::DISABLE);
    EXPECT_TRUE(state.Snapshot(A).empty());
    EXPECT_EQ(state.Snapshot(B).size(), 2);
}

TEST_F(PeerOnlineSnapshot, ReusedAddressGetsNewSizeAndPermissionButOldSnapshotIsImmutable) {
    auto &memory = MemoryManage::Instance(B);
    state.Apply(A, B, PeerAccessOp::ENABLE);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 128);
    auto old = state.Snapshot(A);
    memory.CacheMemory<MemoryOpType::FREE>(0x1000, MemInfoSrc::ACL);
    EXPECT_TRUE(state.Snapshot(A).empty());
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 32);
    memory.SetPermission(0x1000, 32, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_WRITE);
    auto current = state.Snapshot(A);
    ASSERT_EQ(current.size(), 1);
    EXPECT_EQ(current[0].size, 32);
    EXPECT_EQ(current[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_WRITE);
    ASSERT_EQ(old.size(), 1);
    EXPECT_EQ(old[0].size, 128);
    EXPECT_EQ(old[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_DEFAULT);
    state.Apply(A, B, PeerAccessOp::DISABLE);
    EXPECT_TRUE(state.Snapshot(A).empty());
    state.Apply(A, B, PeerAccessOp::ENABLE);
    EXPECT_EQ(state.Snapshot(A).size(), 1);
    state.Apply(B, -1, PeerAccessOp::RESET);
    EXPECT_TRUE(state.Snapshot(A).empty());
    EXPECT_EQ(current[0].size, 32);
}

TEST_F(PeerOnlineSnapshot, SourcePriorityAndZeroEntriesMatchOnlineMemoryRules) {
    auto &memory = MemoryManage::Instance(B);
    state.Apply(A, B, PeerAccessOp::ENABLE);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 64);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x2000, MemInfoSrc::RT, 64);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x3000, MemInfoSrc::MANUAL, 32);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x4000, MemInfoSrc::BYPASS, 32);
    memory.CacheMemory<MemoryOpType::MALLOC>(0, MemInfoSrc::ACL, 64);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x5000, MemInfoSrc::ACL, 0);
    auto ordinary = state.Snapshot(A);
    ASSERT_EQ(ordinary.size(), 4);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x6000, MemInfoSrc::EXTRA, 16);
    auto extra = state.Snapshot(A);
    ASSERT_EQ(extra.size(), 3);
    std::set<uint64_t> addresses;
    for (const auto &range : extra) {
        addresses.insert(range.addr);
    }
    EXPECT_EQ(addresses, (std::set<uint64_t>{0x3000, 0x4000, 0x6000}));
}

TEST_F(PeerOnlineSnapshot, MstxHeapRemovesBackingAndKeepsLogicalRegionsAndPermissions) {
    auto &memory = MemoryManage::Instance(B);
    state.Apply(A, B, PeerAccessOp::ENABLE);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 256);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::MSTX_HEAP, 256);
    memory.CacheMemory<MemoryOpType::MALLOC>(0x1040, MemInfoSrc::MSTX_REGION, 64);
    memory.SetPermission(0x1040, 64, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
    auto ranges = state.Snapshot(A);
    ASSERT_EQ(ranges.size(), 1);
    EXPECT_EQ(ranges[0].addr, 0x1040);
    EXPECT_EQ(ranges[0].size, 64);
    EXPECT_EQ(ranges[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
}

TEST_F(PeerOnlineSnapshot, ConditionVariableOrdersAllocationSnapshotPermissionFreeAndRevocation) {
    std::mutex mutex;
    std::condition_variable cv;
    int stage = 0;
    auto advance = [&](int value) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stage = value;
        }
        cv.notify_all();
    };
    auto wait = [&](int value) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return stage >= value; });
    };
    std::thread owner([&] {
        auto &memory = MemoryManage::Instance(B);
        memory.CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 64);
        state.Apply(A, B, PeerAccessOp::ENABLE);
        advance(1);
        wait(2);
        memory.SetPermission(0x1000, 64, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
        advance(3);
        wait(4);
        memory.CacheMemory<MemoryOpType::FREE>(0x1000, MemInfoSrc::ACL);
        state.Apply(A, B, PeerAccessOp::DISABLE);
        advance(5);
    });
    wait(1);
    auto first = state.Snapshot(A);
    advance(2);
    wait(3);
    auto second = state.Snapshot(A);
    advance(4);
    wait(5);
    auto last = state.Snapshot(A);
    owner.join(); // 所有致命断言均在 join 后，失败也不会遗留 joinable 线程。
    ASSERT_EQ(first.size(), 1);
    ASSERT_EQ(second.size(), 1);
    EXPECT_EQ(first[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_DEFAULT);
    EXPECT_EQ(second[0].permission, MstxAPI::MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
    EXPECT_TRUE(last.empty());
}

TEST(PeerOnlineProcess, ExecChildStartsWithoutParentAuthorizationOrAllocations) {
    constexpr int32_t A = 660, B = 661;
    auto &state = PeerAccessState::Instance();
    if (std::getenv("MSOPS_PEER_SNAPSHOT_EXEC_CHILD") != nullptr) {
        EXPECT_TRUE(state.Snapshot(A).empty());
        EXPECT_TRUE(MemoryManage::Instance(B).SnapshotOnlineRanges().empty());
        return;
    }
    MemoryManage::Instance(B).CacheMemory<MemoryOpType::MALLOC>(0x1000, MemInfoSrc::ACL, 64);
    state.Apply(A, B, PeerAccessOp::ENABLE);
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        setenv("MSOPS_PEER_SNAPSHOT_EXEC_CHILD", "1", 1);
        execl("/proc/self/exe", "injectionTest",
            "--gtest_filter=PeerOnlineProcess.ExecChildStartsWithoutParentAuthorizationOrAllocations", nullptr);
        _exit(127);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
    EXPECT_EQ(state.Snapshot(A).size(), 1);
    state.Apply(A, -1, PeerAccessOp::RESET);
    MemoryManage::Instance(B).CacheMemory<MemoryOpType::FREE>(0x1000, MemInfoSrc::ACL);
}

namespace {
std::vector<KernelContext::AddrInfo> reportedSnapshotAllocations;
bool snapshotThroughAdump;
void CaptureSnapshotAllocation(uint64_t addr, uint64_t size, MemInfoSrc src, MemInfoDesc desc, uint64_t paramsNo)
{
    reportedSnapshotAllocations.push_back({addr, size, src, desc, paramsNo});
}
} // namespace

class MemorySnapshotReport : public testing::Test {
protected:
    void SetUp() override
    {
        reportedSnapshotAllocations.clear();
        snapshotThroughAdump = false;
        MOCKER(ReportMalloc).stubs().will(invoke(CaptureSnapshotAllocation));
        MOCKER(ReportMemset).stubs();
        MOCKER(&ArgsManager::GetMc2AddrInfosFromArgAddr).stubs()
            .will(returnValue(std::vector<KernelContext::AddrInfo>{}));
        MOCKER(&ArgsManager::GetThroughAdumpFlag).stubs().will(invoke(+[](ArgsManager *) {
            return snapshotThroughAdump;
        }));
        KernelContext::Instance().ClearArgsInfo();
    }
    void TearDown() override
    {
        KernelContext::Instance().ClearArgsInfo();
        GlobalMockObject::verify();
    }
    void ExpectAllocation(size_t index, uint64_t addr, uint64_t size, uint64_t paramsNo,
        MemInfoDesc desc = MemInfoDesc::INPUT)
    {
        ASSERT_LT(index, reportedSnapshotAllocations.size());
        const auto &allocation = reportedSnapshotAllocations[index];
        EXPECT_EQ(allocation.addr, addr);
        EXPECT_EQ(allocation.length, size);
        EXPECT_EQ(allocation.memInfoSrc, MemInfoSrc::EXTRA);
        EXPECT_EQ(allocation.memInfoDesc, desc);
        EXPECT_EQ(allocation.paramsNo, paramsNo);
    }
};

TEST_F(MemorySnapshotReport, ReportUsesSnapshotMc2FlagAfterLiveContextWasCleared)
{
    uint64_t slots[]{0x111000, 0x222000};
    rtArgsEx_t args{};
    args.args = slots;
    args.argsSize = sizeof(slots);
    KernelContext::OpMemInfo snapshot;
    snapshot.hasMc2Ctx = true;
    snapshot.inputParamsAddrInfos = {{0, 64, MemInfoSrc::EXTRA, MemInfoDesc::HCCL_MC2_CONTEXT, 0},
        {0, 128, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, 2}};
    ReportOpMallocInfo(&args, snapshot);
    ASSERT_EQ(snapshot.uniqueAddrInfos.size(), 1);
    EXPECT_EQ(snapshot.uniqueAddrInfos[0].addr, slots[1]);
    EXPECT_EQ(snapshot.uniqueAddrInfos[0].paramsNo, 1);
    ASSERT_EQ(reportedSnapshotAllocations.size(), 1);
    ExpectAllocation(0, slots[1], 128, 1);
}

TEST_F(MemorySnapshotReport, ReportOrdinarySnapshotIgnoresLiveMc2Flag)
{
    KernelContext::Instance().GetOpMemInfo().hasMc2Ctx = true;
    uint64_t slots[]{0x333000};
    rtArgsEx_t args{};
    args.args = slots;
    args.argsSize = sizeof(slots);
    KernelContext::OpMemInfo snapshot;
    snapshot.inputParamsAddrInfos = {{0, 64, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, 1}};
    ReportOpMallocInfo(&args, snapshot);
    ASSERT_EQ(snapshot.uniqueAddrInfos.size(), 1);
    EXPECT_EQ(snapshot.uniqueAddrInfos[0].addr, slots[0]);
    EXPECT_EQ(snapshot.uniqueAddrInfos[0].paramsNo, 1);
    ASSERT_EQ(reportedSnapshotAllocations.size(), 1);
    ExpectAllocation(0, slots[0], 64, 1);
}

// 使用真实 parser 的 MC2 编号约定：隐藏 context 为 0，普通参数从签名中的 1 基序号换算。
TEST_F(MemorySnapshotReport, SkippedSlotsAndAdumpContextPreserveReportingFields)
{
    uint64_t slots[]{0x999000, 0x111000, 0x222000};
    snapshotThroughAdump = true;
    for (uint32_t skipNum : {0U, 1U}) {
        reportedSnapshotAllocations.clear();
        rtArgsEx_t args{};
        args.args = skipNum == 0 ? slots + 1 : slots;
        args.argsSize = (2 + skipNum) * sizeof(uint64_t);
        KernelContext::OpMemInfo snapshot;
        snapshot.skipNum = skipNum;
        snapshot.hasMc2Ctx = true;
        snapshot.inputParamsAddrInfos = {{0, 64, MemInfoSrc::EXTRA, MemInfoDesc::HCCL_MC2_CONTEXT, 0},
            {0, 128, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, 2 + skipNum}};
        ReportOpMallocInfo(&args, snapshot);
        ASSERT_EQ(reportedSnapshotAllocations.size(), 2);
        ExpectAllocation(0, slots[1], 64, 0, MemInfoDesc::HCCL_MC2_CONTEXT);
        ExpectAllocation(1, slots[2], 128, 1);
    }
}

TEST_F(MemorySnapshotReport, ParameterNumbersAtOrBelowHiddenSlotsRemainUnnumbered)
{
    uint64_t slots[]{0x999000, 0x111000, 0x222000};
    rtArgsEx_t args{};
    args.args = slots;
    args.argsSize = sizeof(slots);
    for (uint64_t paramsNo : {0U, 1U, 2U}) {
        reportedSnapshotAllocations.clear();
        KernelContext::OpMemInfo snapshot;
        snapshot.skipNum = 1;
        snapshot.hasMc2Ctx = true;
        snapshot.inputParamsAddrInfos = {{0, 64, MemInfoSrc::EXTRA, MemInfoDesc::HCCL_MC2_CONTEXT, 0},
            {0, 128, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, paramsNo}};
        ReportOpMallocInfo(&args, snapshot);
        ASSERT_EQ(reportedSnapshotAllocations.size(), 1);
        ExpectAllocation(0, slots[2], 128, 0);
    }
}

TEST_F(MemorySnapshotReport, RejectsInputSlotsOutsideDeclaredBufferAndAcceptsExactEnd)
{
    // 第三个槽物理存在，但不在声明的 argsSize 内；不能将其作为有效参数上报。
    uint64_t slots[]{0x111000, 0x222000, 0x333000};
    rtArgsEx_t args{};
    args.args = slots;
    args.argsSize = 2 * sizeof(uint64_t);
    for (const auto &bounds : {std::pair<uint32_t, uint32_t>{3, 0}, {2, 1}, {1, 2}}) {
        KernelContext::OpMemInfo snapshot;
        snapshot.skipNum = bounds.first;
        snapshot.inputParamsAddrInfos.resize(bounds.second, {0, 64, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, 2});
        ReportOpMallocInfo(&args, snapshot);
        EXPECT_TRUE(snapshot.uniqueAddrInfos.empty());
        EXPECT_TRUE(reportedSnapshotAllocations.empty());
    }
    KernelContext::OpMemInfo snapshot;
    snapshot.skipNum = 1;
    snapshot.inputParamsAddrInfos = {{0, 64, MemInfoSrc::EXTRA, MemInfoDesc::INPUT, 2}};
    ReportOpMallocInfo(&args, snapshot);
    ASSERT_EQ(reportedSnapshotAllocations.size(), 1);
    ExpectAllocation(0, slots[1], 64, 1);
}

TEST_F(MemorySnapshotReport, RejectsTilingAddressSlotAtBufferEnd)
{
    uint64_t slots[]{0x111000, 0x222000, 0x333000};
    rtArgsEx_t args{};
    args.args = slots;
    args.argsSize = 2 * sizeof(uint64_t);
    args.hasTiling = 1;
    args.tilingAddrOffset = args.argsSize;
    KernelContext::OpMemInfo snapshot;
    ReportOpMallocInfo(&args, snapshot);
    EXPECT_TRUE(reportedSnapshotAllocations.empty());
}

// 测试场景：参数区和 section 的回放记录与真实 ACL 内存记录使用各自的发送入口
// 测试预期：BYPASS/EXTRA 登记、初始化及清理进入回传组入口，真实 Host 记录保留普通编号入口
TEST(MemoryDataCollect, replay_auxiliary_records_use_group_entry_and_acl_records_stay_global) {
    MOCKER(&LocalProcess::NotifyKernelReport).expects(exactly(9)).will(invoke(+[](LocalProcess *, std::string msg) {
        HostMemRecord record{};
        EXPECT_TRUE(Deserialize(msg.substr(sizeof(PacketHead)), record));
        EXPECT_EQ(record.infoSrc, record.dstAddr == 0x4000 ? MemInfoSrc::EXTRA : MemInfoSrc::BYPASS);
        return ssize_t{1};
    }));
    MOCKER(&LocalProcess::Notify).expects(exactly(3)).will(returnValue(ssize_t{1}));
    ReportMalloc(0x1000, 16, MemInfoSrc::BYPASS, MemInfoDesc::PARA_BASE);
    ReportMemset(0x1000, 16, MemInfoSrc::BYPASS, MemInfoDesc::PARA_BASE);
    ReportFree(0x1000, MemInfoSrc::BYPASS, MemInfoDesc::PARA_BASE);
    Elf64_Shdr section{};
    section.sh_size = 16;
    ReportSectionsMalloc(0x2000, {section});
    ReportSectionsFree(0x2000, {section});
    ReportMalloc(0x4000, 16, MemInfoSrc::EXTRA, MemInfoDesc::INPUT);
    ReportMemset(0x4000, 16, MemInfoSrc::EXTRA, MemInfoDesc::INPUT);
    ReportFree(0x4000, MemInfoSrc::EXTRA, MemInfoDesc::INPUT);
    ReportMalloc(0x3000, 16, MemInfoSrc::ACL);
    ReportMemset(0x3000, 16, MemInfoSrc::ACL);
    ReportFree(0x3000, MemInfoSrc::ACL);
    GlobalMockObject::verify();
}
