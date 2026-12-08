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


#include "HijackedFunc.h"

#include <algorithm>
#include <elf.h>
#include <string>
#include "RuntimeOrigin.h"
#include "ascendcl/AscendclOrigin.h"
#include "core/LocalProcess.h"
#include "core/FuncSelector.h"
#include "utils/InjectLogger.h"
#include "utils/Future.h"
#include "utils/FileSystem.h"
#include "utils/Ustring.h"
#include "core/PlatformConfig.h"
#include "core/BinaryInstrumentation.h"
#include "runtime/inject_helpers/BBCountDumper.h"
#include "runtime/inject_helpers/KernelContext.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/KernelReplacement.h"
#include "runtime/inject_helpers/DBITask.h"
#include "runtime/inject_helpers/DbiRecordTaskHelper.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/InstrReport.h"
#include "runtime/inject_helpers/ProfConfig.h"
#include "runtime/inject_helpers/MemoryContext.h"
#include "runtime/inject_helpers/ProfDataCollect.h"
#include "runtime/inject_helpers/ConfigManager.h"
#include "runtime/inject_helpers/LaunchArgs.h"
#include "runtime/inject_helpers/RegisterContext.h"
#include "RuntimeConfig.h"
#include "runtime/inject_helpers/DevMemManager.h"
#include "runtime/inject_helpers/MemGuard.h"
#include "runtime/inject_helpers/SyncStreamWithInterrupt.h"

using namespace std;

void HijackedFuncOfKernelLaunchWithHandleV2::InitParam(void *hdl, const uint64_t tilingKey,
    uint32_t blockDim, rtArgsEx_t *argsInfo,
    rtSmDesc_t *smDesc, rtStream_t stm, const rtTaskCfgInfo_t *cfgInfo)
{
    refreshParamFunc_ = [this, hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo]() {
        this->hdl_ = hdl;
        this->blockDim_ = blockDim;
        this->argsInfo_ = argsInfo;
        this->memInfo_ = nullptr;
        this->memSize_ = 0;
        this->stm_ = stm;
        this->argsVec_.clear();
        hostInput_.clear();
        if (argsInfo) {
            this->newArgsInfo_ = *argsInfo;
        }
        this->smDesc_ = smDesc;
        this->cfgInfo_ = cfgInfo;
        this->tilingKey_ = tilingKey;
    };
    refreshParamFunc_();
    devId_ = DeviceContext::GetRunningDeviceId();
    KernelContext::Instance().AddLaunchEvent(hdl, tilingKey, blockDim, argsInfo, stm);
    this->launchId_ = KernelContext::Instance().GetLaunchId();
    this->regId_ = KernelContext::Instance().GetRegisterId(launchId_);
    KernelContext::LaunchEvent event;
    KernelContext::Instance().GetLastLaunchEvent(event);
    this->isSink_ = event.isSink;
    if (IsSanitizer()) {
        if (cfgInfo != nullptr) {
            KernelContext::Instance().SetSimtUbDynamicSize(cfgInfo->localMemorySize);
        } else {
            // 未提供 DYN_UBUF_SIZE：置为未知，避免沿用上一次 launch 的值
            KernelContext::Instance().ResetSimtUbDynamicSize();
        }
        recordParams_ = {argsInfo != nullptr ? argsInfo->argsSize : 0U, GetKernelParamNum(argsInfo),
            cfgInfo != nullptr ? static_cast<uint32_t>(cfgInfo->localMemorySize) : 0U, devId_, launchId_,
            event.kernelName};
    }
    if (IsOpProf()) {
        this->profObj_ = MakeShared<ProfDataCollect>(stm,
            event.hdl == hdl && event.hasTilingKey && event.tilingKey == tilingKey ? event.kernelName : std::string{});
    }
    DBITaskConfig::Instance().argsSize_ = 0;  // avoid multi kernelLaunch,reset invalid argSize=0
    rtDevBinary_t binary;
    bool binaryGetSuccess = KernelContext::Instance().GetDevBinary(KernelContext::KernelHandlePtr{event.hdl}, binary);
    bool needMemLengthInfo = (IsOpProf() && profObj_->IsNeedDumpContext()) || IsSanitizer();
    if (binaryGetSuccess && needMemLengthInfo) {
        KernelContext::Instance().ParseMetaDataFromBinary(binary, argsInfo);
    }
    KernelContext::Instance().ArchiveMemInfo();
}

