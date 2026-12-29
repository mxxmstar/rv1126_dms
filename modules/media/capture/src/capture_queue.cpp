#include "media/capture/capture_queue.h"
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <system_error>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <array>
namespace {
std::atomic<std::uint64_t> next_generation{1};
int Ioctl(int fd, unsigned long command, void* argument) {
    int result;
    do { result = ::ioctl(fd, command, argument); } while (result < 0 && errno == EINTR);
    return result;
}
}
CaptureQueue::CaptureQueue(int fd, unsigned type, CaptureMemoryMode mode, bool map_dma_to_cpu)
    : memory_mode_(mode), fd_(fd), buffer_type_(type), generation_(next_generation.fetch_add(1)) {
    if (memory_mode_ == CaptureMemoryMode::DmaBufExport) {
        pool_ = std::make_shared<DmaBufPool>(fd, type, map_dma_to_cpu);
    } else if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
        // DMA Heap 导入模式下，需要指定 DMA Heap 节点
        pool_ = std::make_shared<DmaHeapPool>(DMA_HEAP_NODE, map_dma_to_cpu);
    } else if (memory_mode_ == CaptureMemoryMode::CpuMapping) {
        pool_ = std::make_shared<CpuMappingPool>();
    }
    wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd_ < 0) {
        throw std::system_error(errno, std::generic_category(), "queue eventfd");
    }
}

CaptureQueue::~CaptureQueue() {
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
    }
}

int CaptureQueue::Initialize(unsigned count, unsigned minimum_size, std::vector<PlaneGeometry> geometry, std::vector<DmaBufImagePlaneLayout> layout, VideoFrameMeta video_meta, std::vector<uint32_t> memory_plane_sizes) {
    const bool is_dma = memory_mode_ == CaptureMemoryMode::DmaBufExport || memory_mode_ == CaptureMemoryMode::DmaHeapImport;
    if (memory_mode_ != CaptureMemoryMode::CpuMapping && !is_dma) {
        return EOPNOTSUPP;
    }
    if (geometry.empty() || geometry.size() > VIDEO_MAX_PLANES ||  (is_dma &&
        (layout.empty() || video_meta.width <= 0 || video_meta.height <= 0 || (video_meta.pixel_format != PixelFormat::kNV12 && video_meta.pixel_format != PixelFormat::kNV21)))) {
        return EINVAL;
    }
    plane_geometry_ = std::move(geometry);
    image_layout_ = std::move(layout);
    video_meta_ = video_meta;

    if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
        if (memory_plane_sizes.size() != plane_geometry_.size()) return EINVAL;
        for (const auto size : memory_plane_sizes) {
            if (!size) return EINVAL;
        }
    }

    // 向驱动申请缓冲区
    v4l2_requestbuffers request{};
    request.type = buffer_type_;
    if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
        request.memory = V4L2_MEMORY_DMABUF;
    } else {
        request.memory = V4L2_MEMORY_MMAP;
    }
    request.count = count;
    if (Ioctl(fd_, VIDIOC_REQBUFS, &request) < 0) {
        return errno;
    }
    if (request.count < 2 || request.count > 64) {
        return EPROTO;
    }
    slots_.assign(request.count, Slot{SlotState::Retired, -1});
    memory_planes_.resize(request.count);

    // 初始化缓冲区
    const bool mplane = buffer_type_ == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    for (unsigned index = 0; index < request.count; ++index) {
        slots_[index].index = static_cast<int>(index);

        uint64_t total = 0;
        unsigned plane_count = 0;
        std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
        v4l2_buffer buffer{};
        buffer.type = buffer_type_;
        buffer.index = index;
        if (mplane) {
            buffer.length = VIDEO_MAX_PLANES;
            buffer.m.planes = planes.data();
        }
        if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
            // DMABUF 导入：无需 QUERYBUF / mem_offset，直接填 heap 分配好的 fd
            buffer.memory = V4L2_MEMORY_DMABUF;
            plane_count = static_cast<unsigned>(plane_geometry_.size());
            if (mplane) {
                buffer.length = plane_count;
            }
        } else {
            buffer.memory = V4L2_MEMORY_MMAP;
            if (Ioctl(fd_, VIDIOC_QUERYBUF, &buffer) < 0) {
                return errno;
            }
            plane_count = mplane ? buffer.length : 1;
            if (!plane_count || plane_count > VIDEO_MAX_PLANES || plane_count != plane_geometry_.size()) {
                return EPROTO;
            }
        }


        // 初始化缓冲区内存平面信息
        for (unsigned memory_plane_index = 0; memory_plane_index < plane_count; ++memory_plane_index) {
            uint32_t length = 0;
            uint32_t offset = 0;
            uint32_t object_index = 0;
            if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
                length = memory_plane_sizes[memory_plane_index];
                const int error = dmaHeap()->Allocate(index, memory_plane_index, length, kDmaBufModifierLinear, object_index);
                if (error) return error;
                const int imported_fd = dmaHeap()->ObjectFd(index, object_index);
                if (imported_fd < 0) return EPROTO;
                if (mplane) {
                    planes[memory_plane_index].length = length;
                    planes[memory_plane_index].m.fd = imported_fd;
                } else {
                    buffer.length = length;
                    buffer.m.fd = imported_fd;
                }
            } else {
                length = mplane ? planes[memory_plane_index].length : buffer.length;
                offset = mplane ? planes[memory_plane_index].m.mem_offset : buffer.m.offset;
            }

            if (!length) {
                return EPROTO;
            }
            memory_planes_[index].push_back({length, offset, object_index});
            total += length;
            int error = 0;
            if ((memory_mode_ == CaptureMemoryMode::DmaBufExport)) {
                uint32_t object_index;
                error = dmaBuf()->ExportFd(index, memory_plane_index, length, kDmaBufModifierLinear, object_index);
            } else if (memory_mode_ == CaptureMemoryMode::CpuMapping) {
                error = cpuMapping()->MapV4L2Buffer(fd_, index, plane_geometry_[memory_plane_index], length, offset);
            }
            if (error) {
                return error;
            }
        }
        if (total < minimum_size) {
            return EPROTO;
        }

        if (Ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
            return errno;
        }
        slots_[index].state = SlotState::Queued;
    }
    return 0;
}

