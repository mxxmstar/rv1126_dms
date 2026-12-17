# 声明这是面向 Linux ARMv7-A 的交叉编译工程。
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armv7-a)

# SDK 根目录可通过 CMake 参数 RV1126_SDK_ROOT 覆盖。
set(RV1126_SDK_ROOT "/opt/sdk/RV1126" CACHE PATH "Rockchip RV1126 SDK root")
# 使用 SDK 自带的 ARM hard-float GCC 8.3 工具链。
set(RV1126_SDK_TOOLCHAIN_ROOT
    "${RV1126_SDK_ROOT}/prebuilts/gcc/linux-x86/arm/gcc-arm-8.3-2019.03-x86_64-arm-linux-gnueabihf"
    CACHE PATH "RV1126 ARM hard-float toolchain root")
set(RV1126_SDK_SYSROOT
    "${RV1126_SDK_TOOLCHAIN_ROOT}/arm-linux-gnueabihf/libc"
    CACHE PATH "RV1126 target system root")

# 指定 C/C++ 交叉编译器，并让头文件和链接库来自目标 sysroot。
set(CMAKE_C_COMPILER
    "${RV1126_SDK_TOOLCHAIN_ROOT}/bin/arm-linux-gnueabihf-gcc")
set(CMAKE_CXX_COMPILER
    "${RV1126_SDK_TOOLCHAIN_ROOT}/bin/arm-linux-gnueabihf-g++")
set(CMAKE_SYSROOT "${RV1126_SDK_SYSROOT}")
# 配置阶段只编译静态库探测项，避免尝试运行 ARM 目标程序。
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# RV1126 使用 Cortex-A7、NEON/VFPv4 和 hard-float ABI。
set(_rv1126_cpu_flags "-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard")
set(CMAKE_C_FLAGS_INIT "${_rv1126_cpu_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_rv1126_cpu_flags}")
set(CMAKE_EXE_LINKER_FLAGS_INIT
    "-Wl,-rpath-link,${CMAKE_SYSROOT}/usr/lib/arm-linux-gnueabihf")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT}")

# 查找头文件、库和 CMake 包时只搜索目标 sysroot；构建工具仍使用主机版本。
set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# 尽早报告 SDK 工具链或 sysroot 路径错误。
if(NOT EXISTS "${CMAKE_CXX_COMPILER}")
    message(FATAL_ERROR "RV1126 SDK compiler not found: ${CMAKE_CXX_COMPILER}")
endif()
if(NOT EXISTS "${CMAKE_SYSROOT}/usr/include/features.h")
    message(FATAL_ERROR "RV1126 SDK sysroot not found: ${CMAKE_SYSROOT}")
endif()
