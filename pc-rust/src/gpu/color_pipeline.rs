use crate::config::VirtualCamColorMode;
use crate::decoder::DecodedFrame;
use crate::output::vcam_shm::{
    SharedFrameWriter, FORMAT_BGRA, FORMAT_NONE, FORMAT_NV12, HEIGHT as VCAM_H, WIDTH as VCAM_W,
};
use std::ptr;
use windows::core::{s, PCSTR};
use windows::Win32::Graphics::Direct3D::Fxc::D3DCompile;
use windows::Win32::Graphics::Direct3D::{
    ID3DBlob, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D11_SRV_DIMENSION_TEXTURE2D,
};
use windows::Win32::Graphics::Direct3D11::{
    ID3D11Buffer, ID3D11Device, ID3D11DeviceContext, ID3D11PixelShader, ID3D11RasterizerState,
    ID3D11RenderTargetView, ID3D11SamplerState, ID3D11ShaderResourceView, ID3D11Texture2D,
    ID3D11VertexShader, D3D11_BIND_CONSTANT_BUFFER, D3D11_BIND_RENDER_TARGET,
    D3D11_BIND_SHADER_RESOURCE, D3D11_BUFFER_DESC, D3D11_COMPARISON_NEVER, D3D11_CPU_ACCESS_READ,
    D3D11_CPU_ACCESS_WRITE, D3D11_CULL_NONE, D3D11_FILL_SOLID,
    D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D11_MAPPED_SUBRESOURCE, D3D11_MAP_READ,
    D3D11_MAP_WRITE_DISCARD, D3D11_RASTERIZER_DESC, D3D11_RESOURCE_MISC_SHARED,
    D3D11_SAMPLER_DESC, D3D11_SHADER_RESOURCE_VIEW_DESC, D3D11_SUBRESOURCE_DATA,
    D3D11_TEXTURE2D_DESC, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_USAGE_DEFAULT, D3D11_USAGE_DYNAMIC,
    D3D11_USAGE_STAGING, D3D11_VIEWPORT,
};
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_NV12, DXGI_FORMAT_R8G8_UNORM,
    DXGI_FORMAT_R8_UNORM, DXGI_SAMPLE_DESC,
};

const RING_LEN: usize = 3;

const FULLSCREEN_VS_HLSL: &str = r#"
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}
"#;

/// Deterministic NV12 -> BGRA Full (0-255) pixel shader with hardware bilinear chroma.
/// Eliminates all ID3D11VideoProcessor driver quirks and hidden contrast enhancement.
const NV12_TO_BGRA_PS_HLSL: &str = r#"
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState      samp  : register(s0);

cbuffer ColorParams : register(b0) {
    float2 uvScale;     // active_width/tex_width, active_height/tex_height
    uint   bt709;       // 1 = BT.709, 0 = BT.601
    uint   fullRange;   // 1 = 0..255, 0 = 16..235
};

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 suv = uv * uvScale;
    float yRaw = texY.Sample(samp, suv);
    float2 cRaw = texUV.Sample(samp, suv);

    float y, cb, cr;
    if (fullRange != 0u) {
        y  = yRaw;
        cb = cRaw.x - 0.5;
        cr = cRaw.y - 0.5;
    } else {
        y  = saturate((yRaw - (16.0 / 255.0)) * (255.0 / 219.0));
        cb = (cRaw.x - (128.0 / 255.0)) * (255.0 / 224.0);
        cr = (cRaw.y - (128.0 / 255.0)) * (255.0 / 224.0);
    }

    float3 rgb;
    if (bt709 != 0u) {
        rgb.r = y + 1.5748 * cr;
        rgb.g = y - 0.187324 * cb - 0.468124 * cr;
        rgb.b = y + 1.8556 * cb;
    } else {
        rgb.r = y + 1.402 * cr;
        rgb.g = y - 0.344136 * cb - 0.714136 * cr;
        rgb.b = y + 1.772 * cb;
    }
    return float4(saturate(rgb), 1.0);
}
"#;

/// Deterministic BGRA Full (0-255) -> NV12 BT.709 Limited (16-235) Y-plane pixel shader.
const BGRA_TO_Y709_PS_HLSL: &str = r#"
Texture2D<float4> texBGRA : register(t0);
SamplerState      samp    : register(s0);

