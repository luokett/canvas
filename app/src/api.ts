// Canvas 前端 API 层：与 Tauri 后端命令一一对应，失败一律抛出真实错误，绝不 mock 假成功。
//
// 关键事实（旧版死按钮的根源）：tauri.conf.json 未开启 withGlobalTauri，
// 因此 window.__TAURI__ 不存在。Tauri 2 始终注入 window.__TAURI_INTERNALS__，
// invoke / convertFileSrc / transformCallback 都走它；dialog 与 event 插件
// 直接用插件命令名 invoke（plugin:dialog|open / plugin:event|listen）。
// 若将来开启 withGlobalTauri，__TAURI__ 全局也兼容。
//
// 字段名与 canvas-core 的 serde 结构对齐（旧版前端自创字段导致全线对不上）：
//   WallpaperItem: id/title/source_path/entry_path/preview_path/kind/...
//   HostStatus:    state/current_id/attached/paused_reason
//   Config:        pause_on_fullscreen/pause_on_battery/pause_on_lock/fps_cap/
//                  muted/volume/autostart/current_wallpaper_id/library_path
//   save_config 的参数名是 config（旧版传 cfg，后端直接拒绝）。

export type WallpaperKind =
  | "image"
  | "video"
  | "scene"
  | "web"
  | "project_preview"
  | "unsupported";

export interface WallpaperItem {
  id: string;
  title: string;
  kind: WallpaperKind;
  source_path: string;
  entry_path: string;
  preview_path: string | null;
  scale: number | null;
  playback_rate: number | null;
}

export type PlaybackState = "idle" | "playing" | "paused" | "stopped";

export interface HostStatus {
  state: PlaybackState;
  current_id: string | null;
  attached: boolean;
  paused_reason: string | null;
}

/** 与 canvas-core::Config 对齐；未知字段原样保留，保存时不覆盖后端新增字段。 */
export interface AppConfig {
  current_wallpaper_id: string | null;
  pause_on_fullscreen: boolean;
  pause_on_battery: boolean;
  pause_on_lock: boolean;
  fps_cap: number;
  muted: boolean;
  volume: number;
  autostart: boolean;
  library_path: string | null;
  playlist_ids: string[];
  playlist_enabled: boolean;
  playlist_interval_secs: number;
  taskbar_mode: string;
  taskbar_opacity: number;
  multi_monitor_mode: string;
  [key: string]: unknown;
}

export interface ImportResult {
  path: string;
  ok: boolean;
  item: WallpaperItem | null;
  error: string | null;
}

export interface UpdateInfo {
  /** 后端原始返回，形状未知时原样展示，不臆造。 */
  raw: unknown;
  available: boolean | null;
  version: string | null;
  currentVersion: string | null;
  notes: string | null;
  url: string | null;
  noRelease: boolean;
}

// ---------------------------------------------------------------------------
// Tauri 桥
// ---------------------------------------------------------------------------

interface TauriInternals {
  invoke<T>(command: string, args?: Record<string, unknown>): Promise<T>;
  convertFileSrc?(path: string, protocol?: string): string;
  transformCallback?(callback: (payload: unknown) => void, once?: boolean): number;
}

interface TauriGlobals {
  core: {
    invoke<T>(command: string, args?: Record<string, unknown>): Promise<T>;
    convertFileSrc(path: string): string;
  };
  dialog?: {
    open(options?: Record<string, unknown>): Promise<string | string[] | null>;
  };
  event?: {
    listen<T>(
      event: string,
      handler: (event: { payload: T }) => void,
    ): Promise<() => void>;
  };
}

declare global {
  interface Window {
    __TAURI__?: TauriGlobals;
    __TAURI_INTERNALS__?: TauriInternals;
  }
}

export function isTauri(): boolean {
  return (
    typeof window.__TAURI_INTERNALS__?.invoke === "function" ||
    typeof window.__TAURI__?.core?.invoke === "function"
  );
}

