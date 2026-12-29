use crate::adb::AdbClient;
use crate::config::{AppConfig, VirtualCamColorMode};
use crate::decoder::{DecodedFrame, H264Decoder};
use crate::gpu::color_pipeline::VideoColorPipeline;
use crate::output::spout::SpoutOutput;
use crate::output::vcam_shm::{SharedFrameWriter, FORMAT_BGRA, FORMAT_NV12};
use crate::protocol::{
    read_video_packet, CameraOptionDto, PacketHeader, StartCommand, PACKET_CONFIG, PACKET_FRAME,
    PACKET_HEARTBEAT, PROFILES,
};
use crate::telemetry::{SharedTelemetry, TelemetrySnapshot};
use crossbeam_channel::bounded;
use std::io::{BufRead, BufReader, Write};
use std::net::{Shutdown, TcpStream};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};
use windows::Win32::Graphics::Direct3D11::{
    ID3D11Device, ID3D11DeviceContext, ID3D11ShaderResourceView,
};
use windows::Win32::Media::MediaFoundation::{MFShutdown, MFStartup, MFSTARTUP_FULL, MF_VERSION};
use windows::Win32::System::Com::{CoInitializeEx, CoUninitialize, COINIT_MULTITHREADED};

#[derive(Debug, Clone)]
pub enum UserEvent {
    WakeUi,
}

#[derive(Clone)]
pub struct PreviewTextureHandle {
    pub srv: ID3D11ShaderResourceView,
    pub width: u32,
    pub height: u32,
}

// Safety: ID3D11ShaderResourceView is COM thread-safe when ID3D11Multithread is enabled on the device.
unsafe impl Send for PreviewTextureHandle {}
unsafe impl Sync for PreviewTextureHandle {}

#[derive(Default)]
pub struct SessionBridge {
    pub status: String,
    pub connected: bool,
    pub video_connected: bool,
    pub streaming: bool,
    pub cameras: Vec<CameraOptionDto>,
    pub preview: Option<PreviewTextureHandle>,
    pub spout_status: String,
}

struct EncodedMsg {
    header: PacketHeader,
    payload: Vec<u8>,
    received_at: Instant,
    reset: bool,
}

pub struct SessionController {
    bridge: Arc<Mutex<SessionBridge>>,
    telemetry: SharedTelemetry,
    stop_flag: Arc<AtomicBool>,
    streaming_desired: Arc<AtomicBool>,
    auto_launch_android: Arc<AtomicBool>,
    spout_enabled: Arc<AtomicBool>,
    vcam_color_mode: Arc<Mutex<VirtualCamColorMode>>,
    capture_w: Arc<AtomicU32>,
    capture_h: Arc<AtomicU32>,
    capture_fps: Arc<AtomicU32>,
    control_writer: Arc<Mutex<Option<TcpStream>>>,
    worker: Option<JoinHandle<()>>,
    d3d_device: ID3D11Device,
    d3d_context: ID3D11DeviceContext,
    gpu_lock: Arc<Mutex<()>>,
    wake_cb: Arc<dyn Fn() + Send + Sync>,
}

impl SessionController {
    pub fn new(
        d3d_device: ID3D11Device,
        d3d_context: ID3D11DeviceContext,
        gpu_lock: Arc<Mutex<()>>,
        bridge: Arc<Mutex<SessionBridge>>,
        telemetry: SharedTelemetry,
        wake_cb: Arc<dyn Fn() + Send + Sync>,
    ) -> Self {
        Self {
            bridge,
            telemetry,
            stop_flag: Arc::new(AtomicBool::new(false)),
            streaming_desired: Arc::new(AtomicBool::new(false)),
            auto_launch_android: Arc::new(AtomicBool::new(true)),
            spout_enabled: Arc::new(AtomicBool::new(false)),
            vcam_color_mode: Arc::new(Mutex::new(VirtualCamColorMode::Auto)),
            capture_w: Arc::new(AtomicU32::new(1920)),
            capture_h: Arc::new(AtomicU32::new(1080)),
            capture_fps: Arc::new(AtomicU32::new(30)),
            control_writer: Arc::new(Mutex::new(None)),
            worker: None,
            d3d_device,
            d3d_context,
            gpu_lock,
            wake_cb,
        }
    }