int CaptureQueue::Dequeue(v4l2_buffer& buffer, std::shared_ptr<BufferLease>& lease, MediaBufferView& view, std::shared_ptr<MediaFrame>* dma_frame) {
    const bool is_dma_mode = memory_mode_ == CaptureMemoryMode::DmaBufExport || memory_mode_ == CaptureMemoryMode::DmaHeapImport;
    if (memory_mode_ != CaptureMemoryMode::CpuMapping && !is_dma_mode) {
        return EOPNOTSUPP;
    }
    if (is_dma_mode && !dma_frame) {
        return EINVAL;
    }
    const bool mplane = buffer_type_ == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
    buffer.type = buffer_type_;
    if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
        buffer.memory = V4L2_MEMORY_DMABUF;
    } else {
        buffer.memory = V4L2_MEMORY_MMAP;
    }
    if (mplane) {
        buffer.length = VIDEO_MAX_PLANES;
        buffer.m.planes = planes.data();
    }
    if (Ioctl(fd_, VIDIOC_DQBUF, &buffer) < 0) {
        return errno;
    }

    if (mplane) {
        buffer.m.planes = nullptr;  // 不再暴露栈局部指针
    }
    std::unique_lock<std::mutex> lock(mutex_);
    if (!active_ || buffer.index >= slots_.size() || slots_[buffer.index].state != SlotState::Queued) {
        return error_ = EPROTO;
    }
    slots_[buffer.index].state = SlotState::Dequeued;
    const auto invalid = [&]() {
        slots_[buffer.index].state = SlotState::InPool;
        return EPROTO;
    };

    // 检查缓冲区平面数量是否匹配
    const auto& memory = memory_planes_[buffer.index];
    const auto plane_count = mplane ? buffer.length : 1;
    if (plane_count != memory.size()) {
        return invalid();
    }

    // 缓冲区 data_offset 和 bytesused
    std::vector<DmaBufPayload> payloads;
    std::vector<MediaPlaneView> views;
    for (unsigned i = 0; i < plane_count; ++i) {
        uint64_t offset = mplane ? planes[i].data_offset : 0;
        uint64_t used = mplane ? planes[i].bytesused : buffer.bytesused;
        if (offset > used || used > memory[i].length) {
            return invalid();
        }
        payloads.push_back({offset, used});
        if (memory_mode_ == CaptureMemoryMode::CpuMapping) {
            const auto& mapped = cpuMapping()->At(buffer.index)[i];
            views.emplace_back(mapped.data + offset, static_cast<std::size_t>(used - offset), plane_geometry_[i]);
        }
    }

    // 创建 buffer lease
    try {
        auto owner = std::visit([](const auto& pool) -> std::shared_ptr<const void> { return pool; }, pool_);
        auto* raw = new BufferLease(std::move(owner),
            [queue = shared_from_this(), index = buffer.index, generation = generation_]() noexcept {
                queue->release(index, generation);
            });
        lock.unlock();
        lease.reset(raw);
        if (is_dma_mode) {
            std::string error;
            std::shared_ptr<MediaFrame> frame;
            if (memory_mode_ == CaptureMemoryMode::DmaBufExport) {
                frame = dmaBuf()->CreateFrame(buffer.index, video_meta_, image_layout_, payloads, lease, error);
            } else {
                frame = dmaHeap()->CreateFrame(buffer.index, video_meta_, image_layout_, payloads, lease, error);
            }
            if (!frame) {
                std::fprintf(stderr, "Invalid DMA-BUF layout: %s\n", error.c_str());
                lease.reset(); return EPROTO;
            }
            *dma_frame = std::move(frame);
            view = {};
        } else if (memory_mode_ == CaptureMemoryMode::CpuMapping) {
            view = MediaBufferView::FromPlanes(std::move(views), lease);
        }
    } catch (...) {
        if (lock.owns_lock()) slots_[buffer.index].state = SlotState::InPool;
        throw;
    }
    return 0;
}

