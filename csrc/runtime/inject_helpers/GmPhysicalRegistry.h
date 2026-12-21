#pragma once
#include <cstdint>
#include <map>
#include <mutex>

class GmPhysicalRegistry {
public:
    struct Owner {
        uint64_t size {0};
        int32_t device {-1};
    };
    static GmPhysicalRegistry &Instance(bool halBackend = false)
    {
        static GmPhysicalRegistry* registry = new GmPhysicalRegistry();
        static GmPhysicalRegistry* halRegistry = new GmPhysicalRegistry();
        return halBackend ? *halRegistry : *registry;
    }
    void Create(uint64_t handle, uint64_t size, int32_t device)
    {
        if (!handle) return;
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = objects_.find(handle);
        if (it == objects_.end()) {
            Owner owner;
            owner.size = size;
            owner.device = device;
            objects_[handle] = owner;
            return;
        }
        if (it->second.size == 0 && size > 0) {
            it->second.size = size;
        }
        if (it->second.device < 0 && device >= 0) {
            it->second.device = device;
        }
    }
    void Release(uint64_t handle)
    {
        std::lock_guard<std::mutex> lock(mu_);
        objects_.erase(handle);
    }
    int32_t Resolve(uint64_t handle, uint64_t offset, uint64_t size)
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = objects_.find(handle);
        if (it == objects_.end()) return -1;
        if (it->second.size != 0 && (offset > it->second.size || size > it->second.size - offset)) return -1;
        return it->second.device;
    }
private:
    std::mutex mu_;
    std::map<uint64_t, Owner> objects_;
};
