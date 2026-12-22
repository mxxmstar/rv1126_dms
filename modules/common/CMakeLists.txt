# logger 接口库
add_library(common_logger INTERFACE)
add_library(Common::Logger ALIAS common_logger)

target_include_directories(common_logger INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_link_libraries(common_logger INTERFACE spdlog::spdlog pthread)