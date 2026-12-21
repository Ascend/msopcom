#pragma once
#include <cstdint>
#include "ascendcl/AscendclOrigin.h"

enum drv_mem_side {
    MEM_HOST_SIDE = 0,
    MEM_DEV_SIDE,
    MEM_HOST_NUMA_SIDE,
    MEM_MAX_SIDE
};

struct drv_mem_prop_view {
    uint32_t side;      /* enum drv_mem_side */
    uint32_t devid;     /* devid is numa id, if side == MEM_HOST_NUMA_SIDE; otherwise devid is device id */
    uint32_t module_id; /* module id defines in ascend_hal_define.h */
    uint32_t pg_type;  /* enum drv_mem_pg_type */
    uint32_t mem_type; /* enum drv_mem_type */
    uint64_t reserve;
};

typedef struct drv_mem_handle {
    uint32_t type;
    uint32_t devid;
    int32_t clr_cs_flag; /* used for import handle to clr cs info when destroy handle */
    uint64_t ref; /* create and import is 1, map and retain +1, unmap and release -1, handle will be freed when ref is 0  */
    uint64_t key; /* valid when export or import */
    uint64_t va;
    uint32_t map_route;
    struct drv_mem_prop_view src_prop;
} drv_mem_handle_view_t;

static inline int32_t ExtractOwnerDevice(const drv_mem_handle_view_t *handle)
{
    if (handle == nullptr) return -1;
    if (handle->src_prop.side != MEM_DEV_SIDE) return -1;
    if (handle->src_prop.devid > INT32_MAX) return -1;
    return static_cast<int32_t>(handle->src_prop.devid);
}

static inline int32_t ExtractMappingDevice(const drv_mem_handle_view_t *handle)
{
    if (handle == nullptr) return -1;
    if (handle->devid > INT32_MAX) return -1;
    return static_cast<int32_t>(handle->devid);
}

namespace GmDeviceQuery {
static inline int32_t OwnerDeviceId(aclrtDrvMemHandle handle)
{
    if (handle == nullptr) {
        return -1;
    }
    GmAclPhysicalMemProp prop {};
    if (aclrtMemGetAllocationPropertiesFromHandleOrigin(handle, &prop) == ACL_SUCCESS &&
        prop.location.type == ACL_MEM_LOCATION_TYPE_DEVICE &&
        prop.location.id <= INT32_MAX) {
        return static_cast<int32_t>(prop.location.id);
    }
    return ExtractOwnerDevice(reinterpret_cast<const drv_mem_handle_view_t *>(handle));
}

static inline int32_t MappingDeviceId(const void *virPtr, aclrtDrvMemHandle handle)
{
    if (virPtr != nullptr) {
        GmAclPtrAttributes attr {};
        if (aclrtPointerGetAttributesOrigin(virPtr, &attr) == ACL_SUCCESS &&
            attr.location.type == ACL_MEM_LOCATION_TYPE_DEVICE &&
            attr.location.id <= INT32_MAX) {
            return static_cast<int32_t>(attr.location.id);
        }
    }
    return ExtractMappingDevice(reinterpret_cast<const drv_mem_handle_view_t *>(handle));
}
}
