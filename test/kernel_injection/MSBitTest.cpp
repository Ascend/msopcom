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


#include <dlfcn.h>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include "kernel_injection/include/MSBit.h"
#include "include/opprof/DbiDefs.h"
#include "mockcpp/mockcpp.hpp"
#include "utils/FileSystem.h"

using namespace std;

TEST(MSBit, Hif4ExtendsOperandTypesWithoutRenumberingExistingSlots)
{
    EXPECT_EQ(static_cast<uint8_t>(OperandType::DATA_F32X2), 16U);
    EXPECT_EQ(static_cast<uint8_t>(OperandType::DATA_B4), 17U);
    EXPECT_EQ(static_cast<uint8_t>(OperandType::DATA_S8), 27U);
    EXPECT_EQ(static_cast<uint8_t>(OperandType::DATA_ZX32), 32U);
    EXPECT_EQ(static_cast<uint8_t>(OperandType::DATA_HIF4), 33U);
    EXPECT_EQ(static_cast<uint8_t>(OperandType::END), 34U);
}

TEST(MSBit, A6MmadInstructionIdsMatchCompilerContract)
{
    const InstrType ids[] = {InstrType::MAD_U8, InstrType::MAD_S8S4_C310,
        InstrType::MAD_F16S4_C310, InstrType::MAD_F16S8_C310, InstrType::MAD_F16E4M3_C310,
        InstrType::MAD_F16E5M2_C310, InstrType::MAD_BF16S4_C310, InstrType::MAD_BF16S8_C310,
        InstrType::MAD_BF16E4M3_C310, InstrType::MAD_BF16E5M2_C310,
        InstrType::MAD_MX_E4M3_E1M2X2, InstrType::MAD_MX_E4M3_E2M1X2,
        InstrType::MAD_MX_E5M2_E1M2X2, InstrType::MAD_MX_E5M2_E2M1X2,
        InstrType::MAD_MX_HIF4X2_HIF4X2, InstrType::MAD_MX_E4M3_HIF4X2,
        InstrType::MAD_MX_E5M2_HIF4X2, InstrType::MAD_MX_F16_E2M1X2,
        InstrType::MAD_MX_BF16_E2M1X2};
    for (uint32_t i = 0; i < 19; ++i) {
        EXPECT_EQ(static_cast<uint32_t>(ids[i]), 491U + i);
    }
    EXPECT_EQ(static_cast<uint32_t>(InstrType::SCATTER_UB_TO_OUT_U64), 490U);
    EXPECT_EQ(static_cast<uint32_t>(InstrType::SCALAR_ATOM_U32_A6), 540U);
    EXPECT_EQ(static_cast<uint32_t>(InstrType::SCALAR_ATOM_S64_A6), 543U);
    EXPECT_EQ(static_cast<uint32_t>(InstrType::DC_PRELOAD_A6), 549U);
    EXPECT_EQ(static_cast<uint32_t>(InstrType::DC_PRELOADI_A6), 550U);
    EXPECT_EQ(static_cast<uint32_t>(InstrType::MAX), 551U);
}

extern "C" {
void MSBitStart(const char *output, uint16_t length, const char *archName);

void MSBitAtInit()
{
    Bind(InstrType::SCALAR_ATOM_U32, "probe_atom_a5", {1}, InstrForCore::MIX, InstrForArch::ARCH_C310);
    Bind(InstrType::SCALAR_ATOM_U32, "probe_atom_a6", {0}, InstrForCore::MIX, InstrForArch::ARCH_920R1);
    Bind(InstrType::MAD_MX_E4M3_E1M2X2, "probe_mad_mx_a6_only", {0, 1, 2, 3}, InstrForCore::MIX,
        InstrForArch::ARCH_920R1);
}
}

namespace {
string ReadBinaryFile(const string &path)
{
    ifstream reader(path, ios::binary);
    return string((istreambuf_iterator<char>(reader)), istreambuf_iterator<char>());
}
} // namespace

TEST(MSBit, bind_probe_func_then_start_expect_gen_ctrl_bin_file)
{
    Bind(InstrType::COPY_GM_TO_UBUF, "probe_function1", {0, 1, 2});
    string outputPath = "./tmp_ctrl.bin";
    MSBitStart(outputPath.c_str(), outputPath.size(), nullptr);
    ASSERT_TRUE(IsPathExists(outputPath));
    RemoveAll(outputPath);
}

TEST(MSBit, bind_arch_mask_isolates_c310_and_920r1_bindings)
{
    string a5Path = "./tmp_ctrl_c310.bin";
    MSBitStart(a5Path.c_str(), a5Path.size(), "dav-c310-cube");
    ASSERT_TRUE(IsPathExists(a5Path));
    string a5Bin = ReadBinaryFile(a5Path);
    EXPECT_NE(a5Bin.find("probe_atom_a5"), string::npos);
    EXPECT_EQ(a5Bin.find("probe_atom_a6"), string::npos);
    EXPECT_EQ(a5Bin.find("probe_mad_mx_a6_only"), string::npos);
    RemoveAll(a5Path);

    string a6Path = "./tmp_ctrl_920r1.bin";
    MSBitStart(a6Path.c_str(), a6Path.size(), "dav-920r1-cube");
    ASSERT_TRUE(IsPathExists(a6Path));
    string a6Bin = ReadBinaryFile(a6Path);
    EXPECT_EQ(a6Bin.find("probe_atom_a5"), string::npos);
    EXPECT_NE(a6Bin.find("probe_atom_a6"), string::npos);
    EXPECT_NE(a6Bin.find("probe_mad_mx_a6_only"), string::npos);
    RemoveAll(a6Path);
}
