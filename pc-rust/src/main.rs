#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod adb;
mod config;
mod decoder;
mod gpu;
mod output;
mod protocol;
mod session;
mod telemetry;

use crate::adb::{AdbClient, AdbDevice};
use crate::config::{AppConfig, VirtualCamColorMode};
use crate::gpu::create_d3d11_device;
use crate::gpu::egui_d3d11::EguiD3D11Renderer;
use crate::output::vcam_reg::{register_virtual_camera, unregister_virtual_camera};
use crate::protocol::PROFILES;
use crate::session::{SessionBridge, SessionController, UserEvent};
use crate::telemetry::SharedTelemetry;
use std::sync::{Arc, Mutex};
use windows::core::Interface;
use windows::Win32::Foundation::HWND;
use windows::Win32::Graphics::Direct3D11::{
    ID3D11Device, ID3D11DeviceContext, ID3D11RenderTargetView, ID3D11Texture2D,
};
use windows::Win32::Graphics::Dxgi::Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SAMPLE_DESC};
use windows::Win32::Graphics::Dxgi::{
    IDXGIDevice, IDXGIFactory2, IDXGISwapChain1, DXGI_MWA_NO_ALT_ENTER, DXGI_PRESENT,
    DXGI_SCALING_STRETCH, DXGI_SWAP_CHAIN_DESC1, DXGI_SWAP_EFFECT_FLIP_DISCARD,
    DXGI_USAGE_RENDER_TARGET_OUTPUT,
};
use winit::application::ApplicationHandler;
use winit::dpi::LogicalSize;
use winit::event::WindowEvent;
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop, EventLoopProxy};
use winit::raw_window_handle::{HasWindowHandle, RawWindowHandle};
use winit::window::{Icon, Window, WindowId};

const AWB_MODES: [(i32, &str); 6] = [
    (1, "Automático"),
    (2, "Incandescente"),
    (3, "Fluorescente"),
    (4, "Fluorescente cálido"),
    (5, "Luz día"),
    (6, "Nublado"),
];

struct GpuWindowState {
    window: Arc<Window>,
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    swap_chain: IDXGISwapChain1,
    rtv: ID3D11RenderTargetView,
    width: u32,
    height: u32,
    egui_ctx: egui::Context,
    egui_winit: egui_winit::State,
    renderer: EguiD3D11Renderer,
}

impl GpuWindowState {
    fn new(
        window: Arc<Window>,
        device: ID3D11Device,
        context: ID3D11DeviceContext,
    ) -> Result<Self, String> {
        let size = window.inner_size();
        let width = size.width.max(1);
        let height = size.height.max(1);

        let hwnd = match window.window_handle().map_err(|e| e.to_string())?.as_raw() {
            RawWindowHandle::Win32(h) => HWND(h.hwnd.get() as *mut _),
            _ => return Err("Solo Windows está soportado".to_string()),
        };

        let (swap_chain, rtv) = unsafe {
            let dxgi_dev: IDXGIDevice = device.cast().map_err(|e| e.to_string())?;
            let adapter = dxgi_dev.GetAdapter().map_err(|e| e.to_string())?;
            let factory: IDXGIFactory2 = adapter.GetParent().map_err(|e| e.to_string())?;

            let desc = DXGI_SWAP_CHAIN_DESC1 {
                Width: width,
                Height: height,
                Format: DXGI_FORMAT_B8G8R8A8_UNORM,
                SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
                BufferUsage: DXGI_USAGE_RENDER_TARGET_OUTPUT,
                BufferCount: 2,
                Scaling: DXGI_SCALING_STRETCH,
                SwapEffect: DXGI_SWAP_EFFECT_FLIP_DISCARD,
                ..Default::default()
            };
            let sc = factory
                .CreateSwapChainForHwnd(&device, hwnd, &desc, None, None)
                .map_err(|e| format!("CreateSwapChainForHwnd: {e}"))?;
            let _ = factory.MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            let back: ID3D11Texture2D = sc.GetBuffer(0).map_err(|e| e.to_string())?;
            let mut rtv = None;
            device
                .CreateRenderTargetView(&back, None, Some(&mut rtv))
                .map_err(|e| e.to_string())?;
            (sc, rtv.unwrap())
        };

        let egui_ctx = egui::Context::default();
        egui_ctx.set_visuals(egui::Visuals::dark());
        let egui_winit = egui_winit::State::new(
            egui_ctx.clone(),
            egui::ViewportId::ROOT,
            window.as_ref(),
            Some(window.scale_factor() as f32),
            None,
            None,
        );
        let renderer = EguiD3D11Renderer::new(device.clone(), context.clone())?;

        Ok(Self {
            window,
            device,
            context,
            swap_chain,
            rtv,
            width,
            height,
            egui_ctx,
            egui_winit,
            renderer,
        })
    }

