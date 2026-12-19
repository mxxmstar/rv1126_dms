#include "media/linux/dmabuffer.h"
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits>
#include <cerrno>
#include <cstring>
#include <functional>
#include <vector>
#include <memory>

std::shared_ptr<const DmaBufFd> DmaBufFd::Duplicate(int borrowed_fd) {
    if (borrowed_fd < 0) return {};
    // 复制一个 fd，指向 borrowed_fd 所指向的 DMA-BUF 对象
    const int fd = fcntl(borrowed_fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) return {};
    return Adopt(fd);
}

std::shared_ptr<const DmaBufFd> DmaBufFd::Adopt(int fd) {
    if (fd < 0) return {};
    DmaBufFd* owned;
    try {
        owned = new DmaBufFd(fd);
    }
    catch (...) {
        close(fd);
        throw;
    }
    return std::shared_ptr<const DmaBufFd>(owned);
}

DmaBufFd::~DmaBufFd() {
    if (fd_ >= 0) close(fd_);
}

std::shared_ptr<const DmaBufferView> DmaBufferView::Create(uint32_t fourcc, std::vector<DmaBufObject> objects,
    std::vector<DmaBufPlaneView> planes, std::shared_ptr<const void> lease, std::string& error) {
    error.clear();
    const auto fail = [&](const char* text) -> std::shared_ptr<const DmaBufferView> {
        error = text;
        return {};
    };
    if (!fourcc || objects.empty() || objects.size() > 4 || planes.empty() || planes.size() > 4) {
        return fail("DMA-BUF requires a fourcc and 1..4 objects/planes");
    }
    if (lease.use_count() == 0) {
        return fail("DMA-BUF requires a producer lease");
    }
    for (const auto& object : objects) {
        if (!object.fd || object.fd->Get() < 0 || !object.size) {
            return fail("Invalid DMA-BUF object fd/size");
        }
    }
    for (const auto& plane : planes) {
        if (plane.object_index >= objects.size() || !plane.size || !plane.pitch || !plane.allocated_rows) {
            return fail("Invalid DMA-BUF plane index/geometry");
        }
        const auto& object = objects[plane.object_index];
        if (plane.offset > object.size || plane.size > object.size - plane.offset) {
            return fail("DMA-BUF plane exceeds object extent");
        }
        if (object.modifier == kDmaBufModifierLinear &&
            uint64_t(plane.pitch) * plane.allocated_rows > plane.size) {
            return fail("Linear DMA-BUF plane is smaller than its pitch/rows");
        }
    }
    auto frame = std::shared_ptr<DmaBufferView>(new DmaBufferView);
    frame->fourcc_ = fourcc;
    frame->objects_ = std::move(objects);
    frame->planes_ = std::move(planes);
    frame->lease_ = std::move(lease);
    return frame;
}

namespace {
/// @brief 校验视频帧类型和 dma-buf 的描述是否匹配
/// @param meta 视频帧元数据
/// @param storage DMA-BUF 存储视图
/// @param error 错误信息
/// @return 是否匹配
bool ValidateVideoLayout(VideoFrameMeta meta, const DmaBufferView& storage, std::string& error) {
    error.clear();
    const auto fail = [&](const char* text) {
        error = text;
        return false;
    };
    if (meta.width <= 0 || meta.height <= 0 || (meta.width & 1) || (meta.height & 1)) {
        return fail("DMA-BUF NV12/NV21 requires positive even dimensions");
    }
    const uint32_t fourcc = meta.pixel_format == PixelFormat::kNV12 ? kDmaBufFormatNV12 :
                            meta.pixel_format == PixelFormat::kNV21 ? kDmaBufFormatNV21 : 0;
    if (!fourcc || fourcc != storage.Fourcc() || storage.Planes().size() != 2) {
        return fail("DMA-BUF format/plane count does not match NV12/NV21 metadata");
    }
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& p = storage.Planes()[i];
        const auto& object = storage.Objects()[p.object_index];
        if (object.modifier != kDmaBufModifierLinear ||
            p.pitch < static_cast<uint32_t>(meta.width) ||
            p.allocated_rows < static_cast<uint32_t>(i == 0 ? meta.height : meta.height / 2)) {
            return fail("DMA-BUF requires linear layout with sufficient pitch and allocated rows");
        }
    }
    const auto& a = storage.Planes()[0];    // Y 平面
    const auto& b = storage.Planes()[1];    // UV 平面
    if (a.object_index == b.object_index && a.offset < b.offset + b.size && b.offset < a.offset + a.size) {
        return fail("NV12/NV21 planes overlap in the same DMA-BUF object");
    }
    return true;
}
} // namespace

