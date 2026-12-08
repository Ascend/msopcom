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

#include "runtime/inject_helpers/ArgsArrayContext.h"
#include <gtest/gtest.h>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <numeric>
#include <vector>

#include "mockcpp/mockcpp.hpp"
#include "runtime/inject_helpers/ArgsRawContext.h"
#include "runtime/inject_helpers/ArgsManager.h"
#include "acl_rt_impl/AscendclImplOrigin.h"

using namespace std;

class ArgsRawContextTest : public testing::Test {
public:
    void SetUp() override {}

    void TearDown() override {
        GlobalMockObject::verify();
        ArgsManager::Instance().Clear();
    }
};

/**
 * | 用例集 | ArgsRawContextTest
 * |测试函数| ArgsRawContext::ArgsRawContext(void*, uint32_t, const std::vector<aclrtPlaceHolderInfo>&)
 * | 用例名 | host_args_buffer_reused_after_construction_expect_snapshot_stable
 * |用例描述| 图模式(sink)下调用方 hostArgs 缓冲被复用后，构造时深拷贝的快照仍稳定可读
 */
TEST_F(ArgsRawContextTest, host_args_buffer_reused_after_construction_expect_snapshot_stable) {
    // 模拟图框架的 hostArgs：调用时填充参数，launch 返回后被下一算子复用/覆盖
    constexpr size_t ARGS_SIZE = 32;
    std::vector<uint8_t> hostArgs(ARGS_SIZE);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = static_cast<uint8_t>(i);
    }
    std::vector<aclrtPlaceHolderInfo> placeHolders{{8, 16}};

    ArgsRawContext ctx(hostArgs.data(), ARGS_SIZE, placeHolders);

    // 构造时应深拷贝一份快照，args_ 不应再指向调用方缓冲
    ASSERT_EQ(ctx.GetArgsSize(), ARGS_SIZE);
    ASSERT_NE(ctx.GetArgs(), hostArgs.data());
    ASSERT_EQ(ctx.GetPlaceholderInfo().size(), placeHolders.size());
    ASSERT_EQ(ctx.GetPlaceholderInfo()[0].addrOffset, placeHolders[0].addrOffset);
    ASSERT_EQ(ctx.GetPlaceholderInfo()[0].dataOffset, placeHolders[0].dataOffset);

    // 模拟异步 dump 回调执行前，调用方缓冲已被覆盖
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = 0xFF;
    }

    // dump 阶段读取 args_ 仍应读到 launch 时的稳定入参
    const auto *snapshot = static_cast<const uint8_t *>(ctx.GetArgs());
    ASSERT_NE(snapshot, nullptr);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        ASSERT_EQ(snapshot[i], static_cast<uint8_t>(i));
    }
}

/**
 * | 用例集 | ArgsRawContextTest
 * |测试函数| ArgsRawContext::GetTilingData()
 * | 用例名 | get_tiling_data_read_snapshot_after_buffer_reused
 * |用例描述| hostArgs 缓冲复用后，dump 链路 GetTilingData() 仍从快照读到正确的 tilingData
 */
TEST_F(ArgsRawContextTest, get_tiling_data_read_snapshot_after_buffer_reused) {
    constexpr size_t ARGS_SIZE = 32;
    constexpr size_t TILING_SIZE = 8;
    std::vector<uint8_t> hostArgs(ARGS_SIZE);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = static_cast<uint8_t>(i);
    }
    // 最后一个 placeholder 的 dataOffset 处为 tilingData
    std::vector<aclrtPlaceHolderInfo> placeHolders{{16, 0}};

    ArgsRawContext ctx(hostArgs.data(), ARGS_SIZE, placeHolders);

    // 模拟调用方缓冲被复用覆盖
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = 0xFF;
    }

    std::vector<uint8_t> tilingData;
    tilingData.resize(TILING_SIZE);
    ASSERT_TRUE(ctx.GetTilingData(tilingData));
    for (size_t i = 0; i < TILING_SIZE; ++i) {
        ASSERT_EQ(tilingData[i], static_cast<uint8_t>(i));
    }
}

/**
 * | 用例集 | ArgsRawContextTest
 * |测试函数| ArgsRawContext::Clone()
 * | 用例名 | clone_keeps_snapshot_after_buffer_reused
 * |用例描述| 克隆后的上下文在 hostArgs 缓冲复用后仍能读到稳定入参快照
 */
