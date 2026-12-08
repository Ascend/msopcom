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


#ifndef __CORE_LOCAL_PROCESS_H__
#define __CORE_LOCAL_PROCESS_H__

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <csignal>
#include <unistd.h>
#include "Communication.h"

class LocalDevice;

enum class LogLevel : uint8_t {
    DEBUG = 0U,
    INFO,
    WARN,
    ERROR,
};

// LocalProcess类是本进程的抽象，由于桩函数本身在用户进程中，对于这个进程的操作提供公共能力
// 由于工具的本体在远端进程中，所以，LocalProcess会利用通信实现一些行为抽象
// 由于应用本身存在跨进程的情况，需要抽象适配本进程行为。
// 具体行为包括：
// 1. 日志操作
// 2. 事件通知
// 特别说明：
// 1. 多进程场景下每个进程实例化一个 LocalProcess 实例进行连接，服务端由 ClientId 区分客户端
// 2. 多线程场景下各线程可以共用 LocalProcess 实例，由协议层进行线程的区分
class LocalProcess {
public:
    explicit LocalProcess(CommType type, bool isDeviceConnection = false);
    static LocalProcess &GetInstance(CommType type = CommType::SOCKET);
    ~LocalProcess();
    void Log(LogLevel level, std::string msg) const;
    // 通用通知直接发送，设备业务包在当前连接锁内取号后发送
    ssize_t Notify(std::string msg) const;

    // 成功同步后占据全局顺序位置；组状态只属于当前线程和当前设备连接
    bool BeginKernelReport() const;
    // 辅助登记与指令块共用组内序号；未建组时沿用普通全局编号
    ssize_t NotifyKernelReport(std::string msg) const;
    // finalize 完整回传后标记成功；作用域退出时统一发送正常或失败结束
    void CompleteKernelReport() const;
    void EndKernelReport() const;
    // 退出前结束当前线程已建立的回传组，不查询或创建新的设备连接
    static void EndCurrentKernelReport();

    // The first ELF report selects the transport for this connection.
    ssize_t NotifyKernelBinary(std::vector<char> const &elfData) const;
    ssize_t Wait(std::string& msg, uint32_t timeOut = 10) const;
    int TerminateWithSignal(int signo = SIGINT) const;

    // 在访问检测进程状态前拒绝复用 fork 继承的状态
    static void CheckProcessOwner();
    // 只序列化同一设备的常规算子检测，查表锁在等待设备锁前释放
    static std::unique_lock<std::mutex> LockSanitizerLaunch(int32_t deviceId);
    // 为名称命中的下发分配一基序号；0 表示耗尽
    static uint64_t ReserveSanitizerLaunchOrdinal();

protected:
    // 设备连接表和编号源属于整个 Host 进程，由所有设备连接共享
    struct ProcessState {
        const pid_t ownerPid{getpid()};
        std::mutex devicesMutex; // 防止 devices 在多线程下被同时修改
        std::unordered_map<int32_t, std::unique_ptr<LocalDevice>> devices; // 当前 Host 进程的设备连接对象表
        std::atomic<uint64_t> nextOrderId{1};
        std::map<int32_t, std::mutex> sanitizerLaunchLocks; // 由 devicesMutex 保护表结构
        std::atomic<uint64_t> sanitizerLaunchCount{0}; // 独立于通信包序号
    };
    // 首次访问时在 LocalProcess.cpp 中创建进程共享状态
    static ProcessState &State();
    // 从当前 Host 进程的共享编号源取一个业务号；0 表示编号耗尽
    static uint64_t ReserveOrderId();

private:
    // 不把同设备其它线程的真实 Host 事件归入本次 launch
    struct KernelReportState {
        const LocalProcess *connection{};
        uint64_t orderId{};
        uint32_t sequence{};
        bool complete{};
    };
    static KernelReportState &KernelReport();
    enum class BinaryTransport {
        UNSELECTED,
        STREAM,
        FD
    };
    // Create the backing file for socket ELF frames.
    static int CreateKernelMemfd(const char *name);
    // Write already-framed bytes without assigning a sequence number.
    ssize_t SendBytes(std::string const &msg) const;

    const bool isDeviceConnection_; // 仅设备业务连接需要进程编号，配置和通用文本通知不解析包头，不能加编号
    mutable std::mutex sendMutex_; // 保护当前连接的完整设备包发送，不是进程共享锁
    mutable BinaryTransport binaryTransport_{BinaryTransport::UNSELECTED};
    Client* client_ = nullptr;
}; // class LocalProcess

ssize_t Notify(std::string message);

ssize_t Wait(std::string& msg);

void DebugLog(std::string message);

void InfoLog(std::string message);

void WarnLog(std::string message);

void ErrorLog(std::string message);

#endif // __CORE_LOCAL_PROCESS_H__
