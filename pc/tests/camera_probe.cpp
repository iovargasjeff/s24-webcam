#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <vector>
#include "SharedFrame.h"
#include "../virtual_camera/source/VirtualCameraMediaSource.h"
using Microsoft::WRL::ComPtr;
namespace {
HRESULT open_direct(const std::wstring& name, const std::wstring& sid, IMFMediaSource** source) {
    // Retain the DLL for the lifetime of the probe, including its work-queue callbacks.
    const HMODULE module = LoadLibraryExW(L"S24VirtualCamera.dll", nullptr,
        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    using GetFactory = HRESULT (WINAPI*)(REFCLSID, REFIID, void**);
    const auto getFactory = reinterpret_cast<GetFactory>(GetProcAddress(module, "DllGetClassObject"));
    if (!getFactory) return HRESULT_FROM_WIN32(GetLastError());
    ComPtr<IClassFactory> factory;
    ComPtr<IMFActivate> activate;
    HRESULT hr = getFactory(CLSID_VirtualCameraMediaSource, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate));
    if (SUCCEEDED(hr)) hr = activate->SetString(VCAM_SHARED_MAPPING_NAME, name.c_str());
    if (SUCCEEDED(hr)) hr = activate->SetString(VCAM_SHARED_USER_SID, sid.c_str());
    if (SUCCEEDED(hr)) hr = activate->ActivateObject(IID_PPV_ARGS(source));
    if (FAILED(hr)) return hr;

    ComPtr<IMFSampleAllocatorControl> control;
    ComPtr<IMFVideoSampleAllocator> allocator;
    hr = (*source)->QueryInterface(IID_PPV_ARGS(&control));
    if (SUCCEEDED(hr)) hr = MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&allocator));
    if (SUCCEEDED(hr)) hr = control->SetDefaultAllocator(0, allocator.Get());
    return hr;
}
}

