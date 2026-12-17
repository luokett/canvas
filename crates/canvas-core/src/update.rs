//! 更新检查：查 GitHub Releases 最新版并与当前版本比较。
//!
//! 对照原 C++ 版 `update/UpdateChecker.cpp`：
//! - 主路径走 REST 接口 `releases/latest`（带 User-Agent，否则 403）；
//! - 接口 404 = 仓库尚无任何 Release，与「已是最新」分开报告；
//! - 接口限流/不可达时回退到发布页探测：请求 `releases/latest`，
//!   GitHub 重定向到 `releases/tag/<tag>`，最终 URL 即最新版本，
//!   这条路不消耗 REST 配额。
//!
//! HTTP 用 ureq 阻塞调用（无 tokio 运行时负担）；调用方（Tauri 命令）
//! 应放到阻塞线程池执行，避免卡住界面线程。

use std::cmp::Ordering;
use std::time::Duration;

use serde::{Deserialize, Serialize};
use serde_json::Value;

use crate::types::{CoreError, Result};

const RELEASES_API: &str = "https://api.github.com/repos/luokett/canvas/releases/latest";
const RELEASES_PAGE: &str = "https://github.com/luokett/canvas/releases/latest";

/// 更新检查结果，字段来自 GitHub Releases 响应。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct UpdateInfo {
    pub has_update: bool,
    /// 当前运行版本（调用方传入，通常为 `env!("CARGO_PKG_VERSION")`）。
    pub current_version: String,
    /// 远端最新版本（已去掉 tag 的 v 前缀）；无 Release 时为空。
    pub latest_version: String,
    /// 安装包直链；Release 没有附件时退回发布页。
    pub download_url: String,
    /// GitHub 发布页。
    pub release_url: String,
    /// 发布说明（Markdown）；发布页探测路径拿不到，为空。
    pub changelog: String,
    /// 仓库还没有任何 Release（与「已是最新版」是两回事）。
    pub no_release_published: bool,
}

impl UpdateInfo {
    fn no_release(current_version: &str) -> Self {
        Self {
            has_update: false,
            current_version: current_version.to_owned(),
            latest_version: String::new(),
            download_url: RELEASES_PAGE.to_owned(),
            release_url: RELEASES_PAGE.to_owned(),
            changelog: String::new(),
            no_release_published: true,
        }
    }
}

/// 检查更新。`current_version` 为当前版本，如 `"0.1.0"`。
pub fn check_update(current_version: &str) -> Result<UpdateInfo> {
    let agent = ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(10))
        .timeout_read(Duration::from_secs(15))
        .timeout_write(Duration::from_secs(10))
        .build();
    let user_agent = format!("Canvas/{current_version}");

    match agent
        .get(RELEASES_API)
        .set("User-Agent", &user_agent)
        .set("Accept", "application/vnd.github+json")
        .set("X-GitHub-Api-Version", "2022-11-28")
        .call()
    {
        Ok(response) => {
            let release: Value = response
                .into_json()
                .map_err(|e| CoreError::Network(format!("解析 GitHub 响应失败：{e}")))?;
            parse_release(&release, current_version)
                .ok_or_else(|| CoreError::Network("GitHub 响应缺少 tag_name".to_owned()))
        }
        // 404：仓库还没有发布任何 Release。
        Err(ureq::Error::Status(404, _)) => Ok(UpdateInfo::no_release(current_version)),
        // 限流（403）、被墙或超时：改走发布页探测。
        Err(_) => probe_release_page(&agent, &user_agent, current_version),
    }
}

