use crate::types::{Result, WallpaperItem};
use serde::{Deserialize, Serialize};

/// Host 进程与 Tauri 界面之间的 JSON-RPC 风格协议。
/// 传输层为命名管道/本地 socket，一行一个 JSON。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "cmd", rename_all = "snake_case")]
pub enum HostCommand {
    SetWallpaper {
        item: WallpaperItem,
    },
    Pause,
    Resume,
    Stop,
    GetStatus,
    SetFpsCap {
        fps: u32,
    },
    SetMuted {
        muted: bool,
    },
    /// 播放列表轮换：items 为完整壁纸条目（host 无需再查库），
    /// interval_secs 为轮换间隔；items 为空表示停用轮换。
    SetPlaylist {
        items: Vec<WallpaperItem>,
        interval_secs: u64,
    },
    /// 任务栏主题：mode 取 system/clear/blur/acrylic，opacity 0.0..=1.0。
    ApplyTaskbarTheme {
        mode: String,
        opacity: f64,
    },
    Shutdown,
}

/// 播放状态机。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PlaybackState {
    Idle,
    Playing,
    Paused,
    Stopped,
}

/// Host 汇报给界面的状态快照。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct HostStatus {
    pub state: PlaybackState,
    #[serde(default)]
    pub current_id: Option<String>,
    #[serde(default)]
    pub attached: bool,
    #[serde(default)]
    pub paused_reason: Option<String>,
}

/// Host 主动推送给界面的事件。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
pub enum HostEvent {
    Status { status: HostStatus },
    Error { message: String },
    WallpaperChanged { id: String },
}

/// 序列化为单行 JSON（末尾带 `\n`）。
pub fn encode_line<T: Serialize>(v: &T) -> Result<String> {
    let mut line = serde_json::to_string(v)?;
    line.push('\n');
    Ok(line)
}

/// 解析一行 JSON 为命令；容忍首尾空白与换行。
pub fn decode_command(line: &str) -> Result<HostCommand> {
    let cmd = serde_json::from_str(line.trim())?;
    Ok(cmd)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn sample_item() -> WallpaperItem {
        serde_json::from_value(json!({
            "id": "abc123",
            "title": "Demo",
            "source_path": "C:/wallpapers/demo",
            "entry_path": "C:/wallpapers/demo/scene.pkg",
            "kind": "scene",
        }))
        .expect("sample item")
    }

    #[test]
    fn command_round_trip() {
        let commands = vec![
            HostCommand::SetWallpaper {
                item: sample_item(),
            },
            HostCommand::Pause,
            HostCommand::Resume,
            HostCommand::Stop,
            HostCommand::GetStatus,
            HostCommand::SetFpsCap { fps: 60 },
            HostCommand::SetMuted { muted: true },
            HostCommand::SetPlaylist {
                items: vec![sample_item()],
                interval_secs: 600,
            },
            HostCommand::ApplyTaskbarTheme {
                mode: "acrylic".into(),
                opacity: 0.85,
            },
            HostCommand::Shutdown,
        ];

        for cmd in &commands {
            let line = encode_line(cmd).expect("encode");
            assert!(line.ends_with('\n'), "line must end with newline");
            assert_eq!(line.matches('\n').count(), 1, "single line expected");
            let decoded = decode_command(&line).expect("decode");
            assert_eq!(&decoded, cmd);
        }
    }

    #[test]
    fn command_wire_format() {
        let line = encode_line(&HostCommand::SetFpsCap { fps: 30 }).expect("encode");
        assert_eq!(line, "{\"cmd\":\"set_fps_cap\",\"fps\":30}\n");

        let line = encode_line(&HostCommand::GetStatus).expect("encode");
        assert_eq!(line, "{\"cmd\":\"get_status\"}\n");

        let line = encode_line(&HostCommand::ApplyTaskbarTheme {
            mode: "clear".into(),
            opacity: 0.5,
        })
        .expect("encode");
        assert_eq!(
            line,
            "{\"cmd\":\"apply_taskbar_theme\",\"mode\":\"clear\",\"opacity\":0.5}\n"
        );

        let line = encode_line(&HostCommand::SetPlaylist {
            items: vec![],
            interval_secs: 1800,
        })
        .expect("encode");
        assert_eq!(
            line,
            "{\"cmd\":\"set_playlist\",\"items\":[],\"interval_secs\":1800}\n"
        );
    }

    #[test]
    fn event_round_trip() {
        let status = HostStatus {
            state: PlaybackState::Playing,
            current_id: Some("abc123".into()),
            attached: true,
            paused_reason: None,
        };
        let events = vec![
            HostEvent::Status {
                status: status.clone(),
            },
            HostEvent::Error {
                message: "boom".into(),
            },
            HostEvent::WallpaperChanged {
                id: "abc123".into(),
            },
        ];

        for ev in &events {
            let line = encode_line(ev).expect("encode event");
            assert!(line.ends_with('\n'));
            let decoded: HostEvent = serde_json::from_str(line.trim()).expect("decode event");
            assert_eq!(&decoded, ev);
        }

        let encoded = encode_line(&HostEvent::Status { status }).expect("encode status");
        assert!(encoded.contains("\"event\":\"status\""));
        assert!(encoded.contains("\"state\":\"playing\""));
    }

    #[test]
    fn decode_rejects_garbage() {
        assert!(decode_command("not json").is_err());
        assert!(decode_command("{\"cmd\":\"unknown_cmd\"}").is_err());
    }
}
