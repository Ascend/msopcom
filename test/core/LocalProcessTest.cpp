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


#include <thread>
#include <limits>
#include <fcntl.h>
#include "utils/Serialize.h"
#include "utils/Protocol.h"
#include <gtest/gtest.h>
#define private public
#define protected public
#include "core/LocalProcess.h"
#undef private
#undef protected
#include "core/RemoteProcess.h"
#include "mockcpp/mockcpp.hpp"

// 针对多进程间的信息交互，在UT中采用多线程进行模拟
// 针对用例的设计，需要覆盖基础的接口
// 说明：对于阻塞接口，需要多线程实现；其他可以单独实现

TEST(LocalProcess, send_log_expect_success)
{
    RemoteProcess remote(CommType::MEMORY);
    LocalProcess::GetInstance(CommType::MEMORY).Log(LogLevel::ERROR, "something happens.");
    std::string recvMsg;
    (void)remote.Wait(0, recvMsg);
    ASSERT_STREQ(recvMsg.c_str(), "[LOG][ERROR] something happens.;");
}

TEST(LocalProcess, notify_no_block_expect_success)
{
    RemoteProcess remote(CommType::MEMORY);
    LocalProcess::GetInstance(CommType::MEMORY).Notify("test");
    std::string recvMsg;
    (void)remote.Wait(0, recvMsg);
    std::string notifyMsg = "test";
    ASSERT_STREQ(recvMsg.c_str(), notifyMsg.c_str());
}

TEST(LocalProcess, wait_expect_success)
{
    RemoteProcess remote(CommType::MEMORY);
    std::string sendMsg = "hello";
    remote.Notify(0, sendMsg);
    std::string recvMsg = "";
    LocalProcess::GetInstance(CommType::MEMORY).Wait(recvMsg);
    ASSERT_STREQ(recvMsg.c_str(), sendMsg.c_str());
}

TEST(LocalProcess, wait_api_test_return_success)
{
    MOCKER(&LocalProcess::Wait).stubs().will(returnValue(ssize_t(0)));
    std::string msg;
    ASSERT_EQ(Wait(msg), 0);
    GlobalMockObject::verify();
}

TEST(LocalProcess, log_api_test)
{
    MOCKER(&LocalProcess::Log).stubs().will(returnValue(0));
    std::string log = "test";
    DebugLog(log);
    InfoLog(log);
    WarnLog(log);
}

namespace {
// 用Client原有虚接口替换发送端，不修改产品接口，也不对虚函数地址打桩。
class FragmentingClient : public Client {
public:
    explicit FragmentingClient(CommType type = CommType::MEMORY) : Client(type) {}
    ssize_t WriteWithFd(const std::string &message, int fd) override {
        fdHeader = message;
        capturedFd = fd;
        return fdResult;
    }
    ssize_t Write(const std::string &message) override {
        const size_t count = std::min(size_t{3}, message.size());
        written.append(message.data(), count);
        return static_cast<ssize_t>(count);
    }
    ssize_t fdResult{-1};
    int capturedFd{-1};
    std::string written;
    std::string fdHeader;
};

std::vector<PacketHead> ReadPacketHeads(const std::string &bytes) {
    std::vector<PacketHead> heads;
    EXPECT_EQ(bytes.size() % sizeof(PacketHead), 0U);
    if (bytes.size() % sizeof(PacketHead) != 0) {
        return heads;
    }
    for (size_t offset = 0; offset < bytes.size(); offset += sizeof(PacketHead)) {
        PacketHead head{};
        EXPECT_TRUE(Deserialize(bytes.substr(offset, sizeof(head)), head));
        heads.push_back(head);
    }
    return heads;
}

std::string MakeHeaderPacket(PacketType type) {
    return Serialize(PacketHead{type, 0, 0});
}
}

