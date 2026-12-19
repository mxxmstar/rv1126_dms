#include "media/capture/v4l2_video_capture.h"
#include "media/capture/capture_queue.h"

#include <cerrno>
#include <cstdio>
#include <climits>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/v4l2-subdev.h>

namespace {
/// @brief 执行 ioctl 操作，处理 EINTR 错误
/// @param fd 文件描述符
/// @param request ioctl 请求码
/// @param argument 请求参数
/// @return ioctl 返回值
int Ioctl(int fd, unsigned long request, void* argument) {
    int result;
    do {
        result = ::ioctl(fd, request, argument);
    } while (result < 0 && errno == EINTR);
    return result;
}

/// @brief 将 PixelFormat 转换为 V4L2_PIX_FMT 格式
/// @param format 原始像素格式
/// @return 对应的 V4L2_PIX_FMT 格式，0 表示未知
unsigned int Fourcc(PixelFormat format) {
    switch (format) {
    case PixelFormat::kYUYV422: return V4L2_PIX_FMT_YUYV;
    case PixelFormat::kNV12: return V4L2_PIX_FMT_NV12;
    case PixelFormat::kNV21: return V4L2_PIX_FMT_NV21;
    case PixelFormat::kI420: return V4L2_PIX_FMT_YUV420;
    default: return 0;
    }
}

PixelFormat Pixel(unsigned int format) {
    switch (format) {
    case V4L2_PIX_FMT_YUYV: return PixelFormat::kYUYV422;
    case V4L2_PIX_FMT_NV21M:
    case V4L2_PIX_FMT_NV21: return PixelFormat::kNV21;
    case V4L2_PIX_FMT_NV12M:
    case V4L2_PIX_FMT_NV12: return PixelFormat::kNV12;
    case V4L2_PIX_FMT_YUV420M:
    case V4L2_PIX_FMT_YUV420: return PixelFormat::kI420;
    default: return PixelFormat::kUnknown;
    }
}

CaptureError NativeError(const char* operation, int code) {
    auto category = CaptureErrorCategory::System;
    bool retryable = false;
    switch (code) {
    case ENOENT:
        category = CaptureErrorCategory::NotFound;
        retryable = true;
        break;
    case EACCES:
    case EPERM:
        category = CaptureErrorCategory::PermissionDenied;
        break;
    case EBUSY:
        category = CaptureErrorCategory::Busy;
        retryable = true;
        break;
    case ENODEV:
    case ENXIO:
        category = CaptureErrorCategory::DeviceDisconnected;
        retryable = true;
        break;
    case EINVAL:
    case ENOTTY:
    case EOPNOTSUPP:
        category = CaptureErrorCategory::Unsupported;
        break;
    case EIO:
        retryable = true;
        break;
    }
    return {category, code, std::string(operation) + ": " + std::strerror(code), retryable};
}

CaptureReadResult ReadFailure(CaptureError error) {
    const auto status = error.retryable ? CaptureReadStatus::RetryableError : CaptureReadStatus::FatalError;
    return {status, nullptr, std::move(error)};
}

} // namespace
V4L2VideoCapture::V4L2VideoCapture(V4L2CaptureConfig config) : config_(std::move(config)) {}
V4L2VideoCapture::~V4L2VideoCapture() { Close(); }

