#include "H264Decoder.h"
#include "SharedFrame.h"

#include <mferror.h>
#include <mfobjects.h>
#include <codecapi.h>
#include <strmif.h>
#include <d3d10_1.h>
#include <wrl/client.h>
#include <wil/com.h>
#include <algorithm>
#include <cstring>

namespace s24 {
namespace {
std::wstring hr_message(HRESULT hr) {
    wchar_t* buffer{};
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, static_cast<DWORD>(hr), 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring message = n && buffer ? std::wstring(buffer, n) : L"Error Media Foundation";
    if (buffer) LocalFree(buffer);
    return message + L" (0x" + std::to_wstring(static_cast<unsigned long>(hr)) + L")";
}

VideoColor read_color(IMFMediaType* type) noexcept {
    const auto range = MFGetAttributeUINT32(type, MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    const auto matrix = MFGetAttributeUINT32(type, MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    return {matrix != MFVideoTransferMatrix_BT601, range == MFNominalRange_0_255};
}

bool make_input_type(IMFMediaType** result, const std::vector<std::uint8_t>& config,
                     std::uint32_t width, std::uint32_t height, std::uint32_t fps) {
    wil::com_ptr_nothrow<IMFMediaType> type;
    if (FAILED(MFCreateMediaType(&type))) return false;
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    type->SetUINT32(MF_MT_AVG_BITRATE, 8'000'000);
    MFSetAttributeSize(type.get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(type.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (!config.empty() && FAILED(type->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, config.data(), static_cast<UINT32>(config.size())))) return false;
    *result = type.detach();
    return true;
}
}

H264Decoder::H264Decoder(FrameCallback callback) : callback_(std::move(callback)) {}
H264Decoder::~H264Decoder() { reset(); }

void H264Decoder::reset() noexcept {
    if (transform_) {
        transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        transform_->Release();
        transform_ = nullptr;
    }
    width_ = height_ = fps_ = 0;
    color_ = {};
    color_known_ = false;
    hardware_active_=false;device_manager_.Reset();context_.Reset();device_.Reset();
}
void H264Decoder::flush(const std::vector<std::uint8_t>& config) {
    if(transform_) {
        transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH,0);
        transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0);
    }
    pending_config_=config;
}

bool H264Decoder::configure(const std::vector<std::uint8_t>& config, std::uint32_t width,
                            std::uint32_t height, std::uint32_t fps, std::wstring& error) {
    reset();
    if (config.empty() || width == 0 || height == 0 || fps == 0) { error = L"El paquete de configuración H.264 está vacío o es inválido."; return false; }
    wil::com_ptr_nothrow<IMFMediaType> inputType;
    wil::com_ptr_nothrow<IMFMediaType> outputType;
    if (!make_input_type(&inputType, config, width, height, fps)) { error = L"No se pudo crear el formato de entrada H.264."; return false; }
    if (FAILED(MFCreateMediaType(&outputType))) { error = L"No se pudo crear el formato NV12."; return false; }
    outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outputType.get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(outputType.get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(outputType.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    MFT_REGISTER_TYPE_INFO inputInfo{ MFMediaType_Video, MFVideoFormat_H264 };
    MFT_REGISTER_TYPE_INFO outputInfo{ MFMediaType_Video, MFVideoFormat_NV12 };
    IMFActivate** activations{};
    UINT resetToken{};
    if(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT|D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,
        D3D11_SDK_VERSION,&device_,nullptr,&context_)) &&
        SUCCEEDED(MFCreateDXGIDeviceManager(&resetToken,&device_manager_))) {
        Microsoft::WRL::ComPtr<ID3D10Multithread> multithread;
        if(SUCCEEDED(device_.As(&multithread)))multithread->SetMultithreadProtected(TRUE);
        device_manager_->ResetDevice(device_.Get(),resetToken);
    }
    UINT32 activationCount{};
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inputInfo, &outputInfo, &activations, &activationCount);
    if (FAILED(hr) || activationCount == 0) {
        if (activations) CoTaskMemFree(activations);
        error = L"Windows no encontró un decodificador H.264 local compatible con NV12.";
        return false;
    }

