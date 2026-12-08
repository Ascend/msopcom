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

#ifndef __LAUNCH_MANAGER_H__
#define __LAUNCH_MANAGER_H__

#pragma once

#include <unordered_map>
#include <mutex>

#include "acl.h"
#include "runtime.h"
#include "LaunchContext.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "runtime/inject_helpers/KernelMetaDataParser.h"

struct StreamInfo {
    bool binded{false};
    bool subscribed{false};
};

/*
 * 此类用于管理LaunchContext，后续很多KernelContext的信息都可以慢慢移过来。
 * 该类需要依赖FuncMansger和ArgsManager类来创建LaunchContext
 * 该类数据的读写需要考虑支持多卡场景，考虑兼容，此类是给每个卡提供一个单例。
 * 如果有些资源是全局所有的，请用static修饰这些资源，并提供static的成员方法来获取，
 * 当前这些资源并不多，后续可以按需剥离出这些全局资源到特定业务类.
 */
class LaunchManager {
public:
    // 每个device一个Instance
    static LaunchManager &Local();

    LaunchContextSP CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
                                   aclrtLaunchKernelCfg *cfg, aclrtArgsHandle argsHandle);

    LaunchContextSP CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
                                   aclrtLaunchKernelCfg *cfg, ArgsContextSP argsContext);
    /// SIMT 启动接口的 dynUbufSize 优先于 cfg/args 中的 localMemorySize
    LaunchContextSP CreateContext(aclrtFuncHandle funcHandle, uint32_t blockDim, aclrtStream stream,
        aclrtLaunchKernelCfg *cfg, ArgsContextSP argsContext, uint32_t simtUbDynamicSize,
        bool simtUbDynamicSizeKnown = true);
    LaunchContextSP GetContext(uint64_t launchId) const;

    LaunchContextSP GetLastContext() const;

    // 由于类本身是非全局单例，全局资源的使用方法需要static修饰
    // 流表为进程共享；快照和字段更新均在锁内完成，不向调用方暴露表项引用
    static StreamInfo GetStreamInfo(aclrtStream stm);
    static void SetStreamBinded(aclrtStream stm, bool binded);
    static void SetStreamSubscribed(aclrtStream stm, bool subscribed);

    OpMemInfo &GetCurrentMemInfo() { return memInfo_; }

    std::vector<OpMemInfo> &GetMemInfoHistory() { return memInfoHistory_; }

    void ArchiveMemInfo() { memInfoHistory_.push_back(memInfo_); }

    void SetSimtUbDynamicSize(uint32_t simtUbDynamicSize)
    {
        simtUbDynamicSize_ = simtUbDynamicSize;
        simtUbDynamicSizeKnown_ = true;
    }

    /// 没有动态 UB 参数时置为未知，布局计算保守降级
    void ResetSimtUbDynamicSize()
    {
        simtUbDynamicSize_ = 0;
        simtUbDynamicSizeKnown_ = false;
    }

    uint32_t GetSimtUbDynamicSize() const { return simtUbDynamicSize_; }

    bool IsSimtUbDynamicSizeKnown() const { return simtUbDynamicSizeKnown_; }

    void SetSimtUbBound(uint32_t ubBound) { simtUbBound_ = ubBound; }

    uint32_t GetSimtUbBound() const { return simtUbBound_; }

#if defined (__BUILD_TESTS__)
    void Clear()
    {
        std::lock_guard<std::mutex> lock(contextsMutex_);
        contexts_.clear();
        {
            std::lock_guard<std::mutex> guard(streamInfosMutex_);
            streamInfos_.clear();
        }
        memInfo_.Clear();
        memInfoHistory_.clear();
        simtUbDynamicSize_ = 0;
        simtUbDynamicSizeKnown_ = false;
        simtUbBound_ = UB_BOUND_NONE;
    }
#endif
private:
    mutable std::mutex contextsMutex_;
    std::vector<LaunchContextSP> contexts_;
    // 由于类本身是非全局单例，全局资源需要static修饰
    static std::unordered_map<aclrtStream, StreamInfo> streamInfos_;
    static std::mutex streamInfosMutex_;
    // 这里的信息有部分依赖kernelName去解析meta段以及需要每张卡一个，所以放这里合适
    OpMemInfo memInfo_;
    std::vector<OpMemInfo> memInfoHistory_;
    // 随当前线程正在进行的 launch 变化，用 thread_local 隔离并发 launch
    static thread_local uint32_t simtUbDynamicSize_;
    static thread_local bool simtUbDynamicSizeKnown_;
    static thread_local uint32_t simtUbBound_;
};

#endif // __LAUNCH_MANAGER_H__