// 调优自定义插桩统一调用此函数
bool HijackedFuncOfKernelLaunchWithHandleV2::PrepareDbiTask(ProfDBIType mode, uint64_t memSize) {
    // 每次调用插桩前需要清理插桩用到的成员变量，保证不被上次插桩污染
    refreshParamFunc_();
    KernelMatcher::Config matchConfig;
    std::string path = GetEnv(DEVICE_PROF_DUMP_PATH_ENV);
    std::string pluginPath = ProfConfig::Instance().GetPluginPath(mode);
    std::vector<std::string> extraArgs;
    std::string tuneLogPath;
    DbiRecordTaskHelper::AppendExtraInfo(mode, ProfDataCollect::GetAicoreOutputPath(devId_), tuneLogPath, extraArgs);
    DBITaskConfig::Instance().Init(BIType::CUSTOMIZE, pluginPath, matchConfig, path, tuneLogPath, extraArgs);
    memSize_ = memSize;
    memInfo_ = InitMemory(memSize_);
    if (!ExpandArgs(&newArgsInfo_, argsVec_, memInfo_, hostInput_, DBITaskConfig::Instance().argsSize_) ||
        !RunDBITask(&hdl_, tilingKey_)) {
        ERROR_LOG("Stub run failed, dbi mode is %d", static_cast<uint32_t>(mode));
        return false;
    }
    return true;
}

void HijackedFuncOfKernelLaunchWithHandleV2::ProfPreForInstrProf(const std::function<bool(void)> &func,
                                                                 const std::function<void(const std::string &)> &bbCountTask,
                                                                 rtStream_t stm)
{
    auto funcStub = [this]() {
        return (rtKernelLaunchWithHandleV2Origin(hdl_, tilingKey_, blockDim_, &newArgsInfo_, smDesc_, stm_, cfgInfo_) == RT_ERROR_NONE);
    };
    if (profObj_->IsPCSamplingNeedGen() && KernelContext::Instance().HasSimtSymbol()) {
        if (PrepareDbiTask(ProfDBIType::INSTR_PROF_START, INSTR_PROF_MEMSIZE)) {
            KernelContext::LaunchEvent event;
            uint64_t tiling = 0;
            if (KernelContext::Instance().GetLastLaunchEvent(event)) {
                tiling = event.tilingKey;
            }
            KernelContext::KernelHandlePtr hdlPtr{hdl_};
            uint64_t kernelAddr;
            if (!KernelContext::Instance().GetDeviceContext().GetKernelAddr(
                KernelContext::KernelHandleArgs{hdlPtr.value, nullptr, tiling}, kernelAddr)) {
                WARN_LOG("Can not get kernel addr for kernel start stub.");
            }
            WriteStringToFile(JoinPath({ProfDataCollect::GetAicoreOutputPath(devId_), "pc_start_pcsampling.txt"}),
                NumToHexString(kernelAddr), std::fstream::out | std::fstream::binary);
            profObj_->InstrProfData(stm, funcStub);
            profObj_->GenRecordData(memSize_, memInfo_, PCOFFSET_RECORD);
        }
    }
    ProfDBIType timelineType;
    if (profObj_->IsTimelineNeedGen(timelineType)) {
        if (PrepareDbiTask(timelineType, INSTR_PROF_MEMSIZE)) {
            profObj_->InstrProfData(stm, funcStub);
        }
    }
    ProfPre(func, bbCountTask, stm);
}

void HijackedFuncOfKernelLaunchWithHandleV2::ProfPre(const std::function<bool(void)> &func,
                                                     const std::function<void(const std::string &)> &bbCountTask,
                                                     rtStream_t stm)
{
    KernelContext::LaunchEvent event;
    KernelContext::Instance().GetLaunchEvent(launchId_, event);
    profObj_->ProfInit(event.hdl, nullptr, false); // pc_start落盘txt文件
    profObj_->ProfData(stm, func);
    if (profObj_->IsBBCountNeedGen()) {
        refreshParamFunc_();
        bbCountTask(ProfDataCollect::GetAicoreOutputPath(devId_));
    }
}

