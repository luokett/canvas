use std::{
    collections::HashMap,
    fs::File,
    io::{Read, Seek, SeekFrom},
    path::{Path, PathBuf},
};

use crate::types::{CoreError, Result};

const MAGIC: &[u8; 8] = b"PKGV0021";
const MAX_ENTRY_COUNT: u32 = 100_000;
const MAX_NAME_LENGTH: u32 = 32_768;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Entry {
    pub offset: u64,
    pub size: u64,
}

#[derive(Debug)]
pub struct ScenePackage {
    path: PathBuf,
    data_offset: u64,
    entries: HashMap<String, Entry>,
}

impl ScenePackage {
    /// 只读取包目录，不把资源整体载入内存，降低打开大型场景包时的内存占用。
    pub fn open(path: &Path) -> Result<Self> {
        let mut file = File::open(path)?;
        let file_len = file.metadata()?.len();

        let package_version = read_u32(&mut file, path)?;
        if package_version == 0 {
            return Err(invalid_package(path, "package_version 不能为 0"));
        }

        let mut magic = [0_u8; 8];
        file.read_exact(&mut magic)?;
        if &magic != MAGIC {
            return Err(invalid_package(path, "magic 不是 PKGV0021"));
        }

        let entry_count = read_u32(&mut file, path)?;
        if !(1..=MAX_ENTRY_COUNT).contains(&entry_count) {
            return Err(invalid_package(
                path,
                format!("条目数 {entry_count} 超出允许范围"),
            ));
        }

        let mut entries = HashMap::with_capacity(entry_count as usize);
        for _ in 0..entry_count {
            let name_len = read_u32(&mut file, path)?;
            if !(1..=MAX_NAME_LENGTH).contains(&name_len) {
                return Err(invalid_package(
                    path,
                    format!("条目名长度 {name_len} 超出允许范围"),
                ));
            }

            let mut name_bytes = vec![0_u8; name_len as usize];
            file.read_exact(&mut name_bytes)?;
            let name = String::from_utf8(name_bytes).map_err(|_| {
                invalid_package(path, "条目名不是有效 UTF-8")
            })?;

            let offset = u64::from(read_u32(&mut file, path)?);
            let size = u64::from(read_u32(&mut file, path)?);
            entries.insert(name, Entry { offset, size });
        }

        let data_offset = file.stream_position()?;
        for (name, entry) in &entries {
            let end = data_offset
                .checked_add(entry.offset)
                .and_then(|start| start.checked_add(entry.size))
                .ok_or_else(|| {
                    invalid_package(path, format!("条目 {name:?} 的偏移溢出"))
                })?;
            if end > file_len {
                return Err(invalid_package(
                    path,
                    format!("条目 {name:?} 超出文件末尾"),
                ));
            }
        }

        Ok(Self {
            path: path.to_path_buf(),
            data_offset,
            entries,
        })
    }

    pub fn file_names(&self) -> Vec<&str> {
        self.entries.keys().map(String::as_str).collect()
    }

    pub fn contains(&self, name: &str) -> bool {
        self.entries.contains_key(name)
    }

    /// 每次仅 seek 并读取请求的资源，避免常驻整个 pkg 数据区。
    pub fn read_file(&self, name: &str) -> Result<Vec<u8>> {
        let entry = self.entries.get(name).ok_or_else(|| {
            CoreError::NotFound(format!(
                "包 {} 中不存在条目 {name:?}",
                self.path.display()
            ))
        })?;
        let size = usize::try_from(entry.size).map_err(|_| {
            invalid_package(&self.path, format!("条目 {name:?} 过大，无法寻址"))
        })?;
        let absolute_offset = self
            .data_offset
            .checked_add(entry.offset)
            .ok_or_else(|| invalid_package(&self.path, "资源偏移溢出"))?;

        let mut file = File::open(&self.path)?;
        file.seek(SeekFrom::Start(absolute_offset))?;
        let mut data = vec![0_u8; size];
        file.read_exact(&mut data)?;
        Ok(data)
    }

    pub fn scene_json(&self) -> Result<Vec<u8>> {
        self.read_file("scene.json")
    }
}

fn read_u32(file: &mut File, path: &Path) -> Result<u32> {
    let mut bytes = [0_u8; 4];
    file.read_exact(&mut bytes).map_err(|error| {
        if error.kind() == std::io::ErrorKind::UnexpectedEof {
            invalid_package(path, "包头或目录被截断")
        } else {
            CoreError::Io(error)
        }
    })?;
    Ok(u32::from_le_bytes(bytes))
}

fn invalid_package(path: &Path, message: impl AsRef<str>) -> CoreError {
    CoreError::InvalidPackage(format!("{}：{}", path.display(), message.as_ref()))
}

#[cfg(test)]
mod tests {
    use std::io::Write;

    use tempfile::NamedTempFile;

    use super::*;

    const SCENE_JSON: &[u8] = br#"{"type":"scene"}"#;
    const TEXT: &[u8] = b"hello";

    fn package_bytes() -> Vec<u8> {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&1_u32.to_le_bytes());
        bytes.extend_from_slice(MAGIC);
        bytes.extend_from_slice(&2_u32.to_le_bytes());

        bytes.extend_from_slice(&10_u32.to_le_bytes());
        bytes.extend_from_slice(b"scene.json");
        bytes.extend_from_slice(&0_u32.to_le_bytes());
        bytes.extend_from_slice(&(SCENE_JSON.len() as u32).to_le_bytes());

        bytes.extend_from_slice(&5_u32.to_le_bytes());
        bytes.extend_from_slice(b"a.txt");
        bytes.extend_from_slice(&(SCENE_JSON.len() as u32).to_le_bytes());
        bytes.extend_from_slice(&(TEXT.len() as u32).to_le_bytes());

        bytes.extend_from_slice(SCENE_JSON);
        bytes.extend_from_slice(TEXT);
        bytes
    }

    fn write_package(bytes: &[u8]) -> NamedTempFile {
        let mut file = NamedTempFile::new().unwrap();
        file.write_all(bytes).unwrap();
        file.flush().unwrap();
        file
    }

    #[test]
    fn reads_directory_and_files_on_demand() {
        let file = write_package(&package_bytes());
        let package = ScenePackage::open(file.path()).unwrap();

        let mut names = package.file_names();
        names.sort_unstable();
        assert_eq!(names, vec!["a.txt", "scene.json"]);
        assert!(package.contains("a.txt"));
        assert_eq!(package.read_file("a.txt").unwrap(), TEXT);
        assert_eq!(package.scene_json().unwrap(), SCENE_JSON);
    }

    #[test]
    fn rejects_bad_magic() {
        let mut bytes = package_bytes();
        bytes[4..12].copy_from_slice(b"PKGV0000");
        let file = write_package(&bytes);

        assert!(matches!(
            ScenePackage::open(file.path()),
            Err(CoreError::InvalidPackage(_))
        ));
    }

    #[test]
    fn rejects_out_of_bounds_entry() {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&1_u32.to_le_bytes());
        bytes.extend_from_slice(MAGIC);
        bytes.extend_from_slice(&1_u32.to_le_bytes());
        bytes.extend_from_slice(&10_u32.to_le_bytes());
        bytes.extend_from_slice(b"scene.json");
        bytes.extend_from_slice(&0_u32.to_le_bytes());
        bytes.extend_from_slice(&u32::MAX.to_le_bytes());
        let file = write_package(&bytes);

        assert!(matches!(
            ScenePackage::open(file.path()),
            Err(CoreError::InvalidPackage(_))
        ));
    }
}