    pub fn set_runtime_options(
        &self,
        auto_launch_android: bool,
        spout_enabled: bool,
        color_mode: VirtualCamColorMode,
    ) {
        self.auto_launch_android.store(auto_launch_android, Ordering::Relaxed);
        self.spout_enabled.store(spout_enabled, Ordering::Relaxed);
        if let Ok(mut g) = self.vcam_color_mode.lock() {
            *g = color_mode;
        }
    }

    pub fn is_connecting_or_connected(&self) -> bool {
        self.worker.is_some()
    }

    pub fn connect(&mut self, serial: String) {
        self.disconnect();
        if serial.is_empty() {
            self.set_status("Selecciona un dispositivo ADB antes de conectar.");
            return;
        }
        self.stop_flag.store(false, Ordering::SeqCst);

        let bridge = self.bridge.clone();
        let telemetry = self.telemetry.clone();
        let stop_flag = self.stop_flag.clone();
        let streaming_desired = self.streaming_desired.clone();
        let auto_launch_android = self.auto_launch_android.clone();
        let spout_enabled = self.spout_enabled.clone();
        let vcam_color_mode = self.vcam_color_mode.clone();
        let capture_w = self.capture_w.clone();
        let capture_h = self.capture_h.clone();
        let capture_fps = self.capture_fps.clone();
        let control_writer = self.control_writer.clone();
        let d3d_device = self.d3d_device.clone();
        let d3d_context = self.d3d_context.clone();
        let gpu_lock = self.gpu_lock.clone();
        let wake_cb = self.wake_cb.clone();

        self.worker = Some(thread::spawn(move || {
            run_connection_loop(
                serial,
                bridge,
                telemetry,
                stop_flag,
                streaming_desired,
                auto_launch_android,
                spout_enabled,
                vcam_color_mode,
                capture_w,
                capture_h,
                capture_fps,
                control_writer,
                d3d_device,
                d3d_context,
                gpu_lock,
                wake_cb,
            );
        }));
    }

    pub fn disconnect(&mut self) {
        self.streaming_desired.store(false, Ordering::SeqCst);
        self.stop_flag.store(true, Ordering::SeqCst);
        if let Ok(mut guard) = self.control_writer.lock() {
            if let Some(stream) = guard.take() {
                let _ = stream.shutdown(Shutdown::Both);
            }
        }
        if let Some(handle) = self.worker.take() {
            let _ = handle.join();
        }
        if let Ok(mut b) = self.bridge.lock() {
            b.connected = false;
            b.video_connected = false;
            b.streaming = false;
            b.preview = None;
        }
        (self.wake_cb)();
    }

    pub fn start_stream(&self, cfg: &AppConfig) {
        let profile = PROFILES[cfg.profile_index.min(PROFILES.len() - 1)];
        self.capture_w.store(profile.width, Ordering::SeqCst);
        self.capture_h.store(profile.height, Ordering::SeqCst);
        self.capture_fps.store(profile.fps, Ordering::SeqCst);

        let cmd = StartCommand {
            kind: "start",
            request_id: "start",
            camera_id: cfg.camera_id.clone(),
            width: profile.width,
            height: profile.height,
            fps: profile.fps,
            bitrate: cfg.bitrate_mbps.clamp(4, 80) * 1_000_000,
            auto_exposure: cfg.auto_exposure,
            iso: if cfg.auto_exposure { None } else { Some(cfg.iso.max(1)) },
            exposure_ns: if cfg.auto_exposure {
                None
            } else {
                Some((cfg.exposure_ms.clamp(0.1, 1000.0) * 1_000_000.0) as u64)
            },
            auto_focus: if cfg.auto_focus { Some(true) } else { None },
            focus_distance: if cfg.auto_focus { None } else { Some(cfg.focus_distance.max(0.0)) },
            awb_mode: cfg.awb_mode,
        };
        if let Ok(json) = serde_json::to_string(&cmd) {
            self.streaming_desired.store(true, Ordering::SeqCst);
            if self.send_json_line(&json) {
                self.set_status("Solicitando captura Camera2 al Galaxy S24…");
            }
        }
    }