    fn resize(&mut self, new_w: u32, new_h: u32) {
        let w = new_w.max(1);
        let h = new_h.max(1);
        if w == self.width && h == self.height {
            return;
        }
        unsafe {
            self.context.OMSetRenderTargets(None, None);
            // Drop old RTV before ResizeBuffers by replacing with a dummy? We must drop rtv first.
            let back_placeholder = self.swap_chain.GetBuffer::<ID3D11Texture2D>(0);
            drop(back_placeholder);
        }
        // Temporarily recreate RTV cleanly using Option-like swap:
        let _ = self.recreate_swapchain_rtv(w, h);
    }

    fn recreate_swapchain_rtv(&mut self, w: u32, h: u32) -> Result<(), String> {
        unsafe {
            self.context.OMSetRenderTargets(None, None);
            // Release all refs to backbuffer by overwriting self.rtv via a dummy 1x1 RTV first.
            let dummy_desc = windows::Win32::Graphics::Direct3D11::D3D11_TEXTURE2D_DESC {
                Width: 1,
                Height: 1,
                MipLevels: 1,
                ArraySize: 1,
                Format: DXGI_FORMAT_B8G8R8A8_UNORM,
                SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
                Usage: windows::Win32::Graphics::Direct3D11::D3D11_USAGE_DEFAULT,
                BindFlags: windows::Win32::Graphics::Direct3D11::D3D11_BIND_RENDER_TARGET.0 as u32,
                ..Default::default()
            };
            let mut dummy_tex = None;
            self.device.CreateTexture2D(&dummy_desc, None, Some(&mut dummy_tex)).map_err(|e| e.to_string())?;
            let mut dummy_rtv = None;
            self.device.CreateRenderTargetView(dummy_tex.as_ref().unwrap(), None, Some(&mut dummy_rtv)).map_err(|e| e.to_string())?;
            self.rtv = dummy_rtv.unwrap();

            self.swap_chain
                .ResizeBuffers(0, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, windows::Win32::Graphics::Dxgi::DXGI_SWAP_CHAIN_FLAG(0))
                .map_err(|e| format!("ResizeBuffers: {e}"))?;
            let back: ID3D11Texture2D = self.swap_chain.GetBuffer(0).map_err(|e| e.to_string())?;
            let mut rtv = None;
            self.device.CreateRenderTargetView(&back, None, Some(&mut rtv)).map_err(|e| e.to_string())?;
            self.rtv = rtv.unwrap();
            self.width = w;
            self.height = h;
            Ok(())
        }
    }
}

struct S24App {
    proxy: EventLoopProxy<UserEvent>,
    gpu_window: Option<GpuWindowState>,
    gpu_lock: Arc<Mutex<()>>,
    cfg: AppConfig,
    devices: Vec<AdbDevice>,
    selected_device_idx: usize,
    selected_camera_idx: usize,
    bridge: Arc<Mutex<SessionBridge>>,
    telemetry: SharedTelemetry,
    session: Option<SessionController>,
}

impl S24App {
    fn new(proxy: EventLoopProxy<UserEvent>) -> Self {
        let cfg = AppConfig::load();
        let bridge = Arc::new(Mutex::new(SessionBridge {
            status: "Conecta el Galaxy S24 por USB y pulsa Buscar o Conectar.".to_string(),
            spout_status: "Spout2 inactivo".to_string(),
            ..Default::default()
        }));
        let mut app = Self {
            proxy,
            gpu_window: None,
            gpu_lock: Arc::new(Mutex::new(())),
            cfg,
            devices: Vec::new(),
            selected_device_idx: 0,
            selected_camera_idx: 0,
            bridge,
            telemetry: SharedTelemetry::default(),
            session: None,
        };
        app.refresh_devices();
        app
    }

