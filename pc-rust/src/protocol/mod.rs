use serde::{Deserialize, Serialize};
use std::io::{self, Read};

pub const PROTOCOL_VERSION: u8 = 1;
pub const HEADER_BYTES: usize = 24;
pub const MAX_PACKET_BYTES: u32 = 4 * 1024 * 1024;
pub const MAGIC: &[u8; 4] = b"S24V";

pub const PACKET_CONFIG: u8 = 1;
pub const PACKET_FRAME: u8 = 2;
pub const PACKET_HEARTBEAT: u8 = 3;
pub const FLAG_KEY_FRAME: u16 = 1;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PacketHeader {
    pub version: u8,
    pub kind: u8,
    pub flags: u16,
    pub sequence: u32,
    pub presentation_time_us: u64,
    pub payload_bytes: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ParseStatus {
    Complete,
    Incomplete,
    Invalid,
}

impl PacketHeader {
    pub fn parse(bytes: &[u8]) -> (ParseStatus, Option<Self>) {
        if bytes.len() < HEADER_BYTES {
            return (ParseStatus::Incomplete, None);
        }
        if &bytes[0..4] != MAGIC {
            return (ParseStatus::Invalid, None);
        }
        let version = bytes[4];
        let kind = bytes[5];
        let flags = u16::from_be_bytes([bytes[6], bytes[7]]);
        let sequence = u32::from_be_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
        let presentation_time_us = u64::from_be_bytes([
            bytes[12], bytes[13], bytes[14], bytes[15], bytes[16], bytes[17], bytes[18], bytes[19],
        ]);
        let payload_bytes = u32::from_be_bytes([bytes[20], bytes[21], bytes[22], bytes[23]]);

        if version != PROTOCOL_VERSION
            || !(PACKET_CONFIG..=PACKET_HEARTBEAT).contains(&kind)
            || payload_bytes > MAX_PACKET_BYTES
        {
            return (ParseStatus::Invalid, None);
        }

        (
            ParseStatus::Complete,
            Some(Self {
                version,
                kind,
                flags,
                sequence,
                presentation_time_us,
                payload_bytes,
            }),
        )
    }

    pub fn encode(&self) -> [u8; HEADER_BYTES] {
        let mut out = [0u8; HEADER_BYTES];
        out[0..4].copy_from_slice(MAGIC);
        out[4] = self.version;
        out[5] = self.kind;
        out[6..8].copy_from_slice(&self.flags.to_be_bytes());
        out[8..12].copy_from_slice(&self.sequence.to_be_bytes());
        out[12..20].copy_from_slice(&self.presentation_time_us.to_be_bytes());
        out[20..24].copy_from_slice(&self.payload_bytes.to_be_bytes());
        out
    }

    pub fn is_key_frame(&self) -> bool {
        (self.flags & FLAG_KEY_FRAME) != 0
    }
}

pub fn read_video_packet<R: Read>(reader: &mut R) -> io::Result<(PacketHeader, Vec<u8>)> {
    let mut raw_header = [0u8; HEADER_BYTES];
    reader.read_exact(&mut raw_header)?;
    let (status, header) = PacketHeader::parse(&raw_header);
    let header = match (status, header) {
        (ParseStatus::Complete, Some(h)) => h,
        _ => {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "Encabezado de video S24V1 inválido",
            ))
        }
    };
    let mut payload = vec![0u8; header.payload_bytes as usize];
    if !payload.is_empty() {
        reader.read_exact(&mut payload)?;
    }
    Ok((header, payload))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CaptureProfile {
    pub width: u32,
    pub height: u32,
    pub fps: u32,
    pub default_bitrate_mbps: u32,
    pub label: &'static str,
}

pub const PROFILES: [CaptureProfile; 3] = [
    CaptureProfile {
        width: 1920,
        height: 1080,
        fps: 30,
        default_bitrate_mbps: 20,
        label: "1080p30 · calidad",
    },
    CaptureProfile {
        width: 1920,
        height: 1080,
        fps: 60,
        default_bitrate_mbps: 24,
        label: "1080p60 · fluidez",
    },
    CaptureProfile {
        width: 3840,
        height: 2160,
        fps: 30,
        default_bitrate_mbps: 40,
        label: "4K30 · detalle",
    },
];

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SizeOption {
    pub width: u32,
    pub height: u32,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ProfileOption {
    pub width: u32,
    pub height: u32,
    pub fps: u32,
}

#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CameraOptionDto {
    pub id: String,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub manual_sensor: bool,
    #[serde(default)]
    pub min_iso: Option<u32>,
    #[serde(default)]
    pub max_iso: Option<u32>,
    #[serde(default)]
    pub min_exposure_ns: Option<u64>,
    #[serde(default)]
    pub max_exposure_ns: Option<u64>,
    #[serde(default)]
    pub min_focus: Option<f32>,
    #[serde(default)]
    pub max_focus: Option<f32>,
    #[serde(default)]
    pub sizes: Vec<SizeOption>,
    #[serde(default)]
    pub profiles: Vec<ProfileOption>,
}

impl CameraOptionDto {
    pub fn display_name(&self) -> String {
        let base = if self.name.is_empty() {
            self.id.as_str()
        } else {
            self.name.as_str()
        };
        if self.has_1080p() {
            format!("{base} · 1080p")
        } else {
            format!("{base} · sin 1080p")
        }
    }

    pub fn has_1080p(&self) -> bool {
        self.sizes.iter().any(|s| s.width == 1920 && s.height == 1080)
    }

    pub fn supports_profile(&self, profile_idx: usize) -> bool {
        let Some(p) = PROFILES.get(profile_idx) else {
            return false;
        };
        self.profiles
            .iter()
            .any(|m| m.width == p.width && m.height == p.height && m.fps == p.fps)
    }
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StartCommand {
    #[serde(rename = "type")]
    pub kind: &'static str,
    pub request_id: &'static str,
    pub camera_id: String,
    pub width: u32,
    pub height: u32,
    pub fps: u32,
    pub bitrate: u32,
    pub auto_exposure: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub iso: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub exposure_ns: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub auto_focus: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub focus_distance: Option<f64>,
    pub awb_mode: i32,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_header_big_endian() {
        let h = PacketHeader {
            version: PROTOCOL_VERSION,
            kind: PACKET_FRAME,
            flags: FLAG_KEY_FRAME,
            sequence: 42,
            presentation_time_us: 123_456_789,
            payload_bytes: 8192,
        };
        let encoded = h.encode();
        let (status, parsed) = PacketHeader::parse(&encoded);
        assert_eq!(status, ParseStatus::Complete);
        assert_eq!(parsed, Some(h));
        assert!(h.is_key_frame());
    }

    #[test]
    fn rejects_invalid_magic_and_oversize() {
        let mut bad = [0u8; HEADER_BYTES];
        bad[0..4].copy_from_slice(b"NOPE");
        assert_eq!(PacketHeader::parse(&bad).0, ParseStatus::Invalid);

        let oversized = PacketHeader {
            version: PROTOCOL_VERSION,
            kind: PACKET_FRAME,
            flags: 0,
            sequence: 1,
            presentation_time_us: 0,
            payload_bytes: MAX_PACKET_BYTES + 1,
        }
        .encode();
        assert_eq!(PacketHeader::parse(&oversized).0, ParseStatus::Invalid);
    }
}
