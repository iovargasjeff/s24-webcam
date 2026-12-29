use egui::{ClippedPrimitive, ImageData, TextureId, TexturesDelta};
use std::collections::HashMap;
use std::ptr;
use windows::core::{s, PCSTR};
use windows::Win32::Foundation::RECT;
use windows::Win32::Graphics::Direct3D::Fxc::D3DCompile;
use windows::Win32::Graphics::Direct3D::{ID3DBlob, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST};
use windows::Win32::Graphics::Direct3D11::{
    ID3D11BlendState, ID3D11Buffer, ID3D11Device, ID3D11DeviceContext, ID3D11InputLayout,
    ID3D11PixelShader, ID3D11RasterizerState, ID3D11RenderTargetView, ID3D11SamplerState,
    ID3D11ShaderResourceView, ID3D11Texture2D, ID3D11VertexShader, D3D11_BIND_CONSTANT_BUFFER,
    D3D11_BIND_INDEX_BUFFER, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_VERTEX_BUFFER,
    D3D11_BLEND_DESC, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
    D3D11_BLEND_SRC_ALPHA, D3D11_BOX, D3D11_BUFFER_DESC, D3D11_COLOR_WRITE_ENABLE_ALL,
    D3D11_COMPARISON_NEVER, D3D11_CPU_ACCESS_WRITE, D3D11_CULL_NONE, D3D11_FILL_SOLID,
    D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_INPUT_ELEMENT_DESC, D3D11_INPUT_PER_VERTEX_DATA,
    D3D11_MAPPED_SUBRESOURCE, D3D11_MAP_WRITE_DISCARD, D3D11_RASTERIZER_DESC,
    D3D11_RENDER_TARGET_BLEND_DESC, D3D11_SAMPLER_DESC, D3D11_SUBRESOURCE_DATA,
    D3D11_TEXTURE2D_DESC, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_USAGE_DEFAULT, D3D11_USAGE_DYNAMIC,
    D3D11_VIEWPORT,
};
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_SAMPLE_DESC,
};

const EGUI_HLSL: &str = r#"
cbuffer ScreenSize : register(b0) {
    float2 screenSize;
    float2 _pad;
};

struct VSIn {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
};

struct VSOut {
    float4 pos   : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
};

VSOut vs_main(VSIn i) {
    VSOut o;
    o.pos = float4(
        2.0 * i.pos.x / screenSize.x - 1.0,
        1.0 - 2.0 * i.pos.y / screenSize.y,
        0.0,
        1.0
    );
    o.uv = i.uv;
    o.color = i.color;
    return o;
}

Texture2D    tex  : register(t0);
SamplerState samp : register(s0);

float4 ps_main(VSOut i) : SV_Target {
    return i.color * tex.Sample(samp, i.uv);
}
"#;

const PREVIEW_HLSL: &str = r#"
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vs_main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

Texture2D    tex  : register(t0);
SamplerState samp : register(s0);

float4 ps_main(VSOut i) : SV_Target {
    return float4(tex.Sample(samp, i.uv).rgb, 1.0);
}
"#;

fn compile_ep(src: &str, entry: PCSTR, target: PCSTR) -> Result<ID3DBlob, String> {
    unsafe {
        let mut blob = None;
        let mut err = None;
        if let Err(e) = D3DCompile(
            src.as_ptr() as *const _,
            src.len(),
            PCSTR::null(),
            None,
            None,
            entry,
            target,
            0,
            0,
            &mut blob,
            Some(&mut err),
        ) {
            let detail = err
                .map(|b| {
                    let s = std::slice::from_raw_parts(b.GetBufferPointer() as *const u8, b.GetBufferSize());
                    String::from_utf8_lossy(s).into_owned()
                })
                .unwrap_or_else(|| e.to_string());
            return Err(format!("HLSL compile error: {detail}"));
        }
        blob.ok_or_else(|| "D3DCompile vacío".to_string())
    }
}

struct ManagedTexture {
    tex: ID3D11Texture2D,
    srv: ID3D11ShaderResourceView,
    width: u32,
    height: u32,
}

