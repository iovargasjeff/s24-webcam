#pragma once

#include <d3d11.h>

namespace s24 {
struct VideoColor {
    bool bt709 = true;
    bool full_range = false;
    bool operator==(const VideoColor&) const = default;

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE d3d() const noexcept {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};
        color.YCbCr_Matrix = bt709;
        color.Nominal_Range = full_range ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                        : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        return color;
    }

    DXGI_COLOR_SPACE_TYPE dxgi() const noexcept {
        if (bt709)
            return full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
        return full_range ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
    }
};

inline constexpr VideoColor virtual_camera_color{};
}
