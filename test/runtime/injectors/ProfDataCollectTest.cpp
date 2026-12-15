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

#include <sstream>

#define private public
#include "runtime/inject_helpers/ProfDataCollect.h"
#include "core/FuncSelector.h"
#include "runtime/inject_helpers/ProfConfig.h"
#undef private

#include <string>
#include <vector>
#include <thread>
#include <future>
#include <chrono>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>

#include <gtest/gtest.h>
#include "core/FunctionLoader.h"
#include "runtime/inject_helpers/BBCountDumper.h"
#include "runtime/inject_helpers/KernelContext.h"
#include "runtime/inject_helpers/RegisterManager.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/MemoryContext.h"
#include "runtime/inject_helpers/ProfTask.h"
#include "runtime/inject_helpers/KernelReplacement.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"

#include "runtime/RuntimeOrigin.h"
#include "ascendcl/AscendclOrigin.h"
#include "acl_rt_impl//AscendclImplOrigin.h"
#include "hccl/HcclOrigin.h"
#include "utils/FileSystem.h"
#include "utils/PipeCall.h"
#include "mockcpp/mockcpp.hpp"
#include "ascend_hal/AscendHalOrigin.h"
#include "core/DomainSocket.h"
#include "utils/ElfLoader.h"

constexpr uint64_t MEM_ADDR = 0x12c045400000U;
constexpr uint64_t MEM_SIZE = 0x1000U;
static bool GetValidNameFromBinary(const char *data, uint64_t length, std::vector<std::string> &kernelNames,
    std::vector<uint64_t> &kernelOffsets, bool &hasSimt) {
    hasSimt = false;
    kernelNames.emplace_back("valid_kernel_1234_mix_aic");
    kernelOffsets.emplace_back(0);
    return true;
}

class ProfDataCollectTest : public testing::Test {
public:
    static void SetUpTestCase() {}

    void SetUp() override
    {
        path_ = "./tmp";
    }
    void TearDown() override
    {
        RemoveAll(path_);
        GlobalMockObject::verify();
    }
    std::string path_;
};

TEST_F(ProfDataCollectTest, prof_success_when_app_replay)
{
    MOCKER(&setsockopt).stubs().will(returnValue(-1));
    MOCKER(&connect).stubs().will(returnValue(-1));
    MOCKER(&socket).stubs().will(returnValue(-1));
    MOCKER(&write).stubs().will(returnValue(-1));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = 0;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    MOCKER(rtProfSetProSwitchOrigin)
           .stubs().will(returnValue(RT_ERROR_NONE));
    MOCKER(aclrtSynchronizeStreamImplOrigin)
            .stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, instr_profile_runs_kernel_once_and_restores_memory) {
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    MessageOfProfConfig config{};
    config.profWarmUpTimes = 0;
    ProfConfig::Instance().Init(config);
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path_));
    MOCKER(&MemoryContext::Backup).expects(once()).will(returnValue(true));
    MOCKER(&MemoryContext::Restore).expects(once()).will(returnValue(true));
    MOCKER(aclrtSynchronizeStreamImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_stop_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    ProfDataCollect collector;
    int launchCount = 0;
    EXPECT_TRUE(collector.InstrProfData(nullptr, [&launchCount] {
        ++launchCount;
        return true;
    }));
    EXPECT_EQ(launchCount, 1);
}

TEST_F(ProfDataCollectTest, prof_310_failed_when_app_replay)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = 0;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(rtProfSetProSwitchOrigin)
            .stubs().will(returnValue(RT_ERROR_NONE));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(aclrtSynchronizeStreamImplOrigin)
            .stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin)
            .stubs().will(returnValue(-1));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
    RemoveAll(path);
}

TEST_F(ProfDataCollectTest, prof_data_and_exec_simulator_dump_failed)
{
    MOCKER(&setsockopt).stubs().will(returnValue(-1));
    MOCKER(&connect).stubs().will(returnValue(-1));
    MOCKER(&socket).stubs().will(returnValue(-1));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(-1));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = 0;
    profMessage.isDeviceToSimulator = true;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    std::string tmpPath = "./aaa/tmp";
    MOCKER(&GetEnv).stubs().will(returnValue(tmpPath));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    bool(KernelDumper::*funcPtr)(const std::string &, uint64_t, bool) const = &KernelDumper::Dump;
    MOCKER(funcPtr).stubs().will(returnValue(false));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, prof_data_and_exec_simulator_dump_succ)
{
    MOCKER(&setsockopt).stubs().will(returnValue(-1));
    MOCKER(&connect).stubs().will(returnValue(-1));
    MOCKER(&socket).stubs().will(returnValue(-1));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(-1));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = 0;
    profMessage.isDeviceToSimulator = true;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./OPPO2024/device0/Add/0";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    bool(KernelDumper::*funcPtr)(const std::string &, uint64_t, bool) const = &KernelDumper::Dump;
    MOCKER(funcPtr).stubs().will(returnValue(true));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, prof_success_when_kernel_replay_start_success)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    profMessage.profWarmUpTimes = 5;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, prof_success_when_kernel_replay_start_success_and_save_success)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    profMessage.profWarmUpTimes = 5;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MkdirRecusively(path);
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
    RemoveAll(path);
}
TEST_F(ProfDataCollectTest, ProfData_success_when_mc2_operator_run_success)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(true));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));

    KernelContext::Instance().SetHcclComm(&path);
    MOCKER(aclrtCreateEventOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtRecordEventOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtStreamWaitEventOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtResetEventOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(HcclBarrierOrigin).stubs().will(returnValue(HCCL_SUCCESS));
    MOCKER(rtAicpuKernelLaunchExWithArgsOrigin).stubs().will(returnValue(RT_ERROR_NONE));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));

    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, ProfData_failed_when_mc2_operator_get_hccl_comm_failed)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(true));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    KernelContext::Instance().SetHcclComm(nullptr);

    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ProfDataCollect profDataCollect;
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, get_bb_count_success)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MkdirRecusively(path);
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    std::string dumpPath = "./bbb";
    MkdirRecusively(dumpPath);
    MOCKER(&GetEnv).stubs().will(returnValue(dumpPath));
    std::string text = "kernel1.extra.0";
    MOCKER(&BBCountDumper::GenExtraAndReturnName).stubs().will(returnValue(text));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));

    DeviceContext::Local().SetSocVersion("Ascend310P");
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));

    DeviceContext::Local().SetSocVersion("Ascend910B");
    auto ret = WriteStringToFile(JoinPath({dumpPath, "kernel1Stub.o.bbbmap.0"}), "1");
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));

    WriteStringToFile(JoinPath({dumpPath, "kernel1.o"}), "1");
    profDataCollect.GenBBcountFile(1, 2, memInfo);
    RemoveAll(path);
    RemoveAll(dumpPath);
}

