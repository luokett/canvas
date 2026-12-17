use std::{
    fs,
    path::{Path, PathBuf},
};

use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::types::{CoreError, Result, WallpaperItem, WallpaperKind};

/// 封面/预览图扩展名（按优先顺序）。
const PREVIEW_EXTENSIONS: [&str; 6] = ["jpg", "jpeg", "png", "webp", "bmp", "gif"];

/// 文件夹递归扫描的最大深度，防止误选根目录时无限下钻。
const MAX_SCAN_DEPTH: usize = 10;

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

    // 图片本身即预览；视频/网页/scene.pkg 找同名封面或同目录 preview.*
    let preview_path = if kind == WallpaperKind::Image {
        Some(path.to_path_buf())
    } else {
        sibling_cover(path).or_else(|| {
            path.parent()
                .and_then(|dir| find_named_preview(dir))
                .filter(|_| is_scene_package)
        })
    };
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
                find_named_preview(path),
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
    // WE 项目预览：优先 project.json 的 preview 字段，缺失/失效时
    // 回退到目录下的 preview.*（工坊包常见布局）。
    let preview_path =
        existing_project_file(path, project.get("preview")).or_else(|| find_named_preview(path));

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

fn required_project_file(directory: &Path, project: &Value, project_type: &str) -> Result<PathBuf> {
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
    let normalized = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());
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

/// 批量导入中单个候选的逐项结果。成功：`item` 有值且 `error` 为空；
/// 重复（与库中已有或本批先导入的同 id / 同内容）：`skipped_duplicate`
/// 为 true，`item` 仍给出解析结果供界面展示标题，但调用方不应入库；
/// 失败：`error` 有值。
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ImportResult {
    /// 该结果对应的源路径（文件或 WE 项目目录）。
    pub source: PathBuf,
    pub item: Option<WallpaperItem>,
    pub error: Option<String>,
    pub skipped_duplicate: bool,
}

impl ImportResult {
    fn ok(source: PathBuf, item: WallpaperItem) -> Self {
        Self {
            source,
            item: Some(item),
            error: None,
            skipped_duplicate: false,
        }
    }

    fn duplicate(source: PathBuf, item: WallpaperItem) -> Self {
        Self {
            source,
            item: Some(item),
            error: None,
            skipped_duplicate: true,
        }
    }

    fn failed(source: PathBuf, error: String) -> Self {
        Self {
            source,
            item: None,
            error: Some(error),
            skipped_duplicate: false,
        }
    }
}

/// 目录是否为 Wallpaper Engine 项目目录（含 project.json 或 scene.pkg）。
pub fn is_we_project_dir(path: &Path) -> bool {
    path.is_dir() && (path.join("project.json").is_file() || path.join("scene.pkg").is_file())
}

/// 递归扫描文件夹，返回可导入候选路径（排序稳定）：
/// - WE 项目目录整体作为一个候选，不再下钻（避免把项目内部素材当壁纸）；
/// - 支持格式的文件逐个成为候选；
/// - 与同目录视频/网页同名的图片视为封面，不单独导入；
/// - 隐藏目录（`.` 开头）与符号链接目录不下钻，深度上限
///   [`MAX_SCAN_DEPTH`]。
pub fn scan_folder(path: &Path) -> Result<Vec<PathBuf>> {
    if !path.is_dir() {
        return Err(CoreError::NotFound(format!(
            "扫描路径 {} 不是目录",
            path.display()
        )));
    }
    let mut out = Vec::new();
    scan_dir(path, 0, &mut out);
    out.sort();
    Ok(out)
}

fn scan_dir(dir: &Path, depth: usize, out: &mut Vec<PathBuf>) {
    if is_we_project_dir(dir) {
        out.push(dir.to_path_buf());
        return;
    }
    if depth >= MAX_SCAN_DEPTH {
        return;
    }
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    let mut entries: Vec<PathBuf> = entries.flatten().map(|e| e.path()).collect();
    entries.sort();

    // 同目录非图片壁纸的 stem 集合：同名图片是它们的封面，跳过。
    let cover_stems: Vec<String> = entries
        .iter()
        .filter(|p| p.is_file() && is_supported_file(p) && !is_image_file(p))
        .filter_map(|p| p.file_stem().map(|s| s.to_string_lossy().to_lowercase()))
        .collect();

    for entry in entries {
        let Ok(file_type) = entry.symlink_metadata().map(|m| m.file_type()) else {
            continue;
        };
        if file_type.is_dir() {
            let hidden = entry
                .file_name()
                .and_then(|n| n.to_str())
                .is_some_and(|n| n.starts_with('.'));
            if !hidden {
                scan_dir(&entry, depth + 1, out);
            }
        } else if entry.is_file() && is_supported_file(&entry) {
            if is_image_file(&entry) {
                let stem = entry
                    .file_stem()
                    .map(|s| s.to_string_lossy().to_lowercase())
                    .unwrap_or_default();
                if cover_stems.contains(&stem) {
                    continue;
                }
            }
            out.push(entry);
        }
    }
}

