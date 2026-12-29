use std::sync::{Arc, Mutex};

#[derive(Debug, Clone, Default)]
pub struct TelemetrySnapshot {
    pub width: u32,
    pub height: u32,
    pub capture_fps: f64,
    pub published_fps: f64,
    pub bitrate_mbps: f64,
    pub dropped_recoveries: u32,
    pub color_label: String,
    pub hardware_decoder: bool,
    pub consumer_format: String,
    pub spout_active: bool,
}

#[derive(Clone, Default)]
pub struct SharedTelemetry {
    inner: Arc<Mutex<TelemetrySnapshot>>,
}

impl SharedTelemetry {
    pub fn update(&self, snapshot: TelemetrySnapshot) {
        if let Ok(mut guard) = self.inner.lock() {
            *guard = snapshot;
        }
    }

    pub fn read(&self) -> TelemetrySnapshot {
        self.inner.lock().map(|g| g.clone()).unwrap_or_default()
    }
}