std::shared_ptr<MediaFrame> DmaBufferView::CreateMediaFrame(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error) {
    if (!storage) {
        error = "DMA-BUF storage is missing";
        return {};
    }
    if (!ValidateVideoLayout(meta, *storage, error)) return {};
    auto frame = std::make_shared<MediaFrame>();
    frame->type = MediaType::VIDEO;
    frame->meta = meta;
    frame->dmabuf = std::move(storage);
    return frame;
}

std::shared_ptr<const DmaBufferView> DmaBufferView::createView(uint32_t fourcc, std::vector<DmaBufObject> objects,
    const std::vector<uint32_t>& memory_plane_to_object, const std::vector<DmaBufImagePlaneLayout>& layouts,
    const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) {

    error.clear();
    const auto fail = [&](const char* text) -> std::shared_ptr<const DmaBufferView> {
        error = text;
        return {};
    };

    if (layouts.empty()) {
        return fail("Missing exported slot/image layout");
    }

    // 无映射表时，对象数量必须与载荷数量相同
    // 有映射表时，映射表数量必须与载荷数量相同，因为多个内存平面可以映射到同一个对象（共享 fd），但是每个对象只能被一个载荷引用
    if (objects.empty() || payloads.empty() ||
        (memory_plane_to_object.empty() ? objects.size() != payloads.size() : memory_plane_to_object.size() != payloads.size())) {
        return fail("Invalid DMA-BUF payload/mapping count");
    }
    const auto object_index = [&](std::size_t memory_plane) -> uint32_t {
        return memory_plane_to_object.empty() ? static_cast<uint32_t>(memory_plane) : memory_plane_to_object[memory_plane];
    };

    // 校验内存平面是否已导出且校验载荷是否有效
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        const auto index = object_index(i);
        if (index >= objects.size()) {
            return fail("Memory plane has not been exported");
        }
        const auto& object = objects[index];
        if (payloads[i].data_offset > payloads[i].bytes_used || payloads[i].bytes_used > object.size) {
            return fail("Invalid DMA-BUF payload extent");
        }
    }

    // 构造每个图像平面
    std::vector<DmaBufPlaneView> planes;
    for (const auto& l : layouts) {
        if (l.memory_plane_index >= payloads.size()) {
            return fail("Invalid memory-plane reference");
        }
        const auto& p = payloads[l.memory_plane_index];
        const auto& g = l.geometry;
        if (g.stride <= 0 || uint64_t(g.stride) > UINT32_MAX || !g.rows || !g.row_bytes ||
            g.row_bytes > uint64_t(g.stride) || g.rows > l.allocated_rows || uint64_t(g.stride) * l.allocated_rows > l.size) {
            return fail("Invalid image-plane geometry");
        }
        const auto available = p.bytes_used - p.data_offset;    // 平面有效字节数
        if (l.offset_in_payload > available || g.row_bytes > available - l.offset_in_payload ||
            g.rows - 1 > (available - l.offset_in_payload - g.row_bytes) / uint64_t(g.stride)) {    // 最后一行可能不足 g.row_bytes 字节
            return fail("Truncated image-plane payload");
        }

        const auto capacity = objects[object_index(l.memory_plane_index)].size;    // 内存块对象的总大小，单位字节
        if (l.offset_in_payload > capacity - p.data_offset) {
            return fail("Image-plane offset exceeds object");
        }
        const auto offset = p.data_offset + l.offset_in_payload;     // v4l2驱动的data_offset + 图像平面在内存平面偏移量
        if (l.size > capacity - offset) {
            return fail("Image-plane allocation exceeds object");
        }
        planes.push_back({object_index(l.memory_plane_index), offset, l.size, static_cast<uint32_t>(g.stride), l.allocated_rows});
    }
    return DmaBufferView::Create(fourcc, std::move(objects), std::move(planes), std::move(lease), error);
}

// std::shared_ptr<MediaFrame> DmaBufferView::createFrame(VideoFrameMeta meta, std::vector<DmaBufObject> objects, const std::vector<uint32_t>& memory_plane_to_object,
//     const std::vector<DmaBufImagePlaneLayout>& layouts, const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error) {
//     const uint32_t fourcc = meta.pixel_format == PixelFormat::kNV12 ? kDmaBufFormatNV12 : meta.pixel_format == PixelFormat::kNV21 ? kDmaBufFormatNV21 : 0;
//     auto storage = DmaBufferView::createView(fourcc, objects, memory_plane_to_object, layouts, payloads, std::move(lease), error);
//     if (!storage) return {};
//     return CreateMediaFrame(meta, std::move(storage), error);
// }