    fn refresh_devices(&mut self) {
        let adb = AdbClient::discover();
        if !adb.is_available() {
            if let Ok(mut b) = self.bridge.lock() {
                b.status = "No se encontró adb.exe. Instala Android SDK Platform Tools.".to_string();
            }
            return;
        }
        match adb.devices() {
            Ok(list) => {
                self.devices = list;
                self.selected_device_idx = self
                    .devices
                    .iter()
                    .position(|d| d.serial == self.cfg.serial)
                    .or_else(|| self.devices.iter().position(|d| d.state == "device"))
                    .unwrap_or(0);
                if let Ok(mut b) = self.bridge.lock() {
                    b.status = if self.devices.is_empty() {
                        "No hay teléfonos ADB conectados. Activa Depuración USB en el S24.".to_string()
                    } else {
                        "S24 detectado. Pulsa Conectar (auto-iniciará la app móvil si hace falta).".to_string()
                    };
                }
            }
            Err(e) => {
                if let Ok(mut b) = self.bridge.lock() {
                    b.status = e;
                }
            }
        }
    }

    fn render_frame(&mut self) {
        let Some(gw) = self.gpu_window.as_mut() else {
            return;
        };

        let raw_input = gw.egui_winit.take_egui_input(gw.window.as_ref());
        let mut preview_rect = egui::Rect::NOTHING;

        let (status, connected, video_connected, streaming, cameras, preview_handle, spout_status) = {
            let b = self.bridge.lock().unwrap();
            (
                b.status.clone(),
                b.connected,
                b.video_connected,
                b.streaming,
                b.cameras.clone(),
                b.preview.clone(),
                b.spout_status.clone(),
            )
        };
        let tele = self.telemetry.read();

        if !cameras.is_empty() && self.selected_camera_idx >= cameras.len() {
            self.selected_camera_idx = cameras
                .iter()
                .position(|c| c.id == self.cfg.camera_id)
                .unwrap_or(0);
        }

        let mut do_refresh = false;
        let mut do_connect = false;
        let mut do_disconnect = false;
        let mut do_start = false;
        let mut do_stop = false;
        let mut do_apply = false;
        let mut do_register = false;
        let mut do_unregister = false;
        let mut switch_cam: Option<String> = None;
        let mut runtime_opts_changed = false;

        let full_output = gw.egui_ctx.run(raw_input, |ctx| {
            egui::TopBottomPanel::top("controls_panel")
                .frame(egui::Frame::side_top_panel(&ctx.style()).inner_margin(egui::Margin::same(10.0)))
                .show(ctx, |ui| {
                    ui.horizontal_wrapped(|ui| {
                        ui.label("Dispositivo ADB:");
                        let dev_label = self
                            .devices
                            .get(self.selected_device_idx)
                            .map(|d| d.display_label())
                            .unwrap_or_else(|| "Ninguno".to_string());
                        egui::ComboBox::from_id_salt("adb_dev")
                            .selected_text(dev_label)
                            .width(280.0)
                            .show_ui(ui, |ui| {
                                for (i, d) in self.devices.iter().enumerate() {
                                    ui.selectable_value(&mut self.selected_device_idx, i, d.display_label());
                                }
                            });
                        if ui.button("Buscar").clicked() {
                            do_refresh = true;
                        }
                        if !connected {
                            if ui.button("Conectar").clicked() {
                                do_connect = true;
                            }
                        } else if ui.button("Desconectar").clicked() {
                            do_disconnect = true;
                        }
                        ui.separator();
                        if ui.button("Registrar cámara virtual").clicked() {
                            do_register = true;
                        }
                        if ui.button("Retirar cámara").clicked() {
                            do_unregister = true;
                        }
                    });

                    ui.add_space(4.0);
                    ui.horizontal_wrapped(|ui| {
                        ui.label("Lente:");
                        let cam_label = cameras
                            .get(self.selected_camera_idx)
                            .map(|c| c.display_name())
                            .unwrap_or_else(|| "Esperando capacidades…".to_string());
                        egui::ComboBox::from_id_salt("cam_lens")
                            .selected_text(cam_label)
                            .width(240.0)
                            .show_ui(ui, |ui| {
                                for (i, c) in cameras.iter().enumerate() {
                                    if ui
                                        .selectable_value(&mut self.selected_camera_idx, i, c.display_name())
                                        .changed()
                                    {
                                        self.cfg.camera_id = c.id.clone();
                                        self.cfg.save();
                                        switch_cam = Some(c.id.clone());
                                    }
                                }
                            });

                        ui.label("Perfil:");
                        ui.add_enabled_ui(!streaming, |ui| {
                            egui::ComboBox::from_id_salt("profile")
                                .selected_text(PROFILES[self.cfg.profile_index.min(2)].label)
                                .width(160.0)
                                .show_ui(ui, |ui| {
                                    for (i, p) in PROFILES.iter().enumerate() {
                                        if ui
                                            .selectable_value(&mut self.cfg.profile_index, i, p.label)
                                            .changed()
                                        {
                                            self.cfg.bitrate_mbps = p.default_bitrate_mbps;
                                            self.cfg.save();
                                        }
                                    }
                                });
                            ui.label("Mbit/s:");
                            if ui
                                .add(egui::DragValue::new(&mut self.cfg.bitrate_mbps).range(4..=80))
                                .changed()
                            {
                                self.cfg.save();
                            }
                        });

                        if ui
                            .add_enabled(connected && video_connected && !cameras.is_empty(), egui::Button::new("Iniciar"))
                            .clicked()
                        {
                            do_start = true;
                        }
                        if ui.add_enabled(streaming, egui::Button::new("Detener")).clicked() {
                            do_stop = true;
                        }
                    });

                    ui.add_space(4.0);
                    ui.horizontal_wrapped(|ui| {
                        if ui.checkbox(&mut self.cfg.auto_exposure, "Expo. auto").changed() {
                            self.cfg.save();
                        }
                        ui.add_enabled_ui(!self.cfg.auto_exposure, |ui| {
                            ui.label("ISO:");
                            ui.add(egui::DragValue::new(&mut self.cfg.iso).range(50..=6400));
                            ui.label("ms:");
                            ui.add(egui::DragValue::new(&mut self.cfg.exposure_ms).range(0.5..=1000.0).speed(0.2));
                        });
                        ui.separator();
                        if ui.checkbox(&mut self.cfg.auto_focus, "Enfoque auto").changed() {
                            self.cfg.save();
                        }
                        ui.add_enabled_ui(!self.cfg.auto_focus, |ui| {
                            ui.add(egui::DragValue::new(&mut self.cfg.focus_distance).range(0.0..=15.0).speed(0.1));
                        });
                        ui.separator();
                        let awb_label = AWB_MODES
                            .iter()
                            .find(|(v, _)| *v == self.cfg.awb_mode)
                            .map(|(_, l)| *l)
                            .unwrap_or("Automático");
                        egui::ComboBox::from_id_salt("awb")
                            .selected_text(awb_label)
                            .width(140.0)
                            .show_ui(ui, |ui| {
                                for (v, l) in AWB_MODES {
                                    ui.selectable_value(&mut self.cfg.awb_mode, v, l);
                                }
                            });
                        if ui.add_enabled(streaming, egui::Button::new("Aplicar controles")).clicked() {
                            self.cfg.save();
                            do_apply = true;
                        }
                    });

                    ui.add_space(4.0);
                    ui.horizontal_wrapped(|ui| {
                        ui.label("Color cámara virtual:");
                        let mode_label = match self.cfg.vcam_color_mode {
                            VirtualCamColorMode::Auto => "Auto (HLSL NV12 / RGB32)",
                            VirtualCamColorMode::ForceRgb32 => "Forzar RGB32 GPU (sin rango YUV)",
                        };
                        egui::ComboBox::from_id_salt("vcam_color")
                            .selected_text(mode_label)
                            .width(235.0)
                            .show_ui(ui, |ui| {
                                if ui
                                    .selectable_value(
                                        &mut self.cfg.vcam_color_mode,
                                        VirtualCamColorMode::Auto,
                                        "Auto (HLSL NV12 / RGB32)",
                                    )
                                    .changed()
                                {
                                    runtime_opts_changed = true;
                                }
                                if ui
                                    .selectable_value(
                                        &mut self.cfg.vcam_color_mode,
                                        VirtualCamColorMode::ForceRgb32,
                                        "Forzar RGB32 GPU (sin rango YUV)",
                                    )
                                    .changed()
                                {
                                    runtime_opts_changed = true;
                                }
                            });
                        if ui
                            .checkbox(&mut self.cfg.auto_launch_android, "Auto-iniciar app Android")
                            .changed()
                        {
                            runtime_opts_changed = true;
                        }
                        if ui
                            .checkbox(&mut self.cfg.spout_enabled, "Salida directa Spout2 (OBS)")
                            .changed()
                        {
                            runtime_opts_changed = true;
                        }
                    });

                    ui.add_space(4.0);
                    ui.horizontal_wrapped(|ui| {
                        ui.colored_label(egui::Color32::from_rgb(147, 197, 253), &status);
                    });
                });

            egui::TopBottomPanel::bottom("telemetry_bar").show(ctx, |ui| {
                ui.horizontal_wrapped(|ui| {
                    if tele.width > 0 {
                        let hw = if tele.hardware_decoder { "HW DXVA" } else { "SW" };
                        ui.label(format!(
                            "{}×{} ({hw}) | Captura: {:.1} FPS | Cámara virtual: {:.1} FPS ({}) | H.264: {:.1} Mbit/s | Entrada: {} | Drops: {} | {}",
                            tele.width,
                            tele.height,
                            tele.capture_fps,
                            tele.published_fps,
                            tele.consumer_format,
                            tele.bitrate_mbps,
                            tele.color_label,
                            tele.dropped_recoveries,
                            spout_status,
                        ));
                    } else {
                        ui.label(format!("Sin video activo | {spout_status}"));
                    }
                });
            });

            egui::CentralPanel::default()
                .frame(egui::Frame::none())
                .show(ctx, |ui| {
                    preview_rect = ui.available_rect_before_wrap();
                    if preview_handle.is_none() {
                        ui.centered_and_justified(|ui| {
                            ui.colored_label(
                                egui::Color32::from_gray(170),
                                "Sin señal — conecta el Galaxy S24 e inicia la captura",
                            );
                        });
                    }
                });
        });

        gw.egui_winit
            .handle_platform_output(gw.window.as_ref(), full_output.platform_output);
        let primitives = gw
            .egui_ctx
            .tessellate(full_output.shapes, full_output.pixels_per_point);
        {
            let _gpu_guard = self.gpu_lock.lock().unwrap();
            gw.renderer.update_textures(&full_output.textures_delta);

            let video_arg = preview_handle
                .as_ref()
                .map(|h| (&h.srv, (h.width, h.height), preview_rect));
            gw.renderer.render(
                &gw.rtv,
                gw.width,
                gw.height,
                full_output.pixels_per_point,
                &primitives,
                video_arg,
            );
            unsafe {
                let _ = gw.swap_chain.Present(0, DXGI_PRESENT(0));
            }
        }

        // Handle UI actions after rendering
        if runtime_opts_changed {
            self.cfg.save();
            if let Some(s) = &self.session {
                s.set_runtime_options(
                    self.cfg.auto_launch_android,
                    self.cfg.spout_enabled,
                    self.cfg.vcam_color_mode,
                );
            }
        }
        if do_refresh {
            self.refresh_devices();
        }
        if do_connect {
            if let Some(dev) = self.devices.get(self.selected_device_idx) {
                self.cfg.serial = dev.serial.clone();
                self.cfg.save();
                if let Some(s) = &mut self.session {
                    s.set_runtime_options(
                        self.cfg.auto_launch_android,
                        self.cfg.spout_enabled,
                        self.cfg.vcam_color_mode,
                    );
                    s.connect(dev.serial.clone());
                }
            }
        }
        if do_disconnect {
            if let Some(s) = &mut self.session {
                s.disconnect();
            }
        }
        if do_start {
            if let Some(cam) = cameras.get(self.selected_camera_idx) {
                self.cfg.camera_id = cam.id.clone();
                self.cfg.save();
                if let Some(s) = &self.session {
                    s.start_stream(&self.cfg);
                }
            }
        }
        if do_stop {
            if let Some(s) = &self.session {
                s.stop_stream();
            }
        }
        if do_apply {
            if let Some(s) = &self.session {
                s.apply_controls(&self.cfg);
            }
        }
        if let Some(cam_id) = switch_cam {
            if let Some(s) = &self.session {
                s.switch_camera(&cam_id);
            }
        }
        if do_register {
            let msg = match register_virtual_camera() {
                Ok(m) | Err(m) => m,
            };
            if let Ok(mut b) = self.bridge.lock() {
                b.status = msg;
            }
        }
        if do_unregister {
            let msg = match unregister_virtual_camera() {
                Ok(m) | Err(m) => m,
            };
            if let Ok(mut b) = self.bridge.lock() {
                b.status = msg;
            }
        }
    }
}

