#include "GpuPreview.h"
#include <algorithm>
#include <cstring>
namespace s24 {
using Microsoft::WRL::ComPtr;
void GpuPreview::reset() {
    download_.Reset();staging_.Reset();surface_.Reset();
    input_view_.Reset(); input_.Reset(); processor_.Reset(); enumerator_.Reset();
    swap_.Reset(); video_context_.Reset(); video_.Reset(); context_.Reset(); device_.Reset();
    width_=height_=output_width_=output_height_=0;
}
HRESULT GpuPreview::initialize(HWND window, UINT width, UINT height,ID3D11Device* external) {
    reset();
    UINT flags=D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr=S_OK;
    if(external) {device_=external;device_->GetImmediateContext(&context_);}
    else hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,flags,nullptr,0,
        D3D11_SDK_VERSION,&device_,nullptr,&context_);
    if(FAILED(hr)) return hr;
    if(FAILED(hr=device_.As(&video_)) || FAILED(hr=context_.As(&video_context_))) return hr;
    ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> adapter; ComPtr<IDXGIFactory2> factory;
    if(FAILED(hr=device_.As(&dxgi)) || FAILED(hr=dxgi->GetAdapter(&adapter)) ||
       FAILED(hr=adapter->GetParent(IID_PPV_ARGS(&factory)))) return hr;
    RECT bounds{}; GetClientRect(window,&bounds);
    output_width_=std::max<LONG>(1,bounds.right); output_height_=std::max<LONG>(1,bounds.bottom);
    DXGI_SWAP_CHAIN_DESC1 desc{}; desc.Width=output_width_; desc.Height=output_height_;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM; desc.SampleDesc.Count=1;
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount=2;
    desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if(FAILED(hr=factory->CreateSwapChainForHwnd(device_.Get(),window,&desc,nullptr,nullptr,&swap_))) return hr;
    factory->MakeWindowAssociation(window,DXGI_MWA_NO_ALT_ENTER);
    ComPtr<IDXGIDevice1> latency; if(SUCCEEDED(dxgi.As(&latency))) latency->SetMaximumFrameLatency(1);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat=D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth=width; content.InputHeight=height;
    content.OutputWidth=width; content.OutputHeight=height;
    content.InputFrameRate={60,1}; content.OutputFrameRate={60,1};
    content.Usage=D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if(FAILED(hr=video_->CreateVideoProcessorEnumerator(&content,&enumerator_)) ||
       FAILED(hr=video_->CreateVideoProcessor(enumerator_.Get(),0,&processor_))) return hr;
    D3D11_TEXTURE2D_DESC texture{}; texture.Width=width; texture.Height=height; texture.MipLevels=1;
    texture.ArraySize=1; texture.Format=DXGI_FORMAT_NV12; texture.SampleDesc.Count=1;
    texture.Usage=D3D11_USAGE_DEFAULT;
    if(FAILED(hr=device_->CreateTexture2D(&texture,nullptr,&input_))) return hr;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{};
    view.ViewDimension=D3D11_VPIV_DIMENSION_TEXTURE2D;
    if(FAILED(hr=video_->CreateVideoProcessorInputView(input_.Get(),enumerator_.Get(),&view,&input_view_))) return hr;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};
    color.YCbCr_Matrix=1; color.Nominal_Range=2; // BT.709, limited NV12.
    video_context_->VideoProcessorSetStreamColorSpace(processor_.Get(),0,&color);
    color={}; color.RGB_Range=0;
    video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(),&color);
    video_context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(),0,FALSE);
    width_=width; height_=height;
    return S_OK;
}
HRESULT GpuPreview::render(HWND window,std::span<const std::uint8_t> nv12,UINT width,UINT height) {
    if(nv12.size()!=static_cast<size_t>(width)*height*3/2) return E_INVALIDARG;
    HRESULT hr=S_OK;
    if(!device_ || width_!=width || height_!=height) if(FAILED(hr=initialize(window,width,height))) {reset();return hr;}
    context_->UpdateSubresource(input_.Get(),0,nullptr,nv12.data(),width,0);
    return present(window,input_.Get(),0,width,height);
}
HRESULT GpuPreview::render_surface(HWND window,IMFSample* sample,UINT width,UINT height) {
    ComPtr<IMFMediaBuffer> buffer;ComPtr<IMFDXGIBuffer> dxgi;
    ComPtr<ID3D11Texture2D> texture;ComPtr<ID3D11Device> device;
    HRESULT hr=sample->GetBufferByIndex(0,&buffer);UINT slice{};
    if(SUCCEEDED(hr))hr=buffer.As(&dxgi);
    if(SUCCEEDED(hr))hr=dxgi->GetResource(IID_PPV_ARGS(&texture));
    if(SUCCEEDED(hr))hr=dxgi->GetSubresourceIndex(&slice);
    if(FAILED(hr))return hr;
    texture->GetDevice(&device);
    if(device_.Get()!=device.Get() || width_!=width || height_!=height)
        if(FAILED(hr=initialize(window,width,height,device.Get())))return hr;
    return present(window,texture.Get(),slice,width,height);
}
HRESULT GpuPreview::present(HWND window,ID3D11Texture2D* input,UINT slice,UINT width,UINT height) {
    HRESULT hr=S_OK;surface_=input;surface_slice_=slice;
    RECT bounds{}; GetClientRect(window,&bounds);
    const UINT outW=std::max<LONG>(1,bounds.right), outH=std::max<LONG>(1,bounds.bottom);
    if(outW!=output_width_ || outH!=output_height_) {
        if(FAILED(hr=swap_->ResizeBuffers(0,outW,outH,DXGI_FORMAT_UNKNOWN,0))) {reset();return hr;}
        output_width_=outW; output_height_=outH;
    }
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};inputDesc.ViewDimension=D3D11_VPIV_DIMENSION_TEXTURE2D;
    inputDesc.Texture2D.ArraySlice=slice;
    input_view_.Reset();
    if(FAILED(hr=video_->CreateVideoProcessorInputView(input,enumerator_.Get(),&inputDesc,&input_view_)))return hr;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outputColor{};outputColor.RGB_Range=0;
    video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(),&outputColor);
    ComPtr<ID3D11Texture2D> back;
    if(FAILED(hr=swap_->GetBuffer(0,IID_PPV_ARGS(&back)))) return hr;
    ComPtr<ID3D11RenderTargetView> target;
    if(FAILED(hr=device_->CreateRenderTargetView(back.Get(),nullptr,&target))) return hr;
    const float black[4]={0,0,0,1}; context_->ClearRenderTargetView(target.Get(),black);
    ComPtr<ID3D11VideoProcessorOutputView> output;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{}; view.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
    if(FAILED(hr=video_->CreateVideoProcessorOutputView(back.Get(),enumerator_.Get(),&view,&output))) return hr;
    const double scale=std::min(outW/static_cast<double>(width),outH/static_cast<double>(height));
    const LONG drawW=static_cast<LONG>(width*scale), drawH=static_cast<LONG>(height*scale);
    RECT source{0,0,static_cast<LONG>(width),static_cast<LONG>(height)};
    RECT destination{(static_cast<LONG>(outW)-drawW)/2,(static_cast<LONG>(outH)-drawH)/2,0,0};
    destination.right=destination.left+drawW; destination.bottom=destination.top+drawH;
    video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(),0,TRUE,&source);
    video_context_->VideoProcessorSetStreamDestRect(processor_.Get(),0,TRUE,&destination);
    RECT full{0,0,static_cast<LONG>(outW),static_cast<LONG>(outH)};
    video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(),TRUE,&full);
    D3D11_VIDEO_PROCESSOR_STREAM stream{}; stream.Enable=TRUE; stream.pInputSurface=input_view_.Get();
    if(FAILED(hr=video_context_->VideoProcessorBlt(processor_.Get(),output.Get(),0,1,&stream))) return hr;
    hr=swap_->Present(0,DXGI_PRESENT_DO_NOT_WAIT);
    if(hr==DXGI_ERROR_WAS_STILL_DRAWING) return S_FALSE;
    if(FAILED(hr)) reset();
    return hr;
}
HRESULT GpuPreview::download_1080(std::vector<std::uint8_t>& result) {
    if(!surface_ || !input_view_)return E_UNEXPECTED;
    HRESULT hr=S_OK;
    if(!download_) {
        D3D11_TEXTURE2D_DESC desc{};desc.Width=1920;desc.Height=1080;desc.MipLevels=1;desc.ArraySize=1;
        desc.SampleDesc.Count=1;desc.Format=DXGI_FORMAT_NV12;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
        if(FAILED(hr=device_->CreateTexture2D(&desc,nullptr,&download_)))return hr;
        desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(FAILED(hr=device_->CreateTexture2D(&desc,nullptr,&staging_))){download_.Reset();return hr;}
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc{};desc.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    if(FAILED(hr=video_->CreateVideoProcessorOutputView(download_.Get(),enumerator_.Get(),&desc,&view)))return hr;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};color.YCbCr_Matrix=1;color.Nominal_Range=2;
    video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(),&color);
    RECT source{0,0,static_cast<LONG>(width_),static_cast<LONG>(height_)},target{0,0,1920,1080};
    video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(),0,TRUE,&source);
    video_context_->VideoProcessorSetStreamDestRect(processor_.Get(),0,TRUE,&target);
    video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(),TRUE,&target);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};stream.Enable=TRUE;stream.pInputSurface=input_view_.Get();
    if(FAILED(hr=video_context_->VideoProcessorBlt(processor_.Get(),view.Get(),0,1,&stream)))return hr;
    context_->CopyResource(staging_.Get(),download_.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    if(FAILED(hr=context_->Map(staging_.Get(),0,D3D11_MAP_READ,0,&map)))return hr;
    result.resize(1920*1080*3/2);
    const BYTE* data=static_cast<const BYTE*>(map.pData);
    for(UINT row=0;row<1620;++row)std::memcpy(result.data()+static_cast<size_t>(row)*1920,data+static_cast<size_t>(row)*map.RowPitch,1920);
    context_->Unmap(staging_.Get(),0);return S_OK;
}

}