CaptureOpenResult V4L2VideoCapture::Open() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    cleanup();
    stop_requested_.store(false);
    const auto failed = [this](CaptureError error) {
        cleanup();
        stop_requested_.store(true);
        return CaptureOpenResult{std::move(error)};
    };
    if (!config_.dma_allocation_alignment || config_.device.empty() || config_.width <= 0 || config_.height <= 0 ||
        config_.width > 16384 || config_.height > 16384 || config_.width % 2 != 0 ||
        (config_.pixel_format != PixelFormat::kYUYV422 && config_.height % 2 != 0) ||
        Fourcc(config_.pixel_format) == 0 || config_.frame_rate.num <= 0 ||
        config_.frame_rate.den <= 0 || config_.buffer_count < 2 || config_.buffer_count > 64 ||
        config_.poll_timeout.count() <= 0 || config_.poll_timeout.count() > INT_MAX ||
        (config_.delivery_mode != V4L2DeliveryMode::Copy && config_.delivery_mode != V4L2DeliveryMode::CopyCompact &&
         config_.delivery_mode != V4L2DeliveryMode::MmapLease && config_.delivery_mode != V4L2DeliveryMode::DmaBufferExport
         && config_.delivery_mode != V4L2DeliveryMode::DmaHeapImport)) {
        return failed({CaptureErrorCategory::InvalidConfiguration, 0, "Invalid V4L2 capture configuration", false});
    }
    {
        std::lock_guard<std::mutex> wake_lock(wake_mutex_);
        wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    }
    if (wake_fd_ < 0) {
        return failed(NativeError("eventfd", errno));
    }
    device_fd_ = ::open(config_.device.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (device_fd_ < 0) {
        return failed(NativeError("open capture device", errno));
    }

    // 查询设备能力，确保是平面视频采集设备
    v4l2_capability caps{};
    if (Ioctl(device_fd_, VIDIOC_QUERYCAP, &caps) < 0) {
        return failed(NativeError("QUERYCAP", errno));
    }
    const auto capabilities = caps.capabilities & V4L2_CAP_DEVICE_CAPS ? caps.device_caps : caps.capabilities;
    if (!(capabilities & V4L2_CAP_STREAMING)) {
        return failed({CaptureErrorCategory::Unsupported, 0, "Device does not support streaming", false});
    }


    // 设置视频采集格式
    v4l2_format format{};
    if (capabilities & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        format.fmt.pix_mp.width = static_cast<unsigned int>(config_.width);
        format.fmt.pix_mp.height = static_cast<unsigned int>(config_.height);
        format.fmt.pix_mp.pixelformat = Fourcc(config_.pixel_format);
        const auto separate_format = config_.pixel_format == PixelFormat::kNV12 ? V4L2_PIX_FMT_NV12M :
            (config_.pixel_format == PixelFormat::kNV21 ? V4L2_PIX_FMT_NV21M :
            (config_.pixel_format == PixelFormat::kI420 ? V4L2_PIX_FMT_YUV420M : Fourcc(config_.pixel_format)));
        for (unsigned index = 0; config_.prefer_separate_memory_planes; ++index) {
            v4l2_fmtdesc descriptor{};
            descriptor.index = index;
            descriptor.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            if (Ioctl(device_fd_, VIDIOC_ENUM_FMT, &descriptor) < 0) break;
            if (descriptor.pixelformat == separate_format) {
                format.fmt.pix_mp.pixelformat = separate_format;
                break;
            }
        }
        format.fmt.pix_mp.field = V4L2_FIELD_NONE;
        is_mplane_ = true;
    } else if (capabilities & V4L2_CAP_VIDEO_CAPTURE) {
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        format.fmt.pix.width = static_cast<unsigned int>(config_.width);
        format.fmt.pix.height = static_cast<unsigned int>(config_.height);
        format.fmt.pix.pixelformat = Fourcc(config_.pixel_format);
        format.fmt.pix.field = V4L2_FIELD_NONE;
        is_mplane_ = false;
    } else {
        return failed({CaptureErrorCategory::Unsupported, 0, "Device does not support video capture", false});
    }

    // S_FMT / G_FMT（单/多平面共用，V4L2 根据 format.type 自动区分）
    if (Ioctl(device_fd_, VIDIOC_S_FMT, &format) < 0) {
        return failed(NativeError("S_FMT", errno));
    }
    if (Ioctl(device_fd_, VIDIOC_G_FMT, &format) < 0) {
        return failed(NativeError("G_FMT", errno));
    }

    // 提取单/多平面共用的协商后字段
    const auto width = is_mplane_ ? format.fmt.pix_mp.width : format.fmt.pix.width;
    const auto height = is_mplane_ ? format.fmt.pix_mp.height : format.fmt.pix.height;
    const auto pixelformat = is_mplane_ ? format.fmt.pix_mp.pixelformat : format.fmt.pix.pixelformat;
    const auto field = is_mplane_ ? format.fmt.pix_mp.field : format.fmt.pix.field;

    // 共用校验：field / 像素格式 / 宽高有效性
    if (field != V4L2_FIELD_NONE || Pixel(pixelformat) == PixelFormat::kUnknown ||
        width == 0 || height == 0 || width > 16384 || height > 16384) {
        return failed({CaptureErrorCategory::Unsupported, 0, "Unsupported negotiated capture layout/field", false});
    }
    // 共用校验：不允许协商时检查设备是否调整了格式
    if (!config_.allow_negotiation && (width != static_cast<unsigned int>(config_.width) ||
        height != static_cast<unsigned int>(config_.height) || Pixel(pixelformat) != config_.pixel_format)) {
        return failed({CaptureErrorCategory::Unsupported, 0, "Device adjusted requested capture format", false});
    }
    const auto pixel = Pixel(pixelformat);
    std::vector<DmaBufImagePlaneLayout> image_layout;
    uint64_t total_size_image = 0;
    std::string layout_error;
    if (!buildV4L2ImageLayout(format, plane_geometry_, image_layout, total_size_image, layout_error)) {
        return failed({CaptureErrorCategory::Unsupported, 0, layout_error, false});
    }
    const auto memory_mode = config_.delivery_mode == V4L2DeliveryMode::DmaHeapImport ? CaptureMemoryMode::DmaHeapImport
        : config_.delivery_mode == V4L2DeliveryMode::DmaBufferExport ? CaptureMemoryMode::DmaBufExport
        : CaptureMemoryMode::CpuMapping;
    const bool is_dma = memory_mode != CaptureMemoryMode::CpuMapping;
    if (is_dma && pixel != PixelFormat::kNV12 && pixel != PixelFormat::kNV21) {
        return failed({CaptureErrorCategory::Unsupported, 0, "DMA-BUF delivery currently supports linear NV12/NV21 only", false});
    }

    // 设置视频采集帧率
    v4l2_fract interval{};
    const char* interval_operation = nullptr;
    v4l2_buf_type capture_type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (const int error = ConfigureFrameInterval(device_fd_, capture_type, config_, interval, interval_operation)) {
        return failed(NativeError(interval_operation, error));
    }

    // 保存视频采集信息
    info_ = {};
    info_.width = static_cast<int>(width);
    info_.height = static_cast<int>(height);
    info_.pixel_format = Pixel(pixelformat);
    info_.frame_rate = {static_cast<int>(interval.denominator), static_cast<int>(interval.numerator)};
    info_.size_image = total_size_image;
    info_.colorspace = is_mplane_ ? format.fmt.pix_mp.colorspace : format.fmt.pix.colorspace;
    info_.ycbcr_encoding = is_mplane_ ? format.fmt.pix_mp.ycbcr_enc : format.fmt.pix.ycbcr_enc;
    info_.quantization = is_mplane_ ? format.fmt.pix_mp.quantization : format.fmt.pix.quantization;
    info_.transfer_function = is_mplane_ ? format.fmt.pix_mp.xfer_func : format.fmt.pix.xfer_func;

    // 给CaptureQueue提供每个内存平面大小信息（用于分配 dma-heap 内存时）
    std::vector<uint32_t> memory_plane_sizes;
    if (is_mplane_) {
        for (unsigned i = 0; i < format.fmt.pix_mp.num_planes; ++i) {
            memory_plane_sizes.push_back(format.fmt.pix_mp.plane_fmt[i].sizeimage);
        }
    } else {
        memory_plane_sizes.push_back(format.fmt.pix.sizeimage);
    }
    if (memory_mode == CaptureMemoryMode::DmaHeapImport) {
        // 将每个内存平面大小对齐到 dma-heap 内存分配对齐字节 的倍数
        const uint64_t alignment = config_.dma_allocation_alignment;
        for (auto& size : memory_plane_sizes) {
            const uint64_t padded = (uint64_t(size) + alignment - 1) / alignment * alignment;
            if (padded > UINT32_MAX) {
                return failed({CaptureErrorCategory::InvalidConfiguration, 0, "DMA allocation size overflow", false});
            }
            size = static_cast<uint32_t>(padded);
        }
    }
    try {
        queue_ = std::make_shared<CaptureQueue>(device_fd_,
            is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE,
            memory_mode, config_.map_dma_to_cpu);
        if (const int error = queue_->Initialize(config_.buffer_count, static_cast<unsigned>(info_.size_image), plane_geometry_, std::move(image_layout),
            VideoFrameMeta{pixel, static_cast<int32_t>(width), static_cast<int32_t>(height)}, std::move(memory_plane_sizes))) {
            return failed(NativeError("initialize capture queue", error));
        }
        info_.buffer_count = queue_->Count();
    } catch (const std::system_error& error) {
        return failed(NativeError("initialize capture queue", error.code().value()));
    } catch (...) {
        cleanup();
        stop_requested_.store(true);
        throw;
    }

    auto type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (stop_requested_.load()) {
        std::fputs("Capture open cancelled\n", stderr);
        return failed({CaptureErrorCategory::Cancelled, 0, "Capture open cancelled", false});
    }
    if (Ioctl(device_fd_, VIDIOC_STREAMON, &type) < 0) {
        std::fprintf(stderr, "Failed to start streaming: %d\n", errno);
        return failed(NativeError("STREAMON", errno));
    }
    streaming_ = true;
    return {};
}