async function invoke<T>(
  command: string,
  args?: Record<string, unknown>,
): Promise<T> {
  const internals = window.__TAURI_INTERNALS__;
  if (internals && typeof internals.invoke === "function") {
    return internals.invoke<T>(command, args);
  }
  const globals = window.__TAURI__;
  if (globals?.core) return globals.core.invoke<T>(command, args);
  throw new Error("浏览器预览模式：此操作需要在 Canvas 应用内执行");
}

/**
 * 本地文件路径 → WebView 可加载的 asset URL（预览图大图质感靠它）。
 * 注意：后端需在 tauri.conf.json 开启 app.security.assetProtocol 并放行 scope，
 * 否则图片加载失败，界面会回退到渐变占位（不会破图）。
 */
export function assetUrl(path: string): string {
  const internals = window.__TAURI_INTERNALS__;
  if (internals?.convertFileSrc) return internals.convertFileSrc(path);
  if (window.__TAURI__?.core?.convertFileSrc) {
    return window.__TAURI__.core.convertFileSrc(path);
  }
  if (!isTauri()) return path;
  // 手工拼 Tauri 2 asset 协议：Windows 走 http://asset.localhost，其余 asset://localhost
  const encoded = encodeURIComponent(path);
  return /Windows/i.test(navigator.userAgent)
    ? `http://asset.localhost/${encoded}`
    : `asset://localhost/${encoded}`;
}

// ---------------------------------------------------------------------------
// 归一化：容忍后端字段增减与旧形状，但不编造数据
// ---------------------------------------------------------------------------

function asRecord(value: unknown): Record<string, unknown> {
  return value !== null && typeof value === "object"
    ? (value as Record<string, unknown>)
    : {};
}

function asString(value: unknown): string | null {
  return typeof value === "string" && value.length > 0 ? value : null;
}

function asNumber(value: unknown): number | null {
  return typeof value === "number" && Number.isFinite(value) ? value : null;
}

function fileName(path: string): string {
  return path.split(/[\\/]/).filter(Boolean).pop() ?? path;
}

const KNOWN_KINDS: WallpaperKind[] = [
  "image",
  "video",
  "scene",
  "web",
  "project_preview",
  "unsupported",
];

export function normalizeItem(raw: unknown): WallpaperItem {
  const r = asRecord(raw);
  const sourcePath = asString(r.source_path) ?? asString(r.path) ?? "";
  const kindRaw = asString(r.kind)?.toLowerCase() ?? "";
  const kind = (KNOWN_KINDS as string[]).includes(kindRaw)
    ? (kindRaw as WallpaperKind)
    : "unsupported";
  return {
    id: asString(r.id) ?? sourcePath,
    title:
      asString(r.title) ??
      fileName(sourcePath).replace(/\.[^.]+$/, "") ??
      "未命名壁纸",
    kind,
    source_path: sourcePath,
    entry_path: asString(r.entry_path) ?? sourcePath,
    preview_path: asString(r.preview_path),
    scale: asNumber(r.scale),
    playback_rate: asNumber(r.playback_rate),
  };
}

function normalizeStatus(raw: unknown): HostStatus {
  const r = asRecord(raw);
  const stateRaw = asString(r.state)?.toLowerCase();
  let state: PlaybackState = "idle";
  if (
    stateRaw === "playing" ||
    stateRaw === "paused" ||
    stateRaw === "stopped" ||
    stateRaw === "idle"
  ) {
    state = stateRaw;
  } else if (r.paused === true) {
    state = "paused";
  } else if (r.running === true) {
    state = "playing";
  } else if (r.running === false) {
    state = "stopped";
  }
  return {
    state,
    current_id: asString(r.current_id) ?? asString(r.active_wallpaper_id),
    attached: r.attached === true,
    paused_reason: asString(r.paused_reason),
  };
}

export const DEFAULT_CONFIG: AppConfig = {
  current_wallpaper_id: null,
  pause_on_fullscreen: true,
  pause_on_battery: true,
  pause_on_lock: true,
  fps_cap: 30,
  muted: true,
  volume: 0.5,
  autostart: false,
  library_path: null,
  playlist_ids: [],
  playlist_enabled: false,
  playlist_interval_secs: 1800,
  taskbar_mode: "system",
  taskbar_opacity: 1,
  multi_monitor_mode: "mirror",
};