TEST_F(ProfDataCollectTest, get_bb_count_failed)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));

    uint8_t memInfo[2] = {1, 2};
    std::string path;
    std::string dumpPath = "./bbb";
    MkdirRecusively(dumpPath);
    MOCKER(&GetEnv).stubs().will(returnValue(path)).then(returnValue(dumpPath));
    ProfDataCollect profDataCollect;
    profDataCollect.GenBBcountFile(1, 2, memInfo);
    std::string text;
    MOCKER(&BBCountDumper::GenExtraAndReturnName).stubs().will(returnValue(text));

    WriteStringToFile(JoinPath({dumpPath, "kernel1.o"}), "1");
    profDataCollect.GenBBcountFile(1, 2, memInfo);
    RemoveAll(path);
    RemoveAll(dumpPath);
}

TEST_F(ProfDataCollectTest, prof_failed_when_kernel_replay_restore_failed)
{
    MOCKER(&setsockopt).stubs().will(returnValue(-1));
    MOCKER(&connect).stubs().will(returnValue(-1));
    MOCKER(&socket).stubs().will(returnValue(-1));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    ProfConfig::Instance().profConfig_.isSimulator = false;
    std::string path = "./aaa";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(false));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ProfDataCollect profDataCollect;
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
    RemoveAll(path);
}


TEST_F(ProfDataCollectTest, prof_failed_when_kernel_replay_start_failed)
{
    MOCKER(&setsockopt).stubs().will(returnValue(-1));
    MOCKER(&connect).stubs().will(returnValue(-1));
    MOCKER(&socket).stubs().will(returnValue(-1));
    MOCKER(&write).stubs().will(returnValue(-1));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "/aaa";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(1));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, save_object_success)
{
    using namespace std;
    DeviceContext::Local().SetSocVersion("Ascend310P");
    bool(KernelContext::*funcPtr)(const KernelHandle*, const string&, const string&) = &KernelContext::DumpKernelObject;
    MOCKER(funcPtr).stubs().will(returnValue(true));
    ASSERT_TRUE(ProfDataCollect::SaveObject(nullptr));
}

TEST_F(ProfDataCollectTest, save_object_failed)
{
    using namespace std;
    DeviceContext::Local().SetSocVersion("Ascend910B");
    bool(KernelContext::*funcPtr)(const KernelHandle*, const string&, const string&) = &KernelContext::DumpKernelObject;
    MOCKER(funcPtr).stubs().will(returnValue(false));
    int a = 3;
    ASSERT_FALSE(ProfDataCollect::SaveObject((void *)&a));
}

TEST_F(ProfDataCollectTest, save_object_success_ctx)
{
    using namespace std;
    RegisterContextSP p;
    const char *path = "empty.o";
    uint32_t data{};
    vector<char> elfData(100, 1);
    aclrtBinHandle binHandle = &data;
    MOCKER(&IsExist)
            .stubs()
            .will(returnValue(false))
            .then(returnValue(true));
    MOCKER(&ScanKernelSymbols).stubs().will(invoke(GetValidNameFromBinary));
    MOCKER(&HasStaticStub).stubs().will(returnValue(true));
    MOCKER(&RegisterContext::Save).stubs().will(returnValue(true));
    MOCKER_CPP(&ReadBinary).stubs().with(any(), outBound(elfData)).will(returnValue(size_t(1)));
    auto regCtx_ = RegisterManager::Instance().CreateContext(path, binHandle, RT_DEV_BINARY_MAGIC_ELF);
    ASSERT_TRUE(regCtx_ != nullptr);
    ASSERT_TRUE(ProfDataCollect::SaveObject(nullptr));
    ASSERT_TRUE(ProfDataCollect::SaveObject(nullptr));
}

TEST_F(ProfDataCollectTest, test_is_bbcount_need_gen_false)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = 0;
    ASSERT_FALSE(p.IsBBCountNeedGen());
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_BB_COUNT;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(false));
    ASSERT_FALSE(p.IsMemoryChartNeedGen());
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(true));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(true));
    ASSERT_FALSE(p.IsBBCountNeedGen());
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(true));
    ASSERT_FALSE(p.IsBBCountNeedGen());
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_is_bbcount_need_gen_true)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_BB_COUNT;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    ProfConfig::Instance().isAppReplay_ = false;
    ASSERT_TRUE(p.IsBBCountNeedGen());
    ProfConfig::Instance().isAppReplay_ = true;
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_is_OperandRecord_need_gen_false)
{
    ProfDataCollect p;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(false));
    ASSERT_FALSE(p.IsOperandRecordNeedGen());
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(true));
    ASSERT_FALSE(p.IsOperandRecordNeedGen());
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_is_OperandRecord_need_gen_true)
{
    ProfDataCollect p;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_OPERAND_RECORD;
    ProfConfig::Instance().isAppReplay_ = false;
    ASSERT_TRUE(p.IsOperandRecordNeedGen());
    ProfConfig::Instance().isAppReplay_ = true;
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_is_memory_chart_need_gen_false)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = 0;
    ASSERT_FALSE(p.IsMemoryChartNeedGen());
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_MEMORY_CHART;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(false));
    ASSERT_FALSE(p.IsMemoryChartNeedGen());
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(true));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(true));
    ASSERT_FALSE(p.IsMemoryChartNeedGen());
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(true));
    ASSERT_FALSE(p.IsMemoryChartNeedGen());
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_is_memory_chart_need_gen_true)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_MEMORY_CHART;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    MOCKER(&KernelContext::SetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    ProfConfig::Instance().isAppReplay_ = false;
    ASSERT_TRUE(p.IsMemoryChartNeedGen());
    ProfConfig::Instance().isAppReplay_ = true;
    ProfConfig::Instance().Reset();
}

/**
/* | 用例集 | ProfDataCollectTest
/* |测试函数| ProfDataCollect::IsPCSamplingNeedGen()
/* | 用例名 | test_is_pcsampling_need_gen_false
/* |用例描述| pcsampling未使能或不需要prof时返回false
*/
TEST_F(ProfDataCollectTest, test_is_pcsampling_need_gen_false)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = 0;
    ASSERT_FALSE(p.IsPCSamplingNeedGen());
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_START;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(false));
    ASSERT_FALSE(p.IsPCSamplingNeedGen());
    ProfConfig::Instance().Reset();
}

/**
/* | 用例集 | ProfDataCollectTest
/* |测试函数| ProfDataCollect::IsPCSamplingNeedGen()
/* | 用例名 | test_is_pcsampling_need_gen_true
/* |用例描述| pcsampling使能且需要prof时返回true
*/
TEST_F(ProfDataCollectTest, test_is_pcsampling_need_gen_true)
{
    ProfDataCollect p;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_START;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    ASSERT_TRUE(p.IsPCSamplingNeedGen());
    ProfConfig::Instance().Reset();
}

/**
 * | 用例集 | ProfDataCollectTest
 * |测试函数| ProfDataCollect::IsTimelineNeedGen()
 * | 用例名 | test_is_timeline_need_gen_false
 * |用例描述| timeline未使能或不需要prof时返回false
 */