float main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 rgb = texBGRA.Sample(samp, uv).rgb;
    float y = 0.2126 * rgb.r + 0.7152 * rgb.g + 0.0722 * rgb.b;
    return (16.0 + 219.0 * saturate(y)) / 255.0;
}
"#;

/// Deterministic BGRA Full (0-255) -> NV12 BT.709 Limited (16-240) UV-plane pixel shader.
const BGRA_TO_UV709_PS_HLSL: &str = r#"
Texture2D<float4> texBGRA : register(t0);
SamplerState      samp    : register(s0);

float2 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 rgb = texBGRA.Sample(samp, uv).rgb;
    float cb = -0.114572 * rgb.r - 0.385428 * rgb.g + 0.5 * rgb.b;
    float cr =  0.5 * rgb.r - 0.454153 * rgb.g - 0.045847 * rgb.b;
    float u = (128.0 + 224.0 * clamp(cb, -0.5, 0.5)) / 255.0;
    float v = (128.0 + 224.0 * clamp(cr, -0.5, 0.5)) / 255.0;
    return float2(u, v);
}
"#;

#[repr(C)]
#[derive(Clone, Copy)]
struct ColorParamsCBuffer {
    uv_scale_x: f32,
    uv_scale_y: f32,
    bt709: u32,
    full_range: u32,
}

fn compile_shader(source: &str, target: PCSTR) -> Result<ID3DBlob, String> {
    unsafe {
        let mut blob: Option<ID3DBlob> = None;
        let mut err: Option<ID3DBlob> = None;
        let hr = D3DCompile(
            source.as_ptr() as *const _,
            source.len(),
            PCSTR::null(),
            None,
            None,
            s!("main"),
            target,
            0,
            0,
            &mut blob,
            Some(&mut err),
        );
        if let Err(e) = hr {
            let msg = err
                .map(|b| {
                    let slice = std::slice::from_raw_parts(b.GetBufferPointer() as *const u8, b.GetBufferSize());
                    String::from_utf8_lossy(slice).into_owned()
                })
                .unwrap_or_else(|| e.to_string());
            return Err(format!("Error compilando shader HLSL: {msg}"));
        }
        blob.ok_or_else(|| "D3DCompile no devolvió bytecode".to_string())
    }
}

pub struct VideoColorPipeline {
    device: ID3D11Device,
    context: ID3D11DeviceContext,
    vs_fullscreen: ID3D11VertexShader,
    ps_nv12_to_bgra: ID3D11PixelShader,
    ps_bgra_to_y709: ID3D11PixelShader,
    ps_bgra_to_uv709: ID3D11PixelShader,
    sampler: ID3D11SamplerState,
    raster_no_scissor: ID3D11RasterizerState,
    cbuffer: ID3D11Buffer,

    // Owned copy of decoded NV12 (breaks dependency on MFT's DXGI surface pool immediately!)
    nv12_copy: Option<ID3D11Texture2D>,
    nv12_y_srv: Option<ID3D11ShaderResourceView>,
    nv12_uv_srv: Option<ID3D11ShaderResourceView>,
    nv12_tex_w: u32,
    nv12_tex_h: u32,

    // Full-resolution BGRA output (shared texture for Preview + Spout2)
    pub preview_bgra: Option<ID3D11Texture2D>,
    pub preview_srv: Option<ID3D11ShaderResourceView>,
    preview_rtv: Option<ID3D11RenderTargetView>,
    preview_w: u32,
    preview_h: u32,

    // 1080p Virtual Camera targets (BGRA + NV12 Y/UV)
    vcam_bgra: ID3D11Texture2D,
    vcam_bgra_rtv: ID3D11RenderTargetView,
    vcam_bgra_srv: ID3D11ShaderResourceView,
    vcam_y: ID3D11Texture2D,
    vcam_y_rtv: ID3D11RenderTargetView,
    vcam_uv: ID3D11Texture2D,
    vcam_uv_rtv: ID3D11RenderTargetView,

    // 3-stage async staging ring buffers (eliminates Map() stalls!)
    staging_bgra: [ID3D11Texture2D; RING_LEN],
    staging_y: [ID3D11Texture2D; RING_LEN],
    staging_uv: [ID3D11Texture2D; RING_LEN],
    ring_seq: [u64; RING_LEN],
    ring_fmt: [u32; RING_LEN],
    ring_cursor: usize,
    ring_primed: usize,
}

