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


#pragma once

#include <elf.h>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "DeviceContext.h"
#include "KernelContext.h"
#include "acl.h"
#include "core/PlatformConfig.h"
#include "runtime.h"
#include "utils/Numeric.h"

enum class MemoryOpType : uint8_t {
    MALLOC = 0,
    FREE,
};

/* MemoryManage类主要负责管理算子内存的申请
 * 主要功能为将算子的所有内存申请合并为不连续的内存记录，然后按照升序排列之后返回
 *
 * 使用方法如下
 * @code
 * MemoryManage::Instance().CacheMemory<MemoryOpType::MALLOC>(addr, infoSrc, size)
 * MemoryManage::Instance().CacheMemory<MemoryOpType::FREE>(addr, infoSrc)
 * addrsVec = MemoryManage::Instance().MergeHostMems();
 * @endcode
 */

class MemoryManage {
public:
    using AddrsVec = std::vector<HostMemoryInfo>;
    using AddrsSet = std::set<HostMemoryInfo>;

    static MemoryManage &Instance();
    // 获取指定设备的内存表，不改变当前 Host 线程绑定的设备。
    static MemoryManage &Instance(int32_t deviceId);
    // 查找唯一完整覆盖的ACL/RT分配，保存映射并向显式使用设备发布事件
    static bool ApplyP2PMapping(int32_t deviceId, uint64_t addr, uint64_t size, uint64_t scope = 0);
    // 通信域销毁或窗口改变时只撤销该域登记的精确区间
    static void RevokeScopedP2PMappings(int32_t deviceId, uint64_t scope);
    // 快照仅包含精确映射区间，权限取自所有方当前分配；不授予设备级访问权
    static std::vector<PeerMemoryInfo> SnapshotP2PMappings(int32_t deviceId);
    // 成功reset撤销双向映射及本设备旧分配，防止地址复用继承旧状态
    static void ResetDevice(int32_t deviceId);
    // 已知撤权仅使该方向的映射失效，不建立另一套设备授权表
    static void RevokeP2PMappings(int32_t deviceId, int32_t ownerDeviceId);
    /**
    * @brief 缓存memoryOp信息，包含malloc和free
    * @param opType 内存分配的类型
    * @param addr 内存分配的地址
    * @param memInfoSrc 内存分配事件来源，用于工具侧进行信息层级控制
    * @param size  内存分配的长度
    * @param isUpdateCount  是否更新内存数量计数器，部分malloc内存已提前分配占位符，此种情况再调用此函数不需要在额外更新计数器
    */
    template <MemoryOpType opType>
    void CacheMemory(uint64_t addr, MemInfoSrc infoSrc, uint64_t size = 0, bool isUpdateCount = true);

    /**
     * @brief 设置内存区间读写权限
     */
    void SetPermission(uint64_t addr, uint64_t size, uint32_t permission);

    /**
    * @brief 缓存memory count
    * @param count 需要缓存的memory数量
    */
    void CacheMemoryCount(uint32_t count) { mallocCount_ += count; }

    // 合并所有的host侧memory信息，合并成不连续升序的形式；
    AddrsVec MergeHostMems();
    // 复用在线检测的来源筛选规则，保留各段的原始权限供远端检查。
    AddrsVec SnapshotOnlineRanges();

    // 获取malloc内存数量，用于填充sanitizer_init开头
    uint32_t GetMallocCount() const { return mallocCount_; }

    // 更新内存信息，主要用于释放extra信息后，提取有效的内存地址放入memoryOpAddrInfos_中并更新mallocCount_
    void UpdateMemoryOp();

private:
    void ProcessMstxHeapMem(AddrsSet &cacheRtAclMem, const KernelContext::AddrInfo &addrInfo) const;
    AddrsVec ExtractValidMems(std::set<KernelContext::AddrInfo> &addrInfos) const;

