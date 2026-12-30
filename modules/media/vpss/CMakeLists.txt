set(RGA_ROOT "${PROJECT_SOURCE_DIR}/third_party/rga")
add_library(Rockchip::RGA SHARED IMPORTED)
set_target_properties(Rockchip::RGA PROPERTIES
    IMPORTED_LOCATION "${RGA_ROOT}/lib/librga.so.2"
    IMPORTED_SONAME "librga.so.2"
    INTERFACE_INCLUDE_DIRECTORIES "${RGA_ROOT}/include")

add_library(rockchip_rga_drm SHARED IMPORTED)
set_target_properties(rockchip_rga_drm PROPERTIES
    IMPORTED_LOCATION "${RGA_ROOT}/lib/libdrm.so.2"
    IMPORTED_SONAME "libdrm.so.2")

add_library(media_vpss STATIC
    src/vpss_config.cpp
    src/rga_vpss.cpp)
add_library(Media::Vpss ALIAS media_vpss)
target_include_directories(media_vpss PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(media_vpss PUBLIC Media::Core PRIVATE Rockchip::RGA rockchip_rga_drm Rockchip::MPP)
target_compile_features(media_vpss PUBLIC cxx_std_17)