unsafe fn create_tex2d(
    device: &ID3D11Device,
    w: u32,
    h: u32,
    fmt: DXGI_FORMAT,
    bind: u32,
    usage: windows::Win32::Graphics::Direct3D11::D3D11_USAGE,
    cpu: u32,
    misc: u32,
) -> Result<ID3D11Texture2D, String> {
    let desc = D3D11_TEXTURE2D_DESC {
        Width: w,
        Height: h,
        MipLevels: 1,
        ArraySize: 1,
        Format: fmt,
        SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
        Usage: usage,
        BindFlags: bind,
        CPUAccessFlags: cpu,
        MiscFlags: misc,
    };
    let mut out = None;
    device
        .CreateTexture2D(&desc, None, Some(&mut out))
        .map_err(|e| format!("CreateTexture2D({w}x{h}): {e}"))?;
    out.ok_or_else(|| "CreateTexture2D devolvió None".to_string())
}

impl VideoColorPipeline {
    pub fn new(device: ID3D11Device, context: ID3D11DeviceContext) -> Result<Self, String> {
        unsafe {
            let vs_blob = compile_shader(FULLSCREEN_VS_HLSL, s!("vs_5_0"))?;
            let ps_bgra_blob = compile_shader(NV12_TO_BGRA_PS_HLSL, s!("ps_5_0"))?;
            let ps_y_blob = compile_shader(BGRA_TO_Y709_PS_HLSL, s!("ps_5_0"))?;
            let ps_uv_blob = compile_shader(BGRA_TO_UV709_PS_HLSL, s!("ps_5_0"))?;

            let mut vs_fullscreen = None;
            device
                .CreateVertexShader(
                    std::slice::from_raw_parts(vs_blob.GetBufferPointer() as *const u8, vs_blob.GetBufferSize()),
                    None,
                    Some(&mut vs_fullscreen),
                )
                .map_err(|e| e.to_string())?;
            let mut ps_nv12_to_bgra = None;
            device
                .CreatePixelShader(
                    std::slice::from_raw_parts(ps_bgra_blob.GetBufferPointer() as *const u8, ps_bgra_blob.GetBufferSize()),
                    None,
                    Some(&mut ps_nv12_to_bgra),
                )
                .map_err(|e| e.to_string())?;
            let mut ps_bgra_to_y709 = None;
            device
                .CreatePixelShader(
                    std::slice::from_raw_parts(ps_y_blob.GetBufferPointer() as *const u8, ps_y_blob.GetBufferSize()),
                    None,
                    Some(&mut ps_bgra_to_y709),
                )
                .map_err(|e| e.to_string())?;
            let mut ps_bgra_to_uv709 = None;
            device
                .CreatePixelShader(
                    std::slice::from_raw_parts(ps_uv_blob.GetBufferPointer() as *const u8, ps_uv_blob.GetBufferSize()),
                    None,
                    Some(&mut ps_bgra_to_uv709),
                )
                .map_err(|e| e.to_string())?;

            let samp_desc = D3D11_SAMPLER_DESC {
                Filter: D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
                AddressU: D3D11_TEXTURE_ADDRESS_CLAMP,
                AddressV: D3D11_TEXTURE_ADDRESS_CLAMP,
                AddressW: D3D11_TEXTURE_ADDRESS_CLAMP,
                ComparisonFunc: D3D11_COMPARISON_NEVER,
                MaxLOD: f32::MAX,
                ..Default::default()
            };
            let mut sampler = None;
            device
                .CreateSamplerState(&samp_desc, Some(&mut sampler))
                .map_err(|e| e.to_string())?;

            let raster_desc = D3D11_RASTERIZER_DESC {
                FillMode: D3D11_FILL_SOLID,
                CullMode: D3D11_CULL_NONE,
                ScissorEnable: false.into(),
                DepthClipEnable: true.into(),
                ..Default::default()
            };
            let mut raster_no_scissor = None;
            device
                .CreateRasterizerState(&raster_desc, Some(&mut raster_no_scissor))
                .map_err(|e| e.to_string())?;

            let cb_desc = D3D11_BUFFER_DESC {
                ByteWidth: std::mem::size_of::<ColorParamsCBuffer>() as u32,
                Usage: D3D11_USAGE_DYNAMIC,
                BindFlags: D3D11_BIND_CONSTANT_BUFFER.0 as u32,
                CPUAccessFlags: D3D11_CPU_ACCESS_WRITE.0 as u32,
                ..Default::default()
            };
            let init_cb = ColorParamsCBuffer {
                uv_scale_x: 1.0,
                uv_scale_y: 1.0,
                bt709: 1,
                full_range: 0,
            };
            let sub = D3D11_SUBRESOURCE_DATA {
                pSysMem: &init_cb as *const _ as *const _,
                ..Default::default()
            };
            let mut cbuffer = None;
            device
                .CreateBuffer(&cb_desc, Some(&sub), Some(&mut cbuffer))
                .map_err(|e| e.to_string())?;

            let rt_srv = (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32;
            let vcam_bgra = create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_B8G8R8A8_UNORM, rt_srv, D3D11_USAGE_DEFAULT, 0, 0)?;
            let mut vcam_bgra_rtv = None;
            device.CreateRenderTargetView(&vcam_bgra, None, Some(&mut vcam_bgra_rtv)).map_err(|e| e.to_string())?;
            let mut vcam_bgra_srv = None;
            device.CreateShaderResourceView(&vcam_bgra, None, Some(&mut vcam_bgra_srv)).map_err(|e| e.to_string())?;

            let vcam_y = create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_R8_UNORM, D3D11_BIND_RENDER_TARGET.0 as u32, D3D11_USAGE_DEFAULT, 0, 0)?;
            let mut vcam_y_rtv = None;
            device.CreateRenderTargetView(&vcam_y, None, Some(&mut vcam_y_rtv)).map_err(|e| e.to_string())?;

            let vcam_uv = create_tex2d(&device, VCAM_W / 2, VCAM_H / 2, DXGI_FORMAT_R8G8_UNORM, D3D11_BIND_RENDER_TARGET.0 as u32, D3D11_USAGE_DEFAULT, 0, 0)?;
            let mut vcam_uv_rtv = None;
            device.CreateRenderTargetView(&vcam_uv, None, Some(&mut vcam_uv_rtv)).map_err(|e| e.to_string())?;

            let staging_bgra = [
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_B8G8R8A8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_B8G8R8A8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_B8G8R8A8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
            ];
            let staging_y = [
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_R8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_R8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W, VCAM_H, DXGI_FORMAT_R8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
            ];
            let staging_uv = [
                create_tex2d(&device, VCAM_W / 2, VCAM_H / 2, DXGI_FORMAT_R8G8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W / 2, VCAM_H / 2, DXGI_FORMAT_R8G8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
                create_tex2d(&device, VCAM_W / 2, VCAM_H / 2, DXGI_FORMAT_R8G8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ.0 as u32, 0)?,
            ];

            Ok(Self {
                device,
                context,
                vs_fullscreen: vs_fullscreen.unwrap(),
                ps_nv12_to_bgra: ps_nv12_to_bgra.unwrap(),
                ps_bgra_to_y709: ps_bgra_to_y709.unwrap(),
                ps_bgra_to_uv709: ps_bgra_to_uv709.unwrap(),
                sampler: sampler.unwrap(),
                raster_no_scissor: raster_no_scissor.unwrap(),
                cbuffer: cbuffer.unwrap(),
                nv12_copy: None,
                nv12_y_srv: None,
                nv12_uv_srv: None,
                nv12_tex_w: 0,
                nv12_tex_h: 0,
                preview_bgra: None,
                preview_srv: None,
                preview_rtv: None,
                preview_w: 0,
                preview_h: 0,
                vcam_bgra,
                vcam_bgra_rtv: vcam_bgra_rtv.unwrap(),
                vcam_bgra_srv: vcam_bgra_srv.unwrap(),
                vcam_y,
                vcam_y_rtv: vcam_y_rtv.unwrap(),
                vcam_uv,
                vcam_uv_rtv: vcam_uv_rtv.unwrap(),
                staging_bgra,
                staging_y,
                staging_uv,
                ring_seq: [0; RING_LEN],
                ring_fmt: [FORMAT_NONE; RING_LEN],
                ring_cursor: 0,
                ring_primed: 0,
            })
        }
    }