function normalizeConfig(raw: unknown): AppConfig {
  const r = asRecord(raw);
  return {
    ...r,
    current_wallpaper_id: asString(r.current_wallpaper_id),
    pause_on_fullscreen: r.pause_on_fullscreen !== false,
    pause_on_battery: r.pause_on_battery !== false,
    pause_on_lock:
      typeof r.pause_on_lock === "boolean"
        ? r.pause_on_lock
        : r.pause_on_lock_screen !== false,
    fps_cap: asNumber(r.fps_cap) ?? asNumber(r.fps_limit) ?? 30,
    muted: r.muted !== false,
    volume: asNumber(r.volume) ?? 0.5,
    autostart:
      typeof r.autostart === "boolean" ? r.autostart : r.auto_start === true,
    library_path: asString(r.library_path),
    playlist_ids: Array.isArray(r.playlist_ids)
      ? r.playlist_ids.filter((v): v is string => typeof v === "string")
      : [],
    playlist_enabled: r.playlist_enabled === true,
    playlist_interval_secs: asNumber(r.playlist_interval_secs) ?? 1800,
    taskbar_mode: asString(r.taskbar_mode) ?? "system",
    taskbar_opacity: asNumber(r.taskbar_opacity) ?? 1,
    multi_monitor_mode: asString(r.multi_monitor_mode) ?? "mirror",
  };
}

// ---------------------------------------------------------------------------
// 浏览器预览样本（仅非 Tauri 时展示界面；所有写操作仍报错，绝不假成功）
// ---------------------------------------------------------------------------

const PREVIEW_ITEMS: WallpaperItem[] = [
  ["静水", "scene", 210],
  ["夜间环线", "video", 262],
  ["建筑切片 04", "image", 28],
  ["轨道时钟", "web", 190],
  ["薄雾森林", "video", 150],
  ["粒子研究", "scene", 320],
  ["海岸灰度", "image", 205],
  ["晨光山脊", "image", 18],
].map(([title, kind], i) => ({
  id: `preview-${i + 1}`,
  title: title as string,
  kind: kind as WallpaperKind,
  source_path: `预览样本/${title}`,
  entry_path: `预览样本/${title}`,
  preview_path: null,
  scale: 1,
  playback_rate: 1,
}));

// ---------------------------------------------------------------------------
// 后端命令
// ---------------------------------------------------------------------------

export async function listWallpapers(): Promise<WallpaperItem[]> {
  if (!isTauri()) return PREVIEW_ITEMS.map((item) => ({ ...item }));
  const raw = await invoke<unknown>("list_wallpapers");
  if (!Array.isArray(raw)) throw new Error("后端 list_wallpapers 返回格式异常");
  return raw.map(normalizeItem);
}

function normalizeImportResults(
  raw: unknown,
  paths: string[],
): ImportResult[] {
  if (!Array.isArray(raw)) {
    throw new Error("后端 import_paths 返回格式异常（期望结果数组）");
  }
  return raw.map((entry, i) => {
    const r = asRecord(entry);
    // 形状 A：直接是 WallpaperItem；形状 B：{ path, ok/success, item, error }
    const looksLikeItem =
      typeof r.id === "string" &&
      (typeof r.source_path === "string" || typeof r.path === "string") &&
      r.ok === undefined &&
      r.success === undefined &&
      r.error === undefined;
    if (looksLikeItem) {
      const item = normalizeItem(entry);
      return { path: item.source_path || paths[i] || "", ok: true, item, error: null };
    }
    const skipped = r.skipped_duplicate === true;
    const error =
      asString(r.error) ??
      asString(r.message) ??
      (skipped ? "已跳过：库中已有相同内容的壁纸" : null);
    const ok =
      !skipped &&
      (r.ok === true || r.success === true || (error === null && r.item != null));
    return {
      path: asString(r.source) ?? asString(r.path) ?? paths[i] ?? "",
      ok,
      item: r.item != null ? normalizeItem(r.item) : null,
      error: ok ? null : (error ?? "导入失败（后端未给出原因）"),
    };
  });
}

