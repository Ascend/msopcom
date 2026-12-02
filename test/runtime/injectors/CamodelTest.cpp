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


#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <mutex>
#include <string>
#define private public
#include "runtime/inject_helpers/ProfConfig.h"
#undef private
#include <vector>
#include <gtest/gtest.h>
#include "camodel/Camodel.h"
#include "camodel/CamodelHelper.h"
#include "camodel/UbReqLogAdapter.h"
#include "runtime/inject_helpers/ProfDataCollect.h"
#include "dvc_log_api.h"
#include "mockcpp/mockcpp.hpp"
#include "utils/FileSystem.h"

using namespace std;

std::array<DvcLogCbFnUnion_t, static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG) + 1> gCallbacks{};
std::vector<DvcLogType_t> gRegisteredTypes;
string gReceivedData;

int RecordDvcCallback(DvcLogType_t logType, DvcLogCbFnUnion_t fnUnion)
{
    if (static_cast<size_t>(logType) >= gCallbacks.size()) {
        ADD_FAILURE() << "Unexpected callback type: " << static_cast<int>(logType);
        return -1;
    }
    gRegisteredTypes.push_back(logType);
    gCallbacks[static_cast<int>(logType)] = fnUnion;
    return 0;
}

bool RecordMsg(ProfConfig *b, const string &msg)
{
    gReceivedData = msg;
    return true;
}

class CamodelTest : public testing::Test {
public:
    static void SetUpTestCase()
    {
        // only mock once in all camodel test case
        MOCKER(&GetEnv).stubs().will(returnValue(string("true")));
        MOCKER(&DvcSetLogLevelOrigin).stubs().will(returnValue(int(0)));
        MOCKER(&DvcAttachLogCallbackOrigin).stubs().will(invoke(RecordDvcCallback));
        MOCKER(&ProfConfig::SendMsg).stubs().will(invoke(RecordMsg));
        MessageOfProfConfig conf{};
        conf.pmSamplingEnable = true;
        ProfConfig::Instance().Init(conf);
        CamodelHelper::Instance().Enable();
        CamodelCtor();
    }

    static void TearDownTestCase()
    {
        ProfConfig::Instance().Reset();
        GlobalMockObject::verify();
    }

    void SetUp() override { }

    void TearDown() override { }
};

TEST_F(CamodelTest, mock_DvcAttachLogCallback_then_call_dvc_instr_poped_log_expect_receive_data)
{
    vector<char> desc(500, 'a');
    DvcInstrLogEntry_t instrLog{
        0, 0, 1, desc.data(), desc.data()
    };
    gReceivedData.clear();
    auto cb = gCallbacks[static_cast<uint32_t>(DvcLogType::DVC_INSTR_POPPED_LOG)].instrLogCb;
    cb(0, &instrLog);
    // 我们需要等待监听线程接受到消息后并处理，否则该函数就会结束，mock也结束，那么就会报错
    sleep(1);
    ASSERT_GT(gReceivedData.length(), 0);
}

TEST_F(CamodelTest, mock_DvcAttachLogCallback_then_call_dvc_instr_log_expect_receive_data)
{
    vector<char> desc(500, 'a');
    DvcInstrLogEntry_t instrLog{
        0, 0, 1, desc.data(), desc.data()
    };
    gReceivedData.clear();
    auto cb = gCallbacks[static_cast<uint32_t>(DvcLogType::DVC_INSTR_LOG)].instrLogCb;
    cb(0, &instrLog);
    // 我们需要等待监听线程接受到消息后并处理，否则该函数就会结束，mock可能也结束，那么就会报错
    sleep(1);
    ASSERT_GT(gReceivedData.length(), 0);
}

TEST_F(CamodelTest, mock_DvcAttachLogCallback_then_call_dvc_mte_log_expect_receive_data)
{
    DvcMteLogEntry_t mteSendLog{
        0, 0, "send_cmd", {"intf", 0, 1, 1, 1, 1, 1, 1}
    };
    gReceivedData.clear();
    auto cb = gCallbacks[static_cast<uint32_t>(DvcLogType::DVC_MTE_LOG)].mteLogCb;
    cb(0, &mteSendLog);
    // 我们需要等待监听线程接受到消息后并处理，否则该函数就会结束，mock可能也结束，那么就会报错
    sleep(1);
    ASSERT_GT(gReceivedData.length(), 0);
    gReceivedData.clear();
    DvcMteLogEntry_t mteRecvLog {
        0, 0, "recv_rsp", {"intf", 0, 1, 1, 1, 1, 1}
    };
    cb(0, &mteRecvLog);
    sleep(1);
    ASSERT_GT(gReceivedData.length(), 0);
}

