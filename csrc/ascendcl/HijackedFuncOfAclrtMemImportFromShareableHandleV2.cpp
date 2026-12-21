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

// 该文件主要实现注入函数的功能，其配合被劫持函数的别名，实现新的劫持函数功能

#include "ascendcl/HijackedFunc.h"
#include "runtime/inject_helpers/GmAllocHook.h"
#include "runtime/inject_helpers/GmPhysicalRegistry.h"
#include "runtime/inject_helpers/GmMemHandleView.h"

HijackedFuncOfAclrtMemImportFromShareableHandleV2::HijackedFuncOfAclrtMemImportFromShareableHandleV2()
    : HijackedFuncType("ascendcl", "aclrtMemImportFromShareableHandleV2") {}

void HijackedFuncOfAclrtMemImportFromShareableHandleV2::Pre(void* shareableHandle,
    aclrtMemSharedHandleType shareType, uint64_t flags, aclrtDrvMemHandle* handle)
{
    this->handle_ = handle;
    (void)shareableHandle;
    (void)shareType;
    (void)flags;
}

aclError HijackedFuncOfAclrtMemImportFromShareableHandleV2::Post(aclError ret)
{
    if (GmAllocHook::ShouldTrackGmAlloc() && ret == ACL_SUCCESS && handle_ != nullptr && *handle_ != nullptr) {
        const uint64_t object = reinterpret_cast<uint64_t>(*handle_);
        const int32_t owner = GmDeviceQuery::OwnerDeviceId(*handle_);
        GmPhysicalRegistry::Instance().Create(object, 0, owner);
        GmAllocHook::RecordBackendEvent("PHYSICAL_IMPORT", object, 0, 0, 0, -1, -1,
            "aclrtMemImportFromShareableHandleV2");
    }
    return ret;
}
