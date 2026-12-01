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

#include "UbufLayout.h"

#include <elf.h>

#include <atomic>
#include <map>

#include "RegisterContext.h"
#include "utils/ElfLoader.h"
#include "utils/InjectLogger.h"
#include "utils/Numeric.h"

namespace Sanitizer {
namespace {

constexpr uint32_t UB_DYNAMIC_ALIGN_SIZE = 128U;
constexpr uint16_t META_TYPE_LOCAL_MEMORY_SIZE = 7U;    // type 7: 编译器登记的本地内存占用
constexpr uint16_t META_TYPE_AIV_TYPE_FLAG = 12U;       // type 12: kernel 的 AIV 类型标记
constexpr uint32_t META_TLV_HEADER_SIZE = 4U;

struct MetaFields {
    bool hasUbSize{false};
    uint64_t ubSize{0};
    bool hasAivTypeFlag{false};
    uint32_t aivTypeFlag{0};
};

void WarnOnce(const std::string &message)
{
    static std::atomic<bool> warned{false};
    bool expected = false;
    if (warned.compare_exchange_strong(expected, true)) {
        WARN_LOG("%s", message.c_str());
    }
}

bool ParseMetaFields(const std::vector<uint8_t> &data, MetaFields &fields)
{
    std::size_t index = 0;
    while (index + META_TLV_HEADER_SIZE <= data.size()) {
        const uint8_t *head = data.data() + index;
        const uint16_t type = static_cast<uint16_t>(head[0] | (head[1] << 8));
        const uint16_t length = static_cast<uint16_t>(head[2] | (head[3] << 8));
        index += META_TLV_HEADER_SIZE;
        if (index + length > data.size()) {
            return false;
        }
        if (length >= sizeof(uint32_t)) {
            const uint8_t *payload = data.data() + index;
            const uint32_t value = static_cast<uint32_t>(payload[0]) | (static_cast<uint32_t>(payload[1]) << 8) |
                (static_cast<uint32_t>(payload[2]) << 16) | (static_cast<uint32_t>(payload[3]) << 24);
            if (type == META_TYPE_LOCAL_MEMORY_SIZE) {
                fields.hasUbSize = true;
                fields.ubSize = value;
            } else if (type == META_TYPE_AIV_TYPE_FLAG) {
                fields.hasAivTypeFlag = true;
                fields.aivTypeFlag = value;
            }
        }
        index += length;
    }
    return true;
}

void FillMetaFields(const char *data, uint64_t size, const std::map<std::string, Elf64_Shdr> &headers,
                    const std::multimap<std::string, Elf64_Shdr> &allSections, const std::string &kernelName,
                    UbufLayout &layout)
{
    std::vector<uint8_t> metaData;
    MetaFields fields;
    if (GetMetaSection(data, size, headers, allSections, kernelName, metaData) == 0U ||
        !ParseMetaFields(metaData, fields)) {
        return;
    }
    // type 12 是 kernel 级 SIMT 标记，不依赖 type 7 是否可用
    layout.hasAivTypeFlag = fields.hasAivTypeFlag;
    layout.aivTypeFlag = fields.aivTypeFlag;
    if (!fields.hasUbSize) {
        return;
    }
    if (fields.ubSize > UB_PHYSICAL_BOUND) {
        layout.reason = "meta-ub-size-exceeds-ub-total";    // 数值不可信，按未知处理
        return;
    }
    layout.hasMetaUbSize = true;
    layout.metaUbSize = fields.ubSize;
}

/// Data Cache 起点 = min(max(static + dynamic, 128KB), 224KB)；调用方已保证不超物理上限
uint32_t CalcBound(uint32_t staticSize, uint32_t dynamicSize)
{
    const uint64_t used = static_cast<uint64_t>(staticSize) + static_cast<uint64_t>(dynamicSize);
    return used > UB_DC_MAX_SIZE ? static_cast<uint32_t>(used) : UB_DC_MAX_SIZE;
}

} // namespace

UbufLayout ParseUbufLayout(const char *data, uint64_t size, const std::string &kernelName, bool isSimt)
{
    // 入参为 runtime 注册的设备 ELF，按该 ELF 的段表解析。
    UbufLayout layout;
    if (!isSimt) {
        layout.reason = "not-simt-kernel";
        return layout;
    }
    if (data == nullptr || size == 0U) {
        layout.reason = "empty-binary";
        return layout;
    }

    std::map<std::string, Elf64_Shdr> headers;
    std::multimap<std::string, Elf64_Shdr> allSections;
    if (!ElfLoader::ScanSectionHeaders(data, size, headers, &allSections)) {
        layout.reason = "scan-section-headers-failed";
        return layout;
    }

    // 静态 UB 取编译器在 meta 中登记的占用（含 8KB 自留）；缺失或数值不可信时按未知处理，
    // 由 CalcUbBound 回退物理上限。
    FillMetaFields(data, size, headers, allSections, kernelName, layout);
    if (!layout.hasMetaUbSize) {
        if (layout.reason[0] == '\0') {
            layout.reason = "meta-ub-size-missing";
        }
        return layout;
    }
    layout.valid = true;
    layout.reason = "meta-ub-size";
    return layout;
}

uint32_t CalcUbBound(const UbufLayout &layout, uint32_t dynamicUbSize, bool isSimt, bool dynamicSizeKnown)
{
    if (!isSimt) {
        return UB_BOUND_NONE;
    }
    // 模块可能同时包含 SIMD 与 SIMT kernel，按编译器为当前 kernel 标注的 AIV 类型
    // 决定是否收窄；标记缺失时按非 SIMT 处理。
    if (!layout.IsSimtKernel()) {
        return UB_BOUND_NONE;
    }
    if (!layout.valid) {
        WarnOnce(std::string("UB layout unavailable(") + layout.reason + "), fallback to physical UB bound");
        return UB_PHYSICAL_BOUND;
    }
    if (!dynamicSizeKnown) {   // 缺少动态 UB 时算出的边界偏小，会误报
        WarnOnce("dynamic UB size is unknown, fallback to physical UB bound");
        return UB_PHYSICAL_BOUND;
    }
    const uint32_t dynamicSize = CeilByAlignSize<UB_DYNAMIC_ALIGN_SIZE>(dynamicUbSize);
    // meta 按 kernel 独立且含编译器自留
    const uint64_t staticSize = layout.metaUbSize;
    if (staticSize + static_cast<uint64_t>(dynamicSize) > UB_PHYSICAL_BOUND) {
        WarnOnce("UB layout exceeds physical capacity, fallback to physical UB bound");
        return UB_PHYSICAL_BOUND;
    }
    return CalcBound(static_cast<uint32_t>(staticSize), dynamicSize);
}

} // namespace Sanitizer
