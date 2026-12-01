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

#include <gtest/gtest.h>

#include "runtime/inject_helpers/UbufLayout.h"
#include "stub/FakeElf.h"
#include "utils/Protocol.h"

using namespace Sanitizer;

namespace {
constexpr uint32_t KB = 1024U;

UbufLayout Parse(const Buffer &elf, const std::string &kernelName, bool isSimt = true)
{
    return ParseUbufLayout(elf.data(), elf.size(), kernelName, isSimt);
}

// TLV: 无关的 type 1 + type 7 (localMemorySize, 4 字节)
std::vector<char> MakeMetaUbSize(uint32_t ubSize)
{
    return {0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x07, 0x00, 0x04, 0x00,
            static_cast<char>(ubSize & 0xFFU), static_cast<char>((ubSize >> 8) & 0xFFU),
            static_cast<char>((ubSize >> 16) & 0xFFU), static_cast<char>((ubSize >> 24) & 0xFFU)};
}

// TLV: type 7 (localMemorySize) + type 12 (AIV 类型标记)
std::vector<char> MakeMeta(uint32_t ubSize, uint32_t aivType)
{
    std::vector<char> meta = MakeMetaUbSize(ubSize);
    const std::vector<char> flag{0x0C, 0x00, 0x04, 0x00, static_cast<char>(aivType & 0xFFU),
        static_cast<char>((aivType >> 8) & 0xFFU), static_cast<char>((aivType >> 16) & 0xFFU),
        static_cast<char>((aivType >> 24) & 0xFFU)};
    meta.insert(meta.end(), flag.cbegin(), flag.cend());
    return meta;
}

UbufLayout MakeSimtLayout(uint64_t metaUbSize)
{
    UbufLayout layout;
    layout.valid = true;
    layout.hasMetaUbSize = true;
    layout.metaUbSize = metaUbSize;
    layout.hasAivTypeFlag = true;
    layout.aivTypeFlag = 3U;
    return layout;
}
} // namespace

TEST(CalcUbBound, calc_bound)
{
    // 边界 = min(max(static + dynamic, 128KB), 224KB)
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(1024U), 2048U, true, true), UB_DC_MAX_SIZE);
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(UB_DC_MAX_SIZE - 1024U), 1024U, true, true),
              UB_DC_MAX_SIZE);
    // 超过 128KB 时按实际占用右移；超过容量时回退 224KB
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(UB_DC_MAX_SIZE + 4096U), 0U, true, true),
              UB_DC_MAX_SIZE + 4096U);
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(0x38000U), 40U * KB, true, true), UB_PHYSICAL_BOUND);
}

TEST(ParseUbufLayout, parse_meta_per_kernel)
{
    // 静态 UB 只取 .ascend.meta.<kernel> 的 type 7，按 kernel 独立
    Buffer elf = CreateElfWithSections({
        {".ascend.meta.k1", 0, 16, MakeMetaUbSize(0x29100)},
        {".ascend.meta.k2", 0, 16, MakeMetaUbSize(0x2000)},
    });
    UbufLayout k1 = Parse(elf, "k1");
    ASSERT_TRUE(k1.valid);
    EXPECT_TRUE(k1.hasMetaUbSize);
    EXPECT_EQ(k1.metaUbSize, 0x29100U);
    EXPECT_STREQ(k1.reason, "meta-ub-size");
    EXPECT_EQ(Parse(elf, "k2").metaUbSize, 0x2000U);

    // 同名 meta 段按段表顺序拼接，前段没有 type 7 时继续找后段
    const std::vector<char> noUbSize{0x01, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00};
    Buffer duplicate = CreateElfWithSections({
        {".ascend.meta.k1", 0, 8, noUbSize}, {".ascend.meta.k1", 0, 16, MakeMetaUbSize(0x3000)}});
    EXPECT_EQ(Parse(duplicate, "k1").metaUbSize, 0x3000U);

    // meta 段名必须精确匹配 kernel 名：同前缀的其它 kernel（k1 vs k10）不算命中
    Buffer prefixOnly = CreateElfWithSections({{".ascend.meta.k10", 0, 16, MakeMetaUbSize(0x3000)}});
    UbufLayout mismatch = Parse(prefixOnly, "k1");
    EXPECT_FALSE(mismatch.valid);
    EXPECT_FALSE(mismatch.hasMetaUbSize);
    EXPECT_STREQ(mismatch.reason, "meta-ub-size-missing");
}

