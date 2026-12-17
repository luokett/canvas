use std::path::PathBuf;

use serde::{Deserialize, Serialize};
use thiserror::Error;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "snake_case")]
pub enum WallpaperKind {
    Image,
    Video,
    Scene,
    Web,
    ProjectPreview,
    #[default]
    Unsupported,
}

fn default_project() -> serde_json::Value {
    serde_json::Value::Null
}

fn default_scale() -> f64 {
    1.0
}

fn default_playback_rate() -> f64 {
    1.0
}

fn default_web_audio_volume() -> f64 {
    -1.0
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
#[serde(default)]
pub struct WallpaperItem {
    pub id: String,
    pub title: String,
    pub source_path: PathBuf,
    pub entry_path: PathBuf,
    pub preview_path: Option<PathBuf>,
    pub kind: WallpaperKind,
    #[serde(default = "default_project")]
    pub project: serde_json::Value,
    pub scene_properties: serde_json::Map<String, serde_json::Value>,
    #[serde(default = "default_scale")]
    pub scale: f64,
    pub offset_x: f64,
    pub offset_y: f64,
    #[serde(default = "default_playback_rate")]
    pub playback_rate: f64,
    #[serde(default = "default_web_audio_volume")]
    pub web_audio_volume: f64,
    pub web_audio_muted: bool,
}

impl Default for WallpaperItem {
    fn default() -> Self {
        Self {
            id: String::new(),
            title: String::new(),
            source_path: PathBuf::new(),
            entry_path: PathBuf::new(),
            preview_path: None,
            kind: WallpaperKind::Unsupported,
            project: serde_json::Value::Null,
            scene_properties: serde_json::Map::new(),
            scale: default_scale(),
            offset_x: 0.0,
            offset_y: 0.0,
            playback_rate: default_playback_rate(),
            web_audio_volume: default_web_audio_volume(),
            web_audio_muted: false,
        }
    }
}

pub fn kind_label(kind: WallpaperKind) -> &'static str {
    match kind {
        WallpaperKind::Image => "图片",
        WallpaperKind::Video => "视频",
        WallpaperKind::Scene => "Wallpaper Engine 场景",
        WallpaperKind::Web => "网页壁纸",
        WallpaperKind::ProjectPreview => "Wallpaper Engine 项目预览",
        WallpaperKind::Unsupported => "不支持",
    }
}

#[derive(Debug, Error)]
pub enum CoreError {
    #[error("I/O 错误：{0}")]
    Io(#[from] std::io::Error),
    #[error("JSON 错误：{0}")]
    Json(#[from] serde_json::Error),
    #[error("无效的壁纸包：{0}")]
    InvalidPackage(String),
    #[error("不支持的内容：{0}")]
    Unsupported(String),
    #[error("未找到：{0}")]
    NotFound(String),
    #[error("网络错误：{0}")]
    Network(String),
}

pub type Result<T> = std::result::Result<T, CoreError>;