    pub fn stop_stream(&self) {
        self.streaming_desired.store(false, Ordering::SeqCst);
        let _ = self.send_json_line(r#"{"type":"stop","requestId":"stop"}"#);
        if let Ok(mut b) = self.bridge.lock() {
            b.streaming = false;
            b.preview = None;
            b.status = "Captura detenida. El S24 sigue conectado.".to_string();
        }
        (self.wake_cb)();
    }

    pub fn apply_controls(&self, cfg: &AppConfig) {
        let exp = if cfg.auto_exposure {
            r#"{"type":"setExposure","requestId":"exposure","autoExposure":true}"#.to_string()
        } else {
            let ns = (cfg.exposure_ms.clamp(0.1, 1000.0) * 1_000_000.0) as u64;
            format!(
                r#"{{"type":"setExposure","requestId":"exposure","autoExposure":false,"iso":{},"exposureNs":{}}}"#,
                cfg.iso.max(1),
                ns
            )
        };
        let foc = if cfg.auto_focus {
            r#"{"type":"setFocus","requestId":"focus","autoFocus":true}"#.to_string()
        } else {
            format!(
                r#"{{"type":"setFocus","requestId":"focus","focusDistance":{}}}"#,
                cfg.focus_distance.max(0.0)
            )
        };
        let awb = format!(
            r#"{{"type":"setWhiteBalance","requestId":"awb","awbMode":{}}}"#,
            cfg.awb_mode
        );
        let _ = self.send_json_line(&exp);
        let _ = self.send_json_line(&foc);
        let _ = self.send_json_line(&awb);
        self.set_status("Ajustes Camera2 enviados al S24.");
    }

    pub fn switch_camera(&self, camera_id: &str) {
        if self.streaming_desired.load(Ordering::SeqCst) {
            let json = serde_json::json!({
                "type": "setCamera",
                "requestId": "lens",
                "cameraId": camera_id,
            })
            .to_string();
            let _ = self.send_json_line(&json);
        }
    }

    fn send_json_line(&self, line: &str) -> bool {
        if let Ok(mut guard) = self.control_writer.lock() {
            if let Some(stream) = guard.as_mut() {
                let payload = format!("{line}\n");
                if stream.write_all(payload.as_bytes()).is_ok() && stream.flush().is_ok() {
                    return true;
                }
            }
        }
        self.set_status("Canal de control desconectado.");
        false
    }

    fn set_status(&self, msg: impl Into<String>) {
        if let Ok(mut b) = self.bridge.lock() {
            b.status = msg.into();
        }
        (self.wake_cb)();
    }
}

impl Drop for SessionController {
    fn drop(&mut self) {
        self.disconnect();
    }
}

#[allow(clippy::too_many_arguments)]
fn run_connection_loop(
    serial: String,
    bridge: Arc<Mutex<SessionBridge>>,
    telemetry: SharedTelemetry,
    stop_flag: Arc<AtomicBool>,
    streaming_desired: Arc<AtomicBool>,
    auto_launch_android: Arc<AtomicBool>,
    spout_enabled: Arc<AtomicBool>,
    vcam_color_mode: Arc<Mutex<VirtualCamColorMode>>,
    capture_w: Arc<AtomicU32>,
    capture_h: Arc<AtomicU32>,
    capture_fps: Arc<AtomicU32>,
    control_writer: Arc<Mutex<Option<TcpStream>>>,
    d3d_device: ID3D11Device,
    d3d_context: ID3D11DeviceContext,
    gpu_lock: Arc<Mutex<()>>,
    wake_cb: Arc<dyn Fn() + Send + Sync>,
) {
    let set_status = |msg: String| {
        if let Ok(mut b) = bridge.lock() {
            b.status = msg;
        }
        (wake_cb)();
    };

    let adb = AdbClient::discover();
    if !adb.is_available() {
        set_status("No se encontró adb.exe. Instala Android SDK Platform Tools.".to_string());
        return;
    }

    let mut launched_once = false;

    while !stop_flag.load(Ordering::SeqCst) {
        let devices = match adb.devices() {
            Ok(d) => d,
            Err(e) => {
                set_status(e);
                sleep_check(&stop_flag, Duration::from_millis(1200));
                continue;
            }
        };
        let Some(dev) = devices.iter().find(|d| d.serial == serial) else {
            set_status(format!("Esperando al S24 ({serial}) por USB…"));
            sleep_check(&stop_flag, Duration::from_millis(1200));
            continue;
        };
        if dev.state != "device" {
            let msg = if dev.state == "unauthorized" {
                "ADB no autorizado: desbloquea el S24 y acepta la depuración USB."
            } else {
                "El S24 aparece sin conexión en ADB. Revisa el cable USB."
            };
            set_status(msg.to_string());
            sleep_check(&stop_flag, Duration::from_millis(1400));
            continue;
        }

        let ctrl_port = match adb.forward_abstract(&serial, "s24webcam_control_v1") {
            Ok(p) => p,
            Err(e) => {
                set_status(e);
                sleep_check(&stop_flag, Duration::from_millis(1200));
                continue;
            }
        };
        let vid_port = match adb.forward_abstract(&serial, "s24webcam_video_v1") {
            Ok(p) => p,
            Err(e) => {
                adb.remove_forward(&serial, ctrl_port);
                set_status(e);
                sleep_check(&stop_flag, Duration::from_millis(1200));
                continue;
            }
        };

        let ctrl_stream = TcpStream::connect(("127.0.0.1", ctrl_port));
        let vid_stream = TcpStream::connect(("127.0.0.1", vid_port));
        let (Ok(ctrl), Ok(vid)) = (ctrl_stream, vid_stream) else {
            adb.remove_forward(&serial, ctrl_port);
            adb.remove_forward(&serial, vid_port);
            if auto_launch_android.load(Ordering::Relaxed) && !launched_once {
                set_status("Iniciando automáticamente S24 Webcam en el teléfono por ADB…".to_string());
                let _ = adb.launch_android_server(&serial, true);
                launched_once = true;
                sleep_check(&stop_flag, Duration::from_millis(1400));
            } else {
                set_status(
                    "La app del S24 aún no escucha. Si el teléfono está bloqueado, desbloquéalo una vez."
                        .to_string(),
                );
                launched_once = false;
                sleep_check(&stop_flag, Duration::from_millis(1500));
            }
            continue;
        };
        launched_once = false;

        let _ = ctrl.set_nodelay(true);
        let _ = vid.set_nodelay(true);
        let _ = vid.set_read_timeout(Some(Duration::from_millis(3500)));

        let Ok(ctrl_write) = ctrl.try_clone() else {
            adb.remove_forward(&serial, ctrl_port);
            adb.remove_forward(&serial, vid_port);
            continue;
        };
        if let Ok(mut g) = control_writer.lock() {
            *g = Some(ctrl_write);
        }
        if let Ok(mut b) = bridge.lock() {
            b.connected = true;
            b.status = format!("Conectado por ADB a {serial}. Negociando Camera2…");
        }
        (wake_cb)();

        // Send hello
        if let Ok(mut g) = control_writer.lock() {
            if let Some(w) = g.as_mut() {
                let _ = w.write_all(b"{\"type\":\"hello\",\"requestId\":\"hello\",\"version\":1}\n");
                let _ = w.flush();
            }
        }

        // Spawn video receiver + GPU decoder thread
        let session_stop = Arc::new(AtomicBool::new(false));
        let vid_stop = session_stop.clone();
        let vid_global_stop = stop_flag.clone();
        let vid_bridge = bridge.clone();
        let vid_telemetry = telemetry.clone();
        let vid_streaming = streaming_desired.clone();
        let vid_spout = spout_enabled.clone();
        let vid_color_mode = vcam_color_mode.clone();
        let vid_w = capture_w.clone();
        let vid_h = capture_h.clone();
        let vid_fps = capture_fps.clone();
        let vid_ctrl_writer = control_writer.clone();
        let vid_d3d_dev = d3d_device.clone();
        let vid_d3d_ctx = d3d_context.clone();
        let vid_gpu_lock = gpu_lock.clone();
        let vid_wake = wake_cb.clone();
        let ctrl_for_kill = ctrl.try_clone().ok();

        let video_thread = thread::spawn(move || {
            run_video_pipeline(
                vid,
                vid_stop,
                vid_global_stop,
                vid_bridge,
                vid_telemetry,
                vid_streaming,
                vid_spout,
                vid_color_mode,
                vid_w,
                vid_h,
                vid_fps,
                vid_ctrl_writer,
                vid_d3d_dev,
                vid_d3d_ctx,
                vid_gpu_lock,
                vid_wake,
            );
            if let Some(c) = ctrl_for_kill {
                let _ = c.shutdown(Shutdown::Both);
            }
        });

        // Control read loop
        let mut reader = BufReader::new(ctrl);
        let mut line = String::new();
        while !stop_flag.load(Ordering::SeqCst) {
            line.clear();
            match reader.read_line(&mut line) {
                Ok(0) | Err(_) => break,
                Ok(_) => {
                    let trimmed = line.trim();
                    if trimmed.is_empty() {
                        continue;
                    }
                    handle_control_json(trimmed, &bridge, &wake_cb);
                }
            }
        }

        session_stop.store(true, Ordering::SeqCst);
        let _ = video_thread.join();

        if let Ok(mut g) = control_writer.lock() {
            *g = None;
        }
        adb.remove_forward(&serial, ctrl_port);
        adb.remove_forward(&serial, vid_port);

        if let Ok(mut b) = bridge.lock() {
            b.connected = false;
            b.video_connected = false;
            b.streaming = false;
            b.preview = None;
        }
        if !stop_flag.load(Ordering::SeqCst) {
            set_status("Conexión USB interrumpida. Reconectando al mismo S24…".to_string());
            sleep_check(&stop_flag, Duration::from_millis(700));
        }
    }
}

fn handle_control_json(
    line: &str,
    bridge: &Arc<Mutex<SessionBridge>>,
    wake_cb: &Arc<dyn Fn() + Send + Sync>,
) {
    let Ok(val) = serde_json::from_str::<serde_json::Value>(line) else {
        return;
    };
    let kind = val.get("type").and_then(|v| v.as_str()).unwrap_or("");
    if let Ok(mut b) = bridge.lock() {
        match kind {
            "capabilities" => {
                b.video_connected = val
                    .get("videoConnected")
                    .and_then(|v| v.as_bool())
                    .unwrap_or(false);
                if let Some(cams) = val.get("cameras") {
                    if let Ok(parsed) = serde_json::from_value::<Vec<CameraOptionDto>>(cams.clone()) {
                        b.cameras = parsed;
                    }
                }
                b.status = "Capacidades Camera2 recibidas. Selecciona lente/perfil y pulsa Iniciar."
                    .to_string();
            }
            "videoConnected" => {
                b.video_connected = true;
            }
            "videoDisconnected" => {
                b.video_connected = false;
                b.streaming = false;
            }
            "captureStarted" => {
                let w = val.get("width").and_then(|v| v.as_u64()).unwrap_or(1920);
                let h = val.get("height").and_then(|v| v.as_u64()).unwrap_or(1080);
                let fps = val.get("fps").and_then(|v| v.as_u64()).unwrap_or(30);
                b.streaming = true;
                b.status = format!("Camera2 activa: {w}×{h} @ {fps} FPS.");
            }
            "response" => {
                if val.get("ok").and_then(|v| v.as_bool()) == Some(false) {
                    let err = val.get("error").and_then(|v| v.as_str()).unwrap_or("sin detalle");
                    b.status = format!("El S24 rechazó el ajuste: {err}");
                }
            }
            "captureError" | "error" => {
                let err = val.get("message").and_then(|v| v.as_str()).unwrap_or("sin detalle");
                b.status = format!("Error del teléfono: {err}");
            }
            _ => {}
        }
    }
    (wake_cb)();
}

#[allow(clippy::too_many_arguments)]
fn run_video_pipeline(
    mut vid: TcpStream,
    session_stop: Arc<AtomicBool>,
    global_stop: Arc<AtomicBool>,
    bridge: Arc<Mutex<SessionBridge>>,
    telemetry: SharedTelemetry,
    streaming_desired: Arc<AtomicBool>,
    spout_enabled: Arc<AtomicBool>,
    vcam_color_mode: Arc<Mutex<VirtualCamColorMode>>,
    capture_w: Arc<AtomicU32>,
    capture_h: Arc<AtomicU32>,
    capture_fps: Arc<AtomicU32>,
    control_writer: Arc<Mutex<Option<TcpStream>>>,
    d3d_device: ID3D11Device,
    d3d_context: ID3D11DeviceContext,
    gpu_lock: Arc<Mutex<()>>,
    wake_cb: Arc<dyn Fn() + Send + Sync>,
) {
    // 12-packet bounded channel (prevents 1s keyframe drops on minor USB micro-stalls).
    let (tx, rx) = bounded::<EncodedMsg>(12);
    let encoded_bytes = Arc::new(AtomicU64::new(0));
    let dropped_recoveries = Arc::new(AtomicU32::new(0));

    let dec_bytes = encoded_bytes.clone();
    let dec_drops = dropped_recoveries.clone();
    let dec_bridge = bridge.clone();
    let dec_telemetry = telemetry.clone();
    let dec_streaming = streaming_desired.clone();
    let dec_spout = spout_enabled.clone();
    let dec_color_mode = vcam_color_mode.clone();
    let dec_w = capture_w.clone();
    let dec_h = capture_h.clone();
    let dec_fps = capture_fps.clone();
    let dec_wake = wake_cb.clone();

    // Dedicated Decoder + GPU HLSL + Staging Ring + Spout2 thread (single owner of GPU work!).
    let gpu_thread = thread::spawn(move || unsafe {
        let com_ok = CoInitializeEx(None, COINIT_MULTITHREADED).is_ok();
        if MFStartup(MF_VERSION, MFSTARTUP_FULL).is_err() {
            if com_ok {
                CoUninitialize();
            }
            return;
        }

        let mut decoder = H264Decoder::new();
        let mut gpu = match VideoColorPipeline::new(d3d_device.clone(), d3d_context.clone()) {
            Ok(p) => p,
            Err(e) => {
                if let Ok(mut b) = dec_bridge.lock() {
                    b.status = format!("Error GPU D3D11: {e}");
                }
                let _ = MFShutdown();
                if com_ok {
                    CoUninitialize();
                }
                return;
            }
        };
        let mut writer = SharedFrameWriter::new_for_current_user();
        let mut spout = SpoutOutput::new("S24 Webcam");

        let mut installed_config: Vec<u8> = Vec::new();
        let mut seq_counter = 0u64;
        let mut interval_decoded = 0u32;
        let mut interval_published = 0u32;
        let mut last_tick = Instant::now();
        let mut last_color_label = String::from("—");

        while let Ok(msg) = rx.recv() {
            if msg.header.kind == PACKET_CONFIG {
                let w = dec_w.load(Ordering::SeqCst);
                let h = dec_h.load(Ordering::SeqCst);
                let fps = dec_fps.load(Ordering::SeqCst);
                if installed_config != msg.payload {
                    if let Err(e) = decoder.configure(Some(&d3d_device), &msg.payload, w, h, fps) {
                        if let Ok(mut b) = dec_bridge.lock() {
                            b.status = format!("Decodificación H.264: {e}");
                        }
                        break;
                    }
                    installed_config = msg.payload;
                } else if msg.reset {
                    decoder.flush(&msg.payload);
                }
                continue;
            }

            if msg.header.kind == PACKET_FRAME && msg.received_at.elapsed() > Duration::from_millis(150) {
                dec_drops.fetch_add(1, Ordering::Relaxed);
                continue;
            }
            let want_spout = dec_spout.load(Ordering::Relaxed);
            spout.set_enabled(want_spout);
            let mode = dec_color_mode
                .lock()
                .map(|g| *g)
                .unwrap_or(VirtualCamColorMode::Auto);

            let is_hw = decoder.is_hardware();
            let decode_res = decoder.decode(&msg.payload, msg.header.presentation_time_us, |frame| {
                if !dec_streaming.load(Ordering::SeqCst) {
                    return;
                }
                seq_counter += 1;
                interval_decoded += 1;
                let (fw, fh, color) = match &frame {
                    DecodedFrame::GpuNv12 { width, height, color, .. } => (*width, *height, *color),
                    DecodedFrame::CpuNv12 { width, height, color, .. } => (*width, *height, *color),
                };
                last_color_label = color.label().to_string();

                let process_result = {
                    let _gpu_guard = gpu_lock.lock().unwrap();
                    let res = gpu.process_frame(&frame, seq_counter, mode, &mut writer);
                    if res.is_ok() && want_spout {
                        if let Some(tex) = &gpu.preview_bgra {
                            spout.send_texture(tex);
                        }
                    }
                    res
                };

                if let Ok(published) = process_result {
                    if published {
                        interval_published += 1;
                    }
                    if let Some(srv) = &gpu.preview_srv {
                        if let Ok(mut b) = dec_bridge.lock() {
                            b.preview = Some(PreviewTextureHandle {
                                srv: srv.clone(),
                                width: fw,
                                height: fh,
                            });
                            b.spout_status = spout.status_detail().to_string();
                        }
                        (dec_wake)();
                    }
                }

                let elapsed = last_tick.elapsed().as_secs_f64();
                if elapsed >= 1.0 {
                    let bytes = dec_bytes.swap(0, Ordering::Relaxed);
                    let consumer_fmt = match writer.consumer_requested_format() {
                        FORMAT_NV12 => "NV12 BT.709 (HLSL)",
                        FORMAT_BGRA => "RGB32/BGRA (GPU)",
                        _ => "Sin consumidor",
                    };
                    dec_telemetry.update(TelemetrySnapshot {
                        width: fw,
                        height: fh,
                        capture_fps: interval_decoded as f64 / elapsed,
                        published_fps: interval_published as f64 / elapsed,
                        bitrate_mbps: (bytes as f64 * 8.0) / elapsed / 1_000_000.0,
                        dropped_recoveries: dec_drops.load(Ordering::Relaxed),
                        color_label: last_color_label.clone(),
                        hardware_decoder: is_hw,
                        consumer_format: consumer_fmt.to_string(),
                        spout_active: spout.is_active(),
                    });
                    interval_decoded = 0;
                    interval_published = 0;
                    last_tick = Instant::now();
                }
            });

            if let Err(e) = decode_res {
                if let Ok(mut b) = dec_bridge.lock() {
                    b.status = format!("Error H.264: {e}");
                }
                break;
            }
        }

        writer.clear_no_signal();
        spout.shutdown();
        decoder.reset();
        let _ = MFShutdown();
        if com_ok {
            CoUninitialize();
        }
    });

    // Socket reader loop with latency-aware backpressure (>150ms).
    let mut config_cache: Vec<u8> = Vec::new();
    let mut awaiting_key = true;
    while !session_stop.load(Ordering::SeqCst) && !global_stop.load(Ordering::SeqCst) {
        let Ok((header, payload)) = read_video_packet(&mut vid) else {
            break;
        };
        encoded_bytes.fetch_add(payload.len() as u64, Ordering::Relaxed);
        if header.kind == PACKET_HEARTBEAT {
            continue;
        }
        if header.kind == PACKET_CONFIG {
            config_cache = payload;
            continue;
        }
        if header.kind != PACKET_FRAME {
            continue;
        }

        let is_key = header.is_key_frame();
        if awaiting_key {
            if !is_key || config_cache.is_empty() {
                continue;
            }
            let mut cfg_hdr = header;
            cfg_hdr.kind = PACKET_CONFIG;
            if tx
                .try_send(EncodedMsg {
                    header: cfg_hdr,
                    payload: config_cache.clone(),
                    received_at: Instant::now(),
                    reset: true,
                })
                .is_err()
            {
                continue;
            }
            awaiting_key = false;
        }

        let msg = EncodedMsg {
            header,
            payload,
            received_at: Instant::now(),
            reset: false,
        };
        if tx.try_send(msg).is_err() {
            // Queue full -> request keyframe recovery cleanly without blocking socket.
            awaiting_key = true;
            dropped_recoveries.fetch_add(1, Ordering::Relaxed);
            request_keyframe(&control_writer);
        }
    }

    drop(tx);
    let _ = gpu_thread.join();
}

fn request_keyframe(control_writer: &Arc<Mutex<Option<TcpStream>>>) {
    if let Ok(mut g) = control_writer.lock() {
        if let Some(w) = g.as_mut() {
            let _ = w.write_all(b"{\"type\":\"requestKeyframe\",\"requestId\":\"backpressure\"}\n");
            let _ = w.flush();
        }
    }
}

fn sleep_check(stop: &AtomicBool, total: Duration) {
    let end = Instant::now() + total;
    while !stop.load(Ordering::SeqCst) && Instant::now() < end {
        thread::sleep(Duration::from_millis(80));
    }
}
