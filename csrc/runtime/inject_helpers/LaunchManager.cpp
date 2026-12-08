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

namespace {

/// 从 launch config 中取动态 UB 大小；没有该属性说明调用方未提供，按“未知”处理
void ApplyDynUbufSizeFromCfg(LaunchManager &mgr, aclrtLaunchKernelCfg *cfg)
{
    if (cfg == nullptr || cfg->attrs == nullptr) {
        mgr.ResetSimtUbDynamicSize();
        return;
    }
    for (size_t i = 0; i < cfg->numAttrs; ++i) {
        if (cfg->attrs[i].id == ACL_RT_LAUNCH_KERNEL_ATTR_DYN_UBUF_SIZE) {
            mgr.SetSimtUbDynamicSize(cfg->attrs[i].value.localMemorySize);
            return;
        }
    }
    mgr.ResetSimtUbDynamicSize();
}

} // namespace

// init static class variable
std::unordered_map<aclrtStream, StreamInfo> LaunchManager::streamInfos_;
thread_local uint32_t LaunchManager::simtUbDynamicSize_{0};
thread_local bool LaunchManager::simtUbDynamicSizeKnown_{false};
thread_local uint32_t LaunchManager::simtUbBound_{UB_BOUND_NONE};
std::mutex LaunchManager::streamInfosMutex_;

StreamInfo LaunchManager::GetStreamInfo(aclrtStream stm)
{
    std::lock_guard<std::mutex> guard(streamInfosMutex_);
    // 在表锁内取快照，不把可被其他线程更新的表项引用带出锁
    return streamInfos_[stm];
}

void LaunchManager::SetStreamBinded(aclrtStream stm, bool binded)
{
    std::lock_guard<std::mutex> guard(streamInfosMutex_);
    streamInfos_[stm].binded = binded;
}

void LaunchManager::SetStreamSubscribed(aclrtStream stm, bool subscribed)
{
    std::lock_guard<std::mutex> guard(streamInfosMutex_);
    streamInfos_[stm].subscribed = subscribed;
}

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
    // 只有 DYN_UBUF_SIZE 属性才是动态 UB；attribute 缺失按“未知”处理，避免算出的边界偏小
    ApplyDynUbufSizeFromCfg(*this, cfg);
    return CreateContext(funcHandle, blockDim, stream, cfg, std::move(argsContext), simtUbDynamicSize_,
                         simtUbDynamicSizeKnown_);
}

LaunchContextSP LaunchManager::CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
    aclrtLaunchKernelCfg *cfg, ArgsContextSP argsContext, uint32_t simtUbDynamicSize, bool simtUbDynamicSizeKnown) {
    auto funcCtx = FuncManager::Instance().GetContext(funcHandle);
    if (!argsContext || !funcCtx) {
        return nullptr;
    }
    const bool isSink = GetStreamInfo(stream).binded;
    std::lock_guard<std::mutex> lock(contextsMutex_);
    LaunchParam param{blockDim, stream, isSink, contexts_.size(), cfg, {}};
    if (IsSanitizer()) {
        param.recordParams = {static_cast<uint32_t>(argsContext->GetUserArgsSize()), 0U, simtUbDynamicSize,
            DeviceContext::Local().GetDeviceId(), param.launchId, funcCtx->GetKernelName(), funcCtx->GetKernelType()};
    }
    auto ctx = make_shared<LaunchContext>(funcCtx, argsContext, param);
    if (IsSanitizer()) {
        // 边界每个 launch 重新计算；动态 UB 与“是否已知”按本次入参记录
        SetSimtUbBound(UB_BOUND_NONE);
        if (simtUbDynamicSizeKnown) {
            SetSimtUbDynamicSize(simtUbDynamicSize);
        } else {
            ResetSimtUbDynamicSize();
        }
        ctx->SetSimtUbDynamicSize(simtUbDynamicSize, simtUbDynamicSizeKnown);
    }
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