TEST_F(CamodelTest, mock_DvcAttachLogCallback_then_call_dvc_icache_log_expect_receive_data)
{
    gReceivedData.clear();
    DvcIcacheLogEntry_t icacheLog {
        0, 0, "miss_read", {0, 1, 1, 1}
    };
    auto cb = gCallbacks[static_cast<uint32_t>(DvcLogType::DVC_ICACHE_LOG)].icacheLogCb;
    cb(0, &icacheLog);
    // 我们需要等待监听线程接受到消息后并处理，否则该函数就会结束，mock可能也结束，那么就会报错
    sleep(1);
    ASSERT_GT(gReceivedData.length(), 0);
}

namespace {
std::mutex g_messageMutex;
std::condition_variable g_messageReady;
std::vector<std::string> g_messages;
bool g_blockSend = false;
bool g_sendEntered = false;
bool g_releaseSend = false;
bool g_failNextSend = false;
bool RecordMessage(ProfConfig *, const std::string &message) {
    std::unique_lock<std::mutex> guard(g_messageMutex);
    if (g_failNextSend) {
        g_failNextSend = false;
        return false;
    }
    if (g_blockSend) {
        g_sendEntered = true;
        g_messageReady.notify_all();
        g_messageReady.wait(guard, [] { return g_releaseSend; });
    }
    g_messages.push_back(message);
    g_messageReady.notify_all();
    return true;
}

std::string WaitForMessage(size_t index) {
    std::unique_lock<std::mutex> guard(g_messageMutex);
    if (!g_messageReady.wait_for(guard, std::chrono::seconds(2), [index] { return g_messages.size() > index; })) {
        return {};
    }
    return g_messages[index];
}
}
class CamodelV2Test : public testing::TestWithParam<std::string> {
protected:
    void SetUp() override {
        MOCKER(&GetEnv).stubs().will(returnValue(std::string("true")));
        previousSocVersion_ = ProfConfig::Instance().socVersion_;
        ProfConfig::Instance().socVersion_ = GetParam();
        MessageOfProfConfig config{};
        config.pmSamplingEnable = true;
        ProfConfig::Instance().Init(config);
        CamodelHelper::Instance().Enable();
        for (auto &callback : gCallbacks) {
            callback = {};
        }
        {
            std::lock_guard<std::mutex> guard(g_messageMutex);
            g_messages.clear();
            g_blockSend = g_sendEntered = g_releaseSend = g_failNextSend = false;
        }
        Common::ResetUbLogLoss();
        gRegisteredTypes.clear();
        MOCKER(&DvcSetLogLevelOrigin).stubs().will(returnValue(0));
        MOCKER(&DvcAttachLogCallbackOrigin).stubs().will(invoke(RecordDvcCallback));
        MOCKER(&ProfConfig::SendMsg).stubs().will(invoke(RecordMessage));
        CamodelCtor();
    }

    void TearDown() override {
        CamodelHelper::Instance().SendSync();
        Common::ResetUbLogLoss();
        GlobalMockObject::verify();
        ProfConfig::Instance().socVersion_ = previousSocVersion_;
    }

private:
    std::string previousSocVersion_;
};

