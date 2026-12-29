use std::ffi::OsStr;
use std::os::windows::ffi::OsStrExt;
use std::ptr;
use std::sync::atomic::{AtomicI32, Ordering};
use windows::core::{PCWSTR, PWSTR};
use windows::Win32::Foundation::{CloseHandle, GetLastError, LocalFree, FILETIME, HANDLE, HLOCAL};
use windows::Win32::Security::Authorization::ConvertSidToStringSidW;
use windows::Win32::Security::{GetTokenInformation, TokenUser, TOKEN_QUERY, TOKEN_USER};
use windows::Win32::System::Memory::{
    MapViewOfFile, OpenFileMappingW, UnmapViewOfFile, FILE_MAP_READ, FILE_MAP_WRITE,
    MEMORY_MAPPED_VIEW_ADDRESS,
};
use windows::Win32::System::SystemInformation::GetSystemTimeAsFileTime;
use windows::Win32::System::Threading::{
    GetCurrentProcess, OpenEventW, OpenProcessToken, SetEvent, EVENT_MODIFY_STATE,
};

pub const WIDTH: u32 = 1920;
pub const HEIGHT: u32 = 1080;
pub const Y_BYTES: usize = (WIDTH * HEIGHT) as usize;
pub const NV12_BYTES: usize = Y_BYTES * 3 / 2;
pub const BGRA_BYTES: usize = Y_BYTES * 4;
pub const MAGIC: u32 = 0x5332_3446; // S24F
pub const PROTOCOL_VERSION_V2: u32 = 2;
pub const SLOT_COUNT: usize = 3;

pub const FORMAT_NONE: u32 = 0;
pub const FORMAT_NV12: u32 = 1;
pub const FORMAT_BGRA: u32 = 2;

#[repr(C, align(8))]
pub struct SharedFrameSlot {
    pub version: AtomicI32,
    pub format: u32,
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub pixel_bytes: u32,
    pub sequence: u64,
    pub timestamp_100ns: u64,
    pub pixels: [u8; BGRA_BYTES],
}

#[repr(C, align(8))]
pub struct SharedFrameLayout {
    pub signature: u32,
    pub protocol_version: u32,
    pub active_slot: AtomicI32,
    pub consumer_format: AtomicI32,
    pub consumer_heartbeat_100ns: u64,
    pub slots: [SharedFrameSlot; SLOT_COUNT],
}

fn to_wide_null(s: &str) -> Vec<u16> {
    OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect()
}

fn system_time_100ns() -> u64 {
    unsafe {
        let ft: FILETIME = GetSystemTimeAsFileTime();
        ((ft.dwHighDateTime as u64) << 32) | (ft.dwLowDateTime as u64)
    }
}

pub fn current_user_sid() -> Option<String> {
    unsafe {
        let mut token = HANDLE::default();
        OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token).ok()?;
        let mut needed: u32 = 0;
        let _ = GetTokenInformation(token, TokenUser, None, 0, &mut needed);
        if needed == 0 {
            let _ = CloseHandle(token);
            return None;
        }
        let mut buf = vec![0u8; needed as usize];
        let ok = GetTokenInformation(
            token,
            TokenUser,
            Some(buf.as_mut_ptr() as *mut _),
            needed,
            &mut needed,
        );
        let _ = CloseHandle(token);
        if ok.is_err() {
            return None;
        }
        let user = &*(buf.as_ptr() as *const TOKEN_USER);
        let mut raw_sid = PWSTR::null();
        if ConvertSidToStringSidW(user.User.Sid, &mut raw_sid).is_err() || raw_sid.is_null() {
            return None;
        }
        let sid_str = raw_sid.to_string().ok();
        let _ = LocalFree(HLOCAL(raw_sid.0 as *mut _));
        sid_str
    }
}

pub fn mapping_name_for_sid(sid: &str) -> String {
    format!("Global\\S24WebcamFramesV2_{sid}")
}

pub fn legacy_mapping_name_for_sid(sid: &str) -> String {
    format!("Global\\S24WebcamFramesV1_{sid}")
}

pub fn event_name_for_mapping(mapping_name: &str) -> String {
    format!("{mapping_name}_Event")
}

pub struct SharedFrameWriter {
    candidate_names: Vec<String>,
    active_name: String,
    mapping: HANDLE,
    frame_event: HANDLE,
    view: *mut SharedFrameLayout,
}

// Safety: SharedFrameWriter is owned and accessed exclusively from the dedicated GPU/output thread.
unsafe impl Send for SharedFrameWriter {}

impl SharedFrameWriter {
    pub fn new_for_current_user() -> Self {
        let candidate_names = match current_user_sid() {
            Some(sid) => vec![mapping_name_for_sid(&sid), legacy_mapping_name_for_sid(&sid)],
            None => Vec::new(),
        };
        Self {
            candidate_names,
            active_name: String::new(),
            mapping: HANDLE::default(),
            frame_event: HANDLE::default(),
            view: ptr::null_mut(),
        }
    }

