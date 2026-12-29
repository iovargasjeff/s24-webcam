use serde::{Deserialize, Serialize};
use std::env;
use std::fs;
use std::path::PathBuf;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum VirtualCamColorMode {
    /// Automatically matches consumer format (NV12 BT.709 Limited or BGRA32 Full from HLSL shader).
    Auto,
    /// Forces GPU-converted BGRA32 Full (0-255) into shared memory so no consumer can misread YUV range.
    ForceRgb32,
}

impl Default for VirtualCamColorMode {
    fn default() -> Self {
        Self::Auto
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct AppConfig {
    pub serial: String,
    pub camera_id: String,
    pub profile_index: usize,
    pub bitrate_mbps: u32,
    pub auto_exposure: bool,
    pub iso: u32,
    pub exposure_ms: f64,
    pub auto_focus: bool,
    pub focus_distance: f64,
    pub awb_mode: i32,
    pub auto_launch_android: bool,
    pub spout_enabled: bool,
    pub vcam_color_mode: VirtualCamColorMode,
}

impl Default for AppConfig {
    fn default() -> Self {
        Self {
            serial: String::new(),
            camera_id: String::new(),
            profile_index: 0,
            bitrate_mbps: 20,
            auto_exposure: true,
            iso: 400,
            exposure_ms: 8.0,
            auto_focus: true,
            focus_distance: 0.0,
            awb_mode: 1,
            auto_launch_android: true,
            spout_enabled: false,
            vcam_color_mode: VirtualCamColorMode::Auto,
        }
    }
}

impl AppConfig {
    pub fn config_path() -> PathBuf {
        let base = env::var("LOCALAPPDATA")
            .map(PathBuf::from)
            .unwrap_or_else(|_| PathBuf::from("."));
        let dir = base.join("S24Webcam");
        let _ = fs::create_dir_all(&dir);
        dir.join("settings.toml")
    }

    pub fn load() -> Self {
        let path = Self::config_path();
        fs::read_to_string(&path)
            .ok()
            .and_then(|raw| toml::from_str(&raw).ok())
            .unwrap_or_default()
    }

    pub fn save(&self) {
        let path = Self::config_path();
        if let Ok(serialized) = toml::to_string_pretty(self) {
            let _ = fs::write(path, serialized);
        }
    }
}
