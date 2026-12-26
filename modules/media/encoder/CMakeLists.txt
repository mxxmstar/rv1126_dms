add_library(media_encoder STATIC
    src/encoder_config.cpp
    src/mpp_encoder.cpp)
add_library(Media::Encoder ALIAS media_encoder)

target_compile_definitions(media_encoder PUBLIC MEDIA_HW_ENCODER=1)

target_include_directories(media_encoder PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(media_encoder PUBLIC Media::Core
                                      PRIVATE pthread Rockchip::MPP Common::Logger)

target_compile_features(media_encoder PUBLIC cxx_std_17)