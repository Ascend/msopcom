/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * ------------------------------------------------------------------------- */

#include <cstdlib>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/MemGuard.h"

namespace {
constexpr char const *CHILD_ENV = "MSOP_GUARD_LIFETIME_CHILD";
constexpr char const *CHILD_FILTER = "--gtest_filter=GuardLifetime.survives_static_destruction_order";

void AccessExitTimePath() {
    GuardBlockInfo info{};
    (void)MemoryGuard::Instance().GetGuardBlockInfoByUserAddr(reinterpret_cast<void *>(0x1000), info);
    (void)DeviceContext::Instance(0).GetDeviceId();
}
}

TEST(GuardLifetime, survives_static_destruction_order) {
    if (std::getenv(CHILD_ENV) != nullptr) {
        // 先注册退出回调，再构造单例，使它们在无修复时先于回调被静态析构
        std::atexit(AccessExitTimePath);
        MemoryGuard::Instance().AddGuardBlockForTest(0, reinterpret_cast<void *>(0x1000));
        (void)DeviceContext::Instance(0);
        std::exit(0);
    }

    pid_t pid = fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        setenv(CHILD_ENV, "1", 1);
        execl("/proc/self/exe", "injectionTest", CHILD_FILTER, nullptr);
        _exit(127);
    }
    int status = 0;
    ASSERT_EQ(waitpid(pid, &status, 0), pid);
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}
