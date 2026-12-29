#include <cerrno>
#include <csignal>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <string>

#include <pthread.h>

#include "common/log/logger.h"
#include "media/capture/v4l2_video_capture.h"
#include "media/capture/video_capture_session.h"
#include "isp/isp_controller.h"
#include "media/encoder/encoder.h"
#include "media/linux/dmabuffer.h"

#include <rk_mpi.h>

#ifndef RV1126_SDK_NAME
#define RV1126_SDK_NAME "RV1126 SDK (without toolchain and C library information)"
#endif

#ifndef RV1126_SDK_TOOLCHAIN
#define RV1126_SDK_TOOLCHAIN __VERSION__
#endif

#ifndef RV1126_SDK_C_LIBRARY
#define RV1126_SDK_C_LIBRARY "unknown"
#endif

namespace {

bool blockExitSignals(sigset_t& exit_signals)
{
    // 在创建其他线程前屏蔽退出信号，后续线程会继承当前线程的信号掩码。
    sigemptyset(&exit_signals); // 清空信号集
    sigaddset(&exit_signals, SIGINT);   // 添加 SIGINT 信号
    sigaddset(&exit_signals, SIGTERM);  // 添加 SIGTERM 信号
    const int error = pthread_sigmask(SIG_BLOCK, &exit_signals, nullptr);
    if (error != 0) {
        LOG_ERROR("Failed to block exit signals: {}", error);
        return false;
    }
    return true;
}

void waitForCaptureExit(const VideoCaptureSession& session, const sigset_t& exit_signals)
{
    const timespec timeout{0, 100'000'000};
    while (session.GetState() == VideoCaptureSession::State::Running) {
        const int signal_received = sigtimedwait(&exit_signals, nullptr, &timeout);
        if (signal_received > 0) {
            LOG_INFO("Received signal {}, stopping capture.", signal_received);
            return;
        }
        const int error = errno;
        if (error != EAGAIN && error != EINTR) {
            LOG_ERROR("Failed while waiting for a stop signal: {}", error);
            return;
        }
    }
}

}  // namespace

