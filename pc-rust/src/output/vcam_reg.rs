use crate::output::vcam_shm::{current_user_sid, mapping_name_for_sid};
use std::ffi::OsStr;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;
use windows::core::{GUID, PCWSTR};
use windows::Win32::Media::MediaFoundation::{
    IMFVirtualCamera, MFCreateVirtualCamera, MFShutdown, MFStartup, MFVirtualCameraAccess_CurrentUser,
    MFVirtualCameraLifetime_System, MFVirtualCameraType_SoftwareCameraSource, MFSTARTUP_FULL,
    MF_VERSION,
};
use windows::Win32::System::Registry::{
    RegCloseKey, RegOpenKeyExW, RegQueryValueExW, HKEY, HKEY_LOCAL_MACHINE, KEY_READ, REG_SZ,
    REG_VALUE_TYPE,
};

const MACHINE_CLSID_KEY: &str =
    "SOFTWARE\\Classes\\CLSID\\{7B89B92E-FE71-42D0-8A41-E137D06EA184}\\InprocServer32";
const VIRTUAL_NAME: &str = "S24 Webcam";
const VCAM_CLSID_STR: &str = "{7B89B92E-FE71-42D0-8A41-E137D06EA184}";

const VCAM_KIND: GUID = GUID::from_u128(0xc7f7c57b_df30_41d0_affc_15201cdf920d);
const VCAM_SHARED_MAPPING_NAME: GUID = GUID::from_u128(0x40b4610f_3e4d_4a48_9d60_2c4f24500b91);
const VCAM_SHARED_USER_SID: GUID = GUID::from_u128(0xc77cfe64_a10f_4ed9_9b23_862f18a51d2e);

fn to_wide(s: &str) -> Vec<u16> {
    OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect()
}

fn verify_machine_dll_installed() -> Result<(), String> {
    unsafe {
        let key_path = to_wide(MACHINE_CLSID_KEY);
        let mut hkey = HKEY::default();
        let status = RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            PCWSTR(key_path.as_ptr()),
            0,
            KEY_READ,
            &mut hkey,
        );
        if status.is_err() {
            return Err(
                "Falta instalar la fuente Media Foundation. Ejecuta pc\\Install-VirtualCamera.ps1 como administrador."
                    .to_string(),
            );
        }
        let mut buf = vec![0u16; 4096];
        let mut byte_len = (buf.len() * 2) as u32;
        let mut val_type = REG_VALUE_TYPE::default();
        let read_status = RegQueryValueExW(
            hkey,
            PCWSTR::null(),
            None,
            Some(&mut val_type),
            Some(buf.as_mut_ptr() as *mut u8),
            Some(&mut byte_len),
        );
        let _ = RegCloseKey(hkey);
        if read_status.is_err() || val_type != REG_SZ {
            return Err("La clase COM de la cámara virtual está incompleta. Reinstálala.".to_string());
        }
        let len_u16 = (byte_len as usize / 2).saturating_sub(1);
        let dll_path = String::from_utf16_lossy(&buf[..len_u16]);
        if !Path::new(&dll_path).exists() {
            return Err(format!(
                "La DLL registrada no existe ({dll_path}). Ejecuta Install-VirtualCamera.ps1."
            ));
        }
        Ok(())
    }
}

unsafe fn open_virtual_camera() -> Result<IMFVirtualCamera, String> {
    let name = to_wide(VIRTUAL_NAME);
    let clsid = to_wide(VCAM_CLSID_STR);
    let camera = MFCreateVirtualCamera(
        MFVirtualCameraType_SoftwareCameraSource,
        MFVirtualCameraLifetime_System,
        MFVirtualCameraAccess_CurrentUser,
        PCWSTR(name.as_ptr()),
        PCWSTR(clsid.as_ptr()),
        None,
    )
    .map_err(|e| format!("No se pudo crear la cámara virtual ({e})"))?;

    camera
        .SetUINT32(&VCAM_KIND, 0)
        .map_err(|e| format!("Error al fijar VCAM_KIND ({e})"))?;

    let sid = current_user_sid().ok_or_else(|| "No se pudo obtener el SID del usuario actual.".to_string())?;
    let mapping = mapping_name_for_sid(&sid);
    let sid_w = to_wide(&sid);
    let mapping_w = to_wide(&mapping);
    camera
        .SetString(&VCAM_SHARED_USER_SID, PCWSTR(sid_w.as_ptr()))
        .map_err(|e| format!("Error al fijar VCAM_SHARED_USER_SID ({e})"))?;
    camera
        .SetString(&VCAM_SHARED_MAPPING_NAME, PCWSTR(mapping_w.as_ptr()))
        .map_err(|e| format!("Error al fijar VCAM_SHARED_MAPPING_NAME ({e})"))?;

    Ok(camera)
}

pub fn register_virtual_camera() -> Result<String, String> {
    verify_machine_dll_installed()?;
    unsafe {
        MFStartup(MF_VERSION, MFSTARTUP_FULL)
            .map_err(|e| format!("Media Foundation no pudo iniciar ({e})"))?;
        let res = (|| {
            let camera = open_virtual_camera()?;
            camera
                .Start(None)
                .map_err(|e| format!("Windows no pudo registrar la cámara virtual ({e})"))?;
            Ok("Cámara virtual registrada para el usuario actual. Reabre OBS/Meet/Zoom si no aparece.".to_string())
        })();
        let _ = MFShutdown();
        res
    }
}

pub fn unregister_virtual_camera() -> Result<String, String> {
    unsafe {
        MFStartup(MF_VERSION, MFSTARTUP_FULL)
            .map_err(|e| format!("Media Foundation no pudo iniciar ({e})"))?;
        let res = (|| {
            let camera = open_virtual_camera()?;
            camera
                .Remove()
                .map_err(|e| format!("Windows no pudo retirar la cámara virtual ({e})"))?;
            Ok("Cámara virtual retirada.".to_string())
        })();
        let _ = MFShutdown();
        res
    }
}
