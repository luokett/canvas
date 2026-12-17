//! Wallpaper Engine 场景壁纸（scene.pkg）的准备与最小渲染页生成。
//!
//! 与原 C++ 的差异（如实说明）：C++ 用 third_party/webwallgl.global.min.js
//! （~937KB 的完整 WebWallGL 渲染器）直接读 scene.pkg；Rust 版不内嵌该库
//! （体积 + 授权不明），改为：
//!   1. 用 canvas-core 的 pkg 模块把 scene.pkg 解包到缓存目录；
//!   2. 解析 scene.json 的图片图层（image 对象 -> model -> material ->
//!      texture），生成一个几 KB 的最小 WebGL 渲染页全屏呈现这些图层，
//!      带视差漂移与指针视差、限帧、暂停零重绘。
//! 无法完整复刻 WE 的部分：粒子、骨骼/模型动画、着色器特效（effect）、
//! 音频响应、文本/时钟对象、.tex 的 DXT/RAW 压缩贴图（仅能提取 .tex 内嵌
//! 的 PNG/JPEG）。这些对象会被跳过；若一个图层都提取不到，回退到项目
//! preview 图全屏呈现，再没有则纯色背景。代码路径完整，效果为近似。
//!
//! 开销：解包逐条目进行，单个条目读入内存写盘后立即释放，不整包驻留；
//! 缓存按 pkg 路径+大小+mtime 命中复用，并有目录数/总字节上限与淘汰。

use canvas_core::pkg::ScenePackage;
use canvas_core::WallpaperItem;
use serde::Serialize;
use std::fs;
use std::io;
use std::path::{Component, Path, PathBuf};
use std::time::SystemTime;

/// 单条目上限：超过的条目跳过（异常大贴图/视频不进缓存）。
const MAX_ENTRY_BYTES: u64 = 512 * 1024 * 1024;
/// 单个场景解包总上限，超过视为异常包并放弃。
const MAX_TOTAL_BYTES: u64 = 1536 * 1024 * 1024;
/// 场景缓存保留的目录数与总字节上限（超出淘汰最旧的）。
const MAX_CACHE_DIRS: usize = 3;
const MAX_CACHE_BYTES: u64 = 1024 * 1024 * 1024;

#[derive(Debug)]
pub struct PreparedScene {
    /// 解包目录（WebView2 虚拟主机映射的根）。
    pub dir: PathBuf,
    /// 渲染页文件名（相对 dir）。
    pub entry_name: String,
    pub layer_count: usize,
}

/// 解包 + 生成渲染页。重复调用同一 pkg 命中缓存，只重写渲染页（便宜）。
pub fn prepare_scene(item: &WallpaperItem) -> io::Result<PreparedScene> {
    let pkg_path = &item.entry_path;
    let dir = extract_package(pkg_path)?;
    let layers = collect_layers(&dir);
    let (layers, layer_count) = if layers.is_empty() {
        match copy_preview(item, &dir) {
            Some(name) => (
                vec![Layer {
                    src: name,
                    ..Layer::full_screen()
                }],
                1,
            ),
            None => (Vec::new(), 0),
        }
    } else {
        let count = layers.len();
        (layers, count)
    };
    let scene_size = scene_size(&dir);
    let clear_color = clear_color(&dir);
    let html = render_page(&layers, scene_size, &clear_color);
    fs::write(dir.join("index.html"), html)?;
    Ok(PreparedScene {
        dir,
        entry_name: "index.html".to_string(),
        layer_count,
    })
}

fn cache_root() -> PathBuf {
    if let Some(dir) = std::env::var_os("CANVAS_SCENE_CACHE") {
        if !dir.is_empty() {
            return PathBuf::from(dir);
        }
    }
    let config = canvas_core::config::Config::default_path();
    config
        .parent()
        .map(|p| p.join("scene-cache"))
        .unwrap_or_else(|| std::env::temp_dir().join("canvas-scene-cache"))
}