TEST(LocalProcess, socket_binary_does_not_fall_back_after_fd_frame_starts) {
    LocalProcess process(CommType::MEMORY, true);
    auto *client = new FragmentingClient(CommType::SOCKET);
    delete process.client_;
    process.client_ = client;
    const std::vector<char> binary{'p', 'e', 'e', 'r'};
    uint64_t previousOrder = 0;
    for (ssize_t sent : {ssize_t{1}, static_cast<ssize_t>(sizeof(PacketHead) + sizeof(uint64_t)), ssize_t{-1}}) {
        SCOPED_TRACE(sent);
        // 用可写 fd 替代 memfd 创建，发送成功与失败分支都不依赖系统的 memfd 支持
        const int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        ASSERT_GE(fd, 0);
        MOCKER(&LocalProcess::CreateKernelMemfd).stubs().will(returnValue(fd));
        client->written.clear();
        client->fdResult = sent;
        const ssize_t result = process.NotifyKernelBinary(binary);
        GlobalMockObject::verify();
        PacketHead head{};
        ASSERT_TRUE(Deserialize(client->fdHeader.substr(0, sizeof(head)), head));
        EXPECT_GT(head.orderId, 0);
        if (previousOrder != 0) {
            EXPECT_EQ(head.orderId, previousOrder + 1);
        }
        previousOrder = head.orderId;
        const auto fdHeader =
            Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, head.orderId}, uint64_t{binary.size()});
        EXPECT_EQ(client->fdHeader, fdHeader);
        EXPECT_EQ(client->capturedFd, fd);
        EXPECT_EQ(fcntl(client->capturedFd, F_GETFD), -1);
        EXPECT_EQ(result, sent == static_cast<ssize_t>(fdHeader.size()) ? sent : -1);
        EXPECT_TRUE(client->written.empty());
    }
}

TEST(LocalProcess, first_socket_binary_can_select_stream_but_cannot_switch_back) {
    // Fail creation, writing to the fd, or sending before any frame bytes are written.
    for (int failure : {0, 1, 2}) {
        SCOPED_TRACE(failure);
        LocalProcess process(CommType::MEMORY, true);
        auto *client = new FragmentingClient(CommType::SOCKET);
        delete process.client_;
        process.client_ = client;
        const std::vector<char> binary{'p', 'e', 'e', 'r'};
        const int fd = failure == 0 ? -1 : open("/dev/null", O_RDWR | O_CLOEXEC);
        if (failure != 0) {
            ASSERT_GE(fd, 0);
        }
        if (failure == 1) {
            MOCKER(&write).stubs().will(returnValue(ssize_t{-1}));
        }
        MOCKER(&LocalProcess::CreateKernelMemfd).stubs().will(returnValue(fd));
        const auto result = process.NotifyKernelBinary(binary);
        GlobalMockObject::verify();
        if (fd >= 0) {
            EXPECT_EQ(fcntl(fd, F_GETFD), -1);
        }
        const auto expected = sizeof(PacketHead) + sizeof(uint64_t) + binary.size();
        ASSERT_EQ(result, expected);
        ASSERT_EQ(client->written.size(), expected);
        client->written.clear();
        client->capturedFd = -1;
        MOCKER(&LocalProcess::CreateKernelMemfd).expects(never());
        EXPECT_EQ(process.NotifyKernelBinary(binary), expected);
        GlobalMockObject::verify();
        PacketHead head{};
        ASSERT_TRUE(Deserialize(client->written.substr(0, sizeof(head)), head));
        EXPECT_EQ(head.type, PacketType::KERNEL_BINARY);
        EXPECT_EQ(client->capturedFd, -1);
    }
}

TEST(LocalProcess, memory_binary_always_sends_the_complete_byte_stream) {
    LocalProcess process(CommType::MEMORY, true);
    auto *client = new FragmentingClient();
    delete process.client_;
    process.client_ = client;
    const std::vector<char> binary{'p', 'e', 'e', 'r'};
    const auto sent = process.NotifyKernelBinary(binary);
    PacketHead head{};
    ASSERT_TRUE(Deserialize(client->written.substr(0, sizeof(head)), head));
    EXPECT_GT(head.orderId, 0);
    const auto expected = Serialize(PacketHead{PacketType::KERNEL_BINARY, 0, head.orderId}, uint64_t{binary.size()}) +
        std::string(binary.begin(), binary.end());
    EXPECT_EQ(sent, expected.size());
    EXPECT_EQ(client->written, expected);
    EXPECT_EQ(client->capturedFd, -1);
}