CaptureReadResult V4L2VideoCapture::ReadFrame() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (stop_requested_.load() || !streaming_) {
        return {CaptureReadStatus::Stopped, nullptr, std::nullopt};
    }

    // 归还上一轮用完的buffer
    if (const int error = queue_->DrainReturns()) {
        return ReadFailure(NativeError("recycle QBUF", error));
    }

    // 三路 poll: device_fd_ v4l2视频数据就绪，wake_fd_ 用于接收上层的请求停止采集视频事件，queue_->WakeFd() 用于接收归还事件
    pollfd descriptors[3]{{queue_->HasQueued() ? device_fd_ : -1, POLLIN, 0},   // HasQueued为false表示所有的slot都被消费者占用, 不再等待视频帧事件
                          {wake_fd_, POLLIN, 0}, {queue_->WakeFd(), POLLIN, 0}};
    int result;
    do {
        result = ::poll(descriptors, 3, static_cast<int>(config_.poll_timeout.count()));
    } while (result < 0 && errno == EINTR && !stop_requested_.load());
    if (stop_requested_.load() || descriptors[1].revents & POLLIN) {
        // 唤醒文件描述符被触发，说明上层请求停止采集视频
        return {CaptureReadStatus::Stopped, nullptr, std::nullopt};
    }


    if (result < 0) {
        return ReadFailure(NativeError("poll", errno));
    }
    if (result == 0) {
        return {CaptureReadStatus::NoData, nullptr, std::nullopt};
    }
    // 归还事件触发
    if (descriptors[2].revents & POLLIN) {
        if (const int error = queue_->DrainReturns()) {
            return ReadFailure(NativeError("recycle QBUF", error));
        }
        if (!(descriptors[0].revents & POLLIN)) {
            return {CaptureReadStatus::NoData, nullptr, std::nullopt};  // 没有视频数据就绪, 直接返回空
        }
    }
    // 设备异常事件
    if (descriptors[0].revents & (POLLHUP | POLLNVAL | POLLERR)) {
        return ReadFailure({CaptureErrorCategory::DeviceDisconnected, 0, "Capture poll reported device failure", true});
    }


    // 出队缓冲区 DQBUF 操作
    v4l2_buffer buffer{};
    std::shared_ptr<BufferLease> lease;
    MediaBufferView lease_view;
    std::shared_ptr<MediaFrame> dma_frame;
    if (const int error = queue_->Dequeue(buffer, lease, lease_view, &dma_frame)) {
        if (error == EAGAIN) {
            return {CaptureReadStatus::NoData, nullptr, std::nullopt};  // 被抢先了, 直接返回空
        }
        if (error == EPROTO) {
            std::fprintf(stderr, "Driver returned invalid capture buffer index, state or size: %d\n", error);
            return ReadFailure({CaptureErrorCategory::InvalidFrame, error,
                "Driver returned invalid capture buffer index, state or size", false});
        }
        return ReadFailure(NativeError("DQBUF", error));
    }

    // 处理视频数据
    const auto& captured = buffer;   // 拷贝一份快照，避免修改原始数据，目前可以不需要拷贝，创建引用，后续需要修改buffer时需要改为拷贝

    std::shared_ptr<MediaFrame> frame;
    std::optional<CaptureError> copy_error;
    try {
        if (buffer.flags & V4L2_BUF_FLAG_ERROR) {
            std::fputs("Driver marked capture frame damaged\n", stderr);
            throw std::invalid_argument("Driver marked capture frame damaged");
        }
#if !defined(MEDIA_CAPTURE_RKISP)
        // 部分 RKISP 驱动出队时保留 ANY，Open 已确认协商格式为逐行扫描。
        if (buffer.field != V4L2_FIELD_NONE && buffer.field != V4L2_FIELD_ANY) {
            std::fprintf(stderr, "Captured frame field=%u (expected progressive)\n", buffer.field);
            throw std::invalid_argument("Captured frame is not progressive");
        }
#endif

        VideoFrameMeta meta{info_.pixel_format, info_.width, info_.height};
        if (config_.delivery_mode == V4L2DeliveryMode::DmaBufferExport || config_.delivery_mode == V4L2DeliveryMode::DmaHeapImport) {
            frame = std::move(dma_frame);
            if (!frame) throw std::invalid_argument("Missing DMA-BUF frame");
        } else {
            const auto stride = plane_geometry_.empty() ? 0 : static_cast<int>(plane_geometry_[0].stride);
            const auto layout = PlaneLayout::Compute(info_.pixel_format, info_.width, info_.height, stride);
            if (layout.IsEmpty()) throw std::invalid_argument("Invalid captured frame layout");
            std::vector<MediaPlaneView> logical_views;
            const bool contiguous = lease_view.PlaneCount() == 1;
            ConstBufferRegion region{};
            if (contiguous) {
                const auto base = lease_view.Data(0);
                region = {base.data(), base.size()};
                for (const auto& p : layout.planes) {
                    const auto span = (p.geometry.rows - 1) * static_cast<std::size_t>(p.geometry.stride) + p.geometry.row_bytes;
                    if (p.source_offset > base.size() || span > base.size() - p.source_offset)
                        throw std::invalid_argument("Truncated captured image plane");
                    logical_views.emplace_back(base.data() + p.source_offset, span, p.geometry);
                }
            } else {
                if (lease_view.PlaneCount() != layout.planes.size()) throw std::invalid_argument("Unexpected memory-plane count");
                for (std::size_t i = 0; i < layout.planes.size(); ++i) {
                    const auto* source = lease_view.Plane(i);
                    logical_views.emplace_back(source->data, source->size,
                        PlaneGeometry{plane_geometry_[i].stride, layout.planes[i].geometry.row_bytes, layout.planes[i].geometry.rows});
                }
            }
            for (const auto& p : logical_views) if (!p.IsValid()) {
                throw std::invalid_argument("Invalid captured image plane");
            }
            frame = std::make_shared<MediaFrame>();
            frame->meta = meta;
            if (config_.delivery_mode == V4L2DeliveryMode::CopyCompact || config_.delivery_mode == V4L2DeliveryMode::Copy) {
                auto source = MediaBufferView::FromPlanes(std::move(logical_views), lease);
                auto owned = config_.delivery_mode == V4L2DeliveryMode::CopyCompact
                    ? MediaBuffer::CopyContiguous(source) : MediaBuffer::CopySeparatePlanes(source);
                if (!owned) throw std::invalid_argument("Failed to copy captured image planes");
                frame->view = MediaBufferView::FromOwner(std::move(owned));
            } else if (config_.delivery_mode == V4L2DeliveryMode::MmapLease) {
                frame->view = contiguous ? MediaBufferView::FromContiguous(std::move(logical_views), region, lease)
                    : MediaBufferView::FromPlanes(std::move(logical_views), lease);
            } else throw std::invalid_argument("Invalid delivery mode");
        }
        if (!frame) {
            copy_error = CaptureError{CaptureErrorCategory::InvalidFrame, 0, "CreateCompact failed", false};
        }
    } catch (const std::exception& error) {
        copy_error = CaptureError{CaptureErrorCategory::InvalidFrame, 0, error.what(), false};
    } catch (...) {
        copy_error = CaptureError{CaptureErrorCategory::System, 0, "Capture copy failed", false};
    }

    lease_view = {};
    lease.reset();
    if (const int error = queue_->DrainReturns()) {
        return ReadFailure(NativeError("recycle QBUF", error));
    }
    if (copy_error) {
        return ReadFailure(std::move(*copy_error));
    }

    // 处理时间戳
    const auto timestamp_type = captured.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK;
    const auto clock = timestamp_type == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC ? CaptureTimestampClock::Monotonic : CaptureTimestampClock::Unknown;
    if (captured.timestamp.tv_sec >= 0 && captured.timestamp.tv_usec >= 0 && captured.timestamp.tv_usec < 1000000
        && captured.timestamp.tv_sec <= (INT64_MAX - 999999) / 1000000) {
        frame->time.pts_us = static_cast<int64_t>(captured.timestamp.tv_sec) * 1000000 + captured.timestamp.tv_usec;
        frame->time.dts_us = frame->time.pts_us;
    }
    frame->time.duration_us = static_cast<int64_t>(info_.frame_rate.den) * 1000000 / info_.frame_rate.num;
    return {CaptureReadStatus::Frame, std::move(frame), std::nullopt, captured.sequence, clock};
}

