#include "media/vpss/vpss_config.h"

bool VpssScaleConfig::IsValid() const
{
    return output_pixel_format_ == PixelFormat::kNV12 &&
        output_width_ >= 2 && output_width_ <= 8192 && output_width_ % 2 == 0 &&
        output_height_ >= 2 && output_height_ <= 8192 && output_height_ % 2 == 0;
}

bool VpssConfig::IsValid() const
{
    return !scale || scale->IsValid();
}