    pub fn preview_size(&self) -> (u32, u32) {
        (self.preview_w, self.preview_h)
    }

    unsafe fn ensure_nv12_copy(&mut self, tex_w: u32, tex_h: u32) -> Result<(), String> {
        if self.nv12_copy.is_some() && self.nv12_tex_w == tex_w && self.nv12_tex_h == tex_h {
            return Ok(());
        }
        let tex = create_tex2d(
            &self.device,
            tex_w,
            tex_h,
            DXGI_FORMAT_NV12,
            D3D11_BIND_SHADER_RESOURCE.0 as u32,
            D3D11_USAGE_DEFAULT,
            0,
            0,
        )?;
        let mut y_desc = D3D11_SHADER_RESOURCE_VIEW_DESC {
            Format: DXGI_FORMAT_R8_UNORM,
            ViewDimension: D3D11_SRV_DIMENSION_TEXTURE2D,
            ..Default::default()
        };
        y_desc.Anonymous.Texture2D.MipLevels = 1;
        let mut y_srv = None;
        self.device
            .CreateShaderResourceView(&tex, Some(&y_desc), Some(&mut y_srv))
            .map_err(|e| format!("CreateSRV NV12 Y: {e}"))?;

        let mut uv_desc = D3D11_SHADER_RESOURCE_VIEW_DESC {
            Format: DXGI_FORMAT_R8G8_UNORM,
            ViewDimension: D3D11_SRV_DIMENSION_TEXTURE2D,
            ..Default::default()
        };
        uv_desc.Anonymous.Texture2D.MipLevels = 1;
        let mut uv_srv = None;
        self.device
            .CreateShaderResourceView(&tex, Some(&uv_desc), Some(&mut uv_srv))
            .map_err(|e| format!("CreateSRV NV12 UV: {e}"))?;

        self.nv12_copy = Some(tex);
        self.nv12_y_srv = y_srv;
        self.nv12_uv_srv = uv_srv;
        self.nv12_tex_w = tex_w;
        self.nv12_tex_h = tex_h;
        Ok(())
    }