/// FNV-1a：缓存键只需稳定区分，不需要密码学强度，避免引入哈希依赖。
fn cache_key(pkg_path: &Path, len: u64, mtime_secs: u64) -> String {
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    let mut mix = |bytes: &[u8]| {
        for byte in bytes {
            hash ^= u64::from(*byte);
            hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
        }
    };
    mix(pkg_path.to_string_lossy().as_bytes());
    mix(&len.to_le_bytes());
    mix(&mtime_secs.to_le_bytes());
    format!("{hash:016x}")
}

fn extract_package(pkg_path: &Path) -> io::Result<PathBuf> {
    let metadata = fs::metadata(pkg_path)?;
    let mtime_secs = metadata
        .modified()
        .ok()
        .and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok())
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let root = cache_root();
    fs::create_dir_all(&root)?;
    let key = cache_key(pkg_path, metadata.len(), mtime_secs);
    let dir = root.join(&key);
    let marker = dir.join(".canvas-scene-ok");
    let marker_value = format!("{}:{}", metadata.len(), mtime_secs);
    if fs::read_to_string(&marker).is_ok_and(|v| v == marker_value) {
        return Ok(dir);
    }

    // 先解到临时目录再 rename，避免半成品被当成有效缓存。
    let tmp = root.join(format!(".tmp-{}-{key}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(&tmp)?;
    let result = extract_into(pkg_path, &tmp);
    if let Err(error) = result {
        let _ = fs::remove_dir_all(&tmp);
        return Err(error);
    }
    fs::write(tmp.join(".canvas-scene-ok"), &marker_value)?;
    let _ = fs::remove_dir_all(&dir);
    fs::rename(&tmp, &dir)?;
    prune_cache(&root, &dir);
    Ok(dir)
}

fn extract_into(pkg_path: &Path, dest: &Path) -> io::Result<()> {
    let package = ScenePackage::open(pkg_path)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e.to_string()))?;
    let mut total: u64 = 0;
    for name in package.file_names() {
        let Some(relative) = sanitize_entry_name(name) else {
            continue; // 路径穿越条目直接丢弃
        };
        // core 的 read_file 按条目读入；写盘后 buffer 立即释放，
        // 内存峰值 = 最大单条目，而不是整个 pkg。
        let data = package
            .read_file(name)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e.to_string()))?;
        if data.len() as u64 > MAX_ENTRY_BYTES {
            continue;
        }
        total += data.len() as u64;
        if total > MAX_TOTAL_BYTES {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "scene.pkg 解包体积超过上限",
            ));
        }
        let path = dest.join(&relative);
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        fs::write(&path, &data)?;
        drop(data);
        // .tex 若内嵌 PNG/JPEG，顺手提取为浏览器可解码的图片。
        if relative
            .extension()
            .is_some_and(|e| e.eq_ignore_ascii_case("tex"))
        {
            convert_tex(&path);
        }
    }
    Ok(())
}

/// 条目名清洗：只允许相对路径，拒绝 `..`、绝对路径与盘符。
fn sanitize_entry_name(name: &str) -> Option<PathBuf> {
    let normalized = name.replace('\\', "/");
    let path = Path::new(&normalized);
    let mut out = PathBuf::new();
    for component in path.components() {
        match component {
            Component::Normal(part) => out.push(part),
            Component::CurDir => {}
            _ => return None,
        }
    }
    if out.as_os_str().is_empty() {
        None
    } else {
        Some(out)
    }
}

/// 从 .tex 容器提取内嵌 PNG/JPEG（WE 的部分贴图格式把编码图直接塞进
/// .tex）。DXT/RAW 压缩贴图无法在此解码，提取失败则不生成文件，
/// 上层图层解析会跳过该贴图（如实降级，见模块头注释）。
fn convert_tex(tex_path: &Path) {
    let Ok(data) = fs::read(tex_path) else {
        return;
    };
    if let Some(png) = extract_png(&data) {
        let _ = fs::write(tex_path.with_extension("png"), png);
    } else if let Some(jpeg) = extract_jpeg(&data) {
        let _ = fs::write(tex_path.with_extension("jpg"), jpeg);
    }
}

