/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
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

#include <sstream>

#define private public
#include "runtime/inject_helpers/MemGuard.h"
#include "runtime/inject_helpers/LocalDevice.h"
#include "runtime/inject_helpers/ConfigManager.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "core/FuncSelector.h"
#undef private
#include "utils/Protocol.h"
#include "utils/Serialize.h"

#include <gtest/gtest.h>
#include <future>
#include <chrono>
#include "mockcpp/mockcpp.hpp"

namespace {
std::string *g_capturedGMReport = nullptr;

ssize_t CaptureGMKernelReport(LocalProcess *, std::string message)
{
    const auto sent = static_cast<ssize_t>(message.size());
    if (g_capturedGMReport != nullptr) {
        *g_capturedGMReport = std::move(message);
    }
    return sent;
}
}

aclError MemcpyStub(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind)
{
    std::copy_n(static_cast<const uint8_t*>(src), count, static_cast<uint8_t*>(dst));
    return ACL_SUCCESS;
}

aclError MemsetStub(void *devPtr, size_t maxCount, int32_t value, size_t count)
{
    std::fill_n(static_cast<char *>(devPtr), count, static_cast<unsigned char>(value));
    return ACL_SUCCESS;
}

void MemGuardTest_MallocRecordAfterCheck(void *actualAddr, void *useraddr, size_t userSize)
{
    size_t frontSize = 0;
    size_t backSize = 0;
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);

    // 确认用户地址已修改为实际地址 + 安全区长度
    ASSERT_EQ(reinterpret_cast<char *>(useraddr), reinterpret_cast<char *>(actualAddr) + frontSize);

    GuardBlockInfo blockInfo;
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfo), true);
    ASSERT_EQ(blockInfo.realPtr, actualAddr);
    ASSERT_EQ(blockInfo.userSize, userSize);
    ASSERT_EQ(blockInfo.frontGuardSize, frontSize);
    ASSERT_EQ(blockInfo.backGuardSize, backSize);
}

static int32_t g_memGuardDeviceId = 640;
static LocalProcess *g_guardWarningConnection = nullptr;

ssize_t CaptureGuardWarning(LocalProcess *connection, std::string)
{
    g_guardWarningConnection = connection;
    return 0;
}

aclError MemGuardDeviceStub(int32_t *deviceId)
{
    *deviceId = g_memGuardDeviceId;
    return ACL_ERROR_NONE;
}

// 测试场景：CU-11，两个设备均登记保护区，当前 Runtime 设备为 640
// 测试预期：只填充设备 640 的保护区，设备 641 的保护区保持原值
TEST(MemGuardTestSuit, CU_11_fill_only_current_device_guard_partition)
{
    GlobalMockObject::verify();
    auto &guard = MemoryGuard::Instance();
    const bool previousInit = guard.memGuardInit_;
    const bool previousEnable = guard.memGuardEnable_;
    size_t previousFront = 0;
    size_t previousBack = 0;
    unsigned char previousPattern = 0;
    guard.GetGuardSizes(previousFront, previousBack);
    guard.GetGuardPattern(previousPattern);
    guard.ClearGuardBlockMap();
    guard.SetGuardSizes(0, 4);
    guard.SetGuardPattern(0xAA);
    guard.memGuardInit_ = true;
    guard.memGuardEnable_ = true;

    constexpr size_t userSize = 4;
    std::vector<uint8_t> device640(guard.GetTotalSize(userSize), 0);
    std::vector<uint8_t> device641(guard.GetTotalSize(userSize), 0);
    DeviceContext::Instance(640).SetDeviceId(640);
    DeviceContext::Instance(641).SetDeviceId(641);
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(invoke(MemGuardDeviceStub));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(invoke(MemsetStub));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    void *user640 = device640.data();
    void *user641 = device641.data();
    g_memGuardDeviceId = 640;
    guard.MallocProc(&user640, userSize);
    g_memGuardDeviceId = 641;
    guard.MallocProc(&user641, userSize);
    auto &device641Connection = LocalDevice::GetInstance(641, CommType::MEMORY);

    g_memGuardDeviceId = 640;
    guard.FillAllMemGuard();
    EXPECT_EQ(device640[userSize], 0xAA);
    EXPECT_EQ(device641[userSize], 0);
    g_memGuardDeviceId = 641;
    guard.FillAllMemGuard();
    device641[userSize] = 0x11;

    // Card 640 is still intact; card 641 must report its own damaged guard.
    g_guardWarningConnection = nullptr;
    MOCKER(&LocalDevice::Notify).expects(once()).will(invoke(CaptureGuardWarning));
    g_memGuardDeviceId = 640;
    guard.CheckAllMemGuard();
    EXPECT_EQ(g_guardWarningConnection, nullptr);
    g_memGuardDeviceId = 641;
    guard.CheckAllMemGuard();
    EXPECT_EQ(g_guardWarningConnection, &device641Connection);
    guard.ClearGuardBlockMap();
    guard.memGuardInit_ = previousInit;
    guard.memGuardEnable_ = previousEnable;
    guard.SetGuardSizes(previousFront, previousBack);
    guard.SetGuardPattern(previousPattern);
    GlobalMockObject::verify();
}

