#include "VirtualCameraRegistration.h"
#include "SharedFrame.h"

#include <Windows.h>
#include <mfapi.h>
#include <mfvirtualcamera.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <wil/com.h>
#include <filesystem>
#include "../virtual_camera/source/VirtualCameraMediaSource.h"
#include <mfreadwrite.h>

namespace s24 {
namespace {
constexpr wchar_t user_clsid_key[] = L"Software\\Classes\\CLSID\\{7B89B92E-FE71-42D0-8A41-E137D06EA184}";
constexpr wchar_t machine_clsid_key[] = L"SOFTWARE\\Classes\\CLSID\\{7B89B92E-FE71-42D0-8A41-E137D06EA184}";
constexpr wchar_t virtual_name[] = L"S24 Webcam";

std::wstring module_path() {
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!size || size >= std::size(path)) return {};
    return (std::filesystem::path(path).parent_path() / L"S24VirtualCamera.dll").wstring();
}

bool register_com_source(HKEY root, const wchar_t* clsidPath, std::wstring& message) {
    const auto dll = module_path();
    if (dll.empty() || !std::filesystem::exists(dll)) { message = L"No se encontró S24VirtualCamera.dll junto a S24Webcam.exe."; return false; }
    HKEY clsid{};
    LONG status = RegCreateKeyExW(root, clsidPath, 0, nullptr, 0, KEY_WRITE, nullptr, &clsid, nullptr);
    if (status != ERROR_SUCCESS) { message = L"No se pudo registrar la fuente virtual en HKCU (" + std::to_wstring(status) + L")."; return false; }
    HKEY inproc{};
    status = RegCreateKeyExW(clsid, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &inproc, nullptr);
    if (status == ERROR_SUCCESS) {
        status = RegSetValueExW(inproc, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(dll.c_str()), static_cast<DWORD>((dll.size() + 1) * sizeof(wchar_t)));
        if (status == ERROR_SUCCESS) {
            constexpr wchar_t model[] = L"Both";
            status = RegSetValueExW(inproc, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(model), sizeof(model));
        }
        RegCloseKey(inproc);
    }
    RegCloseKey(clsid);
    if (status != ERROR_SUCCESS) { message = L"No se pudo guardar la ruta COM de la cámara (" + std::to_wstring(status) + L")."; return false; }
    return true;
}

bool machine_source_is_installed(std::wstring& message) {
    HKEY key{};
    const LONG status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, machine_clsid_key, 0, KEY_READ, &key);
    if (status != ERROR_SUCCESS) {
        message = L"Falta instalar la fuente Media Foundation. Ejecuta pc\\Install-VirtualCamera.ps1 como administrador.";
        return false;
    }
    HKEY inproc{};
    const LONG openStatus = RegOpenKeyExW(key, L"InprocServer32", 0, KEY_READ, &inproc);
    RegCloseKey(key);
    if (openStatus != ERROR_SUCCESS) { message = L"La clase COM de la cámara virtual está incompleta. Reinstálala con Install-VirtualCamera.ps1."; return false; }
    wchar_t dll[32768]{}; DWORD bytes = sizeof(dll); DWORD type{};
    const LONG readStatus = RegQueryValueExW(inproc, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(dll), &bytes);
    RegCloseKey(inproc);
    if (readStatus != ERROR_SUCCESS || type != REG_SZ || !std::filesystem::exists(dll)) {
        message = L"La DLL registrada para la cámara virtual no está disponible. Reinstálala.";
        return false;
    }
    return true;
}

