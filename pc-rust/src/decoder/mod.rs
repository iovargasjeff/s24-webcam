use std::ptr;
use windows::core::{Interface, GUID};
use windows::Win32::Graphics::Direct3D11::{ID3D11Device, ID3D11Texture2D};
use windows::Win32::Media::MediaFoundation::{
    IMF2DBuffer2, IMFDXGIBuffer, IMFDXGIDeviceManager, IMFMediaBuffer,
    IMFMediaType, IMFSample, IMFTransform, MFCreate2DMediaBuffer, MFCreateDXGIDeviceManager,
    MFCreateMediaType, MFCreateMemoryBuffer, MFCreateSample, MFTEnumEx, MFMediaType_Video,
    MFNominalRange_0_255, MFNominalRange_16_235, MFVideoFormat_H264, MFVideoFormat_NV12,
    MFVideoInterlace_Progressive, MFVideoTransferMatrix_BT601, MFVideoTransferMatrix_BT709,
    MF2DBuffer_LockFlags_Read, MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_LOCALMFT,
    MFT_ENUM_FLAG_SORTANDFILTER, MFT_ENUM_FLAG_SYNCMFT, MFT_MESSAGE_COMMAND_FLUSH,
    MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, MFT_MESSAGE_NOTIFY_START_OF_STREAM,
    MFT_MESSAGE_SET_D3D_MANAGER, MFT_OUTPUT_DATA_BUFFER, MFT_OUTPUT_STREAM_PROVIDES_SAMPLES,
    MFT_REGISTER_TYPE_INFO, MF_E_TRANSFORM_NEED_MORE_INPUT, MF_E_TRANSFORM_STREAM_CHANGE,
    MF_LOW_LATENCY, MF_MT_AVG_BITRATE, MF_MT_DEFAULT_STRIDE, MF_MT_FRAME_RATE, MF_MT_FRAME_SIZE,
    MF_MT_INTERLACE_MODE, MF_MT_MAJOR_TYPE, MF_MT_MINIMUM_DISPLAY_APERTURE,
    MF_MT_MPEG_SEQUENCE_HEADER, MF_MT_PIXEL_ASPECT_RATIO, MF_MT_SUBTYPE,
    MF_MT_VIDEO_NOMINAL_RANGE, MF_MT_YUV_MATRIX, MF_SA_D3D11_AWARE,
    MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT, MFVideoArea,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VideoColor {
    pub bt709: bool,
    pub full_range: bool,
}

impl Default for VideoColor {
    fn default() -> Self {
        Self {
            bt709: true,
            full_range: false,
        }
    }
}

impl VideoColor {
    pub fn label(&self) -> &'static str {
        match (self.bt709, self.full_range) {
            (true, true) => "BT.709 Full (0-255)",
            (true, false) => "BT.709 Limited (16-235)",
            (false, true) => "BT.601 Full (0-255)",
            (false, false) => "BT.601 Limited (16-235)",
        }
    }
}

pub enum DecodedFrame {
    GpuNv12 {
        texture: ID3D11Texture2D,
        subresource: u32,
        width: u32,
        height: u32,
        color: VideoColor,
    },
    CpuNv12 {
        bytes: Vec<u8>,
        width: u32,
        height: u32,
        color: VideoColor,
    },
}

fn pack_u64(hi: u32, lo: u32) -> u64 {
    ((hi as u64) << 32) | (lo as u64)
}

fn unpack_u64(val: u64) -> (u32, u32) {
    ((val >> 32) as u32, (val & 0xFFFF_FFFF) as u32)
}

unsafe fn set_attr_size(mt: &IMFMediaType, key: &GUID, w: u32, h: u32) -> windows::core::Result<()> {
    mt.SetUINT64(key, pack_u64(w, h))
}

unsafe fn get_attr_size(mt: &IMFMediaType, key: &GUID) -> windows::core::Result<(u32, u32)> {
    Ok(unpack_u64(mt.GetUINT64(key)?))
}

unsafe fn read_color(mt: &IMFMediaType) -> VideoColor {
    let range = mt
        .GetUINT32(&MF_MT_VIDEO_NOMINAL_RANGE)
        .unwrap_or(MFNominalRange_16_235.0 as u32);
    let matrix = mt
        .GetUINT32(&MF_MT_YUV_MATRIX)
        .unwrap_or(MFVideoTransferMatrix_BT709.0 as u32);
    VideoColor {
        bt709: matrix != MFVideoTransferMatrix_BT601.0 as u32,
        full_range: range == MFNominalRange_0_255.0 as u32,
    }
}