namespace {
/// @brief  DMA-BUF 缓存同步
int SyncDmaBuf(int fd, uint64_t phase, uint64_t access) noexcept {
    dma_buf_sync sync{};
    sync.flags = phase | access;
    int result;
    do {
        result = ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (result < 0 && (errno == EINTR || errno == EAGAIN));
    return result;
}
class DmaBufCpuMapping final {
public:
    DmaBufCpuMapping(std::shared_ptr<const DmaBufferView> storage, bool writable)
        : storage_(std::move(storage)), access_(writable ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ),
          protection_(PROT_READ | (writable ? PROT_WRITE : 0)) {}
    DmaBufCpuMapping(const DmaBufCpuMapping&) = delete;
    DmaBufCpuMapping& operator=(const DmaBufCpuMapping&) = delete;
    ~DmaBufCpuMapping() noexcept {
        for (auto it = mappings_.rbegin(); it != mappings_.rend(); ++it) {
            SyncDmaBuf(it->fd, DMA_BUF_SYNC_END, access_);
            ::munmap(it->address, it->length);
        }
        if (release_) release_();
    }
    void SetReleaseCallback(std::function<void()> release) noexcept {
        release_ = std::move(release);
    }

    /// @brief  映射DMA-BUF对象到CPU内存
    int MapObject(int fd, std::size_t length) {
        mappings_.reserve(mappings_.size() + 1);
        void* address = ::mmap(nullptr, length, protection_, MAP_SHARED, fd, 0);
        if (address == MAP_FAILED) return errno;
        if (SyncDmaBuf(fd, DMA_BUF_SYNC_START, access_) < 0) {
            const int error = errno;
            ::munmap(address, length); return error;
        }
        mappings_.push_back({address, length, fd});
        return 0;
    }
    const uint8_t* ObjectData(std::size_t index) const {
        return static_cast<const uint8_t*>(mappings_.at(index).address);
    }
private:
    struct Mapping { void* address; std::size_t length; int fd; };
    std::shared_ptr<const DmaBufferView> storage_;  ///< 持有DMA-BUF视图的智能指针，保证所有对象fd和生产者租约的生命周期
    const uint64_t access_;
    const int protection_;
    std::vector<Mapping> mappings_;
    std::function<void()> release_;
};
}

std::optional<MediaBufferView> DmaBufferView::mapStorage(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, DmaBufCpuAccess access, std::string& error) {
    error.clear();
    if (!storage) {
        error = "CPU mapping requires the owning DMA-BUF storage handle";
        return std::nullopt;
    }
    if (!ValidateVideoLayout(meta, *storage, error)) return std::nullopt;
    for (const auto& object : storage->Objects()) {
        if (object.modifier != kDmaBufModifierLinear || object.size > static_cast<uint64_t>(std::numeric_limits<std::ptrdiff_t>::max())) {
            error = "CPU mapping requires linear, addressable DMA-BUF objects";
            return std::nullopt;
        }
    }

    // 创建DMA-BUF读取映射
    auto mapping = std::make_shared<DmaBufCpuMapping>(storage, access == DmaBufCpuAccess::ReadWrite);
    std::function<void()> release = [storage] { storage->cpu_mapping_active_.store(false); };
    bool expected = false;
    if (!storage->cpu_mapping_active_.compare_exchange_strong(expected, true)) {
        error = "CPU mapping already active; share the existing view";
        return std::nullopt;
    }
    mapping->SetReleaseCallback(std::move(release));

    // 映射所有DMA-BUF对象到CPU内存
    for (const auto& object : storage->Objects()) {
        const auto length = static_cast<std::size_t>(object.size);
        if (const int result = mapping->MapObject(object.fd->Get(), length)) {
            error = std::string("DMA-BUF CPU mapping: ") + std::strerror(result);
            return std::nullopt;
        }
    }

    // 创建图像平面视图
    std::vector<MediaPlaneView> views;
    views.reserve(storage->Planes().size());
    for (std::size_t i = 0; i < storage->Planes().size(); ++i) {
        const auto& plane = storage->Planes()[i];
        const auto* base = mapping->ObjectData(plane.object_index);
        views.emplace_back(base + plane.offset, static_cast<std::size_t>(plane.size),
            PlaneGeometry{static_cast<std::ptrdiff_t>(plane.pitch),
                static_cast<std::size_t>(meta.width),
                static_cast<std::size_t>(i == 0 ? meta.height : meta.height / 2)});
    }
    auto view = MediaBufferView::FromPlanes(std::move(views), std::move(mapping));
    view.writable_ = access == DmaBufCpuAccess::ReadWrite;
    return view;
}

std::optional<MediaBufferView> DmaBufferView::MapStorageReadOnly(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error) {
    return mapStorage(meta, std::move(storage), DmaBufCpuAccess::ReadOnly, error);
}

std::optional<MediaBufferView> DmaBufferView::MapStorageReadWrite(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error) {
    return mapStorage(meta, std::move(storage), DmaBufCpuAccess::ReadWrite, error);
}