bool open_camera(wil::com_ptr_nothrow<IMFVirtualCamera>& camera, HRESULT& hr) {
    hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource,
        MFVirtualCameraLifetime_System, MFVirtualCameraAccess_CurrentUser,
        virtual_name, VIRTUALCAMERAMEDIASOURCE_CLSID, nullptr, 0, &camera);
    if (SUCCEEDED(hr)) hr = camera->SetUINT32(VCAM_KIND, static_cast<UINT32>(VirtualCameraKind::Synthetic));
    if (SUCCEEDED(hr)) {
        const auto sid = frames::current_user_sid();
        const auto mappingName = frames::mapping_name_for_sid(sid);
        if (sid.empty() || mappingName.empty()) hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        else hr = camera->SetString(VCAM_SHARED_USER_SID, sid.c_str());
        if (SUCCEEDED(hr)) hr = camera->SetString(VCAM_SHARED_MAPPING_NAME, mappingName.c_str());
    }
    return SUCCEEDED(hr);
}

std::wstring hresult_text(HRESULT hr) {
    wchar_t text[64]{};
    swprintf_s(text, L"0x%08X", static_cast<unsigned>(hr));
    return text;
}
}

bool register_virtual_camera(std::wstring& message) {
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) { message = L"Media Foundation no pudo iniciar (" + hresult_text(hr) + L")."; return false; }
    bool result = machine_source_is_installed(message);
    wil::com_ptr_nothrow<IMFVirtualCamera> camera;
    if (result) {
        if (!open_camera(camera, hr)) { message = L"No se pudo crear la cámara virtual (" + hresult_text(hr) + L")."; result = false; }
        else {
            hr = camera->Start(nullptr);
            if (FAILED(hr)) { message = L"Windows no pudo registrar la cámara virtual (" + hresult_text(hr) + L")."; result = false; }
            else message = L"Cámara virtual registrada para el usuario actual. Cierra y vuelve a abrir OBS/Meet/Zoom si no aparece.";
        }
    }
    MFShutdown();
    return result;
}

bool unregister_virtual_camera(std::wstring& message) {
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) { message = L"Media Foundation no pudo iniciar (" + hresult_text(hr) + L")."; return false; }
    wil::com_ptr_nothrow<IMFVirtualCamera> camera;
    bool result = open_camera(camera, hr);
    if (result) {
        hr = camera->Remove();
        if (FAILED(hr)) { message = L"Windows no pudo retirar la cámara virtual (" + hresult_text(hr) + L")."; result = false; }
        else message = L"Cámara virtual retirada.";
    } else { message = L"No se pudo abrir la cámara virtual para retirarla (" + hresult_text(hr) + L")."; }
    MFShutdown();
    return result;
}

