#include "HijackedFunc.h"
#include "runtime/inject_helpers/GmAllocHook.h"

HijackedFuncOfAclrtReserveMemAddressImpl::HijackedFuncOfAclrtReserveMemAddressImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtReserveMemAddressImpl") {}

void HijackedFuncOfAclrtReserveMemAddressImpl::Pre(void **virPtr, size_t size, size_t, void *, uint64_t)
{
    this->virPtr_ = virPtr;
    this->size_ = size;
}

aclError HijackedFuncOfAclrtReserveMemAddressImpl::Post(aclError ret)
{
    if (ret == ACL_SUCCESS && GmAllocHook::ShouldTrackGmAlloc() && virPtr_ != nullptr && *virPtr_ != nullptr) {
        GmAllocHook::RecordBackendEvent("VA_RESERVE", 0, reinterpret_cast<uint64_t>(*virPtr_), size_, 0, -1, -1, "aclrtReserveMemAddressImpl");
    }
    return ret;
}

HijackedFuncOfAclrtReleaseMemAddressImpl::HijackedFuncOfAclrtReleaseMemAddressImpl()
    : HijackedFuncType(AclRuntimeLibName(), "aclrtReleaseMemAddressImpl") {}

void HijackedFuncOfAclrtReleaseMemAddressImpl::Pre(void *virPtr)
{
    this->virPtr_ = virPtr;
}

aclError HijackedFuncOfAclrtReleaseMemAddressImpl::Post(aclError ret)
{
    if (ret == ACL_SUCCESS && GmAllocHook::ShouldTrackGmAlloc() && virPtr_ != nullptr) {
        GmAllocHook::RecordBackendEvent("VA_RELEASE", 0, reinterpret_cast<uint64_t>(virPtr_), 0, 0, -1, -1, "aclrtReleaseMemAddressImpl");
    }
    return ret;
}
