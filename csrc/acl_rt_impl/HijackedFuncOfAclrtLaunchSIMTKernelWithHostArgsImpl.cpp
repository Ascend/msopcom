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

// 该文件主要实现注入函数的功能，其配合被劫持函数的别名，实现新的劫持函数功能

#include "HijackedFunc.h"
#include "utils/InjectLogger.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "core/FuncSelector.h"
#include "utils/Protocol.h"
#include "utils/Serialize.h"
#include "runtime/RuntimeOrigin.h"
#include "runtime/inject_helpers/ProfConfig.h"
#include "runtime/inject_helpers/ProfDataCollect.h"
#include "runtime/inject_helpers/MemoryContext.h"
#include "runtime/inject_helpers/LaunchManager.h"
#include "runtime/inject_helpers/ArgsRawContext.h"
#include "runtime/inject_helpers/ArgsManager.h"
#include "runtime/inject_helpers/DevMemManager.h"
#include "runtime/inject_helpers/FuncManager.h"
#include "runtime/inject_helpers/InstrReport.h"
#include "runtime/inject_helpers/KernelReplacement.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/BBCountDumper.h"
#include "runtime/inject_helpers/DBITask.h"
#include "runtime/inject_helpers/DbiRecordTaskHelper.h"
#include "runtime/inject_helpers/LaunchArgs.h"
#include "runtime/inject_helpers/LocalDevice.h"
#include "runtime/inject_helpers/SyncStreamWithInterrupt.h"

HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtLaunchSIMTKernelWithHostArgsImpl") {}

static void ReportKernelBinary(const RegisterContextSP &regCtx) {
    auto const &elfData = regCtx->GetElfData();
    int32_t deviceId = 0;
    aclrtGetDeviceImplOrigin(&deviceId);
    LocalDevice::GetInstance(deviceId).NotifyKernelBinary(elfData);
}