bool smoke_test_virtual_camera_source(std::wstring& message) {
    std::wstring registrationMessage;
    if (!register_com_source(HKEY_CURRENT_USER, user_clsid_key, registrationMessage)) { message = L"Registro temporal de la fuente: " + registrationMessage; return false; }
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    bool result = SUCCEEDED(hr);
    wil::com_ptr_nothrow<IClassFactory> factory;
    wil::com_ptr_nothrow<IMFActivate> activate;
    wil::com_ptr_nothrow<IMFMediaSource> source;
    wil::com_ptr_nothrow<IMFSourceReader> reader;
    wil::com_ptr_nothrow<IMFSample> sample;
    std::wstring phase = L"MFStartup";
    if (result) hr = CoGetClassObject(CLSID_VirtualCameraMediaSource, CLSCTX_INPROC_SERVER, nullptr, IID_PPV_ARGS(&factory));
    phase = L"CoGetClassObject";
    if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate));
    phase = L"IClassFactory::CreateInstance";
    if (SUCCEEDED(hr)) hr = activate->ActivateObject(IID_PPV_ARGS(&source));
    phase = L"IMFActivate::ActivateObject";
    if (SUCCEEDED(hr)) {
        wil::com_ptr_nothrow<IMFPresentationDescriptor> presentation;
        wil::com_ptr_nothrow<IMFStreamDescriptor> stream;
        wil::com_ptr_nothrow<IMFSampleAllocatorControl> allocatorControl;
        wil::com_ptr_nothrow<IMFVideoSampleAllocator> allocator;
        wil::com_ptr_nothrow<IUnknown> allocatorUnknown;
        DWORD streamCount{}, streamId{}, inputStreamId{};
        BOOL selected{};
        MFSampleAllocatorUsage usage{};
        hr = source->CreatePresentationDescriptor(&presentation);
        if (SUCCEEDED(hr)) hr = presentation->GetStreamDescriptorCount(&streamCount);
        if (SUCCEEDED(hr) && streamCount == 0) hr = MF_E_INVALID_STREAM_DATA;
        if (SUCCEEDED(hr)) hr = presentation->GetStreamDescriptorByIndex(0, &selected, &stream);
        if (SUCCEEDED(hr)) hr = stream->GetStreamIdentifier(&streamId);
        if (SUCCEEDED(hr)) hr = source->QueryInterface(IID_PPV_ARGS(&allocatorControl));
        if (SUCCEEDED(hr)) hr = allocatorControl->GetAllocatorUsage(streamId, &inputStreamId, &usage);
        if (SUCCEEDED(hr) && usage == MFSampleAllocatorUsage_UsesProvidedAllocator) hr = MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&allocator));
        if (SUCCEEDED(hr) && allocator) hr = allocator->QueryInterface(IID_PPV_ARGS(&allocatorUnknown));
        if (SUCCEEDED(hr) && allocatorUnknown) hr = allocatorControl->SetDefaultAllocator(streamId, allocatorUnknown.get());
    }
    phase = L"inicialización del sample allocator";
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source.get(), nullptr, &reader);
    phase = L"MFCreateSourceReaderFromMediaSource";
    wil::com_ptr_nothrow<IMFMediaType> mediaType;
    if (SUCCEEDED(hr)) hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &mediaType);
    GUID subtype{}; UINT32 frameWidth{}, frameHeight{};
    if (SUCCEEDED(hr)) hr = mediaType->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (SUCCEEDED(hr) && subtype != MFVideoFormat_NV12) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) hr = MFGetAttributeSize(mediaType.get(), MF_MT_FRAME_SIZE, &frameWidth, &frameHeight);
    if (SUCCEEDED(hr) && (frameWidth != frames::width || frameHeight != frames::height)) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) hr = reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (SUCCEEDED(hr)) hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mediaType.get());
    phase = L"lectura de muestra NV12";
    DWORD stream{}, flags{}; LONGLONG timestamp{};
    if (SUCCEEDED(hr)) hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &timestamp, &sample);
    if (SUCCEEDED(hr) && (!sample || (flags & MF_SOURCE_READERF_ERROR) != 0)) hr = MF_E_INVALID_STREAM_DATA;
    if (SUCCEEDED(hr)) {
        wil::com_ptr_nothrow<IMFMediaBuffer> buffer;
        hr = sample->GetBufferByIndex(0, &buffer);
        DWORD maximum{};
        if (SUCCEEDED(hr)) hr = buffer->GetMaxLength(&maximum);
        if (SUCCEEDED(hr) && maximum < frames::frame_bytes) hr = MF_E_BUFFERTOOSMALL;
    }
    if (reader) reader->Flush(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    if (source) source->Shutdown();
    if (result) MFShutdown();
    if (SUCCEEDED(comHr)) CoUninitialize();
    const LONG keyStatus = RegDeleteTreeW(HKEY_CURRENT_USER, user_clsid_key);
    const bool removed = keyStatus == ERROR_SUCCESS || keyStatus == ERROR_FILE_NOT_FOUND;
    if (result && SUCCEEDED(hr) && removed) message = L"La fuente COM se activó y SourceReader entregó una muestra NV12; el registro temporal se retiró.";
    else {
        message = L"Falló " + phase + L": " + hresult_text(hr) + L". " + (removed ? L"El registro temporal se retiró." : L"No se pudo retirar el registro temporal.");
        result = false;
    }
    return result;
}
} // namespace s24