void V4L2VideoCapture::RequestStop() noexcept {
    stop_requested_.store(true);
    std::lock_guard<std::mutex> lock(wake_mutex_);
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        ssize_t result;
        do {
            result = ::write(wake_fd_, &one, sizeof(one));
        } while (result < 0 && errno == EINTR);
    }
}

void V4L2VideoCapture::Close() noexcept {
    RequestStop();
    std::lock_guard<std::mutex> lock(io_mutex_);
    cleanup();
}

CaptureVideoInfo V4L2VideoCapture::GetVideoInfo() const {
    std::lock_guard<std::mutex> lock(io_mutex_);
    return info_;
}

std::vector<PlaneGeometry> V4L2VideoCapture::Geometry() const {
    return plane_geometry_;
}

void V4L2VideoCapture::cleanup() noexcept {
    if (streaming_) {
        auto type = is_mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (Ioctl(device_fd_, VIDIOC_STREAMOFF, &type) < 0) {
            std::fprintf(stderr, "Capture STREAMOFF failed: %s\n", std::strerror(errno));
        }
    }
    streaming_ = false;
    if (queue_) {
        if (const int error = queue_->Retire()) {
            std::fprintf(stderr, "Cannot release capture queue: %s\n", std::strerror(error));
        }
        queue_.reset();
    }
    if (device_fd_ >= 0) {
        ::close(device_fd_);
    }
    device_fd_ = -1;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        if (wake_fd_ >= 0) {
            ::close(wake_fd_);
        }
        wake_fd_ = -1;
    }
    info_ = {};
    plane_geometry_.clear();
}

