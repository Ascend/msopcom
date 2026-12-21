#pragma once
#include <cstdint>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <map>

class GmAllocTracker {
public:
    struct AllocEvent {
        uint64_t allocId {0};
        int32_t kernelLaunchId {-1};
        std::string eventType;
        uint64_t addrStart {0};
        uint64_t addrEnd {0};
        uint64_t size {0};
        uint64_t offset {0};
        int32_t logicalDeviceId {-1};
        int32_t physicalDeviceId {-1};
        uint64_t pid {0};
        uint64_t tid {0};
        uint64_t timestampNs {0};
        std::string api;
        uint64_t handle {0};
    };

    struct MapEvent {
        uint64_t allocId {0};
        int32_t kernelLaunchId {-1};
        std::string eventType;
        uint64_t handle {0};
        uint64_t vaStart {0};
        uint64_t vaEnd {0};
        uint64_t size {0};
        uint64_t mappingOffset {0};
        int32_t ownerDeviceId {-1};
        int32_t mappingDeviceId {-1};
        uint64_t pid {0};
        uint64_t tid {0};
        uint64_t timestampNs {0};
        std::string api;
    };

    static GmAllocTracker &Instance();
    static constexpr int32_t UNKNOWN_KERNAL_LAUNCH_ID = -1;
    void RecordAllocEvent(const std::string &operation, uint64_t handle, uint64_t addr,
        uint64_t size, uint64_t offset, int32_t logicalDeviceId, int32_t physicalDeviceId, const std::string &api,
        int32_t kernelLaunchId = UNKNOWN_KERNAL_LAUNCH_ID);
    void RecordMapEvent(const std::string &eventType, uint64_t handle, uint64_t vaStart,
        uint64_t size, uint64_t offset, int32_t ownerDeviceId, int32_t mappingDeviceId, const std::string &api,
        int32_t kernelLaunchId = UNKNOWN_KERNAL_LAUNCH_ID);
    void DumpToDirectory(const std::string &outputDir) const;
    void FlushToAllDirectory() const;

private:
    GmAllocTracker() = default;
    uint64_t GetCurrentTid() const;
    uint64_t GetNowNs() const;

    mutable std::mutex mu_;
    mutable std::vector<AllocEvent> events_;
    mutable std::vector<MapEvent> mapEvents_;
    std::atomic<uint64_t> nextAllocId_ {1};
    std::atomic<uint64_t> nextMapId_ {1};
    mutable std::map<std::string, size_t> eventCursor_;
    mutable std::map<std::string, size_t> mapEventCursor_;
};