    unsafe fn ensure_preview_target(&mut self, width: u32, height: u32) -> Result<(), String> {
        if self.preview_bgra.is_some() && self.preview_w == width && self.preview_h == height {
            return Ok(());
        }
        let bind = (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE).0 as u32;
        let tex = create_tex2d(
            &self.device,
            width,
            height,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            bind,
            D3D11_USAGE_DEFAULT,
            0,
            D3D11_RESOURCE_MISC_SHARED.0 as u32,
        )?;
        let mut rtv = None;
        self.device.CreateRenderTargetView(&tex, None, Some(&mut rtv)).map_err(|e| e.to_string())?;
        let mut srv = None;
        self.device.CreateShaderResourceView(&tex, None, Some(&mut srv)).map_err(|e| e.to_string())?;
        self.preview_bgra = Some(tex);
        self.preview_rtv = rtv;
        self.preview_srv = srv;
        self.preview_w = width;
        self.preview_h = height;
        Ok(())
    }

    /// Processes a decoded frame through the deterministic HLSL shader:
    /// 1) Produces full-resolution BGRA texture for Preview & Spout2.
    /// 2) If a Virtual Camera consumer is active, asynchronously stages 1080p BGRA or NV12 BT.709
    ///    using the 3-texture ring buffer and publishes the completed N-2 frame with zero stalls.
    pub fn process_frame(
        &mut self,
        frame: &DecodedFrame,
        sequence: u64,
        color_mode: VirtualCamColorMode,
        writer: &mut SharedFrameWriter,
    ) -> Result<bool, String> {
        unsafe {
            let (width, height, color) = match frame {
                DecodedFrame::GpuNv12 {
                    texture,
                    subresource,
                    width,
                    height,
                    color,
                } => {
                    let mut desc = D3D11_TEXTURE2D_DESC::default();
                    texture.GetDesc(&mut desc);
                    self.ensure_nv12_copy(desc.Width, desc.Height)?;
                    self.context.CopySubresourceRegion(
                        self.nv12_copy.as_ref().unwrap(),
                        0,
                        0,
                        0,
                        0,
                        texture,
                        *subresource,
                        None,
                    );
                    (*width, *height, *color)
                }
                DecodedFrame::CpuNv12 {
                    bytes,
                    width,
                    height,
                    color,
                } => {
                    self.ensure_nv12_copy(*width, *height)?;
                    self.context.UpdateSubresource(
                        self.nv12_copy.as_ref().unwrap(),
                        0,
                        None,
                        bytes.as_ptr() as *const _,
                        *width,
                        0,
                    );
                    (*width, *height, *color)
                }
            };

            self.ensure_preview_target(width, height)?;

            // Update constant buffer with exact color matrix, range, and crop UV scale.
            let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
            self.context
                .Map(&self.cbuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, Some(&mut mapped))
                .map_err(|e| e.to_string())?;
            let cb = ColorParamsCBuffer {
                uv_scale_x: (width as f32) / (self.nv12_tex_w.max(1) as f32),
                uv_scale_y: (height as f32) / (self.nv12_tex_h.max(1) as f32),
                bt709: u32::from(color.bt709),
                full_range: u32::from(color.full_range),
            };
            ptr::copy_nonoverlapping(&cb as *const _ as *const u8, mapped.pData as *mut u8, std::mem::size_of::<ColorParamsCBuffer>());
            self.context.Unmap(&self.cbuffer, 0);

            // Common fullscreen triangle pipeline state: ALWAYS reset raster/blend/scissor so egui state never leaks!
            self.context.RSSetState(&self.raster_no_scissor);
            self.context.OMSetBlendState(None, None, 0xFFFF_FFFF);
            self.context.OMSetDepthStencilState(None, 0);
            self.context.IASetInputLayout(None);
            self.context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            self.context.VSSetShader(&self.vs_fullscreen, None);
            self.context.PSSetSamplers(0, Some(&[Some(self.sampler.clone())]));
            self.context.PSSetConstantBuffers(0, Some(&[Some(self.cbuffer.clone())]));

            // Pass 1: NV12 -> Full-res BGRA (Preview + Spout2)
            let vp_full = D3D11_VIEWPORT {
                Width: width as f32,
                Height: height as f32,
                MaxDepth: 1.0,
                ..Default::default()
            };
            self.context.RSSetViewports(Some(&[vp_full]));
            self.context.OMSetRenderTargets(Some(&[self.preview_rtv.clone()]), None);
            self.context.PSSetShader(&self.ps_nv12_to_bgra, None);
            self.context.PSSetShaderResources(
                0,
                Some(&[self.nv12_y_srv.clone(), self.nv12_uv_srv.clone()]),
            );
            self.context.Draw(3, 0);

            // Unbind SRVs and RTVs cleanly before handing back GPU lock to UI thread.
            self.context.PSSetShaderResources(0, Some(&[None, None]));
            self.context.OMSetRenderTargets(None, None);

            // Pass 2: Virtual Camera 1080p output (ONLY if a consumer is actively reading!)
            if !writer.has_active_consumer() {
                self.ring_primed = 0;
                return Ok(false);
            }

            let target_fmt = match color_mode {
                VirtualCamColorMode::ForceRgb32 => FORMAT_BGRA,
                VirtualCamColorMode::Auto => match writer.consumer_requested_format() {
                    FORMAT_BGRA => FORMAT_BGRA,
                    _ => FORMAT_NV12,
                },
            };

            // Render 1080p BGRA (direct copy if already 1080p, or bilinear downscale if 4K).
            if width == VCAM_W && height == VCAM_H {
                self.context.CopyResource(&self.vcam_bgra, self.preview_bgra.as_ref().unwrap());
            } else {
                let vp_1080 = D3D11_VIEWPORT {
                    Width: VCAM_W as f32,
                    Height: VCAM_H as f32,
                    MaxDepth: 1.0,
                    ..Default::default()
                };
                self.context.RSSetViewports(Some(&[vp_1080]));
                self.context.OMSetRenderTargets(Some(&[Some(self.vcam_bgra_rtv.clone())]), None);
                self.context.PSSetShader(&self.ps_nv12_to_bgra, None);
                self.context.PSSetShaderResources(
                    0,
                    Some(&[self.nv12_y_srv.clone(), self.nv12_uv_srv.clone()]),
                );
                self.context.Draw(3, 0);
                self.context.PSSetShaderResources(0, Some(&[None, None]));
            }

            let write_idx = self.ring_cursor % RING_LEN;
            if target_fmt == FORMAT_BGRA {
                self.context.CopyResource(&self.staging_bgra[write_idx], &self.vcam_bgra);
            } else {
                // Render deterministic BT.709 Limited Y & UV planes from crisp 1080p BGRA.
                let vp_y = D3D11_VIEWPORT {
                    Width: VCAM_W as f32,
                    Height: VCAM_H as f32,
                    MaxDepth: 1.0,
                    ..Default::default()
                };
                self.context.RSSetViewports(Some(&[vp_y]));
                self.context.OMSetRenderTargets(Some(&[Some(self.vcam_y_rtv.clone())]), None);
                self.context.PSSetShader(&self.ps_bgra_to_y709, None);
                self.context.PSSetShaderResources(0, Some(&[Some(self.vcam_bgra_srv.clone())]));
                self.context.Draw(3, 0);

                let vp_uv = D3D11_VIEWPORT {
                    Width: (VCAM_W / 2) as f32,
                    Height: (VCAM_H / 2) as f32,
                    MaxDepth: 1.0,
                    ..Default::default()
                };
                self.context.RSSetViewports(Some(&[vp_uv]));
                self.context.OMSetRenderTargets(Some(&[Some(self.vcam_uv_rtv.clone())]), None);
                self.context.PSSetShader(&self.ps_bgra_to_uv709, None);
                self.context.Draw(3, 0);

                self.context.PSSetShaderResources(0, Some(&[None]));
                self.context.OMSetRenderTargets(None, None);
                self.context.CopyResource(&self.staging_y[write_idx], &self.vcam_y);
                self.context.CopyResource(&self.staging_uv[write_idx], &self.vcam_uv);
            }

            self.ring_seq[write_idx] = sequence;
            self.ring_fmt[write_idx] = target_fmt;
            self.ring_cursor = (self.ring_cursor + 1) % RING_LEN;
            self.ring_primed = (self.ring_primed + 1).min(RING_LEN);

            // Readback the oldest slot (2 frames ago -> DMA already finished, zero stall!).
            if self.ring_primed < RING_LEN {
                return Ok(false);
            }
            let read_idx = self.ring_cursor % RING_LEN;
            let read_seq = self.ring_seq[read_idx];
            let read_fmt = self.ring_fmt[read_idx];
            if read_fmt == FORMAT_BGRA {
                let mut m = D3D11_MAPPED_SUBRESOURCE::default();
                if self.context.Map(&self.staging_bgra[read_idx], 0, D3D11_MAP_READ, 0, Some(&mut m)).is_ok() {
                    let ok = writer.write_bgra(m.pData as *const u8, m.RowPitch as usize, read_seq);
                    self.context.Unmap(&self.staging_bgra[read_idx], 0);
                    return Ok(ok);
                }
            } else if read_fmt == FORMAT_NV12 {
                let mut my = D3D11_MAPPED_SUBRESOURCE::default();
                let mut muv = D3D11_MAPPED_SUBRESOURCE::default();
                if self.context.Map(&self.staging_y[read_idx], 0, D3D11_MAP_READ, 0, Some(&mut my)).is_ok() {
                    let ok = if self.context.Map(&self.staging_uv[read_idx], 0, D3D11_MAP_READ, 0, Some(&mut muv)).is_ok() {
                        // Note: staging_uv has RowPitch in bytes (width/2 * 2 bytes = width bytes), matching NV12 UV stride!
                        let wrote = if my.RowPitch == muv.RowPitch {
                            writer.write_nv12_planes(
                                my.pData as *const u8,
                                muv.pData as *const u8,
                                my.RowPitch as usize,
                                read_seq,
                            )
                        } else {
                            // Pack tightly if driver padded Y and UV pitches differently.
                            let w = VCAM_W as usize;
                            let h = VCAM_H as usize;
                            let mut packed = vec![0u8; w * h * 3 / 2];
                            for r in 0..h {
                                ptr::copy_nonoverlapping(
                                    (my.pData as *const u8).add(r * my.RowPitch as usize),
                                    packed.as_mut_ptr().add(r * w),
                                    w,
                                );
                            }
                            let uv_dst = packed.as_mut_ptr().add(w * h);
                            for r in 0..(h / 2) {
                                ptr::copy_nonoverlapping(
                                    (muv.pData as *const u8).add(r * muv.RowPitch as usize),
                                    uv_dst.add(r * w),
                                    w,
                                );
                            }
                            writer.write_nv12_planes(packed.as_ptr(), uv_dst, w, read_seq)
                        };
                        self.context.Unmap(&self.staging_uv[read_idx], 0);
                        wrote
                    } else {
                        false
                    };
                    self.context.Unmap(&self.staging_y[read_idx], 0);
                    return Ok(ok);
                }
            }

            Ok(false)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::decoder::VideoColor;
    use crate::gpu::create_d3d11_device;
    use windows::Win32::Foundation::RECT;
    use windows::Win32::Graphics::Direct3D11::{
        D3D11_CULL_NONE, D3D11_FILL_SOLID, D3D11_RASTERIZER_DESC,
    };

    #[test]
    fn hlsl_pipeline_ignores_leaked_scissor_and_preserves_bt601_full_color() {
        let (device, context) = create_d3d11_device().expect("D3D11 hardware device required");
        let mut pipe = VideoColorPipeline::new(device.clone(), context.clone())
            .expect("VideoColorPipeline init failed");

        // Deliberately simulate egui leaving ScissorEnable=TRUE with a small top-left scissor rect!
        unsafe {
            let evil_raster_desc = D3D11_RASTERIZER_DESC {
                FillMode: D3D11_FILL_SOLID,
                CullMode: D3D11_CULL_NONE,
                ScissorEnable: true.into(),
                DepthClipEnable: true.into(),
                ..Default::default()
            };
            let mut evil_raster = None;
            device
                .CreateRasterizerState(&evil_raster_desc, Some(&mut evil_raster))
                .unwrap();
            context.RSSetState(evil_raster.as_ref().unwrap());
            let tiny_scissor = RECT {
                left: 0,
                top: 0,
                right: 400,
                bottom: 300,
            };
            context.RSSetScissorRects(Some(&[tiny_scissor]));
        }

        // Build a 1920x1080 BT.601 Full NV12 frame: mid-gray/warm patch (Y=180, U=100, V=160).
        let w = 1920u32;
        let h = 1080u32;
        let y_len = (w * h) as usize;
        let mut nv12 = vec![0u8; y_len * 3 / 2];
        nv12[..y_len].fill(180);
        for chunk in nv12[y_len..].chunks_exact_mut(2) {
            chunk[0] = 100; // Cb
            chunk[1] = 160; // Cr
        }

        let frame = DecodedFrame::CpuNv12 {
            bytes: nv12,
            width: w,
            height: h,
            color: VideoColor {
                bt709: false,
                full_range: true,
            },
        };
        let mut writer = SharedFrameWriter::new_for_current_user();
        let live_obs_detected = writer.open_existing();
        println!("live_obs_shm_detected={live_obs_detected}");

        // Don't overwrite live OBS frames from unit test: use a detached writer for pixel verification.
        writer.close();
        let mut dummy_writer = SharedFrameWriter::new_for_current_user();
        // Run Pass 1 directly (preview_bgra)
        let _ = pipe
            .process_frame(&frame, 1, VirtualCamColorMode::Auto, &mut dummy_writer)
            .expect("process_frame failed");

        // Read back preview_bgra at BOTH top-left (100,100) AND bottom-right (1700,950)!
        unsafe {
            let staging = create_tex2d(
                &device,
                w,
                h,
                DXGI_FORMAT_B8G8R8A8_UNORM,
                0,
                D3D11_USAGE_STAGING,
                D3D11_CPU_ACCESS_READ.0 as u32,
                0,
            )
            .unwrap();
            context.CopyResource(&staging, pipe.preview_bgra.as_ref().unwrap());
            let mut m = D3D11_MAPPED_SUBRESOURCE::default();
            context
                .Map(&staging, 0, D3D11_MAP_READ, 0, Some(&mut m))
                .unwrap();
            let base = m.pData as *const u8;
            let pitch = m.RowPitch as usize;
            let read_px = |x: usize, y: usize| -> [u8; 4] {
                let p = base.add(y * pitch + x * 4);
                [*p, *p.add(1), *p.add(2), *p.add(3)]
            };
            let tl = read_px(100, 100);
            let br = read_px(1700, 950);
            context.Unmap(&staging, 0);

            println!("preview BGRA top-left={tl:?} bottom-right={br:?}");
            // Expected BT.601 Full (Y=180, Cb=100, Cr=160):
            // y=0.7059, cb=-0.1078, cr=+0.1275 => R=0.885(226), G=0.652(166), B=0.515(131)
            assert_eq!(tl, br, "Bottom-right pixel must match top-left (no scissor clip!)");
            assert!((br[2] as i32 - 226).abs() <= 3, "R mismatch: {}", br[2]);
            assert!((br[1] as i32 - 166).abs() <= 3, "G mismatch: {}", br[1]);
            assert!((br[0] as i32 - 131).abs() <= 3, "B mismatch: {}", br[0]);
        }
    }
}
