#include <chrono>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <string>

#include <pthread.h>

#include "common/log/logger.h"
#include "media/capture/v4l2_video_capture.h"
#include "media/capture/video_capture_session.h"
#include "isp/isp_controller.h"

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

int main()
{
    // 主线程阻塞退出信号，避免采集线程意外处理信号导致进程终止
    sigset_t exit_signals;
    sigemptyset(&exit_signals);
    sigaddset(&exit_signals, SIGINT);
    sigaddset(&exit_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &exit_signals, nullptr);

    Log::Init("rv1126_dms");
    LOG_INFO("Starting RV1126 DMS application...");

    std::cout << "platform: " << RV1126_SDK_NAME << '\n'
              << "target architecture: ARMv7-A / Cortex-A7 / hard-float" << '\n'
              << "cross compiler: " << RV1126_SDK_TOOLCHAIN << '\n'
              << "target C library: " << RV1126_SDK_C_LIBRARY << std::endl;
    const MPP_RET result = mpp_check_support_format(MPP_CTX_ENC, MPP_VIDEO_CodingAVC);
    if (result != MPP_OK) {
        std::cerr << "MPP H.264 encoder query failed: " << result << '\n';
        return 1;
    }

    isp::IspOptions isp_options;
    isp::IspController isp_controller;
    std::string isp_error;
    if (!isp_controller.Prepare(isp_options, isp_error)) {
        std::cerr << "ISP prepare failed: " << isp_error << '\n';
        return 1;
    }
    std::cout << "ISP prepared for " << isp_controller.Topology().sensor_entity << std::endl;

    V4L2CaptureConfig config;
    config.device = "/dev/video19";
    config.width = 1920;
    config.height = 1080;
    config.pixel_format = PixelFormat::kNV12;
    config.frame_rate = {30, 1};
    config.allow_negotiation = true;
    config.prefer_separate_memory_planes = false;
    config.delivery_mode = V4L2DeliveryMode::MmapLease;
    config.frame_interval_device = isp_controller.SensorDevice();

    auto capture_ptr = std::make_unique<V4L2VideoCapture>(config);
    VideoCaptureSessionConfig session_config;
    auto session = VideoCaptureSession(std::move(capture_ptr), session_config);

    session.SetFrameCallback([](const CaptureReadResult& result) {
        if (result.status == CaptureReadStatus::Frame && result.frame) {
            std::cout << "Captured frame " << result.sequence << ": "
                      << result.frame->Width() << 'x' << result.frame->Height()
                      << ", " << result.frame->view.PlaneCount() << " planes, "
                      << result.frame->view.TotalSize() << " bytes\n";
        } else if (result.status == CaptureReadStatus::RetryableError) {
            std::cerr << "Capture retryable error: " << (result.error ? result.error->message : "unknown") << '\n';
        } else if (result.status == CaptureReadStatus::FatalError) {
            std::cerr << "Capture fatal error: " << (result.error ? result.error->message : "unknown") << '\n';
        }
    });

    // RV1126 HDR2 需要先启动 RKAIQ 的长短曝光输入，再启动 ISPP 输出。
    if (!isp_controller.Start(isp_error)) {
        std::cerr << "ISP start failed: " << isp_error << '\n';
        session.Stop();
        isp_controller.Reset();
        return 1;
    }
    std::cout << "ISP 3A started" << std::endl;
    
    const auto start_result = session.Start();
    if (!start_result.Succeed()) {
        std::cerr << "Capture start failed: "
                  << (start_result.error ? start_result.error->message : "unknown error") << '\n';
        isp_controller.Reset();
        return 1;
    }
    
    const auto capture_info = session.GetVideoInfo();
    std::cout << "Capture opened: " << capture_info.width << 'x' << capture_info.height
              << " at " << capture_info.frame_rate.num << '/'
              << capture_info.frame_rate.den << " fps" << std::endl;



    std::cout << "Capturing on " << config.device << ", press Ctrl+C to stop..." << std::endl;
    int signal_received = 0;
    while (session.GetState() == VideoCaptureSession::State::Running) {
        const timespec timeout{0, 100000000};
        signal_received = sigtimedwait(&exit_signals, nullptr, &timeout);
        if (signal_received >= 0) {
            break;
        }
        if (errno != EAGAIN && errno != EINTR) {
            std::cerr << "Failed while waiting for a stop signal: " << errno << '\n';
            break;
        }
    }
    if (signal_received >= 0) {
        std::cout << "\nReceived signal " << signal_received << ", stopping capture" << std::endl;
    }

    session.Stop();
    const bool isp_stopped = isp_controller.Stop(isp_error);
    isp_controller.Reset();
    if (!isp_stopped) {
        std::cerr << "ISP stop failed: " << isp_error << '\n';
        return 1;
    }
    if (const auto error = session.LastError()) {
        std::cerr << "Capture session failed: " << error->message << '\n';
        return 1;
    }
    std::cout << "Captured " << session.FramesReceived() << " frames total" << std::endl;
    return 0;
}