TEST_F(ProfDataCollectTest, test_is_timeline_need_gen_false)
{
    ProfDataCollect p;
    ProfDBIType type;
    ProfConfig::Instance().profConfig_.dbiFlag = 0;
    ASSERT_FALSE(p.IsTimelineNeedGen(type));
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(false));
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_END;
    ASSERT_FALSE(p.IsTimelineNeedGen(type));
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_DFX;
    ASSERT_FALSE(p.IsTimelineNeedGen(type));
    ProfConfig::Instance().Reset();
}

/**
 * | 用例集 | ProfDataCollectTest
 * |测试函数| ProfDataCollect::IsTimelineNeedGen()
 * | 用例名 | test_is_timeline_need_gen_pipe_timeline_true
 * |用例描述| pipetimeline使能且需要prof时返回true并设置正确类型
 */
TEST_F(ProfDataCollectTest, test_is_timeline_need_gen_pipe_timeline_true)
{
    ProfDataCollect p;
    ProfDBIType type;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_END;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    ASSERT_TRUE(p.IsTimelineNeedGen(type));
    ASSERT_EQ(type, ProfDBIType::INSTR_PROF_END);
    ProfConfig::Instance().Reset();
}

/**
 * | 用例集 | ProfDataCollectTest
 * |测试函数| ProfDataCollect::IsTimelineNeedGen()
 * | 用例名 | test_is_timeline_need_gen_instr_timeline_true
 * |用例描述| instrtimeline使能且需要prof时返回true并设置正确类型
 */
TEST_F(ProfDataCollectTest, test_is_timeline_need_gen_instr_timeline_true)
{
    ProfDataCollect p;
    ProfDBIType type;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_DFX;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    ASSERT_TRUE(p.IsTimelineNeedGen(type));
    ASSERT_EQ(type, ProfDBIType::INSTR_PROF_DFX);
    ProfConfig::Instance().Reset();
}

/**
 * | 用例集 | ProfDataCollectTest
 * |测试函数| ProfDataCollect::IsTimelineNeedGen()
 * | 用例名 | test_is_timeline_need_gen_instr_priority
 * |用例描述| instrtimeline优先级高于pipetimeline
 */
TEST_F(ProfDataCollectTest, test_is_timeline_need_gen_instr_priority)
{
    ProfDataCollect p;
    ProfDBIType type;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_INSTR_PROF_DFX | DBI_FLAG_INSTR_PROF_END;
    MOCKER(&ProfDataCollect::IsNeedProf).stubs().will(returnValue(true));
    ASSERT_TRUE(p.IsTimelineNeedGen(type));
    ASSERT_EQ(type, ProfDBIType::INSTR_PROF_DFX);
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, test_need_run_origin_when_warp_timeline_has_no_simt) {
    ProfConfig::Instance().Reset();
    ProfConfig::Instance().isAppReplay_ = true;
    ProfConfig::Instance().profConfig_.dbiFlag = DBI_FLAG_WARP_TIMELINE;
    std::string path = "./tmp/warp_timeline_no_simt";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&KernelContext::HasSimtSymbol).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));

    ProfDataCollect profDataCollect;
    ASSERT_FALSE(profDataCollect.IsWarpTimelineNeedGen());
    ASSERT_TRUE(profDataCollect.IsNeedRunOriginLaunch());
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, prof_success_but_l2cache_init_failed)
{
    ProfConfig::Instance().isAppReplay_ = false;
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend310P1");
    MessageOfProfConfig profMessage;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MkdirRecusively(path);
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));

    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};

    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
    RemoveAll(path);
}

TEST_F(ProfDataCollectTest, prof_data_output_is_null)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    std::string path = "./tmp";
    MkdirRecusively(path);
    MOCKER(IsDir).stubs().will(returnValue(true));
    MOCKER(GetEnv).stubs().will(returnValue(path));
    MOCKER(IsExist).stubs().will(returnValue(true));
    std::string outPath;
    ProfConfig::Instance().profConfig_.isSimulator = true;
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(outPath));
    MkdirRecusively(JoinPath({path, "Add_1"}));
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    ASSERT_TRUE(profDataCollect.ProfData());
    RemoveAll(path);
    ProfConfig::Instance().profConfig_.isSimulator = false;
    ProfConfig::Instance().Reset();
}

TEST_F(ProfDataCollectTest, prof_data_output_is_not_null)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    std::string path = "./tmp";
    std::string outPath = "./tmp/aa";
    MkdirRecusively(path);
    MkdirRecusively(outPath);
    MOCKER(IsDir).stubs().will(returnValue(true));
    MOCKER(GetEnv).stubs().will(returnValue(path));
    MOCKER(IsExist).stubs().will(returnValue(true));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(outPath));
    ProfConfig::Instance().profConfig_.isSimulator = true;
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    ASSERT_TRUE(profDataCollect.ProfData());
    RemoveAll(path);
    ProfConfig::Instance().profConfig_.isSimulator = false;
}

TEST_F(ProfDataCollectTest, prof_data_tmp_is_error)
{
    DeviceContext::Local().SetSocVersion("Ascend910B");
    ProfConfig::Instance().profConfig_.isSimulator = true;
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    EXPECT_FALSE(profDataCollect.ProfData());
    std::string path = "./tmp";
    MOCKER(GetEnv).stubs().will(returnValue(path));
    ProfDataCollect profDataCollect1;
    profDataCollect1.ProfInit(nullptr);
    EXPECT_FALSE(profDataCollect1.ProfData());
    ProfConfig::Instance().profConfig_.isSimulator = false;
}

TEST_F(ProfDataCollectTest, clear_ca_file)
{
    DeviceContext::Local().SetSocVersion("Ascend910B");
    ProfConfig::Instance().profConfig_.isSimulator = true;
    std::string path = "./tmp";
    std::string tmpPath = JoinPath({path, "Add_1"});
    MkdirRecusively(tmpPath);
    std::string s = "aaaaa";
    WriteBinary(JoinPath({tmpPath, "a.txt"}), s.c_str(), 5);
    MOCKER(GetEnv).stubs().will(returnValue(tmpPath));
    MOCKER(IsDir).stubs().will(returnValue(false));
    MOCKER(IsSoftLink).stubs().will(returnValue(false));
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    ASSERT_TRUE(profDataCollect.ProfData());
    RemoveAll(path);
    ProfConfig::Instance().profConfig_.isSimulator = false;
}

TEST_F(ProfDataCollectTest, do_post_process)
{
    ProfDataCollect profDataCollect;

    MessageOfProfConfig profConfig;
    ProfConfig::Instance().Init(profConfig);
    MOCKER(&ProfConfig::PostNotify).stubs().will(returnValue(true));
    profDataCollect.PostProcess();
}

