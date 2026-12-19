#include "isp/isp_controller.h"
#include "media/capture/v4l2_video_capture.h"

#include <chrono>
#include <iostream>
#include <memory>
#include <string>

int main()
{
    isp::IspOptions isp_options;
    isp::IspController isp_controller;
    std::string error;
    if (!isp_controller.Prepare(isp_options, error)) {
        std::cerr << "ISP Prepare failed: " << error << '\n';
        return 1;
    }

    V4L2CaptureConfig config;
    config.device = "/dev/video19";
    config.frame_interval_device = isp_controller.SensorDevice();
    config.width = 1920;
    config.height = 1080;
    config.pixel_format = PixelFormat::kNV12;
    config.frame_rate = {30, 1};
    config.allow_negotiation = true;
    config.prefer_separate_memory_planes = false;
    config.delivery_mode = V4L2DeliveryMode::MmapLease;

    auto capture = std::make_unique<V4L2VideoCapture>(config);
    // RV1126 HDR2 需要先启动 RKAIQ 的长短曝光输入，再启动 ISPP 输出。
    if (!isp_controller.Start(error)) {
        std::cerr << "ISP Start failed: " << error << '\n';
        return 1;
    }

    const auto opened = capture->Open();
    if (!opened.Succeed()) {
        std::cerr << "V4L2 Open failed: " << opened.error->message << '\n';
        return 1;
    }

    constexpr std::size_t target_frames = 100;
    constexpr auto idle_timeout = std::chrono::seconds(3);
    std::size_t frames = 0;
    auto deadline = std::chrono::steady_clock::now() + idle_timeout;
    while (frames < target_frames) {
        const auto result = capture->ReadFrame();
        if (result.status == CaptureReadStatus::Frame && result.frame) {
            ++frames;
            deadline = std::chrono::steady_clock::now() + idle_timeout;
            std::cout << "Frame " << frames << ": " << result.frame->Width() << 'x'
                      << result.frame->Height() << '\n';
        } else if (result.status == CaptureReadStatus::NoData) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::cerr << "Timed out waiting for a frame on " << config.device << '\n';
                break;
            }
        } else {
            std::cerr << "Capture failed: "
                      << (result.error ? result.error->message : "no frame returned") << '\n';
            break;
        }
    }

    capture->Close();
    const bool stopped = isp_controller.Stop(error);
    isp_controller.Reset();
    if (!stopped) {
        std::cerr << "ISP Stop failed: " << error << '\n';
        return 1;
    }
    std::cout << "Captured " << frames << " frames total\n";
    return frames == target_frames ? 0 : 1;
}
