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
#include <vector>
#include "mockcpp/mockcpp.hpp"
#define private public
#define protected public
#include "runtime/inject_helpers/ProfConfig.h"
#include "acl_rt_impl/HijackedFunc.h"
#undef private
#undef protected
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "injectors/ContextMockHelper.h"
#include "runtime/inject_helpers/ProfConfig.h"
#include "core/FuncSelector.h"
#include "runtime/inject_helpers/DBITask.h"
#include "runtime/inject_helpers/InstrReport.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "runtime/inject_helpers/SyncStreamWithInterrupt.h"
#include "runtime/inject_helpers/RegisterContext.h"
using namespace std;

class HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest : public ContextMockHelper {};

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | Call
 * |  用例名  | mock_valid_hijacked_input_then_test_call_expect_ok
 * | 用例描述 | 工具类型为SANITIZER时，传入合法func/gridDim/blockDim/hostArgs/placeHolder，
 * |          | 校验SIMT劫持Call能正确归一化func并完成原始launch，返回ACL_SUCCESS
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, mock_valid_hijacked_input_then_test_call_expect_ok) {
    FuncSelector::Instance().Set(ToolType::SANITIZER);
    aclrtStream stream = &placeholder_;
    aclrtLaunchKernelCfg cfg{};
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    uint32_t aaa = 10;
    aclrtPlaceHolderInfo placeHolderArray{10, 10};
    dim3 gridDim{2, 1, 1};
    dim3 blockDim{8, 1, 1};
    ASSERT_EQ(inst.Call(funcHandle_, gridDim, blockDim, 0, stream, &cfg, &aaa, sizeof(aaa), &placeHolderArray, 1),
        ACL_SUCCESS);
}

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | InitParam
 * |  用例名  | dyn_ubuf_size_param_overrides_cfg
 * | 用例描述 | 工具类型为SANITIZER且cfg未携带DYN_UBUF_SIZE时，校验SIMT启动参数中的
 * |          | dynUbufSize被写入本次LaunchContext，边界计算与dump不再退回“未知”
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, dyn_ubuf_size_param_overrides_cfg) {
    FuncSelector::Instance().Set(ToolType::SANITIZER);
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    aclrtLaunchKernelCfg cfg{};
    uint32_t aaa = 10;
    aclrtPlaceHolderInfo placeHolderArray{10, 10};
    dim3 gridDim{2, 1, 1};
    dim3 blockDim{8, 1, 1};
    ASSERT_TRUE(inst.InitParam(funcHandle_, gridDim, blockDim, 40960, &placeholder_, &cfg, &aaa, sizeof(aaa),
        &placeHolderArray, 1));
    ASSERT_NE(inst.launchCtx_, nullptr);
    EXPECT_TRUE(inst.launchCtx_->IsSimtUbDynamicSizeKnown());
    EXPECT_EQ(inst.launchCtx_->GetSimtUbDynamicSize(), 40960U);
}

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | Call
 * |  用例名  | input_nullptr_then_test_call_expect_no_core_dump
 * | 用例描述 | 工具类型为SANITIZER时，func/gridDim/blockDim/stream等入参全部为空，
 * |          | 校验SIMT劫持Call在空入参场景下不崩溃、不打印ERROR日志，返回ACL_SUCCESS
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, input_nullptr_then_test_call_expect_no_core_dump) {
    FuncSelector::Instance().Set(ToolType::SANITIZER);
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    testing::internal::CaptureStdout();
    auto ret = inst.Call(nullptr, dim3{}, dim3{}, 0, nullptr, nullptr, nullptr, 0, nullptr, 0);
    string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(ret, ACL_SUCCESS);
    ASSERT_EQ(capture.find("ERROR"), std::string::npos);
}

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | Pre / Post
 * |  用例名  | call_function_msprof_simulator_init
 * | 用例描述 | 工具类型为PROF且isSimulator=true时，校验SIMT劫持走仿真prof采集分支，
 * |          | Pre/Post正常执行且返回ACL_SUCCESS
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, call_function_msprof_simulator_init) {
    FuncSelector::Instance().Set(ToolType::PROF);
    std::string r;
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(r));
    ProfConfig::Instance().profConfig_.isSimulator = true;
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    inst.profObj_ = std::make_shared<ProfDataCollect>(nullptr);
    inst.Pre(nullptr, dim3{}, dim3{}, 0, nullptr, nullptr, nullptr, 0, nullptr, 0);
    EXPECT_TRUE(inst.Post(ACL_SUCCESS) == ACL_SUCCESS);
}

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | Pre / Post
 * |  用例名  | prof_gen_bbfile_and_dbifile_fail
 * | 用例描述 | 工具类型为PROF且isSimulator=false时，mock BB Count与Memory Chart需要生成但
 * |          | RunDBITask失败，校验SIMT劫持prof采集不崩溃，返回ACL_SUCCESS
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, prof_gen_bbfile_and_dbifile_fail) {
    FuncSelector::Instance().Set(ToolType::PROF);
    ProfConfig::Instance().profConfig_.isSimulator = false;
    MOCKER(&ProfDataCollect::IsBBCountNeedGen).stubs().will(returnValue(true));
    MOCKER(&ProfDataCollect::IsMemoryChartNeedGen).stubs().will(returnValue(true));
    MOCKER(&RunDBITask, FuncContextSP(*)(const LaunchContextSP &)).stubs().will(returnValue(false));
    aclrtStream stream = &placeholder_;
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    aclrtLaunchKernelCfg cfg{};
    uint32_t aaa = 10;
    aclrtPlaceHolderInfo placeHolderArray{10, 10};
    dim3 gridDim{2, 1, 1};
    dim3 blockDim{8, 1, 1};
    inst.profObj_ = std::make_shared<ProfDataCollect>(nullptr);
    inst.Pre(funcHandle_, gridDim, blockDim, 0, stream, &cfg, &aaa, sizeof(aaa), &placeHolderArray, 1);
    EXPECT_TRUE(inst.Post(ACL_SUCCESS) == ACL_SUCCESS);
    GlobalMockObject::verify();
}

