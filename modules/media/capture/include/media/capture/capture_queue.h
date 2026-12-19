#pragma once
#include "media/media_buffer.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#include <variant>
#include <linux/videodev2.h>
#include "media/buffer_lease.h"
#include "media/linux/dmabuffer_pool.h"
#include "media/linux/cpu_mapping_pool.h"

enum class CaptureMemoryMode {
    CpuMapping,    // V4L2 MMAP allocation + CPU mapping
    DmaBufExport,  // V4L2 MMAP allocation + EXPBUF, without CPU mapping
    DmaHeapImport, // dma-heap allocation + V4L2 DMABUF import
};

/// @brief 封装V4L2缓冲区的生命周期管理类
class CaptureQueue final : public std::enable_shared_from_this<CaptureQueue> {
public:
    using ptrCpuMapping = std::shared_ptr<CpuMappingPool>;
    using ptrDmaBuf = std::shared_ptr<DmaBufPool>;
    using ptrDmaHeap = std::shared_ptr<DmaHeapPool>;
    /// @brief 缓冲区状态枚举
    enum class SlotState {
        Queued, ///< 通过 VIDIOC_QBUF 入队到内核
        Dequeued, ///< 已被 Dequeue 出队, 被消费者 BufferLease 持有
        InPool, ///< 消费者 BufferLease 已被释放, 等待重新入队
        Retired ///< 已被释放, 不再被使用
    };

    struct Slot {
        SlotState state{SlotState::InPool}; ///< 缓冲区状态
        int index{-1}; ///< 缓冲区索引
    };

    /// @brief 构造函数
    /// @param borrowed_fd 已打开的V4L2设备描述符
    /// @param buffer_type V4L2缓冲区类型（单平面或多平面）
    explicit CaptureQueue(int borrowed_fd, unsigned buffer_type, CaptureMemoryMode memory_mode = CaptureMemoryMode::CpuMapping, bool map_dma_to_cpu = false);
    ~CaptureQueue();
    CaptureQueue(const CaptureQueue&) = delete;
    CaptureQueue& operator=(const CaptureQueue&) = delete;

    /// @brief 请求 count 个缓冲区，每个缓冲区大小为 minimum_size 字节，全部 VIDIOC_QBUF 入队
    /// @param count 缓冲区数量
    /// @param minimum_size 缓冲区最小大小
    /// @param plane_geometry 各平面的几何信息（stride、size、rows）
    /// @param image_layout 各平面的图像布局信息（dma_buf 导出时有效）
    /// @param video_meta 视频元数据（如像素格式、宽度、高度等）
    /// @param memory_plane_sizes 各内存平面的大小（dma-heap 导入时有效）
    /// @return 0 成功，其他值 失败
    int Initialize(unsigned count, unsigned minimum_size, std::vector<PlaneGeometry> plane_geometry,
        std::vector<DmaBufImagePlaneLayout> image_layout = {}, VideoFrameMeta video_meta = {}, std::vector<uint32_t> memory_plane_sizes = {});

    /// @brief 从内核中出队一个已经填充视频数据的缓冲区
    /// @param buffer 出队的缓冲区描述（含 index/bytesused 等）
    /// @param lease 缓冲区租约指针（保活 + 归还）
    /// @param view 缓冲区 cpu 视图（CpuMapping 模式下有效）
    /// @param dma_frame 缓冲区 dma frame 指针（DMA 模式下有效）
    /// @return 0 成功，其他值 失败
    int Dequeue(v4l2_buffer& buffer, std::shared_ptr<BufferLease>& lease, MediaBufferView& view, std::shared_ptr<MediaFrame>* dma_frame = nullptr);

    /// @brief 遍历缓冲区，将所有 InPool 状态的缓冲区重新入队到内核
    /// @return 0 成功，其他值 失败
    int DrainReturns();

    /// @brief 释放所有缓冲区，将所有状态设置为 Retired
    /// @return 0 成功，其他值 失败
    int Retire() noexcept;

    /// @brief 获取用于唤醒消费者线程的事件文件描述符
    int WakeFd() const { return wake_fd_; }

    /// @brief 缓冲区数量
    unsigned Count() const { return static_cast<unsigned>(slots_.size()); }
    
    /// @brief 当前队列的代际号
    std::uint64_t Generation() const { return generation_; }

    /// @brief 是否有正在 QBUF 入队的缓冲区
    bool HasQueued() const;

private:

    /// @brief 释放缓冲区，BufferLease 析构时调用，通知 DrainReturns 线程重新入队该缓冲区
    void release(unsigned index, std::uint64_t generation) noexcept;
    const CaptureMemoryMode memory_mode_;
    int fd_;    ///< 已打开的V4L2设备描述符
    int wake_fd_{-1};    ///< 用于唤醒消费者线程的事件文件描述符
    const unsigned buffer_type_;    ///< V4L2缓冲区类型（单/多平面）
    const std::uint64_t generation_;    ///< 当前 capture_queue 的代际号
    mutable std::mutex mutex_;  ///< 缓冲区状态操作互斥锁
    bool active_{true}; ///< 是否运行中
    int error_{0};  ///< 最近一次操作的错误码

    struct MemoryPlane { uint64_t length; uint64_t mmap_offset; uint32_t object_index = 0; };
    std::vector<std::vector<MemoryPlane>> memory_planes_;    ///< 缓冲区内存平面信息
    std::vector<DmaBufImagePlaneLayout> image_layout_;    ///< dma-buf 导出时的平面布局
    VideoFrameMeta video_meta_;
    unsigned num_planes{0}; ///< 缓冲区平面数量
    // std::shared_ptr<CpuMappingPool> cpu_mapping_pool_; ///< CPU 映射池
    // std::shared_ptr<DmaBufPool> dma_buf_pool_; ///< dma-buf 导出池
    std::variant<ptrCpuMapping, ptrDmaBuf, ptrDmaHeap> pool_; ///< 缓冲区池
    std::vector<Slot> slots_; ///< 缓冲区状态结构体
    std::vector<PlaneGeometry> plane_geometry_; ///< 各平面几何信息

    ptrCpuMapping cpuMapping() { return std::get<ptrCpuMapping>(pool_); }
    ptrDmaBuf dmaBuf() { return std::get<ptrDmaBuf>(pool_); }
    ptrDmaHeap dmaHeap() { return std::get<ptrDmaHeap>(pool_); }


};
