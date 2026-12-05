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
#ifndef __PROTOCOL_H__
#define __PROTOCOL_H__

#include <cstdint>
#include "BasicDefs.h"
enum class ProfPacketType : uint32_t {
    CONFIG = 0,
    DATA_PATH,
    PROCESS_CTRL,
    DBI_DATA,
    COLLECT_START,
    PROF_FINISH,
    INSTR_LOG = 20,
    POPPED_LOG,
    ICACHE_LOG,
    MTE_LOG,
    CCU_LOG,
    INVALID,
    UB_REQ_LOG = 40, // Fixed wire ID shared by injection and msopprof; 26-39 remain reserved.
};
static_assert(static_cast<uint32_t>(ProfPacketType::UB_REQ_LOG) == 40, "UB packet wire ID must remain stable");

struct MstxProfConfig {
    bool isMstxEnable {false};
    char mstxEnabledMessage[NAME_MAX_LENGTH]{'\0'}; // MAX_MSTX_INCLUDE_NAME_LENGTH + 1，包含末尾NUL。
};

struct ProfDataPathConfig {
    char kernelName[NAME_MAX_LENGTH];
    uint32_t deviceId;
    int32_t streamId; // 本次调用的运行时流号，无法获取时填 -1。
};
#pragma pack(4)
struct CollectLogStart {
    char outputPath[PATH_MAX_LENGTH];
    char kernelName[NAME_MAX_LENGTH];
};

struct ProfPacketHead {
    ProfPacketType type;
    uint32_t length;
};

struct ProcessCtrl {
// 采集后通信请求
    struct Req {
        uint8_t done; // 是否完成采集任务
        int32_t deviceId;
    };
// 采集后通信回复
    struct Rsp {
        uint8_t termination {0}; // 是否提前结束进程
    };
};
#pragma pack()
constexpr uint32_t MAX_TIMELINE_MERGE_CONFIG_COUNT = 64U;

struct TimelineMergeSelection {
    char mstxName[NAME_MAX_LENGTH]{};
    char kernelName[NAME_MAX_LENGTH]{};
};

struct MessageOfProfConfig {
    MstxProfConfig mstxProfConfig { };
    uint32_t replayCount {UINT32_INVALID};
    uint32_t dbiFlag {0};
    uint16_t profWarmUpTimes {0};
    uint16_t aicPmu[EVENT_MAX_NUM]{};
    uint16_t aivPmu[EVENT_MAX_NUM]{};
    uint16_t l2CachePmu[EVENT_MAX_NUM]{};
    uint8_t replayMode {0};
    char instrTimelinePipe[NAME_MAX_LENGTH] {};
    bool useProfileMode {false};
    bool killAdvance {false};
    bool isDeviceToSimulator {false};
    bool isSimulator {false};
    bool pmSamplingEnable{false};
    TimelineMergeSelection timelineMergeConfigs[MAX_TIMELINE_MERGE_CONFIG_COUNT]{};
};

#endif // __PROTOCOL_H__
