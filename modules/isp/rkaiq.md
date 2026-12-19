# RKAIQ 介绍

## 三种工作模式

`RK_AIQ_WORKING_MODE_NORMAL`: **普通（单帧）模式**
- 摄像头传感器每次曝光只输出一帧RAW图像数据，ISP基于这单帧数据进行后续的降噪、色彩校正等处理。

- 适用场景：光线条件良好、动态范围（明暗对比）不极端的常规环境。

- 特点：延迟最低，资源消耗最少，是系统的默认工作模式。

`RK_AIQ_WORKING_MODE_ISP_HDR2`：**两帧HDR模式**
该模式旨在扩展图像的动态范围，让画面同时保留亮部和暗部的细节。

- 工作原理：传感器在一个HDR周期内，快速连续输出两帧不同曝光的RAW图，通常是一帧长曝光和一帧短曝光。
- 长曝光帧：能捕捉暗部细节，但高光区域容易过曝（饱和）。
- 短曝光帧：能保留高光细节，但暗部会因曝光不足而充满噪点。
- 合成处理：ISP的HDR Merge（融合）模块会将这两帧对齐并融合，通常策略是：暗部取长曝光信息，高光取短曝光信息，从而生成一帧兼具两者优点的最终图像。
- 适用场景：逆光、室内外混合光照等明暗反差较大的场景。

`RK_AIQ_WORKING_MODE_ISP_HDR3`：**三帧HDR模式**
这是更高阶的HDR模式，旨在提供比HDR2更平滑的过渡和更丰富的细节层次。
- 工作原理：传感器在单个周期内输出三帧不同曝光的RAW图，通常为长曝光（Long）+ 中曝光（Middle）+ 短曝光（Short）。
- 长曝光：负责暗部。
- 中曝光：负责中间亮度区域，在HDR2中，从长曝光到短曝光的切换可能存在不自然的过渡，中曝光的加入能更好地衔接。
- 短曝光：负责高光。
- 合成处理：ISP的融合算法会综合三帧信息，根据每个像素的亮度，加权选择最可靠的那一帧或几帧的数据进行融合。这能实现更自然的明暗过渡，并更有效地抑制运动伪影（鬼影）。
- 适用场景：对画质要求极高的高动态范围场景，如日落、舞台灯光等。

## RV1126 HDR2 采集刷屏与启动顺序

在 DMS31V2（RV1126 + GC2093，`192.168.66.82`）运行沿用 RK3399 启动顺序的 `video_capture_loop` 移植版，内核会反复打印 `rkcif_mipi_lvds: lost long frames` 和 `lost short frames`。通过 `strace` 和程序日志确认，RKAIQ 在 `/dev/video11` 和 `/dev/video12` 上执行 `VIDIOC_STREAMON` 失败，随后报 `hdr mipi start err: -9`。实测程序最终触发 `SIGSEGV`，退出码为 `139`。

该移植版先调用 `V4L2VideoCapture::Open()`，这一步已经对 `/dev/video19`（`rkispp_scale0`）执行了 `VIDIOC_STREAMON`。随后调用 `IspController::Start()` 时，RKAIQ 才启动 HDR2 长短曝光输入队列。当前固件上的正确顺序是：

1. 调用 `IspController::Prepare()`，选择 GC2093、HDR2 和 IQ 目录 `/etc/scene_auto/sensor_gc2093`。
2. 调用 `IspController::Start()`，让 RKAIQ 准备并启动 HDR2 输入链路。
3. 调用 `V4L2VideoCapture::Open()` 启动 `/dev/video19` 输出，再调用 `ReadFrame()`。
4. 结束时先调用 `V4L2VideoCapture::Close()`，再调用 `IspController::Stop()` 和 `Reset()`。

### 为什么 RK3399 和 RV1126 的启动顺序不同

两边都使用 `IspController`，但 `Start()` 调用的库和启动的链路不同。判断顺序时，要看 `Start()` 是否负责启动采集节点上游的硬件输入队列。

| 平台与 ISP 库 | `Prepare()` | `Start()` | 启动顺序 |
| --- | --- | --- | --- |
| NanoPC-T4 / RK3399，`librkisp.so` | 调用 `rkisp_cl_init()` 和 `rkisp_cl_prepare()`，配置传感器、ISP、统计和参数节点。 | 调用 `rkisp_cl_start()`，启动依赖 ISP 统计数据的 3A 控制循环。 | `Prepare()` → 采集节点 `STREAMON` → `Start()` |
| DMS31V2 / RV1126，`librkaiq.so`，GC2093 HDR2 | 枚举传感器，调用 `rk_aiq_uapi_sysctl_init()` 创建上下文并加载 IQ 配置。 | 调用 `rk_aiq_uapi_sysctl_prepare()` 和 `rk_aiq_uapi_sysctl_start()`，其中 HDR2 启动过程会启动长、短曝光的硬件输入队列。 | `Prepare()` → `Start()` → `/dev/video19` `STREAMON` |

RK3399 的顺序来自原 `embedded-device` 后端和设备服务流程。RV1126 的 `/dev/video19` 是下游 ISPP 输出。当前板上需要先由 RKAIQ 建立 HDR2 输入，再让这个输出节点启流。下文的旧版片段展示的是把 RK3399 顺序沿用到 RV1126 后的移植代码。新版顺序已在这套 DMS31V2 固件的 GC2093 HDR2 模式下验证。[RV1126 后端源码](src/rockchip/rv1126_isp.cpp)

### 旧版和新版代码对照

两版都已在下列片段之前调用 `IspController::Prepare()`，并把采集设备配置为 `/dev/video19`。以下节选展示了启动顺序和对应的失败处理。

**旧版（RV1126 移植版沿用 RK3399 顺序）**：先 `Open()`，对 `/dev/video19` 执行 `VIDIOC_STREAMON`，然后才 `Start()`。

```cpp
auto capture = std::make_unique<V4L2VideoCapture>(config);
const auto opened = capture->Open();
if (!opened.Succeed()) {
    std::cerr << "V4L2 Open failed: " << opened.error->message << '\n';
    isp_controller.Reset();
    return 1;
}
if (!isp_controller.Start(error)) {
    std::cerr << "ISP Start failed: " << error << '\n';
    capture->Close();
    isp_controller.Reset();
    return 1;
}
```

**新版（已实板验证）**：先 `Start()`，让 RKAIQ 启动 HDR2 输入链路，再 `Open()` 启动 ISPP 输出。

```cpp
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
```

新版的提前返回由局部对象的析构函数清理资源。正常取帧结束后，示例仍显式关闭采集并停止、释放 ISP。

调整顺序后，示例在同一块板上连续采到 **100 帧 1920×1080 NV12**，退出码为 `0`。连续 3 秒没有收到有效帧时，示例会报告超时并返回失败。启动时的 `media get entity by name: ... is null` 在成功运行中也会出现，排查时应重点看 `VIDIOC_STREAMON` 的返回值、实际帧数和程序退出码。

在 WSL2 重新编译示例：

```bash
cd /home/mx/rv1126_dms

cmake -S . -B build-rv1126 \
  -G "Unix Makefiles" \
  -DCMAKE_TOOLCHAIN_FILE=cmake/rv1126_sdk.cmake \
  -DCMAKE_BUILD_TYPE=Release

cmake --build build-rv1126 --target video_capture_loop --parallel 4
```
