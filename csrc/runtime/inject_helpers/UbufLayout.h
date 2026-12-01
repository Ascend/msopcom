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

#ifndef __UBUF_LAYOUT_H__
#define __UBUF_LAYOUT_H__

#include <cstdint>
#include <string>

#include "utils/Protocol.h"

namespace Sanitizer {

/// kernel binary 中 UB 静态布局的解析结果
struct UbufLayout {
    bool valid{false};              // 解析成功且可信
    bool hasMetaUbSize{false};      // meta type 7 是否可用
    uint64_t metaUbSize{0};         // 静态 UB + 编译器自留
    bool hasAivTypeFlag{false};     // meta type 12 是否可用
    uint32_t aivTypeFlag{0};        // AIV 类型：3=SIMT VF，4=SIMD+SIMT 混合 VF
    const char *reason{""};         // 解析结果/降级原因（字面量，不参与判定）

    static constexpr uint32_t AIV_TYPE_SIMT_VF_ONLY = 3U;       // 仅含 SIMT VF
    static constexpr uint32_t AIV_TYPE_SIMD_SIMT_MIX_VF = 4U;   // SIMD VF 与 SIMT VF 混合

    /// 编译器按 kernel 标注的 SIMT 类型；字段缺失按非 SIMT 处理
    bool IsSimtKernel() const
    {
        return hasAivTypeFlag && (aivTypeFlag == AIV_TYPE_SIMT_VF_ONLY || aivTypeFlag == AIV_TYPE_SIMD_SIMT_MIX_VF);
    }
};

/// 解析单个 kernel 的静态 UB 布局
/// isSimt 表示模块内存在 SIMT 符号，仅用于决定是否解析；kernel 级判定见 UbufLayout::IsSimtKernel
UbufLayout ParseUbufLayout(const char *data, uint64_t size, const std::string &kernelName, bool isSimt);

/// SIMT 门控 + 布局校验 + 边界计算（唯一决策点）
/// 返回 0 表示不收窄（沿用芯片 UB 容量）；否则返回 [128KB, 224KB] 的检测边界
uint32_t CalcUbBound(const UbufLayout &layout, uint32_t dynamicUbSize, bool isSimt, bool dynamicSizeKnown);

} // namespace Sanitizer

#endif // __UBUF_LAYOUT_H__
