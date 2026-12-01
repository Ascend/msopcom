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
#include <cstdlib>
#include <vector>

#include "mockcpp/mockcpp.hpp"
#include "ContextMockHelper.h"
#include "core/FuncSelector.h"

using namespace std;

class LaunchManagerTest : public ContextMockHelper {
};

TEST_F(LaunchManagerTest, mock_valid_input_then_create_aclrt_launch_context_expect_get_success)
{
    aclrtStream stream = &placeholder_;
    auto expect = LaunchManager::Local().CreateContext(funcHandle_, 1, stream, nullptr, argsHandle_);
    ASSERT_NE(expect, nullptr);

    auto ctx = LaunchManager::Local().GetLastContext();
    ASSERT_EQ(expect, ctx);
}

TEST_F(LaunchManagerTest, RetainsArgsSizeAndDynamicUbForEachLaunchOnTheSameDevice) {
    MOCKER(IsSanitizer).stubs().will(returnValue(true));
    uint64_t firstArgs[14]{};
    uint64_t secondArgs[8]{};
    auto firstArgsContext = ArgsManager::Instance().CreateContext(firstArgs, sizeof(firstArgs), false);
    auto secondArgsContext = ArgsManager::Instance().CreateContext(secondArgs, sizeof(secondArgs), false);
    auto &manager = LaunchManager::Local();
    aclrtStream stream = &placeholder_;
    aclrtLaunchKernelAttr attr{};
    attr.id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
    attr.value.localMemorySize = 129;
    aclrtLaunchKernelCfg cfg{};
    cfg.attrs = &attr;
    cfg.numAttrs = 1;
    auto first = manager.CreateContext(funcHandle_, 1, stream, &cfg, firstArgsContext);
    auto second = manager.CreateContext(funcHandle_, 1, stream, &cfg, secondArgsContext, 0);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_EQ(manager.GetLastContext(), second);

    const auto &firstParams = first->GetRecordParams();
    const auto &secondParams = second->GetRecordParams();
    EXPECT_EQ(firstParams.deviceId, secondParams.deviceId);
    EXPECT_NE(firstParams.launchId, secondParams.launchId);
    EXPECT_EQ(firstParams.argsSize, 112U);
    EXPECT_EQ(firstParams.simtUbDynamicSize, 129U);
    EXPECT_EQ(secondParams.argsSize, 64U);
    EXPECT_EQ(secondParams.simtUbDynamicSize, 0U);
}

// SIMT 启动接口的 dynUbufSize 优先于 cfg 中的 DYN_UBUF_SIZE，并同时写入 LaunchContext
TEST_F(LaunchManagerTest, simt_dyn_ubuf_size_overrides_cfg)
{
    FuncSelector::Instance().Set(ToolType::SANITIZER);
    aclrtStream stream = &placeholder_;
    aclrtLaunchKernelAttr attr{};
    attr.id = ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE;
    attr.value.localMemorySize = 129;
    aclrtLaunchKernelCfg cfg{};
    cfg.attrs = &attr;
    cfg.numAttrs = 1;

    auto ctx = LaunchManager::Local().CreateContext(funcHandle_, 1, stream, &cfg, argsBinCtx_, 40960);
    ASSERT_NE(ctx, nullptr);
    EXPECT_TRUE(ctx->IsSimtUbDynamicSizeKnown());
    EXPECT_EQ(ctx->GetSimtUbDynamicSize(), 40960U);
    EXPECT_TRUE(LaunchManager::Local().IsSimtUbDynamicSizeKnown());
    EXPECT_EQ(LaunchManager::Local().GetSimtUbDynamicSize(), 40960U);
    FuncSelector::Instance().Set(ToolType::NONE);
}
