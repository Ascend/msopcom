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

#include <gtest/gtest.h>
#include <cstdlib>
#include <string>
#include <vector>
#include "mockcpp/mockcpp.hpp"
#include "core/FuncSelector.h"
#include "core/FunctionLoader.h"
#include "core/DomainSocket.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "runtime/RuntimeOrigin.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/DevMemManager.h"
#include "runtime/inject_helpers/LocalDevice.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/ThreadContext.h"
#define private public
#include "runtime/inject_helpers/LaunchInitFinalize.h"
#undef private

extern "C" rtError_t rtDeviceResetForce(int32_t deviceId);
extern "C" aclError aclrtResetDeviceForceImpl(int32_t deviceId);

namespace {
constexpr int32_t DEVICE = 781;
rtError_t resetResult;
bool contextReleased;
unsigned runtimeCalls;
unsigned freeCalls;
std::vector<uint64_t> reportedBases;
std::vector<uint64_t> reportedSizes;

rtError_t ResetRuntime(int32_t deviceId)
{
    EXPECT_EQ(deviceId, DEVICE);
    ++runtimeCalls;
    return resetResult;
}
aclError ResetAcl(int32_t deviceId)
{
    return rtDeviceResetForce(deviceId);
}
void *ResolveReset(func_injection::register_function::FunctionRegister *,
    const std::string &, const std::string &name)
{
    if (name == "rtDeviceResetForce") {
        return reinterpret_cast<void *>(&ResetRuntime);
    }
    if (name == "aclrtResetDeviceForceImpl") {
        return reinterpret_cast<void *>(&ResetAcl);
    }
    return nullptr;
}
void CaptureMalloc(uint64_t base, uint64_t size, MemInfoSrc src, MemInfoDesc desc, uint64_t)
{
    EXPECT_EQ(src, MemInfoSrc::BYPASS);
    EXPECT_EQ(desc, MemInfoDesc::REGISTER_MAPPING);
    reportedBases.push_back(base);
    reportedSizes.push_back(size);
}

class DeviceResetForceTest : public testing::Test {
protected:
    std::string oldSocketPath_;
    bool hadSocketPath_{};
    int32_t oldDeviceId_{};

    void SetUp() override
    {
        oldDeviceId_ = ThreadContext::Instance().GetDeviceId();
        const char *socketPath = std::getenv("MSOP_SOCKET_PATH");
        hadSocketPath_ = socketPath != nullptr;
        oldSocketPath_ = socketPath == nullptr ? "" : socketPath;
        setenv("MSOP_SOCKET_PATH", "/tmp/msop-force-reset-ut.sock", 1);
        resetResult = RT_ERROR_NONE;
        contextReleased = true;
        runtimeCalls = 0;
        freeCalls = 0;
        auto &device = DeviceContext::Instance(DEVICE);
        device.AdvanceContextGeneration();
        device.SetSocVersion("Ascend910B");
        MOCKER(IsSanitizer).stubs().will(returnValue(true));
        // 防止其他用例残留的 PROF/模拟器全局状态把重置设备号改写为 0
        MOCKER(IsOpProf).stubs().will(returnValue(false));
        MOCKER(&func_injection::register_function::FunctionRegister::Get).stubs().will(invoke(ResolveReset));
        MOCKER(&DevMemManager::Free).stubs().will(invoke(+[](DevMemManager *) { ++freeCalls; }));
        MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
        MOCKER(&LocalProcess::Notify).stubs().will(returnValue(static_cast<ssize_t>(0)));
        MOCKER(&DeviceContext::IsPrimaryContextReleased).stubs().will(invoke(+[](int32_t) { return contextReleased; }));
        MOCKER(aclrtGetDeviceImplOrigin).stubs().will(invoke(+[](int32_t *deviceId) -> aclError {
            *deviceId = DEVICE;
            return ACL_SUCCESS;
        }));
        MOCKER(ReportMalloc).stubs().will(invoke(CaptureMalloc));
        MOCKER(ReportMemset).stubs();
        MOCKER(ReportFree).stubs();
    }
    void TearDown() override
    {
        GlobalMockObject::verify();
        // 查询模拟设备会更新线程缓存，测试结束后恢复，避免污染后续用例。
        ThreadContext::Instance().SetDeviceId(oldDeviceId_);
        if (hadSocketPath_) {
            setenv("MSOP_SOCKET_PATH", oldSocketPath_.c_str(), 1);
        } else {
            unsetenv("MSOP_SOCKET_PATH");
        }
        DeviceContext::Instance(DEVICE).AdvanceContextGeneration();
    }
    void ReplayRange()
    {
        reportedBases.clear();
        reportedSizes.clear();
        // 空 block 回传也经过真实范围上报入口，无需真实设备或访存数据。
        RecordGlobalHead head{};
        SanitizerLaunchFinalize finalize;
        finalize.globalHead_ = &head;
        finalize.ReportBlockInfo(nullptr);
    }
};
}

// 走实际 ACL/RT 强制重置 hook；ACL 内部的 RT 调用不得重复清理。
TEST_F(DeviceResetForceTest, success_clears_old_mapping_before_replay)
{
    for (bool acl : {false, true}) {
        auto &device = DeviceContext::Instance(DEVICE);
        device.RememberC2cCtrlRange(0x1000, 32);
        const auto generation = device.GetContextGeneration();
        const auto calls = runtimeCalls;
        const auto frees = freeCalls;
        EXPECT_EQ(acl ? aclrtResetDeviceForceImpl(DEVICE) : rtDeviceResetForce(DEVICE), 0);
        EXPECT_EQ(runtimeCalls, calls + 1);
        EXPECT_EQ(freeCalls, frees + 1);
        EXPECT_EQ(device.GetContextGeneration(), generation + 1);
        ReplayRange();
        EXPECT_TRUE(reportedBases.empty());
        // 模拟重新查询获得不同的映射，验证下一次回传只登记新范围。
        device.RememberC2cCtrlRange(0x2000, 64);
        ReplayRange();
        ASSERT_EQ(reportedBases.size(), 1U);
        EXPECT_EQ(reportedBases[0], 0x2000U);
        EXPECT_EQ(reportedSizes[0], 64U);
    }
}

TEST_F(DeviceResetForceTest, failure_or_live_context_preserves_mapping)
{
    for (bool acl : {false, true}) {
        for (bool failed : {false, true}) {
            resetResult = failed ? RT_ERROR_RESERVED : RT_ERROR_NONE;
            contextReleased = failed;
            auto &device = DeviceContext::Instance(DEVICE);
            device.RememberC2cCtrlRange(0x3000, 48);
            const auto generation = device.GetContextGeneration();
            EXPECT_EQ(acl ? aclrtResetDeviceForceImpl(DEVICE) : rtDeviceResetForce(DEVICE), resetResult);
            EXPECT_EQ(device.GetContextGeneration(), generation);
            ReplayRange();
            ASSERT_EQ(reportedBases.size(), 1U);
            EXPECT_EQ(reportedBases[0], 0x3000U);
            EXPECT_EQ(reportedSizes[0], 48U);
        }
    }
}
