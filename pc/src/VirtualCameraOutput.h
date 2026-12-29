#pragma once

#include "SharedFrame.h"
#include "VideoColor.h"
#include <mfobjects.h>
#include <span>
#include <wrl/client.h>
#include <vector>

namespace s24 {
class VirtualCameraOutput {
public:
    explicit VirtualCameraOutput(frames::SharedFrameWriter& writer) : writer_(writer) {}
    HRESULT publish(IMFSample* sample, UINT width, UINT height, VideoColor color, std::uint64_t sequence);
    HRESULT publish(std::span<const std::uint8_t> nv12, UINT width, UINT height, VideoColor color, std::uint64_t sequence);

private:
    HRESULT initialize(ID3D11Device* device, UINT width, UINT height, UINT texture_width, UINT texture_height,
                       VideoColor color);
    HRESULT process(ID3D11Texture2D* texture, UINT slice);

    frames::SharedFrameWriter& writer_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_view_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> scaled_, staging_;
    UINT width_{}, height_{}, texture_width_{}, texture_height_{}, staging_height_{};
    VideoColor color_{};
    std::vector<std::uint8_t> scaled_cpu_;
};
}