    pub fn open_existing(&mut self) -> bool {
        if !self.view.is_null() {
            return true;
        }
        if self.candidate_names.is_empty() {
            return false;
        }
        unsafe {
            let access = (FILE_MAP_READ | FILE_MAP_WRITE).0;
            for name in &self.candidate_names {
                let wide_name = to_wide_null(name);
                let Ok(handle) = OpenFileMappingW(access, false, PCWSTR(wide_name.as_ptr())) else {
                    continue;
                };
                let mapped = MapViewOfFile(
                    handle,
                    FILE_MAP_READ | FILE_MAP_WRITE,
                    0,
                    0,
                    std::mem::size_of::<SharedFrameLayout>(),
                );
                if mapped.Value.is_null() {
                    let _ = CloseHandle(handle);
                    continue;
                }
                let layout = mapped.Value as *mut SharedFrameLayout;
                if (*layout).signature != MAGIC || (*layout).protocol_version != PROTOCOL_VERSION_V2 {
                    let _ = UnmapViewOfFile(mapped);
                    let _ = CloseHandle(handle);
                    continue;
                }
                self.mapping = handle;
                self.view = layout;
                self.active_name = name.clone();
                let event_wide = to_wide_null(&event_name_for_mapping(name));
                if let Ok(ev) = OpenEventW(EVENT_MODIFY_STATE, false, PCWSTR(event_wide.as_ptr())) {
                    self.frame_event = ev;
                }
                return true;
            }
            false
        }
    }

    pub fn consumer_requested_format(&self) -> u32 {
        if self.view.is_null() {
            return FORMAT_NONE;
        }
        unsafe {
            let layout = &*self.view;
            let fmt = layout.consumer_format.load(Ordering::Acquire) as u32;
            let now = system_time_100ns();
            let hb = layout.consumer_heartbeat_100ns;
            if fmt != FORMAT_NONE && now >= hb && (now - hb) < 30_000_000 {
                fmt
            } else if fmt != FORMAT_NONE && hb == 0 {
                fmt
            } else {
                FORMAT_NONE
            }
        }
    }

    pub fn has_active_consumer(&mut self) -> bool {
        if !self.open_existing() {
            return false;
        }
        unsafe {
            let layout = &*self.view;
            let now = system_time_100ns();
            let hb = layout.consumer_heartbeat_100ns;
            let fmt = layout.consumer_format.load(Ordering::Acquire) as u32;
            fmt != FORMAT_NONE && (hb == 0 || (now >= hb && now - hb < 30_000_000))
        }
    }

    fn signal_event(&mut self) {
        unsafe {
            if (self.frame_event.is_invalid() || self.frame_event.0.is_null()) && !self.active_name.is_empty() {
                let event_wide = to_wide_null(&event_name_for_mapping(&self.active_name));
                if let Ok(ev) = OpenEventW(EVENT_MODIFY_STATE, false, PCWSTR(event_wide.as_ptr())) {
                    self.frame_event = ev;
                }
            }
            if !self.frame_event.is_invalid() && !self.frame_event.0.is_null() {
                let _ = SetEvent(self.frame_event);
            }
        }
    }

    pub fn write_nv12_planes(
        &mut self,
        y_ptr: *const u8,
        uv_ptr: *const u8,
        src_stride: usize,
        sequence: u64,
    ) -> bool {
        if y_ptr.is_null() || uv_ptr.is_null() || src_stride < WIDTH as usize {
            return false;
        }
        if !self.open_existing() {
            return false;
        }
        unsafe {
            let layout = &mut *self.view;
            let active = layout.active_slot.load(Ordering::Acquire);
            let next = if (0..SLOT_COUNT as i32).contains(&active) {
                ((active as usize) + 1) % SLOT_COUNT
            } else {
                0
            };
            let slot = &mut layout.slots[next];
            let ver = slot.version.load(Ordering::Acquire);
            slot.version.store(ver | 1, Ordering::Release);

            slot.format = FORMAT_NV12;
            slot.width = WIDTH;
            slot.height = HEIGHT;
            slot.stride = WIDTH;
            slot.pixel_bytes = NV12_BYTES as u32;
            slot.sequence = sequence;
            slot.timestamp_100ns = system_time_100ns();

            let w = WIDTH as usize;
            let h = HEIGHT as usize;
            let dst_y = slot.pixels.as_mut_ptr();
            if src_stride == w {
                ptr::copy_nonoverlapping(y_ptr, dst_y, Y_BYTES);
                ptr::copy_nonoverlapping(uv_ptr, dst_y.add(Y_BYTES), NV12_BYTES - Y_BYTES);
            } else {
                for row in 0..h {
                    ptr::copy_nonoverlapping(y_ptr.add(row * src_stride), dst_y.add(row * w), w);
                }
                let dst_uv = dst_y.add(Y_BYTES);
                for row in 0..(h / 2) {
                    ptr::copy_nonoverlapping(uv_ptr.add(row * src_stride), dst_uv.add(row * w), w);
                }
            }

            slot.version.fetch_add(1, Ordering::Release);
            layout.active_slot.store(next as i32, Ordering::Release);
            self.signal_event();
            true
        }
    }