pub struct H264Decoder {
    transform: Option<IMFTransform>,
    device_manager: Option<IMFDXGIDeviceManager>,
    width: u32,
    height: u32,
    fps: u32,
    color: VideoColor,
    color_known: bool,
    hardware_active: bool,
    pending_config: Vec<u8>,
}

impl H264Decoder {
    pub fn new() -> Self {
        Self {
            transform: None,
            device_manager: None,
            width: 0,
            height: 0,
            fps: 30,
            color: VideoColor::default(),
            color_known: false,
            hardware_active: false,
            pending_config: Vec::new(),
        }
    }

    pub fn is_hardware(&self) -> bool {
        self.hardware_active
    }

    pub fn reset(&mut self) {
        if let Some(t) = self.transform.take() {
            unsafe {
                let _ = t.ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            }
        }
        self.device_manager = None;
        self.width = 0;
        self.height = 0;
        self.fps = 30;
        self.color = VideoColor::default();
        self.color_known = false;
        self.hardware_active = false;
        self.pending_config.clear();
    }

    pub fn flush(&mut self, config: &[u8]) {
        if let Some(t) = &self.transform {
            unsafe {
                let _ = t.ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
                let _ = t.ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
            }
        }
        self.pending_config.clear();
        self.pending_config.extend_from_slice(config);
    }

