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

 #include <algorithm>
#include "DeviceContext.h"
#include "utils/Serialize.h"
#include "utils/Protocol.h"
#include "utils/InjectLogger.h"
#include "core/FuncSelector.h"
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "runtime/inject_helpers/LocalDevice.h"
#include "runtime/inject_helpers/ConfigManager.h"
#include "MemGuard.h"

MemoryGuard &MemoryGuard::Instance() {
    // HCCL 共享内存 peer access（peer_write/peer_read）晚释放场景会在工具静态析构之后调用 aclrtFree
    static MemoryGuard *instance = new MemoryGuard;
    return *instance;
}

#if defined(__BUILD_TESTS__)
void MemoryGuard::AddGuardBlockForTest(int32_t deviceId, void *userAddr) {
    std::lock_guard<std::mutex> lock(mutex_);
    guardMemMap_[deviceId][userAddr] = GuardBlockInfo{};
}
#endif

bool MemoryGuard::GetGuardBlockInfoByUserAddr(void *userPtr, GuardBlockInfo &blockInfoRst)
{
    std::lock_guard<std::mutex> lock(mutex_);

    int32_t deviceId = DeviceContext::Local().GetDeviceId();
    auto deviceMemMap = guardMemMap_.find(deviceId);
    if (deviceMemMap == guardMemMap_.end()) {
        return false;
    }

    auto blockInfo = deviceMemMap->second.find(userPtr);
    if (blockInfo == deviceMemMap->second.end()) {
        return false;
    }

    blockInfoRst = blockInfo->second;

    return true;
}

size_t MemoryGuard::GetGuardMapSize()
{
    std::lock_guard<std::mutex> lock(mutex_);

    size_t cnt = 0;
    for (auto &deviceMemMapIt : guardMemMap_) {
        cnt += deviceMemMapIt.second.size();
    }

    return cnt;
}

void MemoryGuard::ClearGuardBlockMap()
{
    guardMemMap_.clear();
}

void MemoryGuard::Init()
{
    memGuardInit_ = true;
    // 非检测场景直接返回，后续不再尝试初始化
    if (!IsSanitizer()) {
        return;
    }

    // 仅当开启内存检测时启用安全区
    SanitizerConfig cliConfig = SanitizerConfigManager::Instance().GetConfig();
    if (!cliConfig.memCheck) {
        return;
    }
    memGuardEnable_ = true;

    // 配置安全区大小，前安全区大小始终为0
    SetGuardSizes(0, cliConfig.gmBufferGuardSize);
    DEBUG_LOG("MemoryGuard get frontSize %zu and backSize %zu from config.", frontSize_, backSize_);
}

void MemoryGuard::SetGuardSizes(size_t front, size_t back)
{
    // 前后保护区大小分别对齐到 ALIGNMENT 倍数
    frontSize_ = CeilByAlignSize<ALIGNMENT>(front);
    backSize_ = CeilByAlignSize<ALIGNMENT>(back);

    DEBUG_LOG("MemoryGuard set frontSize %zu and backSize %zu.", frontSize_, backSize_);
}

void MemoryGuard::GetGuardSizes(size_t &front, size_t &back) const
{
    front = frontSize_;
    back = backSize_;
}

void MemoryGuard::SetGuardPattern(unsigned char pattern)
{
    pattern_ = pattern;

    DEBUG_LOG("MemoryGuard set pattern %s.", &pattern_);
}

void MemoryGuard::GetGuardPattern(unsigned char &pattern) const
{
    pattern = pattern_;
}

void MemoryGuard::FillGuard(void* start, size_t len)
{
    if (start && len > 0) {
        aclError error = aclrtMemsetImplOrigin(start, len, static_cast<int32_t>(pattern_), len);
        if (error != ACL_SUCCESS) {
            ERROR_LOG("FillGuard error: %d", error);
            return;
        }
    }
}

void MemoryGuard::FillAllMemGuard()
{
    if (!memGuardEnable_) return;

    // 保护区按设备登记，只在当前设备上下文中操作该设备的地址
    const int32_t deviceId = DeviceContext::Local().GetDeviceId();
    std::lock_guard<std::mutex> lock(mutex_);
    auto deviceMemMapIt = guardMemMap_.find(deviceId);
    if (deviceMemMapIt == guardMemMap_.end()) {
        return;
    }
    for (auto &blockInfoIt : deviceMemMapIt->second) {
        GuardBlockInfo &blockInfo = blockInfoIt.second;
        // 填充前后保护区
        FillGuard(blockInfo.GetFrontStart(), frontSize_);
        FillGuard(blockInfo.GetBackStart(), backSize_);
    }
}