TEST(MemGuardTestSuit, memGuard_test_set_guard_size)
{
    size_t frontSize = -1;
    size_t backSize = -1;

    // 1、默认值
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(frontSize, 0);
    ASSERT_EQ(backSize, 32);

    // 2、0值
    MemoryGuard::Instance().SetGuardSizes(0, 128);
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(frontSize, 0);
    ASSERT_EQ(backSize, 128);

    // 3、有效值，向上对齐到 max_align_t
    MemoryGuard::Instance().SetGuardSizes(10, 70);
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(frontSize, 32);
    ASSERT_EQ(backSize, 96);

    // 4、有效值，刚好对齐
    MemoryGuard::Instance().SetGuardSizes(256, 512);
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(frontSize, 256);
    ASSERT_EQ(backSize, 512);

    // 5、恢复默认值
    MemoryGuard::Instance().SetGuardSizes(0, 32);
    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(frontSize, 0);
    ASSERT_EQ(backSize, 32);
}

TEST(MemGuardTestSuit, memGuard_test_set_guard_pattern)
{
    unsigned char pattern = 0x0;

    // 1、默认值
    MemoryGuard::Instance().GetGuardPattern(pattern);
    ASSERT_EQ(pattern, GM_BUFFER_GUARD_DFT_PATTERN);

    // 2、其它值
    MemoryGuard::Instance().SetGuardPattern(0xFF);
    MemoryGuard::Instance().GetGuardPattern(pattern);
    ASSERT_EQ(pattern, 0xFF);
}

// 测试场景：MemoryGuard 生成 GM 地址越界告警
// 测试预期：告警通过 NotifyKernelReport 归入当前 kernel 回传组，内容保持正确
TEST(MemGuardTestSuit, gen_gm_addr_error_uses_kernel_report_channel)
{
    LocalDevice::Local(CommType::MEMORY);
    std::string message;
    g_capturedGMReport = &message;
    MOCKER(&LocalProcess::NotifyKernelReport).expects(once()).will(invoke(&CaptureGMKernelReport));
    MOCKER(&LocalProcess::Notify).expects(never());

    GuardBlockInfo info{};
    info.realPtr = reinterpret_cast<void *>(0x1000);
    info.userSize = 64;
    info.frontGuardSize = 16;
    info.backErrStart = 3;
    info.backErrBytes = 2;
    MemoryGuard::Instance().GenGMAddrErr(info);

    g_capturedGMReport = nullptr;
    GlobalMockObject::verify();
    ASSERT_EQ(message.size(), sizeof(PacketHead) + sizeof(GMAddrOutOfBoundRecord));
    PacketHead head{};
    GMAddrOutOfBoundRecord record{};
    ASSERT_TRUE(Deserialize(message, head));
    ASSERT_TRUE(Deserialize(message.substr(sizeof(PacketHead)), record));
    EXPECT_EQ(head.type, PacketType::GM_ADDR_OUT_OF_BOUND_RECORD);
    EXPECT_EQ(record.userAddr, 0x1010U);
    EXPECT_EQ(record.userSize, 64U);
    EXPECT_EQ(record.outAddr, 0x1053U);
    EXPECT_EQ(record.outSize, 2U);
}