pub struct EguiD3D11Renderer {
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    egui_vs: ID3D11VertexShader,
    egui_ps: ID3D11PixelShader,
    egui_layout: ID3D11InputLayout,
    preview_vs: ID3D11VertexShader,
    preview_ps: ID3D11PixelShader,
    cbuffer: ID3D11Buffer,
    blend: ID3D11BlendState,
    raster: ID3D11RasterizerState,
    sampler: ID3D11SamplerState,
    vbuf: Option<ID3D11Buffer>,
    vbuf_cap: usize,
    ibuf: Option<ID3D11Buffer>,
    ibuf_cap: usize,
    textures: HashMap<TextureId, ManagedTexture>,
}

impl EguiD3D11Renderer {
    pub fn new(device: ID3D11Device, context: ID3D11DeviceContext) -> Result<Self, String> {
        unsafe {
            let evs_b = compile_ep(EGUI_HLSL, s!("vs_main"), s!("vs_5_0"))?;
            let eps_b = compile_ep(EGUI_HLSL, s!("ps_main"), s!("ps_5_0"))?;
            let pvs_b = compile_ep(PREVIEW_HLSL, s!("vs_main"), s!("vs_5_0"))?;
            let pps_b = compile_ep(PREVIEW_HLSL, s!("ps_main"), s!("ps_5_0"))?;

            let evs_bytes = std::slice::from_raw_parts(evs_b.GetBufferPointer() as *const u8, evs_b.GetBufferSize());
            let mut egui_vs = None;
            device.CreateVertexShader(evs_bytes, None, Some(&mut egui_vs)).map_err(|e| e.to_string())?;
            let mut egui_ps = None;
            device
                .CreatePixelShader(
                    std::slice::from_raw_parts(eps_b.GetBufferPointer() as *const u8, eps_b.GetBufferSize()),
                    None,
                    Some(&mut egui_ps),
                )
                .map_err(|e| e.to_string())?;

            let layout_desc = [
                D3D11_INPUT_ELEMENT_DESC {
                    SemanticName: s!("POSITION"),
                    SemanticIndex: 0,
                    Format: DXGI_FORMAT_R32G32_FLOAT,
                    InputSlot: 0,
                    AlignedByteOffset: 0,
                    InputSlotClass: D3D11_INPUT_PER_VERTEX_DATA,
                    InstanceDataStepRate: 0,
                },
                D3D11_INPUT_ELEMENT_DESC {
                    SemanticName: s!("TEXCOORD"),
                    SemanticIndex: 0,
                    Format: DXGI_FORMAT_R32G32_FLOAT,
                    InputSlot: 0,
                    AlignedByteOffset: 8,
                    InputSlotClass: D3D11_INPUT_PER_VERTEX_DATA,
                    InstanceDataStepRate: 0,
                },
                D3D11_INPUT_ELEMENT_DESC {
                    SemanticName: s!("COLOR"),
                    SemanticIndex: 0,
                    Format: DXGI_FORMAT_R8G8B8A8_UNORM,
                    InputSlot: 0,
                    AlignedByteOffset: 16,
                    InputSlotClass: D3D11_INPUT_PER_VERTEX_DATA,
                    InstanceDataStepRate: 0,
                },
            ];
            let mut egui_layout = None;
            device
                .CreateInputLayout(&layout_desc, evs_bytes, Some(&mut egui_layout))
                .map_err(|e| e.to_string())?;

            let mut preview_vs = None;
            device
                .CreateVertexShader(
                    std::slice::from_raw_parts(pvs_b.GetBufferPointer() as *const u8, pvs_b.GetBufferSize()),
                    None,
                    Some(&mut preview_vs),
                )
                .map_err(|e| e.to_string())?;
            let mut preview_ps = None;
            device
                .CreatePixelShader(
                    std::slice::from_raw_parts(pps_b.GetBufferPointer() as *const u8, pps_b.GetBufferSize()),
                    None,
                    Some(&mut preview_ps),
                )
                .map_err(|e| e.to_string())?;

            let cb_desc = D3D11_BUFFER_DESC {
                ByteWidth: 16,
                Usage: D3D11_USAGE_DYNAMIC,
                BindFlags: D3D11_BIND_CONSTANT_BUFFER.0 as u32,
                CPUAccessFlags: D3D11_CPU_ACCESS_WRITE.0 as u32,
                ..Default::default()
            };
            let mut cbuffer = None;
            device.CreateBuffer(&cb_desc, None, Some(&mut cbuffer)).map_err(|e| e.to_string())?;

            let mut blend_desc = D3D11_BLEND_DESC::default();
            blend_desc.RenderTarget[0] = D3D11_RENDER_TARGET_BLEND_DESC {
                BlendEnable: true.into(),
                SrcBlend: D3D11_BLEND_ONE,
                DestBlend: D3D11_BLEND_INV_SRC_ALPHA,
                BlendOp: D3D11_BLEND_OP_ADD,
                SrcBlendAlpha: D3D11_BLEND_ONE,
                DestBlendAlpha: D3D11_BLEND_INV_SRC_ALPHA,
                BlendOpAlpha: D3D11_BLEND_OP_ADD,
                RenderTargetWriteMask: D3D11_COLOR_WRITE_ENABLE_ALL.0 as u8,
            };
            // Note: egui colors are premultiplied alpha!
            let _ = D3D11_BLEND_SRC_ALPHA;
            let mut blend = None;
            device.CreateBlendState(&blend_desc, Some(&mut blend)).map_err(|e| e.to_string())?;

            let raster_desc = D3D11_RASTERIZER_DESC {
                FillMode: D3D11_FILL_SOLID,
                CullMode: D3D11_CULL_NONE,
                ScissorEnable: true.into(),
                DepthClipEnable: true.into(),
                ..Default::default()
            };
            let mut raster = None;
            device.CreateRasterizerState(&raster_desc, Some(&mut raster)).map_err(|e| e.to_string())?;

            let samp_desc = D3D11_SAMPLER_DESC {
                Filter: D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                AddressU: D3D11_TEXTURE_ADDRESS_CLAMP,
                AddressV: D3D11_TEXTURE_ADDRESS_CLAMP,
                AddressW: D3D11_TEXTURE_ADDRESS_CLAMP,
                ComparisonFunc: D3D11_COMPARISON_NEVER,
                MaxLOD: f32::MAX,
                ..Default::default()
            };
            let mut sampler = None;
            device.CreateSamplerState(&samp_desc, Some(&mut sampler)).map_err(|e| e.to_string())?;

            Ok(Self {
                device,
                context,
                egui_vs: egui_vs.unwrap(),
                egui_ps: egui_ps.unwrap(),
                egui_layout: egui_layout.unwrap(),
                preview_vs: preview_vs.unwrap(),
                preview_ps: preview_ps.unwrap(),
                cbuffer: cbuffer.unwrap(),
                blend: blend.unwrap(),
                raster: raster.unwrap(),
                sampler: sampler.unwrap(),
                vbuf: None,
                vbuf_cap: 0,
                ibuf: None,
                ibuf_cap: 0,
                textures: HashMap::new(),
            })
        }
    }