TEST_P(CamodelV2Test, registers_expected_types_and_forwards_v2_fields) {
    std::vector<DvcLogType_t> expected{
        DvcLogType::DVC_INSTR_POPPED_LOG, DvcLogType::DVC_INSTR_LOG, DvcLogType::DVC_MTE_LOG};
    if (GetParam().find("Ascend950") == 0) {
        expected.push_back(DvcLogType::DVC_UB_REQ_LOG);
    }
    EXPECT_EQ(expected, gRegisteredTypes);

    struct Case {
        DvcLogType_t logType;
        uint64_t time;
        DvcInstrLogEntryV2_t entry;
        ProfPacketType packetType;
        const char *expectedJson;
    };
    const std::array<Case, 2> cases{{
        {DvcLogType::DVC_INSTR_LOG, 123, {3, 1, 0x9000, "MOV_XD_SPR", nullptr, R"({"burst_len":128})"},
            ProfPacketType::INSTR_LOG, R"({"burst_len":128})"},
        {DvcLogType::DVC_INSTR_POPPED_LOG, 456, {4, 2, 0x9010, "MOV_SRC", nullptr, "{invalid"},
            ProfPacketType::POPPED_LOG, ""}
    }};
    for (size_t i = 0; i < cases.size(); ++i) {
        auto callback = gCallbacks[static_cast<size_t>(cases[i].logType)].instrLogCbV2;
        ASSERT_NE(callback, nullptr);
        callback(cases[i].time, &cases[i].entry);
        const std::string message = WaitForMessage(i);
        ASSERT_EQ(message.size(), sizeof(ProfPacketHead) + sizeof(Common::DvcInstrLogV2));
        ProfPacketHead head{};
        Common::DvcInstrLogV2 payload{};
        std::memcpy(&head, message.data(), sizeof(head));
        std::memcpy(&payload, message.data() + sizeof(head), sizeof(payload));
        EXPECT_EQ(head.type, cases[i].packetType);
        EXPECT_EQ(payload.time, cases[i].time);
        EXPECT_EQ(payload.pc, cases[i].entry.pc);
        EXPECT_EQ(payload.coreId, cases[i].entry.core_id);
        EXPECT_EQ(payload.subCoreId, cases[i].entry.sub_core_id);
        EXPECT_STREQ(payload.decodeDescr, cases[i].entry.decode_descr);
        EXPECT_STREQ(payload.extendParamsJson, cases[i].expectedJson);
    }
    auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_INSTR_LOG)].instrLogCbV2;
    ASSERT_NE(callback, nullptr);
    DvcInstrLogEntryV2_t instruction{3, 1, 0x9000, "", nullptr, nullptr};
    callback(123, &instruction);
    CamodelHelper::Instance().SendSync();
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), cases.size());
}


namespace {
Common::DvcUbReqLog ReadUbMessage(size_t index)
{
    const auto message = WaitForMessage(index);
    Common::DvcUbReqLog payload{};
    EXPECT_EQ(message.size(), sizeof(ProfPacketHead) + sizeof(payload));
    if (message.size() != sizeof(ProfPacketHead) + sizeof(payload)) {
        return payload;
    }
    ProfPacketHead head{};
    std::copy_n(message.data(), sizeof(head), reinterpret_cast<char *>(&head));
    std::copy_n(message.data() + sizeof(head), sizeof(payload), reinterpret_cast<char *>(&payload));
    EXPECT_EQ(head.type, ProfPacketType::UB_REQ_LOG);
    EXPECT_EQ(payload.version, 1U);
    return payload;
}
}

TEST_P(CamodelV2Test, ub_callback_forwards_owned_fields_and_reports_session_status)
{
    auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    if (GetParam().find("Ascend950") != 0) {
        EXPECT_EQ(callback, nullptr);
        return;
    }
    ASSERT_NE(callback, nullptr);
    Common::ReportUbLogLoss(); // No rejected callbacks: no extra UB status packet.
    char name[] = "RV_VLD";
    DvcUbReqLogEntry_t entry{};
    entry.core_id = 3;
    entry.sub_core_id = 2;
    entry.op = "req";
    entry.data.req = {UINT64_MAX, 827, name, "VEC_LSU_R", 7, 0x1007c62768ULL};
    CamodelHelper::Instance().Disable();
    callback(1, &entry);
    CamodelHelper::Instance().Enable();
    callback(42, &entry);
    name[0] = 'X';
    auto data = ReadUbMessage(0);
    EXPECT_EQ(data.kind, Common::UbReqLogKind::REQUEST);
    EXPECT_EQ(data.time, 42U);
    EXPECT_EQ(data.coreId, 3U);
    EXPECT_EQ(data.subCoreId, 2U);
    EXPECT_EQ(data.reqId, UINT64_MAX);
    EXPECT_EQ(data.instrId, 827U);
    EXPECT_EQ(data.pc, 0x1007c62768ULL);
    EXPECT_EQ(data.masterId, 7U);
    EXPECT_STREQ(data.instrName, "RV_VLD");
    EXPECT_STREQ(data.description, "VEC_LSU_R");
    entry.op = "done";
    callback(43, &entry);
    data = ReadUbMessage(1);
    EXPECT_EQ(data.kind, Common::UbReqLogKind::DONE);
    EXPECT_EQ(data.reqId, 0U); // SDK defines no done payload; never interpret another union member.
    CamodelHelper::Instance().SendSync();
    Common::ReportUbLogLoss();
    Common::ReportUbLogLoss(); // A successful session sends no UB COMPLETE.
    Common::ResetUbLogLoss();
    entry.op = "unsupported";
    callback(44, &entry);
    Common::ReportUbLogLoss();
    EXPECT_EQ(ReadUbMessage(2).kind, Common::UbReqLogKind::LOSS);
    Common::ResetUbLogLoss();
    entry.op = "done";
    callback(45, &entry);
    CamodelHelper::Instance().SendSync();
    EXPECT_EQ(ReadUbMessage(3).kind, Common::UbReqLogKind::DONE);
    Common::ReportUbLogLoss();
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), 4U);
}

