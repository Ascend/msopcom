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

#ifndef __LAUNCH_RECORD_PARAMS_H__
#define __LAUNCH_RECORD_PARAMS_H__

#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "utils/Protocol.h"

struct LaunchRecordParams {
    LaunchRecordParams() = default;
    LaunchRecordParams(uint32_t size, uint32_t paramNum, uint32_t dynamicUbSize, int32_t device, uint64_t launch,
        std::string name, KernelType type = KernelType::INVALID)
        : argsSize(size), kernelParamNum(paramNum), simtUbDynamicSize(dynamicUbSize), deviceId(device),
          launchId(launch), kernelName(std::move(name)), kernelType(type) {}

    uint32_t argsSize{};
    uint32_t kernelParamNum{};
    uint32_t simtUbDynamicSize{};
    int32_t deviceId{};
    uint64_t launchId{};
    std::string kernelName;
    KernelType kernelType{KernelType::INVALID};
};

#endif // __LAUNCH_RECORD_PARAMS_H__