TEST_F(ProfDataCollectTest, gen_dbi_data_failed)
{
    MOCKER_CPP(&DeviceContext::IsAscend950).stubs().will(returnValue(false));
    MOCKER_CPP(&DeviceContext::IsAscend960).stubs().will(returnValue(false));
    MOCKER(aclrtFreeImplOrigin)
        .stubs()
        .will(returnValue(ACL_ERROR_BAD_ALLOC));
    ProfDataCollect profDataCollect;
    uint64_t memSize = 0;
    uint8_t *memInfo = nullptr;
    profDataCollect.GenDBIData(memSize, memInfo);

    MOCKER(aclrtMemcpyImplOrigin)
        .expects(exactly(2))
        .will(returnValue(ACL_ERROR_BAD_ALLOC)).then(returnValue(ACL_SUCCESS));
    const uint64_t blockMemSize = MC_BLOCK_DATA_SIZE_SIMD + BLOCK_GAP;
    profDataCollect.GenDBIData(blockMemSize, memInfo);

    MOCKER(&LocalProcess::Notify)
        .stubs()
        .will(returnValue(0UL));
    profDataCollect.GenDBIData(blockMemSize, memInfo);
}

TEST_F(ProfDataCollectTest, prof_init_common_operator)
{
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    ASSERT_FALSE(KernelContext::Instance().GetMC2Flag());
}

TEST_F(ProfDataCollectTest, prof_init_mc2_operator)
{
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(true));
    ProfDataCollect profDataCollect;
    profDataCollect.ProfInit(nullptr);
    ASSERT_FALSE(IsPathExists(path + "/aicore_binary.o"));
}

TEST_F(ProfDataCollectTest, TerminateInAdvance)
{
    MOCKER(aclrtGetDeviceImplOrigin).stubs().will(returnValue(1)).then(returnValue(0));
    MOCKER(&LocalProcess::TerminateWithSignal).stubs().will(returnValue(0));
    ProfDataCollect profDataCollect;
    profDataCollect.TerminateInAdvance();
}

TEST_F(ProfDataCollectTest, GetAicoreOutputPath_expect_return_empty_string)
{
    EXPECT_TRUE(ProfDataCollect::GetAicoreOutputPath(INT32_MAX).empty());
}

TEST_F(ProfDataCollectTest, GetDeviceReplayCount_expect_return_zero)
{
    EXPECT_EQ(ProfDataCollect::GetDeviceReplayCount(INT32_MAX), 0);
}

TEST_F(ProfDataCollectTest, GetThreadRangeConfigMap_expect_return_default_value)
{
    auto res = ProfDataCollect::GetThreadRangeConfigMap(std::this_thread::get_id());
    EXPECT_EQ(res.flag, false);
    EXPECT_EQ(res.count, 0);
    EXPECT_TRUE(res.outputs.empty());
}

TEST_F(ProfDataCollectTest, ProfInit_set_lccl_operator_failed)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B");
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    using GetDevBinaryFunc = bool(KernelContext::*)(KernelContext::KernelHandlePtr, rtDevBinary_t &, bool) const;
    GetDevBinaryFunc getDevBinary = &KernelContext::GetDevBinary;
    MOCKER(getDevBinary).stubs().will(returnValue(true));
    using GetSectionHeadersFunc = bool(*)(rtDevBinary_t const &, std::map<std::string, Elf64_Shdr> &);
    GetSectionHeadersFunc getSectionHeaders = &GetSectionHeaders;
    MOCKER(getSectionHeaders).stubs().will(returnValue(true));

    ProfDataCollect profDataCollect;
    const void *hdl;
    const void *stubFunc;
    profDataCollect.ProfInit(hdl, stubFunc, true);
    ASSERT_FALSE(KernelContext::Instance().GetLcclFlag());
}