TEST_P(CamodelV2Test, send_sync_waits_for_the_message_already_removed_from_the_queue)
{
    {
        std::lock_guard<std::mutex> guard(g_messageMutex);
        g_blockSend = true;
    }
    DvcInstrLogEntryV2_t entry{0, 1, 4, "MOV_XD_SPR", nullptr, nullptr};
    gCallbacks[static_cast<size_t>(DvcLogType::DVC_INSTR_LOG)].instrLogCbV2(1, &entry);
    bool entered;
    {
        std::unique_lock<std::mutex> guard(g_messageMutex);
        entered = g_messageReady.wait_for(guard, std::chrono::seconds(2), [] { return g_sendEntered; });
    }
    EXPECT_TRUE(entered);
    std::promise<void> started;
    auto sync = std::async(std::launch::async, [&started] {
        started.set_value();
        CamodelHelper::Instance().SendSync();
    });
    started.get_future().wait();
    EXPECT_EQ(sync.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    {
        std::lock_guard<std::mutex> guard(g_messageMutex);
        g_releaseSend = true;
        g_messageReady.notify_all();
    }
    EXPECT_EQ(sync.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    sync.get();
    EXPECT_FALSE(WaitForMessage(0).empty());
}

TEST(UbReqLogAdapter, CopiesStringsAndPreservesAllRequestFields)
{
    DvcUbReqLogEntry_t entry{};
    entry.core_id = 3;
    entry.sub_core_id = 2;
    entry.op = "req";
    char name[] = "RV_VLD";
    char master[] = "VEC_LSU_R";
    entry.data.req = {UINT64_MAX, UINT64_MAX, name, master, 7, UINT64_MAX};
    Common::DvcUbReqLog wire{};
    ASSERT_TRUE(Common::ConvertUbReqLog(42, &entry, wire));
    name[0] = master[0] = 'X';
    EXPECT_STREQ(wire.instrName, "RV_VLD");
    EXPECT_STREQ(wire.description, "VEC_LSU_R");
    EXPECT_EQ(wire.reqId, UINT64_MAX);
    EXPECT_EQ(wire.instrId, UINT64_MAX);
    EXPECT_EQ(wire.pc, UINT64_MAX);
    EXPECT_EQ(wire.masterId, 7U);
    EXPECT_EQ(wire.coreId, 3U);
    EXPECT_EQ(wire.subCoreId, 2U);
    EXPECT_EQ(wire.time, 42U);
}

TEST(UbReqLogAdapter, ConvertsOnlyTheActiveUnionMember)
{
    DvcUbReqLogEntry_t entry{};
    Common::DvcUbReqLog wire{};
    entry.op = "grant";
    char direction[] = "RMW_WR";
    entry.data.grant = {9, direction, 32, 4, UINT64_MAX};
    ASSERT_TRUE(Common::ConvertUbReqLog(42, &entry, wire));
    direction[0] = 'X';
    EXPECT_EQ(wire.kind, Common::UbReqLogKind::GRANT);
    EXPECT_EQ(wire.reqId, 9U);
    EXPECT_STREQ(wire.description, "RMW_WR");
    EXPECT_EQ(wire.uopSize, 32U);
    EXPECT_EQ(wire.uopCount, 4U);
    EXPECT_EQ(wire.grantSize, UINT64_MAX);
    entry.op = "vp_recv";
    entry.data.bank = {10, UINT64_MAX, 0xff00, 17};
    ASSERT_TRUE(Common::ConvertUbReqLog(43, &entry, wire));
    EXPECT_EQ(wire.kind, Common::UbReqLogKind::BANK);
    EXPECT_EQ(wire.reqId, 10U);
    EXPECT_EQ(wire.addr, UINT64_MAX);
    EXPECT_EQ(wire.bank, 0xff00U);
    EXPECT_EQ(wire.bg, 17U);
    EXPECT_EQ(wire.grantSize, 0U); // Reused targets cannot retain fields from an earlier event.
    entry.op = "cflt";
    char conflict[] = "CFLT";
    entry.data.cflt = {11, conflict};
    ASSERT_TRUE(Common::ConvertUbReqLog(44, &entry, wire));
    conflict[0] = 'X';
    EXPECT_EQ(wire.kind, Common::UbReqLogKind::CONFLICT);
    EXPECT_EQ(wire.reqId, 11U);
    EXPECT_STREQ(wire.description, "CFLT");
    entry.op = "done";
    ASSERT_TRUE(Common::ConvertUbReqLog(45, &entry, wire));
    EXPECT_EQ(wire.kind, Common::UbReqLogKind::DONE);
    EXPECT_EQ(wire.reqId, 0U);
    EXPECT_EQ(wire.description[0], '\0');
}

TEST(UbReqLogAdapter, RejectsNullUnknownAndUnterminatedStringsAtTheBufferBoundary)
{
    Common::DvcUbReqLog wire{};
    EXPECT_FALSE(Common::ConvertUbReqLog(0, nullptr, wire));
    DvcUbReqLogEntry_t entry{};
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.op = "unknown";
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    char target[4]{};
    EXPECT_FALSE(Common::CopyUbString(nullptr, target));
    EXPECT_TRUE(Common::CopyUbString("", target));
    EXPECT_STREQ(target, "");
    EXPECT_TRUE(Common::CopyUbString("abc", target));
    EXPECT_STREQ(target, "abc");
    const char unterminated[4] = {'a', 'b', 'c', 'd'};
    EXPECT_FALSE(Common::CopyUbString(unterminated, target));
    EXPECT_STREQ(target, "abc");
    const std::string full(sizeof(wire.instrName), 'x');
    const std::string valid(full.size() - 1, 'x');
    entry.op = "req";
    entry.data.req = {1, 2, valid.c_str(), "MTE_R", 0, 4};
    EXPECT_TRUE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.data.req.instr_name = full.c_str();
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.data.req.instr_name = nullptr;
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.data.req.instr_name = "RV_VLD";
    entry.data.req.master = nullptr;
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.op = "grant";
    entry.data.grant = {};
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
    entry.op = "cflt";
    entry.data.cflt = {};
    EXPECT_FALSE(Common::ConvertUbReqLog(0, &entry, wire));
}

TEST_P(CamodelV2Test, ub_callback_forwards_grant_bank_and_conflict_payloads)
{
    const auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    if (GetParam().find("Ascend950") != 0) {
        EXPECT_EQ(callback, nullptr);
        return;
    }
    ASSERT_NE(callback, nullptr);
    DvcUbReqLogEntry_t entry{};
    entry.core_id = 17;
    entry.sub_core_id = 2;
    entry.op = "grant";
    char direction[] = "rmw_rd";
    entry.data.grant = {UINT64_MAX, direction, UINT32_MAX, UINT32_MAX, UINT64_MAX};
    callback(200, &entry);
    direction[0] = 'X';
    entry.op = "vp_recv";
    entry.data.bank = {UINT64_MAX, UINT64_MAX, UINT32_MAX, UINT32_MAX};
    callback(100, &entry);
    entry.op = "cflt";
    char conflict[] = "CFLT_BLOCKED";
    entry.data.cflt = {UINT64_MAX, conflict};
    callback(150, &entry);
    conflict[0] = 'X';
    const auto grant = ReadUbMessage(0);
    EXPECT_EQ(grant.kind, Common::UbReqLogKind::GRANT);
    EXPECT_EQ(grant.time, 200U);
    EXPECT_EQ(grant.coreId, 17U);
    EXPECT_EQ(grant.subCoreId, 2U);
    EXPECT_EQ(grant.reqId, UINT64_MAX);
    EXPECT_EQ(grant.uopSize, UINT32_MAX);
    EXPECT_EQ(grant.uopCount, UINT32_MAX);
    EXPECT_EQ(grant.grantSize, UINT64_MAX);
    EXPECT_STREQ(grant.description, "rmw_rd");
    const auto bank = ReadUbMessage(1);
    EXPECT_EQ(bank.kind, Common::UbReqLogKind::BANK);
    EXPECT_EQ(bank.time, 100U);
    EXPECT_EQ(bank.addr, UINT64_MAX);
    EXPECT_EQ(bank.bank, UINT32_MAX);
    EXPECT_EQ(bank.bg, UINT32_MAX);
    EXPECT_EQ(bank.grantSize, 0U);
    const auto blocked = ReadUbMessage(2);
    EXPECT_EQ(blocked.kind, Common::UbReqLogKind::CONFLICT);
    EXPECT_EQ(blocked.time, 150U);
    EXPECT_EQ(blocked.reqId, UINT64_MAX);
    EXPECT_STREQ(blocked.description, "CFLT_BLOCKED");
    CamodelHelper::Instance().SendSync();
    Common::ReportUbLogLoss();
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), 3U);
}