    pub fn update_textures(&mut self, delta: &TexturesDelta) {
        for (id, image_delta) in &delta.set {
            let pixels: Vec<u8> = match &image_delta.image {
                ImageData::Color(c) => c.pixels.iter().flat_map(|p| p.to_array()).collect(),
                ImageData::Font(f) => f.srgba_pixels(None).flat_map(|p| p.to_array()).collect(),
            };
            let [w, h] = image_delta.image.size();
            let w = w as u32;
            let h = h as u32;
            unsafe {
                if let Some(pos) = image_delta.pos {
                    if let Some(existing) = self.textures.get(id) {
                        let bx = D3D11_BOX {
                            left: pos[0] as u32,
                            top: pos[1] as u32,
                            front: 0,
                            right: pos[0] as u32 + w,
                            bottom: pos[1] as u32 + h,
                            back: 1,
                        };
                        self.context.UpdateSubresource(
                            &existing.tex,
                            0,
                            Some(&bx),
                            pixels.as_ptr() as *const _,
                            w * 4,
                            0,
                        );
                    }
                } else {
                    let desc = D3D11_TEXTURE2D_DESC {
                        Width: w,
                        Height: h,
                        MipLevels: 1,
                        ArraySize: 1,
                        Format: DXGI_FORMAT_R8G8B8A8_UNORM,
                        SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
                        Usage: D3D11_USAGE_DEFAULT,
                        BindFlags: D3D11_BIND_SHADER_RESOURCE.0 as u32,
                        ..Default::default()
                    };
                    let init = D3D11_SUBRESOURCE_DATA {
                        pSysMem: pixels.as_ptr() as *const _,
                        SysMemPitch: w * 4,
                        ..Default::default()
                    };
                    let mut tex = None;
                    if self.device.CreateTexture2D(&desc, Some(&init), Some(&mut tex)).is_ok() {
                        if let Some(tex) = tex {
                            let mut srv = None;
                            if self.device.CreateShaderResourceView(&tex, None, Some(&mut srv)).is_ok() {
                                if let Some(srv) = srv {
                                    self.textures.insert(*id, ManagedTexture { tex, srv, width: w, height: h });
                                }
                            }
                        }
                    }
                }
            }
        }
        for id in &delta.free {
            self.textures.remove(id);
        }
    }

