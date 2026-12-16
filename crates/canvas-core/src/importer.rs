use std::{
    fs,
    path::{Path, PathBuf},
};

use serde_json::Value;

use crate::types::{CoreError, Result, WallpaperItem, WallpaperKind};

pub fn is_supported_file(path: &Path) -> bool {
    if path
        .file_name()
        .and_then(|name| name.to_str())
        .is_some_and(|name| name.eq_ignore_ascii_case("scene.pkg"))
    {
        return true;
    }

    let Some(extension) = path.extension().and_then(|value| value.to_str()) else {
        return false;
    };
    let extension = extension.to_ascii_lowercase();
    matches!(
        extension.as_str(),
        "jpg"
            | "jpeg"
            | "png"
            | "bmp"
            | "webp"
            | "gif"
            | "mp4"
            | "webm"
            | "mkv"
            | "avi"
            | "mov"
            | "wmv"
            | "html"
            | "htm"
    )
}

pub fn import_path(path: &Path) -> Result<WallpaperItem> {
    if path.is_file() {
        import_plain_file(path)
    } else if path.is_dir() {
        import_directory(path)
    } else if path.exists() {
        Err(CoreError::Unsupported(format!(
            "{} 既不是普通文件也不是目录",
            path.display()
        )))
    } else {
        Err(CoreError::NotFound(format!(
            "导入路径 {} 不存在",
            path.display()
        )))
    }
}

fn import_plain_file(path: &Path) -> Result<WallpaperItem> {
    if !is_supported_file(path) {
        return Err(CoreError::Unsupported(format!(
            "不支持的文件类型：{}",
            path.display()
        )));
    }

    let is_scene_package = path
        .file_name()
        .and_then(|name| name.to_str())
        .is_some_and(|name| name.eq_ignore_ascii_case("scene.pkg"));
    let extension = path
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase();

    let kind = if is_scene_package {
        WallpaperKind::Scene
    } else {
        match extension.as_str() {
            "jpg" | "jpeg" | "png" | "bmp" | "webp" | "gif" => WallpaperKind::Image,
            "mp4" | "webm" | "mkv" | "avi" | "mov" | "wmv" => WallpaperKind::Video,
            "html" | "htm" => WallpaperKind::Web,
            _ => WallpaperKind::Unsupported,
        }
    };
    if kind == WallpaperKind::Unsupported {
        return Err(CoreError::Unsupported(format!(
            "不支持的文件类型：{}",
            path.display()
        )));
    }

    let preview_path = (kind == WallpaperKind::Image).then(|| path.to_path_buf());
    Ok(new_item(
        path,
        path.to_path_buf(),
        file_title(path),
        preview_path,
        kind,
        Value::Null,
    ))
}

fn import_directory(path: &Path) -> Result<WallpaperItem> {
    let project_path = path.join("project.json");
    let scene_package = path.join("scene.pkg");

    if !project_path.is_file() {
        if scene_package.is_file() {
            return Ok(new_item(
                path,
                scene_package,
                directory_title(path),
                None,
                WallpaperKind::Scene,
                Value::Null,
            ));
        }
        return Err(CoreError::Unsupported(format!(
            "目录 {} 中既没有 project.json 也没有 scene.pkg",
            path.display()
        )));
    }

    let project_bytes = fs::read(&project_path)?;
    let project: Value = serde_json::from_slice(&project_bytes)?;
    let project_type = project
        .get("type")
        .and_then(Value::as_str)
        .unwrap_or_default()
        .trim()
        .to_ascii_lowercase();
    let title = project
        .get("title")
        .and_then(Value::as_str)
        .filter(|title| !title.trim().is_empty())
        .map(ToOwned::to_owned)
        .unwrap_or_else(|| directory_title(path));
    let preview_path = existing_project_file(path, project.get("preview"));

    let (kind, entry_path) = match project_type.as_str() {
        "scene" if scene_package.is_file() => (WallpaperKind::Scene, scene_package),
        "video" => (
            WallpaperKind::Video,
            required_project_file(path, &project, "video")?,
        ),
        "web" => (
            WallpaperKind::Web,
            required_project_file(path, &project, "web")?,
        ),
        "image" => (
            WallpaperKind::Image,
            required_project_file(path, &project, "image")?,
        ),
        _ => {
            if let Some(preview) = preview_path.clone() {
                (WallpaperKind::ProjectPreview, preview)
            } else {
                return Err(CoreError::Unsupported(format!(
                    "项目 {} 的类型 {project_type:?} 不受支持，且没有可用预览",
                    project_path.display()
                )));
            }
        }
    };

    Ok(new_item(
        path,
        entry_path,
        title,
        preview_path,
        kind,
        project,
    ))
}