TEST_P(CamodelV2Test, ub_rejected_record_latches_loss_until_finish_and_next_session_recovers)
{
    const auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    if (GetParam().find("Ascend950") != 0) {
        EXPECT_EQ(callback, nullptr);
        return;
    }
    ASSERT_NE(callback, nullptr);
    DvcUbReqLogEntry_t entry{};
    entry.sub_core_id = 1;
    entry.op = "vp_recv";
    entry.data.bank = {1, 0x80, 4, 4};
    callback(100, &entry);
    entry.sub_core_id = 3;
    callback(101, &entry); // An invalid subcore must latch loss even between valid callbacks.
    entry.sub_core_id = 1;
    callback(101, nullptr);
    entry.data.bank.req_id = 2;
    callback(102, &entry);
    CamodelHelper::Instance().SendSync();
    Common::ReportUbLogLoss();
    EXPECT_EQ(ReadUbMessage(0).reqId, 1U);
    EXPECT_EQ(ReadUbMessage(1).reqId, 2U);
    EXPECT_EQ(ReadUbMessage(2).kind, Common::UbReqLogKind::LOSS);
    callback(200, &entry); // Reporting loss resets the previous failure without an explicit Reset.
    CamodelHelper::Instance().SendSync();
    Common::ReportUbLogLoss();
    EXPECT_EQ(ReadUbMessage(3).time, 200U);
    Common::ReportUbLogLoss();
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), 4U);
}

