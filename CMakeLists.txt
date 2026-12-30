cmake_minimum_required(VERSION 3.16)
project(rv1126_dms LANGUAGES CXX)

# 示例使用 C++17；此标准与 RV1126 SDK 自带的 GCC 8.3 兼容。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_TESTS "Build module tests" OFF)
if(BUILD_TESTS)
    enable_testing()
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^arm(v[0-9].*)?$" OR
   NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "请选择 RV1126 工具链：-DCMAKE_TOOLCHAIN_FILE=cmake/rv1126_sdk.cmake")
endif()

set(MPP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mpp")
add_library(Rockchip::MPP SHARED IMPORTED)
set_target_properties(Rockchip::MPP PROPERTIES
    IMPORTED_LOCATION "${MPP_ROOT}/lib/librockchip_mpp.so.1"
    IMPORTED_SONAME "librockchip_mpp.so.1"
    INTERFACE_INCLUDE_DIRECTORIES "${MPP_ROOT}/include")

# 配置 spdlog 构建选项
set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "Build static spdlog")
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "Disable spdlog examples")
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "Disable spdlog tests")
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "Disable spdlog benchmarks")
set(SPDLOG_FMT_EXTERNAL OFF CACHE BOOL "Use bundled fmt")
set(SPDLOG_FMT_EXTERNAL_HO OFF CACHE BOOL "Use bundled fmt")
set(SPDLOG_USE_STD_FORMAT OFF CACHE BOOL "Use fmt with C++17")

add_subdirectory(third_party/spdlog EXCLUDE_FROM_ALL)
add_subdirectory(modules/common)

add_subdirectory(modules/media/core)
add_subdirectory(modules/media/capture)
add_subdirectory(modules/media/encoder)
add_subdirectory(modules/media/vpss)
add_subdirectory(modules/isp)

add_executable(rv1126_dms main.cpp)
target_link_libraries(rv1126_dms PRIVATE Rockchip::MPP 
                                         Media::Capture 
                                         Media::Encoder
                                         Media::Vpss
                                         Isp::Controller
                                         Common::Logger)
# 由板端动态加载器从运行环境查找 MPP 库。
set_target_properties(rv1126_dms PROPERTIES SKIP_BUILD_RPATH TRUE)

# 将 SDK 信息作为编译定义传入程序，便于在板端确认构建目标。
target_compile_definitions(rv1126_dms PRIVATE
    RV1126_SDK_NAME="Rockchip RV1126 SDK"
    RV1126_SDK_TOOLCHAIN="GNU GCC 8.3.0"
    RV1126_SDK_C_LIBRARY="Buildroot glibc 2.28")