impl ApplicationHandler<UserEvent> for S24App {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.gpu_window.is_some() {
            return;
        }
        let icon = Icon::from_rgba(
            include_bytes!("../assets/icon_64.rgba").to_vec(),
            64,
            64,
        )
        .ok();
        let mut attrs = Window::default_attributes()
            .with_title("S24 Webcam (Rust) — Galaxy S24 por USB")
            .with_inner_size(LogicalSize::new(1180.0, 820.0));
        if let Some(ic) = icon {
            attrs = attrs.with_window_icon(Some(ic));
        }
        let window = Arc::new(event_loop.create_window(attrs).expect("No se pudo crear la ventana"));
        let (device, context) = create_d3d11_device().expect("No se pudo iniciar Direct3D 11");

        let proxy = self.proxy.clone();
        let wake_cb: Arc<dyn Fn() + Send + Sync> = Arc::new(move || {
            let _ = proxy.send_event(UserEvent::WakeUi);
        });
        let session = SessionController::new(
            device.clone(),
            context.clone(),
            self.gpu_lock.clone(),
            self.bridge.clone(),
            self.telemetry.clone(),
            wake_cb,
        );
        session.set_runtime_options(
            self.cfg.auto_launch_android,
            self.cfg.spout_enabled,
            self.cfg.vcam_color_mode,
        );
        self.session = Some(session);