TEST_F(ArgsRawContextTest, clone_keeps_snapshot_after_buffer_reused) {
    constexpr size_t ARGS_SIZE = 32;
    std::vector<uint8_t> hostArgs(ARGS_SIZE);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = static_cast<uint8_t>(i);
    }
    std::vector<aclrtPlaceHolderInfo> placeHolders{{8, 16}};

    ArgsRawContext ctx(hostArgs.data(), ARGS_SIZE, placeHolders);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        hostArgs[i] = 0xFF;
    }

    auto cloned = ctx.Clone();
    ASSERT_NE(cloned, nullptr);
    auto clonedRaw = std::static_pointer_cast<ArgsRawContext>(cloned);
    const auto *snapshot = static_cast<const uint8_t *>(clonedRaw->GetArgs());
    ASSERT_NE(snapshot, nullptr);
    for (size_t i = 0; i < ARGS_SIZE; ++i) {
        ASSERT_EQ(snapshot[i], static_cast<uint8_t>(i));
    }
}

namespace {
aclError CopyHostArgs(void *dst, size_t destMax, const void *src, size_t count, aclrtMemcpyKind kind) {
    if ((kind != ACL_MEMCPY_HOST_TO_HOST && kind != ACL_MEMCPY_DEVICE_TO_HOST &&
         kind != ACL_MEMCPY_HOST_TO_DEVICE) || destMax < count) {
        return ACL_ERROR_INTERNAL_ERROR;
    }
    std::memcpy(dst, src, count);
    return ACL_SUCCESS;
}

aclError MallocHostArgs(void **ptr, size_t size) {
    *ptr = std::malloc(size);
    return *ptr == nullptr ? ACL_ERROR_BAD_ALLOC : ACL_SUCCESS;
}

aclError MallocDeviceArgs(void **ptr, size_t size, aclrtMemMallocPolicy) {
    return MallocHostArgs(ptr, size);
}

aclError FreeArgsBuffer(void *ptr) {
    std::free(ptr);
    return ACL_SUCCESS;
}
}

TEST_F(ArgsRawContextTest, expanding_snapshot_keeps_tiling_data_and_updates_placeholder_offset) {
    std::vector<uint8_t> hostArgs(32);
    std::iota(hostArgs.begin(), hostArgs.end(), uint8_t{0});
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{8, 16}});
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    uint64_t memInfo = 0x1122334455667788ULL;
    uint32_t offset = 0;
    ASSERT_TRUE(ctx.ExpandArgs(&memInfo, sizeof(memInfo), offset));
    EXPECT_EQ(offset, 16U);
    EXPECT_EQ(ctx.GetLastParamOffset(), 16U);
    EXPECT_EQ(ctx.GetArgsSize(), hostArgs.size() + sizeof(memInfo));
    EXPECT_EQ(ctx.GetPlaceholderInfo().at(0).dataOffset, 24U);
    const auto *expanded = static_cast<const uint8_t *>(ctx.GetArgs());
    ASSERT_NE(expanded, nullptr);
    EXPECT_EQ(std::memcmp(expanded + offset, &memInfo, sizeof(memInfo)), 0);
    std::vector<uint8_t> tilingData(2);
    ASSERT_TRUE(ctx.GetTilingData(tilingData));
    EXPECT_EQ(tilingData, (std::vector<uint8_t>{16, 17}));
}

TEST_F(ArgsRawContextTest, expanding_at_declared_slot_only_shifts_data_after_insert_offset) {
    // 声明参数区 72 字节被内嵌数据挤占：数据从 64 开始，末尾槽位并未真正预留
    std::vector<uint8_t> hostArgs(80);
    std::iota(hostArgs.begin(), hostArgs.end(), uint8_t{0});
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{0, 64}});
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    uint64_t memInfo = 0xAABBCCDDEEFF0011ULL;
    uint32_t offset = 0;
    ASSERT_TRUE(ctx.ExpandArgsAt(&memInfo, sizeof(memInfo), 64, offset));
    EXPECT_EQ(offset, 64U);
    EXPECT_EQ(ctx.GetArgsSize(), hostArgs.size() + sizeof(memInfo));
    EXPECT_EQ(ctx.GetPlaceholderInfo().at(0).dataOffset, 72U);
    const auto *expanded = static_cast<const uint8_t *>(ctx.GetArgs());
    ASSERT_NE(expanded, nullptr);
    EXPECT_EQ(std::memcmp(expanded, hostArgs.data(), 64), 0);
    EXPECT_EQ(std::memcmp(expanded + offset, &memInfo, sizeof(memInfo)), 0);
    EXPECT_EQ(std::memcmp(expanded + 72, hostArgs.data() + 64, 16), 0);
}