    pub fn configure(
        &mut self,
        d3d_device: Option<&ID3D11Device>,
        config: &[u8],
        width: u32,
        height: u32,
        fps: u32,
    ) -> Result<(), String> {
        self.reset();
        if config.is_empty() || width == 0 || height == 0 || fps == 0 {
            return Err("El paquete de configuración H.264 está vacío o es inválido.".to_string());
        }

        unsafe {
            let input_type = MFCreateMediaType().map_err(|e| format!("MFCreateMediaType input: {e}"))?;
            input_type.SetGUID(&MF_MT_MAJOR_TYPE, &MFMediaType_Video).map_err(|e| e.to_string())?;
            input_type.SetGUID(&MF_MT_SUBTYPE, &MFVideoFormat_H264).map_err(|e| e.to_string())?;
            input_type.SetUINT32(&MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive.0 as u32).map_err(|e| e.to_string())?;
            input_type.SetUINT32(&MF_MT_AVG_BITRATE, 20_000_000).map_err(|e| e.to_string())?;
            set_attr_size(&input_type, &MF_MT_FRAME_SIZE, width, height).map_err(|e| e.to_string())?;
            set_attr_size(&input_type, &MF_MT_FRAME_RATE, fps, 1).map_err(|e| e.to_string())?;
            set_attr_size(&input_type, &MF_MT_PIXEL_ASPECT_RATIO, 1, 1).map_err(|e| e.to_string())?;
            input_type.SetBlob(&MF_MT_MPEG_SEQUENCE_HEADER, config).map_err(|e| e.to_string())?;

            let output_type = MFCreateMediaType().map_err(|e| format!("MFCreateMediaType output: {e}"))?;
            output_type.SetGUID(&MF_MT_MAJOR_TYPE, &MFMediaType_Video).map_err(|e| e.to_string())?;
            output_type.SetGUID(&MF_MT_SUBTYPE, &MFVideoFormat_NV12).map_err(|e| e.to_string())?;
            output_type.SetUINT32(&MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive.0 as u32).map_err(|e| e.to_string())?;
            set_attr_size(&output_type, &MF_MT_FRAME_SIZE, width, height).map_err(|e| e.to_string())?;
            set_attr_size(&output_type, &MF_MT_FRAME_RATE, fps, 1).map_err(|e| e.to_string())?;
            set_attr_size(&output_type, &MF_MT_PIXEL_ASPECT_RATIO, 1, 1).map_err(|e| e.to_string())?;

            if let Some(dev) = d3d_device {
                let mut reset_token = 0u32;
                let mut manager: Option<IMFDXGIDeviceManager> = None;
                if MFCreateDXGIDeviceManager(&mut reset_token, &mut manager).is_ok() {
                    if let Some(mgr) = manager {
                        if mgr.ResetDevice(dev, reset_token).is_ok() {
                            self.device_manager = Some(mgr);
                        }
                    }
                }
            }

            let in_info = MFT_REGISTER_TYPE_INFO {
                guidMajorType: MFMediaType_Video,
                guidSubtype: MFVideoFormat_H264,
            };
            let out_info = MFT_REGISTER_TYPE_INFO {
                guidMajorType: MFMediaType_Video,
                guidSubtype: MFVideoFormat_NV12,
            };
            let mut activate_ptr = ptr::null_mut();
            let mut activate_count = 0u32;
            MFTEnumEx(
                MFT_CATEGORY_VIDEO_DECODER,
                MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                Some(&in_info),
                Some(&out_info),
                &mut activate_ptr,
                &mut activate_count,
            )
            .map_err(|e| format!("MFTEnumEx falló: {e}"))?;

            if activate_count == 0 || activate_ptr.is_null() {
                return Err("Windows no encontró un decodificador H.264 local compatible con NV12.".to_string());
            }

            let activates = std::slice::from_raw_parts(activate_ptr, activate_count as usize);
            let mut chosen: Option<IMFTransform> = None;
            for item in activates {
                if chosen.is_some() {
                    continue;
                }
                let Some(act) = item.as_ref() else { continue };
                let Ok(candidate) = act.ActivateObject::<IMFTransform>() else {
                    continue;
                };
                self.hardware_active = false;
                if let Ok(attrs) = candidate.GetAttributes() {
                    let _ = attrs.SetUINT32(&MF_LOW_LATENCY, 1);
                    if let Some(mgr) = &self.device_manager {
                        if attrs.GetUINT32(&MF_SA_D3D11_AWARE).unwrap_or(0) != 0 {
                            let raw_mgr = mgr.as_raw() as usize;
                            if candidate.ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, raw_mgr).is_ok() {
                                self.hardware_active = true;
                            }
                        }
                    }
                }

                let mut ok = candidate.SetInputType(0, &input_type, 0).is_ok()
                    && candidate.SetOutputType(0, &output_type, 0).is_ok();

                if ok && self.hardware_active {
                    if let Ok(stream_attrs) = candidate.GetOutputStreamAttributes(0) {
                        let _ = stream_attrs.SetUINT32(&MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT, 6);
                    }
                }
                if !ok && self.hardware_active {
                    let _ = candidate.ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
                    self.hardware_active = false;
                    ok = candidate.SetInputType(0, &input_type, 0).is_ok()
                        && candidate.SetOutputType(0, &output_type, 0).is_ok();
                }

                if ok {
                    chosen = Some(candidate);
                }
            }

            // Release IMFActivate objects and CoTaskMemFree the array.
            for item in std::slice::from_raw_parts_mut(activate_ptr, activate_count as usize) {
                let _ = item.take();
            }
            windows::Win32::System::Com::CoTaskMemFree(Some(activate_ptr as *const _));

            let transform = chosen.ok_or_else(|| {
                "El decodificador H.264 rechazó el formato NV12 solicitado.".to_string()
            })?;
            let _ = transform.ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
            let _ = transform.ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

            self.transform = Some(transform);
            self.width = width;
            self.height = height;
            self.fps = fps;
            self.pending_config.clear();
            self.pending_config.extend_from_slice(config);
            Ok(())
        }
    }

    pub fn decode<F>(&mut self, encoded: &[u8], pts_us: u64, mut on_frame: F) -> Result<(), String>
    where
        F: FnMut(DecodedFrame),
    {
        let Some(transform) = self.transform.as_ref() else {
            return Err("Decodificador no configurado".to_string());
        };
        if encoded.is_empty() {
            return Ok(());
        }

        let mut combined = Vec::new();
        let data: &[u8] = if !self.pending_config.is_empty() {
            combined.reserve(self.pending_config.len() + encoded.len());
            combined.extend_from_slice(&self.pending_config);
            combined.extend_from_slice(encoded);
            &combined
        } else {
            encoded
        };

        unsafe {
            let sample = MFCreateSample().map_err(|e| format!("MFCreateSample: {e}"))?;
            let buffer = MFCreateMemoryBuffer(data.len() as u32)
                .map_err(|e| format!("MFCreateMemoryBuffer: {e}"))?;
            let mut dst = ptr::null_mut();
            buffer.Lock(&mut dst, None, None).map_err(|e| e.to_string())?;
            ptr::copy_nonoverlapping(data.as_ptr(), dst, data.len());
            buffer.Unlock().map_err(|e| e.to_string())?;
            buffer.SetCurrentLength(data.len() as u32).map_err(|e| e.to_string())?;
            sample.AddBuffer(&buffer).map_err(|e| e.to_string())?;
            sample.SetSampleTime((pts_us * 10) as i64).map_err(|e| e.to_string())?;
            sample
                .SetSampleDuration(10_000_000i64 / self.fps.max(1) as i64)
                .map_err(|e| e.to_string())?;

            transform
                .ProcessInput(0, &sample, 0)
                .map_err(|e| format!("ProcessInput falló: {e}"))?;
        }
        self.pending_config.clear();
        self.drain(&mut on_frame)
    }

    fn drain<F>(&mut self, on_frame: &mut F) -> Result<(), String>
    where
        F: FnMut(DecodedFrame),
    {
        for _ in 0..8 {
            let transform = self.transform.as_ref().ok_or("Decodificador nulo")?;
            unsafe {
                let info = transform
                    .GetOutputStreamInfo(0)
                    .map_err(|e| format!("GetOutputStreamInfo: {e}"))?;

                let mut owned_sample: Option<IMFSample> = None;
                let provides_samples = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES.0 as u32) != 0;
                if !provides_samples {
                    let s = MFCreateSample().map_err(|e| e.to_string())?;
                    let (cw, ch) = transform
                        .GetOutputCurrentType(0)
                        .ok()
                        .and_then(|mt| get_attr_size(&mt, &MF_MT_FRAME_SIZE).ok())
                        .unwrap_or((self.width, self.height));
                    let buf = MFCreate2DMediaBuffer(cw, ch, MFVideoFormat_NV12.data1, false)
                        .map_err(|e| format!("MFCreate2DMediaBuffer: {e}"))?;
                    s.AddBuffer(&buf).map_err(|e| e.to_string())?;
                    owned_sample = Some(s);
                }

                let mut out_buf = [MFT_OUTPUT_DATA_BUFFER {
                    dwStreamID: 0,
                    pSample: std::mem::ManuallyDrop::new(owned_sample.clone()),
                    dwStatus: 0,
                    pEvents: std::mem::ManuallyDrop::new(None),
                }];
                let mut status = 0u32;
                let res = transform.ProcessOutput(0, &mut out_buf, &mut status);

                // Take back ownership of COM pointers from ManuallyDrop so they always release!
                let produced_sample = std::mem::ManuallyDrop::into_inner(
                    std::ptr::read(&out_buf[0].pSample),
                );
                let _events = std::mem::ManuallyDrop::into_inner(
                    std::ptr::read(&out_buf[0].pEvents),
                );

                match res {
                    Err(e) if e.code() == MF_E_TRANSFORM_NEED_MORE_INPUT => return Ok(()),
                    Err(e) if e.code() == MF_E_TRANSFORM_STREAM_CHANGE => {
                        let mut chosen_type: Option<IMFMediaType> = None;
                        for idx in 0..32 {
                            let Ok(cand) = transform.GetOutputAvailableType(0, idx) else {
                                break;
                            };
                            if cand.GetGUID(&MF_MT_SUBTYPE).ok() == Some(MFVideoFormat_NV12) {
                                chosen_type = Some(cand);
                                break;
                            }
                        }
                        let mt = chosen_type.ok_or("El decodificador no anunció NV12 tras stream change")?;
                        transform
                            .SetOutputType(0, &mt, 0)
                            .map_err(|e| format!("SetOutputType tras stream change: {e}"))?;
                        self.color = read_color(&mt);
                        self.color_known = true;
                        continue;
                    }
                    Err(e) => return Err(format!("ProcessOutput H.264: {e}")),
                    Ok(()) => {
                        let sample_ref = produced_sample.as_ref().or(owned_sample.as_ref());
                        if let Some(sample) = sample_ref {
                            self.consume_sample(sample, on_frame)?;
                        }
                        // produced_sample & owned_sample drop right here -> DXGI surface immediately recycled!
                    }
                }
            }
        }
        Ok(())
    }

    unsafe fn consume_sample<F>(&mut self, sample: &IMFSample, on_frame: &mut F) -> Result<(), String>
    where
        F: FnMut(DecodedFrame),
    {
        let transform = self.transform.as_ref().ok_or("Decodificador nulo")?;
        if !self.color_known {
            if let Ok(mt) = transform.GetOutputCurrentType(0) {
                self.color = read_color(&mt);
                self.color_known = true;
            }
        }

        let mut buffer: IMFMediaBuffer = sample
            .GetBufferByIndex(0)
            .map_err(|e| format!("GetBufferByIndex: {e}"))?;

        // Fast GPU DXGI path: hand texture to GPU pipeline and release IMFSample immediately after.
        if let Ok(dxgi) = buffer.cast::<IMFDXGIBuffer>() {
            let mut raw_tex = ptr::null_mut();
            dxgi.GetResource(&ID3D11Texture2D::IID, &mut raw_tex)
                .map_err(|e| format!("IMFDXGIBuffer::GetResource: {e}"))?;
            if raw_tex.is_null() {
                return Err("IMFDXGIBuffer::GetResource devolvió puntero nulo".to_string());
            }
            let texture = ID3D11Texture2D::from_raw(raw_tex);
            let subresource = dxgi
                .GetSubresourceIndex()
                .map_err(|e| format!("GetSubresourceIndex: {e}"))?;
            on_frame(DecodedFrame::GpuNv12 {
                texture,
                subresource,
                width: self.width,
                height: self.height,
                color: self.color,
            });
            return Ok(());
        }

        // Software NV12 fallback path.
        if sample.GetBufferCount().unwrap_or(1) > 1 {
            buffer = sample
                .ConvertToContiguousBuffer()
                .map_err(|e| format!("ConvertToContiguousBuffer: {e}"))?;
        }
        let mt = transform
            .GetOutputCurrentType(0)
            .map_err(|e| format!("GetOutputCurrentType: {e}"))?;
        let (coded_w, coded_h) = get_attr_size(&mt, &MF_MT_FRAME_SIZE).map_err(|e| e.to_string())?;
        let mut crop_x = 0usize;
        let mut crop_y = 0usize;
        let mut area_bytes = [0u8; std::mem::size_of::<MFVideoArea>()];
        if mt.GetBlob(&MF_MT_MINIMUM_DISPLAY_APERTURE, &mut area_bytes, None).is_ok() {
            let area: MFVideoArea = ptr::read_unaligned(area_bytes.as_ptr() as *const MFVideoArea);
            if area.OffsetX.value >= 0 && area.OffsetY.value >= 0 {
                crop_x = area.OffsetX.value as usize;
                crop_y = area.OffsetY.value as usize;
            }
        }

        let mut packed = vec![0u8; (self.width * self.height * 3 / 2) as usize];
        if let Ok(buf2d) = buffer.cast::<IMF2DBuffer2>() {
            let mut scanline = ptr::null_mut();
            let mut pitch = 0i32;
            let mut alloc = ptr::null_mut();
            let mut length = 0u32;
            buf2d
                .Lock2DSize(
                    MF2DBuffer_LockFlags_Read,
                    &mut scanline,
                    &mut pitch,
                    &mut alloc,
                    &mut length,
                )
                .map_err(|e| format!("Lock2DSize: {e}"))?;
            if pitch >= coded_w as i32 && !scanline.is_null() {
                let stride = pitch as usize;
                let w = self.width as usize;
                let h = self.height as usize;
                let y_src = scanline.add(crop_y * stride + crop_x);
                let uv_src = scanline.add(stride * (coded_h as usize) + (crop_y / 2) * stride + crop_x);
                for row in 0..h {
                    ptr::copy_nonoverlapping(y_src.add(row * stride), packed.as_mut_ptr().add(row * w), w);
                }
                let dst_uv = packed.as_mut_ptr().add(w * h);
                for row in 0..(h / 2) {
                    ptr::copy_nonoverlapping(uv_src.add(row * stride), dst_uv.add(row * w), w);
                }
            }
            let _ = buf2d.Unlock2D();
        } else {
            let mut scanline = ptr::null_mut();
            buffer.Lock(&mut scanline, None, None).map_err(|e| e.to_string())?;
            let stride = mt.GetUINT32(&MF_MT_DEFAULT_STRIDE).unwrap_or(coded_w) as usize;
            let w = self.width as usize;
            let h = self.height as usize;
            if stride >= w && !scanline.is_null() {
                let y_src = scanline.add(crop_y * stride + crop_x);
                let uv_src = scanline.add(stride * (coded_h as usize) + (crop_y / 2) * stride + crop_x);
                for row in 0..h {
                    ptr::copy_nonoverlapping(y_src.add(row * stride), packed.as_mut_ptr().add(row * w), w);
                }
                let dst_uv = packed.as_mut_ptr().add(w * h);
                for row in 0..(h / 2) {
                    ptr::copy_nonoverlapping(uv_src.add(row * stride), dst_uv.add(row * w), w);
                }
            }
            let _ = buffer.Unlock();
        }

        on_frame(DecodedFrame::CpuNv12 {
            bytes: packed,
            width: self.width,
            height: self.height,
            color: self.color,
        });
        Ok(())
    }
}

impl Drop for H264Decoder {
    fn drop(&mut self) {
        self.reset();
    }
}