int main(int argc, char* argv[])
{
    const char* output_path = "out.h264";
    sigset_t exit_signals;
    if (!blockExitSignals(exit_signals)) return 1;

    Log::Init("rv1126_dms");
    LOG_INFO("Starting RV1126 DMS application...");

    const MPP_RET result = mpp_check_support_format(MPP_CTX_ENC, MPP_VIDEO_CodingAVC);
    if (result != MPP_OK) {
        LOG_ERROR("MPP H.264 encoder query failed: {}", static_cast<int>(result));
        return 1;
    } else {
        LOG_INFO("MPP encoder query success.");
    }

    isp::IspOptions isp_options;
    isp::IspController isp_controller;
    std::string isp_error;
    if (!isp_controller.Prepare(isp_options, isp_error)) {
        LOG_ERROR("ISP prepare failed: {}", isp_error);
        return 1;
    }
    LOG_INFO("ISP prepared for {}", isp_controller.Topology().sensor_entity);

    V4L2CaptureConfig capture_config;
    capture_config.device = "/dev/video19";
    capture_config.width = 1920;
    capture_config.height = 1080;
    capture_config.pixel_format = PixelFormat::kNV12;
    capture_config.frame_rate = {30, 1};
    capture_config.allow_negotiation = true;
    capture_config.prefer_separate_memory_planes = false;
    capture_config.delivery_mode = V4L2DeliveryMode::DmaBufferExport;
    capture_config.map_dma_to_cpu = false;
    capture_config.frame_interval_device = isp_controller.SensorDevice();

    auto encoder = CreateEncoder();
    std::ofstream output;
    std::vector<PacketPtr> packets;
    bool encoder_open = false;
    const auto writePackets = [&]() {
        for (const auto& packet : packets) {
            const auto& buffer = *packet->buffer;
            output.write(reinterpret_cast<const char*>(buffer.Data()), static_cast<std::streamsize>(buffer.Size()));
        }
        packets.clear();
        if (!output) {
            throw std::runtime_error(std::string("Cannot write H.264 output: ") + output_path);
        }
    };

    VideoCaptureSession session(std::make_unique<V4L2VideoCapture>(capture_config));
    session.SetFrameCallback([&](const CaptureReadResult& result) {
        if (!encoder_open) {
            if (!result.frame || !result.frame->dmabuf || result.frame->HasCpuView()) {
                // throw std::runtime_error("Capture did not deliver an unmapped DMA-BUF frame");
                LOG_ERROR("Capture did not deliver an unmapped DMA-BUF frame");
                return;
            }
            const auto& storage = *result.frame->dmabuf;
            if (storage.Fourcc() != kDmaBufFormatNV12 || storage.Objects().size() != 1 ||
                storage.Objects()[0].modifier != kDmaBufModifierLinear || storage.Planes().size() != 2) {
                // throw std::runtime_error("MPP requires single-object linear NV12 DMA-BUF");
                LOG_ERROR("MPP requires single-object linear NV12 DMA-BUF");
                return;
            }
            const auto& y = storage.Planes()[0];
            const auto& uv = storage.Planes()[1];
            LOG_INFO("Capture DMA-BUF: fd={}, size={}, Y pitch/rows={}/{}, UV offset={}", storage.Objects()[0].fd->Get(), storage.Objects()[0].size,
                     y.pitch, y.allocated_rows, uv.offset);
            const auto info = session.GetVideoInfo();
            if (info.frame_rate.num <= 0 || info.frame_rate.den <= 0) {
                throw std::runtime_error("Capture reported an invalid frame rate");
            }
            const auto divisor = std::gcd(info.frame_rate.num, info.frame_rate.den);
            VideoEncoderConfig video;
            video.width = info.width;
            video.height = info.height;
            video.pixel_format = info.pixel_format;
            video.input_memory = EncoderInputMemory::DmaBuf;
            video.input_stride = static_cast<int>(y.pitch);
            video.input_rows = static_cast<int>(y.allocated_rows);
            video.fps_num = info.frame_rate.num / divisor;
            video.fps_den = info.frame_rate.den / divisor;
            EncoderConfig config;
            config.specific = video;
            if (!encoder->Open(config)) {
                // throw std::runtime_error("Cannot open MPP H.264 encoder");
                LOG_ERROR("Cannot open MPP H.264 encoder");
                return;
            }
            output.open(output_path, std::ios::binary | std::ios::trunc);
            if (!output) {
                // throw std::runtime_error(std::string("Cannot open H.264 output: ") + output_path);
                LOG_ERROR("Cannot open H.264 output: {}", output_path);
                return;
            }
            encoder_open = true;
            LOG_INFO("Encoding {}x{} NV12 via DMA-BUF at {}/{} fps to {}", video.width, video.height, video.fps_num, video.fps_den, output_path);
        }
        if (!encoder->Encode(result.frame, packets)) {
            // throw std::runtime_error("MPP H.264 encoding failed");
            LOG_ERROR("MPP H.264 encoding failed");
            return;
        }
        writePackets();
    });

    // RV1126 HDR2 需要先启动 RKAIQ 的长短曝光输入，再启动 ISPP 输出。
    if (!isp_controller.Start(isp_error)) {
        LOG_ERROR("ISP start failed: {}", isp_error);
        session.Stop();
        isp_controller.Reset();
        return 1;
    }
    LOG_INFO("ISP 3A start success.");

    const auto start_result = session.Start();
    if (!start_result.Succeed()) {
        LOG_ERROR("Capture start failed: {}", start_result.error ? start_result.error->message : "unknown error");
        isp_controller.Reset();
        return 1;
    }

    const auto capture_info = session.GetVideoInfo();
    LOG_INFO("Capture opened: {}x{} at {}/{} fps", capture_info.width, capture_info.height,
             capture_info.frame_rate.num, capture_info.frame_rate.den);

    LOG_INFO("Capturing on {}", capture_config.device);
    waitForCaptureExit(session, exit_signals);

    session.Stop();
    const bool isp_stopped = isp_controller.Stop(isp_error);
    isp_controller.Reset();
    if (!isp_stopped) {
        LOG_ERROR("ISP stop failed: {}", isp_error);
        return 1;
    }
    if (const auto error = session.LastError()) {
        encoder->Close();
        LOG_ERROR("Capture session failed: {}", error->message);
        return 1;
    }
    if (!encoder_open) {
        LOG_ERROR("No frames reached the encoder");
        return 1;
    }
    if (!encoder->Flush(packets)) {
        LOG_ERROR("MPP H.264 flush failed");
        return 1;
    }
    encoder->Close();
    try {
        writePackets();
    } catch (const std::exception& error) {
        LOG_ERROR("{}", error.what());
        return 1;
    }
    output.close();
    if (!output) {
        LOG_ERROR("Cannot finish H.264 output: {}", output_path);
        return 1;
    }
    LOG_INFO("Encoded {} frames to {}", session.FramesReceived(), output_path);
    return 0;
}
