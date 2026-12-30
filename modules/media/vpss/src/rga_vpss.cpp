#include "media/vpss/vpss.h"

#include "media/linux/dmabuffer.h"

#include <RgaApi.h>
#include <mpp_buffer.h>

#include <utility>

namespace {

class RgaVpss final : public IVpss {
public:
    bool Open(const VpssConfig& config, std::string& error) override;
    std::shared_ptr<MediaFrame> Process(std::shared_ptr<MediaFrame> source, std::string& error) override;
    void Close() override;

private:
    std::shared_ptr<MediaFrame> scale(const MediaFrame& source, const VpssScaleConfig& config, std::string& error);

    std::optional<VpssConfig> config_;
    std::shared_ptr<void> buffer_group_;
};

bool RgaVpss::Open(const VpssConfig& config, std::string& error)
{
    Close();
    error.clear();
    if (!config.IsValid()) {
        error = "VPSS output requires NV12 with even dimensions in the range 2..8192";
        return false;
    }

    if (config.scale) {
        MppBufferGroup group = nullptr;
        const auto status = mpp_buffer_group_get_internal(&group, MPP_BUFFER_TYPE_DRM);
        if (status != MPP_OK || !group) {
            error = "Cannot create RGA output DMA-BUF group: " + std::to_string(status);
            return false;
        }

        buffer_group_ = std::shared_ptr<void>(group, [](void* value) {
            mpp_buffer_group_put(value);
        });
    }
    config_ = config;
    return true;
}

std::shared_ptr<MediaFrame> RgaVpss::Process(std::shared_ptr<MediaFrame> source, std::string& error)
{
    error.clear();
    if (!config_) {
        error = "VPSS is not open";
        return {};
    }
    if (!source) {
        error = "VPSS input frame is null";
        return {};
    }
    if (config_->scale) {
        return scale(*source, *config_->scale, error);
    }
    return source;
}

std::shared_ptr<MediaFrame> RgaVpss::scale(const MediaFrame& source, const VpssScaleConfig& config, std::string& error)
{
    const auto* video = std::get_if<VideoFrameMeta>(&source.meta);
    // 先限制 NV12
    if (source.type != MediaType::VIDEO || !video || video->pixel_format != PixelFormat::kNV12 ||
        !source.dmabuf || source.HasCpuView() || source.dmabuf->CpuMappingActive() ||
        source.dmabuf->Fourcc() != kDmaBufFormatNV12 || source.dmabuf->Objects().size() != 1 || source.dmabuf->Planes().size() != 2) {
        error = "RGA input requires an unmapped single-object NV12 DMA-BUF";
        return {};
    }

    const auto& object = source.dmabuf->Objects()[0];
    const auto& y = source.dmabuf->Planes()[0];
    const auto& uv = source.dmabuf->Planes()[1];
    const auto input_y_size = static_cast<uint64_t>(y.pitch) * y.allocated_rows;
    if (!object.fd || object.fd->Get() <= 0 || object.modifier != kDmaBufModifierLinear ||
        video->width <= 0 || video->height <= 0 || (video->width % 2) || (video->height % 2) ||
        y.object_index != 0 || uv.object_index != 0 || y.offset != 0 ||
        y.pitch < static_cast<uint32_t>(video->width) || y.pitch > 8192 || (y.pitch % 4) ||
        y.allocated_rows < static_cast<uint32_t>(video->height) || y.allocated_rows > 8192 ||
        (y.allocated_rows % 2) || uv.pitch != y.pitch || uv.offset != input_y_size ||
        y.size < input_y_size || uv.size < input_y_size / 2 ||
        object.size < input_y_size * 3 / 2) {
        error = "RGA input requires contiguous NV12 planes with valid pitch, offsets and capacity";
        return {};
    }

    const int width = config.output_width_;
    const int height = config.output_height_;
    const int stride = (width + 15) & ~15;  // 16 字节对齐
    const int rows = (height + 15) & ~15;   // 16 行对齐
    const auto y_size = static_cast<std::size_t>(stride) * rows;
    const auto capacity = y_size * 3 / 2;    // NV12 格式需要 3/2 倍的内存
    MppBuffer buffer = nullptr;
    const auto status = mpp_buffer_get(buffer_group_.get(), &buffer, capacity);
    if (status != MPP_OK || !buffer) {
        error = "Cannot allocate RGA output DMA-BUF: " + std::to_string(status);
        return {};
    }

    // 输出帧持有缓冲区组，Close 后仍可使用该帧。
    auto owner = std::shared_ptr<void>(buffer, [group = buffer_group_](void* value) {
        mpp_buffer_put(value);
    });
    // 保留 MPP 缓冲区的所有权，fd 由 MediaFrame 单独持有。
    auto fd = DmaBufFd::Duplicate(mpp_buffer_get_fd(buffer));   // 导出 MPP 缓冲区的 DMA-BUF fd
    if (!fd || fd->Get() <= 0) {
        error = "Cannot export RGA output DMA-BUF descriptor";
        return {};
    }

    rga_info_t input{};
    input.fd = object.fd->Get();
    input.mmuFlag = 1;
    rga_set_rect(&input.rect, 0, 0, video->width, video->height, static_cast<int>(y.pitch),
        static_cast<int>(y.allocated_rows), RK_FORMAT_YCbCr_420_SP);

    rga_info_t output{};
    output.fd = fd->Get();
    output.mmuFlag = 1;
    output.sync_mode = RGA_BLIT_SYNC;
    rga_set_rect(&output.rect, 0, 0, width, height, stride, rows, RK_FORMAT_YCbCr_420_SP);
    const int result = c_RkRgaBlit(&input, &output, nullptr);
    if (result != 0) {
        error = "RGA NV12 resize failed: " + std::to_string(result);
        return {};
    }

    const auto pitch = static_cast<uint32_t>(stride);
    const auto allocated_rows = static_cast<uint32_t>(rows);
    auto storage = DmaBufferView::Create(kDmaBufFormatNV12,
        {{
            std::move(fd),
            capacity,
            kDmaBufModifierLinear,
        }},
        {
            {0, 0, y_size, pitch, allocated_rows},
            {0, y_size, y_size / 2, pitch, allocated_rows / 2},
        },
        std::move(owner), error);
    if (!storage) return {};

    const VideoFrameMeta output_meta{
        config.output_pixel_format_,
        width,
        height,
    };
    auto frame = DmaBufferView::CreateMediaFrame(output_meta, std::move(storage), error);
    if (frame) {
        frame->time = source.time;
    }
    return frame;
}

void RgaVpss::Close()
{
    config_.reset();
    buffer_group_.reset();
}

} // namespace

std::unique_ptr<IVpss> CreateVpss()
{
    return std::make_unique<RgaVpss>();
}
