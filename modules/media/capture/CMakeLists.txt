add_library(media_capture STATIC
    src/capture_queue.cpp
    src/v4l2_video_capture.cpp
    src/video_capture_session.cpp)
add_library(Media::Capture ALIAS media_capture)
target_include_directories(media_capture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(media_capture PRIVATE -pthread)
target_link_libraries(media_capture PUBLIC Media::Core PRIVATE pthread Common::Logger)
