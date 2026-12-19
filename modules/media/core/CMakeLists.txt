add_library(media_core STATIC
    src/buffer_lease.cpp
    src/media_frame.cpp
    src/media_timestamp.cpp
    src/linux/cpu_mapping_pool.cpp
    src/linux/dmabuffer.cpp
    src/linux/dmabuffer_pool.cpp)
add_library(Media::Core ALIAS media_core)
target_include_directories(media_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(media_core PUBLIC cxx_std_17)
