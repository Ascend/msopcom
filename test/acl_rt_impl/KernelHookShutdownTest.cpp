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

#include <cstdlib>

#include <gtest/gtest.h>

#include "acl_rt_impl/KernelHookDispatch.h"
#include "runtime/inject_helpers/ArgsManager.h"
#include "runtime/inject_helpers/LaunchManager.h"

namespace {
constexpr int EXPECTED_ARG = 42;
constexpr aclError ORIGIN_RESULT = ACL_ERROR_INTERNAL_ERROR;
constexpr aclError HOOK_RESULT = ACL_SUCCESS;
constexpr aclError UNEXPECTED_ARG_RESULT = -1;
constexpr int CALLBACK_REACHED = 41;

// 区分原 API 和注入调用，并核对退出时的入参和返回值未被改写。
struct KernelHookProbe {
    aclError Call(int arg) const { return arg == EXPECTED_ARG ? HOOK_RESULT : UNEXPECTED_ARG_RESULT; }
    aclError OriginCall(int arg) const { return arg == EXPECTED_ARG ? ORIGIN_RESULT : UNEXPECTED_ARG_RESULT; }
};

void LateCommunicationCleanup()
{
    const auto argsResult = func_injection::CallKernelArgsHook<KernelHookProbe>("args", EXPECTED_ARG);
    const auto launchResult = func_injection::CallKernelLaunchHook<KernelHookProbe>("launch", EXPECTED_ARG);
    std::_Exit(argsResult == ORIGIN_RESULT && launchResult == ORIGIN_RESULT ? CALLBACK_REACHED : EXIT_FAILURE);
}

void RunCleanupAfterManagerDestruction(bool initArgsManager)
{
    if (func_injection::CallKernelArgsHook<KernelHookProbe>(nullptr, EXPECTED_ARG) != HOOK_RESULT ||
        func_injection::CallKernelLaunchHook<KernelHookProbe>("launch", EXPECTED_ARG) != HOOK_RESULT ||
        std::atexit(LateCommunicationCleanup) != 0) {
        std::_Exit(EXIT_FAILURE);
    }
    // 后初始化的管理器先析构，模拟 HCCL 的清理回调晚于注入资源释放。
    if (initArgsManager) {
        (void)ArgsManager::Instance();
    } else {
        (void)LaunchManager::Local();
    }
    std::exit(EXIT_SUCCESS);
}
} // namespace

// 测试场景：参数管理器析构后，通信退出回调继续初始化参数并下发任务
// 测试预期：两个入口均直通原 API，保留返回值
TEST(KernelHookShutdownDeathTest, ArgsManagerDestructionDisablesKernelHooks)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(RunCleanupAfterManagerDestruction(true), testing::ExitedWithCode(CALLBACK_REACHED), "");
}

// 测试场景：下发管理器析构后，通信退出回调继续初始化参数并下发任务
// 测试预期：两个入口均直通原 API，不再进入 LayerGuard 或注入对象
TEST(KernelHookShutdownDeathTest, LaunchManagerDestructionDisablesKernelHooks)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(RunCleanupAfterManagerDestruction(false), testing::ExitedWithCode(CALLBACK_REACHED), "");
}