    for (UINT32 i = 0; i < activationCount && !transform_; ++i) {
        wil::com_ptr_nothrow<IMFTransform> candidate;
        hr = activations[i]->ActivateObject(IID_PPV_ARGS(&candidate));
        if (SUCCEEDED(hr)) {
            wil::com_ptr_nothrow<IMFAttributes> attributes;
            if (SUCCEEDED(candidate->GetAttributes(&attributes))) attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
            if(attributes && device_manager_ && MFGetAttributeUINT32(attributes.get(),MF_SA_D3D11_AWARE,FALSE))
                hardware_active_=SUCCEEDED(candidate->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,reinterpret_cast<ULONG_PTR>(device_manager_.Get())));
            wil::com_ptr_nothrow<ICodecAPI> codec;
            if (SUCCEEDED(candidate->QueryInterface(IID_PPV_ARGS(&codec)))) {
                VARIANT value{}; value.vt=VT_UI4; value.ulVal=1;
                (void)codec->SetValue(&CODECAPI_AVLowLatencyMode, &value);
            }
        }
        if (SUCCEEDED(hr)) hr = candidate->SetInputType(0, inputType.get(), 0);
        if (SUCCEEDED(hr)) hr = candidate->SetOutputType(0, outputType.get(), 0);
        if(SUCCEEDED(hr) && hardware_active_) {
            wil::com_ptr_nothrow<IMFAttributes> streamAttributes;
            if(SUCCEEDED(candidate->GetOutputStreamAttributes(0,&streamAttributes)))
                streamAttributes->SetUINT32(MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT,6);
        }
        if(FAILED(hr) && hardware_active_) {
            candidate->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,0);hardware_active_=false;
            hr=candidate->SetInputType(0,inputType.get(),0);
            if(SUCCEEDED(hr))hr=candidate->SetOutputType(0,outputType.get(),0);
        }
        if (SUCCEEDED(hr)) transform_ = candidate.detach();
    }
    for (UINT32 i = 0; i < activationCount; ++i) activations[i]->Release();
    CoTaskMemFree(activations);
    if (!transform_) { error = L"El decodificador H.264 rechazó el formato 1080p/NV12."; return false; }
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    width_ = width; height_ = height; fps_ = fps;
    pending_config_ = config;
    return true;
}

bool H264Decoder::decode(const std::vector<std::uint8_t>& encoded, std::uint64_t pts_us, std::wstring& error) {
    if (!transform_ || encoded.empty()) return false;
    std::vector<std::uint8_t> accessUnit;
    const std::vector<std::uint8_t>* input = &encoded;
    if (!pending_config_.empty()) {
        accessUnit = pending_config_;
        accessUnit.insert(accessUnit.end(), encoded.begin(), encoded.end());
        input = &accessUnit;
    }
    wil::com_ptr_nothrow<IMFSample> sample;
    wil::com_ptr_nothrow<IMFMediaBuffer> buffer;
    HRESULT hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr)) hr = MFCreateMemoryBuffer(static_cast<DWORD>(input->size()), &buffer);
    BYTE* destination{}; DWORD maxLength{}, currentLength{};
    if (SUCCEEDED(hr)) hr = buffer->Lock(&destination, &maxLength, &currentLength);
    if (SUCCEEDED(hr)) {
        std::memcpy(destination, input->data(), input->size());
        hr = buffer->Unlock();
    }
    if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(static_cast<DWORD>(input->size()));
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.get());
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(static_cast<LONGLONG>(pts_us * 10));
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(10'000'000ll / fps_);
    if (SUCCEEDED(hr)) hr = transform_->ProcessInput(0, sample.get(), 0);
    if (FAILED(hr)) { error = L"No se pudo enviar el cuadro al decodificador: " + hr_message(hr); return false; }
    pending_config_.clear();
    return drain(error);
}

bool H264Decoder::drain(std::wstring& error) {
    for (int iteration = 0; iteration < 8; ++iteration) {
        MFT_OUTPUT_STREAM_INFO info{};
        HRESULT hr = transform_->GetOutputStreamInfo(0, &info);
        if (FAILED(hr)) { error = L"No se pudo consultar la salida del decodificador: " + hr_message(hr); return false; }
        wil::com_ptr_nothrow<IMFSample> sample;
        wil::com_ptr_nothrow<IMFMediaBuffer> buffer;
        MFT_OUTPUT_DATA_BUFFER output{};
        if ((info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) == 0) {
            hr = MFCreateSample(&sample);
            wil::com_ptr_nothrow<IMFMediaType> current;
            UINT32 codedW=width_, codedH=height_;
            if (SUCCEEDED(transform_->GetOutputCurrentType(0,&current)))
                MFGetAttributeSize(current.get(),MF_MT_FRAME_SIZE,&codedW,&codedH);
            if (SUCCEEDED(hr)) hr = MFCreate2DMediaBuffer(codedW,codedH,MFVideoFormat_NV12.Data1,FALSE,&buffer);
            if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.get());
            if (FAILED(hr)) { error = L"No se pudo reservar el cuadro NV12: " + hr_message(hr); return false; }
            output.pSample = sample.get();
        }
        DWORD status{};
        hr = transform_->ProcessOutput(0, 1, &output, &status);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            wil::com_ptr_nothrow<IMFMediaType> type;
            for (DWORD index = 0;; ++index) {
                wil::com_ptr_nothrow<IMFMediaType> candidate;
                if (FAILED(transform_->GetOutputAvailableType(0, index, &candidate))) break;
                GUID subtype{};
                if (SUCCEEDED(candidate->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFVideoFormat_NV12) {
                    type = std::move(candidate); break;
                }
            }
            if (!type) { error = L"El decodificador no anuncia salida NV12."; return false; }
            hr = transform_->SetOutputType(0, type.get(), 0);
            if (FAILED(hr)) { error = L"El decodificador cambió a un formato no compatible: " + hr_message(hr); return false; }
            color_ = read_color(type.get());
            color_known_ = true;
            continue;
        }
        if (FAILED(hr)) { error = L"Error al decodificar H.264: " + hr_message(hr); return false; }
        IMFSample* produced = output.pSample ? output.pSample : sample.get();
        const bool ok = consume_output(produced, error);
        if (output.pEvents) output.pEvents->Release();
        if (output.pSample && output.pSample != sample.get()) output.pSample->Release();
        if (!ok) return false;
    }
    return true;
}