TEST_F(ProfDataCollectTest, RangeReplay_init_no_need_range_replay_expect_true)
{
    ProfDataCollect collect(nullptr, false);
    aclmdlRI modelRI = nullptr;
    rtStream_t stream = nullptr;
    RangeReplayConfig rangeConfig = {true, 0, stream, {"-1", "-1"}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    ASSERT_TRUE(collect.RangeReplay(stream, modelRI));

    rangeConfig = {false, 0, {}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    ASSERT_TRUE(collect.RangeReplay(stream, modelRI));
}

TEST_F(ProfDataCollectTest, RangeReplay_init_mkdir_tmp_path_failed_expect_false)
{
    RangeReplayConfig rangeConfig = {true, 0, nullptr, {"add/dump"}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    ProfDataCollect collect(nullptr, false);
    aclmdlRI modelRI = nullptr;
    rtStream_t stream = nullptr;
    ASSERT_FALSE(collect.RangeReplay(stream, modelRI));
}

TEST_F(ProfDataCollectTest, RangeReplay_init_tmp_path_open_failed_expect_false)
{
    RangeReplayConfig rangeConfig = {true, 0, nullptr, {"add/dump"}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    MOCKER(MkdirRecusively).stubs().will(returnValue(true));
    MOCKER(CheckWriteFilePathValid).stubs().will(returnValue(true));
    ProfDataCollect collect(nullptr, false);
    aclmdlRI modelRI = nullptr;
    rtStream_t stream = nullptr;
    ASSERT_FALSE(collect.RangeReplay(stream, modelRI));
}

TEST_F(ProfDataCollectTest, RangeReplay_pmu_empty_expect_false)
{
    std::string tmpPath = "./tmp";
    MkdirRecusively(tmpPath);
    RangeReplayConfig rangeConfig = {true, 0, &tmpPath, {"add/dump"}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    MOCKER(GetEnv).stubs().will(returnValue(tmpPath));
    MOCKER(aclmdlRIExecuteAsyncImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MessageOfProfConfig profMessage;
    profMessage.profWarmUpTimes = 5;
    ProfConfig::Instance().Init(profMessage);

    ProfDataCollect collect(nullptr, false);
    aclmdlRI modelRI = nullptr;
    rtStream_t stream = nullptr;
    ASSERT_FALSE(collect.RangeReplay(stream, modelRI));
    ASSERT_EQ(ProfDataCollect::GetAicoreOutputPath(0), "./tmp/device0/" + std::to_string(getpid()) + "/0");
    RemoveAll(tmpPath);
}

TEST_F(ProfDataCollectTest, RangeReplay_prof_success_expect_true)
{
    std::string tmpPath = "./tmp";
    MkdirRecusively(tmpPath);
    RangeReplayConfig rangeConfig = {true, 0, &tmpPath, {"add/dump"}};
    MOCKER(&ProfDataCollect::GetThreadRangeConfigMap).stubs().will(returnValue(rangeConfig));
    MOCKER(GetEnv).stubs().will(returnValue(tmpPath));
    MOCKER(aclmdlRIExecuteAsyncImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    MessageOfProfConfig profMessage;
    profMessage.profWarmUpTimes = 5;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);

    ProfDataCollect collect(nullptr, false);
    aclmdlRI modelRI = nullptr;
    rtStream_t stream = nullptr;
    ASSERT_TRUE(collect.RangeReplay(stream, modelRI));
    ASSERT_TRUE(IsPathExists("./tmp/device0/" + std::to_string(getpid()) + "/0/output.txt"));
    ASSERT_TRUE(IsPathExists("./tmp/device0/" + std::to_string(getpid()) + "/0/freq.txt"));
    RemoveAll(tmpPath);
}

TEST_F(ProfDataCollectTest, ProfData_range_replay_acl_begin_failed_expect_false)
{
    std::string tmpPath = "./tmp";
    MkdirRecusively(tmpPath);
    ProfConfig::Instance().isRangeReplay_ = true;
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(tmpPath));
    MOCKER(aclmdlRICaptureBeginImplOrigin).stubs().will(returnValue(ACL_ERROR_INTERNAL_ERROR));

    ProfDataCollect profDataCollect;
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
    ASSERT_FALSE(IsPathExists("./tmp/op_basic_info.txt"));
    ProfConfig::Instance().isRangeReplay_ = false;
    RemoveAll(tmpPath);
}

TEST_F(ProfDataCollectTest, ProfData_range_replay_save_basic_failed_expect_true)
{
    std::string tmpPath = "./tmp";
    ProfConfig::Instance().isRangeReplay_ = true;
    MOCKER(aclmdlRICaptureBeginImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(tmpPath));
    MOCKER(CheckWriteFilePathValid).stubs().will(returnValue(false));

    ProfDataCollect profDataCollect;
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
    ASSERT_FALSE(IsPathExists("./tmp/op_basic_info.txt"));
    ProfConfig::Instance().isRangeReplay_ = false;
}

TEST_F(ProfDataCollectTest, ProfData_range_replay_success_expect_true)
{
    std::string tmpPath = "./tmp";
    MkdirRecusively(tmpPath);
    ProfConfig::Instance().isRangeReplay_ = true;
    MOCKER(aclmdlRICaptureBeginImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(tmpPath));

    ProfDataCollect profDataCollect;
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
    ASSERT_TRUE(IsPathExists("./tmp/op_basic_info.txt"));
    ProfConfig::Instance().isRangeReplay_ = false;
    RemoveAll(tmpPath);
}

TEST_F(ProfDataCollectTest, Malloc_Free_L2Cache_Buffer_expect_return_fail)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./tmp";
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(-1));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    std::ofstream writer(path, std::ios::out | std::ios::binary);
    ASSERT_TRUE(writer.is_open());
    writer.close();
    ProfDataCollect profDataCollect;
    MOCKER(&IsExist).stubs().will(returnValue(true));
    ASSERT_FALSE(profDataCollect.ProfData(stream, func));
}

TEST_F(ProfDataCollectTest, test_not_gen_operand_data)
{
    ProfDataCollect profDataCollect;
    profDataCollect.GenRecordData(0, nullptr, OPERAND_RECORD);
    std::string path = path_;
    std::ofstream writer(path, std::ios::out | std::ios::binary);
    ASSERT_TRUE(writer.is_open());
    writer.close();
    MOCKER(aclrtMallocHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtFreeHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(returnValue(200));
    testing::internal::CaptureStdout();
    profDataCollect.GenRecordData(1, nullptr, OPERAND_RECORD);
    std::string capture = testing::internal::GetCapturedStdout();
    EXPECT_NE(capture.find("ERROR"), std::string::npos);
}

TEST_F(ProfDataCollectTest, SaveObject_exptct_return_true)
{
    ProfDataCollect profDataCollect;
    auto p = MakeShared<RegisterContext>();
    MOCKER(&IsExist).stubs().will(returnValue(true));
    MOCKER(&MkdirRecusively).stubs().will(returnValue(true));
    MOCKER(&ElfLoader::LoadHeader).stubs().will(returnValue(true));
    EXPECT_TRUE(profDataCollect.SaveObject(p));
}

TEST_F(ProfDataCollectTest, test_not_gen_operand_data_because_write_data_error)
{
    ProfDataCollect profDataCollect;
    profDataCollect.GenRecordData(0, nullptr, OPERAND_RECORD);

    MOCKER(aclrtMallocHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtFreeHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(returnValue(0));
    MOCKER(WriteBinary).stubs().will(returnValue(static_cast<size_t>(0)));
    profDataCollect.GenRecordData(1, nullptr, OPERAND_RECORD);
    auto path = profDataCollect.GetAicoreOutputPath(0);
    EXPECT_EQ(path, "");
}

TEST_F(ProfDataCollectTest, test_gen_operand_data_success)
{
    ProfDataCollect profDataCollect;
    profDataCollect.GenRecordData(0, nullptr, OPERAND_RECORD);
    std::string path = path_;
    std::ofstream writer(path, std::ios::out | std::ios::binary);
    ASSERT_TRUE(writer.is_open());
    writer.close();
    MOCKER(aclrtMallocHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtFreeHostImplOrigin).stubs().will(returnValue(0));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(returnValue(0));
    MOCKER(WriteBinary).stubs().will(returnValue(1));
    testing::internal::CaptureStdout();
    profDataCollect.GenRecordData(1, nullptr, OPERAND_RECORD);
    std::string capture = testing::internal::GetCapturedStdout();
    EXPECT_EQ(capture.find("WARN"), std::string::npos);
    EXPECT_EQ(capture.find("ERROR"), std::string::npos);
    GlobalMockObject::verify();
}

TEST(ProfDataCollect, Ascend910B_kernel_replay_all_success)
{
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    std::string socversion = "Ascend910B1";
    DeviceContext::Local().SetSocVersion(socversion);
    MessageOfProfConfig profMessage;
    profMessage.replayCount = UINT32_INVALID;
    profMessage.profWarmUpTimes = 5;
    std::fill(profMessage.aicPmu, profMessage.aicPmu + 5, 5);
    std::fill(profMessage.aicPmu + 5, profMessage.aicPmu + 16, 0);
    std::fill(profMessage.aivPmu + 5, profMessage.aivPmu + 16, 0);
    std::fill(profMessage.l2CachePmu, profMessage.l2CachePmu + 5, 1);
    ProfConfig::Instance().Init(profMessage);
    std::string path = "./aaa";
    MkdirRecusively(path);
    MOCKER(&ProfConfig::GetOutputPathFromRemote
    ).stubs().will(returnValue(path));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).expects(atMost(12)).will(returnValue(true));

    MOCKER(aclrtMallocImplOrigin).expects(atMost(12)).will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtMemcpyAsyncImplOrigin).expects(atMost(12)).will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtMallocHostImplOrigin).expects(atMost(12)).will(returnValue(ACL_ERROR_BAD_ALLOC));
    MOCKER(aclrtFreeImplOrigin).expects(atMost(12)).will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamImplOrigin).expects(atMost(12)).will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).expects(atMost(20)).will(returnValue(0));
    MOCKER(prof_channel_poll_origin)
            .stubs().will(returnValue(0));
    rtStream_t stream;
    auto func = []() {
        return true;
    };
    uint8_t memInfo[2] = {1, 2};
    ProfDataCollect profDataCollect;
    ASSERT_TRUE(profDataCollect.ProfData(stream, func));
    RemoveAll(path);
}