fn extract_png(data: &[u8]) -> Option<&[u8]> {
    const SIGNATURE: &[u8] = b"\x89PNG\r\n\x1a\n";
    let start = find_subslice(data, SIGNATURE)?;
    // IEND chunk：4 字节长度 + "IEND" + 4 字节 CRC。
    let iend = find_subslice(&data[start..], b"IEND")? + start;
    let end = iend + 8;
    if end > data.len() {
        return None;
    }
    Some(&data[start..end])
}

fn extract_jpeg(data: &[u8]) -> Option<&[u8]> {
    let start = find_subslice(data, b"\xff\xd8\xff")?;
    let end = rfind_subslice(data, b"\xff\xd9")? + 2;
    if end <= start {
        return None;
    }
    Some(&data[start..end])
}

fn find_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack
        .windows(needle.len())
        .position(|window| window == needle)
}

fn rfind_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack
        .windows(needle.len())
        .rposition(|window| window == needle)
}

/// 缓存淘汰：保留最近使用的 MAX_CACHE_DIRS 个目录且总量不超限；
/// 当前目录永不淘汰。只在新解包后跑一次，不常驻巡检。
fn prune_cache(root: &Path, keep: &Path) {
    let Ok(entries) = fs::read_dir(root) else {
        return;
    };
    let mut dirs: Vec<(SystemTime, u64, PathBuf)> = entries
        .flatten()
        .filter(|e| e.path().is_dir())
        .filter(|e| !e.file_name().to_string_lossy().starts_with(".tmp-"))
        .map(|e| {
            let path = e.path();
            let modified = e
                .metadata()
                .and_then(|m| m.modified())
                .unwrap_or(SystemTime::UNIX_EPOCH);
            (modified, dir_size(&path), path)
        })
        .collect();
    dirs.sort_by(|a, b| b.0.cmp(&a.0));
    let mut total: u64 = 0;
    for (index, (_, size, path)) in dirs.iter().enumerate() {
        total += size;
        if path != keep && (index >= MAX_CACHE_DIRS || total > MAX_CACHE_BYTES) {
            let _ = fs::remove_dir_all(path);
        }
    }
}

fn dir_size(dir: &Path) -> u64 {
    let mut total = 0;
    if let Ok(entries) = fs::read_dir(dir) {
        for entry in entries.flatten() {
            let path = entry.path();
            if path.is_dir() {
                total += dir_size(&path);
            } else if let Ok(meta) = entry.metadata() {
                total += meta.len();
            }
        }
    }
    total
}

fn copy_preview(item: &WallpaperItem, dir: &Path) -> Option<String> {
    let preview = item.preview_path.as_ref()?;
    let extension = preview
        .extension()
        .map(|e| e.to_string_lossy().to_ascii_lowercase())
        .filter(|e| matches!(e.as_str(), "png" | "jpg" | "jpeg" | "webp" | "gif"))?;
    let name = format!("__preview.{extension}");
    fs::copy(preview, dir.join(&name)).ok()?;
    Some(name)
}

// ---------- scene.json 图层解析 ----------

#[derive(Debug, Clone, Serialize)]
struct Layer {
    src: String,
    /// 中心坐标（场景单位，WE 约定原点左下、y 向上）。
    origin: [f64; 2],
    /// 尺寸（场景单位）；None 时渲染页按图片自然尺寸。
    size: Option<[f64; 2]>,
    scale: [f64; 2],
    alpha: f64,
    angle_deg: f64,
    parallax: [f64; 2],
    color: [f64; 3],
}

