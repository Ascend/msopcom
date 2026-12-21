#pragma once
#include <cstdint>
#include <string>
#include "core/FuncSelector.h"
#include "runtime/inject_helpers/DeviceContext.h"
#include "runtime/inject_helpers/GmAllocTracker.h"
#include "runtime/inject_helpers/ProfConfig.h"

namespace GmAllocHook {

struct DeviceIds {
    int32_t logicalDeviceId {-1};
    int32_t physicalDeviceId {-1};
};

inline bool ShouldTrackGmAlloc()
{
    return IsOpProf() && !ProfConfig::Instance().IsSimulator();
}

inline DeviceIds GetDeviceIds()
{
    DeviceIds ids;
    ids.logicalDeviceId = DeviceContext::GetRunningLogicDeviceId();
    ids.physicalDeviceId = DeviceContext::GetRunningPhysicalDeviceId();
    return ids;
}

inline void RecordBackendEvent(const std::string &operation, uint64_t handle, uint64_t addr,
        uint64_t size, uint64_t offset, int32_t logicalDeviceId, int32_t physicalDeviceId, const std::string &api,
        int32_t kernalLaunchId = GmAllocTracker::UNKNOWN_KERNAL_LAUNCH_ID)
{
    if (!ShouldTrackGmAlloc()) {
        return;
    }
    if (logicalDeviceId == -1 && physicalDeviceId == -1) {
        const DeviceIds ids = GetDeviceIds();
        logicalDeviceId = ids.logicalDeviceId;
        physicalDeviceId = ids.physicalDeviceId;
    }
    GmAllocTracker::Instance().RecordAllocEvent(operation, handle, addr, size, offset,
        logicalDeviceId, physicalDeviceId, api, kernalLaunchId);
}

inline void RecordMapEvent(const std::string &eventType, uint64_t handle, uint64_t vaStart,
        uint64_t size, uint64_t offset, int32_t ownerDeviceId, int32_t mappingDeviceId, const std::string &api,
        int32_t kernalLaunchId = GmAllocTracker::UNKNOWN_KERNAL_LAUNCH_ID)
{
    if (!ShouldTrackGmAlloc()) {
        return;
    }
    GmAllocTracker::Instance().RecordMapEvent(eventType, handle, vaStart, size, offset,
        ownerDeviceId, mappingDeviceId, api, kernalLaunchId);
}

} // namespace GmAllocHook