/**
 * |  用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | ProfPost
 * |  用例名  | test_operand_record_expand_args_failed
 * | 用例描述 | 工具类型为PROF时，mock OperandRecord需要生成但InitMemory返回空，
 * |          | 校验SIMT劫持OperandRecord插桩在ExpandArgs失败路径下打印错误日志且不崩溃
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, test_operand_record_expand_args_failed) {
   FuncSelector::Instance().Set(ToolType::PROF);
   ProfConfig::Instance().profConfig_.isSimulator = false;
   MOCKER(&ProfDataCollect::IsOperandRecordNeedGen).stubs().will(returnValue(true));
   MOCKER(&RunDBITask, FuncContextSP(*)(const LaunchContextSP &)).stubs().will(returnValue(false));
   uint8_t *testBuffer = nullptr;
   MOCKER(&InitMemory, uint8_t * (*)(uint64_t)).stubs().will(returnValue(testBuffer));
   MOCKER(&rtGetL2CacheOffsetOrigin).stubs().will(returnValue(ACL_SUCCESS));
   HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
   aclrtLaunchKernelCfg cfg{};
   uint32_t aaa = 10;
   aclrtPlaceHolderInfo placeHolderArray{10, 10};
   auto func = []() -> void {};
   inst.refreshParamFunc_ = func;
   aclrtStream stream = &placeholder_;
   inst.profObj_ = std::make_shared<ProfDataCollect>(nullptr);
   dim3 gridDim{2, 1, 1};
   dim3 blockDim{8, 1, 1};
   inst.Pre(funcHandle_, gridDim, blockDim, 0, stream, &cfg, &aaa, sizeof(aaa), &placeHolderArray, 1);
   testing::internal::CaptureStdout();
   inst.ProfPost();
   string capture = testing::internal::GetCapturedStdout();
   ASSERT_NE(capture.find("ExpandArgs failed"), std::string::npos);
   GlobalMockObject::verify();
}

struct SectionOrderCounter {
    uint32_t sectionsCallSeq = 0;
    uint32_t sanitizerInitCallSeq = 0;
    uint32_t callSeq = 0;
    void Reset() { sectionsCallSeq = 0; sanitizerInitCallSeq = 0; callSeq = 0; }
};

static SectionOrderCounter g_sectionOrder;

using GetSectionHeadersVecFn = bool (*)(std::vector<char> const &, std::map<std::string, Elf64_Shdr> &);

static bool GetSectionHeadersStub(std::vector<char> const &binary, std::map<std::string, Elf64_Shdr> &headers)
{
    Elf64_Shdr header{};
    header.sh_flags = SHF_ALLOC;
    headers[".text"] = header;
    return true;
}

static void ReportSectionsMallocStub(uint64_t pcStartAddr, std::vector<Elf64_Shdr> const &headers)
{
    (void)pcStartAddr;
    (void)headers;
    g_sectionOrder.sectionsCallSeq = ++g_sectionOrder.callSeq;
}

static uint8_t *SanitizerInitStub(uint64_t blockDim, const LaunchRecordParams *params) {
    (void)blockDim;
    EXPECT_NE(params, nullptr);
    g_sectionOrder.sanitizerInitCallSeq = ++g_sectionOrder.callSeq;
    return nullptr;
}

/**
 * | 用例集  | HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest
 * | 测试函数 | SanitizerPre
 * | 用例名  | sanitizer_pre_expect_sections_malloc_before_sanitizer_init
 * | 用例描述 | 工具类型为SANITIZER时，校验SIMT-HostArgs劫持SanitizerPre中
 * |          | ReportSectionsMalloc 在 __sanitizer_init 之前调用，
 * |          | 确保 hostMemoryInfoPtr 在 __sanitizer_init 时已包含 section（Issue 5 回归）。
 */
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, sanitizer_pre_expect_sections_malloc_before_sanitizer_init) {
    FuncSelector::Instance().Set(ToolType::SANITIZER);
    g_sectionOrder.Reset();

    MOCKER(&BindSigIntHandler).stubs();
    MOCKER(&SkipSanitizerLaunch).stubs().will(returnValue(false));
    MOCKER(&ReportKernelSummary, void(*)(LaunchContextSP)).stubs();
    MOCKER(&aclrtGetDeviceImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalDevice::Notify).stubs().will(returnValue(0));
    MOCKER(&aclrtMemcpyImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&RunDBITask, FuncContextSP(*)(const LaunchContextSP &)).stubs().will(returnValue(FuncContextSP{}));
    MOCKER(&ReportOpMallocInfo, void(*)(const AclrtLaunchArgsInfo &, OpMemInfo &)).stubs();
    GetSectionHeadersVecFn getSectionHeadersFn = &GetSectionHeaders;
    MOCKER(getSectionHeadersFn).stubs().will(invoke(GetSectionHeadersStub));
    MOCKER(ReportSectionsMalloc).stubs().will(invoke(ReportSectionsMallocStub));
    MOCKER(InitSanitizerLaunch).stubs().will(invoke(SanitizerInitStub));

    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    aclrtLaunchKernelCfg cfg{};
    uint32_t aaa = 10;
    aclrtPlaceHolderInfo placeHolderArray{10, 10};
    dim3 gridDim{2, 1, 1};
    dim3 blockDim{8, 1, 1};
    inst.Pre(funcHandle_, gridDim, blockDim, 0, &placeholder_, &cfg, &aaa, sizeof(aaa), &placeHolderArray, 1);

    ASSERT_NE(g_sectionOrder.sectionsCallSeq, 0U);
    ASSERT_NE(g_sectionOrder.sanitizerInitCallSeq, 0U);
    ASSERT_LT(g_sectionOrder.sectionsCallSeq, g_sectionOrder.sanitizerInitCallSeq);
    GlobalMockObject::verify();
}

// Failed preparation must not publish parameters to the next BBCount task.
TEST_F(HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsTest, prepare_failure_does_not_leave_compiler_args)
{
    DBITaskConfig::Instance().Reset();
    HijackedFuncOfAclrtLaunchSIMTKernelWithHostArgsImpl inst;
    inst.refreshParamFunc_ = []() {};
    inst.launchCtx_ = std::make_shared<LaunchContext>(tilingFuncCtx_, argsBinCtx_,
        LaunchParam{1, nullptr, true, 1});
    MOCKER(&InitMemory).stubs().will(returnValue(static_cast<uint8_t *>(nullptr)));
    EXPECT_FALSE(inst.PrepareDbiTask(ProfDBIType::INSTR_PROF_START, 64));
    EXPECT_TRUE(DBITaskConfig::Instance().extraCompilerArgs_.empty());
    DBITaskConfig::Instance().Reset();
}