impl Layer {
    fn full_screen() -> Self {
        Self {
            src: String::new(),
            origin: [0.0, 0.0],
            size: None,
            scale: [1.0, 1.0],
            alpha: 1.0,
            angle_deg: 0.0,
            parallax: [0.0, 0.0],
            color: [1.0, 1.0, 1.0],
        }
    }
}

fn read_json(dir: &Path, relative: &str) -> Option<serde_json::Value> {
    let path = dir.join(sanitize_entry_name(relative)?);
    serde_json::from_slice(&fs::read(path).ok()?).ok()
}

fn scene_json(dir: &Path) -> Option<serde_json::Value> {
    read_json(dir, "scene.json")
}

fn scene_size(dir: &Path) -> [f64; 2] {
    let scene = scene_json(dir);
    let projection = scene
        .as_ref()
        .and_then(|s| s.get("general"))
        .and_then(|g| g.get("orthogonalprojection"));
    let width = projection
        .and_then(|p| p.get("width"))
        .and_then(|v| v.as_f64())
        .filter(|v| *v > 0.0)
        .unwrap_or(1920.0);
    let height = projection
        .and_then(|p| p.get("height"))
        .and_then(|v| v.as_f64())
        .filter(|v| *v > 0.0)
        .unwrap_or(1080.0);
    [width, height]
}

fn clear_color(dir: &Path) -> String {
    let scene = scene_json(dir);
    let text = scene
        .as_ref()
        .and_then(|s| s.get("general"))
        .and_then(|g| g.get("clearcolor"))
        .and_then(|v| v.as_str())
        .unwrap_or("0 0 0");
    let parts = parse_vec(text);
    let channel =
        |i: usize| (parts.get(i).copied().unwrap_or(0.0).clamp(0.0, 1.0) * 255.0).round() as u32;
    format!("#{:02x}{:02x}{:02x}", channel(0), channel(1), channel(2))
}

fn parse_vec(text: &str) -> Vec<f64> {
    text.split_whitespace()
        .filter_map(|p| p.parse::<f64>().ok())
        .collect()
}

/// WE 数值字段可能是数字，也可能是 {"value": n}（属性绑定）。
fn number(value: Option<&serde_json::Value>) -> Option<f64> {
    match value {
        Some(serde_json::Value::Number(n)) => n.as_f64(),
        Some(serde_json::Value::Object(map)) => map.get("value").and_then(|v| v.as_f64()),
        Some(serde_json::Value::String(s)) => s.parse().ok(),
        _ => None,
    }
}

fn vec_field(value: Option<&serde_json::Value>, default: &[f64]) -> Vec<f64> {
    match value {
        Some(serde_json::Value::String(s)) => {
            let parsed = parse_vec(s);
            if parsed.is_empty() {
                default.to_vec()
            } else {
                parsed
            }
        }
        Some(serde_json::Value::Number(n)) => vec![n.as_f64().unwrap_or(0.0)],
        _ => default.to_vec(),
    }
}

/// 在解包目录里找贴图文件：texture 名通常不带扩展名，依次试
/// png/jpg/jpeg/webp/gif 与 .tex 转换产物。
fn resolve_texture(dir: &Path, texture: &str) -> Option<String> {
    let base = sanitize_entry_name(texture)?;
    let candidates: Vec<PathBuf> = if base.extension().is_some() {
        vec![
            base.clone(),
            base.with_extension("png"),
            base.with_extension("jpg"),
        ]
    } else {
        ["png", "jpg", "jpeg", "webp", "gif"]
            .iter()
            .map(|ext| base.with_extension(ext))
            .collect()
    };
    candidates
        .into_iter()
        .find(|candidate| dir.join(candidate).is_file())
        .map(|candidate| candidate.to_string_lossy().replace('\\', "/"))
}