    pub fn render(
        &mut self,
        rtv: &ID3D11RenderTargetView,
        width: u32,
        height: u32,
        pixels_per_point: f32,
        primitives: &[ClippedPrimitive],
        video_preview: Option<(&ID3D11ShaderResourceView, (u32, u32), egui::Rect)>,
    ) {
        unsafe {
            let clear = [0.055f32, 0.067, 0.086, 1.0];
            self.context.ClearRenderTargetView(rtv, &clear);
            self.context.OMSetRenderTargets(Some(&[Some(rtv.clone())]), None);
            self.context.RSSetState(&self.raster);
            self.context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            self.context.PSSetSamplers(0, Some(&[Some(self.sampler.clone())]));

            // 1) Draw native GPU video preview directly into the designated egui viewport rect (0 CPU copy!)
            if let Some((srv, (vw, vh), rect_pts)) = video_preview {
                if vw > 0 && vh > 0 && rect_pts.width() > 4.0 && rect_pts.height() > 4.0 {
                    let rx = rect_pts.min.x * pixels_per_point;
                    let ry = rect_pts.min.y * pixels_per_point;
                    let rw = rect_pts.width() * pixels_per_point;
                    let rh = rect_pts.height() * pixels_per_point;
                    let scale = (rw / vw as f32).min(rh / vh as f32);
                    let dw = vw as f32 * scale;
                    let dh = vh as f32 * scale;
                    let dx = rx + (rw - dw) * 0.5;
                    let dy = ry + (rh - dh) * 0.5;
                    let vp = D3D11_VIEWPORT {
                        TopLeftX: dx,
                        TopLeftY: dy,
                        Width: dw.max(1.0),
                        Height: dh.max(1.0),
                        MaxDepth: 1.0,
                        ..Default::default()
                    };
                    let scissor = RECT {
                        left: rx.max(0.0) as i32,
                        top: ry.max(0.0) as i32,
                        right: (rx + rw).min(width as f32) as i32,
                        bottom: (ry + rh).min(height as f32) as i32,
                    };
                    self.context.OMSetBlendState(None, None, 0xFFFF_FFFF);
                    self.context.RSSetViewports(Some(&[vp]));
                    self.context.RSSetScissorRects(Some(&[scissor]));
                    self.context.IASetInputLayout(None);
                    self.context.VSSetShader(&self.preview_vs, None);
                    self.context.PSSetShader(&self.preview_ps, None);
                    self.context.PSSetShaderResources(0, Some(&[Some(srv.clone())]));
                    self.context.Draw(3, 0);
                    self.context.PSSetShaderResources(0, Some(&[None]));
                }
            }

            // 2) Draw egui primitives on top
            let vp_full = D3D11_VIEWPORT {
                Width: width as f32,
                Height: height as f32,
                MaxDepth: 1.0,
                ..Default::default()
            };
            self.context.RSSetViewports(Some(&[vp_full]));
            self.context.OMSetBlendState(&self.blend, Some(&[0.0; 4]), 0xFFFF_FFFF);
            self.context.IASetInputLayout(&self.egui_layout);
            self.context.VSSetShader(&self.egui_vs, None);
            self.context.PSSetShader(&self.egui_ps, None);

            let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
            if self.context.Map(&self.cbuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, Some(&mut mapped)).is_ok() {
                let screen = [width as f32 / pixels_per_point, height as f32 / pixels_per_point, 0.0f32, 0.0f32];
                ptr::copy_nonoverlapping(screen.as_ptr() as *const u8, mapped.pData as *mut u8, 16);
                self.context.Unmap(&self.cbuffer, 0);
            }
            self.context.VSSetConstantBuffers(0, Some(&[Some(self.cbuffer.clone())]));

            for ClippedPrimitive { clip_rect, primitive } in primitives {
                let egui::epaint::Primitive::Mesh(mesh) = primitive else {
                    continue;
                };
                if mesh.vertices.is_empty() || mesh.indices.is_empty() {
                    continue;
                }
                let Some(srv) = self.textures.get(&mesh.texture_id).map(|t| t.srv.clone()) else {
                    continue;
                };

                let v_bytes = std::mem::size_of_val(mesh.vertices.as_slice());
                let i_bytes = std::mem::size_of_val(mesh.indices.as_slice());
                if self.ensure_buffers(v_bytes, i_bytes).is_err() {
                    continue;
                }

                let vbuf = self.vbuf.as_ref().unwrap();
                let ibuf = self.ibuf.as_ref().unwrap();

                let mut vm = D3D11_MAPPED_SUBRESOURCE::default();
                if self.context.Map(vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, Some(&mut vm)).is_ok() {
                    ptr::copy_nonoverlapping(mesh.vertices.as_ptr() as *const u8, vm.pData as *mut u8, v_bytes);
                    self.context.Unmap(vbuf, 0);
                }
                let mut im = D3D11_MAPPED_SUBRESOURCE::default();
                if self.context.Map(ibuf, 0, D3D11_MAP_WRITE_DISCARD, 0, Some(&mut im)).is_ok() {
                    ptr::copy_nonoverlapping(mesh.indices.as_ptr() as *const u8, im.pData as *mut u8, i_bytes);
                    self.context.Unmap(ibuf, 0);
                }

                let scissor = RECT {
                    left: (clip_rect.min.x * pixels_per_point).round().max(0.0) as i32,
                    top: (clip_rect.min.y * pixels_per_point).round().max(0.0) as i32,
                    right: (clip_rect.max.x * pixels_per_point).round().min(width as f32) as i32,
                    bottom: (clip_rect.max.y * pixels_per_point).round().min(height as f32) as i32,
                };
                if scissor.right <= scissor.left || scissor.bottom <= scissor.top {
                    continue;
                }
                self.context.RSSetScissorRects(Some(&[scissor]));
                let stride = std::mem::size_of::<egui::epaint::Vertex>() as u32;
                let offset = 0u32;
                self.context.IASetVertexBuffers(0, 1, Some(&Some(vbuf.clone())), Some(&stride), Some(&offset));
                self.context.IASetIndexBuffer(ibuf, DXGI_FORMAT_R32_UINT, 0);
                self.context.PSSetShaderResources(0, Some(&[Some(srv)]));
                self.context.DrawIndexed(mesh.indices.len() as u32, 0, 0);
            }
            self.context.PSSetShaderResources(0, Some(&[None]));
        }
    }