/// 发布页探测：GET `releases/latest`，ureq 自动跟随重定向，
/// 最终 URL 形如 `.../releases/tag/<tag>`。
fn probe_release_page(
    agent: &ureq::Agent,
    user_agent: &str,
    current_version: &str,
) -> Result<UpdateInfo> {
    match agent
        .get(RELEASES_PAGE)
        .set("User-Agent", user_agent)
        .call()
    {
        Ok(response) => {
            let final_url = response.get_url().to_owned();
            let Some(tag) = tag_from_release_url(&final_url) else {
                return Err(CoreError::Network(format!(
                    "无法从发布页地址解析版本：{final_url}"
                )));
            };
            let latest_version = strip_version_prefix(&tag).to_owned();
            Ok(UpdateInfo {
                has_update: compare_versions(&latest_version, current_version) == Ordering::Greater,
                current_version: current_version.to_owned(),
                latest_version,
                download_url: final_url.clone(),
                release_url: final_url,
                changelog: String::new(),
                no_release_published: false,
            })
        }
        Err(ureq::Error::Status(404, _)) => Ok(UpdateInfo::no_release(current_version)),
        Err(e) => Err(CoreError::Network(format!("检查更新失败：{e}"))),
    }
}

/// 从 `releases/latest` 的 JSON 解析 UpdateInfo；无 tag_name 返回 None。
pub fn parse_release(release: &Value, current_version: &str) -> Option<UpdateInfo> {
    let tag = release.get("tag_name")?.as_str()?;
    if tag.is_empty() {
        return None;
    }
    let latest_version = strip_version_prefix(tag).to_owned();
    let release_url = release
        .get("html_url")
        .and_then(Value::as_str)
        .filter(|url| !url.is_empty())
        .unwrap_or(RELEASES_PAGE)
        .to_owned();
    let empty_assets = Vec::new();
    let assets = release
        .get("assets")
        .and_then(Value::as_array)
        .unwrap_or(&empty_assets);
    Some(UpdateInfo {
        has_update: compare_versions(&latest_version, current_version) == Ordering::Greater,
        current_version: current_version.to_owned(),
        latest_version,
        download_url: pick_download_url(assets, &release_url),
        release_url,
        changelog: release
            .get("body")
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned(),
        no_release_published: false,
    })
}

/// 在 Release 附件里挑可安装的包：优先安装器（setup/install 的 exe），
/// 其次任意 exe，再次便携包 .zip，都没有则退回发布页。
fn pick_download_url(assets: &[Value], fallback: &str) -> String {
    let mut first_executable: Option<String> = None;
    let mut first_archive: Option<String> = None;
    for asset in assets {
        let (Some(name), Some(url)) = (
            asset.get("name").and_then(Value::as_str),
            asset.get("browser_download_url").and_then(Value::as_str),
        ) else {
            continue;
        };
        if name.is_empty() || url.is_empty() {
            continue;
        }
        let lowered = name.to_ascii_lowercase();
        if lowered.ends_with(".exe") {
            if lowered.contains("setup") || lowered.contains("install") {
                return url.to_owned();
            }
            first_executable.get_or_insert_with(|| url.to_owned());
        } else if lowered.ends_with(".zip") {
            first_archive.get_or_insert_with(|| url.to_owned());
        }
    }
    first_executable
        .or(first_archive)
        .unwrap_or_else(|| fallback.to_owned())
}

fn tag_from_release_url(url: &str) -> Option<String> {
    let marker = "/releases/tag/";
    let index = url.find(marker)?;
    let tag = &url[index + marker.len()..];
    let tag = tag.split(['/', '?', '#']).next().unwrap_or_default();
    (!tag.is_empty()).then(|| percent_decode(tag))
}

