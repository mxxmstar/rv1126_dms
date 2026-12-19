#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <utility>
#include "media/media_buffer.h"

/// @brief CPU 映射的 RAII 容器
/// @note 管理内核 buf 映射的生命周期管理；不保活内核 buf
class CpuMappingPool final {
public:
    CpuMappingPool() = default;
    ~CpuMappingPool() noexcept;
    CpuMappingPool(const CpuMappingPool&) = delete;
    CpuMappingPool& operator=(const CpuMappingPool&) = delete;

    /// @brief 映射 V4L2 内核 buf 到用户空间
    /// @param fd 文件描述符
    /// @param index 映射索引
    /// @param plane_index 平面索引
    /// @param length 映射长度
    /// @param offset 映射偏移量
    /// @return 映射成功时返回 0，失败时返回正 errno
    int MapV4L2Buffer(int fd, unsigned index, PlaneGeometry plane_geometry, std::size_t length, std::uint32_t offset);

    // /// @brief 重置映射池
    // /// @param count 映射槽位数量
    // void ResizeSlots(std::size_t count);

    /// @brief 获取映射的平面视图
    /// @param index 映射索引
    /// @return 映射的平面视图
    /// @note 映射的平面视图是临时的，不能用于后续的内存操作
    const std::vector<MediaPlaneView>& At(unsigned index) const;

    /// @brief 设置释放回调
    void SetReleaseCallback(std::function<void()> callback) noexcept {
        release_ = std::move(callback);
    }
private:
    std::vector<std::vector<MediaPlaneView>> pool_;
    std::function<void()> release_;
};
