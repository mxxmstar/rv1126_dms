当前工程 `/home/mx/rv1126_dms` 用 **CMake + GNU Make** 在 WSL2 上构建，调用 RV1126 SDK 自带的 **GCC 8.3**，将 C++17 源码交叉编译为 **ARM32 hard-float** 程序。下面的命令生成应用和 ISP 示例。U-Boot、Kernel 和 Rootfs 由 BSP 工程另行构建。


**1. 首次配置并生成 Makefile**

在 WSL2 的工程目录中执行：

```bash
cmake -S . -B build-rv1126 \
  -G "Unix Makefiles" \
  -DCMAKE_TOOLCHAIN_FILE=cmake/rv1126_sdk.cmake \
  -DCMAKE_BUILD_TYPE=Release
```

- `-S .` 指向包含顶层 `CMakeLists.txt` 的源码目录。
- `-B build-rv1126` 指定构建目录。CMake 把 `CMakeCache.txt`、Makefile 和后续产物都放在这里。
- `-G "Unix Makefiles"` 选择 GNU Make。在 WSL 中需要安装 `make`。
- `-DCMAKE_TOOLCHAIN_FILE=...` 让 CMake 选用 `/opt/sdk/RV1126` 下的 `arm-linux-gnueabihf-g++` 和目标 sysroot。编译器在 WSL 上运行，程序使用目标板的 ARM 指令集及 glibc 2.28 系统接口。
- `-DCMAKE_BUILD_TYPE=Release` 选择发布构建。若要调试或更换 SDK 路径，用另一个构建目录生成，避免沿用旧缓存。

这一步读入各模块的 `CMakeLists.txt`，生成构建规则。 [顶层 CMakeLists.txt](../CMakeLists.txt) · [RV1126 工具链配置](../cmake/rv1126_sdk.cmake)

**2. 编译全部目标，或只编译 ISP 示例**

```bash
# 编译主程序和全部示例
cmake --build build-rv1126 --parallel 4

# 只编译 ISP 示例，以及它们依赖的模块
cmake --build build-rv1126 --target isp_probe video_capture_loop --parallel 4
```

日常修改 `.cpp` 或头文件后，直接重跑 `cmake --build` 即可。想看实际传给编译器和链接器的命令时，加 `--verbose`。

**3. 查看产物并在板端运行**

先在 WSL 确认生成的是 ARM 程序，以及它要求哪些动态库：

```bash
file build-rv1126/rv1126_dms
readelf -d build-rv1126/rv1126_dms | grep NEEDED
```

主程序的依赖包含 `librkaiq.so` 和 `librockchip_mpp.so.1`。使用当前 DMS31V2 固件时，板端已有对应库。构建自己的 Rootfs 时，这两份运行库及对应的 GC2093 IQ 文件需要纳入镜像。主程序默认使用 `/dev/video19` 采集，通过 `/dev/v4l-subdev3` 查询传感器帧率，IQ 目录为 `/etc/scene_auto/sensor_gc2093`。 [主程序入口](../main.cpp)

把新生成的二进制放到 `192.168.66.241` 挂载的 `/mnt/nfs` 后，可以先只读探测：

```bash
cd /mnt/nfs
./isp_probe --probe-only
```

`--probe-only` 可以在 `ipsys`、`alg` 运行时执行。运行 `./isp_probe`、`./video_capture_loop` 或 `./rv1126_dms` 前，需要先释放原应用占用的 ISP 和采集节点，并处理 `wtd.sh` 自动拉起进程的情况。

**4. 运行 DMA-BUF 零拷贝编码**

在板端运行主程序并指定输出文件。按 Ctrl+C 停止，程序会写完剩余 H.264 数据并关闭文件。

```bash
cd /mnt/nfs
./rv1126_dms capture.h264
```

主程序先启动 RKAIQ，再从 `/dev/video19` 请求 1920×1080、30 fps 的 NV12。采集使用 `DmaBufferExport`，通过 `VIDIOC_EXPBUF` 导出驱动分配的缓冲区，再将 fd 直接交给 MPP。V4L2 的队列类型由内核定义为 `V4L2_MEMORY_MMAP`，应用关闭了采集帧的 CPU 映射，原始像素直接从采集设备传给编码器。

NV12 的 Y 和 UV 平面共享一个 fd。MPP 使用实际的 Y 行步长和行数定位 UV，在收到该帧的完整编码数据后归还采集缓冲区。首帧日志会打印 DMA-BUF 容量、Y 行步长和 UV 偏移。当前板的行步长为 1920 字节，UV 偏移为 2073600 字节，导出容量为 3133440 字节。 [主程序入口](../main.cpp)
