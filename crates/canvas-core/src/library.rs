use crate::types::{Result, WallpaperItem};
use std::fs;
use std::path::{Path, PathBuf};

/// 壁纸库：以 JSON 数组持久化到磁盘。
///
/// 降开销设计：只保存元数据（不含缩略图/壁纸本体），写盘时先写同目录 `.tmp`
/// 再 rename 覆盖，避免进程崩溃时留下半截 JSON 导致库损坏。
pub struct Library {
    items: Vec<WallpaperItem>,
    path: PathBuf,
}

impl Library {
    /// 从磁盘加载壁纸库；文件不存在视为空库。
    pub fn load(path: &Path) -> Result<Self> {
        if !path.exists() {
            return Ok(Self {
                items: Vec::new(),
                path: path.to_path_buf(),
            });
        }
        let text = fs::read_to_string(path)?;
        if text.trim().is_empty() {
            return Ok(Self {
                items: Vec::new(),
                path: path.to_path_buf(),
            });
        }
        let items: Vec<WallpaperItem> = serde_json::from_str(&text)?;
        Ok(Self {
            items,
            path: path.to_path_buf(),
        })
    }

    /// 原子写入：写 `.tmp` 后 rename 覆盖。
    pub fn save(&self) -> Result<()> {
        if let Some(parent) = self.path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)?;
            }
        }
        let json = serde_json::to_string_pretty(&self.items)?;
        let tmp = tmp_path(&self.path);
        fs::write(&tmp, json)?;
        fs::rename(&tmp, &self.path)?;
        Ok(())
    }

    pub fn items(&self) -> &[WallpaperItem] {
        &self.items
    }

    /// 同 id 替换，否则追加；随后自动落盘。
    pub fn add_or_update(&mut self, item: WallpaperItem) -> Result<()> {
        if let Some(pos) = self.items.iter().position(|it| it.id == item.id) {
            self.items[pos] = item;
        } else {
            self.items.push(item);
        }
        self.save()
    }

    /// 批量 add_or_update，只落盘一次（批量导入用，避免逐条写盘）。
    pub fn add_or_update_many(&mut self, items: Vec<WallpaperItem>) -> Result<()> {
        if items.is_empty() {
            return Ok(());
        }
        for item in items {
            if let Some(pos) = self.items.iter().position(|it| it.id == item.id) {
                self.items[pos] = item;
            } else {
                self.items.push(item);
            }
        }
        self.save()
    }

    /// 删除指定 id；返回是否真的删除了条目。
    pub fn remove(&mut self, id: &str) -> Result<bool> {
        let before = self.items.len();
        self.items.retain(|it| it.id != id);
        let removed = self.items.len() != before;
        if removed {
            self.save()?;
        }
        Ok(removed)
    }

    pub fn get(&self, id: &str) -> Option<&WallpaperItem> {
        self.items.iter().find(|it| it.id == id)
    }

    /// 判定库中是否已存在"同内容"条目：同 kind、entry_path 文件名相同且文件大小相同。
    /// 任一边取不到文件大小时返回 false（宁可不判重，也不误判）。
    pub fn contains_same_content(&self, item: &WallpaperItem) -> bool {
        let Some(item_name) = item.entry_path.file_name() else {
            return false;
        };
        let Some(item_size) = file_len(&item.entry_path) else {
            return false;
        };
        self.items.iter().any(|existing| {
            if existing.kind != item.kind {
                return false;
            }
            let Some(existing_name) = existing.entry_path.file_name() else {
                return false;
            };
            if existing_name != item_name {
                return false;
            }
            matches!(file_len(&existing.entry_path), Some(size) if size == item_size)
        })
    }
}

fn tmp_path(path: &Path) -> PathBuf {
    let mut os = path.as_os_str().to_os_string();
    os.push(".tmp");
    PathBuf::from(os)
}

/// 读取文件大小；失败返回 None。
fn file_len(path: &Path) -> Option<u64> {
    fs::metadata(path).ok().map(|m| m.len())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use tempfile::tempdir;

    fn sample_item(id: &str, entry: &Path) -> WallpaperItem {
        let value = serde_json::json!({
            "id": id,
            "title": "T",
            "source_path": entry.to_string_lossy(),
            "entry_path": entry.to_string_lossy(),
            "kind": "image",
        });
        serde_json::from_value(value).expect("sample item json")
    }

    #[test]
    fn round_trip_add_remove() {
        let dir = tempdir().expect("tempdir");
        let lib_path = dir.path().join("library.json");
        let image = dir.path().join("a.jpg");
        fs::write(&image, b"data").expect("write image");

        // 不存在时为空库
        let mut lib = Library::load(&lib_path).expect("load empty");
        assert!(lib.items().is_empty());

        // 追加并自动落盘
        let item = sample_item("a", &image);
        lib.add_or_update(item).expect("add");
        assert_eq!(lib.items().len(), 1);
        assert_eq!(lib.get("a").map(|i| i.id.as_str()), Some("a"));

        // 重新加载验证持久化
        let reloaded = Library::load(&lib_path).expect("reload");
        assert_eq!(reloaded.items().len(), 1);
        assert_eq!(reloaded.items()[0].id, "a");

        // 同 id 替换而非追加
        let mut lib2 = Library::load(&lib_path).expect("reload2");
        let mut updated = sample_item("a", &image);
        updated.title = "Updated".into();
        lib2.add_or_update(updated).expect("update");
        assert_eq!(lib2.items().len(), 1);
        assert_eq!(lib2.get("a").expect("get a").title, "Updated");

        // 删除
        let mut lib3 = Library::load(&lib_path).expect("reload3");
        assert!(lib3.remove("a").expect("remove a"));
        assert!(!lib3.remove("missing").expect("remove missing"));
        assert!(Library::load(&lib_path)
            .expect("reload empty")
            .items()
            .is_empty());
    }

    #[test]
    fn same_content_detection() {
        let dir = tempdir().expect("tempdir");
        let lib_path = dir.path().join("library.json");
        let image = dir.path().join("wall.jpg");
        fs::write(&image, b"same-bytes").expect("write image");

        let mut lib = Library::load(&lib_path).expect("load empty");
        lib.add_or_update(sample_item("a", &image)).expect("add");

        // 同 kind、同名、同大小 -> 视为同内容
        assert!(lib.contains_same_content(&sample_item("b", &image)));

        // 不同大小 -> 不同内容（同名文件放子目录，避免覆盖原文件）
        let sub = dir.path().join("sub");
        fs::create_dir(&sub).expect("mkdir sub");
        let bigger = sub.join("wall.jpg");
        fs::write(&bigger, b"same-bytes-but-longer").expect("write bigger");
        assert!(!lib.contains_same_content(&sample_item("c", &bigger)));

        // 文件不存在 -> false
        let missing = dir.path().join("wall.jpg.missing");
        assert!(!lib.contains_same_content(&sample_item("d", &missing)));
    }
}