    unsafe fn ensure_buffers(&mut self, v_bytes: usize, i_bytes: usize) -> Result<(), String> {
        if self.vbuf.is_none() || self.vbuf_cap < v_bytes {
            let cap = v_bytes.max(64 * 1024).next_power_of_two();
            let desc = D3D11_BUFFER_DESC {
                ByteWidth: cap as u32,
                Usage: D3D11_USAGE_DYNAMIC,
                BindFlags: D3D11_BIND_VERTEX_BUFFER.0 as u32,
                CPUAccessFlags: D3D11_CPU_ACCESS_WRITE.0 as u32,
                ..Default::default()
            };
            let mut buf = None;
            self.device.CreateBuffer(&desc, None, Some(&mut buf)).map_err(|e| e.to_string())?;
            self.vbuf = buf;
            self.vbuf_cap = cap;
        }
        if self.ibuf.is_none() || self.ibuf_cap < i_bytes {
            let cap = i_bytes.max(32 * 1024).next_power_of_two();
            let desc = D3D11_BUFFER_DESC {
                ByteWidth: cap as u32,
                Usage: D3D11_USAGE_DYNAMIC,
                BindFlags: D3D11_BIND_INDEX_BUFFER.0 as u32,
                CPUAccessFlags: D3D11_CPU_ACCESS_WRITE.0 as u32,
                ..Default::default()
            };
            let mut buf = None;
            self.device.CreateBuffer(&desc, None, Some(&mut buf)).map_err(|e| e.to_string())?;
            self.ibuf = buf;
            self.ibuf_cap = cap;
        }
        Ok(())
    }
}
