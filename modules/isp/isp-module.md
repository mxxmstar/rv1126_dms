# RV1126 ISP 控制器

本模块将 RV1126 SDK 的 RKAIQ API 封装为 `IspController`，用于传感器发现、IQ 目录选择、3A 初始化及启动/停止管理。后端链接项目随附的 `librkaiq.so`，该文件与 DMS31V2 Rootfs 库校验值一致；运行时仍从板端 `/usr/lib/librkaiq.so` 加载。

**依赖**：RKAIQ 库


## 默认配置

- 摄像头索引 0，对应板上 GC2093。
- 传感器子设备 `/dev/v4l-subdev3`。
- IQ 目录 `/etc/scene_auto/sensor_gc2093`。
- 工作模式 `RK_AIQ_WORKING_MODE_ISP_HDR2`。
- 默认摄像头由 `rk_aiq_uapi_sysctl_enumStaticMetas()` 枚举。`expected_sensor` 可用于确认枚举结果。

这些路径与模式都可通过 `IspOptions` 覆盖。Probe 只枚举摄像头信息并检查 IQ 目录，不初始化 ISP。Prepare 设置 `HDR_MODE` 并创建 RKAIQ context。V4L2 采集设备 STREAMON 后调用 Start，停机时先关闭采集再调用 Stop/Reset。

## 独立探测

```bash
./isp_probe
./isp_probe --prepare
```

`--prepare` 会占用 ISP，完成准备后立即释放。运行时须保证没有 `ipsys`、`alg` 或其他 ISP 服务占用相机链路。

## 持续采集顺序

`rv1126_dms` 主程序按以下顺序工作：

1. Prepare RKAIQ，选择 GC2093 的 HDR2 工作模式。
2. 启动 V4L2 `VideoCaptureSession`。
3. 启动 RKAIQ 3A 控制循环。
4. 收到退出信号或任一组件报错后，停止采集并释放 ISP。

启动失败会显示对应组件和返回错误。采集帧由 `VideoCaptureSession` 的帧回调处理。

重新交叉编译：

```bash
cd /home/mx/rv1126_dms
cmake --build build-rv1126 --parallel 4
```