TEST(MemGuardTestSuit, memGuard_test_fill_and_check_guard)
{
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(invoke(MemcpyStub));
    MOCKER(&aclrtMemsetImplOrigin).stubs().will(invoke(MemsetStub));

    MemoryGuard::Instance().SetGuardSizes(GM_BUFFER_GUARD_DFT_SIZE, GM_BUFFER_GUARD_DFT_SIZE);
    MemoryGuard::Instance().SetGuardPattern(GM_BUFFER_GUARD_DFT_PATTERN);

    uint32_t bufferSize = 1024;
    uint8_t buffer[bufferSize];

    uint64_t errBytesStart = -1;
    size_t errBytes = 0;

    // 1、填充后检查通过
    MemoryGuard::Instance().FillGuard(buffer, bufferSize);
    MemoryGuard::Instance().CheckGuard(buffer, bufferSize, errBytesStart, errBytes);
    ASSERT_EQ(errBytesStart, -1);
    ASSERT_EQ(errBytes, 0);

    // 2、填充后修改某一字节检查不通过，返回异常字节数
    buffer[50] = 0;
    MemoryGuard::Instance().CheckGuard(buffer, bufferSize, errBytesStart, errBytes);
    ASSERT_EQ(errBytesStart, 50);
    ASSERT_EQ(errBytes, 1);

    // 3、填充后修改多个字节检查不通过，返回异常字节数
    uint32_t start = 50;
    uint32_t bytes = 10;
    for (uint32_t i = start; i < start + bytes; ++i) {
        buffer[i] = 0;
    }

    MemoryGuard::Instance().CheckGuard(buffer, bufferSize, errBytesStart, errBytes);
    ASSERT_EQ(errBytesStart, start);
    ASSERT_EQ(errBytes, 10);
}

TEST(MemGuardTestSuit, memGuard_test_malloc_and_free_proc_normal)
{
    SanitizerConfig config;
    config.memCheck = true;
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));

    MemoryGuard::Instance().Init();
    MemoryGuard::Instance().SetGuardSizes(GM_BUFFER_GUARD_DFT_SIZE, GM_BUFFER_GUARD_DFT_SIZE);
    MemoryGuard::Instance().SetGuardPattern(GM_BUFFER_GUARD_DFT_PATTERN);

    size_t userSize = 128;
    size_t actualSize = MemoryGuard::Instance().GetTotalSize(userSize);
    ASSERT_EQ(actualSize, userSize + GM_BUFFER_GUARD_DFT_SIZE * 2);  // 检查实际长度
    uint8_t actualAddr[actualSize]; // 模仿malloc的结果
    uint8_t *actualPtr = actualAddr;
    uint8_t *useraddr = actualPtr;

    // 正常添加malloc
    MemoryGuard::Instance().MallocProc(reinterpret_cast<void **>(&useraddr), userSize);
    // 检查表记录存在且符合预期
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 1);
    MemGuardTest_MallocRecordAfterCheck(actualAddr, useraddr, userSize);

    // 模拟kernellaunch时填充安全区
    MemoryGuard::Instance().FillAllMemGuard();
    // 填充后检查
    GuardBlockInfo blockInfoRst{};
    MemoryGuard::Instance().CheckAllMemGuard();
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.backGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.frontErrStart, -1);
    ASSERT_EQ(blockInfoRst.backErrStart, -1);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 0);
    ASSERT_EQ(blockInfoRst.backErrBytes, 0);

    // 模拟kernellaunch结束后检查安全区
    MemoryGuard::Instance().CheckAllMemGuard();
    // 获取对应blockinfo，并确认无越界
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.backGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.frontErrStart, -1);
    ASSERT_EQ(blockInfoRst.backErrStart, -1);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 0);
    ASSERT_EQ(blockInfoRst.backErrBytes, 0);

    // free
    actualPtr = static_cast<uint8_t *>(MemoryGuard::Instance().GetRealPtr(useraddr));
    ASSERT_EQ(actualPtr, (static_cast<uint8_t *>(actualAddr)));
    MemoryGuard::Instance().FreeProc(useraddr);
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 0);

    // 清空map防止影响后续用例
    MemoryGuard::Instance().ClearGuardBlockMap();
}

