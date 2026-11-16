#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <iostream>
#include <algorithm>
#include "SharedFrame.h"
using Microsoft::WRL::ComPtr;
int wmain(int argc,wchar_t**) {
    const bool readOnly=argc>1;
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);MFStartup(MF_VERSION);
    ComPtr<IMFAttributes> attributes;MFCreateAttributes(&attributes,1);
    attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** cameras{};UINT count{};
    HRESULT hr=MFEnumDeviceSources(attributes.Get(),&cameras,&count);
    ComPtr<IMFMediaSource> source;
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
    if(!source) {std::cout<<"Camera not activated hr="<<std::hex<<hr<<std::endl;return 2;}
    ComPtr<IMFSourceReader> reader;
    hr=MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader);
    if(FAILED(hr)) {std::cout<<"SourceReader failed "<<std::hex<<hr<<std::endl;return 3;}
    ComPtr<IMFMediaType> type;MFCreateMediaType(&type);
    type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);type->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
    MFSetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,1920,1080);
    hr=reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),nullptr,type.Get());
    if(FAILED(hr)){std::cout<<"Type failed "<<std::hex<<hr<<std::endl;return 4;}
    s24::frames::SharedFrameWriter writer;writer.set_mapping_name(s24::frames::mapping_name_for_sid(s24::frames::current_user_sid()));
    bool published=false,received=false;
    for(int i=0;i<(readOnly?90:12);++i) {
        ComPtr<IMFSample> sample;DWORD stream{},flags{};LONGLONG time{};
        hr=reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,&stream,&flags,&time,&sample);
        if(FAILED(hr)){std::cout<<"Read failed "<<std::hex<<hr<<std::endl;return 5;}
        if(!sample)continue;
        ComPtr<IMFMediaBuffer> buffer;sample->ConvertToContiguousBuffer(&buffer);
        BYTE* bytes{};DWORD max{},len{};buffer->Lock(&bytes,&max,&len);
        if(published && len>=1920*1080 && bytes[1920*540+960]==170)received=true;
        if(readOnly && len>=1920*1080) {
            auto range=std::minmax_element(bytes,bytes+1920*1080);
            if(i%15==0)std::cout<<"Ymin="<<int(*range.first)<<" Ymax="<<int(*range.second)<<std::endl;
            if(*range.second-*range.first>20)received=true;
        }
        buffer->Unlock();
        if(!readOnly && !published && writer.open_existing()) {
            std::vector<BYTE> pixels(s24::frames::frame_bytes,128);
            std::fill(pixels.begin(),pixels.begin()+s24::frames::y_bytes,170);
            published=writer.write_nv12(pixels.data(),1920,1080,1920,1,0);
        }
    }
    if(!readOnly)writer.clear_no_signal();reader->Flush(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM));source->Shutdown();
    std::cout<<"mapping_published="<<published<<" pattern_received="<<received<<std::endl;
    MFShutdown();CoUninitialize();
    return (readOnly?received:published&&received)?0:6;
}