TEST_F(ArgsRawContextTest, expanding_at_offset_out_of_args_size_expect_failure) {
    std::vector<uint8_t> hostArgs(64, 0);
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size());
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    uint64_t memInfo = 0x1234;
    uint32_t offset = 0;
    EXPECT_FALSE(ctx.ExpandArgsAt(&memInfo, sizeof(memInfo), 72, offset));
    EXPECT_EQ(ctx.GetArgsSize(), hostArgs.size());
}

TEST_F(ArgsRawContextTest, expanding_plain_host_args_appends_aligned_metadata) {
    std::vector<uint8_t> hostArgs{1, 2, 3, 4, 5};
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size());
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    uint64_t memInfo = 0x1234;
    uint32_t offset = 0;
    ASSERT_TRUE(ctx.ExpandArgs(&memInfo, sizeof(memInfo), offset));
    EXPECT_EQ(offset, 8U);
    EXPECT_EQ(ctx.GetArgsSize(), 16U);
    const auto *expanded = static_cast<const uint8_t *>(ctx.GetArgs());
    EXPECT_EQ(std::memcmp(expanded, hostArgs.data(), hostArgs.size()), 0);
    EXPECT_EQ(std::memcmp(expanded + offset, &memInfo, sizeof(memInfo)), 0);
}

TEST_F(ArgsRawContextTest, saving_device_args_reads_input_address_into_dump_metadata) {
    uint64_t deviceArgs[] = {0x12345678ULL};
    ArgsRawContext ctx(deviceArgs, sizeof(deviceArgs), true);
    MOCKER(aclrtMallocHostImplOrigin).stubs().will(invoke(MallocHostArgs));
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    MOCKER(aclrtFreeHostImplOrigin).stubs().will(invoke(FreeArgsBuffer));
    OpMemInfo memInfo;
    memInfo.inputParamsAddrInfos.push_back({0, 0});
    DumperContext dump;
    ASSERT_TRUE(ctx.Save(".", dump, memInfo, false));
    EXPECT_EQ(memInfo.inputParamsAddrInfos[0].addr, deviceArgs[0]);
    EXPECT_EQ(dump.inputPathList, (std::vector<std::string>{"n"}));
    EXPECT_EQ(dump.inputSizeList, (std::vector<uint64_t>{0}));
}

TEST_F(ArgsRawContextTest, expanding_device_args_copies_payload_and_metadata_back_to_device) {
    uint64_t original = 0x10203040ULL;
    uint64_t memInfo = 0x55667788ULL;
    ArgsRawContext ctx(&original, sizeof(original), true);
    MOCKER(aclrtMemcpyImplOrigin).stubs().will(invoke(CopyHostArgs));
    MOCKER(aclrtMallocImplOrigin).stubs().will(invoke(MallocDeviceArgs));
    MOCKER(aclrtFreeImplOrigin).stubs().will(invoke(FreeArgsBuffer));
    uint32_t offset = 0;
    ASSERT_TRUE(ctx.ExpandArgs(&memInfo, sizeof(memInfo), offset));
    ASSERT_NE(ctx.GetArgs(), &original);
    EXPECT_EQ(offset, sizeof(original));
    EXPECT_EQ(ctx.GetArgsSize(), sizeof(original) + sizeof(memInfo));
    uint64_t copiedOriginal = 0;
    uint64_t copiedMetadata = 0;
    std::memcpy(&copiedOriginal, ctx.GetArgs(), sizeof(copiedOriginal));
    std::memcpy(&copiedMetadata, static_cast<uint8_t *>(ctx.GetArgs()) + offset, sizeof(copiedMetadata));
    EXPECT_EQ(copiedOriginal, original);
    EXPECT_EQ(copiedMetadata, memInfo);
}