fn is_image_file(path: &Path) -> bool {
    path.extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| PREVIEW_EXTENSIONS.contains(&e.to_ascii_lowercase().as_str()))
}

/// 批量导入多个路径：文件直接导入；文件夹递归扫描（WE 项目目录整体
/// 识别）；与 `existing`（库中已有）及本批先成功项去重（同 id 或
/// 同 kind+入口文件名+文件大小）。逐项返回结果，单项失败不中断整批。
pub fn import_paths(paths: &[PathBuf], existing: &[WallpaperItem]) -> Vec<ImportResult> {
    let mut seen: Vec<WallpaperItem> = existing.to_vec();
    let mut results = Vec::new();

    for path in paths {
        if path.is_dir() && !is_we_project_dir(path) {
            match scan_folder(path) {
                Ok(candidates) if candidates.is_empty() => results.push(ImportResult::failed(
                    path.clone(),
                    format!("文件夹 {} 中没有可导入的壁纸", path.display()),
                )),
                Ok(candidates) => {
                    for candidate in candidates {
                        results.push(import_one(&candidate, &mut seen));
                    }
                }
                Err(e) => results.push(ImportResult::failed(path.clone(), e.to_string())),
            }
        } else {
            results.push(import_one(path, &mut seen));
        }
    }
    results
}

fn import_one(path: &Path, seen: &mut Vec<WallpaperItem>) -> ImportResult {
    match import_path(path) {
        Ok(item) => {
            if seen.iter().any(|other| is_duplicate(other, &item)) {
                ImportResult::duplicate(path.to_path_buf(), item)
            } else {
                seen.push(item.clone());
                ImportResult::ok(path.to_path_buf(), item)
            }
        }
        Err(e) => ImportResult::failed(path.to_path_buf(), e.to_string()),
    }
}

/// 同 id（同源路径）或同内容（同 kind、入口同名、同大小）即重复，
/// 与 `Library::contains_same_content` 口径一致。
fn is_duplicate(a: &WallpaperItem, b: &WallpaperItem) -> bool {
    if a.id == b.id {
        return true;
    }
    if a.kind != b.kind {
        return false;
    }
    let (Some(name_a), Some(name_b)) = (a.entry_path.file_name(), b.entry_path.file_name()) else {
        return false;
    };
    if name_a != name_b {
        return false;
    }
    let size = |p: &Path| fs::metadata(p).ok().map(|m| m.len());
    matches!((size(&a.entry_path), size(&b.entry_path)), (Some(x), Some(y)) if x == y)
}

/// 为任意已导入源路径提取预览图：WE 项目目录取 project.json 的
/// preview 或目录下 preview.*；图片取本身；视频/网页取同名封面。
pub fn preview_for(path: &Path) -> Option<PathBuf> {
    if path.is_dir() {
        let project_path = path.join("project.json");
        if let Ok(bytes) = fs::read(&project_path) {
            if let Ok(project) = serde_json::from_slice::<Value>(&bytes) {
                if let Some(preview) = existing_project_file(path, project.get("preview")) {
                    return Some(preview);
                }
            }
        }
        return find_named_preview(path);
    }
    if is_image_file(path) {
        return path.is_file().then(|| path.to_path_buf());
    }
    sibling_cover(path)
}

/// 与文件同目录、同 stem 的封面图（如 demo.mp4 旁的 demo.jpg）。
fn sibling_cover(path: &Path) -> Option<PathBuf> {
    let stem = path.file_stem()?.to_string_lossy().into_owned();
    let dir = path.parent()?;
    find_preview_named(dir, &stem)
}

/// 目录下名为 preview.* 的预览图。
fn find_named_preview(dir: &Path) -> Option<PathBuf> {
    find_preview_named(dir, "preview")
}