// 返回 越界写字节数 errBytes 和 首次越界位置 errBytesStart
void MemoryGuard::CheckGuard(const void* start, size_t len, uint64_t &errBytesStart, size_t &errBytes) const
{
    errBytesStart = -1;
    errBytes = 0;

    if (len == 0) {
        return;
    }

    unsigned char buf[len];
    aclError error = aclrtMemcpyImplOrigin(static_cast<void *>(buf), len, start, len, ACL_MEMCPY_DEVICE_TO_HOST);
    if (error != ACL_SUCCESS) {
        ERROR_LOG("CheckGuard copy out error: %d", error);
        return;
    }

    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != pattern_) {
            ++errBytes;
            if (errBytesStart == static_cast<size_t>(-1)) {
                errBytesStart = i;
            }
        }
    }
}

void MemoryGuard::CheckAllMemGuard()
{
    if (!memGuardEnable_) return;

    const int32_t deviceId = DeviceContext::Local().GetDeviceId();
    std::lock_guard<std::mutex> lock(mutex_);
    auto deviceMemMapIt = guardMemMap_.find(deviceId);
    if (deviceMemMapIt == guardMemMap_.end()) {
        return;
    }
    for (auto &blockInfoIt : deviceMemMapIt->second) {
        GuardBlockInfo &blockInfo = blockInfoIt.second;

        // 检查前后保护区
        CheckGuard(blockInfo.GetFrontStart(), frontSize_, blockInfo.frontErrStart, blockInfo.frontErrBytes);
        CheckGuard(blockInfo.GetBackStart(), backSize_, blockInfo.backErrStart, blockInfo.backErrBytes);

        // 存在越界写时，生成告警信息并传给工具侧
        if (blockInfo.frontErrBytes + blockInfo.backErrBytes != 0) {
            GenGMAddrErr(blockInfo);
        }
    }
}

void MemoryGuard::GenGMAddrErr(const GuardBlockInfo &blockInfo) const
{
    PacketHead gmHead = { PacketType::GM_ADDR_OUT_OF_BOUND_RECORD };
    GMAddrOutOfBoundRecord gmRecord;
    // 当前仅存在后安全区越界场景，告警消息仅填充相关内容
    gmRecord.userAddr = reinterpret_cast<uint64_t>(blockInfo.GetUserAddr());
    gmRecord.userSize = blockInfo.userSize;
    gmRecord.outAddr = gmRecord.userAddr + gmRecord.userSize + blockInfo.backErrStart;
    gmRecord.outSize = blockInfo.backErrBytes;

    LocalDevice::Local().NotifyKernelReport(Serialize(gmHead, gmRecord));
}

size_t MemoryGuard::GetTotalSize(size_t userSize)
{
    // 初始化和读取配置必须在同一锁内；另一分配线程不能看到尚未完成的初始化
    // 否则它会按原大小分配，Post阶段却按已使能的保护区登记，造成虚假的保护区
    std::lock_guard<std::mutex> lock(mutex_);
    if (!memGuardInit_) Init();
    if (!memGuardEnable_) return userSize;

    // 安全加法：检查溢出
    size_t guard_total = frontSize_ + backSize_;
    if (userSize > SIZE_MAX - guard_total) {
        ERROR_LOG("GetTotalSize: integer overflow detected. userSize=%zu, guard=%zu", userSize, guard_total);
        return SIZE_MAX;
    }
    return guard_total + userSize;
}

void MemoryGuard::MallocProc(void **devPtr, size_t userSize) {
    if (!memGuardEnable_) return;

    std::lock_guard<std::mutex> lock(mutex_);
    // 此时内存分配已经成功，直接计算用户地址修改返回指针，并生成记录

    // 记录映射信息
    GuardBlockInfo info;
    info.realPtr = *devPtr;
    info.userSize = userSize;
    info.frontGuardSize = frontSize_;
    info.backGuardSize = backSize_;

    int32_t deviceId = DeviceContext::Local().GetDeviceId();
    guardMemMap_[deviceId][info.GetUserAddr()] = info;

    // 更新返回指针
    *devPtr = info.GetUserAddr();
}

void *MemoryGuard::GetRealPtr(void *userPtr)
{
    if (!memGuardEnable_ || !userPtr) {
        return userPtr;
    }

    GuardBlockInfo blockInfo{};
    if (!GetGuardBlockInfoByUserAddr(userPtr, blockInfo)) {
        return userPtr;
    }

    return blockInfo.realPtr;
}

void MemoryGuard::FreeProc(void *userPtr)
{
    if (!memGuardEnable_ || !userPtr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);

    int32_t deviceId = DeviceContext::Local().GetDeviceId();
    auto deviceMemMap = guardMemMap_.find(deviceId);
    if (deviceMemMap == guardMemMap_.end()) {
        return;
    }

    auto blockInfo = deviceMemMap->second.find(userPtr);
    if (blockInfo == deviceMemMap->second.end()) {
        return;
    }

    // 从映射表中移除
    deviceMemMap->second.erase(blockInfo);
}