int V4L2VideoCapture::readSensorInterval(v4l2_fract& interval, const char*& operation) {
    if (config_.frame_interval_device.empty()) {
        operation = "G_PARM unsupported; provide frame_interval_device for sensor interval query";
        return ENOTTY;
    }
    const int fd = ::open(config_.frame_interval_device.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        operation = "open frame interval sensor";
        return errno;
    }
    v4l2_subdev_frame_interval sensor{};
    sensor.pad = config_.frame_interval_pad;
    // 获取 v4l-subdevX 设备的帧间隔信息
    const int result = Ioctl(fd, VIDIOC_SUBDEV_G_FRAME_INTERVAL, &sensor);
    const int error = result < 0 ? errno : 0;
    ::close(fd);
    if (error) {
        operation = "VIDIOC_SUBDEV_G_FRAME_INTERVAL";
        return error;
    }
    interval = sensor.interval;
    return 0;
}

int V4L2VideoCapture::ConfigureFrameInterval(int video_fd, v4l2_buf_type type, const V4L2CaptureConfig& config, v4l2_fract& interval, const char*& operation) {
    interval = {};
    operation = "G_PARM";
    v4l2_streamparm parameters{};
    parameters.type = type;
    // 通过视频节点获取参数，检查是否支持设置时间帧
    if (Ioctl(video_fd, VIDIOC_G_PARM, &parameters) < 0) {
        const int error = errno;
        if (error != ENOTTY) {
            return error;   // 其他错误，直接返回
        }
        // 视频节点不支持设置时间帧，尝试读取传感器帧间隔
        if (const int fallback = readSensorInterval(interval, operation)) {
            operation = "VIDIOC_G_PARM";
            return fallback;
        }
    } else {
        // 视频节点支持设置时间帧，尝试设置时间帧
        if (parameters.parm.capture.capability & V4L2_CAP_TIMEPERFRAME) {
            parameters.parm.capture.timeperframe = {
                static_cast<unsigned int>(config.frame_rate.den),
                static_cast<unsigned int>(config.frame_rate.num)
            };
            operation = "VIDIOC_S_PARM";
            if (Ioctl(video_fd, VIDIOC_S_PARM, &parameters) < 0) {
                return errno;
            }
            operation = "VIDIOC_G_PARM after S_PARM";
            if (Ioctl(video_fd, VIDIOC_G_PARM, &parameters) < 0) {
                return errno;
            }
        }
        // 视频节点无 TIMEPERFRAME 能力，parameters 为空，会直接进入到下面的校验中
        interval = parameters.parm.capture.timeperframe;
    }

    operation = "Invalid reported capture frame interval";
    if (!interval.numerator || !interval.denominator || interval.numerator > INT_MAX || interval.denominator > INT_MAX) {
        return EINVAL;
    }
    if (!config.allow_negotiation && static_cast<uint64_t>(interval.numerator) * config.frame_rate.num !=
        static_cast<uint64_t>(interval.denominator) * config.frame_rate.den) {
        operation = "Device frame rate differs from requested rate";
        return EINVAL;
    }
    return 0;
}