/// image 对象 -> model json -> material json -> passes[0].textures[0]。
fn object_texture(dir: &Path, object: &serde_json::Value) -> Option<String> {
    let image = object.get("image")?.as_str()?;
    let lower = image.to_ascii_lowercase();
    if [".png", ".jpg", ".jpeg", ".webp", ".gif", ".tex"]
        .iter()
        .any(|ext| lower.ends_with(ext))
    {
        return resolve_texture(dir, image);
    }
    let model = read_json(dir, image)?;
    let material_path = model.get("material")?.as_str()?;
    let material = read_json(dir, material_path)?;
    let texture = material
        .get("passes")?
        .get(0)?
        .get("textures")?
        .get(0)?
        .as_str()?;
    // 贴图名相对 materials 的同级 textures/ 目录是 WE 的常见布局；
    // 名字本身已带路径时先按原样找，找不到再补 textures/ 前缀。
    resolve_texture(dir, texture).or_else(|| resolve_texture(dir, &format!("textures/{texture}")))
}

fn collect_layers(dir: &Path) -> Vec<Layer> {
    let Some(scene) = scene_json(dir) else {
        return Vec::new();
    };
    let Some(objects) = scene.get("objects").and_then(|v| v.as_array()) else {
        return Vec::new();
    };
    let mut layers = Vec::new();
    for object in objects {
        if object.get("visible").and_then(|v| v.as_bool()) == Some(false) {
            continue;
        }
        // 只处理图片图层；粒子/声音/文本/模型动画等如实跳过（见模块头）。
        let Some(src) = object_texture(dir, object) else {
            continue;
        };
        let origin = vec_field(object.get("origin"), &[0.0, 0.0]);
        let scale = vec_field(object.get("scale"), &[1.0, 1.0]);
        let size = vec_field(object.get("size"), &[]);
        let angles = vec_field(object.get("angles"), &[0.0, 0.0, 0.0]);
        let parallax = vec_field(object.get("parallaxDepth"), &[0.0, 0.0]);
        let color = vec_field(object.get("color"), &[1.0, 1.0, 1.0]);
        layers.push(Layer {
            src,
            origin: [
                origin.first().copied().unwrap_or(0.0),
                origin.get(1).copied().unwrap_or(0.0),
            ],
            size: if size.len() >= 2 && size[0] > 0.0 && size[1] > 0.0 {
                Some([size[0], size[1]])
            } else {
                None
            },
            scale: [
                scale.first().copied().unwrap_or(1.0),
                scale.get(1).copied().unwrap_or(1.0),
            ],
            alpha: number(object.get("alpha")).unwrap_or(1.0).clamp(0.0, 1.0),
            angle_deg: angles.get(2).copied().unwrap_or(0.0),
            parallax: [
                parallax.first().copied().unwrap_or(0.0),
                parallax.get(1).copied().unwrap_or(0.0),
            ],
            color: [
                color.first().copied().unwrap_or(1.0),
                color.get(1).copied().unwrap_or(1.0),
                color.get(2).copied().unwrap_or(1.0),
            ],
        });
    }
    layers
}

// ---------- 渲染页 ----------