// 无效包不取号；编号耗尽后拒绝发送，避免编号回绕造成工具侧等待错误的包
TEST(LocalProcess, invalid_packet_and_exhausted_counter_do_not_send) {
    LocalProcess process(CommType::MEMORY, true);
    auto *client = new FragmentingClient();
    delete process.client_;
    process.client_ = client;
    auto &counter = LocalProcess::State().nextOrderId;
    const auto saved = counter.load();
    EXPECT_EQ(process.Notify(""), -1);
    EXPECT_EQ(counter.load(), saved);
    counter.store(std::numeric_limits<uint64_t>::max());
    const auto packet = Serialize(PacketHead{PacketType::DEVICE_SUMMARY, 0, 0});
    const auto normalResult = process.Notify(packet);
    const auto binaryResult = process.NotifyKernelBinary({'b'});
    counter.store(0);
    const auto zeroResult = LocalProcess::ReserveOrderId();
    counter.store(saved); // 恢复进程级计数器，避免影响后续用例
    EXPECT_EQ(normalResult, -1);
    EXPECT_EQ(binaryResult, -1);
    EXPECT_EQ(zeroResult, 0);
    EXPECT_TRUE(client->written.empty());
    EXPECT_EQ(client->capturedFd, -1);
}

// 测试场景：建组期间同连接的辅助包与组内包、跨连接包及跨线程包交错发送
// 测试预期：只有当前线程当前连接的辅助包复用组号，其它包使用全局号，组内局部号连续
TEST(LocalProcess, kernel_report_group_keeps_connection_and_thread_scope) {
    LocalProcess process(CommType::MEMORY, true);
    LocalProcess otherConnection(CommType::MEMORY, true);
    auto *client = new FragmentingClient();
    auto *otherClient = new FragmentingClient();
    delete process.client_;
    delete otherConnection.client_;
    process.client_ = client;
    otherConnection.client_ = otherClient;

    ASSERT_TRUE(process.BeginKernelReport());
    ASSERT_EQ(otherConnection.NotifyKernelReport(MakeHeaderPacket(PacketType::KERNEL_RECORD)),
        static_cast<ssize_t>(sizeof(PacketHead)));
    std::thread otherThread([&process]() {
        EXPECT_EQ(process.NotifyKernelReport(MakeHeaderPacket(PacketType::KERNEL_RECORD)),
            static_cast<ssize_t>(sizeof(PacketHead)));
    });
    otherThread.join();
    ASSERT_EQ(process.Notify(MakeHeaderPacket(PacketType::DEVICE_SUMMARY)), static_cast<ssize_t>(sizeof(PacketHead)));
    ASSERT_EQ(process.NotifyKernelReport(MakeHeaderPacket(PacketType::KERNEL_RECORD)),
        static_cast<ssize_t>(sizeof(PacketHead)));
    process.CompleteKernelReport();
    process.EndKernelReport();

    const auto heads = ReadPacketHeads(client->written);
    const auto otherHeads = ReadPacketHeads(otherClient->written);
    ASSERT_EQ(heads.size(), 5U);
    ASSERT_EQ(otherHeads.size(), 1U);
    EXPECT_EQ(heads[0].type, PacketType::KERNEL_REPORT_BEGIN);
    EXPECT_EQ(heads[0].groupSequence, 0U);
    EXPECT_EQ(heads[1].type, PacketType::KERNEL_RECORD); // 另一线程回退到普通全局包
    EXPECT_EQ(heads[1].groupSequence, 0U);
    EXPECT_EQ(heads[2].type, PacketType::DEVICE_SUMMARY); // Host 包仍取全局编号
    EXPECT_EQ(heads[2].groupSequence, 0U);
    EXPECT_EQ(heads[3].orderId, heads[0].orderId);
    EXPECT_EQ(heads[3].groupSequence, 1U);
    EXPECT_EQ(heads[4].orderId, heads[0].orderId);
    EXPECT_EQ(heads[4].groupSequence, 2U);
    EXPECT_EQ(heads[4].type, PacketType::KERNEL_REPORT_END);
    EXPECT_EQ(otherHeads[0].groupSequence, 0U);
    EXPECT_EQ(otherHeads[0].orderId, heads[0].orderId + 1);
    EXPECT_EQ(heads[1].orderId, heads[0].orderId + 2);
    EXPECT_EQ(heads[2].orderId, heads[0].orderId + 3);
    EXPECT_EQ(client->written.size(), heads.size() * sizeof(PacketHead)); // 小块写入仍完整发送
    EXPECT_EQ(otherClient->written.size(), sizeof(PacketHead));
}