/// 最小 percent-decode（tag 里可能出现 %XX），非法序列原样保留。
fn percent_decode(text: &str) -> String {
    let bytes = text.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        let decoded = if bytes[i] == b'%' && i + 2 < bytes.len() {
            match (hex_val(bytes[i + 1]), hex_val(bytes[i + 2])) {
                (Some(hi), Some(lo)) => Some(hi * 16 + lo),
                _ => None,
            }
        } else {
            None
        };
        if let Some(byte) = decoded {
            out.push(byte);
            i += 3;
        } else {
            out.push(bytes[i]);
            i += 1;
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn hex_val(byte: u8) -> Option<u8> {
    match byte {
        b'0'..=b'9' => Some(byte - b'0'),
        b'a'..=b'f' => Some(byte - b'a' + 10),
        b'A'..=b'F' => Some(byte - b'A' + 10),
        _ => None,
    }
}

fn strip_version_prefix(raw: &str) -> &str {
    raw.trim().trim_start_matches(['v', 'V'])
}

struct ParsedVersion {
    numbers: Vec<u64>,
    pre_release: bool,
}

/// 解析 "v1.2.3" / "1.2.3-beta.1"：逐段取出数字，遇到预发布后缀即停止。
fn parse_version(raw: &str) -> ParsedVersion {
    let text = strip_version_prefix(raw);
    let bytes = text.as_bytes();
    let mut numbers = Vec::new();
    let mut pre_release = false;
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i].is_ascii_digit() {
            let mut value: u64 = 0;
            while i < bytes.len() && bytes[i].is_ascii_digit() {
                value = value
                    .saturating_mul(10)
                    .saturating_add(u64::from(bytes[i] - b'0'));
                i += 1;
            }
            numbers.push(value);
        } else if bytes[i] == b'.' {
            i += 1;
        } else {
            pre_release = true;
            break;
        }
    }
    ParsedVersion {
        numbers,
        pre_release,
    }
}

/// 语义化版本比较：支持 "v1.2.3"、"1.2"、"1.2.0-beta.1" 等写法；
/// 数字段相同则正式版高于同号预发布版本（1.2.0 > 1.2.0-beta.1）。
pub fn compare_versions(a: &str, b: &str) -> Ordering {
    let left = parse_version(a);
    let right = parse_version(b);
    let count = left.numbers.len().max(right.numbers.len());
    for i in 0..count {
        let lhs = left.numbers.get(i).copied().unwrap_or(0);
        let rhs = right.numbers.get(i).copied().unwrap_or(0);
        match lhs.cmp(&rhs) {
            Ordering::Equal => {}
            other => return other,
        }
    }
    match (left.pre_release, right.pre_release) {
        (true, false) => Ordering::Less,
        (false, true) => Ordering::Greater,
        _ => Ordering::Equal,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn version_comparison() {
        assert_eq!(compare_versions("v1.2.3", "1.2.3"), Ordering::Equal);
        assert_eq!(compare_versions("1.3.0", "1.2.9"), Ordering::Greater);
        assert_eq!(compare_versions("1.2", "1.2.1"), Ordering::Less);
        assert_eq!(compare_versions("2.0.0", "1.9.9"), Ordering::Greater);
        assert_eq!(compare_versions("1.2.0", "1.2.0-beta.1"), Ordering::Greater);
        assert_eq!(
            compare_versions("1.2.0-beta.2", "1.2.0-beta.1"),
            Ordering::Equal,
            "预发布后缀数字不参与比较（与 C++ 版一致）"
        );
    }

    #[test]
    fn parse_release_picks_installer_asset() {
        let release = json!({
            "tag_name": "v0.2.0",
            "html_url": "https://github.com/luokett/canvas/releases/tag/v0.2.0",
            "body": "更新说明",
            "assets": [
                {"name": "canvas.zip", "browser_download_url": "https://example.com/canvas.zip"},
                {"name": "Canvas-Setup.exe", "browser_download_url": "https://example.com/setup.exe"}
            ]
        });
        let info = parse_release(&release, "0.1.0").expect("parse");
        assert!(info.has_update);
        assert_eq!(info.latest_version, "0.2.0");
        assert_eq!(info.download_url, "https://example.com/setup.exe");
        assert_eq!(info.changelog, "更新说明");
        assert!(!info.no_release_published);
    }

    #[test]
    fn parse_release_no_assets_falls_back_to_page() {
        let release = json!({"tag_name": "0.1.0", "html_url": "https://example.com/r"});
        let info = parse_release(&release, "0.1.0").expect("parse");
        assert!(!info.has_update);
        assert_eq!(info.download_url, "https://example.com/r");

        assert!(parse_release(&json!({}), "0.1.0").is_none());
    }

    #[test]
    fn tag_extraction_from_redirect_url() {
        assert_eq!(
            tag_from_release_url("https://github.com/luokett/canvas/releases/tag/v1.0.0"),
            Some("v1.0.0".to_owned())
        );
        assert_eq!(
            tag_from_release_url("https://github.com/luokett/canvas/releases"),
            None
        );
    }
}