void HijackedFuncOfKernelLaunchWithHandleV2::RunDbiRecordTask(ProfDBIType mode)
{
    if (!DbiRecordTaskHelper::IsNeedGen(profObj_.get(), mode)) {
        return;
    }
    rtStreamSynchronizeOrigin(stm_);
    if (!ProfConfig::Instance().IsAppReplay() && !MemoryContext::Instance().Restore()) {
        WARN_LOG("Restore input data before DBI record task failed, mode=%u", static_cast<uint32_t>(mode));
    }
    uint64_t memSize = DbiRecordTaskHelper::GetDbiRecordMemSize(mode, blockDim_);
    if (!PrepareDbiTask(mode, memSize) || originfunc_ == nullptr) {
        return;
    }
    if (mode == ProfDBIType::MEMORY_CHART &&
        !DbiRecordTaskHelper::InitMemoryChartLayout(profObj_.get(), mode, regId_, memInfo_, memSize_)) {
        WARN_LOG("Memory chart layout init failed, skip this replay");
        return;
    }
    originfunc_(hdl_, tilingKey_, blockDim_, &newArgsInfo_, smDesc_, stm_, cfgInfo_);
    rtError_t launchRet = rtStreamSynchronizeOrigin(stm_);
    if (launchRet != RT_ERROR_NONE) {
        WARN_LOG("%s, ret is %d.", DbiRecordTaskHelper::GetRtFailedLogPrefix(mode), launchRet);
        return;
    }
    DbiRecordTaskHelper::CollectData(profObj_.get(), mode, memSize_, memInfo_);
}

void HijackedFuncOfKernelLaunchWithHandleV2::ProfPost()
{
    if (profObj_->IsBBCountNeedGen()) {
        rtError_t bbLaunchRet = rtStreamSynchronizeOrigin(this->stm_);
        if (bbLaunchRet != RT_ERROR_NONE) {
            WARN_LOG("BB count kernel launch failed, ret is %d.", bbLaunchRet);
        } else {
            profObj_->GenBBcountFile(regId_, this->memSize_, this->memInfo_);
        }
    }
    for (const auto &task : DbiRecordTaskHelper::DBI_RECORD_TASKS) {
        RunDbiRecordTask(task.mode);
    }
    profObj_->PostProcess();
}

void HijackedFuncOfKernelLaunchWithHandleV2::SanitizerPre()
{
    // mssanitizer SIGINT 信号处理接管
    BindSigIntHandler();

    std::string kernelName = KernelContext::Instance().GetLaunchName();
    this->skipSanitizer_ = SkipSanitizerLaunch(kernelName, stm_, isSink_);
    DevMemManager::Instance().SetSkipKernelFlag(this->skipSanitizer_);
    if (!this->skipSanitizer_) {
        if (isSink_) { return; }
        ReportKernelSummary(launchId_);
        KernelContext::Instance().ReportKernelBinary(KernelContext::KernelHandlePtr{this->hdl_});
        RunDBITask(&this->hdl_, this->tilingKey_);
        KernelContext::LaunchEvent event;
        if (!KernelContext::Instance().GetLastLaunchEvent(event)) { return; }

        rtDevBinary_t binary;
        KernelContext::KernelHandlePtr hdl{event.hdl};
        if (!KernelContext::Instance().GetDevBinary(hdl, binary, true) &&
            !KernelContext::Instance().GetDevBinary(hdl, binary, false)) { return; }

        std::map<std::string, Elf64_Shdr> headers;
        if (!GetSectionHeaders(binary, headers)) {
            return;
        }

        sections_ = GetAllocSectionHeaders(headers);
        ReportSectionsMalloc(event.pcStartAddr, sections_);
        auto &opMemInfo = KernelContext::Instance().GetOpMemInfo();
        ReportOverflowMalloc(opMemInfo);
        /// 入队算子输入个数和tiling
        MemoryManage::Instance().CacheMemoryCount(opMemInfo.inputParamsAddrInfos.size() + 1);
        /// 入队空的extra触发MemoryManage类的内存筛选
        if (opMemInfo.inputParamsAddrInfos.size() > 0) {
            MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(0x0,
                opMemInfo.inputParamsAddrInfos[0].memInfoSrc, 0x0, false);
        }
    }
    this->memInfo_ = InitSanitizerLaunch(this->blockDim_, &recordParams_);
    if (this->memInfo_) {
        ExpandArgs(&this->newArgsInfo_, this->argsVec_, this->memInfo_, hostInput_, DBITaskConfig::Instance().argsSize_);
    }
    auto ret = aclrtSetOpExecuteTimeOutOrigin(12);
    DEBUG_LOG("after aclrtSetOpExecuteTimeOutOrigin ret %d.", ret);

    MemoryGuard::Instance().FillAllMemGuard();
}

HijackedFuncOfKernelLaunchWithHandleV2::HijackedFuncOfKernelLaunchWithHandleV2()
    : HijackedFuncOfKernelLaunchWithHandleV2::HijackedFuncType(
    std::string(RuntimeLibName()), std::string("rtKernelLaunchWithHandleV2")) {}