TEST(ArgsArrayContextCoverageTest, clone_appends_metadata_without_changing_original_launch_args) {
    uint64_t first = 0x1122;
    uint32_t second = 0x3344;
    void *args[] = {&first, &second};
    auto original = ArgsArrayContext::Create(args, 2, {0, 16}, {sizeof(first), sizeof(second)});
    ASSERT_NE(original, nullptr);
    ASSERT_EQ(original->GetPackedArgsSize(), 20U);
    EXPECT_EQ(original->GetUserArgsSize(), 20U);
    EXPECT_EQ(*static_cast<uint64_t *>(original->GetArgsArray()[0]), first);
    EXPECT_EQ(*static_cast<uint32_t *>(original->GetArgsArray()[1]), second);
    auto expanded = std::static_pointer_cast<ArgsArrayContext>(original->Clone());
    ASSERT_NE(expanded, nullptr);
    uint64_t memInfo = 0x5566;
    uint32_t offset = 0;
    ASSERT_TRUE(expanded->ExpandArgs(&memInfo, sizeof(memInfo), offset));
    EXPECT_EQ(offset, 24U);
    EXPECT_EQ(expanded->GetPackedArgsSize(), 32U);
    EXPECT_EQ(expanded->GetUserArgsSize(), 32U);
    EXPECT_EQ(*static_cast<uint64_t *>(expanded->GetArgsArray()[2]), memInfo);
    EXPECT_EQ(original->GetPackedArgsSize(), 20U);
    EXPECT_EQ(original->GetUserArgsSize(), 20U);
    EXPECT_EQ(original->GetArgsArray()[2], nullptr);
    EXPECT_NE(expanded->GetArgsArray()[0], original->GetArgsArray()[0]);
}

TEST(ArgsArrayContextCoverageTest, save_uses_packed_input_address_and_rejects_out_of_range_metadata) {
    uint64_t inputAddress = 0x12345678;
    void *args[] = {&inputAddress};
    auto context = ArgsArrayContext::Create(args, 1, {0}, {sizeof(inputAddress)});
    ASSERT_NE(context, nullptr);
    OpMemInfo memInfo;
    memInfo.inputParamsAddrInfos.push_back({0, 0});
    DumperContext dump;
    ASSERT_TRUE(context->Save(".", dump, memInfo, false));
    EXPECT_EQ(memInfo.inputParamsAddrInfos[0].addr, inputAddress);
    EXPECT_EQ(dump.inputPathList, (std::vector<std::string>{"n"}));
    memInfo.skipNum = 1;
    EXPECT_FALSE(context->Save(".", dump, memInfo, false));
}

TEST(ArgsArrayContextCoverageTest, invalid_layout_does_not_create_launch_context) {
    uint32_t value = 1;
    void *args[] = {&value};
    EXPECT_EQ(ArgsArrayContext::Create(nullptr, 1, {0}, {sizeof(value)}), nullptr);
    EXPECT_EQ(ArgsArrayContext::Create(args, 2, {0}, {sizeof(value)}), nullptr);
    auto shortParam = ArgsArrayContext::Create(args, 1, {0}, {sizeof(value)});
    ASSERT_NE(shortParam, nullptr);
    OpMemInfo memInfo;
    memInfo.inputParamsAddrInfos.push_back({0, 0});
    DumperContext dump;
    EXPECT_FALSE(shortParam->Save(".", dump, memInfo, false));
}

// 测试场景：元数据请求长度大于本次 hostArgs 中 tiling 的可读上界
// 测试预期：只返回参数块内的真实字节，长度不足仍进入既有 adump 校验
TEST_F(ArgsRawContextTest, oversized_tiling_request_returns_only_available_bytes)
{
    std::vector<uint8_t> hostArgs(3088);
    std::iota(hostArgs.begin(), hostArgs.end(), uint8_t{0});
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{8, 48}, {32, 80}});
    std::vector<uint8_t> tilingData(16392, 0xFF);
    ASSERT_TRUE(ctx.GetTilingData(tilingData));
    EXPECT_EQ(tilingData, (std::vector<uint8_t>(hostArgs.begin() + 80, hostArgs.end())));
}