int wmain(int argc,wchar_t** argv) {
    const std::wstring mode = argc > 1 ? argv[1] : L"";
    const bool direct = mode == L"--direct" || mode == L"--direct-live";
    const bool readOnly = !mode.empty() && mode != L"--direct";
    const int samples = argc > 2 ? std::stoi(argv[2]) : (readOnly ? 90 : 12);
    const UINT32 fps = argc > 3 ? std::stoul(argv[3]) : 30;
    const bool rgb = argc > 4 && std::wstring(argv[4]) == L"rgb";
    const auto sid = s24::frames::current_user_sid();
    auto mapping = direct ? L"Local\\S24WebcamProbe_" + sid : s24::frames::mapping_name_for_sid(sid);
    if (direct && !readOnly) mapping += L"_" + std::to_wstring(GetCurrentProcessId());
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);MFStartup(MF_VERSION);
    ComPtr<IMFAttributes> attributes;MFCreateAttributes(&attributes,1);
    attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** cameras{};UINT count{};
    ComPtr<IMFMediaSource> source;
    HRESULT hr = direct ? open_direct(mapping, sid, &source)
                        : MFEnumDeviceSources(attributes.Get(), &cameras, &count);
    for(UINT i=0;i<count;++i) {
        LPWSTR name{};UINT chars{};cameras[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,&name,&chars);
        if(name) {
            std::wcout<<L"device: "<<name<<std::endl;
            if(std::wstring(name).find(L"S24 Webcam")!=std::wstring::npos)
                hr=cameras[i]->ActivateObject(IID_PPV_ARGS(&source));
            CoTaskMemFree(name);
        }
        cameras[i]->Release();
    }
    CoTaskMemFree(cameras);
    if(FAILED(hr) || !source) {std::cout<<"Camera not activated hr="<<std::hex<<hr<<std::endl;return 2;}
    ComPtr<IMFSourceReader> reader;
    hr=MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader);
    if(FAILED(hr)) {std::cout<<"SourceReader failed "<<std::hex<<hr<<std::endl;return 3;}
    ComPtr<IMFMediaType> type;MFCreateMediaType(&type);
    const GUID subtype = rgb ? MFVideoFormat_RGB32 : MFVideoFormat_NV12;
    type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);type->SetGUID(MF_MT_SUBTYPE,subtype);
    MFSetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,1920,1080);
    if (direct || argc > 3) MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1);
    constexpr DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    if (direct) hr = reader->GetNativeMediaType(video, (fps == 60 ? 2 : 0) + (rgb ? 1 : 0), &type);
    if (SUCCEEDED(hr)) hr = reader->SetStreamSelection(video, TRUE);
    if (SUCCEEDED(hr)) hr = reader->SetCurrentMediaType(video,nullptr,type.Get());
    if(FAILED(hr)){std::cout<<"Type failed "<<std::hex<<hr<<std::endl;return 4;}
    if (direct) {
        hr = reader->GetCurrentMediaType(video, &type);
        if (FAILED(hr)) return 7;
        GUID actualSubtype{};
        UINT32 range{}, fpsNum{}, fpsDen{};
        type->GetGUID(MF_MT_SUBTYPE, &actualSubtype);
        type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
        MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
        if (actualSubtype != subtype || range != (rgb ? MFNominalRange_0_255 : MFNominalRange_16_235) ||
            fpsNum != fps || fpsDen != 1) {
            std::cout << "Unexpected media type: range=" << range << " fps=" << fpsNum << "/" << fpsDen << std::endl;
            return 7;
        }
    }
    s24::frames::SharedFrameWriter writer;writer.set_mapping_name(mapping);
    bool published=false,received=false;
    const auto start = std::chrono::steady_clock::now();
    int read = 0, distinct = 0;
    std::uint64_t previous = 0;
    for(int i=0;i<samples;++i) {
        ComPtr<IMFSample> sample;DWORD stream{},flags{};LONGLONG time{};
        hr=reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,&stream,&flags,&time,&sample);
        if(FAILED(hr)){std::cout<<"Read "<<i<<" failed "<<std::hex<<hr<<std::endl;return 5;}
        if(!sample)continue;
        ComPtr<IMFMediaBuffer> buffer;
        hr = sample->ConvertToContiguousBuffer(&buffer);
        BYTE* bytes{};DWORD max{},len{};
        if (SUCCEEDED(hr)) hr = buffer->Lock(&bytes, &max, &len);
        if (FAILED(hr)) {
            std::cout << "Buffer read failed " << std::hex << hr << std::endl;
            return 5;
        }
        const UINT center = 1920*540+960;
        if (published && len >= (rgb ? 4u : 1u) * s24::frames::y_bytes) {
            // Limited BT.709 (Y=170, Cb=100, Cr=170) must become full-range RGB (255,163,120).
            received |= rgb ? bytes[4*center] == 120 && bytes[4*center+1] == 163 && bytes[4*center+2] == 255
                            : bytes[center] == 170 && bytes[s24::frames::y_bytes] == 100 &&
                              bytes[s24::frames::y_bytes + 1] == 170;
        }
        ++read;
        if(readOnly && len>=1920*1080) {
            auto range=std::minmax_element(bytes,bytes+1920*1080);
            if(i%60==0)std::cout<<"Ymin="<<int(*range.first)<<" Ymax="<<int(*range.second)<<std::endl;
            if(*range.second!=*range.first) {
                received = true;
                std::uint64_t signature = 0;
                for (UINT pos = 0; pos < s24::frames::y_bytes; pos += 511)
                    signature = signature * 131 + bytes[pos];
                if (signature != previous) ++distinct;
                previous = signature;
            }
        }
        buffer->Unlock();
        if(!readOnly && !published && writer.open_existing()) {
            std::vector<BYTE> pixels(s24::frames::frame_bytes,128);
            std::fill(pixels.begin(),pixels.begin()+s24::frames::y_bytes,170);
            for (UINT i = s24::frames::y_bytes; i < s24::frames::frame_bytes; i += 2) {
                pixels[i] = 100;
                pixels[i + 1] = 170;
            }
            published=writer.write_nv12(pixels.data(),1920,1080,1920,1,0);
        }
    }
    bool cadenceOk = true;
    if (readOnly || direct) {
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "samples=" << read << " distinct_live_frames=" << distinct << " seconds=" << seconds
                  << " sample_fps=" << read / seconds << " distinct_fps=" << distinct / seconds << std::endl;
        if (direct && samples >= 60) cadenceOk = read / seconds > fps * 0.90 && read / seconds < fps * 1.10;
    }
    if(!readOnly)writer.clear_no_signal();reader->Flush(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM));source->Shutdown();
    std::cout<<"mapping_published="<<published<<" pattern_received="<<received<<std::endl;
    MFShutdown();CoUninitialize();
    return cadenceOk && (readOnly?received:published&&received)?0:6;
}
