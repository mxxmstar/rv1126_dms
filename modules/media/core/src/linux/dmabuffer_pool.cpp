#include "media/linux/dmabuffer_pool.h"
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <cerrno>
#include <limits>
#if __has_include(<linux/dma-heap.h>)
#include <linux/dma-heap.h>
#endif
#include <unistd.h>
#include <cstring>

namespace {
constexpr uint32_t kUnexported = std::numeric_limits<uint32_t>::max();

}

DmaBufPool::DmaBufPool(int fd, uint32_t type, bool map_cpu)
    : DmaBufPool(fd, type, map_cpu ? DmaBufCpuAccess::ReadOnly : DmaBufCpuAccess::None) {}

DmaBufPool::DmaBufPool(int fd, uint32_t type, DmaBufCpuAccess access)
    : cpu_access_(access), v4l2_fd_(fd), buffer_type_(type) {}

int DmaBufPool::ExportFd(unsigned buffer_index, unsigned memory_plane_index, uint64_t size, uint64_t modifier, uint32_t& object_index) {
    if (v4l2_fd_ < 0 || !size || memory_plane_index >= VIDEO_MAX_PLANES ||
        (buffer_type_ != V4L2_BUF_TYPE_VIDEO_CAPTURE && buffer_type_ != V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE) ||
        (buffer_type_ == V4L2_BUF_TYPE_VIDEO_CAPTURE && memory_plane_index != 0)) return EINVAL;

    // 扩展
    if (buffer_index >= buffers_.size()) {
        buffers_.resize(std::size_t(buffer_index) + 1);
    }
    auto& slot = buffers_[buffer_index];
    if (memory_plane_index >= slot.memory_plane_to_object.size()) {
        slot.memory_plane_to_object.resize(memory_plane_index + 1, kUnexported);
    }
    if (slot.memory_plane_to_object[memory_plane_index] != kUnexported) {
        return EALREADY;
    }
    slot.objects.reserve(slot.objects.size() + 1);

    // 导出文件描述符
    v4l2_exportbuffer exp{};
    exp.type = buffer_type_;
    exp.index = buffer_index;
    exp.plane = memory_plane_index;
    exp.flags = O_CLOEXEC | O_RDWR;
    int result;
    do {
        result = ::ioctl(v4l2_fd_, VIDIOC_EXPBUF, &exp);
    } while (result < 0 && errno == EINTR);
    if (result < 0) return errno;

    // 转移 fd
    auto fd = DmaBufFd::Adopt(exp.fd);
    if (!fd) {
        return EPROTO;
    }

    // 记录对象
    object_index = static_cast<uint32_t>(slot.objects.size());
    slot.objects.push_back({std::move(fd), size, modifier});
    slot.memory_plane_to_object[memory_plane_index] = object_index;
    return 0;
}
std::shared_ptr<const DmaBufferView> DmaBufPool::CreateView(unsigned buffer_index, uint32_t fourcc, const std::vector<DmaBufImagePlaneLayout>& layouts,
    const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) const {
    if (buffer_index >= buffers_.size()) {
        error = "buffer index out of range";
        return {};
    }
    return DmaBufferView::createView(fourcc, buffers_[buffer_index].objects, buffers_[buffer_index].memory_plane_to_object, layouts, payloads, std::move(lease), error);
}


std::shared_ptr<MediaFrame> DmaBufPool::CreateFrame(unsigned buffer_index, VideoFrameMeta meta, const std::vector<DmaBufImagePlaneLayout>& layouts,
    const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) const {
    const uint32_t fourcc = meta.pixel_format == PixelFormat::kNV12 ? kDmaBufFormatNV12 : meta.pixel_format == PixelFormat::kNV21 ? kDmaBufFormatNV21 : 0;
    auto storage = CreateView(buffer_index, fourcc, layouts, payloads, std::move(lease), error);
    if (!storage) return {};
    auto frame = DmaBufferView::CreateMediaFrame(meta, std::move(storage), error);
    if (!frame) return {};
    if (CpuMappingEnabled()) {
        auto view = cpu_access_ == DmaBufCpuAccess::ReadWrite
            ? frame->MapReadWrite(error)
            : frame->MapReadOnly(error);
        if (!view) return {};
        frame->view = std::move(*view);
    }
    return frame;
}