// 测试场景：唯一 placeholder 的 addrOffset 为零，读取请求分别小于和等于剩余长度
// 测试预期：使用该条目的 dataOffset，完整复制对应的原始字节
TEST_F(ArgsRawContextTest, zero_address_offset_selects_real_placeholder)
{
    std::vector<uint8_t> hostArgs{1, 2, 3, 4, 5, 6};
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{0, 2}});
    for (size_t requested : {2U, 4U}) {
        std::vector<uint8_t> tilingData(requested);
        ASSERT_TRUE(ctx.GetTilingData(tilingData));
        EXPECT_EQ(tilingData, (std::vector<uint8_t>(hostArgs.begin() + 2, hostArgs.begin() + 2 + requested)));
    }
}

// 测试场景：placeholder 偏移等于或大于参数块长度
// 测试预期：找到 tiling 但返回空数据，不读取或落盘
TEST_F(ArgsRawContextTest, tiling_offset_outside_args_has_no_readable_data)
{
    MOCKER(&DumpInputData).stubs().will(returnValue(true));
    MOCKER(&DumpTilingData).expects(never());
    std::vector<uint8_t> hostArgs(16, 0x42);
    for (uint32_t offset : {16U, 17U, UINT32_MAX}) {
        ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{0, offset}});
        std::vector<uint8_t> tilingData(8, 0xFF);
        EXPECT_TRUE(ctx.GetTilingData(tilingData));
        EXPECT_TRUE(tilingData.empty());
        OpMemInfo memInfo;
        memInfo.tilingDataSize = 8;
        DumperContext dump;
        EXPECT_TRUE(ctx.Save(".", dump, memInfo, false));
    }
}

// 测试场景：空源指针、无 placeholder 或零长度请求
// 测试预期：返回失败，不读取数据
TEST_F(ArgsRawContextTest, missing_tiling_source_or_request_is_rejected)
{
    std::vector<uint8_t> hostArgs(16, 0x42);
    ArgsRawContext nullArgs(nullptr, 16, {{0, 8}});
    ArgsRawContext noPlaceholder(hostArgs.data(), hostArgs.size());
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{0, 8}});
    std::vector<uint8_t> tilingData(8);
    EXPECT_FALSE(nullArgs.GetTilingData(tilingData));
    EXPECT_FALSE(noPlaceholder.GetTilingData(tilingData));
    tilingData.clear();
    EXPECT_FALSE(ctx.GetTilingData(tilingData));
}

// 测试场景：raw tiling 截短后送入 adump，元数据中的动态 shape 长度仍待更新
// 测试预期：短数据被拒绝并清理动态 shape；完整数据仍可恢复真实输入长度
TEST_F(ArgsRawContextTest, truncated_tiling_clears_dynamic_metadata_and_complete_data_restores_lengths)
{
    uint64_t inputLengths[] = {128};
    constexpr uint64_t ATOMIC_INDEX = 7;
    ArgsManager::Instance().AddAdumpInfo(ATOMIC_INDEX, {inputLengths, 1});
    std::vector<uint8_t> hostArgs(24, 0);
    std::memcpy(hostArgs.data() + 16, &ATOMIC_INDEX, sizeof(ATOMIC_INDEX));
    ArgsRawContext ctx(hostArgs.data(), hostArgs.size(), {{0, 16}});
    std::vector<uint8_t> tilingData(16);
    ASSERT_TRUE(ctx.GetTilingData(tilingData));
    ASSERT_EQ(tilingData.size(), sizeof(ATOMIC_INDEX));
    OpMemInfo incomplete;
    incomplete.tilingDataSize = 16;
    incomplete.inputParamsAddrInfos.push_back({0x1000, 999});
    UpdateInputSizeWithTilingData(tilingData, incomplete);
    EXPECT_TRUE(incomplete.inputParamsAddrInfos.empty());
    EXPECT_EQ(incomplete.tilingDataSize, 0U);

    OpMemInfo complete;
    complete.tilingDataSize = sizeof(ATOMIC_INDEX);
    complete.inputParamsAddrInfos.push_back({0x1000, 999});
    UpdateInputSizeWithTilingData(tilingData, complete);
    ASSERT_EQ(complete.inputParamsAddrInfos.size(), 1U);
    EXPECT_EQ(complete.inputParamsAddrInfos[0].length, 128U);
}
