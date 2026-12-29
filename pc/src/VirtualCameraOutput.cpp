#include "VirtualCameraOutput.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <d3d11_1.h>
#include <dxgi.h>
#include <thread>

namespace s24 {
using Microsoft::WRL::ComPtr;

namespace {
void normalize_color(std::vector<std::uint8_t>& nv12, VideoColor color) {
    const float yScale = color.full_range ? 219.0f / 255.0f : 1.0f;
    const float uvScale = color.full_range ? 224.0f / 255.0f : 1.0f;
    const int yOffset = color.full_range ? 0 : 16;
    constexpr int scale = 1 << 12;
    std::array<int, 256> luminance{};
    for (int y = 0; y < 256; ++y)
        luminance[y] = std::lround((16 + (y - yOffset) * yScale) * scale);
    auto yCode = [](int value) { return static_cast<std::uint8_t>(std::clamp((value + scale / 2) / scale, 16, 235)); };
    auto uvCode = [](float value) { return static_cast<std::uint8_t>(std::clamp(std::lround(value + 128.0f), 16L, 240L)); };

    // Each chroma pair describes 2x2 luma samples. Compose the BT.601 inverse
    // matrix with the BT.709 forward matrix in YCbCr so no RGB frame is needed.
    auto* uv = nv12.data() + frames::y_bytes;
    for (UINT row = 0; row < frames::height; row += 2) {
        auto* top = nv12.data() + row * frames::width;
        auto* bottom = top + frames::width;
        for (UINT x = 0; x < frames::width; x += 2) {
            const float u = (uv[x] - 128) * uvScale;
            const float v = (uv[x + 1] - 128) * uvScale;
            const int shift = color.bt709 ? 0 : std::lround((-0.118188f * u - 0.212685f * v) * (219.0f / 224.0f) * scale);
            uv[x] = uvCode(color.bt709 ? u : 1.018640f * u + 0.114618f * v);
            uv[x + 1] = uvCode(color.bt709 ? v : 0.075049f * u + 1.025327f * v);
            top[x] = yCode(luminance[top[x]] + shift);
            top[x + 1] = yCode(luminance[top[x + 1]] + shift);
            bottom[x] = yCode(luminance[bottom[x]] + shift);
            bottom[x + 1] = yCode(luminance[bottom[x + 1]] + shift);
        }
        uv += frames::width;
    }
}
}

HRESULT VirtualCameraOutput::initialize(ID3D11Device* device, UINT width, UINT height,
                                        UINT texture_width, UINT texture_height, VideoColor color) {
    staging_.Reset();
    output_view_.Reset();
    scaled_.Reset();
    processor_.Reset();
    enumerator_.Reset();
    video_context_.Reset();
    video_.Reset();
    device_ = device;
    device_->GetImmediateContext(&context_);
    width_ = width;
    height_ = height;
    texture_width_ = texture_width;
    texture_height_ = texture_height;
    color_ = color;

    const bool needs_processing = width != frames::width || height != frames::height || color != virtual_camera_color;
    D3D11_TEXTURE2D_DESC texture{};
    texture.Width = needs_processing ? frames::width : texture_width;
    texture.Height = needs_processing ? frames::height : texture_height;
    texture.MipLevels = texture.ArraySize = 1;
    texture.Format = DXGI_FORMAT_NV12;
    texture.SampleDesc.Count = 1;
    if (needs_processing) {
        HRESULT hr = device_.As(&video_);
        if (SUCCEEDED(hr)) hr = context_.As(&video_context_);
        if (FAILED(hr)) return hr;

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputWidth = texture_width;
        content.InputHeight = texture_height;
        content.OutputWidth = texture.Width;
        content.OutputHeight = texture.Height;
        content.InputFrameRate = content.OutputFrameRate = {frames::default_fps, 1};
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        hr = video_->CreateVideoProcessorEnumerator(&content, &enumerator_);
        if (SUCCEEDED(hr)) hr = video_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
        texture.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (SUCCEEDED(hr)) hr = device_->CreateTexture2D(&texture, nullptr, &scaled_);
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
        view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (SUCCEEDED(hr)) hr = video_->CreateVideoProcessorOutputView(scaled_.Get(), enumerator_.Get(), &view, &output_view_);
        if (FAILED(hr)) return hr;

        ComPtr<ID3D11VideoContext1> colorContext;
        if (SUCCEEDED(video_context_.As(&colorContext))) {
            colorContext->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, color.dxgi());
            colorContext->VideoProcessorSetOutputColorSpace1(processor_.Get(), virtual_camera_color.dxgi());
        } else {
            const auto inputColor = color.d3d();
            const auto outputColor = virtual_camera_color.d3d();
            video_context_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &inputColor);
            video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(), &outputColor);
        }
        video_context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
        const RECT source{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        const RECT target{0, 0, frames::width, frames::height};
        video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &source);
        video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &target);
        video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &target);
    }

    texture.BindFlags = 0;
    texture.Usage = D3D11_USAGE_STAGING;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_height_ = texture.Height;
    return device_->CreateTexture2D(&texture, nullptr, &staging_);
}