fn render_page(layers: &[Layer], scene_size: [f64; 2], clear_color: &str) -> String {
    let layers_json = serde_json::to_string(layers)
        .unwrap_or_else(|_| "[]".to_string())
        .replace("</", "<\\/");
    // 最小 WebGL 渲染器：纹理四边形按场景坐标 cover 铺满，图层顺序绘制，
    // 视差漂移 + 指针视差；__dcPause 停掉 rAF（暂停零重绘），
    // __canvasSetFps 由宿主限帧脚本配合（见 web.rs 的注入脚本）。
    format!(
        r#"<!DOCTYPE html><html><head><meta charset="utf-8">
<style>html,body{{margin:0;height:100%;background:{clear_color};overflow:hidden}}
canvas{{display:block;width:100vw;height:100vh}}</style></head>
<body><canvas id="stage"></canvas>
<script>
(function(){{
"use strict";
var LAYERS={layers_json};
var SCENE_W={scene_w},SCENE_H={scene_h};
var canvas=document.getElementById('stage');
var gl=canvas.getContext('webgl',{{alpha:false,antialias:false,powerPreference:'low-power'}});
if(!gl){{ // WebGL 不可用时退化为首图层 CSS 背景，至少有画面。
  if(LAYERS.length){{document.body.style.backgroundImage='url("'+LAYERS[0].src+'")';
  document.body.style.backgroundSize='cover';document.body.style.backgroundPosition='center';}}
  return;
}}
var VS='attribute vec2 p;uniform vec2 c;uniform vec2 s;uniform float a;varying vec2 uv;'+
'void main(){{uv=vec2(p.x+0.5,0.5-p.y);float ca=cos(a),sa=sin(a);'+
'vec2 q=vec2(p.x*s.x,p.y*s.y);q=vec2(q.x*ca-q.y*sa,q.x*sa+q.y*ca);'+
'gl_Position=vec4(c+q,0.0,1.0);}}';
var FS='precision mediump float;uniform sampler2D t;uniform float alpha;uniform vec3 tint;varying vec2 uv;'+
'void main(){{vec4 col=texture2D(t,uv);gl_FragColor=vec4(col.rgb*tint,col.a*alpha);}}';
function shader(type,src){{var sh=gl.createShader(type);gl.shaderSource(sh,src);gl.compileShader(sh);return sh;}}
var prog=gl.createProgram();
gl.attachShader(prog,shader(gl.VERTEX_SHADER,VS));
gl.attachShader(prog,shader(gl.FRAGMENT_SHADER,FS));
gl.linkProgram(prog);gl.useProgram(prog);
var buf=gl.createBuffer();gl.bindBuffer(gl.ARRAY_BUFFER,buf);
gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-0.5,-0.5,0.5,-0.5,-0.5,0.5,0.5,0.5]),gl.STATIC_DRAW);
var locP=gl.getAttribLocation(prog,'p');
gl.enableVertexAttribArray(locP);gl.vertexAttribPointer(locP,2,gl.FLOAT,false,0,0);
var uC=gl.getUniformLocation(prog,'c'),uS=gl.getUniformLocation(prog,'s'),
uA=gl.getUniformLocation(prog,'a'),uAlpha=gl.getUniformLocation(prog,'alpha'),
uTint=gl.getUniformLocation(prog,'tint');
gl.enable(gl.BLEND);gl.blendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA);
var textures=LAYERS.map(function(layer){{
  var tex=gl.createTexture();var img=new Image();var ready=false;
  img.onload=function(){{
    gl.bindTexture(gl.TEXTURE_2D,tex);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_WRAP_S,gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_WRAP_T,gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,gl.LINEAR);
    gl.texImage2D(gl.TEXTURE_2D,0,gl.RGBA,gl.RGBA,gl.UNSIGNED_BYTE,img);
    layer.natural=[img.naturalWidth,img.naturalHeight];ready=true;draw(performance.now());
  }};
  img.src=encodeURI(layer.src);
  return {{tex:tex,ready:function(){{return ready;}}}};
}});
var pointer={{x:0,y:0,tx:0,ty:0}};
window.__dcPushPointer=function(u,v){{pointer.tx=(u-0.5)*2;pointer.ty=(v-0.5)*2;}};
function resize(){{
  var dpr=Math.min(window.devicePixelRatio||1,1.5);
  canvas.width=Math.round(innerWidth*dpr);canvas.height=Math.round(innerHeight*dpr);
  gl.viewport(0,0,canvas.width,canvas.height);
}}
addEventListener('resize',function(){{resize();draw(performance.now());}});
resize();
function draw(now){{
  var t=now/1000;
  pointer.x+=(pointer.tx-pointer.x)*0.04;pointer.y+=(pointer.ty-pointer.y)*0.04;
  // cover 铺满：场景单位 -> 像素的统一缩放，超出部分裁掉（与 WE 的
  // orthogonalprojection + 屏幕比例处理近似）。
  var viewScale=Math.max(canvas.width/SCENE_W,canvas.height/SCENE_H);
  gl.clearColor(0,0,0,1);gl.clear(gl.COLOR_BUFFER_BIT);
  LAYERS.forEach(function(layer,i){{
    if(!textures[i].ready())return;
    var size=layer.size||layer.natural||[SCENE_W,SCENE_H];
    var w=size[0]*layer.scale[0]*viewScale,h=size[1]*layer.scale[1]*viewScale;
    // WE 原点左下、y 向上；转成屏幕像素（y 向下）再转裁剪空间。
    var cx=(layer.origin[0]-SCENE_W/2)*viewScale;
    var cy=(layer.origin[1]-SCENE_H/2)*viewScale;
    if(!layer.size&&LAYERS.length===1){{cx=0;cy=0;}}
    var depth=Math.max(Math.abs(layer.parallax[0]),Math.abs(layer.parallax[1]));
    var drift=depth>0?depth:0.15;
    cx+=Math.sin(t*0.05+i*1.7)*drift*14+pointer.x*drift*26;
    cy+=Math.cos(t*0.04+i*2.3)*drift*9-pointer.y*drift*18;
    gl.bindTexture(gl.TEXTURE_2D,textures[i].tex);
    gl.uniform2f(uC,cx*2/canvas.width,cy*2/canvas.height);
    gl.uniform2f(uS,w*2/canvas.width,h*2/canvas.height);
    gl.uniform1f(uA,-layer.angle_deg*Math.PI/180);
    gl.uniform1f(uAlpha,layer.alpha);
    gl.uniform3f(uTint,layer.color[0],layer.color[1],layer.color[2]);
    gl.drawArrays(gl.TRIANGLE_STRIP,0,4);
  }});
}}
var rafId=0,paused=false;
function loop(now){{draw(now);if(!paused)rafId=requestAnimationFrame(loop);}}
window.__dcPause=function(p){{
  paused=!!p;
  if(paused){{cancelAnimationFrame(rafId);rafId=0;}}
  else if(!rafId){{rafId=requestAnimationFrame(loop);}}
}};
rafId=requestAnimationFrame(loop);
}})();
</script></body></html>"#,
        scene_w = scene_size[0],
        scene_h = scene_size[1],
    )
}

