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
#include "HijackedFunc.h"
#include "runtime/inject_helpers/GmPhysicalRegistry.h"
#include "runtime/inject_helpers/GmAllocHook.h"

HijackedFuncOfAclrtFreePhysicalImpl::HijackedFuncOfAclrtFreePhysicalImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtFreePhysicalImpl") {}

void HijackedFuncOfAclrtFreePhysicalImpl::Pre(void *devPtr)
{
    this->handle_ = devPtr;
}

aclError HijackedFuncOfAclrtFreePhysicalImpl::Post(aclError ret)
{
    if (GmAllocHook::ShouldTrackGmAlloc() && ret == ACL_SUCCESS) {
        const uint64_t handle = reinterpret_cast<uint64_t>(handle_);
        GmPhysicalRegistry::Instance().Release(handle);
        GmAllocHook::RecordBackendEvent("PHYSICAL_RELEASE", handle, 0, 0, 0, -1, -1, "aclrtFreePhysicalImpl");
    }
    return ret;
}
