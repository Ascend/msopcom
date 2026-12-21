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

#include "DeviceContext.h"

#include <unordered_map>
#include "acl_rt_impl/AscendclImplOrigin.h"
#include "acl_rt_impl/AclRuntimeConfig.h"
#include "ascendcl/AscendclOrigin.h"
#include "utils/InjectLogger.h"
#include "core/FuncSelector.h"
#include "core/PlatformConfig.h"
#include "ProfConfig.h"
#include "ThreadContext.h"
#include "runtime/RuntimeConfig.h"

using namespace std;

DeviceContext &DeviceContext::Local()
{
    return Instance(ThreadContext::Instance().GetDeviceId());
}

DeviceContext &DeviceContext::Instance(int32_t deviceId)
{
    // HCCL 共享内存 peer access（peer_write/peer_read）退出阶段仍可能经 aclrtFree 访问设备上下文，
    // 容器和锁常驻到进程结束
    static auto *insts = new unordered_map<int32_t, DeviceContext>();
    static auto *mtx = new mutex;
    lock_guard<mutex> guard(*mtx);
    return (*insts)[deviceId];
}

void DeviceContext::AdvanceContextGeneration() {
    lock_guard<mutex> guard(c2cCtrlMutex_);
    c2cCtrlRange_ = {};
    contextGeneration_.fetch_add(1, std::memory_order_relaxed);
}

void DeviceContext::RememberC2cCtrlRange(uint64_t base, uint32_t size) {
    if (base == 0 || size == 0 || size > UINT64_MAX - base) {
        return;
    }
    lock_guard<mutex> guard(c2cCtrlMutex_);
    c2cCtrlRange_.base = base;
    c2cCtrlRange_.size = size;
}

DeviceContext::C2cCtrlRange DeviceContext::GetC2cCtrlRange() const {
    lock_guard<mutex> guard(c2cCtrlMutex_);
    return c2cCtrlRange_;
}

const std::string &DeviceContext::GetSocVersion()
{
    if (!socVersion_.empty()) {
        return socVersion_;
    }
    char const *name = aclrtGetSocNameImplOrigin();
    if (name) {
        socVersion_ = name;
        // 精确匹配返回具体型号，前缀兜底返回系列值。
        const auto type = GetProductTypeBySocVersion(socVersion_);
        if (type != ChipProductType::UNKNOWN_PRODUCT_TYPE && type == GetProductSeriesType(type)) {
            INFO_LOG("Automatic SoC adaptation: soc=%s, series=%u (prefix match).", socVersion_.c_str(),
                static_cast<uint32_t>(type));
        }
    }
    return socVersion_;
}

bool DeviceContext::IsAscend950() {
    const std::string &soc = GetSocVersion();
    return soc.find("Ascend950") != std::string::npos;
}

bool DeviceContext::IsAscend960() {
    const std::string &soc = GetSocVersion();
    return soc.find("Ascend960") != std::string::npos;
}

inline void ConvertToVisibleDeviceIdIfPossible(int32_t &deviceId)
{
    void *func = GET_FUNCTION("runtime", "rtGetVisibleDeviceIdByLogicDeviceId");
    if (func == nullptr) {
        return;
    }
    int32_t convertedId = 0;
    // device id captured in hijacked reSetDevice is not always correct if
    // ASCEND_RT_VISIBLE_DEVICES is set. conversion needs to be done here.
    auto ret = aclrtGetLogicDevIdByUserDevIdImplOrigin(deviceId, &convertedId);
    if (ret != ACL_SUCCESS) {
        DEBUG_LOG("Get visible device id from %d fail, ret: %d.", deviceId, ret);
        return;
    }
    DEBUG_LOG("DeviceId convert id %d to %d, ret : %d", deviceId, convertedId, ret);
    deviceId = convertedId;
}

void DeviceContext::SetDeviceId(int32_t devId)
{
    // 比较难改，考虑到兼容性，先不动，避免修改出问题。这种业务逻辑将来需要移出去。
    if (IsOpProf() &&  ProfConfig::Instance().IsSimulator()) {
        devId_ = devId;
        visibleDevId_ = devId;
        return;
    }
    int32_t convertedId = devId;
    ConvertToVisibleDeviceIdIfPossible(convertedId);
    visibleDevId_ = convertedId;
    devId_ = devId;
}

int32_t DeviceContext::GetDeviceId() const
{
    return devId_;
}

int32_t DeviceContext::GetStreamId(aclrtStream stream, bool acl) {
    using Query = int32_t (*)(void *, int32_t *);
    auto query = reinterpret_cast<Query>(
        GET_FUNCTION(acl ? AclRuntimeLibName() : RuntimeLibName(), acl ? "aclrtStreamGetIdImpl" : "rtGetStreamId"));
    int32_t id = -1;
    return query && query(stream, &id) == 0 ? id : -1;
}

int32_t DeviceContext::GetRunningDeviceId()
{
    int32_t deviceId = 0;
    auto ret = aclrtGetDeviceImplOrigin(&deviceId);
    if (ret != ACL_SUCCESS) {
        DEBUG_LOG("Get running device id failed, ret: %d.", static_cast<int32_t>(ret));
        return deviceId;
    }
    int32_t runningDeviceId = deviceId;
    ConvertToVisibleDeviceIdIfPossible(runningDeviceId);
    return runningDeviceId;
}

int32_t DeviceContext::GetRunningLogicDeviceId()
{
    int32_t deviceId = -1;
    const aclError ret = aclrtGetDeviceImplOrigin(&deviceId);
    if (ret != ACL_SUCCESS) {
        DEBUG_LOG("Get running device id failed, ret: %d.", static_cast<int32_t>(ret));
        return -1;
    }
    ConvertToVisibleDeviceIdIfPossible(deviceId);
    return deviceId;
}

int32_t DeviceContext::GetRunningPhysicalDeviceId()
{
    const int32_t logicDeviceId = GetRunningLogicDeviceId();
    if (logicDeviceId < 0) {
        return -1;
    }
    int32_t physicalDeviceId = -1;
    const aclError ret = aclrtGetPhyDevIdByLogicDevIdOrigin(logicDeviceId, &physicalDeviceId);
    if (ret != ACL_SUCCESS) {
        DEBUG_LOG("Get physical device id from logic device %d failed, ret: %d.",
            logicDeviceId, static_cast<int32_t>(ret));
        return -1;
    }
    return physicalDeviceId;
}

// 查询默认 Context 的引用是否已全部释放；仍有引用时调用方不撤销设备内存与映射记录
bool DeviceContext::IsPrimaryContextReleased(int32_t deviceId) {
    int32_t active = 0;
    // active 表示默认 Context 的激活状态：0 未激活，1 已激活
    // ACL 接口约束 flags 为保留参数，必须传 nullptr
    const aclError ret = aclrtGetPrimaryCtxStateImplOrigin(deviceId, nullptr, &active);
    if (ret != ACL_SUCCESS) {
        WARN_LOG("Cannot query primary context state for device %d, invalidate reset records conservatively", deviceId);
        return true;
    }
    return active == 0;
}

bool DeviceContext::NeedOverflowStatus() const
{
    if (socVersion_.find("Ascend310P") != std::string::npos || socVersion_.find("Ascend310p") != std::string::npos) {
        return true;
    }
    return false;
}