void CaptureQueue::release(unsigned index, std::uint64_t generation) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_ || generation != generation_ || index >= slots_.size() || slots_[index].state != SlotState::Dequeued) {
        return;
    }
    slots_[index].state = SlotState::InPool;
    const std::uint64_t one = 1;
    ssize_t result;
    do {
        // 唤醒 DrainReturns 的线程
        result = ::write(wake_fd_, &one, sizeof(one));
    } while (result < 0 && errno == EINTR);
    if (result < 0 && errno != EAGAIN) {
        error_ = errno;
    }
}

int CaptureQueue::DrainReturns() {
    std::uint64_t value;
    ssize_t result;
    do {
        result = ::read(wake_fd_, &value, sizeof(value));   // 有数可读说明有新的归还请求
    } while (result < 0 && errno == EINTR);
    std::lock_guard<std::mutex> lock(mutex_);
    if (error_) {
        return error_;
    }
    if (!active_) {
        return ECANCELED;
    }

    // 遍历所有缓冲区，将被释放的缓冲区重新入队
    const bool is_mplane = (buffer_type_ == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE);
    for (unsigned index = 0; index < slots_.size(); ++index) {
        if (slots_[index].state != SlotState::InPool) {
            continue;
        }

        const auto& frame_planes = memory_planes_[index];
        std::array<v4l2_plane, VIDEO_MAX_PLANES> planes{};
        v4l2_buffer buffer{};
        buffer.type = buffer_type_;
        if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
            buffer.memory = V4L2_MEMORY_DMABUF;
        } else {
            buffer.memory   = V4L2_MEMORY_MMAP;
        }
        buffer.index    = index;
        if (is_mplane) {
            uint32_t plane_count = static_cast<uint32_t>(frame_planes.size());
            buffer.length = plane_count;
            for (unsigned plane_index = 0; plane_index < plane_count; ++plane_index) {
                planes[plane_index].length = static_cast<__u32>(frame_planes[plane_index].length);
                if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
                    planes[plane_index].m.fd = dmaHeap()->ObjectFd(index, frame_planes[plane_index].object_index);
                    if (planes[plane_index].m.fd < 0) return error_ = EPROTO;
                } else {
                    planes[plane_index].m.mem_offset = frame_planes[plane_index].mmap_offset;
                }
            }
            buffer.m.planes = planes.data();
        } else {
            buffer.length = static_cast<__u32>(frame_planes[0].length);
            if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
                buffer.m.fd = dmaHeap()->ObjectFd(index, frame_planes[0].object_index);
                if (buffer.m.fd < 0) return error_ = EPROTO;
            }
        }

        if (Ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
            return error_ = errno;
        }
        slots_[index].state = SlotState::Queued;
    }
    return 0;
}

bool CaptureQueue::HasQueued() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& state : slots_) {
        if (state.state == SlotState::Queued) return true;
    }
    return false;
}

int CaptureQueue::Retire() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_) {
        return 0;
    }
    active_ = false;
    for (auto& state : slots_) {
        state.state = SlotState::Retired;
    }
    pool_ = ptrCpuMapping{};
    if (memory_mode_ == CaptureMemoryMode::DmaBufExport) {
        // MPP 驱动可能仍持有导出的 DMA-BUF，REQBUFS(0) 会返回 EBUSY。
        // 调用者随后关闭 V4L2 fd，驱动释放队列，DMA-BUF 按引用计数回收。
        fd_ = -1;
        return 0;
    }
    v4l2_requestbuffers request{};
    request.type = buffer_type_;
    if (memory_mode_ == CaptureMemoryMode::DmaHeapImport) {
        request.memory = V4L2_MEMORY_DMABUF;
    } else {
        request.memory   = V4L2_MEMORY_MMAP;
    }
    const int error = Ioctl(fd_, VIDIOC_REQBUFS, &request) < 0 ? errno : 0;
    fd_ = -1;
    return error;
}