function isCommandMissing(error: unknown): boolean {
  const text = error instanceof Error ? error.message : String(error);
  return /not found|unknown command|command .* not/i.test(text);
}

/**
 * 批量导入：优先新命令 import_paths(paths) → 结果数组。
 * 若该命令尚未落地（command not found），回退到既有真实命令 import_wallpaper
 * 逐个导入——同样是真导入、真报错，不掩盖其它失败。
 */
export async function importPaths(paths: string[]): Promise<ImportResult[]> {
  if (paths.length === 0) return [];
  try {
    const raw = await invoke<unknown>("import_paths", { paths });
    return normalizeImportResults(raw, paths);
  } catch (error) {
    if (!isCommandMissing(error)) throw error;
  }
  const results: ImportResult[] = [];
  for (const path of paths) {
    try {
      const raw = await invoke<unknown>("import_wallpaper", { path });
      results.push({ path, ok: true, item: normalizeItem(raw), error: null });
    } catch (error) {
      results.push({
        path,
        ok: false,
        item: null,
        error: error instanceof Error ? error.message : String(error),
      });
    }
  }
  return results;
}

/** 返回是否真的删掉了（false = 库中不存在该 id）。 */
export async function removeWallpaper(id: string): Promise<boolean> {
  return invoke<boolean>("remove_wallpaper", { id });
}

export async function setWallpaper(id: string): Promise<void> {
  await invoke<void>("set_wallpaper", { id });
}

export async function pauseHost(): Promise<void> {
  await invoke<void>("pause_host");
}

export async function resumeHost(): Promise<void> {
  await invoke<void>("resume_host");
}

export async function getStatus(): Promise<HostStatus> {
  if (!isTauri()) {
    return { state: "idle", current_id: null, attached: false, paused_reason: null };
  }
  return normalizeStatus(await invoke<unknown>("get_status"));
}

export async function getConfig(): Promise<AppConfig> {
  if (!isTauri()) return { ...DEFAULT_CONFIG };
  return normalizeConfig(await invoke<unknown>("get_config"));
}

export async function saveConfig(config: AppConfig): Promise<void> {
  // 参数名必须是 config（与 Rust fn save_config(state, config: Config) 对应）
  await invoke<void>("save_config", { config });
}

/** 返回实际生效的 id 列表（不存在的 id 被后端跳过）；空数组 = 停用轮换。 */
export async function setPlaylist(
  ids: string[],
  intervalSecs: number,
): Promise<string[]> {
  // Tauri 把 Rust 的 interval_secs 映射为 JS 的 intervalSecs
  const applied = await invoke<unknown>("set_playlist", { ids, intervalSecs });
  return Array.isArray(applied)
    ? applied.filter((v): v is string => typeof v === "string")
    : ids;
}

export type TaskbarThemeMode = "system" | "clear" | "blur" | "acrylic";

/** 把配置里可能出现的别名（off/transparent 等）归一到后端规范模式名。 */
export function normalizeTaskbarMode(raw: string | null | undefined): TaskbarThemeMode {
  switch ((raw ?? "").trim().toLowerCase()) {
    case "clear":
    case "transparent":
    case "transparency":
      return "clear";
    case "blur":
    case "blurred":
      return "blur";
    case "acrylic":
      return "acrylic";
    default:
      return "system";
  }
}

export async function applyTaskbarTheme(
  mode: TaskbarThemeMode,
  opacity: number,
): Promise<string> {
  return invoke<string>("apply_taskbar_theme", { mode, opacity });
}

export async function checkUpdate(): Promise<UpdateInfo> {
  const raw = await invoke<unknown>("check_update");
  const r = asRecord(raw);
  return {
    raw,
    available:
      typeof r.available === "boolean"
        ? r.available
        : typeof r.has_update === "boolean"
          ? r.has_update
          : null,
    version: asString(r.version) ?? asString(r.latest_version),
    currentVersion:
      asString(r.current_version) ?? asString(r.currentVersion),
    notes:
      asString(r.changelog) ?? asString(r.notes) ?? asString(r.body) ??
      asString(r.description),
    url: asString(r.download_url) ?? asString(r.release_url) ?? asString(r.url),
    noRelease: r.no_release_published === true,
  };
}

