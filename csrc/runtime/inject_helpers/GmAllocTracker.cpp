#include "GmAllocTracker.h"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <unistd.h>
#include <cstring>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/file.h>
#include <sys/stat.h>
#include "utils/FileSystem.h"

namespace {
constexpr const char *GM_ALLOC_EVENTS_FILE = "gm_alloc_events.csv";
constexpr const char *GM_ADDRESS_OWNER_FILE = "gm_address_owner.csv";
constexpr bool GM_MEM_EVENT_ENABLED = false;

std::string FormatHexAddr(uint64_t addr)
{
    std::ostringstream oss;
    oss << "0x" << std::hex << addr;
    return oss.str();
}

std::string GetParentPath(const std::string &path)
{
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return "";
    }
    return path.substr(0, pos);
}

std::string GetBaseName(const std::string &path)
{
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

int32_t ParseEpochId(const std::string &outputDir)
{
    std::string parent = GetParentPath(outputDir);
    std::string replayDir = GetBaseName(parent);
    if (replayDir.empty()) return -1;
    char *end = nullptr;
    const long v = strtol(replayDir.c_str(), &end, 10);
    if (end == replayDir.c_str() || *end != '\0' || v <= 0) return -1;
    return static_cast<int32_t>(v);
}

bool WriteOnce(int fd, const char *data, size_t len)
{
    const ssize_t ret = write(fd, data, len);
    return ret >= 0 && static_cast<size_t>(ret) == len;
}

template <typename Event, typename Formatter>
bool AppendCsv(const std::string &path, const char *header, size_t &cursor,
    const std::vector<Event> &events, Formatter formatter)
{
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, SAVE_DATA_FILE_AUTHORITY);
    if (fd < 0) {
        return false;
    }
    if (flock(fd, LOCK_EX) != 0) {
        close(fd);
        return false;
    }
    bool ok = true;
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        ok = false;
    } else if (st.st_size == 0) {
        ok = WriteOnce(fd, header, strlen(header));
    }
    std::string line;
    size_t i = cursor;
    for (; ok && i < events.size(); ++i) {
        line.clear();
        formatter(events[i], line);
        ok = WriteOnce(fd, line.data(), line.size());
    }
    flock(fd, LOCK_UN);
    close(fd);
    if (ok) {
        cursor = i;
    }
    return ok;
}

}

GmAllocTracker &GmAllocTracker::Instance()
{
    static GmAllocTracker* inst = new GmAllocTracker();
    return *inst;
}

void GmAllocTracker::RecordAllocEvent(const std::string &operation, uint64_t handle, uint64_t addr,
    uint64_t size, uint64_t offset, int32_t logicalDeviceId, int32_t physicalDeviceId, const std::string &api,
    int32_t kernelLaunchId)
{
    if (!GM_MEM_EVENT_ENABLED) {
        return;
    }
    AllocEvent event;
    event.allocId = nextAllocId_.fetch_add(1, std::memory_order_relaxed);
    event.kernelLaunchId = kernelLaunchId;
    event.eventType = operation;
    event.addrStart = addr;
    event.addrEnd = addr != 0 && size <= UINT64_MAX - addr ? addr + size : addr;
    event.size = size;
    event.offset = offset;
    event.logicalDeviceId = logicalDeviceId;
    event.physicalDeviceId = physicalDeviceId;
    event.api = api;
    event.handle = handle;
    event.pid = static_cast<uint64_t>(getpid());
    event.tid = GetCurrentTid();
    event.timestampNs = GetNowNs();
    std::lock_guard<std::mutex> lock(mu_);
    events_.push_back(event);
}

void GmAllocTracker::RecordMapEvent(const std::string &eventType, uint64_t handle, uint64_t vaStart,
    uint64_t size, uint64_t offset, int32_t ownerDeviceId, int32_t mappingDeviceId, const std::string &api,
    int32_t kernelLaunchId)
{
    if (!GM_MEM_EVENT_ENABLED) {
        return;
    }
    MapEvent event;
    event.allocId = nextMapId_.fetch_add(1, std::memory_order_relaxed);
    event.kernelLaunchId = kernelLaunchId;
    event.eventType = eventType;
    event.handle = handle;
    event.vaStart = vaStart;
    event.vaEnd = vaStart != 0 && size <= UINT64_MAX - vaStart ? vaStart + size : vaStart;
    event.size = size;
    event.mappingOffset = offset;
    event.ownerDeviceId = ownerDeviceId;
    event.mappingDeviceId = mappingDeviceId;
    event.pid = static_cast<uint64_t>(getpid());
    event.tid = GetCurrentTid();
    event.timestampNs = GetNowNs();
    event.api = api;
    std::lock_guard<std::mutex> lock(mu_);
    mapEvents_.push_back(event);
}

