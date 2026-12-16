export type WallpaperKind = "image" | "video" | "scene" | "web";

export interface WallpaperItem {
  id: string;
  title: string;
  kind: WallpaperKind;
  path: string;
  preview_path: string | null;
  width: number;
  height: number;
}

export interface HostStatus {
  running: boolean;
  paused: boolean;
  active_wallpaper_id: string | null;
}

export interface AppConfig {
  pause_on_fullscreen: boolean;
  pause_on_lock_screen: boolean;
  pause_on_battery: boolean;
  fps_limit: number;
  muted: boolean;
  auto_start: boolean;
}

interface TauriCore {
  invoke<T>(command: string, args?: Record<string, unknown>): Promise<T>;
  convertFileSrc(path: string): string;
}

interface DialogOpenOptions {
  multiple?: boolean;
  directory?: boolean;
  filters?: Array<{ name: string; extensions: string[] }>;
}

interface TauriDialog {
  open(options?: DialogOpenOptions): Promise<string | string[] | null>;
}

interface DragDropPayload {
  paths: string[];
  position: { x: number; y: number };
}

interface TauriEvent {
  listen<T>(
    event: string,
    handler: (event: { payload: T }) => void,
  ): Promise<() => void>;
}

export interface TauriGlobals {
  core: TauriCore;
  dialog: TauriDialog;
  event: TauriEvent;
}

declare global {
  interface Window {
    __TAURI__?: TauriGlobals;
  }
}

export type { DragDropPayload };

const DEFAULT_CONFIG: AppConfig = {
  pause_on_fullscreen: true,
  pause_on_lock_screen: true,
  pause_on_battery: true,
  fps_limit: 30,
  muted: true,
  auto_start: false,
};

let mockItems: WallpaperItem[] = [
  { id: "mock-01", title: "静水", kind: "scene", path: "mock/still-water", preview_path: null, width: 2560, height: 1440 },
  { id: "mock-02", title: "夜间环线", kind: "video", path: "mock/night-loop.mp4", preview_path: null, width: 3840, height: 2160 },
  { id: "mock-03", title: "建筑切片 04", kind: "image", path: "mock/architecture.jpg", preview_path: null, width: 3200, height: 2000 },
  { id: "mock-04", title: "轨道时钟", kind: "web", path: "mock/orbital-clock", preview_path: null, width: 1920, height: 1080 },
  { id: "mock-05", title: "薄雾森林", kind: "video", path: "mock/mist-forest.mp4", preview_path: null, width: 2560, height: 1440 },
  { id: "mock-06", title: "粒子研究", kind: "scene", path: "mock/particle-study", preview_path: null, width: 3440, height: 1440 },
  { id: "mock-07", title: "空白网格", kind: "web", path: "mock/blank-grid", preview_path: null, width: 1920, height: 1200 },
  { id: "mock-08", title: "海岸灰度", kind: "image", path: "mock/coast.png", preview_path: null, width: 5120, height: 2880 },
];

let mockStatus: HostStatus = {
  running: true,
  paused: false,
  active_wallpaper_id: "mock-01",
};

let mockConfig: AppConfig = { ...DEFAULT_CONFIG };

export function isTauri(): boolean {
  return window.__TAURI__ !== undefined;
}

export function assetUrl(path: string): string {
  return isTauri() ? window.__TAURI__!.core.convertFileSrc(path) : path;
}

async function call<T>(command: string, args?: Record<string, unknown>): Promise<T> {
  if (!isTauri()) {
    throw new Error(`浏览器预览无法执行 ${command}`);
  }
  return window.__TAURI__!.core.invoke<T>(command, args);
}

export async function listWallpapers(): Promise<WallpaperItem[]> {
  if (!isTauri()) return mockItems.map((item) => ({ ...item }));
  return call<WallpaperItem[]>("list_wallpapers");
}

export async function importWallpaper(path: string): Promise<WallpaperItem> {
  if (!isTauri()) {
    const name = path.split(/[\\/]/).pop() || "未命名壁纸";
    const extension = name.split(".").pop()?.toLowerCase() || "";
    const kind: WallpaperKind = ["mp4", "webm", "mkv", "mov"].includes(extension)
      ? "video"
      : ["html", "htm"].includes(extension)
        ? "web"
        : "image";
    const item: WallpaperItem = {
      id: `mock-${Date.now().toString(36)}`,
      title: name.replace(/\.[^.]+$/, ""),
      kind,
      path,
      preview_path: null,
      width: 1920,
      height: 1080,
    };
    mockItems = [...mockItems, item];
    return { ...item };
  }
  return call<WallpaperItem>("import_wallpaper", { path });
}

export async function setWallpaper(id: string): Promise<void> {
  if (!isTauri()) {
    mockStatus = { ...mockStatus, running: true, active_wallpaper_id: id };
    return;
  }
  await call<void>("set_wallpaper", { id });
}

export async function pauseHost(): Promise<void> {
  if (!isTauri()) {
    mockStatus = { ...mockStatus, paused: true };
    return;
  }
  await call<void>("pause_host");
}

export async function resumeHost(): Promise<void> {
  if (!isTauri()) {
    mockStatus = { ...mockStatus, running: true, paused: false };
    return;
  }
  await call<void>("resume_host");
}

export async function getStatus(): Promise<HostStatus> {
  if (!isTauri()) return { ...mockStatus };
  return call<HostStatus>("get_status");
}

export async function getConfig(): Promise<AppConfig> {
  if (!isTauri()) return { ...mockConfig };
  return call<AppConfig>("get_config");
}

export async function saveConfig(cfg: AppConfig): Promise<void> {
  if (!isTauri()) {
    mockConfig = { ...cfg };
    return;
  }
  await call<void>("save_config", { cfg });
}

export async function selectWallpaperFiles(): Promise<string[]> {
  if (!isTauri()) return [];
  const selected = await window.__TAURI__!.dialog.open({
    multiple: true,
    directory: false,
    filters: [{
      name: "壁纸文件",
      extensions: ["jpg", "jpeg", "png", "webp", "gif", "mp4", "webm", "mkv", "mov", "html", "htm"],
    }],
  });
  if (selected === null) return [];
  return Array.isArray(selected) ? selected : [selected];
}

export function onNativeDragDrop(
  handler: (paths: string[]) => void,
): Promise<() => void> | null {
  if (!isTauri()) return null;
  return window.__TAURI__!.event.listen<DragDropPayload>("tauri://drag-drop", (event) => {
    handler(event.payload.paths);
  });
}