fn find_preview_named(dir: &Path, stem: &str) -> Option<PathBuf> {
    // 先按优先扩展名精确拼名，再大小写不敏感地扫一遍目录兜底
    // （Windows 文件系统大小写不敏感，Linux 联调时也能命中 Preview.JPG）。
    for ext in PREVIEW_EXTENSIONS {
        let candidate = dir.join(format!("{stem}.{ext}"));
        if candidate.is_file() {
            return Some(candidate);
        }
    }
    let entries = fs::read_dir(dir).ok()?;
    for entry in entries.flatten() {
        let path = entry.path();
        if !path.is_file() || !is_image_file(&path) {
            continue;
        }
        if path
            .file_stem()
            .is_some_and(|s| s.to_string_lossy().eq_ignore_ascii_case(stem))
        {
            return Some(path);
        }
    }
    None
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

        assert!(matches!(import_path(&path), Err(CoreError::Unsupported(_))));
    }

    #[test]
    fn video_picks_same_stem_cover() {
        let directory = tempdir().unwrap();
        let video = directory.path().join("demo.mp4");
        fs::write(&video, b"video").unwrap();
        fs::write(directory.path().join("demo.jpg"), b"cover").unwrap();

        let item = import_path(&video).unwrap();
        assert!(item.preview_path.unwrap().ends_with("demo.jpg"));
        assert!(preview_for(&video).unwrap().ends_with("demo.jpg"));
    }

    #[test]
    fn we_project_preview_falls_back_to_preview_file() {
        let directory = tempdir().unwrap();
        fs::write(
            directory.path().join("project.json"),
            r#"{"title":"无 preview 字段","type":"scene"}"#,
        )
        .unwrap();
        fs::write(directory.path().join("scene.pkg"), b"pkg").unwrap();
        fs::write(directory.path().join("preview.png"), b"preview").unwrap();

        let item = import_path(directory.path()).unwrap();
        assert!(item.preview_path.unwrap().ends_with("preview.png"));
    }

    #[test]
    fn scan_folder_recurses_and_treats_we_dir_as_one() {
        let directory = tempdir().unwrap();
        let root = directory.path();
        fs::write(root.join("a.jpg"), b"a").unwrap();
        fs::write(root.join("notes.txt"), b"ignore").unwrap();
        // 视频 + 同名封面：封面不单独出现
        fs::write(root.join("clip.mp4"), b"v").unwrap();
        fs::write(root.join("clip.jpg"), b"cover").unwrap();
        // 子目录里的图片
        let sub = root.join("sub");
        fs::create_dir(&sub).unwrap();
        fs::write(sub.join("b.png"), b"b").unwrap();
        // WE 项目目录：整体一个候选，内部素材不外泄
        let we = root.join("we-item");
        fs::create_dir(&we).unwrap();
        fs::write(
            we.join("project.json"),
            r#"{"title":"WE","type":"scene","preview":"preview.jpg"}"#,
        )
        .unwrap();
        fs::write(we.join("scene.pkg"), b"pkg").unwrap();
        fs::write(we.join("preview.jpg"), b"p").unwrap();
        fs::write(we.join("texture.png"), b"t").unwrap();

        let found = scan_folder(root).unwrap();
        assert_eq!(found.len(), 4, "found: {found:?}");
        assert!(found.contains(&root.join("a.jpg")));
        assert!(found.contains(&root.join("clip.mp4")));
        assert!(found.contains(&sub.join("b.png")));
        assert!(found.contains(&we));
    }

    #[test]
    fn import_paths_batch_dedup_and_per_item_errors() {
        let directory = tempdir().unwrap();
        let root = directory.path();
        let img = root.join("a.jpg");
        fs::write(&img, b"same-bytes").unwrap();
        // 同内容副本（同名同大小，不同目录）
        let sub = root.join("sub");
        fs::create_dir(&sub).unwrap();
        let copy = sub.join("a.jpg");
        fs::write(&copy, b"same-bytes").unwrap();
        let bad = root.join("notes.txt");
        fs::write(&bad, b"notes").unwrap();
        let missing = root.join("nope.mp4");

        let results = import_paths(&[img.clone(), copy, bad, missing, img.clone()], &[]);
        assert_eq!(results.len(), 5);
        assert!(results[0].item.is_some() && !results[0].skipped_duplicate);
        assert!(results[1].skipped_duplicate, "同内容副本应判重");
        assert!(results[2].error.is_some(), "不支持格式逐项报错");
        assert!(results[3].error.is_some(), "不存在路径逐项报错");
        assert!(results[4].skipped_duplicate, "同路径重复应判重");

        // 与库中已有去重
        let existing = vec![results[0].item.clone().unwrap()];
        let again = import_paths(std::slice::from_ref(&img), &existing);
        assert!(again[0].skipped_duplicate);
    }

    #[test]
    fn import_paths_folder_and_empty_folder() {
        let directory = tempdir().unwrap();
        let root = directory.path();
        fs::write(root.join("a.jpg"), b"a").unwrap();
        fs::write(root.join("b.mp4"), b"b").unwrap();

        let results = import_paths(&[root.to_path_buf()], &[]);
        assert_eq!(results.len(), 2);
        assert!(results
            .iter()
            .all(|r| r.item.is_some() && r.error.is_none()));

        let empty = tempdir().unwrap();
        let results = import_paths(&[empty.path().to_path_buf()], &[]);
        assert_eq!(results.len(), 1);
        assert!(results[0].error.is_some());
    }
}
