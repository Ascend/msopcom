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

#pragma once

#include <atomic>

namespace func_injection {

// 参数和下发状态任一开始析构，退出期的 ACL kernel API 就只能直通原实现。
inline std::atomic<bool> &InjectionShuttingDownFlag() noexcept
{
    static std::atomic<bool> shuttingDown{false};
    return shuttingDown;
}

inline bool IsInjectionShuttingDown() noexcept
{
    return InjectionShuttingDownFlag().load(std::memory_order_relaxed);
}

// 作为最后一个成员，保证在所属管理器的容器析构之前关闭采集入口。
struct InjectionShutdownGuard {
    ~InjectionShutdownGuard()
    {
        InjectionShuttingDownFlag().store(true, std::memory_order_relaxed);
    }
};

} // namespace func_injection