TEST(ParseUbufLayout, missing_or_invalid_meta_is_unknown)
{
    // 没有 meta：静态 UB 未知，不退回 .ubuf 段跨度
    UbufLayout missing = Parse(CreateElfWithSections({{".ubuf.k1", 0x1000, 0x800}}), "k1");
    EXPECT_FALSE(missing.valid);
    EXPECT_FALSE(missing.hasMetaUbSize);
    EXPECT_STREQ(missing.reason, "meta-ub-size-missing");

    // meta 数值超过 UB 物理上限：不可信，同样按未知处理
    Buffer tooLarge = CreateElfWithSections({{".ascend.meta.k1", 0, 16, MakeMetaUbSize(UB_PHYSICAL_BOUND + 1U)}});
    UbufLayout invalid = Parse(tooLarge, "k1");
    EXPECT_FALSE(invalid.valid);
    EXPECT_FALSE(invalid.hasMetaUbSize);
    EXPECT_STREQ(invalid.reason, "meta-ub-size-exceeds-ub-total");
}

TEST(ParseUbufLayout, invalid_inputs)
{
    EXPECT_STREQ(Parse(Buffer{}, "k1").reason, "empty-binary");
    EXPECT_STREQ(Parse(Buffer(64, 'x'), "k1").reason, "scan-section-headers-failed");
    EXPECT_STREQ(Parse(CreateElfWithSections({{".ascend.meta.k1", 0, 16, MakeMetaUbSize(0x2000)}}), "k1", false).reason,
                 "not-simt-kernel");
}

TEST(ParseUbufLayout, parse_aiv_type_flag)
{
    for (uint32_t aivType : {1U, 2U, 3U, 4U}) {
        Buffer elf = CreateElfWithSections({{".ascend.meta.k1", 0, 0, MakeMeta(0x29100U, aivType)}});
        UbufLayout layout = Parse(elf, "k1");
        ASSERT_TRUE(layout.hasAivTypeFlag);
        EXPECT_EQ(layout.aivTypeFlag, aivType);
        // 只有 3/4 表示含 SIMT
        EXPECT_EQ(layout.IsSimtKernel(), aivType >= 3U);
    }

    // 只有 type 7、没有 type 12：字段缺失，按非 SIMT 处理
    Buffer noFlag = CreateElfWithSections({{".ascend.meta.k1", 0, 16, MakeMetaUbSize(0x29100U)}});
    UbufLayout missing = Parse(noFlag, "k1");
    EXPECT_FALSE(missing.hasAivTypeFlag);
    EXPECT_FALSE(missing.IsSimtKernel());
}

TEST(CalcUbBound, non_simt_kernel_returns_none)
{
    // 同时含 SIMD 与 SIMT kernel 的模块里，纯 SIMD kernel 按芯片 UB 范围处理（0 = 不收窄）
    for (uint32_t aivType : {1U, 2U}) {
        UbufLayout layout = MakeSimtLayout(0x29100U);
        layout.aivTypeFlag = aivType;
        EXPECT_EQ(CalcUbBound(layout, 0U, true, true), UB_BOUND_NONE);
    }

    // 标记缺失、模块级扫描失败时同样不收窄
    UbufLayout missing = MakeSimtLayout(0x29100U);
    missing.hasAivTypeFlag = false;
    EXPECT_EQ(CalcUbBound(missing, 0U, true, true), UB_BOUND_NONE);
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(0x29100U), 0U, false, true), UB_BOUND_NONE);

    // 3/4 均按 SIMT 收窄
    for (uint32_t aivType : {3U, 4U}) {
        UbufLayout layout = MakeSimtLayout(0x29100U);
        layout.aivTypeFlag = aivType;
        EXPECT_EQ(CalcUbBound(layout, 0U, true, true), 0x29100U);
    }
}

TEST(CalcUbBound, uses_meta_and_aligned_dynamic)
{
    UbufLayout layout = MakeSimtLayout(0x29100U);   // 160000 静态 + 8192 编译器自留
    EXPECT_EQ(CalcUbBound(layout, 0U, true, true), 0x29100U);
    EXPECT_EQ(CalcUbBound(layout, 40U * KB, true, true), 0x29100U + 40U * KB);

    // 仅 8KB 自留时边界为 dynamic + 8KB（受 128KB 下限约束）
    UbufLayout reserved = MakeSimtLayout(0x2000U);
    EXPECT_EQ(CalcUbBound(reserved, 216U * KB, true, true), 216U * KB + 8U * KB);

    // 动态区按 128B 向上对齐：129B 对齐到 256B
    UbufLayout near = MakeSimtLayout(UB_DC_MAX_SIZE - 128U);
    EXPECT_EQ(CalcUbBound(near, 129U, true, true), UB_DC_MAX_SIZE + 128U);
}

TEST(CalcUbBound, invalid_and_unknown_fall_back)
{
    // 布局不可用（如 meta 缺失）时回退物理上限
    UbufLayout invalid = MakeSimtLayout(0);
    invalid.valid = false;
    invalid.reason = "meta-ub-size-missing";
    EXPECT_EQ(CalcUbBound(invalid, 216U * KB, true, true), UB_PHYSICAL_BOUND);

    // 动态 UB 未知时不能按 0 计算
    EXPECT_EQ(CalcUbBound(MakeSimtLayout(0x2000U), 0U, true, false), UB_PHYSICAL_BOUND);
}
