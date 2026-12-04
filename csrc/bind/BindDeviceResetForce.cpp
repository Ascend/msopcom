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

#include "acl_rt_impl/HijackedFunc.h"
#include "core/HijackedLayerManager.h"
#include "runtime/HijackedFunc.h"

// 复用普通重置的前后处理，仅切换为强制重置的原始符号。
extern "C" rtError_t rtDeviceResetForce(int32_t deviceId)
{
    HijackedFuncOfDeviceReset instance(true);
    if (HijackedLayerManager::Instance().ParentInCallStack(__func__)) {
        return instance.OriginCall(deviceId);
    }
    return instance.Call(deviceId);
}

aclError aclrtResetDeviceForceImpl(int32_t deviceId)
{
    // ACL 内部调用 RT 强制重置时，只由 ACL 层执行一次清理和上报。
    LayerGuard guard(HijackedLayerManager::Instance(), __func__);
    HijackedFuncOfAclrtResetDeviceImpl instance(true);
    return instance.Call(deviceId);
}