// ---------------------------------------------------------------------------
// 文件 / 文件夹选择（dialog 插件）
// ---------------------------------------------------------------------------

export const WALLPAPER_EXTENSIONS = [
  "jpg",
  "jpeg",
  "png",
  "bmp",
  "webp",
  "gif",
  "mp4",
  "webm",
  "mkv",
  "avi",
  "mov",
  "wmv",
  "html",
  "htm",
  "pkg", // scene.pkg 场景包（后端按文件名识别）
];

async function dialogOpen(
  options: Record<string, unknown>,
): Promise<string[]> {
  if (!isTauri()) {
    throw new Error("浏览器预览模式：文件选择需要在 Canvas 应用内执行");
  }
  let selected: unknown;
  if (window.__TAURI__?.dialog?.open) {
    selected = await window.__TAURI__.dialog.open(options);
  } else {
    selected = await invoke<unknown>("plugin:dialog|open", { options });
  }
  if (selected === null || selected === undefined) return [];
  if (typeof selected === "string") return [selected];
  if (Array.isArray(selected)) {
    return selected.filter((v): v is string => typeof v === "string");
  }
  // 某些插件版本返回 { path } 对象数组
  const single = asString(asRecord(selected).path);
  return single ? [single] : [];
}

export function selectWallpaperFiles(): Promise<string[]> {
  return dialogOpen({
    multiple: true,
    directory: false,
    title: "导入壁纸",
    filters: [{ name: "壁纸（图片 / 视频 / 网页 / scene.pkg）", extensions: WALLPAPER_EXTENSIONS }],
  });
}

export function selectWallpaperFolder(): Promise<string[]> {
  return dialogOpen({
    multiple: true,
    directory: true,
    title: "导入壁纸文件夹（含 project.json 或 scene.pkg）",
  });
}

// ---------------------------------------------------------------------------
// 原生拖拽（Tauri drag-drop 事件，带真实绝对路径）
// ---------------------------------------------------------------------------

export type DragPhase = "enter" | "over" | "leave" | "drop";

export interface DragDropEvent {
  phase: DragPhase;
  paths: string[];
}

const DRAG_EVENTS: Array<[string, DragPhase]> = [
  ["tauri://drag-enter", "enter"],
  ["tauri://drag-over", "over"],
  ["tauri://drag-leave", "leave"],
  ["tauri://drag-drop", "drop"],
];

/**
 * 订阅原生拖拽。返回取消订阅函数；非 Tauri 环境返回 null（界面走 HTML5 兜底提示）。
 * 无 __TAURI__ 全局时用 plugin:event|listen + transformCallback 手工订阅。
 */
export async function onNativeDragDrop(
  handler: (event: DragDropEvent) => void,
): Promise<(() => void) | null> {
  if (!isTauri()) return null;

  if (window.__TAURI__?.event?.listen) {
    const unlisteners = await Promise.all(
      DRAG_EVENTS.map(([name, phase]) =>
        window.__TAURI__!.event!.listen<{ paths?: string[] }>(name, (e) => {
          handler({ phase, paths: e.payload?.paths ?? [] });
        }),
      ),
    );
    return () => unlisteners.forEach((unlisten) => unlisten());
  }

  const internals = window.__TAURI_INTERNALS__;
  if (!internals?.transformCallback) return null;
  const eventIds: number[] = [];
  for (const [name, phase] of DRAG_EVENTS) {
    const callbackId = internals.transformCallback((payload: unknown) => {
      const p = asRecord(asRecord(payload).payload);
      const paths = Array.isArray(p.paths)
        ? p.paths.filter((v): v is string => typeof v === "string")
        : [];
      handler({ phase, paths });
    });
    const eventId = await invoke<number>("plugin:event|listen", {
      event: name,
      target: { kind: "Any" },
      handler: callbackId,
    });
    eventIds.push(eventId);
  }
  return () => {
    for (const [index, [name]] of DRAG_EVENTS.entries()) {
      void invoke("plugin:event|unlisten", {
        event: name,
        eventId: eventIds[index],
      }).catch(() => undefined);
    }
  };
}