TEST_F(ProfDataCollectTest, device_lock_serializes_same_device_and_allows_different_devices) {
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    FuncSelector::Instance().Set(ToolType::PROF);
    MessageOfProfConfig config{};
    config.isSimulator = true;
    ProfConfig::Instance().Init(config);
    {
        auto unlocked = ProfDataCollect::AcquireDeviceLock();
        EXPECT_FALSE(unlocked.owns_lock());
    }

    config.isSimulator = false;
    ProfConfig::Instance().Init(config);

    static std::atomic<std::thread::id> dev1ThreadId{};
    dev1ThreadId.store(std::thread::id{});
    struct DevRouter {
        static int32_t GetRunningDeviceId() { return std::this_thread::get_id() == dev1ThreadId.load() ? 1 : 0; }
    };
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(invoke(&DevRouter::GetRunningDeviceId));

    auto lock0 = ProfDataCollect::AcquireDeviceLock();
    ASSERT_TRUE(lock0.owns_lock());

    // 在主线程持有设备 0 锁期间，验证线程 B 可并发进入设备 1 临界区（全局锁将无法通过）
    std::promise<void> dev1Entered;
    std::promise<void> allowDev1Release;
    auto dev1EnteredFuture = dev1Entered.get_future();
    auto allowDev1ReleaseFuture = allowDev1Release.get_future();
    std::thread diffDevice([&] {
        dev1ThreadId.store(std::this_thread::get_id());
        auto lock1 = ProfDataCollect::AcquireDeviceLock();
        EXPECT_TRUE(lock1.owns_lock());
        dev1Entered.set_value();
        allowDev1ReleaseFuture.wait();
    });
    EXPECT_EQ(dev1EnteredFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    // 验证同设备线程 C 必须阻塞直到设备 0 释放锁
    std::promise<void> sameDevStarted;
    std::promise<void> sameDevEntered;
    auto sameDevStartedFuture = sameDevStarted.get_future();
    auto sameDevEnteredFuture = sameDevEntered.get_future();
    std::thread sameDevice([&] {
        sameDevStarted.set_value();
        auto lock = ProfDataCollect::AcquireDeviceLock();
        EXPECT_TRUE(lock.owns_lock());
        sameDevEntered.set_value();
    });
    ASSERT_EQ(sameDevStartedFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(sameDevEnteredFuture.wait_for(std::chrono::milliseconds(30)), std::future_status::timeout);

    lock0.unlock();
    EXPECT_EQ(sameDevEnteredFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    allowDev1Release.set_value();
    sameDevice.join();
    diffDevice.join();

    ProfConfig::Instance().Init(MessageOfProfConfig{});
    FuncSelector::Instance().Set(ToolType::NONE);
}

// 本用例验证的是"命中流触发整卡排空 + 未命中流直接放行"，不覆盖 deviceDrained_ 的跨调用不变量；
// 后者由 drains_device_once_per_instance_then_falls_back_to_stream_sync 看护。
TEST_F(ProfDataCollectTest, multistream_drains_matched_launch_and_skips_unmatched_launch) {
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    MessageOfProfConfig config{};
    ProfConfig::Instance().Init(config);
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));
    MOCKER(&DeviceContext::GetStreamId).stubs().will(returnValue(7));

    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(std::string{}));
    MOCKER(&ProfConfig::PostNotify).expects(never()).will(returnValue(false));
    {
        ProfDataCollect unmatched(static_cast<rtStream_t>(nullptr), "Unmatched");
        EXPECT_FALSE(unmatched.IsNeedProf());
        EXPECT_TRUE(unmatched.IsNeedRunOriginLaunch());
        unmatched.PostProcess();
    }

    GlobalMockObject::verify();
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));
    MOCKER(&DeviceContext::GetStreamId).stubs().will(returnValue(7));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path_));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).expects(once()).will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_stop_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    MOCKER(halGetDeviceInfoOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
    MOCKER(halGetDeviceInfoByBuffOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
    {
        ProfDataCollect matched(static_cast<rtStream_t>(nullptr), "MatchedKernel");
        EXPECT_TRUE(matched.IsNeedProf());
        EXPECT_TRUE(matched.ProfData(nullptr, [] { return true; }));
        std::ifstream infoFile(JoinPath({path_, "op_basic_info.txt"}));
        std::string content((std::istreambuf_iterator<char>(infoFile)), std::istreambuf_iterator<char>());
        EXPECT_NE(content.find("Stream Id=7\n"), std::string::npos);
    }
    ProfConfig::Instance().Init(MessageOfProfConfig{});
}

TEST_F(ProfDataCollectTest, memory_chart_gen_dbi_data_stamps_distinct_sample_ids) {
    struct PacketSample {
        uint16_t blockId;
        uint16_t endFlag;
        uint64_t sampleId;
    };
    static std::vector<PacketSample> captured;
    captured.clear();
    struct Capture {
        static ssize_t Notify(LocalProcess *, std::string msg) {
            if (msg.size() >= sizeof(ProfPacketHead) + sizeof(DBIDataHeader)) {
                ProfPacketHead head{};
                std::memcpy(&head, msg.data(), sizeof(head));
                if (head.type == ProfPacketType::DBI_DATA) {
                    DBIDataHeader hdr{};
                    std::memcpy(&hdr, msg.data() + sizeof(ProfPacketHead), sizeof(hdr));
                    captured.push_back({hdr.blockId, hdr.endFlag, hdr.sampleId});
                }
            }
            return static_cast<ssize_t>(msg.size());
        }
        static aclError Memcpy(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind) {
            if (dst == nullptr || src == nullptr || count > destMax) {
                return ACL_ERROR_INTERNAL_ERROR;
            }
            std::memcpy(dst, src, count);
            return ACL_SUCCESS;
        }
    };
    MOCKER(&LocalProcess::Notify).stubs().will(invoke(&Capture::Notify));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    ProfConfig::Instance().Init(MessageOfProfConfig{});
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path_));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(&Capture::Memcpy));

    const uint64_t blockDataSize = GetMemoryChartBlockDataSize(false);
    const uint64_t blockMemSize = blockDataSize + BLOCK_GAP;
    const uint64_t segmentArea = blockDataSize - sizeof(BlockHeader);
    std::vector<uint8_t> devBuf(blockMemSize * 2U, 0U);
    for (uint64_t blk = 0; blk < 2U; ++blk) {
        uint8_t *blkPtr = devBuf.data() + blk * blockMemSize;
        auto *blkHdr = reinterpret_cast<BlockHeader *>(blkPtr);
        blkHdr->threadNum = 0U;
        blkHdr->length = MC_LAYOUT_TAG;
        auto *segHdr =
            reinterpret_cast<MemoryChartSegmentHeader *>(blkPtr + MemoryChartSegmentOffsetInBlock(segmentArea, 0U, 0U));
        segHdr->count = 1U;
        segHdr->length = MC_MIN_RECORD_BYTES;
        segHdr->dropped = 0U;
    }

    ProfDataCollect collector;
    collector.GenDBIData(devBuf.size(), devBuf.data());
    collector.GenDBIData(devBuf.size(), devBuf.data());

    ASSERT_EQ(captured.size(), 6U);
    // 第 1 次采样：2 个数据包 + 1 个结束包，sampleId 全部一致且非 0
    EXPECT_EQ(captured[0].endFlag, 0U);
    EXPECT_EQ(captured[1].endFlag, 0U);
    EXPECT_EQ(captured[2].endFlag, 1U);
    EXPECT_NE(captured[2].sampleId, 0U);
    EXPECT_EQ(captured[0].sampleId, captured[2].sampleId);
    EXPECT_EQ(captured[1].sampleId, captured[2].sampleId);
    // 第 2 次采样：2 个数据包 + 1 个结束包，sampleId 一致且与第 1 次不同
    EXPECT_EQ(captured[3].endFlag, 0U);
    EXPECT_EQ(captured[4].endFlag, 0U);
    EXPECT_EQ(captured[5].endFlag, 1U);
    EXPECT_NE(captured[5].sampleId, 0U);
    EXPECT_EQ(captured[3].sampleId, captured[5].sampleId);
    EXPECT_EQ(captured[4].sampleId, captured[5].sampleId);
    EXPECT_NE(captured[2].sampleId, captured[5].sampleId);
}

