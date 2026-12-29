use libloading::{Library, Symbol};
use std::ffi::{c_char, c_void, CString};
use windows::core::Interface;
use windows::Win32::Graphics::Direct3D11::ID3D11Texture2D;

/// Optional dynamic Spout2 sender bridge.
/// Loads `SpoutDX.dll` or `SpoutLibrary.dll` if placed alongside `S24Webcam.exe` or on PATH.
/// Uses the standard C-API exports if available so the app builds and runs with zero hard dependency.
pub struct SpoutOutput {
    _lib: Option<Library>,
    sender_name: CString,
    active: bool,
    status_detail: String,
    send_dx11_fn: Option<unsafe extern "C" fn(*const c_char, *mut c_void) -> bool>,
    release_fn: Option<unsafe extern "C" fn()>,
}

impl SpoutOutput {
    pub fn new(name: &str) -> Self {
        let sender_name = CString::new(name).unwrap_or_else(|_| CString::new("S24 Webcam").unwrap());
        Self {
            _lib: None,
            sender_name,
            active: false,
            status_detail: "Spout2 inactivo".to_string(),
            send_dx11_fn: None,
            release_fn: None,
        }
    }

    pub fn is_active(&self) -> bool {
        self.active
    }

    pub fn status_detail(&self) -> &str {
        &self.status_detail
    }

    pub fn set_enabled(&mut self, enabled: bool) {
        if !enabled {
            self.shutdown();
            self.status_detail = "Spout2 desactivado".to_string();
            return;
        }
        if self.active {
            return;
        }
        // Try loading optional Spout2 bridge DLL next to the executable or on PATH.
        let candidates = ["Spout2Bridge.dll", "SpoutDX.dll", "SpoutLibrary.dll"];
        for candidate in candidates {
            if let Ok(lib) = unsafe { Library::new(candidate) } {
                unsafe {
                    let send_sym: Result<
                        Symbol<unsafe extern "C" fn(*const c_char, *mut c_void) -> bool>,
                        _,
                    > = lib.get(b"s24_spout_send_d3d11_texture\0");
                    if let Ok(send_fn) = send_sym {
                        let release_fn = lib
                            .get::<unsafe extern "C" fn()>(b"s24_spout_release\0")
                            .ok()
                            .map(|s| *s);
                        self.send_dx11_fn = Some(*send_fn);
                        self.release_fn = release_fn;
                        self._lib = Some(lib);
                        self.active = true;
                        self.status_detail = format!("Spout2 activo ({candidate})");
                        return;
                    }
                }
            }
        }
        self.active = false;
        self.status_detail =
            "Spout2 pendiente: coloca Spout2Bridge.dll junto a S24Webcam.exe (ver docs/rust-migration-plan.md)"
                .to_string();
    }

    pub fn send_texture(&mut self, texture: &ID3D11Texture2D) -> bool {
        if !self.active {
            return false;
        }
        if let Some(send_fn) = self.send_dx11_fn {
            unsafe { send_fn(self.sender_name.as_ptr(), texture.as_raw()) }
        } else {
            false
        }
    }

    pub fn shutdown(&mut self) {
        if let Some(rel) = self.release_fn.take() {
            unsafe { rel() };
        }
        self.send_dx11_fn = None;
        self._lib = None;
        self.active = false;
    }
}

impl Drop for SpoutOutput {
    fn drop(&mut self) {
        self.shutdown();
    }
}