bool V4L2VideoCapture::buildV4L2ImageLayout(const v4l2_format& f, std::vector<PlaneGeometry>& memory, std::vector<DmaBufImagePlaneLayout>& images, uint64_t& total, std::string& error) {
    memory.clear();
    images.clear();
    total = 0;
    error.clear();
    const auto fail = [&](const char* text) {
        memory.clear();
        images.clear();
        total = 0;
        error = text;
        return false;
    };

    const bool mp = f.type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (!mp && f.type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
        return fail("Unsupported V4L2 buffer type");    // 只接受单平面捕获或多平面捕获两种 buffer 类型
    }
    const auto width = mp ? f.fmt.pix_mp.width : f.fmt.pix.width;
    const auto height = mp ? f.fmt.pix_mp.height : f.fmt.pix.height;
    const auto fourcc = mp ? f.fmt.pix_mp.pixelformat : f.fmt.pix.pixelformat;

    // 匹配内存平面数量和像素格式
    PixelFormat pixel;
    unsigned count = 1;
    switch (fourcc) {
    case V4L2_PIX_FMT_NV12:
        pixel = PixelFormat::kNV12;
        break;
    case V4L2_PIX_FMT_NV21:
        pixel = PixelFormat::kNV21;
        break;
    case V4L2_PIX_FMT_NV12M:
        pixel = PixelFormat::kNV12;
        count = 2;
        break;
    case V4L2_PIX_FMT_NV21M:
        pixel = PixelFormat::kNV21;
        count = 2;
        break;
    case V4L2_PIX_FMT_YUV420:
        pixel = PixelFormat::kI420;
        break;
    case V4L2_PIX_FMT_YUV420M:
        pixel = PixelFormat::kI420;
        count = 3;
        break;
    case V4L2_PIX_FMT_YUYV:
        pixel = PixelFormat::kYUYV422;
        break;
    default:
        return fail("Unsupported/nonlinear capture fourcc");
    }

    // 校验图像尺寸
    if (!width || !height || width > 16384 || height > 16384 || (width & 1) || (pixel != PixelFormat::kYUYV422 && (height & 1))) {
        return fail("Invalid capture dimensions");
    }
    // 内存平面数量校验
    if ((!mp && count != 1) || (mp && f.fmt.pix_mp.num_planes != count)) {
        return fail("V4L2 memory-plane count does not match negotiated fourcc");
    }

    for (unsigned i = 0; i < count; ++i) {
        const uint32_t pitch = mp ? f.fmt.pix_mp.plane_fmt[i].bytesperline : f.fmt.pix.bytesperline;
        const uint32_t capacity = mp ? f.fmt.pix_mp.plane_fmt[i].sizeimage : f.fmt.pix.sizeimage;
        uint32_t row_bytes = pixel == PixelFormat::kYUYV422 ? width * 2 : width;
        uint32_t rows = i ? height / 2 : height;
        if (pixel == PixelFormat::kI420 && i) {
            row_bytes /= 2;
        }
        if (pitch < row_bytes || pitch > uint32_t(std::numeric_limits<int>::max()) || uint64_t(pitch) * rows > capacity) {
            return fail("Invalid capture pitch/sizeimage");
        }
        memory.push_back({
            static_cast<std::ptrdiff_t>(pitch),
            row_bytes,
            rows,
        });
        total += capacity;
        if (count > 1) {
            images.push_back({i, 0, uint64_t(pitch) * rows, memory.back(), rows});
        } else {
            const auto layout = PlaneLayout::Compute(pixel, width, height, static_cast<int>(pitch));
            if (layout.IsEmpty()) {
                return fail("Invalid contiguous capture layout");
            }
            for (const auto& p : layout.planes) {
                const auto size = uint64_t(p.geometry.stride) * p.geometry.rows;
                if (p.source_offset > capacity || size > capacity - p.source_offset) {
                    return fail("Contiguous image planes exceed sizeimage");
                }
                images.push_back({0, p.source_offset, size, p.geometry, static_cast<uint32_t>(p.geometry.rows)});
            }
        }
    }
    return true;
}