bool HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::InitParam(void *func, dim3 gridDim, dim3 blockDim,
    size_t dynUbufSize, aclrtStream stream, aclrtLaunchKernelCfg *cfg, void *hostArgs, size_t argsSize,
    aclrtPlaceHolderInfo *placeHolderArray, size_t placeHolderNum) {
    // 归一化入参 func：可能是核函数符号，统一转成 func handle，后续都用它
    aclrtFuncHandle resolvedFunc = ResolveFuncHandle(func);
    DEBUG_LOG("SIMT-HostArgs InitParam: raw func=%p, resolved funcHandle=%p", func, static_cast<void *>(resolvedFunc));
    refreshParamFunc_ = [this, resolvedFunc, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs, argsSize,
                            placeHolderArray, placeHolderNum]() {
        funcHandle_ = resolvedFunc;
        DEBUG_LOG("SIMT-HostArgs refreshParamFunc_: reset funcHandle_=%p (original captured)",
            static_cast<void *>(funcHandle_));
        gridDim_ = gridDim;
        blockDim_ = blockDim;
        dynUbufSize_ = dynUbufSize;
        stream_ = stream;
        cfg_ = cfg;
        hostArgs_ = hostArgs;
        argsSize_ = argsSize;
        placeHolderNum_ = placeHolderNum;
        devId_ = DeviceContext::GetRunningDeviceId();
        skipSanitizer_ = false;
        if (placeHolderArray) {
            placeHolderArray_.resize(placeHolderNum);
            for (size_t i = 0; i < placeHolderNum; i++) {
                placeHolderArray_[i].addrOffset = placeHolderArray[i].addrOffset;
                placeHolderArray_[i].dataOffset = placeHolderArray[i].dataOffset;
            }
        }
    };
    refreshParamFunc_();
    auto funcCtx = FuncManager::Instance().GetContext(funcHandle_);
    if (funcCtx == nullptr) {
        funcCtx = CreateFuncContext(funcHandle_);
    }
    if (funcCtx && funcCtx->GetRegisterContext()->GetMagic() == RT_DEV_BINARY_MAGIC_ELF_AICPU) {
        return false;
    }
    DEBUG_LOG("SIMT-HostArgs InitParam: funcHandle=%p kernelName=%s", static_cast<void *>(funcHandle_),
        funcCtx ? funcCtx->GetKernelName().c_str() : "null");
    argsCtx_ = ArgsManager::Instance().CreateContext(hostArgs, argsSize, placeHolderArray_);
    blockNum_ = gridDim.x * gridDim.y * gridDim.z;
    launchCtx_ = LaunchManager::Local().CreateContext(funcHandle_, blockNum_, stream, cfg, argsCtx_, dynUbufSize_);
    if (launchCtx_ == nullptr) {
        DEBUG_LOG("Create launch context failed");
        return false;
    }
    funcCtx_ = launchCtx_->GetFuncContext();
    regId_ = funcCtx_->GetRegisterContext()->GetRegisterId();
    isSink_ = LaunchManager::GetStreamInfo(stream).binded;
    if (IsOpProf()) {
        profObj_ = std::make_shared<ProfDataCollect>(launchCtx_);
    }
    bool needMemLengthInfo = (IsOpProf() && profObj_ && profObj_->IsNeedDumpContext()) || IsSanitizer();
    if (needMemLengthInfo) {
        auto &memInfo = LaunchManager::Local().GetCurrentMemInfo();
        launchCtx_->UpdateOpMemInfoByAdump(memInfo);
    }
    LaunchManager::Local().ArchiveMemInfo();
    return true;
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::ProfPre(const std::function<bool(void)> &func,
    const std::function<void(const std::string &)> &bbCountTask, aclrtStream stm) {
    profObj_->ProfInit(nullptr, nullptr, false); // pc_start落盘txt文件
    profObj_->ProfData(stm, func);
    if (profObj_->IsBBCountNeedGen() && bbCountTask != nullptr) {
        refreshParamFunc_();
        bbCountTask(ProfDataCollect::GetAicoreOutputPath(devId_));
    }
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::SanitizerPre() {
    // mssanitizer SIGINT 信号处理接管
    BindSigIntHandler();

    std::string kernelName = launchCtx_->GetFuncContext()->GetKernelName();
    skipSanitizer_ = SkipSanitizerLaunch(kernelName, stream_, isSink_);
    if (skipSanitizer_) {
        return;
    }
    if (isSink_) {
        return;
    }
    ReportKernelSummary(launchCtx_);
    ReportKernelBinary(launchCtx_->GetFuncContext()->GetRegisterContext());

    // 获取原始参数信息（DBI 不需要 expanded args）
    auto argsRawCtx = std::static_pointer_cast<ArgsRawContext>(launchCtx_->GetArgsContext());
    hostArgs_ = argsRawCtx->GetArgs();
    argsSize_ = argsRawCtx->GetArgsSize();
    placeHolderArray_ = argsRawCtx->GetPlaceholderInfo();
    placeHolderNum_ = static_cast<uint32_t>(placeHolderArray_.size());

    auto newFuncCtx = RunDBITask(launchCtx_);
    if (newFuncCtx) {
        DEBUG_LOG("SIMT-HostArgs SanitizerPre DBI: oldHandle=%p newHandle=%p oldName=%s newName=%s",
            static_cast<void *>(funcHandle_), static_cast<void *>(newFuncCtx->GetFuncHandle()),
            launchCtx_->GetFuncContext()->GetKernelName().c_str(), newFuncCtx->GetKernelName().c_str());
        funcCtx_ = newFuncCtx;
        launchCtx_->SetDBIFuncCtx(funcCtx_);
        funcHandle_ = funcCtx_->GetFuncHandle();
    }

    // 注册 section 内存和 input 内存（必须在 __sanitizer_init 之前，
    // 这样 hostMemoryInfoPtr 才能在 device 侧在线检测时包含 section）
    if (funcCtx_ && !funcCtx_->isAiCpu) {
        auto const &elfData = funcCtx_->GetRegisterContext()->GetElfData();
        std::map<std::string, Elf64_Shdr> headers;
        if (GetSectionHeaders(elfData, headers)) {
            sections_ = GetAllocSectionHeaders(headers);
            auto startPC = funcCtx_->GetStartPC();
            ReportSectionsMalloc(startPC, sections_);
        }
    }

    AclrtLaunchArgsInfo launchInfo{};
    launchInfo.hostArgs = hostArgs_;
    launchInfo.argsSize = argsSize_;
    launchInfo.placeHolderArray = reinterpret_cast<aclrtPlaceHolderInfo *>(placeHolderArray_.data());
    launchInfo.placeHolderNum = placeHolderNum_;
    ReportOpMallocInfo(launchInfo, LaunchManager::Local().GetCurrentMemInfo());

    memInfo_ = InitSanitizerLaunch(blockNum_, &launchCtx_->GetRecordParams());
    if (memInfo_ == nullptr) {
        return;
    }

    // expand args（必须在 __sanitizer_init 之后，因为需要 memInfo_ 指针）
    auto argsCtx = launchCtx_->GetArgsContext();
    if (!argsCtx->ExpandArgs(&memInfo_, sizeof(uintptr_t), DBITaskConfig::Instance().argsSize_)) {
        WARN_LOG("Expand sanitizer kernel args failed.");
        return;
    }
    argsRawCtx = std::static_pointer_cast<ArgsRawContext>(argsCtx);
    hostArgs_ = argsRawCtx->GetArgs();
    argsSize_ = argsRawCtx->GetArgsSize();
}

// 调优自定义插桩统一调用此函数
bool HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::PrepareDbiTask(ProfDBIType mode, uint64_t memSize) {
    // 每次调用插桩前需要清理插桩用到的成员变量，保证不被上次插桩污染
    refreshParamFunc_();
    KernelMatcher::Config matchConfig;
    std::string path = GetEnv(DEVICE_PROF_DUMP_PATH_ENV);
    std::string pluginPath = ProfConfig::Instance().GetPluginPath(mode);
    std::vector<std::string> extraArgs;
    std::string tuneLogPath;
    DbiRecordTaskHelper::AppendExtraInfo(mode, ProfDataCollect::GetAicoreOutputPath(devId_), tuneLogPath, extraArgs);
    newArgsCtx_ = launchCtx_->GetArgsContext()->Clone();
    memSize_ = memSize;
    memInfo_ = InitMemory(memSize_);
    if (memInfo_ == nullptr || newArgsCtx_ == nullptr ||
        !newArgsCtx_->ExpandArgs(&memInfo_, sizeof(uintptr_t), DBITaskConfig::Instance().argsSize_)) {
        WARN_LOG("Stub run failed, because of ExpandArgs failed, dbi mode is %d", static_cast<uint32_t>(mode));
        return false;
    }
    // Publish compiler arguments only after preparation succeeds.
    DBITaskConfig::Instance().Init(BIType::CUSTOMIZE, pluginPath, matchConfig, path, tuneLogPath, extraArgs);
    auto argsRawCtx = std::static_pointer_cast<ArgsRawContext>(newArgsCtx_);
    auto newFuncCtx = RunDBITask(launchCtx_);
    if (newFuncCtx) {
        DEBUG_LOG("SIMT-HostArgs PrepareDbiTask DBI: mode=%u oldHandle=%p newHandle=%p oldName=%s newName=%s",
            static_cast<uint32_t>(mode), static_cast<void *>(funcHandle_),
            static_cast<void *>(newFuncCtx->GetFuncHandle()), launchCtx_->GetFuncContext()->GetKernelName().c_str(),
            newFuncCtx->GetKernelName().c_str());
        funcCtx_ = newFuncCtx;
        funcHandle_ = funcCtx_->GetFuncHandle();
        launchCtx_->SetDBIFuncCtx(funcCtx_);
        placeHolderArray_ = argsRawCtx->GetPlaceholderInfo();
        hostArgs_ = argsRawCtx->GetArgs();
        argsSize_ = argsRawCtx->GetArgsSize();
        return true;
    }
    WARN_LOG("New function context get failed, dbi mode is %d", static_cast<uint32_t>(mode));
    return false;
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::ProfPreForInstrProf(const std::function<bool(void)> &func,
    const std::function<void(const std::string &)> &bbCountTask, rtStream_t stream) {
    auto funcStub = [this]() {
        return (aclrtLaunchSIMTKernelWithHostArgsImplOrigin(funcHandle_, gridDim_, blockDim_, dynUbufSize_, stream_,
                    cfg_, hostArgs_, argsSize_, placeHolderArray_.data(), placeHolderArray_.size()) == ACL_SUCCESS);
    };
    if (profObj_->IsPCSamplingNeedGen() && launchCtx_->GetFuncContext()->GetRegisterContext()->HasSimtSymbol()) {
        if (PrepareDbiTask(ProfDBIType::INSTR_PROF_START, INSTR_PROF_MEMSIZE)) {
            profObj_->InstrProfData(stream, funcStub);
            profObj_->GenRecordData(memSize_, memInfo_, PCOFFSET_RECORD);
        }
        if (launchCtx_->GetDBIFuncCtx() == nullptr) {
            WARN_LOG("Failed to get pcsampling start pc");
        } else {
            auto kernelAddr = launchCtx_->GetDBIFuncCtx()->GetKernelPC();
            WriteStringToFile(JoinPath({ProfDataCollect::GetAicoreOutputPath(devId_), "pc_start_pcsampling.txt"}),
                NumToHexString(kernelAddr), std::fstream::out | std::fstream::binary);
        }
    }
    ProfDBIType timelineType;
    if (profObj_->IsTimelineNeedGen(timelineType)) {
        if (PrepareDbiTask(timelineType, INSTR_PROF_MEMSIZE)) {
            profObj_->InstrProfData(stream, funcStub);
        }
    }
    refreshParamFunc_();
    ProfPre(func, bbCountTask, stream);
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::Pre(void *func, dim3 gridDim, dim3 blockDim,
    size_t dynUbufSize, aclrtStream stream, aclrtLaunchKernelCfg *cfg, void *hostArgs, size_t argsSize,
    aclrtPlaceHolderInfo *placeHolderArray, size_t placeHolderNum) {
    if (!InitParam(
            func, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs, argsSize, placeHolderArray, placeHolderNum)) {
        DEBUG_LOG("Invalid param, stop hijack this launch.");
        return;
    }
    auto bbCountTask = [this](const std::string &outputPath = "") {
        DBITaskConfig::Instance().argsSize_ = launchCtx_->GetArgsContext()->GetLastParamOffset();
        auto stubCtx = BBCountDumper::Instance().Replace(launchCtx_, outputPath);
        if (stubCtx == nullptr) {
            return;
        }
        funcCtx_ = stubCtx;
        launchCtx_->SetDBIFuncCtx(funcCtx_);
        funcHandle_ = funcCtx_->GetFuncHandle();
        memSize_ = BBCountDumper::Instance().GetMemSize(regId_, outputPath);
        memInfo_ = InitMemory(memSize_);
        if (memInfo_ != nullptr) {
            newArgsCtx_ = launchCtx_->GetArgsContext()->Clone();
            if (newArgsCtx_ == nullptr ||
                !newArgsCtx_->ExpandArgs(&memInfo_, sizeof(uintptr_t), DBITaskConfig::Instance().argsSize_)) {
                WARN_LOG("bbCountTask expand args failed.");
                return;
            }
            auto argsRawCtx = std::static_pointer_cast<ArgsRawContext>(newArgsCtx_);
            hostArgs_ = argsRawCtx->GetArgs();
            argsSize_ = argsRawCtx->GetArgsSize();
            placeHolderArray_ = argsRawCtx->GetPlaceholderInfo();
        }
    };
    if (IsOpProf() && profObj_) {
        if (ProfConfig::Instance().IsSimulator()) {
            profObj_->ProfInit(nullptr, nullptr, false); // 完全切换至aclrt接口时需要删除该函数入参
        } else {
            auto function = [func, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs, argsSize, placeHolderArray,
                                placeHolderNum]() {
                return (aclrtLaunchSIMTKernelWithHostArgsImplOrigin(func, gridDim, blockDim, dynUbufSize, stream, cfg,
                            hostArgs, argsSize, placeHolderArray, placeHolderNum) == ACL_SUCCESS);
            };
            ProfPreForInstrProf(function, bbCountTask, stream);
        }
    }
    if (IsSanitizer()) {
        this->SanitizerPre();
    }
}
aclError HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::Call(void *func, dim3 gridDim, dim3 blockDim,
    size_t dynUbufSize, aclrtStream stream, aclrtLaunchKernelCfg *cfg, void *hostArgs, size_t argsSize,
    aclrtPlaceHolderInfo *placeHolderArray, size_t placeHolderNum) {
    SanitizerLaunchGuard launchGuard;
    if (launchGuard.ShouldBypass()) {
        if (originfunc_ == nullptr) {
            return EmptyFunc();
        }
        return originfunc_(func, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs, argsSize,
            placeHolderArray, placeHolderNum);
    }
    Pre(func, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs, argsSize, placeHolderArray, placeHolderNum);
    if (originfunc_ == nullptr) {
        ERROR_LOG("%s Hijacked func pointer is nullptr.", __FUNCTION__);
        return EmptyFunc();
    }
    if (IsOpProf() && profObj_ && !profObj_->IsNeedRunOriginLaunch()) {
        return Post(ACL_SUCCESS);
    }
    DEBUG_LOG("SIMT-HostArgs Call: launch funcHandle=%p, funcCtx kernelName=%s", static_cast<void *>(funcHandle_),
        funcCtx_ ? funcCtx_->GetKernelName().c_str() : "null");
    return Post(originfunc_(funcHandle_, gridDim, blockDim, dynUbufSize, stream, cfg, hostArgs_, argsSize_,
        placeHolderArray_.data(), placeHolderArray_.size()));
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::SanitizerPost() {
    if (skipSanitizer_) {
        // 对于 <<<>>> 场景，编译器也会在算子调用符处插入 __sanitizer_finalize，因此为了防止
        // 编译器插入的 __sanitizer_finalize 生效，需要在此处将记录内存状态设置为失效
        DevMemManager::Instance().SetMemoryInitFlag(false);
    } else if (isSink_) {
        aclrtSynchronizeStreamImplOrigin(stream_);
        KernelDumper::Instance().LaunchDumpTask(stream_, true);
    } else if (memInfo_) {
        if (launchCtx_ == nullptr) {
            return;
        }

        // wait for kernel execution done, and catch potential exception
        const KernelReportScope reportScope(SyncStreamWithInterrupt(stream_));

        if (!funcCtx_->isAiCpu) {
            auto startPC = funcCtx_->GetStartPC();
            FinalizeSanitizerLaunch(memInfo_, blockNum_, &launchCtx_->GetRecordParams());
            ReportSectionsFree(startPC, sections_);
        } else {
            FinalizeSanitizerLaunch(memInfo_, blockNum_, &launchCtx_->GetRecordParams());
        }

        ReportOpFreeInfo(LaunchManager::Local().GetCurrentMemInfo());
        ExitAfterProcess();
    }
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::RunDbiRecordTask(ProfDBIType mode, const char *failedLog) {
    if (!DbiRecordTaskHelper::IsNeedGen(profObj_.get(), mode)) {
        return;
    }
    aclrtSynchronizeStreamImplOrigin(stream_);
    // Call 已消耗过一次算子输入；每次 DBI 重放前恢复输入到快照态，
    // 否则后续插桩读到的是被污染的数据（app 模式 Call 跳过 origin，输入未被消耗，无需恢复）
    if (!ProfConfig::Instance().IsAppReplay() && !MemoryContext::Instance().Restore()) {
        WARN_LOG("Restore input data before DBI record task failed, mode=%u", static_cast<uint32_t>(mode));
    }
    uint64_t memSize = DbiRecordTaskHelper::GetDbiRecordMemSize(mode, blockNum_, GetMaxBlockForDbi());
    // ACL 注册 ID 与 rt 注册表是两套编号，不能用 regId_ 查 rt 注册表；直接取本次 launch 的注册上下文
    // funcCtx_ 可能已被前置 DBI 流程替换为插桩/桩上下文，SIMT 识别必须用本次 launch 的原始注册上下文
    const RegisterContextSP regCtx = (launchCtx_ != nullptr && launchCtx_->GetFuncContext() != nullptr) ?
        launchCtx_->GetFuncContext()->GetRegisterContext() : nullptr;
    if (!PrepareDbiTask(mode, memSize) || originfunc_ == nullptr) {
        return;
    }
    if (mode == ProfDBIType::MEMORY_CHART &&
        !DbiRecordTaskHelper::InitMemoryChartLayout(profObj_.get(), mode, regCtx, memInfo_, memSize_)) {
        WARN_LOG("Memory chart layout init failed, skip this replay");
        return;
    }
    originfunc_(funcHandle_, gridDim_, blockDim_, dynUbufSize_, stream_, cfg_, hostArgs_, argsSize_,
        placeHolderArray_.data(), placeHolderArray_.size());
    aclError ret = aclrtSynchronizeStreamImplOrigin(stream_);
    if (ret == ACL_SUCCESS) {
        DbiRecordTaskHelper::CollectData(profObj_.get(), mode, memSize_, memInfo_);
        return;
    }
    WARN_LOG("%s", failedLog);
}

void HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::ProfPost() {
    if (profObj_->IsBBCountNeedGen()) {
        aclrtSynchronizeStreamImplOrigin(stream_);
        profObj_->GenBBcountFile(regId_, memSize_, memInfo_);
    }
    for (const auto &task : DbiRecordTaskHelper::DBI_RECORD_TASKS) {
        RunDbiRecordTask(task.mode, task.aclFailedLog);
    }
    profObj_->PostProcess();
}

aclError HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl::Post(aclError ret) {
    if (ret != ACL_SUCCESS) {
        return ret;
    }
    if (launchCtx_ == nullptr) {
        return ret;
    }
    if (IsSanitizer()) {
        SanitizerPost();
    }
    if (IsOpProf() && profObj_) {
        if (ProfConfig::Instance().IsSimulator()) {
            aclrtSynchronizeStreamImplOrigin(stream_);
            profObj_->ProfData();
        } else {
            ProfPost();
        }
    }
    DevMemManager::Instance().Free();
    return ret;
}