TEST_F(ProfDataCollectTest, drains_device_once_per_instance_then_falls_back_to_stream_sync) {
    // deviceDrained_ 的不变量是跨调用的：同一采集实例上 SyncBeforeCollect 被多次调用时，
    // 只有第一次做整卡排空，后续必须回落到目标流同步。单次 ProfData 的用例无法证伪该状态机，
    // 这里按 ProfPreForInstrProf 的真实顺序（InstrProfData -> InstrProfData -> ProfData）构造多次调用。
    static std::vector<std::string> syncEvents;
    struct SyncSpy {
        static aclError SyncDevice(int32_t) {
            syncEvents.emplace_back("drain");
            return ACL_SUCCESS;
        }
        static aclError SyncStream(aclrtStream) {
            syncEvents.emplace_back("stream");
            return ACL_SUCCESS;
        }
    };
    syncEvents.clear();

    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B1");
    MessageOfProfConfig config{};
    config.profWarmUpTimes = 0;
    ProfConfig::Instance().Init(config);
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));
    MOCKER(&DeviceContext::GetStreamId).stubs().will(returnValue(5));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path_));
    MOCKER(&MemoryContext::Backup).stubs().will(returnValue(true));
    MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
    MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
    MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
    MOCKER(prof_stop_origin).stubs().will(returnValue(0));
    MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
    MOCKER(halGetDeviceInfoOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
    MOCKER(halGetDeviceInfoByBuffOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
    // 本用例共构造 2 个采集实例，每个实例只允许排空一次，故整卡同步总次数恰好为 2；
    // 每个实例内部"仅首次排空"的不变量由下面的事件序列断言
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).expects(exactly(2)).will(invoke(&SyncSpy::SyncDevice));
    MOCKER(aclrtSynchronizeStreamImplOrigin).stubs().will(invoke(&SyncSpy::SyncStream));
    {
        ProfDataCollect collector(static_cast<rtStream_t>(nullptr), "DrainOnceKernel");
        ASSERT_TRUE(collector.IsNeedProf());
        // 第 1 次采集：走整卡排空
        EXPECT_TRUE(collector.InstrProfData(nullptr, [] { return true; }));
        ASSERT_EQ(syncEvents.size(), 1U);
        EXPECT_EQ(syncEvents[0], "drain");
        // 第 2、3 次采集：deviceDrained_ 已置真，必须回落到目标流同步
        EXPECT_TRUE(collector.InstrProfData(nullptr, [] { return true; }));
        EXPECT_TRUE(collector.ProfData(nullptr, [] { return true; }));
        ASSERT_EQ(syncEvents.size(), 3U);
        EXPECT_EQ(syncEvents[1], "stream");
        EXPECT_EQ(syncEvents[2], "stream");
    }
    // 新实例不继承上一次的排空状态，否则跨 launch 的样本会缺少排空
    syncEvents.clear();
    {
        ProfDataCollect fresh(static_cast<rtStream_t>(nullptr), "DrainOnceKernelAgain");
        ASSERT_TRUE(fresh.IsNeedProf());
        EXPECT_TRUE(fresh.ProfData(nullptr, [] { return true; }));
        ASSERT_EQ(syncEvents.size(), 1U);
        EXPECT_EQ(syncEvents[0], "drain");
    }
    ProfConfig::Instance().Init(MessageOfProfConfig{});
}

