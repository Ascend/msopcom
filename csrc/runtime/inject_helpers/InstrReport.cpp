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


#include "InstrReport.h"

#include <iostream>
#include <string>
#include <vector>

#include "ConfigManager.h"
#include "DevMemManager.h"
#include "KernelContext.h"
#include "DeviceContext.h"
#include "KernelMatcher.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "core/HijackedLayerManager.h"
#include "core/FuncSelector.h"
#include "FuncContext.h"
#include "LaunchContext.h"
#include "LaunchManager.h"
#include "LocalDevice.h"
#include "RegisterContext.h"
#include "MemoryDataCollect.h"
#include "ArgsManager.h"
#include "utils/InjectLogger.h"
#include "core/PlatformConfig.h"
#include "runtime.h"
#include "utils/Protocol.h"
#include "InteractHelper.h"
#include "UbufLayout.h"
#include "utils/Numeric.h"
#include "utils/Ustring.h"

namespace {

// 当前 Host 线程持有的外层下发保护对应的设备号；取锁后、原始下发前设置，不表示 kernel 已下发
// 此标记不区分 kernel 名称；其他线程有自己的标记，同卡下发仍需等待设备锁
thread_local int32_t g_sanitizerLaunchDevice = -1;

bool MatchSanitizerName(const SanitizerConfig &config, const std::string &kernelName)
{
    KernelMatcher::Config matchConfig{};
    matchConfig.kernelName = config.kernelName;
    return KernelMatcher(matchConfig).Match(0, kernelName);
}

inline bool CheckBlockDimValid(uint64_t blockDim)
{
    if (blockDim == 0) {
        ERROR_LOG("blockDim must be greater than 0");
        return false;
    } else if (blockDim > MAX_BLOCKDIM_NUMS) {
        ERROR_LOG("blockDim set as %lu exceeds then maximum value %lu", blockDim, MAX_BLOCKDIM_NUMS);
        return false;
    }
    return true;
}

} // namespace [Dummy]


std::string GetArchName(KernelType kernelType, const std::string &socVersion)
{
    if (socVersion.find("Ascend910B") != std::string::npos ||
        socVersion.find("Ascend910_93") != std::string::npos) {
        switch (kernelType) {
            case KernelType::AIVEC:
                return "dav-c220-vec";
            case KernelType::AICUBE:
                return "dav-c220-cube";
            case KernelType::MIX:
                return "dav-c220";
            default:
                return "";
        }
    }

    if (socVersion.find("Ascend310P") != std::string::npos) {
        switch (kernelType) {
            case KernelType::AIVEC:
                return "dav-m200-vec";
            case KernelType::MIX:
                return "dav-m200";
            default:
                return "";
        }
    }

    if (socVersion.find("Ascend950") != std::string::npos) {
        switch (kernelType) {
            case KernelType::AIVEC:
                return "dav-c310-vec";
            case KernelType::AICUBE:
                return "dav-c310-cube";
            case KernelType::MIX:
                return "dav-c310";
            default:
                return "";
        }
    }

    if (socVersion.find("Ascend960DT") != std::string::npos) {
        switch (kernelType) {
            case KernelType::AIVEC:
                return "dav-920r1-vec";
            case KernelType::AICUBE:
                return "dav-920r1-cube";
            case KernelType::MIX:
                return "dav-920r1";
            default:
                return "";
        }
    }
    return "";
}

std::string GetCurrentArchName()
{
    KernelType kernelType = GetCurrentKernelType();
    std::string socVersion = DeviceContext::Local().GetSocVersion();
    return GetArchName(kernelType, socVersion);
}

bool SkipSanitizer(std::string const &kernelName)
{
    // 使用工具侧传过来的 KernelName 判断是否需要跳过当前的 kernel 检测
    SanitizerConfig const &sanitizerConfig = SanitizerConfigManager::Instance().GetConfig();
    bool skipSanitizer = !MatchSanitizerName(sanitizerConfig, kernelName);
    if (skipSanitizer) {
        DEBUG_LOG("skip sanitizer for kernel name: %s", kernelName.c_str());
    } else {
        DEBUG_LOG("do sanitizer for kernel name: %s", kernelName.c_str());
    }
    return skipSanitizer;
}

