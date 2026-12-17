# Rockchip MPP（RV1126）

`lib/` 中的 ARM32 hard-float 库来自原 DMS31V2 工程的 `output/rootfs/usr/lib/librockchip_mpp.so.1`，与同一工程的 `lib/dms31v2/librockchip_mpp.so` 字节一致。库的 SONAME 为 `librockchip_mpp.so.1`。
`include/` 来自 RV1126 SDK 的 `external/mpp/inc/`，源码提交为 `7ae604113808e79d8199859704218b935654c655`，与库内嵌的版本 `7ae6041` 一致。

`librockchip_mpp.so.1` 的 SHA-256 为 `d819db9f351b1e2e44c15b3a89931de699677668629b0c72f5cb308d3b1ee64a`。公共头文件保留 Rockchip 的版权和许可声明，Apache 2.0 许可证见 [LICENSE](LICENSE)。

从工程根目录执行：

```bash
cmake -S . -B build-rv1126 -DCMAKE_TOOLCHAIN_FILE=cmake/rv1126_sdk.cmake
cmake --build build-rv1126 --parallel 2
```

板上已有匹配的 `librockchip_mpp.so.1` 时，可直接运行交叉编译产物 `rv1126_dms`。如果板上的默认库搜索路径找不到该库，可以把项目中的 `librockchip_mpp.so.1` 放在应用旁的 `lib/` 目录，在应用目录执行：

```bash
LD_LIBRARY_PATH="$PWD/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ./rv1126_dms
```

示例调用 `mpp_check_support_format`，查询库是否列出 H.264 编码支持。验证实际硬件编码需要在板上初始化编码器并送入视频帧。