    // 仅供类内部和 UT 清理缓存，不接入设备重置回调
    void Reset()
    {
        memoryOpAddrInfos_.clear();
        mallocCount_ = 0;
    }

    // 实例登记锁只保护查找/创建；其后统一按分配表锁、映射锁的顺序加锁
    static std::unordered_map<int32_t, MemoryManage> &Instances();
    static std::mutex &InstanceMutex();
    int32_t deviceId_{-1}; // 本表所属用户设备号

    // 每设备一把锁，保护内存表读取与修改，避免远端快照读取时被其他 Host 线程修改
    std::mutex memoryMutex_;
    // 算子运行时获取到的malloc信息，用于限定kernel侧检测时的gm合理范围
    std::set<KernelContext::AddrInfo> memoryOpAddrInfos_;
    std::atomic<uint32_t> mallocCount_{}; // 缓存的内存记录数量
};

// Host 进程内的 peeraccess 授权表。在线检测 kernel launch 时据此收集目标设备的分配快照
class PeerAccessState {
public:
    static PeerAccessState &Instance();
    void Apply(int32_t deviceId, int32_t peerDeviceId, PeerAccessOp operation);
    std::vector<PeerMemoryInfo> Snapshot(int32_t deviceId);

private:
    std::mutex mutex_; // 进程内共享，防止并发修改 relations_
    std::map<int32_t, std::set<int32_t>> relations_; // key 为访问方设备，value 为允许其访问的目标设备集合
};

/**
 * @brief 上报内存分配信息
 * @param addr 内存分配的地址
 * @param size  内存分配的长度
 * @param memInfoSrc 内存分配事件来源，用于工具侧进行信息层级控制
 * @param memInfoDesc 内存信息描述，用于描述当前地址是input/tiling之类
 * @param paramsNo 当前地址位于kernel入参的index
 */
void ReportMalloc(uint64_t addr, uint64_t size, MemInfoSrc memInfoSrc, MemInfoDesc memInfoDesc = MemInfoDesc::DEFAULT,
    uint64_t paramsNo = 0);

inline uint64_t GetAclDeviceMallocReportSize(size_t size, aclrtMemMallocPolicy policy) {
    // Match the runtime's reported range, not the allocator's guarded size.
    constexpr uint64_t alignment = 32;
    const auto alignedSize = CeilByAlignSize<alignment>(size);
    if (DeviceContext::Local().IsAscend950() || DeviceContext::Local().IsAscend960() ||
        policy == ACL_MEM_MALLOC_HUGE1G_ONLY || policy == ACL_MEM_MALLOC_HUGE1G_ONLY_P2P) {
        return alignedSize;
    }
    return alignedSize + alignment;
}

/**
 * @brief 上报内存释放信息
 * @param addr 内存释放的地址
 * @param memInfoSrc 内存释放事件来源，用于工具侧进行信息层级控制
 * @param memInfoDesc 内存信息描述，用于描述当前地址是input/tiling之类
 * @param paramsNo 当前地址位于kernel入参的index
 */
void ReportFree(uint64_t addr, MemInfoSrc memInfoSrc, MemInfoDesc memInfoDesc = MemInfoDesc::DEFAULT,
    uint64_t paramsNo = 0);

/**
 * @brief 上报内存初始化信息
 * @param addr 内存初始化的地址
 * @param size 内存初始化的长度
 * @param memInfoSrc 内存初始化事件来源，用于工具侧进行信息层级控制
 * @param memInfoDesc 内存信息描述，用于描述当前地址是input/tiling之类
 * @param paramsNo 当前地址位于kernel入参的index
 */
void ReportMemset(uint64_t addr, uint64_t size, MemInfoSrc memInfoSrc, MemInfoDesc memInfoDesc = MemInfoDesc::DEFAULT,
    uint64_t paramsNo = 0);

enum class MemSpace {
    HOST,
    DEVICE,
};

