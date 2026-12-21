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
#include "runtime/inject_helpers/GmAllocHook.h"
#include "runtime/inject_helpers/GmPhysicalRegistry.h"

HijackedFuncOfAclrtMallocPhysicalImpl::HijackedFuncOfAclrtMallocPhysicalImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtMallocPhysicalImpl"), devPtr_{nullptr}, size_{0} {}

void HijackedFuncOfAclrtMallocPhysicalImpl::Pre(void **devPtr, size_t size, const GmAclPhysicalMemProp *prop, uint64_t flags)
{
    this->devPtr_ = devPtr;
    this->size_ = size;
    this->physicalOwner_ = prop != nullptr && prop->location.type == ACL_MEM_LOCATION_TYPE_DEVICE && prop->location.id <= INT32_MAX ?
        static_cast<int32_t>(prop->location.id) : -1;
    (void)flags;
}

aclError HijackedFuncOfAclrtMallocPhysicalImpl::Post(aclError ret)
{
    if (GmAllocHook::ShouldTrackGmAlloc() && ret == ACL_SUCCESS && devPtr_ != nullptr && *devPtr_ != nullptr) {
        const uint64_t handle = reinterpret_cast<uint64_t>(*devPtr_);
        GmPhysicalRegistry::Instance().Create(handle, size_, physicalOwner_);
        GmAllocHook::RecordBackendEvent("PHYSICAL_CREATE", handle, 0, size_, 0, -1, -1, "aclrtMallocPhysicalImpl");
    }
    return ret;
}