// 测试场景：建组未完成时退出，再完成下一组
// 测试预期：前组发送 ABORT，状态清除后新组可复用并发送 END，局部号从 1 重新开始
TEST(LocalProcess, kernel_report_abort_clears_state_and_fragmented_packets_are_complete) {
    LocalProcess process(CommType::MEMORY, true);
    auto *client = new FragmentingClient();
    delete process.client_;
    process.client_ = client;

    ASSERT_TRUE(process.BeginKernelReport());
    ASSERT_EQ(process.NotifyKernelReport(MakeHeaderPacket(PacketType::KERNEL_RECORD)),
        static_cast<ssize_t>(sizeof(PacketHead)));
    process.EndKernelReport();
    ASSERT_TRUE(process.BeginKernelReport());
    process.CompleteKernelReport();
    process.EndKernelReport();

    const auto heads = ReadPacketHeads(client->written);
    ASSERT_EQ(heads.size(), 5U);
    EXPECT_EQ(heads[0].type, PacketType::KERNEL_REPORT_BEGIN);
    EXPECT_EQ(heads[1].type, PacketType::KERNEL_RECORD);
    EXPECT_EQ(heads[1].orderId, heads[0].orderId);
    EXPECT_EQ(heads[1].groupSequence, 1U);
    EXPECT_EQ(heads[2].type, PacketType::KERNEL_REPORT_ABORT);
    EXPECT_EQ(heads[2].orderId, heads[0].orderId);
    EXPECT_EQ(heads[2].groupSequence, 2U);
    EXPECT_EQ(heads[3].type, PacketType::KERNEL_REPORT_BEGIN);
    EXPECT_EQ(heads[3].groupSequence, 0U);
    EXPECT_EQ(heads[3].orderId, heads[0].orderId + 1);
    EXPECT_EQ(heads[4].type, PacketType::KERNEL_REPORT_END);
    EXPECT_EQ(heads[4].orderId, heads[3].orderId);
    EXPECT_EQ(heads[4].groupSequence, 1U);
    EXPECT_EQ(client->written.size(), heads.size() * sizeof(PacketHead));
}

// 测试场景：从当前线程静态结束入口分别结束完整组、未完成组，并在无组及其它线程调用
// 测试预期：当前线程依次发送 END 和 ABORT；重复/无组及其它线程调用不发送结束包
TEST(LocalProcess, end_current_kernel_report_ends_only_current_thread_group)
{
    LocalProcess process(CommType::MEMORY, true);
    auto *client = new FragmentingClient();
    delete process.client_;
    process.client_ = client;

    ASSERT_TRUE(process.BeginKernelReport());
    process.CompleteKernelReport();
    LocalProcess::EndCurrentKernelReport();

    ASSERT_TRUE(process.BeginKernelReport());
    std::thread otherThread([]() { LocalProcess::EndCurrentKernelReport(); });
    otherThread.join();
    auto heads = ReadPacketHeads(client->written);
    ASSERT_EQ(heads.size(), 3U);
    EXPECT_EQ(heads[0].type, PacketType::KERNEL_REPORT_BEGIN);
    EXPECT_EQ(heads[1].type, PacketType::KERNEL_REPORT_END);
    EXPECT_EQ(heads[2].type, PacketType::KERNEL_REPORT_BEGIN);

    LocalProcess::EndCurrentKernelReport();
    const size_t bytesAfterAbort = client->written.size();
    LocalProcess::EndCurrentKernelReport();
    EXPECT_EQ(client->written.size(), bytesAfterAbort);

    heads = ReadPacketHeads(client->written);
    ASSERT_EQ(heads.size(), 4U);
    EXPECT_EQ(heads[3].type, PacketType::KERNEL_REPORT_ABORT);
}