void GmAllocTracker::DumpToDirectory(const std::string &outputDir) const
{
    if (!GM_MEM_EVENT_ENABLED) {
        return;
    }

    if (outputDir.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(mu_);
    if (!MkdirRecusively(outputDir)) {
        return;
    }
    std::string eventsPath = JoinPath({outputDir, GM_ALLOC_EVENTS_FILE});
    std::string mapEventsPath = JoinPath({outputDir, GM_ADDRESS_OWNER_FILE});

    if (!CheckWriteFilePathValid(eventsPath) || !CheckWriteFilePathValid(mapEventsPath)) {
        return;
    }

    const std::string resolvePath = GetParentPath(eventsPath);
    const int32_t epochId = ParseEpochId(resolvePath);

    const char *eventsHeader =
        "epoch_id,kernel_launch_id,alloc_id,event_type,addr_start,addr_end,size,offset,logical_device_id,physical_device_id,"
        "pid,tid,timestamp_ns,api,handle\n";

    const char *mapEventsHeader =
        "epoch_id,kernel_launch_id,alloc_id,event_type,handle,addr_start,addr_end,size,mapping_offset,owner_device_id,mapping_device_id,"
        "pid,tid,timestamp_ns,api\n";

    auto allocFormatter = [&](const AllocEvent &e, std::string &line) {
        std::ostringstream oss;
        oss << epochId << "," << e.kernelLaunchId << "," << e.allocId << "," << e.eventType << ","
            << FormatHexAddr(e.addrStart) << "," << FormatHexAddr(e.addrEnd) << "," << e.size << "," << e.offset << ","
            << e.logicalDeviceId << "," << e.physicalDeviceId << "," << e.pid << "," << e.tid << ","
            << e.timestampNs << "," << e.api << "," << FormatHexAddr(e.handle) << "\n";
        line = oss.str();
    };

    auto mapFormatter = [&](const MapEvent &e, std::string &line) {
        std::ostringstream oss;
        oss << epochId << "," << e.kernelLaunchId << "," << e.allocId << "," << e.eventType << "," << FormatHexAddr(e.handle) << ","
            << FormatHexAddr(e.vaStart) << "," << FormatHexAddr(e.vaEnd) << "," << e.size << "," << e.mappingOffset << ","
            << e.ownerDeviceId << "," << e.mappingDeviceId << "," << e.pid << "," << e.tid << ","
            << e.timestampNs << "," << e.api << "\n";
        line = oss.str();
    };

    if (AppendCsv(eventsPath, eventsHeader, eventCursor_[resolvePath], events_, allocFormatter)) {
        Chmod(eventsPath, SAVE_DATA_FILE_AUTHORITY);
        events_.clear();
        eventCursor_[resolvePath] = 0;
    }

    if (AppendCsv(mapEventsPath, mapEventsHeader, mapEventCursor_[resolvePath], mapEvents_, mapFormatter)) {
        Chmod(mapEventsPath, SAVE_DATA_FILE_AUTHORITY);
        mapEvents_.clear();
        mapEventCursor_[resolvePath] = 0;
    }
}

void GmAllocTracker::FlushToAllDirectory() const
{
    if (!GM_MEM_EVENT_ENABLED) {
        return;
    }
    std::vector<std::string> dirs;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto &kv : eventCursor_) {
            dirs.push_back(kv.first);
        }
        for (const auto &kv : mapEventCursor_) {
            if (eventCursor_.find(kv.first) == eventCursor_.end()) {
                dirs.push_back(kv.first);
            }
        }
    }
    for (const auto &dir : dirs) {
        DumpToDirectory(dir);
    }
}

uint64_t GmAllocTracker::GetCurrentTid() const
{
    thread_local uint64_t tid = [] {
        long t = syscall(SYS_gettid);
        return t < 0 ? 0ULL : static_cast<uint64_t>(t);
    }();
    return tid;
}

uint64_t GmAllocTracker::GetNowNs() const
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