bool SkipSanitizerLaunch(std::string const &kernelName, aclrtStream stream, bool isSink)
{
    LocalProcess::CheckProcessOwner();
    const auto &config = SanitizerConfigManager::Instance().GetConfig();
    bool skip = !MatchSanitizerName(config, kernelName);
    uint64_t ordinal = 0;
    // 窗口只数名称命中的普通下发；下沉和未启用窗口时仍只按名称筛选
    if (!skip && !isSink && (config.launchSkip != 0 || config.launchCount != 0)) {
        ordinal = LocalProcess::ReserveSanitizerLaunchOrdinal();
        // 先排除跳过区间，再用减法判断上限，避免无符号下溢或 skip + count 溢出
        skip = ordinal == 0 || ordinal <= config.launchSkip ||
               (config.launchCount != 0 && ordinal - config.launchSkip > config.launchCount);
    }
    DEBUG_LOG("Sanitizer launch filter: pid=%d device=%d stream=%p kernel=%s ordinal=%lu decision=%s",
        static_cast<int>(getpid()), g_sanitizerLaunchDevice, stream, ToSafeString(kernelName).c_str(),
        ordinal, skip ? "skip" : "detect");
    return skip;
}

SanitizerLaunchGuard::SanitizerLaunchGuard()
{
    if (!IsSanitizer()) {
        return;
    }
    LocalProcess::CheckProcessOwner();
    // 例如 ACL 内部再次进入 Runtime 钩子：内层用外层传入的参数照常下发，不丢弃也不留待以后检测
    // 是否检测由外层对同一次下发决定；内层不重复补参、取号或获取不可重入的设备锁
    if (g_sanitizerLaunchDevice >= 0) {
        bypass_ = true;
        return;
    }
    int32_t deviceId = -1;
    if (aclrtGetDeviceImplOrigin(&deviceId) != ACL_SUCCESS || deviceId < 0) {
        WARN_LOG("Skip sanitizer launch detection: cannot determine the Runtime device.");
        bypass_ = true;
        return;
    }
    // 在读取和更新下发上下文之前取锁；持有到外层 Call 返回，覆盖同步、回传和收尾
    lock_ = LocalProcess::LockSanitizerLaunch(deviceId);
    g_sanitizerLaunchDevice = deviceId;
}

SanitizerLaunchGuard::~SanitizerLaunchGuard()
{
    if (lock_.owns_lock()) {
        // 只有拿锁的外层负责复位；嵌套直通不能清掉外层状态
        DevMemManager::Instance().SetSkipKernelFlag(false);
        g_sanitizerLaunchDevice = -1;
    }
}

std::string GetTargetArchName(const FuncContextSP &funcCtx)
{
    auto kernelType = funcCtx->GetKernelType();
    const auto &socVersion = DeviceContext::Local().GetSocVersion();
    return GetArchName(kernelType, socVersion);
}

namespace {

using namespace Sanitizer;

/// 解析 binary 得到本次 launch 的 UB 边界；0 表示不收窄
uint32_t CalcUbBoundForKernel(const RegisterContextSP &regCtx, const std::string &kernelName,
                              uint32_t dynamicUbSize, bool dynamicUbSizeKnown)
{
    // 只有 memcheck 收窄 UB 边界，且仅 A5（SIMT 只在 A5 提供）
    if (regCtx == nullptr || !SanitizerConfigManager::Instance().GetConfig().memCheck ||
        !DeviceContext::Local().IsAscend950()) {
        return UB_BOUND_NONE;
    }
    // 模块级 SIMT 扫描只用于决定是否需要解析布局；本次 kernel 是否为 SIMT 由 meta type 12 决定
    const bool moduleHasSimt = regCtx->IsSimtScanSucceeded() && regCtx->HasSimtSymbol();
    const std::vector<char> &elfData = regCtx->GetElfData();
    const UbufLayout layout = ParseUbufLayout(elfData.data(), elfData.size(), kernelName, moduleHasSimt);
    return CalcUbBound(layout, dynamicUbSize, moduleHasSimt, dynamicUbSizeKnown);
}

} // namespace