    pub fn write_bgra(&mut self, bgra_ptr: *const u8, src_stride: usize, sequence: u64) -> bool {
        let row_bytes = (WIDTH as usize) * 4;
        if bgra_ptr.is_null() || src_stride < row_bytes {
            return false;
        }
        if !self.open_existing() {
            return false;
        }
        unsafe {
            let layout = &mut *self.view;
            let active = layout.active_slot.load(Ordering::Acquire);
            let next = if (0..SLOT_COUNT as i32).contains(&active) {
                ((active as usize) + 1) % SLOT_COUNT
            } else {
                0
            };
            let slot = &mut layout.slots[next];
            let ver = slot.version.load(Ordering::Acquire);
            slot.version.store(ver | 1, Ordering::Release);

            slot.format = FORMAT_BGRA;
            slot.width = WIDTH;
            slot.height = HEIGHT;
            slot.stride = row_bytes as u32;
            slot.pixel_bytes = BGRA_BYTES as u32;
            slot.sequence = sequence;
            slot.timestamp_100ns = system_time_100ns();

            let dst = slot.pixels.as_mut_ptr();
            if src_stride == row_bytes {
                ptr::copy_nonoverlapping(bgra_ptr, dst, BGRA_BYTES);
            } else {
                for row in 0..(HEIGHT as usize) {
                    ptr::copy_nonoverlapping(
                        bgra_ptr.add(row * src_stride),
                        dst.add(row * row_bytes),
                        row_bytes,
                    );
                }
            }

            slot.version.fetch_add(1, Ordering::Release);
            layout.active_slot.store(next as i32, Ordering::Release);
            self.signal_event();
            true
        }
    }

    pub fn clear_no_signal(&mut self) {
        let mut blank = vec![16u8; NV12_BYTES];
        blank[Y_BYTES..].fill(128);
        let _ = self.write_nv12_planes(
            blank.as_ptr(),
            unsafe { blank.as_ptr().add(Y_BYTES) },
            WIDTH as usize,
            0,
        );
    }

    pub fn close(&mut self) {
        self.active_name.clear();
        unsafe {
            if !self.frame_event.is_invalid() && !self.frame_event.0.is_null() {
                let _ = CloseHandle(self.frame_event);
                self.frame_event = HANDLE::default();
            }
            if !self.view.is_null() {
                let _ = UnmapViewOfFile(MEMORY_MAPPED_VIEW_ADDRESS {
                    Value: self.view as *mut _,
                });
                self.view = ptr::null_mut();
            }
            if !self.mapping.is_invalid() && !self.mapping.0.is_null() {
                let _ = CloseHandle(self.mapping);
                self.mapping = HANDLE::default();
            }
            let _ = GetLastError();
        }
    }
}

impl Drop for SharedFrameWriter {
    fn drop(&mut self) {
        self.close();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    #[test]
    fn shared_frame_v2_abi_matches_cpp() {
        assert_eq!(offset_of!(SharedFrameSlot, version), 0);
        assert_eq!(offset_of!(SharedFrameSlot, format), 4);
        assert_eq!(offset_of!(SharedFrameSlot, width), 8);
        assert_eq!(offset_of!(SharedFrameSlot, height), 12);
        assert_eq!(offset_of!(SharedFrameSlot, stride), 16);
        assert_eq!(offset_of!(SharedFrameSlot, pixel_bytes), 20);
        assert_eq!(offset_of!(SharedFrameSlot, sequence), 24);
        assert_eq!(offset_of!(SharedFrameSlot, timestamp_100ns), 32);
        assert_eq!(offset_of!(SharedFrameSlot, pixels), 40);
        assert_eq!(size_of::<SharedFrameSlot>(), 40 + BGRA_BYTES);

        assert_eq!(offset_of!(SharedFrameLayout, signature), 0);
        assert_eq!(offset_of!(SharedFrameLayout, protocol_version), 4);
        assert_eq!(offset_of!(SharedFrameLayout, active_slot), 8);
        assert_eq!(offset_of!(SharedFrameLayout, consumer_format), 12);
        assert_eq!(offset_of!(SharedFrameLayout, consumer_heartbeat_100ns), 16);
        assert_eq!(offset_of!(SharedFrameLayout, slots), 24);
    }
}
