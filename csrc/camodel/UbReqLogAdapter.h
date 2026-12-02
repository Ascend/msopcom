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
#ifndef MSOPPROF_UB_REQ_LOG_ADAPTER_H
#define MSOPPROF_UB_REQ_LOG_ADAPTER_H
#include <algorithm>
#include <cstring>
#include "include/thirdparty/dvc_log_api.h"
#include "include/opprof/CamodelLogProtocol.h"

namespace Common {
// Profiling session hooks for UB callback delivery.
void ResetUbLogLoss();
bool ReportUbLogLoss(bool inputComplete = true);

template <size_t N> inline bool CopyUbString(const char *source, char (&target)[N])
{
    if (source == nullptr) {
        return false;
    }
    const auto size = strnlen(source, N);
    if (size >= N) {
        // Preserve identity and classification: a truncated name/type must not become a valid event.
        return false;
    }
    std::copy_n(source, size + 1, target);
    return true;
}

// Own all callback data before the simulator is allowed to reclaim its pointers.
inline bool ConvertUbReqLog(uint64_t time, const DvcUbReqLogEntry_t *source, DvcUbReqLog &target)
{
    target = {};
    target.version = 1;
    target.time = time;
    if (source == nullptr || source->op == nullptr || GetDvcSubCoreName(source->sub_core_id) == nullptr) {
        return false;
    }
    target.coreId = source->core_id;
    target.subCoreId = source->sub_core_id;
    if (std::strcmp(source->op, "req") == 0) {
        target.kind = UbReqLogKind::REQUEST;
        target.reqId = source->data.req.req_id;
        target.instrId = source->data.req.instr_id;
        target.pc = source->data.req.pc;
        target.masterId = source->data.req.master_id;
        return source->data.req.instr_name != nullptr && source->data.req.instr_name[0] != '\0' &&
            CopyUbString(source->data.req.instr_name, target.instrName) &&
            CopyUbString(source->data.req.master, target.description);
    }
    if (std::strcmp(source->op, "grant") == 0) {
        target.kind = UbReqLogKind::GRANT;
        target.reqId = source->data.grant.req_id;
        target.grantSize = source->data.grant.grant_size;
        target.uopSize = source->data.grant.uop_size;
        target.uopCount = source->data.grant.uop_cnt;
        return CopyUbString(source->data.grant.grt_type, target.description);
    }
    if (std::strcmp(source->op, "vp_recv") == 0) {
        target.kind = UbReqLogKind::BANK;
        target.reqId = source->data.bank.req_id;
        target.addr = source->data.bank.addr;
        target.bank = source->data.bank.bank;
        target.bg = source->data.bank.bg;
        return true;
    }
    if (std::strcmp(source->op, "cflt") == 0) {
        target.kind = UbReqLogKind::CONFLICT;
        target.reqId = source->data.cflt.req_id;
        return CopyUbString(source->data.cflt.cflt_type, target.description);
    }
    if (std::strcmp(source->op, "done") == 0) {
        // The SDK defines no done payload; do not interpret another union member.
        target.kind = UbReqLogKind::DONE;
        return true;
    }
    return false;
}
}
#endif