TEST(MemGuardTestSuit, memGuard_test_malloc_and_free_proc_except)
{
    SanitizerConfig config;
    config.memCheck = true;
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));

    MemoryGuard::Instance().Init();
    MemoryGuard::Instance().SetGuardSizes(GM_BUFFER_GUARD_DFT_SIZE, GM_BUFFER_GUARD_DFT_SIZE);
    MemoryGuard::Instance().SetGuardPattern(GM_BUFFER_GUARD_DFT_PATTERN);
    MOCKER(&MemoryGuard::GenGMAddrErr).stubs();

    size_t userSize = 128;
    size_t actualSize = MemoryGuard::Instance().GetTotalSize(userSize);
    ASSERT_EQ(actualSize, userSize + GM_BUFFER_GUARD_DFT_SIZE * 2);  // 检查实际长度
    uint8_t actualAddr[actualSize]; // 模仿malloc的结果
    uint8_t *actualPtr = actualAddr;
    uint8_t *useraddr = actualAddr;

    // 正常添加malloc
    MemoryGuard::Instance().MallocProc(reinterpret_cast<void **>(&useraddr), userSize);
    // 检查表记录存在且符合预期
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 1);
    MemGuardTest_MallocRecordAfterCheck(actualAddr, useraddr, userSize);

    // 模拟kernellaunch时填充安全区
    MemoryGuard::Instance().FillAllMemGuard();
    // 填充后检查
    GuardBlockInfo blockInfoRst{};
    MemoryGuard::Instance().CheckAllMemGuard();
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.backGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.frontErrStart, -1);
    ASSERT_EQ(blockInfoRst.backErrStart, -1);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 0);
    ASSERT_EQ(blockInfoRst.backErrBytes, 0);

    // 模拟越界写
    actualAddr[0] = 0xFF;

    // 模拟kernellaunch结束后检查安全区
    MemoryGuard::Instance().CheckAllMemGuard();
    // 获取对应blockinfo，前安全区有1字节异常
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.backGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
    ASSERT_EQ(blockInfoRst.frontErrStart, 0);
    ASSERT_EQ(blockInfoRst.backErrStart, -1);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 1);
    ASSERT_EQ(blockInfoRst.backErrBytes, 0);

    // free
    actualPtr = static_cast<uint8_t *>(MemoryGuard::Instance().GetRealPtr(useraddr));
    ASSERT_EQ(actualPtr, (static_cast<uint8_t *>(actualAddr)));
    MemoryGuard::Instance().FreeProc(useraddr);
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 0);

    // 清空map防止影响后续用例
    MemoryGuard::Instance().ClearGuardBlockMap();
}

