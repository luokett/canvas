//! Host 内部命令层。
//!
//! canvas-core 的 `HostCommand` 已包含 `SetPlaylist { items, interval_secs }`
//! 与 `ApplyTaskbarTheme { mode, opacity }` 两个变体。这里把它们提升为
//! 独立的内部动作（主循环对轮换/主题有专门处理路径），其余命令原样透传。
//! 解析先走 core 的 `decode_command`；失败时再按标签宽容解析这两个命令
//! （缺字段时降级为取消轮换/默认透明度，而不是整条命令报错）。

use canvas_core::ipc::{decode_command, HostCommand};
use canvas_core::WallpaperItem;
use serde::Deserialize;

#[derive(Debug, Clone, PartialEq)]
pub enum HostAction {
    Core(HostCommand),
    /// 设置播放列表轮换；items 为空或 interval_secs 为 0 表示取消轮换。
    SetPlaylist {
        items: Vec<WallpaperItem>,
        interval_secs: u64,
    },
    /// 应用任务栏美化主题；mode 取值见 taskbar::TaskbarMode::parse。
    ApplyTaskbarTheme {
        mode: String,
        opacity: f64,
    },
}

#[derive(Deserialize)]
struct Tag {
    cmd: String,
}

#[derive(Deserialize)]
struct SetPlaylistWire {
    #[serde(default)]
    items: Vec<WallpaperItem>,
    #[serde(default)]
    interval_secs: u64,
}

#[derive(Deserialize)]
struct ApplyTaskbarThemeWire {
    #[serde(default)]
    mode: String,
    #[serde(default = "default_opacity")]
    opacity: f64,
}

fn default_opacity() -> f64 {
    1.0
}

/// 解析一行 IPC JSON 为内部动作。
pub fn parse_line(line: &str) -> Result<HostAction, String> {
    let line = line.trim();
    if line.is_empty() {
        return Err("empty IPC request".to_string());
    }
    // 正常路径：core 解码后提升两个专门变体。
    if let Ok(command) = decode_command(line) {
        return Ok(match command {
            HostCommand::SetPlaylist {
                items,
                interval_secs,
            } => HostAction::SetPlaylist {
                items,
                interval_secs,
            },
            HostCommand::ApplyTaskbarTheme { mode, opacity } => {
                HostAction::ApplyTaskbarTheme { mode, opacity }
            }
            other => HostAction::Core(other),
        });
    }
    // 宽容路径：字段缺失等导致 core 解码失败时，按标签降级解析。
    if let Ok(tag) = serde_json::from_str::<Tag>(line) {
        match tag.cmd.as_str() {
            "set_playlist" => {
                let wire: SetPlaylistWire =
                    serde_json::from_str(line).map_err(|e| e.to_string())?;
                return Ok(HostAction::SetPlaylist {
                    items: wire.items,
                    interval_secs: wire.interval_secs,
                });
            }
            "apply_taskbar_theme" => {
                let wire: ApplyTaskbarThemeWire =
                    serde_json::from_str(line).map_err(|e| e.to_string())?;
                return Ok(HostAction::ApplyTaskbarTheme {
                    mode: wire.mode,
                    opacity: wire.opacity,
                });
            }
            _ => {}
        }
    }
    decode_command(line)
        .map(HostAction::Core)
        .map_err(|e| e.to_string())
}

impl HostAction {
    pub fn is_get_status(&self) -> bool {
        matches!(self, HostAction::Core(HostCommand::GetStatus))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_core_commands() {
        assert_eq!(
            parse_line("{\"cmd\":\"pause\"}").unwrap(),
            HostAction::Core(HostCommand::Pause)
        );
        assert!(parse_line("{\"cmd\":\"get_status\"}")
            .unwrap()
            .is_get_status());
        assert!(parse_line("not json").is_err());
        assert!(parse_line("").is_err());
    }

    #[test]
    fn parses_set_playlist() {
        let line = r#"{"cmd":"set_playlist","interval_secs":60,"items":[
            {"id":"a","title":"A","source_path":"C:/a.mp4","entry_path":"C:/a.mp4","kind":"video"},
            {"id":"b","title":"B","source_path":"C:/b","entry_path":"C:/b/index.html","kind":"web"}
        ]}"#;
        match parse_line(line).unwrap() {
            HostAction::SetPlaylist {
                items,
                interval_secs,
            } => {
                assert_eq!(interval_secs, 60);
                assert_eq!(items.len(), 2);
                assert_eq!(items[1].id, "b");
            }
            other => panic!("unexpected {other:?}"),
        }
        // 缺字段时容忍为取消轮换，而不是整条命令失败。
        match parse_line("{\"cmd\":\"set_playlist\"}").unwrap() {
            HostAction::SetPlaylist {
                items,
                interval_secs,
            } => {
                assert!(items.is_empty());
                assert_eq!(interval_secs, 0);
            }
            other => panic!("unexpected {other:?}"),
        }
    }

    #[test]
    fn parses_apply_taskbar_theme() {
        assert_eq!(
            parse_line("{\"cmd\":\"apply_taskbar_theme\",\"mode\":\"acrylic\",\"opacity\":0.6}")
                .unwrap(),
            HostAction::ApplyTaskbarTheme {
                mode: "acrylic".to_string(),
                opacity: 0.6,
            }
        );
        // opacity 缺省为不透明。
        assert_eq!(
            parse_line("{\"cmd\":\"apply_taskbar_theme\",\"mode\":\"clear\"}").unwrap(),
            HostAction::ApplyTaskbarTheme {
                mode: "clear".to_string(),
                opacity: 1.0,
            }
        );
    }
}
