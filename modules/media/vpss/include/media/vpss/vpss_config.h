#pragma once

#include "media/media_frame.h"

#include <optional>

/// @brief VPSS 缩放输出配置。
struct VpssScaleConfig {
    int output_width_{0};
    int output_height_{0};
    PixelFormat output_pixel_format_{PixelFormat::kNV12};

    bool IsValid() const;
};

/// @brief VPSS 图像变换配置。
struct VpssConfig {
    std::optional<VpssScaleConfig> scale;

    bool IsValid() const;
};
