#pragma once

#include "VideoColor.h"

#include <Windows.h>
#include <mfapi.h>
#include <mftransform.h>
#include <mfobjects.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace s24 {
class H264Decoder {
public:
    using FrameCallback = std::function<void(const std::vector<std::uint8_t>&, std::uint64_t, UINT, UINT, VideoColor)>;
    explicit H264Decoder(FrameCallback callback);
    ~H264Decoder();
    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    bool configure(const std::vector<std::uint8_t>& codec_config, std::uint32_t width,
                   std::uint32_t height, std::uint32_t fps, std::wstring& error);
    bool decode(const std::vector<std::uint8_t>& encoded, std::uint64_t pts_us, std::wstring& error);
    using GpuCallback=std::function<void(IMFSample*,UINT,UINT,VideoColor)>;
    void set_gpu_callback(GpuCallback callback) { gpu_callback_=std::move(callback); }
    void reset() noexcept;
    void flush(const std::vector<std::uint8_t>& config);
    bool hardware_active() const noexcept { return hardware_active_; }
    VideoColor color() const noexcept { return color_; }

private:
    bool drain(std::wstring& error);
    bool consume_output(IMFSample* sample, std::wstring& error);
    FrameCallback callback_;
    GpuCallback gpu_callback_;
    IMFTransform* transform_{};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> device_manager_;
    bool hardware_active_{};
    std::vector<std::uint8_t> pending_config_;
    std::uint32_t width_{};
    std::uint32_t height_{};
    std::uint32_t fps_{};
    VideoColor color_{};
    bool color_known_{};
};
} // namespace s24
