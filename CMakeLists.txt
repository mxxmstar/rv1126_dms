cmake_minimum_required(VERSION 3.16)
project(rv1126_dms LANGUAGES CXX)

# 示例使用 C++17；此标准与 RV1126 SDK 自带的 GCC 8.3 兼容。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 构建最小示例程序，输出当前目标板和 SDK 工具链信息。
add_executable(rv1126_dms main.cpp)

# 将 SDK 信息作为编译定义传入程序，便于在板端确认构建目标。
target_compile_definitions(rv1126_dms PRIVATE
    RV1126_SDK_NAME="Rockchip RV1126 SDK"
    RV1126_SDK_TOOLCHAIN="GNU GCC 8.3.0"
    RV1126_SDK_C_LIBRARY="Buildroot glibc 2.28")
