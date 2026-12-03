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

#include "LaunchManager.h"

#include <unordered_map>
#include "ArgsManager.h"
#include "FuncManager.h"
#include "DeviceContext.h"
#include "core/FuncSelector.h"
#include "core/InjectionShutdown.h"

using namespace std;

// init static class variable
std::unordered_map<aclrtStream, StreamInfo> LaunchManager::streamInfos_;

LaunchManager &LaunchManager::Local()
{
    int32_t deviceId = DeviceContext::Local().GetDeviceId();
    struct LocalManagers {
        mutex mtx;
        unordered_map<int32_t, LaunchManager> instances;
        func_injection::InjectionShutdownGuard shutdown;
    };
    static LocalManagers managers;
    lock_guard<mutex> guard(managers.mtx);
    return managers.instances[deviceId];
}

LaunchContextSP LaunchManager::CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
                                               aclrtLaunchKernelCfg *cfg, aclrtArgsHandle argsHandle)
{
    return CreateContext(funcHandle, blockDim, stream, cfg, ArgsManager::Instance().GetContext(argsHandle));
}

LaunchContextSP LaunchManager::CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
                                               aclrtLaunchKernelCfg *cfg, ArgsContextSP argsContext)
{
    const uint32_t configuredUb =
        IsSanitizer() && cfg != nullptr && cfg->attrs != nullptr ? cfg->attrs->value.localMemorySize : 0U;
    return CreateContext(funcHandle, blockDim, stream, cfg, std::move(argsContext), configuredUb);
}

LaunchContextSP LaunchManager::CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
    aclrtLaunchKernelCfg *cfg, ArgsContextSP argsContext, uint32_t simtUbDynamicSize) {
    auto funcCtx = FuncManager::Instance().GetContext(funcHandle);
    if (!argsContext || !funcCtx) {
        return nullptr;
    }
    const bool isSink = GetOrCreateStreamInfo(stream).binded;
    std::lock_guard<std::mutex> lock(contextsMutex_);
    LaunchParam param{blockDim, stream, isSink, contexts_.size(), cfg, {}};
    if (IsSanitizer()) {
        param.recordParams = {static_cast<uint32_t>(argsContext->GetUserArgsSize()), 0U, simtUbDynamicSize,
            DeviceContext::Local().GetDeviceId(), param.launchId, funcCtx->GetKernelName(), funcCtx->GetKernelType()};
    }
    auto ctx = make_shared<LaunchContext>(funcCtx, argsContext, param);
    contexts_.push_back(ctx);
    return ctx;
}

LaunchContextSP LaunchManager::GetContext(uint64_t launchId) const
{
    std::lock_guard<std::mutex> lock(contextsMutex_);
    if (launchId >= contexts_.size()) {
        return nullptr;
    }
    return contexts_[launchId];
}

LaunchContextSP LaunchManager::GetLastContext() const
{
    std::lock_guard<std::mutex> lock(contextsMutex_);
    if (contexts_.empty()) {
        return nullptr;
    }
    return contexts_.back();
}
