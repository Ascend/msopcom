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

// 该文件主要实现注入函数的功能，其配合被劫持函数的别名，实现新的劫持函数功能

#include "HijackedFunc.h"
#include "runtime/inject_helpers/MemoryDataCollect.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "runtime/inject_helpers/GmAllocHook.h"
#include "runtime/inject_helpers/GmPhysicalRegistry.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/GmMemHandleView.h"

HijackedFuncOfAclrtMapMemImpl::HijackedFuncOfAclrtMapMemImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtMapMemImpl") {}

void HijackedFuncOfAclrtMapMemImpl::Pre(void *virPtr, size_t size, size_t offset,
                                        aclrtDrvMemHandle handle, uint64_t flags)
{
    this->virPtr_ = virPtr;
    this->size_ = size;
    this->handle_ = handle;
    this->offset_ = offset;
}

aclError HijackedFuncOfAclrtMapMemImpl::Post(aclError ret)
{
    if (ret == ACL_SUCCESS) {
        RecordMemoryMapping(virPtr_, size_, MemInfoSrc::ACL);
        if (handle_ != nullptr && GmAllocHook::ShouldTrackGmAlloc()) {
            const uint64_t object = reinterpret_cast<uint64_t>(handle_);
            int32_t owner = GmPhysicalRegistry::Instance().Resolve(object, offset_, size_);
            int32_t mappingDeviceId = GmDeviceQuery::MappingDeviceId(virPtr_, handle_);
            if (owner < 0) owner = GmDeviceQuery::OwnerDeviceId(handle_);
            if (mappingDeviceId < 0) mappingDeviceId = DeviceContext::GetRunningLogicDeviceId();
            GmAllocHook::RecordBackendEvent("MALLOC_MAP", object, reinterpret_cast<uint64_t>(virPtr_), size_, offset_,
                                            -1, -1, "aclrtMapMemImpl");
            GmAllocHook::RecordMapEvent("MAP_OBJECT", object, reinterpret_cast<uint64_t>(virPtr_), size_, offset_,
                                        owner, mappingDeviceId, "aclrtMapMemImpl");
        }
    }
    return ret;
}