TEST_P(CamodelV2Test, empty_request_identity_is_loss_but_optional_description_can_be_empty)
{
    if (GetParam().find("Ascend950") != 0) { return; }
    const auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    ASSERT_NE(callback, nullptr);
    DvcUbReqLogEntry_t entry{};
    entry.sub_core_id = 1;
    entry.op = "req";
    entry.data.req = {1, 1, "", "", 0, 4};
    callback(100, &entry);
    entry.data.req.instr_name = nullptr;
    callback(101, &entry);
    ASSERT_TRUE(CamodelHelper::Instance().SendSync());
    ASSERT_TRUE(Common::ReportUbLogLoss());
    EXPECT_EQ(ReadUbMessage(0).kind, Common::UbReqLogKind::LOSS);
    entry.data.req.instr_name = "RV_VLD";
    callback(102, &entry);
    ASSERT_TRUE(CamodelHelper::Instance().SendSync());
    EXPECT_EQ(ReadUbMessage(1).kind, Common::UbReqLogKind::REQUEST);
    EXPECT_STREQ(ReadUbMessage(1).description, "");
    ASSERT_TRUE(Common::ReportUbLogLoss());
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), 2U);
}

TEST_P(CamodelV2Test, failed_delivery_is_latched_until_loss_and_next_session_resets)
{
    if (GetParam().find("Ascend950") != 0) { return; }
    const auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    DvcUbReqLogEntry_t entry{};
    entry.sub_core_id = 1; entry.op = "vp_recv"; entry.data.bank = {1, 0, 0, 0};
    {
        std::lock_guard<std::mutex> guard(g_messageMutex);
        g_failNextSend = true;
    }
    callback(100, &entry);
    EXPECT_FALSE(CamodelHelper::Instance().SendSync());
    callback(101, &entry);
    const bool delivered = CamodelHelper::Instance().SendSync();
    EXPECT_FALSE(delivered);
    ASSERT_TRUE(Common::ReportUbLogLoss(delivered));
    EXPECT_EQ(ReadUbMessage(0).kind, Common::UbReqLogKind::BANK);
    EXPECT_EQ(ReadUbMessage(1).kind, Common::UbReqLogKind::LOSS);
    {
        std::lock_guard<std::mutex> guard(g_messageMutex);
        g_failNextSend = true;
    }
    EXPECT_FALSE(Common::ReportUbLogLoss(false));
    CamodelHelper::Instance().Enable();
    Common::ResetUbLogLoss();
    callback(102, &entry);
    EXPECT_TRUE(CamodelHelper::Instance().SendSync());
    EXPECT_TRUE(Common::ReportUbLogLoss());
    EXPECT_EQ(ReadUbMessage(2).time, 102U);
}