void ReportKernelSummary(uint64_t launchId)
{
    KernelContext::LaunchEvent event;
    if (!KernelContext::Instance().GetLaunchEvent(launchId, event)) {
        return;
    }
    uint64_t registerId = KernelContext::Instance().GetRegisterId(launchId);
    KernelContext::RegisterEvent registerEvent;
    if (!KernelContext::Instance().GetRegisterEvent(registerId, registerEvent)) {
        return;
    }
    KernelSummary kernelSummary;
    kernelSummary.pcStartAddr = event.pcStartAddr;
    kernelSummary.blockDim = event.blockDim;
    kernelSummary.kernelType = GetCurrentKernelType();
    kernelSummary.isKernelWithDBI = registerEvent.isKernelWithDBI;
    kernelSummary.hasDebugLine = registerEvent.hasDebugLine;
    std::size_t length = event.kernelName.copy(kernelSummary.kernelName, sizeof(kernelSummary.kernelName) - 1);
    kernelSummary.kernelName[length] = '\0';

    // 回放链路无 FuncContext，从 RegisterEvent 的 binary 重算；符号扫描失败按非 SIMT 降级
    const bool moduleHasSimt = SanitizerConfigManager::Instance().GetConfig().memCheck &&
                               DeviceContext::Local().IsAscend950() &&
                               registerEvent.simtScanKnown && registerEvent.hasSimt;
    const char *binData = reinterpret_cast<const char *>(registerEvent.binData.data());
    const UbufLayout layout = ParseUbufLayout(binData, registerEvent.binData.size(), event.kernelName, moduleHasSimt);
    // 使用本次 launch 自己的动态 UB，避免被后续 launch 覆盖
    kernelSummary.ubBound = CalcUbBound(layout, event.simtUbDynamicSize, moduleHasSimt,
                                        event.simtUbDynamicSizeKnown);
    KernelContext::Instance().SetSimtUbBound(kernelSummary.ubBound);
    LaunchManager::Local().SetSimtUbBound(kernelSummary.ubBound);

    PacketHead head = { PacketType::KERNEL_SUMMARY };
    LocalDevice::Local().Notify(Serialize(head, kernelSummary));
}

void ReportKernelSummary(LaunchContextSP launchCtx)
{
    if (launchCtx == nullptr) {
        return;
    }

    FuncContextSP funcCtx = launchCtx->GetDBIFuncCtx();
    if (funcCtx == nullptr) {
        funcCtx = launchCtx->GetFuncContext();
    }
    RegisterContextSP regCtx = funcCtx->GetRegisterContext();

    KernelSummary kernelSummary;
    kernelSummary.kernelType = funcCtx->GetKernelType();
    kernelSummary.pcStartAddr = funcCtx->GetStartPC();
    kernelSummary.blockDim = launchCtx->GetLaunchParam().blockDim;
    kernelSummary.isKernelWithDBI = !regCtx->HasStaticStub();
    kernelSummary.hasDebugLine = regCtx->HasDebugLine();
    std::size_t length = funcCtx->GetKernelName().copy(kernelSummary.kernelName, sizeof(kernelSummary.kernelName) - 1);
    kernelSummary.kernelName[length] = '\0';

    // 用未插桩的原始 kernel binary 解析布局：DBI 产物可能改名，导致 meta 段匹配失败
    FuncContextSP layoutCtx = launchCtx->GetFuncContext() != nullptr ? launchCtx->GetFuncContext() : funcCtx;
    kernelSummary.ubBound = CalcUbBoundForKernel(layoutCtx->GetRegisterContext(), layoutCtx->GetKernelName(),
                                                 launchCtx->GetSimtUbDynamicSize(),
                                                 launchCtx->IsSimtUbDynamicSizeKnown());
    KernelContext::Instance().SetSimtUbBound(kernelSummary.ubBound);
    LaunchManager::Local().SetSimtUbBound(kernelSummary.ubBound);

    PacketHead head = { PacketType::KERNEL_SUMMARY };
    LocalDevice::Local().Notify(Serialize(head, kernelSummary));
}

uint8_t *__sanitizer_init(uint64_t blockDim) { return InitSanitizerLaunch(blockDim, nullptr); }

uint8_t *InitSanitizerLaunch(uint64_t blockDim, const LaunchRecordParams *params) {
    if (!CheckBlockDimValid(blockDim)) {
        return nullptr;
    }
    auto launchInit = params ? SanitizerLaunchInit(*params) : SanitizerLaunchInit();
    launchInit.Init(blockDim);
    return launchInit.Process();
}

void __sanitizer_finalize(uint8_t *memInfo, uint64_t blockDim) { FinalizeSanitizerLaunch(memInfo, blockDim, nullptr); }

void FinalizeSanitizerLaunch(uint8_t *memInfo, uint64_t blockDim, const LaunchRecordParams *params) {
    const char *skipReason = nullptr;
    if (!DevMemManager::Instance().IsMemoryInit()) {
        skipReason = "record buffer not initialized";
    } else if (!CheckBlockDimValid(blockDim)) {
        skipReason = "invalid block dimension";
    } else if (memInfo == nullptr) {
        skipReason = "null record buffer";
    }
    if (skipReason != nullptr) {
        if (params != nullptr) {
            DEBUG_LOG("para base: device=%d launch=%llu finalize skipped: %s", params->deviceId,
                static_cast<unsigned long long>(params->launchId), skipReason);
        }
        return;
    }
    SanitizerLaunchFinalize launchFinalize;
    launchFinalize.Init(memInfo, blockDim);
    if (launchFinalize.Process(params)) {
        LocalDevice::Local().CompleteKernelReport();
    }
}
