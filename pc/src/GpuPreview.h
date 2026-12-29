#pragma once
#include "VideoColor.h"
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdint>
#include <span>
#include <mfobjects.h>
namespace s24 {
class GpuPreview {
public:
    HRESULT render(HWND window, std::span<const std::uint8_t> nv12, UINT width, UINT height, VideoColor color);
    HRESULT render_surface(HWND window,IMFSample* sample,UINT width,UINT height,VideoColor color);
    void reset();
private:
    HRESULT initialize(HWND window, UINT width, UINT height, VideoColor color, ID3D11Device* external=nullptr);
    HRESULT present(HWND window,ID3D11Texture2D* input,UINT slice,UINT width,UINT height);
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> input_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
    UINT width_{}, height_{}, output_width_{}, output_height_{};
    VideoColor color_{};
};
}