TEST_F(ProfDataCollectTest, drain_device_before_backup_and_abort_on_drain_failure) {
    static std::vector<std::string> events;
    struct OrderSpy {
        static aclError SyncDeviceSuccess(int32_t) {
            events.emplace_back("drain");
            return ACL_SUCCESS;
        }
        static aclError SyncDeviceFail(int32_t) {
            events.emplace_back("drain_fail");
            return ACL_ERROR_INTERNAL_ERROR;
        }
        static bool Backup(MemoryContext *) {
            events.emplace_back("backup");
            return true;
        }
    };

    auto setupCommon = [&]() {
        events.clear();
        MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
        MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
        DeviceContext::Local().SetSocVersion("Ascend910B1");
        MessageOfProfConfig config{};
        config.profWarmUpTimes = 0;
        ProfConfig::Instance().Init(config);
        MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));
        MOCKER(&DeviceContext::GetStreamId).stubs().will(returnValue(3));
        MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(path_));
        MOCKER(&MemoryContext::Restore).stubs().will(returnValue(true));
        MOCKER(aclrtSynchronizeStreamImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
        MOCKER(aclrtSynchronizeStreamWithTimeoutImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
        MOCKER(prof_drv_start_origin).stubs().will(returnValue(0));
        MOCKER(prof_stop_origin).stubs().will(returnValue(0));
        MOCKER(prof_channel_poll_origin).stubs().will(returnValue(0));
        MOCKER(halGetDeviceInfoOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
        MOCKER(halGetDeviceInfoByBuffOrigin).stubs().will(returnValue(tagDrvError::DRV_ERROR_NONE));
        MOCKER(&KernelContext::GetMC2Flag).stubs().will(returnValue(false));
        MOCKER(&KernelContext::GetLcclFlag).stubs().will(returnValue(false));
    };

    // 1. ProfData：整卡排空必须早于 MemoryContext::Backup
    setupCommon();
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).stubs().will(invoke(&OrderSpy::SyncDeviceSuccess));
    MOCKER(&MemoryContext::Backup).stubs().will(invoke(&OrderSpy::Backup));
    {
        ProfDataCollect collector(static_cast<rtStream_t>(nullptr), "OrderProfData");
        EXPECT_TRUE(collector.ProfData(nullptr, [] { return true; }));
        ASSERT_GE(events.size(), 2U);
        EXPECT_EQ(events[0], "drain");
        EXPECT_EQ(events[1], "backup");
    }

    // 2. InstrProfData：整卡排空同样早于 MemoryContext::Backup
    GlobalMockObject::verify();
    setupCommon();
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).stubs().will(invoke(&OrderSpy::SyncDeviceSuccess));
    MOCKER(&MemoryContext::Backup).stubs().will(invoke(&OrderSpy::Backup));
    {
        ProfDataCollect collector(static_cast<rtStream_t>(nullptr), "OrderInstrProf");
        EXPECT_TRUE(collector.InstrProfData(nullptr, [] { return true; }));
        ASSERT_GE(events.size(), 2U);
        EXPECT_EQ(events[0], "drain");
        EXPECT_EQ(events[1], "backup");
    }

    // 3. 排空失败时终止采集，不调用 Backup，且不置 deviceDrained_（再次调用会重试排空）
    GlobalMockObject::verify();
    setupCommon();
    MOCKER(aclrtSynchronizeDeviceWithTimeoutImplOrigin).stubs().will(invoke(&OrderSpy::SyncDeviceFail));
    MOCKER(&MemoryContext::Backup).expects(never()).will(returnValue(true));
    {
        ProfDataCollect collector(static_cast<rtStream_t>(nullptr), "DrainFailKernel");
        EXPECT_FALSE(collector.ProfData(nullptr, [] { return true; }));
        EXPECT_FALSE(collector.InstrProfData(nullptr, [] { return true; }));
        ASSERT_EQ(events.size(), 2U);
        EXPECT_EQ(events[0], "drain_fail");
        EXPECT_EQ(events[1], "drain_fail");
    }
    ProfConfig::Instance().Init(MessageOfProfConfig{});
}

TEST_F(ProfDataCollectTest, get_stream_id_supports_default_explicit_and_failure) {
    struct StreamQueryStub {
        static int32_t QuerySuccess(void *stream, int32_t *id) {
            if (id == nullptr) {
                return -1;
            }
            *id = (stream == nullptr) ? 0 : 9;
            return 0;
        }
        static int32_t QueryFail(void *, int32_t *id) {
            if (id != nullptr) {
                *id = 42;
            }
            return -1;
        }
    };

    // 默认流（nullptr）和显式流均可由底层查询函数返回对应 streamId
    MOCKER(&func_injection::register_function::FunctionRegister::Get)
        .stubs()
        .will(returnValue(reinterpret_cast<void *>(&StreamQueryStub::QuerySuccess)));
    EXPECT_EQ(DeviceContext::GetStreamId(nullptr, false), 0);
    int dummyStream = 0;
    EXPECT_EQ(DeviceContext::GetStreamId(&dummyStream, true), 9);

    // 查询返回非 0 错误码时返回 -1
    GlobalMockObject::verify();
    MOCKER(&func_injection::register_function::FunctionRegister::Get)
        .stubs()
        .will(returnValue(reinterpret_cast<void *>(&StreamQueryStub::QueryFail)));
    EXPECT_EQ(DeviceContext::GetStreamId(nullptr, false), -1);
    EXPECT_EQ(DeviceContext::GetStreamId(&dummyStream, true), -1);

    // 符号缺失时返回 -1
    GlobalMockObject::verify();
    MOCKER(&func_injection::register_function::FunctionRegister::Get)
        .stubs()
        .will(returnValue(static_cast<void *>(nullptr)));
    EXPECT_EQ(DeviceContext::GetStreamId(nullptr, false), -1);
    EXPECT_EQ(DeviceContext::GetStreamId(&dummyStream, true), -1);
}

TEST_F(ProfDataCollectTest, skip_stream_id_outside_device_kernel_replay) {
    static int32_t capturedStreamId = 999;
    static std::string nextOutputPath;
    struct PathSpy {
        static std::string GetOutputPath(ProfConfig *, const std::string &, int32_t, int32_t streamId) {
            capturedStreamId = streamId;
            return nextOutputPath;
        }
    };

    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    DeviceContext::Local().SetSocVersion("Ascend910B4");
    ProfConfig::Instance().Init(MessageOfProfConfig{});
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));

    // range 重放：不查询捕获流号，向远端传 streamId = -1，且 op_basic_info.txt 不写 Stream Id
    capturedStreamId = 999;
    nextOutputPath = path_;
    ProfConfig::Instance().isRangeReplay_ = true;
    MOCKER(&DeviceContext::GetStreamId).expects(never()).will(returnValue(41));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).expects(once()).will(invoke(&PathSpy::GetOutputPath));
    MOCKER(aclmdlRICaptureBeginImplOrigin).stubs().will(returnValue(ACL_SUCCESS));
    {
        ProfDataCollect rangeCollect(static_cast<rtStream_t>(nullptr), "RangeAdd");
        EXPECT_EQ(capturedStreamId, -1);
        EXPECT_TRUE(rangeCollect.ProfData(nullptr, [] { return true; }));
        std::ifstream infoFile(JoinPath({path_, "op_basic_info.txt"}));
        std::string content((std::istreambuf_iterator<char>(infoFile)), std::istreambuf_iterator<char>());
        EXPECT_NE(content.find("Op Name=RangeAdd\n"), std::string::npos);
        EXPECT_EQ(content.find("Stream Id="), std::string::npos);
    }
    ProfDataCollect::ResetRangeConfig(std::this_thread::get_id());
    ProfConfig::Instance().isRangeReplay_ = false;

    // application 重放：同样不查询流号，向远端传 streamId = -1
    GlobalMockObject::verify();
    capturedStreamId = 999;
    nextOutputPath.clear();
    MOCKER(&LocalProcess::Notify).stubs().will(returnValue(0));
    MOCKER(&DomainSocketClient::Connect).stubs().will(returnValue(true));
    MOCKER(&DeviceContext::GetRunningDeviceId).stubs().will(returnValue(0));
    ProfConfig::Instance().isAppReplay_ = true;
    MOCKER(&DeviceContext::GetStreamId).expects(never()).will(returnValue(41));
    MOCKER(&ProfConfig::GetOutputPathFromRemote).expects(once()).will(invoke(&PathSpy::GetOutputPath));
    {
        ProfDataCollect appCollect(static_cast<rtStream_t>(nullptr), "AppAdd");
        EXPECT_EQ(capturedStreamId, -1);
        EXPECT_FALSE(appCollect.IsNeedProf());
    }
    ProfConfig::Instance().isAppReplay_ = false;
    ProfConfig::Instance().Init(MessageOfProfConfig{});
}