DmaHeapPool::DmaHeapPool(const char* path, bool map_cpu)
    : DmaHeapPool(path, map_cpu ? DmaBufCpuAccess::ReadOnly : DmaBufCpuAccess::None) {}

DmaHeapPool::DmaHeapPool(const char* path, DmaBufCpuAccess access)
    : path_(path ? path : ""), cpu_access_(access) {}

int DmaHeapPool::Allocate(unsigned buffer_index, unsigned memory_plane_index, uint64_t allocation_size, uint64_t modifier, uint32_t& object_index) {
    if (!allocation_size || memory_plane_index >= VIDEO_MAX_PLANES) return EINVAL;
    if (buffer_index >= buffers_.size()) {
        buffers_.resize(std::size_t(buffer_index) + 1);
    }

    auto& slot = buffers_[buffer_index];
    if (memory_plane_index >= slot.memory_plane_to_object.size()) {
        slot.memory_plane_to_object.resize(memory_plane_index + 1, kUnexported);
    }
    if (slot.memory_plane_to_object[memory_plane_index] != kUnexported) {
        return EALREADY;
    }

    const int fd = allocate(allocation_size);
    if (fd < 0) return -fd;
    object_index = static_cast<uint32_t>(slot.objects.size());
    slot.objects.push_back({DmaBufFd::Adopt(fd), allocation_size, modifier});
    slot.memory_plane_to_object[memory_plane_index] = object_index;
    return 0;
}


int DmaHeapPool::ObjectFd(unsigned buffer_index, unsigned object_index) const {
    if (buffer_index >= buffers_.size() || object_index >= buffers_[buffer_index].objects.size()) {
        return -1;
    }
    return buffers_[buffer_index].objects[object_index].fd->Get();
}

std::shared_ptr<const DmaBufferView> DmaHeapPool::CreateView(unsigned buffer_index, uint32_t fourcc, const std::vector<DmaBufImagePlaneLayout>& layouts,
    const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) const {
    if (buffer_index >= buffers_.size()) {
        error = "buffer index out of range";
        return {};
    }
    return DmaBufferView::createView(fourcc, buffers_[buffer_index].objects, buffers_[buffer_index].memory_plane_to_object, layouts, payloads, std::move(lease), error);
}


std::shared_ptr<MediaFrame> DmaHeapPool::CreateFrame(unsigned buffer_index, VideoFrameMeta meta, const std::vector<DmaBufImagePlaneLayout>& layouts,
    const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) const {
    const uint32_t fourcc = meta.pixel_format == PixelFormat::kNV12 ? kDmaBufFormatNV12 : meta.pixel_format == PixelFormat::kNV21 ? kDmaBufFormatNV21 : 0;
    auto storage = CreateView(buffer_index, fourcc, layouts, payloads, std::move(lease), error);
    if (!storage) return {};
    auto frame = DmaBufferView::CreateMediaFrame(meta, std::move(storage), error);
    if (!frame) return {};
    if (CpuMappingEnabled()) {
        auto view = cpu_access_ == DmaBufCpuAccess::ReadWrite
            ? frame->MapReadWrite(error)
            : frame->MapReadOnly(error);
        if (!view) return {};
        frame->view = std::move(*view);
    }
    return frame;
}

int DmaHeapPool::allocate(uint64_t size) {
#ifdef DMA_HEAP_IOCTL_ALLOC
    const int fd = ::open(path_.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;

    dma_heap_allocation_data data{};
    data.len = size;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    int ret;
    do { ret = ::ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &data); } while (ret < 0 && errno == EINTR);
    const int allocation_errno = errno;
    ::close(fd);
    return ret < 0 ? -allocation_errno : static_cast<int>(data.fd);
#else
    (void)size;
    return -EOPNOTSUPP;
#endif
}