void HijackedFuncOfKernelLaunchWithHandleV2::Pre(void *hdl, const uint64_t tilingKey, uint32_t blockDim,
    rtArgsEx_t *argsInfo, rtSmDesc_t *smDesc, rtStream_t stm, const rtTaskCfgInfo_t *cfgInfo)
{
    LogRtArgsExt(argsInfo);
    InitParam(hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo);
    if (argsInfo == nullptr) {
        WARN_LOG("argsInfo is null, stop hijackting.");
        return;
    }
    auto bbCountTask = [this, tilingKey](const std::string &outputPath = "") {
        DBITaskConfig::Instance().argsSize_ = GetArgsSize(&newArgsInfo_);
        if (BBCountDumper::Instance().Replace(&hdl_, tilingKey, launchId_, outputPath)) {
            memSize_ = BBCountDumper::Instance().GetMemSize(regId_, outputPath);
            memInfo_ = InitMemory(memSize_);
            if (memInfo_ != nullptr) {
                ExpandArgs(&newArgsInfo_, argsVec_, memInfo_, hostInput_, DBITaskConfig::Instance().argsSize_);
            }
        }
    };

    if (IsOpProf()) {
        if (ProfConfig::Instance().IsSimulator()) {
            profObj_->ProfInit(hdl, nullptr, false);
        } else {
            auto func = [hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo]() {
                return (rtKernelLaunchWithHandleV2Origin(hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo) == RT_ERROR_NONE);
            };
            ProfPreForInstrProf(func, bbCountTask, stm);
        }
    }

    if (IsSanitizer()) {
        SanitizerPre();
    }
}

rtError_t HijackedFuncOfKernelLaunchWithHandleV2::Call(void *hdl, const uint64_t tilingKey, uint32_t blockDim,
    rtArgsEx_t *argsInfo, rtSmDesc_t *smDesc, rtStream_t stm, const rtTaskCfgInfo_t *cfgInfo)
{
    SanitizerLaunchGuard launchGuard;
    if (launchGuard.ShouldBypass()) {
        if (originfunc_ == nullptr) {
            return EmptyFunc();
        }
        return originfunc_(hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo);
    }
    Pre(hdl, tilingKey, blockDim, argsInfo, smDesc, stm, cfgInfo);
    if (originfunc_ == nullptr) {
        ERROR_LOG("HijackedFuncOfKernelLaunchWithHandleV2 Hijacked func pointer is nullptr.");
        return EmptyFunc();
    }
    if (IsOpProf() && profObj_ && !profObj_->IsNeedRunOriginLaunch()) {
        return Post(RT_ERROR_NONE);
    }
    return Post(originfunc_(this->hdl_, tilingKey, blockDim, &this->newArgsInfo_, smDesc, stm, cfgInfo));
}

void HijackedFuncOfKernelLaunchWithHandleV2::SanitizerPost()
{
    if ((this->memInfo_ || isSink_) && !this->skipSanitizer_) {
        if (isSink_) {
            // sink 仅登记异步 dump，不回传指令块，不能建立普通 kernel 回传组。
            SyncStreamWithInterrupt(this->stm_);
            MemoryGuard::Instance().CheckAllMemGuard();
            KernelDumper::Instance().LaunchDumpTask(stm_);
            return;
        }

        // wait for kernel execution done, and catch potential exception
        const KernelReportScope reportScope(SyncStreamWithInterrupt(this->stm_));

        MemoryGuard::Instance().CheckAllMemGuard();

        KernelContext::LaunchEvent event;
        KernelContext::Instance().GetLaunchEvent(launchId_, event);

        ReportOpMallocInfo(&this->newArgsInfo_, KernelContext::Instance().GetOpMemInfo());
        FinalizeSanitizerLaunch(this->memInfo_, this->blockDim_, &recordParams_);
        ReportSectionsFree(event.pcStartAddr, sections_);
        ReportOverflowFree(KernelContext::Instance().GetOpMemInfo());
        ReportOpFreeInfo(KernelContext::Instance().GetOpMemInfo());
        ExitAfterProcess();
    }
}

rtError_t HijackedFuncOfKernelLaunchWithHandleV2::Post(rtError_t ret)
{
    if (!this->argsInfo_) {
        return ret;
    }
    // 将拷贝出的信息落盘
    if (IsSanitizer()) {
        SanitizerPost();
    }
    if (IsOpProf() && profObj_) {
        if (ProfConfig::Instance().IsSimulator()) {
            rtStreamSynchronizeOrigin(this->stm_);
            profObj_->ProfData();
        } else {
            ProfPost();
        }
    }
    KernelContext::Instance().ClearArgsInfo();
    DevMemManager::Instance().Free();
    return ret;
}