/// 场景缓存目录的当前占用（供日志/状态汇报，开销可观测）。
pub fn cache_usage_bytes() -> u64 {
    dir_size(&cache_root())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn package_bytes(entries: &[(&str, &[u8])]) -> Vec<u8> {
        let mut bytes = Vec::new();
        bytes.extend_from_slice(&1_u32.to_le_bytes());
        bytes.extend_from_slice(b"PKGV0021");
        bytes.extend_from_slice(&(entries.len() as u32).to_le_bytes());
        let mut offset = 0_u32;
        for (name, data) in entries {
            bytes.extend_from_slice(&(name.len() as u32).to_le_bytes());
            bytes.extend_from_slice(name.as_bytes());
            bytes.extend_from_slice(&offset.to_le_bytes());
            bytes.extend_from_slice(&(data.len() as u32).to_le_bytes());
            offset += data.len() as u32;
        }
        for (_, data) in entries {
            bytes.extend_from_slice(data);
        }
        bytes
    }

    fn temp_dir(tag: &str) -> PathBuf {
        let dir =
            std::env::temp_dir().join(format!("canvas-scene-test-{}-{tag}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn sanitize_rejects_traversal() {
        assert!(sanitize_entry_name("../evil.txt").is_none());
        assert!(sanitize_entry_name("/abs.txt").is_none());
        assert!(sanitize_entry_name("a/../../b").is_none());
        assert_eq!(
            sanitize_entry_name("materials\\x.json").unwrap(),
            PathBuf::from("materials/x.json")
        );
    }

    #[test]
    fn extracts_png_and_jpeg_from_tex() {
        let png = b"\x89PNG\r\n\x1a\n....IEND\x00\x00\x00\x00";
        let mut tex = b"TEXV0005header".to_vec();
        tex.extend_from_slice(png);
        tex.extend_from_slice(b"trailing");
        assert_eq!(extract_png(&tex).unwrap(), png);

        let jpeg = b"\xff\xd8\xff\xe0data\xff\xd9";
        let mut tex = b"TEXV0005".to_vec();
        tex.extend_from_slice(jpeg);
        assert_eq!(extract_jpeg(&tex).unwrap(), jpeg);
        assert!(extract_png(b"no image here").is_none());
    }

    #[test]
    fn prepare_scene_extracts_layers_and_page() {
        let root = temp_dir("prepare");
        std::env::set_var("CANVAS_SCENE_CACHE", root.join("cache"));
        let scene = br#"{"general":{"orthogonalprojection":{"width":1920,"height":1080},
            "clearcolor":"0.1 0.2 0.3"},
            "objects":[
              {"image":"models/bg.json","origin":"960 540 0","size":"1920 1080","alpha":1},
              {"image":"models/fg.json","origin":"960 540 0","alpha":0.5,"parallaxDepth":"0.4 0.2"},
              {"particle":"particles/snow.json","origin":"0 0 0"},
              {"image":"models/bg.json","visible":false}
            ]}"#;
        let pkg = root.join("scene.pkg");
        fs::write(
            &pkg,
            package_bytes(&[
                ("scene.json", scene),
                ("models/bg.json", br#"{"material":"materials/bg.json"}"#),
                ("models/fg.json", br#"{"material":"materials/fg.json"}"#),
                ("materials/bg.json", br#"{"passes":[{"textures":["bg"]}]}"#),
                ("materials/fg.json", br#"{"passes":[{"textures":["fg"]}]}"#),
                (
                    "textures/bg.png",
                    b"\x89PNG\r\n\x1a\n....IEND\x00\x00\x00\x00",
                ),
                // fg 只有 .tex（内嵌 PNG），应被提取转换后命中。
                (
                    "textures/fg.tex",
                    b"TEXV0005\x89PNG\r\n\x1a\n....IEND\x00\x00\x00\x00",
                ),
                ("../evil.txt", b"nope"),
            ]),
        )
        .unwrap();

        let item = WallpaperItem {
            id: "scene1".into(),
            entry_path: pkg.clone(),
            source_path: root.clone(),
            kind: canvas_core::WallpaperKind::Scene,
            ..Default::default()
        };
        let prepared = prepare_scene(&item).unwrap();
        assert_eq!(prepared.layer_count, 2);
        assert!(prepared.dir.join("textures/fg.png").is_file());
        assert!(!root.join("evil.txt").exists());
        let html = fs::read_to_string(prepared.dir.join("index.html")).unwrap();
        assert!(html.contains("textures/bg.png"));
        assert!(html.contains("__dcPause"));
        assert!(html.contains("#1a334d")); // clearcolor 0.1/0.2/0.3

        // 第二次命中缓存（marker 存在），结果一致。
        let again = prepare_scene(&item).unwrap();
        assert_eq!(again.dir, prepared.dir);
        assert_eq!(again.layer_count, 2);
        std::env::remove_var("CANVAS_SCENE_CACHE");
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn render_page_escapes_layer_json() {
        let layer = Layer {
            src: "a</script>.png".into(),
            ..Layer::full_screen()
        };
        let html = render_page(&[layer], [1920.0, 1080.0], "#000000");
        assert!(!html.contains("a</script>"));
        assert!(html.contains("a<\\/script>"));
    }
}