TEST_P(CamodelV2Test, failed_execution_reports_loss_and_failed_loss_cannot_finish_normally)
{
    if (GetParam().find("Ascend950") != 0) { return; }
    ProfConfig::Instance().profConfig_.isSimulator = true;
    ProfConfig::Instance().SetLogTransFlag(true);
    MOCKER(&ProfConfig::GetOutputPathFromRemote).stubs().will(returnValue(std::string{}));
    MOCKER(&ProfConfig::NotifyStopTransLog).expects(once());
    ProfDataCollect collector;
    const auto callback = gCallbacks[static_cast<size_t>(DvcLogType::DVC_UB_REQ_LOG)].ubReqLogCb;
    DvcUbReqLogEntry_t entry{};
    entry.sub_core_id = 1; entry.op = "vp_recv"; entry.data.bank = {1, 0, 0, 0};
    for (const bool deliverLoss : {true, false}) {
        CamodelHelper::Instance().Enable();
        Common::ResetUbLogLoss();
        callback(100, &entry);
        ASSERT_TRUE(CamodelHelper::Instance().SendSync());
        {
            std::lock_guard<std::mutex> guard(g_messageMutex);
            g_failNextSend = !deliverLoss;
        }
        collector.ProfData(false);
        EXPECT_FALSE(CamodelHelper::Instance().IsEnable());
    }
    EXPECT_EQ(ReadUbMessage(1).kind, Common::UbReqLogKind::LOSS);
    std::lock_guard<std::mutex> guard(g_messageMutex);
    EXPECT_EQ(g_messages.size(), 3U);
}

TEST(UbReqLogAdapter, ValidatesEveryStringFieldAtItsWireCapacity)
{
    Common::DvcUbReqLog wire{};
    const std::string valid(sizeof(wire.description) - 1, 'x');
    const std::string full(sizeof(wire.description), 'x');
    DvcUbReqLogEntry_t entry{};
    for (const char *op : {"req", "grant", "cflt"}) {
        entry.op = op;
        for (const auto *text : {valid.c_str(), full.c_str(), ""}) {
            if (std::string(op) == "req") {
                entry.data.req = {1, 2, "RV_VLD", text, 0, 4};
            } else if (std::string(op) == "grant") {
                entry.data.grant = {1, text, 32, 1, 32};
            } else {
                entry.data.cflt = {1, text};
            }
            const bool expected = text != full.c_str();
            SCOPED_TRACE(std::string(op) + " length=" + std::to_string(std::strlen(text)));
            ASSERT_EQ(Common::ConvertUbReqLog(100, &entry, wire), expected);
            if (expected) {
                EXPECT_STREQ(wire.description, text);
                EXPECT_EQ(wire.description[std::strlen(text)], '\0');
            }
        }
    }
}

INSTANTIATE_TEST_SUITE_P(A5AndA6, CamodelV2Test,
    testing::Values(
        std::string("Ascend950DT_950x"), std::string("Ascend960DT_966B7"), std::string("Ascend960PR_969A1")));
