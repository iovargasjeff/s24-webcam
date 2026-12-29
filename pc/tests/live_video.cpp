#include "ControlChannel.h"
#include "H264Decoder.h"
#include "VideoProtocol.h"
#include "GpuPreview.h"
#include "VirtualCameraOutput.h"
#include <mfapi.h>
#include <ws2tcpip.h>
#include <chrono>
#include <iostream>
#include <array>
#include <algorithm>
int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const UINT width=argc>3?std::stoi(argv[3]):1920, height=argc>4?std::stoi(argv[4]):1080, fps=argc>5?std::stoi(argv[5]):30;
    HWND window=CreateWindowExW(0,L"STATIC",L"S24 GPU validation",WS_POPUP,0,0,1280,720,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    s24::GpuPreview gpu;
    HRESULT gpuResult=S_OK;
    const bool publish=argc>6 && std::string(argv[6])=="--publish";
    s24::frames::SharedFrameWriter writer;
    const auto sid = s24::frames::current_user_sid();
    const bool direct = argc > 7 && std::string(argv[7]) == "--direct";
    writer.set_mapping_name(direct ? L"Local\\S24WebcamProbe_" + sid : s24::frames::mapping_name_for_sid(sid));
    s24::VirtualCameraOutput output(writer);
    unsigned published=0;
    HRESULT publishResult=S_OK;
    WSADATA w{}; WSAStartup(MAKEWORD(2,2), &w);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); MFStartup(MF_VERSION);
    SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_port=htons(static_cast<unsigned short>(std::stoi(argv[1]))); a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(connect(s,reinterpret_cast<sockaddr*>(&a),sizeof(a))) return 3;
    DWORD timeout=10000; setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
    unsigned frames=0; std::wstring error;
    s24::H264Decoder decoder([&](const auto& pixels, auto, auto, auto, s24::VideoColor color){
        if(pixels.size()==static_cast<size_t>(width)*height*3/2) ++frames;
        gpuResult=gpu.render(window,pixels,width,height,color);
        if (publish) {
            const HRESULT hr = output.publish(pixels, width, height, color, frames);
            if (hr == S_OK) ++published;
            if (FAILED(hr)) publishResult = hr;
        }
        if(frames==60) { auto [lo,hi]=std::minmax_element(pixels.begin(),pixels.begin()+static_cast<size_t>(width)*height); std::cout<<"Y range="<<int(*lo)<<","<<int(*hi)<<std::endl; }
    });
    decoder.set_gpu_callback([&](IMFSample* sample,UINT w,UINT h,s24::VideoColor color) {
        ++frames;gpuResult=gpu.render_surface(window,sample,w,h,color);
        if (publish) {
            const HRESULT hr = output.publish(sample, w, h, color, frames);
            if (hr == S_OK) ++published;
            if (FAILED(hr)) publishResult = hr;
        }
    });
    auto start=std::chrono::steady_clock::now();
    while(std::chrono::steady_clock::now()-start<std::chrono::seconds(std::stoi(argv[2]))) {
        std::array<std::uint8_t,24> bytes{}; s24::protocol::PacketHeader h{};
        if(!s24::socket_read_exact(s,bytes.data(),bytes.size())) break;
        if(s24::protocol::parse_header(bytes,h)!=s24::protocol::ParseStatus::complete) return 4;
        std::vector<std::uint8_t> payload(h.payload_bytes);
        static unsigned packets=0; if(++packets<12) std::cout<<"kind="<<int(h.kind)<<" bytes="<<h.payload_bytes<<std::endl;
        if(!payload.empty()&&!s24::socket_read_exact(s,payload.data(),payload.size())) break;
        bool ok=true;
        if(h.kind==1) ok=decoder.configure(payload,width,height,fps,error);
        else if(h.kind==2) ok=decoder.decode(payload,h.presentation_time_us,error);
        if(!ok&&!error.empty()){std::wcerr<<error<<std::endl; return 5;}
    }
    std::cout<<"published_frames="<<published<<std::endl;
    std::cout<<"hardware_decoder="<<decoder.hardware_active()<<std::endl;
    std::cout<<"decoded_color="<<(decoder.color().bt709 ? "BT.709" : "BT.601")
             <<(decoder.color().full_range ? " full" : " limited")<<std::endl;
    auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    std::cout<<"decoded_frames="<<frames<<" seconds="<<seconds<<" fps="<<frames/seconds<<std::endl;
    closesocket(s);
    std::cout<<"gpu_hresult="<<std::hex<<static_cast<unsigned>(gpuResult)<<std::endl;
    DestroyWindow(window);
    std::cout<<"publish_hresult="<<std::hex<<static_cast<unsigned>(publishResult)<<std::endl;
    return frames>0&&SUCCEEDED(gpuResult)&&SUCCEEDED(publishResult)&&(!publish||published>0)?0:6;
}
