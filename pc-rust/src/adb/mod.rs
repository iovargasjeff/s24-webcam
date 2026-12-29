use std::env;
use std::os::windows::process::CommandExt;
use std::path::PathBuf;
use std::process::Command;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AdbDevice {
    pub serial: String,
    pub state: String,
    pub details: String,
}

impl AdbDevice {
    pub fn display_label(&self) -> String {
        format!("{} [{}]{}", self.serial, self.state, self.details)
    }
}

#[derive(Debug, Clone)]
pub struct AdbResult {
    pub exit_code: i32,
    pub stdout: String,
    pub stderr: String,
}

pub struct AdbClient {
    executable: Option<PathBuf>,
}

impl AdbClient {
    pub fn discover() -> Self {
        Self {
            executable: find_adb_executable(),
        }
    }

    pub fn is_available(&self) -> bool {
        self.executable.is_some()
    }

    fn run(&self, args: &[&str]) -> AdbResult {
        let Some(exe) = &self.executable else {
            return AdbResult {
                exit_code: -1,
                stdout: String::new(),
                stderr: "No se encontró adb.exe".to_string(),
            };
        };
        let output = Command::new(exe)
            .args(args)
            .creation_flags(CREATE_NO_WINDOW)
            .output();
        match output {
            Ok(out) => AdbResult {
                exit_code: out.status.code().unwrap_or(-1),
                stdout: String::from_utf8_lossy(&out.stdout).into_owned(),
                stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
            },
            Err(err) => AdbResult {
                exit_code: -1,
                stdout: String::new(),
                stderr: err.to_string(),
            },
        }
    }

    pub fn devices(&self) -> Result<Vec<AdbDevice>, String> {
        let res = self.run(&["devices", "-l"]);
        if res.exit_code != 0 {
            return Err(format!("ADB no respondió: {}{}", res.stdout, res.stderr));
        }
        Ok(parse_adb_devices(&res.stdout))
    }

    pub fn forward_abstract(&self, serial: &str, socket_name: &str) -> Result<u16, String> {
        let remote = format!("localabstract:{socket_name}");
        let res = self.run(&["-s", serial, "forward", "tcp:0", &remote]);
        if res.exit_code != 0 {
            return Err(format!(
                "No se pudo crear reenvío ADB ({socket_name}): {}{}",
                res.stdout.trim(),
                res.stderr.trim()
            ));
        }
        parse_port(&res.stdout).ok_or_else(|| format!("Puerto ADB inválido: {}", res.stdout.trim()))
    }

    pub fn remove_forward(&self, serial: &str, port: u16) {
        let local = format!("tcp:{port}");
        let _ = self.run(&["-s", serial, "forward", "--remove", &local]);
    }

    /// Brings MainActivity to foreground with autoStart=true so Android 14–16 permits starting
    /// FOREGROUND_SERVICE_TYPE_CAMERA without manually tapping the phone.
    pub fn launch_android_server(&self, serial: &str, minimize_after: bool) -> AdbResult {
        let minimize_str = if minimize_after { "true" } else { "false" };
        self.run(&[
            "-s",
            serial,
            "shell",
            "am",
            "start",
            "-n",
            "com.jeff.s24webcam/.MainActivity",
            "--ez",
            "autoStart",
            "true",
            "--ez",
            "minimizeAfterStart",
            minimize_str,
        ])
    }
}

fn find_adb_executable() -> Option<PathBuf> {
    if let Ok(path_var) = env::var("PATH") {
        for dir in env::split_paths(&path_var) {
            let candidate = dir.join("adb.exe");
            if candidate.is_file() {
                return Some(candidate);
            }
        }
    }
    for env_key in ["ANDROID_SDK_ROOT", "ANDROID_HOME"] {
        if let Ok(root) = env::var(env_key) {
            let candidate = PathBuf::from(root).join("platform-tools").join("adb.exe");
            if candidate.is_file() {
                return Some(candidate);
            }
        }
    }
    if let Ok(local_app_data) = env::var("LOCALAPPDATA") {
        let candidate = PathBuf::from(local_app_data)
            .join("Android")
            .join("Sdk")
            .join("platform-tools")
            .join("adb.exe");
        if candidate.is_file() {
            return Some(candidate);
        }
    }
    None
}

pub fn parse_adb_devices(output: &str) -> Vec<AdbDevice> {
    let mut devices = Vec::new();
    for line in output.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty()
            || trimmed.starts_with("List of devices")
            || trimmed.starts_with('*')
        {
            continue;
        }
        let mut parts = trimmed.split_whitespace();
        let Some(serial) = parts.next() else { continue };
        let Some(state) = parts.next() else { continue };
        let rest: Vec<&str> = parts.collect();
        let details = if rest.is_empty() {
            String::new()
        } else {
            format!("  {}", rest.join(" "))
        };
        devices.push(AdbDevice {
            serial: serial.to_string(),
            state: state.to_string(),
            details,
        });
    }
    devices
}

pub fn parse_port(output: &str) -> Option<u16> {
    let digits: String = output
        .chars()
        .skip_while(|c| !c.is_ascii_digit())
        .take_while(|c| c.is_ascii_digit())
        .collect();
    digits.parse::<u16>().ok().filter(|&p| p > 0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_adb_devices_list() {
        let sample = "List of devices attached\nRFCX70ZJYNT            device product:e1qsqw model:SM_S921U\n\n";
        let list = parse_adb_devices(sample);
        assert_eq!(list.len(), 1);
        assert_eq!(list[0].serial, "RFCX70ZJYNT");
        assert_eq!(list[0].state, "device");
        assert!(list[0].details.contains("SM_S921U"));
    }

    #[test]
    fn parses_forward_port() {
        assert_eq!(parse_port("54321\r\n"), Some(54321));
        assert_eq!(parse_port("0\n"), None);
        assert_eq!(parse_port("error"), None);
    }
}