inline MemSpace ToMemSpace(bool onDevice) { return onDevice ? MemSpace::DEVICE : MemSpace::HOST; }

struct MemoryCopyEndpoint {
    MemoryCopyEndpoint(const void *address, MemSpace space, size_t rowPitch = 0)
        : addr(address), onDevice(space == MemSpace::DEVICE), pitch(rowPitch) {}

    const void *addr;
    bool onDevice;
    size_t pitch;
};

void ReportMemcpy(
    MemoryCopyEndpoint dst, MemoryCopyEndpoint src, uint64_t width, MemInfoSrc infoSrc, size_t height = 1);
void ReportAclMemcpy(void *dst, const void *src, size_t width, aclrtMemcpyKind kind, size_t dpitch = 0,
    size_t spitch = 0, size_t height = 1);
void ReportAutoMemcpy(void *dst, const void *src, size_t width, MemInfoSrc infoSrc, size_t dpitch = 0,
    size_t spitch = 0, size_t height = 1);
void RecordMemoryMapping(void *addr, uint64_t size, MemInfoSrc infoSrc);
void RecordMemoryUnmapping(void *addr, MemInfoSrc infoSrc);

/**
 * @brief 上报算子内存分配信息，kernelLaunch老接口
 * @param argsInfo 算子入参信息，用于获取 tensor 地址
 * @param opMemInfo 保存 tensor 地址和长度信息，长度信息在 rtSetException 接口中获取
 */
void ReportOpMallocInfo(const rtArgsEx_t * const argsInfo, KernelContext::OpMemInfo &opMemInfo);

/**
 * @brief 上报算子内存释放信息
 * @param opMemInfo tensor 地址和长度信息，opMemInfo 在 ReportOpMallocInfo 中完成地址和长度的组装
 */
void ReportOpFreeInfo(KernelContext::OpMemInfo &opMemInfo);

/**
 * @brief 上报算子内存分配信息，kernelLaunch新接口
 * @param launchArgs 算子入参信息，用于获取 tensor 地址
 * @param opMemInfo 保存 tensor 地址和长度信息，长度信息在 adump 接口中获取
 */
void ReportOpMallocInfo(const AclrtLaunchArgsInfo &launchArgs, OpMemInfo &opMemInfo);

/**
 * @brief 获取段信息中需要内存分配的段
 * @param headers 二进制的段信息，其中一些属性为 Alloc 的段需要进行内存分配
 */
std::vector<Elf64_Shdr> GetAllocSectionHeaders(std::map<std::string, Elf64_Shdr> &headers);

/**
 * @brief 上报段内存分配记录，表示二进制开始执行时需要占用一定内存
 * @param pcStartAddr 运行时基地址，二进制段在内存上的实际地址为 pcStartAddr + header.sh_addr
 * @param headers 要上报内存分配的段信息列表
 */
void ReportSectionsMalloc(uint64_t pcStartAddr, std::vector<Elf64_Shdr> const &headers);

/**
 * @brief 上报段内存释放记录，表示二进制执行结束后释放对应的段内存
 * @param pcStartAddr 运行时基地址，二进制段在内存上的实际地址为 pcStartAddr + header.sh_addr
 * @param headers 要上报内存释放的段信息列表
 */
void ReportSectionsFree(uint64_t pcStartAddr, std::vector<Elf64_Shdr> const &headers);

/**
 * @brief 上报 AscendC overflow 地址内存分配记录，防止算子执行结束时向该地址写入标志位时
 * 工具报告非法写
 */
void ReportOverflowMalloc(KernelContext::OpMemInfo const &opMemInfo);

/**
 * @brief 上报 AscendC overflow 地址内存释放记录
 */
void ReportOverflowFree(KernelContext::OpMemInfo &opMemInfo);

/**
 * @brief 通过驱动接口判断内存是否在 device 上
 */
bool IsMemoryOnDevice(void *ptr);
