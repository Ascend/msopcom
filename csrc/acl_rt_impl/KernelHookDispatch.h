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

#pragma once

#include "acl_rt_impl/HijackedFunc.h"
#include "core/HijackedLayerManager.h"
#include "core/InjectionShutdown.h"
#include "utils/InjectLogger.h"

namespace func_injection {

// 退出期保留参数 API 的原始行为，不再读写 ArgsManager 的上下文。
template <typename Hook, typename... Args>
aclError CallKernelArgsHook(const char *name, Args... args)
{
    if (IsInjectionShuttingDown()) {
        Hook hook;
        return hook.OriginCall(args...);
    }
    if (name != nullptr) {
        DEBUG_LOG("enter %s", name);
    }
    Hook hook;
    return hook.Call(args...);
}

// 晚到的通信清理会下发 kernel。直通判断必须早于线程局部 LayerGuard。
template <typename Hook, typename... Args>
aclError CallKernelLaunchHook(const char *name, Args... args)
{
    if (IsInjectionShuttingDown()) {
        Hook hook;
        return hook.OriginCall(args...);
    }
    DEBUG_LOG("enter %s", name);
    LayerGuard guard(HijackedLayerManager::Instance(), name);
    Hook hook;
    return hook.Call(args...);
}

} // namespace func_injection