fn required_project_file(
    directory: &Path,
    project: &Value,
    project_type: &str,
) -> Result<PathBuf> {
    existing_project_file(directory, project.get("file")).ok_or_else(|| {
        CoreError::Unsupported(format!(
            "{project_type} 项目 {} 的 file 字段缺失或文件不存在",
            directory.display()
        ))
    })
}

fn existing_project_file(directory: &Path, value: Option<&Value>) -> Option<PathBuf> {
    let relative = value?.as_str()?;
    if relative.is_empty() {
        return None;
    }
    let path = directory.join(relative);
    path.is_file().then_some(path)
}

fn new_item(
    source_path: &Path,
    entry_path: PathBuf,
    title: String,
    preview_path: Option<PathBuf>,
    kind: WallpaperKind,
    project: Value,
) -> WallpaperItem {
    WallpaperItem {
        id: wallpaper_id(source_path),
        title,
        source_path: source_path.to_path_buf(),
        entry_path,
        preview_path,
        kind,
        project,
        ..WallpaperItem::default()
    }
}

fn wallpaper_id(path: &Path) -> String {
    // 优先使用 canonicalize 消除相对路径和 `.` 等差异；失败时仍保持稳定 ID。
    let normalized = path
        .canonicalize()
        .unwrap_or_else(|_| path.to_path_buf());
    let normalized = normalized.to_string_lossy();
    format!("{:016x}", fnv1a(normalized.as_bytes()))
}

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf29ce484222325_u64;
    for byte in bytes {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x100000001b3);
    }
    hash
}

fn file_title(path: &Path) -> String {
    path.file_stem()
        .map(|stem| stem.to_string_lossy().into_owned())
        .filter(|title| !title.is_empty())
        .unwrap_or_else(|| "未命名壁纸".to_owned())
}

fn directory_title(path: &Path) -> String {
    path.file_name()
        .map(|name| name.to_string_lossy().into_owned())
        .filter(|title| !title.is_empty())
        .unwrap_or_else(|| "未命名壁纸".to_owned())
}

#[cfg(test)]
mod tests {
    use std::io::Write;

    use tempfile::tempdir;

    use super::*;

    #[test]
    fn imports_wallpaper_engine_scene_project() {
        let directory = tempdir().unwrap();
        let project = directory.path().join("project.json");
        fs::write(
            project,
            r#"{"title":"测试场景","type":"scene","preview":"preview.jpg"}"#,
        )
        .unwrap();
        fs::write(directory.path().join("scene.pkg"), b"test package").unwrap();
        fs::write(directory.path().join("preview.jpg"), b"preview").unwrap();

        let item = import_path(directory.path()).unwrap();
        assert_eq!(item.kind, WallpaperKind::Scene);
        assert_eq!(item.title, "测试场景");
        assert_eq!(item.id.len(), 16);
        assert!(item.entry_path.ends_with("scene.pkg"));
        assert!(item.preview_path.unwrap().ends_with("preview.jpg"));
    }

    #[test]
    fn imports_mp4_as_video() {
        let directory = tempdir().unwrap();
        let path = directory.path().join("demo.MP4");
        let mut file = fs::File::create(&path).unwrap();
        file.write_all(b"video").unwrap();

        let item = import_path(&path).unwrap();
        assert_eq!(item.kind, WallpaperKind::Video);
        assert_eq!(item.title, "demo");
        assert_eq!(item.entry_path, path);
        assert_eq!(item.preview_path, None);
    }

    #[test]
    fn rejects_unsupported_extension() {
        let directory = tempdir().unwrap();
        let path = directory.path().join("notes.txt");
        fs::write(&path, b"notes").unwrap();

        assert!(matches!(
            import_path(&path),
            Err(CoreError::Unsupported(_))
        ));
    }
}