        let gw = GpuWindowState::new(window.clone(), device, context)
            .expect("No se pudo inicializar swapchain/egui D3D11");
        self.gpu_window = Some(gw);
        window.request_redraw();
    }

    fn user_event(&mut self, _event_loop: &ActiveEventLoop, _event: UserEvent) {
        if let Some(gw) = &self.gpu_window {
            gw.window.request_redraw();
        }
    }

    fn window_event(
        &mut self,
        event_loop: &ActiveEventLoop,
        _window_id: WindowId,
        event: WindowEvent,
    ) {
        let Some(gw) = self.gpu_window.as_mut() else {
            return;
        };
        let resp = gw.egui_winit.on_window_event(gw.window.as_ref(), &event);
        if resp.repaint {
            gw.window.request_redraw();
        }

        match event {
            WindowEvent::CloseRequested => {
                if let Some(s) = &mut self.session {
                    s.disconnect();
                }
                event_loop.exit();
            }
            WindowEvent::Resized(size) => {
                let _gpu_guard = self.gpu_lock.lock().unwrap();
                gw.resize(size.width, size.height);
                gw.window.request_redraw();
            }
            WindowEvent::RedrawRequested => {
                self.render_frame();
            }
            _ => {}
        }
    }
}

fn main() {
    tracing_subscriber::fmt::init();
    let event_loop = EventLoop::<UserEvent>::with_user_event()
        .build()
        .expect("No se pudo crear EventLoop");
    event_loop.set_control_flow(ControlFlow::Wait);
    let proxy = event_loop.create_proxy();
    let mut app = S24App::new(proxy);
    let _ = event_loop.run_app(&mut app);
}