bool H264Decoder::consume_output(IMFSample* sample, std::wstring& error) {
    if (!sample) { error = L"El decodificador produjo un cuadro vacío."; return false; }
    if (!color_known_) {
        wil::com_ptr_nothrow<IMFMediaType> type;
        if (SUCCEEDED(transform_->GetOutputCurrentType(0, &type))) {
            color_ = read_color(type.get());
            color_known_ = true;
        }
    }
    wil::com_ptr_nothrow<IMFMediaBuffer> buffer;
    HRESULT hr = sample->GetBufferByIndex(0,&buffer);
    if(SUCCEEDED(hr) && gpu_callback_) {
        wil::com_ptr_nothrow<IMFDXGIBuffer> dxgi;
        if(SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
            gpu_callback_(sample,width_,height_,color_);return true;
        }
    }
    if(SUCCEEDED(hr)) {
        DWORD count{};sample->GetBufferCount(&count);
        if(count>1)hr=sample->ConvertToContiguousBuffer(&buffer);
    }
    if (FAILED(hr)) { error = L"No se pudo leer el cuadro decodificado: " + hr_message(hr); return false; }
    wil::com_ptr_nothrow<IMFMediaType> type;
    HRESULT typeHr=transform_->GetOutputCurrentType(0,&type);
    if(FAILED(typeHr)) {error=L"No se pudo consultar la disposición NV12."; return false;}
    UINT32 codedW{},codedH{};
    if(FAILED(MFGetAttributeSize(type.get(),MF_MT_FRAME_SIZE,&codedW,&codedH))) return false;
    LONG cropX=0,cropY=0;
    MFVideoArea aperture{}; UINT32 apertureBytes{};
    if(SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,reinterpret_cast<BYTE*>(&aperture),sizeof(aperture),&apertureBytes))
        && apertureBytes==sizeof(aperture)) {
        cropX=aperture.OffsetX.value; cropY=aperture.OffsetY.value;
    }
    if(cropX<0 || cropY<0 || (cropX&1) || (cropY&1) || cropX+width_>codedW || cropY+height_>codedH) {
        error=L"El recorte NV12 anunciado no es compatible con la captura."; return false;
    }
    wil::com_ptr_nothrow<IMF2DBuffer2> buffer2d;
    const bool is2d=SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&buffer2d)));
    BYTE* scanline{}; BYTE* allocation{}; DWORD length{}; LONG pitch{};
    if(is2d) hr=buffer2d->Lock2DSize(MF2DBuffer_LockFlags_Read,&scanline,&pitch,&allocation,&length);
    else {
        DWORD maximum{}; hr=buffer->Lock(&scanline,&maximum,&length); allocation=scanline;
        pitch=static_cast<LONG>(MFGetAttributeUINT32(type.get(),MF_MT_DEFAULT_STRIDE,codedW));
    }
    if(FAILED(hr)) {error=L"No se pudo bloquear la salida NV12.";return false;}
    auto unlock=[&] {if(is2d) buffer2d->Unlock2D();else buffer->Unlock();};
    const size_t required=pitch>0?static_cast<size_t>(pitch)*codedH*3/2:0;
    if(!scanline || pitch<static_cast<LONG>(codedW) || !required || scanline<allocation ||
       static_cast<size_t>(scanline-allocation)+required>length) {
        unlock();error=L"Stride o tamaño NV12 inválido; se evita leer fuera del cuadro.";return false;
    }
    std::vector<std::uint8_t> packed(static_cast<size_t>(width_)*height_*3/2);
    const BYTE* y=scanline+static_cast<size_t>(cropY)*pitch+cropX;
    const BYTE* uv=scanline+static_cast<size_t>(pitch)*codedH+static_cast<size_t>(cropY/2)*pitch+cropX;
    for(UINT32 row=0;row<height_;++row)
        std::memcpy(packed.data()+static_cast<size_t>(row)*width_,y+static_cast<size_t>(row)*pitch,width_);
    for(UINT32 row=0;row<height_/2;++row)
        std::memcpy(packed.data()+static_cast<size_t>(width_)*height_+static_cast<size_t>(row)*width_,uv+static_cast<size_t>(row)*pitch,width_);
    LONGLONG time{};
    if (FAILED(sample->GetSampleTime(&time))) time = 0;
    unlock();
    if (callback_) callback_(packed, static_cast<std::uint64_t>(time), width_, height_,color_);
    return true;
}
} // namespace s24