// 前保护区长度为0，测试仅存在后保护区的场景
TEST(MemGuardTestSuit, memGuard_test_malloc_and_free_proc_except_only_back_guard)
{
    SanitizerConfig config;
    config.memCheck = true;
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    MOCKER(&SanitizerConfigManager::GetConfig).stubs().will(returnValue(config));

    MemoryGuard::Instance().Init();
    // 前保护区长度设置为0
    size_t frontSize = 0;
    size_t backSize = GM_BUFFER_GUARD_DFT_SIZE;
    MemoryGuard::Instance().SetGuardSizes(frontSize, backSize);
    MemoryGuard::Instance().SetGuardPattern(GM_BUFFER_GUARD_DFT_PATTERN);
    MOCKER(&MemoryGuard::GenGMAddrErr).stubs();

    size_t userSize = 128;
    size_t actualSize = MemoryGuard::Instance().GetTotalSize(userSize);

    MemoryGuard::Instance().GetGuardSizes(frontSize, backSize);
    ASSERT_EQ(actualSize, userSize + frontSize + backSize);  // 检查实际长度
    uint8_t actualAddr[actualSize]; // 模仿malloc的结果
    uint8_t *actualPtr = actualAddr;
    uint8_t *useraddr = actualAddr;

    // 正常添加malloc
    MemoryGuard::Instance().MallocProc(reinterpret_cast<void **>(&useraddr), userSize);
    // 检查表记录存在且符合预期
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 1);
    MemGuardTest_MallocRecordAfterCheck(actualAddr, useraddr, userSize);

    // 模拟kernellaunch时填充安全区
    MemoryGuard::Instance().FillAllMemGuard();
    // 填充后检查
    GuardBlockInfo blockInfoRst{};
    MemoryGuard::Instance().CheckAllMemGuard();
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, frontSize);
    ASSERT_EQ(blockInfoRst.backGuardSize, backSize);
    ASSERT_EQ(blockInfoRst.frontErrStart, -1);
    ASSERT_EQ(blockInfoRst.backErrStart, -1);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 0);
    ASSERT_EQ(blockInfoRst.backErrBytes, 0);

    // 模拟越界写
    actualAddr[userSize + 10] = 0xFF;

    // 模拟kernellaunch结束后检查安全区
    MemoryGuard::Instance().CheckAllMemGuard();
    // 获取对应blockinfo，后安全区有1字节异常
    ASSERT_EQ(MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(useraddr, blockInfoRst), true);
    ASSERT_EQ(blockInfoRst.realPtr, actualPtr);
    ASSERT_EQ(blockInfoRst.userSize, userSize);
    ASSERT_EQ(blockInfoRst.frontGuardSize, frontSize);
    ASSERT_EQ(blockInfoRst.backGuardSize, backSize);
    ASSERT_EQ(blockInfoRst.frontErrStart, -1);
    ASSERT_EQ(blockInfoRst.backErrStart, 10);
    ASSERT_EQ(blockInfoRst.frontErrBytes, 0);
    ASSERT_EQ(blockInfoRst.backErrBytes, 1);

    // free
    actualPtr = static_cast<uint8_t *>(MemoryGuard::Instance().GetRealPtr(useraddr));
    ASSERT_EQ(actualPtr, (static_cast<uint8_t *>(actualAddr)));
    MemoryGuard::Instance().FreeProc(useraddr);
    ASSERT_EQ(MemoryGuard::Instance().GetGuardMapSize(), 0);

    // 清空map防止影响后续用例
    MemoryGuard::Instance().ClearGuardBlockMap();
}
// 测试场景：双线程首次申请内存，第一线程已标记初始化开始但配置尚未就绪
// 测试预期：第二线程等待配置完成，两次申请均包含32字节保护区
TEST(MemGuardTestSuit, concurrent_first_allocations_wait_for_guard_initialization)
{
    GlobalMockObject::verify();
    auto &guard = MemoryGuard::Instance();
    const bool previousInit = guard.memGuardInit_;
    const bool previousEnable = guard.memGuardEnable_;
    size_t front = 0;
    size_t back = 0;
    guard.GetGuardSizes(front, back);
    guard.memGuardInit_ = false;
    guard.memGuardEnable_ = false;
    std::promise<void> initEntered;
    std::promise<void> releaseInit;
    static std::promise<void> *entered;
    static std::shared_future<void> release;
    entered = &initEntered;
    release = releaseInit.get_future().share();
    MOCKER(&MemoryGuard::Init).stubs().will(invoke(+[](MemoryGuard *self) {
        self->memGuardInit_ = true;
        entered->set_value();
        release.wait();
        self->SetGuardSizes(0, 32);
        self->memGuardEnable_ = true;
    }));
    auto first = std::async(std::launch::async, [&] { return guard.GetTotalSize(1024); });
    initEntered.get_future().wait();
    std::promise<void> secondStarted;
    auto second = std::async(std::launch::async, [&] {
        secondStarted.set_value();
        return guard.GetTotalSize(1024);
    });
    secondStarted.get_future().wait();
    EXPECT_EQ(second.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    releaseInit.set_value();
    EXPECT_EQ(first.get(), 1056U);
    EXPECT_EQ(second.get(), 1056U);
    guard.memGuardInit_ = previousInit;
    guard.memGuardEnable_ = previousEnable;
    guard.SetGuardSizes(front, back);
    GlobalMockObject::verify();
}
