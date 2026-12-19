#pragma once
#include "dmabuffer.h"

#define DMA_HEAP_NODE "/dev/dma_heap/system"

class DmaBufPool final {
public:
    DmaBufPool(int borrowed_v4l2_fd, uint32_t buffer_type, bool map_cpu = false);
    bool CpuMappingEnabled() const noexcept { return cpu_access_ != DmaBufCpuAccess::None; }
    DmaBufCpuAccess CpuAccess() const noexcept { return cpu_access_; }
    DmaBufPool(int borrowed_v4l2_fd, uint32_t buffer_type, DmaBufCpuAccess cpu_access);
    DmaBufPool(const DmaBufPool&) = delete;
    DmaBufPool& operator=(const DmaBufPool&) = delete;

    /// @brief 导出一个 V4L2 MEMORY 平面的 DMA-BUF 文件描述符, 并登记 [内存平面索引] 到 [对象索引]
    /// @note 只管导出 fd + 建立平面->对象映射,不负责图像平面在对象中的布局
    /// @param buffer_index 缓冲区索引
    /// @param memory_plane_index 内存平面索引
    /// @param allocation_size 平面大小，包含 padding
    /// @param modifier fourcc 格式的平面格式描述
    /// @param object_index 导出的 DMA-BUF 文件描述符索引
    /// @return 0 成功，其他值 失败
    int ExportFd(unsigned buffer_index, unsigned memory_plane_index, uint64_t allocation_size, uint64_t modifier, uint32_t& object_index);

    /// @brief 创建一个 DMA-BUF 视图
    /// @param buffer_index 缓冲区索引
    /// @param drm_fourcc 四字符 DRM 格式
    /// @param image_planes 图像平面布局
    /// @param payloads 每帧的数据布局，包含 data_offset 和 bytes_used
    /// @param producer_lease 生产者租约
    /// @param error 错误信息
    /// @return DMA-BUF 视图
    /// @note 使用布局和载荷来计算图像平面视图的偏移量和大小
    std::shared_ptr<const DmaBufferView> CreateView(unsigned buffer_index, uint32_t drm_fourcc, const std::vector<DmaBufImagePlaneLayout>& image_planes,
        const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> producer_lease, std::string& error) const;

    /// @brief 创建一个 DMA-BUF 帧
    /// @param buffer_index 缓冲区索引
    /// @param meta 帧元数据
    /// @param image_planes 图像平面布局
    /// @param payloads 数据布局
    /// @param producer_lease 生产者租约
    /// @param error 错误信息
    /// @return DMA-BUF 帧
    std::shared_ptr<MediaFrame> CreateFrame(unsigned buffer_index, VideoFrameMeta meta, const std::vector<DmaBufImagePlaneLayout>& image_planes,
        const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> producer_lease, std::string& error) const;

    std::size_t Size() const noexcept { return buffers_.size(); }
private:
    struct Slot {
        std::vector<DmaBufObject> objects;  ///< DMA-BUF 内存描述对象
        std::vector<uint32_t> memory_plane_to_object;   ///< 内存平面索引到对象索引的映射（未导出时为 kUnexported）
    };
    const DmaBufCpuAccess cpu_access_;
    int v4l2_fd_; // borrowed, used only during ExportFd
    uint32_t buffer_type_;
    std::vector<Slot> buffers_;
};





class DmaHeapPool final {
public:
    explicit DmaHeapPool(const char* path, bool map_cpu = false);
    DmaHeapPool(const char* path, DmaBufCpuAccess cpu_access);
    ~DmaHeapPool() = default;
    DmaHeapPool(const DmaHeapPool&) = delete;
    DmaHeapPool& operator=(const DmaHeapPool&) = delete;

    bool CpuMappingEnabled() const noexcept { return cpu_access_ != DmaBufCpuAccess::None; }
    DmaBufCpuAccess CpuAccess() const noexcept { return cpu_access_; }

    /// @brief 分配 DMA-HEAP 对象
    /// @param buffer_index 缓冲区索引
    /// @param memory_plane_index 内存平面索引
    /// @param allocation_size 平面大小，包含 padding
    /// @param modifier fourcc 格式的平面格式描述
    /// @param object_index 分配的对象索引
    /// @return 0 成功，其他值 失败
    int Allocate(unsigned buffer_index, unsigned memory_plane_index, uint64_t allocation_size, uint64_t modifier, uint32_t& object_index);

    /// @brief 获取 DMA-BUF 文件描述符
    /// @param buffer_index 缓冲区索引
    /// @param object_index 对象索引（Allocate 返回值，不是内存平面索引）
    /// @return DMA-BUF 文件描述符
    int ObjectFd(unsigned buffer_index, unsigned object_index) const;

    /// @brief 创建一个 DMA-BUF 视图
    /// @param buffer_index 缓冲区索引
    /// @param drm_fourcc 四字符 DRM 格式
    /// @param image_planes 图像平面布局
    /// @param payloads 每帧的数据布局，包含 data_offset 和 bytes_used
    /// @param producer_lease 生产者租约
    /// @param error 错误信息
    /// @return DMA-BUF 视图
    /// @note 使用布局和载荷来计算图像平面视图的偏移量和大小
    std::shared_ptr<const DmaBufferView> CreateView(unsigned buffer_index, uint32_t drm_fourcc, const std::vector<DmaBufImagePlaneLayout>& image_planes,
        const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> producer_lease, std::string& error) const;

    /// @brief 创建一个 DMA-BUF 帧
    /// @param buffer_index 缓冲区索引
    /// @param meta 帧元数据
    /// @param image_planes 图像平面布局
    /// @param payloads 数据布局
    /// @param producer_lease 生产者租约
    /// @param error 错误信息
    /// @return DMA-BUF 帧
    std::shared_ptr<MediaFrame> CreateFrame(unsigned buffer_index, VideoFrameMeta meta, const std::vector<DmaBufImagePlaneLayout>& image_planes,
        const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> producer_lease, std::string& error) const;

    std::size_t Size() const noexcept { return buffers_.size(); }

private:
    struct Slot {
        std::vector<DmaBufObject> objects;  ///< DMA-BUF 内存描述对象
        std::vector<uint32_t> memory_plane_to_object;   ///< 内存平面索引到对象索引的映射（未导出时为 kUnexported）
    };

    /// @brief 从 DMA-HEAP 分配内存描述符
    /// @param size 内存大小，包含 padding
    /// @param error 错误信息
    /// @return DMA-BUF 文件描述符
    int allocate(uint64_t size);
    const std::string path_;
    const DmaBufCpuAccess cpu_access_;
    std::vector<Slot> buffers_;
};
