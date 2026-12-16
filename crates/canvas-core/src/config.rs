use crate::types::Result;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

fn default_true() -> bool {
    true
}

fn default_fps_cap() -> u32 {
    30
}

fn default_volume() -> f64 {
    0.0
}

/// 应用配置。所有字段带 serde default，旧版本配置 JSON 可平滑升级。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Config {
    #[serde(default)]
    pub current_wallpaper_id: Option<String>,
    #[serde(default = "default_true")]
    pub pause_on_fullscreen: bool,
    #[serde(default = "default_true")]
    pub pause_on_battery: bool,
    #[serde(default = "default_true")]
    pub pause_on_lock: bool,
    #[serde(default = "default_fps_cap")]
    pub fps_cap: u32,
    #[serde(default = "default_true")]
    pub muted: bool,
    #[serde(default = "default_volume")]
    pub volume: f64,
    #[serde(default)]
    pub autostart: bool,
    #[serde(default)]
    pub library_path: Option<PathBuf>,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            current_wallpaper_id: None,
            pause_on_fullscreen: true,
            pause_on_battery: true,
            pause_on_lock: true,
            fps_cap: default_fps_cap(),
            muted: default_true(),
            volume: default_volume(),
            autostart: false,
            library_path: None,
        }
    }
}

impl Config {
    /// 读取配置；文件不存在或为空时返回默认配置。
    pub fn load(path: &Path) -> Result<Self> {
        if !path.exists() {
            return Ok(Self::default());
        }
        let text = fs::read_to_string(path)?;
        if text.trim().is_empty() {
            return Ok(Self::default());
        }
        let cfg = serde_json::from_str(&text)?;
        Ok(cfg)
    }

    /// 原子写入：先写 `.tmp` 再 rename 覆盖，避免崩溃留下半截配置。
    pub fn save(&self, path: &Path) -> Result<()> {
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)?;
            }
        }
        let json = serde_json::to_string_pretty(self)?;
        let tmp = tmp_path(path);
        fs::write(&tmp, json)?;
        fs::rename(&tmp, path)?;
        Ok(())
    }

    /// 默认配置路径：
    /// 1. 环境变量 `CANVAS_DATA_DIR` 优先；
    /// 2. Windows: `%APPDATA%/Canvas/config.json`；
    /// 3. 非 Windows: `$HOME/.local/share/canvas/config.json`；
    /// 4. 环境变量缺失时回退到系统临时目录，保证总能返回一个可用路径。
    pub fn default_path() -> PathBuf {
        if let Some(dir) = std::env::var_os("CANVAS_DATA_DIR") {
            if !dir.is_empty() {
                return PathBuf::from(dir).join("config.json");
            }
        }
        let base = if cfg!(windows) {
            std::env::var_os("APPDATA")
                .filter(|v| !v.is_empty())
                .map(PathBuf::from)
                .map(|p| p.join("Canvas"))
                .unwrap_or_else(|| std::env::temp_dir().join("Canvas"))
        } else {
            std::env::var_os("HOME")
                .filter(|v| !v.is_empty())
                .map(PathBuf::from)
                .map(|p| p.join(".local").join("share").join("canvas"))
                .unwrap_or_else(|| std::env::temp_dir().join("canvas"))
        };
        base.join("config.json")
    }
}

fn tmp_path(path: &Path) -> PathBuf {
    let mut os = path.as_os_str().to_os_string();
    os.push(".tmp");
    PathBuf::from(os)
}

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::tempdir;

    #[test]
    fn defaults_are_sane() {
        let cfg = Config::default();
        assert!(cfg.current_wallpaper_id.is_none());
        assert!(cfg.pause_on_fullscreen);
        assert!(cfg.pause_on_battery);
        assert!(cfg.pause_on_lock);
        assert_eq!(cfg.fps_cap, 30);
        assert!(cfg.muted);
        assert_eq!(cfg.volume, 0.0);
        assert!(!cfg.autostart);
        assert!(cfg.library_path.is_none());
    }

    #[test]
    fn round_trip_load_save() {
        let dir = tempdir().expect("tempdir");
        let path = dir.path().join("config.json");

        // 文件不存在 -> 默认值
        let loaded = Config::load(&path).expect("load default");
        assert_eq!(loaded, Config::default());

        // 修改后保存再加载
        let mut cfg = loaded;
        cfg.current_wallpaper_id = Some("deadbeef".into());
        cfg.fps_cap = 60;
        cfg.volume = 0.5;
        cfg.muted = false;
        cfg.autostart = true;
        cfg.library_path = Some(dir.path().join("library.json"));
        cfg.save(&path).expect("save");

        let reloaded = Config::load(&path).expect("reload");
        assert_eq!(reloaded, cfg);
    }

    #[test]
    fn lenient_against_partial_json() {
        let dir = tempdir().expect("tempdir");
        let path = dir.path().join("config.json");
        // 旧版本只写了部分字段，其余应使用默认值
        fs::write(&path, r#"{"fps_cap": 24}"#).expect("write partial");
        let cfg = Config::load(&path).expect("load partial");
        assert_eq!(cfg.fps_cap, 24);
        assert!(cfg.pause_on_fullscreen);
        assert!(cfg.muted);
        assert!(cfg.current_wallpaper_id.is_none());
    }
}
