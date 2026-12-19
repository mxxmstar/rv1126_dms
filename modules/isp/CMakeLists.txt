# RKAIQ SDK 路径配置
set(RKAIQ_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/rkaiq" CACHE PATH "RV1126 RKAIQ headers and board-compatible library")
if(NOT EXISTS "${RKAIQ_ROOT}/include/uAPI/rk_aiq_user_api_sysctl.h" OR
   NOT EXISTS "${RKAIQ_ROOT}/lib/librkaiq.so")
    message(FATAL_ERROR "RV1126 RKAIQ SDK files are missing under ${RKAIQ_ROOT}")
endif()

# RKAIQ 共享库 
add_library(Rockchip::RKAIQ SHARED IMPORTED GLOBAL)
set_target_properties(Rockchip::RKAIQ PROPERTIES
    IMPORTED_LOCATION "${RKAIQ_ROOT}/lib/librkaiq.so"
    IMPORTED_SONAME "librkaiq.so"
    INTERFACE_INCLUDE_DIRECTORIES
        "${RKAIQ_ROOT}/include/uAPI;${RKAIQ_ROOT}/include/common;${RKAIQ_ROOT}/include/xcore;${RKAIQ_ROOT}/include/algos;${RKAIQ_ROOT}/include/ipc_server;${RKAIQ_ROOT}/include/iq_parser")

# 构建静态库 isp_controller
add_library(isp_controller STATIC
    src/isp_controller.cpp
    src/rockchip/rv1126_isp.cpp)
add_library(Isp::Controller ALIAS isp_controller)
target_include_directories(isp_controller PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(isp_controller PRIVATE Rockchip::RKAIQ pthread)
target_compile_options(isp_controller PRIVATE -Wall -Wextra -Wpedantic)

add_executable(isp_probe examples/isp_probe.cpp)
target_link_libraries(isp_probe PRIVATE Isp::Controller)
set_target_properties(isp_probe PROPERTIES SKIP_BUILD_RPATH TRUE)

add_executable(video_capture_loop examples/video_capture_loop.cpp)
target_link_libraries(video_capture_loop PRIVATE Isp::Controller Media::Capture)
set_target_properties(video_capture_loop PROPERTIES SKIP_BUILD_RPATH TRUE)