HRESULT VirtualCameraOutput::process(ID3D11Texture2D* texture, UINT slice) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    desc.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> input;
    const HRESULT hr = video_->CreateVideoProcessorInputView(texture, enumerator_.Get(), &desc, &input);
    if (FAILED(hr)) return hr;

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input.Get();
    return video_context_->VideoProcessorBlt(processor_.Get(), output_view_.Get(), 0, 1, &stream);
}

HRESULT VirtualCameraOutput::publish(IMFSample* sample, UINT width, UINT height, VideoColor color,
                                      std::uint64_t sequence) {
    if (!writer_.open_existing()) return S_FALSE;
    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<IMFDXGIBuffer> dxgi;
    ComPtr<ID3D11Texture2D> texture;
    UINT slice{};
    HRESULT hr = sample->GetBufferByIndex(0, &buffer);
    if (SUCCEEDED(hr)) hr = buffer.As(&dxgi);
    if (SUCCEEDED(hr)) hr = dxgi->GetResource(IID_PPV_ARGS(&texture));
    if (SUCCEEDED(hr)) hr = dxgi->GetSubresourceIndex(&slice);
    if (FAILED(hr)) return hr;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_NV12 || desc.Width < width || desc.Height < height || desc.MipLevels != 1)
        return E_INVALIDARG;
    ComPtr<ID3D11Device> device;
    texture->GetDevice(&device);
    if (!staging_ || device_.Get() != device.Get() || width_ != width || height_ != height ||
        texture_width_ != desc.Width || texture_height_ != desc.Height || color_ != color) {
        hr = initialize(device.Get(), width, height, desc.Width, desc.Height, color);
        if (FAILED(hr)) return hr;
    }

    // Bypass the video processor if the decoded size and color already match.
    // Copy the entire coded surface so the UV offset remains valid.
    if (scaled_) {
        hr = process(texture.Get(), slice);
        if (FAILED(hr)) return hr;
        context_->CopyResource(staging_.Get(), scaled_.Get());
    } else {
        context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, texture.Get(), slice, nullptr);
    }

    // Avoid holding the shared immediate context while waiting for the GPU.
    using namespace std::chrono_literals;
    context_->Flush();
    const auto deadline = std::chrono::steady_clock::now() + 50ms;
    D3D11_MAPPED_SUBRESOURCE map{};
    while (true) {
        hr = context_->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
        if (hr != DXGI_ERROR_WAS_STILL_DRAWING) break;
        if (std::chrono::steady_clock::now() >= deadline) return S_FALSE;
        std::this_thread::sleep_for(1ms);
    }
    if (FAILED(hr)) return hr;

    const auto* y = static_cast<const std::uint8_t*>(map.pData);
    const auto* uv = y + static_cast<std::size_t>(map.RowPitch) * staging_height_;
    const bool written = writer_.write_nv12_planes(y, uv, map.RowPitch, sequence);
    context_->Unmap(staging_.Get(), 0);
    return written ? S_OK : S_FALSE;
}

HRESULT VirtualCameraOutput::publish(std::span<const std::uint8_t> nv12, UINT width, UINT height,
                                      VideoColor color, std::uint64_t sequence) {
    if (!writer_.open_existing()) return S_FALSE;
    if (nv12.size() != static_cast<std::size_t>(width) * height * 3 / 2) return E_INVALIDARG;
    const bool sameSize = width == frames::width && height == frames::height;
    if (sameSize) {
        if (color == virtual_camera_color)
            return writer_.write_nv12(nv12.data(), width, height, width, sequence, 0) ? S_OK : S_FALSE;
        scaled_cpu_.assign(nv12.begin(), nv12.end());
    } else {
        if (width != 2 * frames::width || height != 2 * frames::height) return E_INVALIDARG;

        scaled_cpu_.resize(frames::frame_bytes);
        auto downsample = [width]<UINT step>(const auto* source, auto* target, UINT rows) {
            for (UINT y = 0; y < rows; ++y) {
                const auto* top = source + static_cast<std::size_t>(2 * y) * width;
                const auto* bottom = top + width;
                auto* row = target + static_cast<std::size_t>(y) * frames::width;
                for (UINT x = 0; x < frames::width; ++x) {
                    const UINT left = 2 * x - x % step;
                    row[x] = static_cast<std::uint8_t>((top[left] + top[left + step] +
                                                       bottom[left] + bottom[left + step] + 2) / 4);
                }
            }
        };
        downsample.operator()<1>(nv12.data(), scaled_cpu_.data(), frames::height);
        downsample.operator()<2>(nv12.data() + static_cast<std::size_t>(width) * height,
                                scaled_cpu_.data() + frames::y_bytes, frames::height / 2);
    }
    if (color != virtual_camera_color) normalize_color(scaled_cpu_, color);
    return writer_.write_nv12(scaled_cpu_.data(), frames::width, frames::height, frames::width, sequence, 0)
        ? S_OK : S_FALSE;
}
}
