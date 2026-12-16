import {
  assetUrl,
  getConfig,
  getStatus,
  importWallpaper,
  isTauri,
  listWallpapers,
  onNativeDragDrop,
  pauseHost,
  resumeHost,
  saveConfig,
  selectWallpaperFiles,
  setWallpaper,
} from "./api.js";
import type { AppConfig, HostStatus, WallpaperItem } from "./api.js";

// 无框架、无虚拟 DOM：控制面板保持低开销，退出界面后仅 canvas-host 常驻。
const FPS_VALUES = [15, 24, 30, 60] as const;
const POLL_INTERVAL = 5000;

function element<T extends HTMLElement>(id: string): T {
  const node = document.getElementById(id);
  if (!node) throw new Error(`缺少界面元素 #${id}`);
  return node as T;
}

const grid = element<HTMLDivElement>("wallpaper-grid");
const emptyState = element<HTMLDivElement>("empty-state");
const itemCount = element<HTMLSpanElement>("item-count");
const pauseButton = element<HTMLButtonElement>("pause-button");
const hostDot = element<HTMLSpanElement>("host-dot");
const hostStatusText = element<HTMLSpanElement>("host-status-text");
const footerMessage = element<HTMLSpanElement>("footer-message");
const viewLabel = element<HTMLSpanElement>("view-label");
const libraryView = element<HTMLElement>("library-view");
const settingsView = element<HTMLElement>("settings-view");
const settingsForm = element<HTMLFormElement>("settings-form");
const fpsInput = element<HTMLInputElement>("fps-limit");
const fpsOutput = element<HTMLOutputElement>("fps-output");

let wallpapers: WallpaperItem[] = [];
let hostStatus: HostStatus = { running: false, paused: false, active_wallpaper_id: null };
let config: AppConfig | null = null;
let pollTimer: number | undefined;
let dragDepth = 0;
let importInProgress = false;

function setMessage(message: string): void {
  footerMessage.textContent = message;
}

function errorMessage(error: unknown): string {
  return error instanceof Error ? error.message : String(error);
}

function kindLabel(kind: WallpaperItem["kind"]): string {
  const labels: Record<WallpaperItem["kind"], string> = {
    image: "图像",
    video: "视频",
    scene: "场景",
    web: "网页",
  };
  return labels[kind];
}

function createWallpaperCard(item: WallpaperItem): HTMLElement {
  const card = document.createElement("article");
  card.className = "wallpaper-card";
  card.dataset.id = item.id;

  const preview = document.createElement("div");
  preview.className = "preview";

  if (item.preview_path) {
    const image = document.createElement("img");
    image.className = "preview-image";
    image.src = assetUrl(item.preview_path);
    image.alt = "";
    image.loading = "lazy";
    preview.append(image);
  } else {
    const placeholder = document.createElement("div");
    placeholder.className = "preview-placeholder";
    placeholder.dataset.kind = item.kind;
    placeholder.setAttribute("aria-hidden", "true");
    const label = document.createElement("span");
    label.className = "placeholder-kind";
    label.textContent = item.kind;
    placeholder.append(label);
    preview.append(placeholder);
  }

  const isCurrent = hostStatus.active_wallpaper_id === item.id;
  if (isCurrent) {
    card.classList.add("is-current");
    const marker = document.createElement("span");
    marker.className = "current-marker";
    marker.textContent = "当前";
    preview.append(marker);
  }

  const action = document.createElement("button");
  action.className = "card-action";
  action.type = "button";
  action.textContent = isCurrent ? "重新应用" : "设为壁纸";
  action.addEventListener("click", () => void activateWallpaper(item));
  preview.append(action);

  const info = document.createElement("div");
  info.className = "card-info";
  const title = document.createElement("h3");
  title.className = "card-title";
  // 标题来自磁盘文件，只写 textContent，避免模板字符串注入。
  title.textContent = item.title;
  title.title = item.title;
  const meta = document.createElement("p");
  meta.className = "card-meta";
  meta.textContent = `${kindLabel(item.kind)} / ${item.width} × ${item.height}`;
  info.append(title, meta);
  card.append(preview, info);
  return card;
}

function renderLibrary(): void {
  const fragment = document.createDocumentFragment();
  for (const item of wallpapers) fragment.append(createWallpaperCard(item));
  grid.replaceChildren(fragment);
  grid.hidden = wallpapers.length === 0;
  emptyState.hidden = wallpapers.length !== 0;
  itemCount.textContent = wallpapers.length.toString().padStart(2, "0");
}

function renderStatus(): void {
  hostDot.className = "status-dot";
  if (!hostStatus.running) {
    hostDot.classList.add("is-offline");
    hostStatusText.textContent = "Host 未连接";
    pauseButton.textContent = "启动";
  } else if (hostStatus.paused) {
    hostDot.classList.add("is-paused");
    hostStatusText.textContent = "已暂停";
    pauseButton.textContent = "恢复";
  } else {
    hostDot.classList.add("is-online");
    hostStatusText.textContent = "Host 运行中";
    pauseButton.textContent = "暂停";
  }
  pauseButton.disabled = false;
}

async function refreshStatus(): Promise<void> {
  try {
    const previousId = hostStatus.active_wallpaper_id;
    hostStatus = await getStatus();
    renderStatus();
    if (previousId !== hostStatus.active_wallpaper_id) renderLibrary();
  } catch {
    hostStatus = { running: false, paused: false, active_wallpaper_id: null };
    renderStatus();
  }
}

function startPolling(): void {
  window.clearInterval(pollTimer);
  pollTimer = undefined;
  // 页面隐藏时停止轮询；可见时 5 秒一次，避免无意义的 IPC 与渲染开销。
  if (document.hidden) return;
  pollTimer = window.setInterval(() => void refreshStatus(), POLL_INTERVAL);
}

async function activateWallpaper(item: WallpaperItem): Promise<void> {
  setMessage(`正在应用「${item.title}」…`);
  try {
    await setWallpaper(item.id);
    hostStatus = {
      ...hostStatus,
      running: true,
      paused: false,
      active_wallpaper_id: item.id,
    };
    renderStatus();
    renderLibrary();
    setMessage(`已应用「${item.title}」`);
  } catch (error) {
    setMessage(`应用失败：${errorMessage(error)}`);
  }
}

async function importPaths(paths: string[]): Promise<void> {
  if (paths.length === 0 || importInProgress) return;
  importInProgress = true;
  let completed = 0;
  try {
    for (const path of paths) {
      setMessage(`正在导入 ${completed + 1}/${paths.length}…`);
      try {
        await importWallpaper(path);
        completed += 1;
      } catch (error) {
        setMessage(`部分文件导入失败：${errorMessage(error)}`);
      }
    }
    wallpapers = await listWallpapers();
    renderLibrary();
    setMessage(completed === paths.length ? `已导入 ${completed} 项` : `已导入 ${completed}/${paths.length} 项`);
  } finally {
    importInProgress = false;
  }
}

async function chooseFiles(): Promise<void> {
  if (!isTauri()) {
    setMessage("静态预览模式：请在 Tauri 中选择本地文件");
    return;
  }
  try {
    await importPaths(await selectWallpaperFiles());
  } catch (error) {
    setMessage(`无法打开文件选择器：${errorMessage(error)}`);
  }
}

function switchView(view: "library" | "settings"): void {
  const isLibrary = view === "library";
  libraryView.hidden = !isLibrary;
  settingsView.hidden = isLibrary;
  viewLabel.textContent = isLibrary ? "壁纸库" : "设置";
  for (const button of document.querySelectorAll<HTMLButtonElement>("[data-view]")) {
    const active = button.dataset.view === view;
    button.classList.toggle("is-active", active);
    if (active) button.setAttribute("aria-current", "page");
    else button.removeAttribute("aria-current");
  }
}

function checked(id: string): boolean {
  return element<HTMLInputElement>(id).checked;
}

function setChecked(id: string, value: boolean): void {
  element<HTMLInputElement>(id).checked = value;
}

function nearestFpsIndex(fps: number): number {
  let best = 0;
  for (let i = 1; i < FPS_VALUES.length; i += 1) {
    if (Math.abs(FPS_VALUES[i] - fps) < Math.abs(FPS_VALUES[best] - fps)) best = i;
  }
  return best;
}

function updateFpsOutput(): void {
  const index = Number(fpsInput.value);
  fpsOutput.value = `${FPS_VALUES[index]} FPS`;
}

function readConfigForm(): AppConfig {
  return {
    pause_on_fullscreen: checked("pause-fullscreen"),
    pause_on_lock_screen: checked("pause-lockscreen"),
    pause_on_battery: checked("pause-battery"),
    fps_limit: FPS_VALUES[Number(fpsInput.value)],
    muted: checked("muted"),
    auto_start: checked("auto-start"),
  };
}

function populateConfig(value: AppConfig): void {
  config = value;
  setChecked("pause-fullscreen", value.pause_on_fullscreen);
  setChecked("pause-lockscreen", value.pause_on_lock_screen);
  setChecked("pause-battery", value.pause_on_battery);
  setChecked("muted", value.muted);
  setChecked("auto-start", value.auto_start);
  fpsInput.value = String(nearestFpsIndex(value.fps_limit));
  updateFpsOutput();
}

async function persistConfig(): Promise<void> {
  if (!config) return;
  config = readConfigForm();
  try {
    await saveConfig(config);
    setMessage("设置已保存");
  } catch (error) {
    setMessage(`设置保存失败：${errorMessage(error)}`);
  }
}

for (const button of document.querySelectorAll<HTMLButtonElement>("[data-view]")) {
  button.addEventListener("click", () => {
    const view = button.dataset.view;
    if (view === "library" || view === "settings") switchView(view);
  });
}

element<HTMLButtonElement>("empty-import-button").addEventListener("click", () => void chooseFiles());

pauseButton.addEventListener("click", () => {
  void (async () => {
    pauseButton.disabled = true;
    try {
      if (hostStatus.running && !hostStatus.paused) await pauseHost();
      else await resumeHost();
      await refreshStatus();
      setMessage(hostStatus.paused ? "渲染已暂停" : "渲染已恢复");
    } catch (error) {
      pauseButton.disabled = false;
      setMessage(`Host 操作失败：${errorMessage(error)}`);
    }
  })();
});

settingsForm.addEventListener("change", () => void persistConfig());
fpsInput.addEventListener("input", updateFpsOutput);

document.addEventListener("visibilitychange", () => {
  startPolling();
  if (!document.hidden) void refreshStatus();
});

document.addEventListener("dragenter", (event) => {
  event.preventDefault();
  dragDepth += 1;
  document.body.classList.add("is-dragging");
});

document.addEventListener("dragover", (event) => {
  event.preventDefault();
  if (event.dataTransfer) event.dataTransfer.dropEffect = "copy";
  document.body.classList.add("is-dragging");
});

document.addEventListener("dragleave", (event) => {
  event.preventDefault();
  dragDepth = Math.max(0, dragDepth - 1);
  if (dragDepth === 0) document.body.classList.remove("is-dragging");
});

document.addEventListener("drop", (event) => {
  event.preventDefault();
  dragDepth = 0;
  document.body.classList.remove("is-dragging");
  if (!isTauri()) setMessage("静态预览模式：浏览器拖放无法提供本地文件路径");
});

// Tauri 原生拖放直接提供绝对路径；浏览器只展示拖放反馈，不读取文件内容。
void onNativeDragDrop((paths) => {
  dragDepth = 0;
  document.body.classList.remove("is-dragging");
  void importPaths(paths);
})?.then((unlisten) => {
  window.addEventListener("beforeunload", unlisten, { once: true });
});

async function initialize(): Promise<void> {
  renderLibrary();
  startPolling();
  const [itemsResult, statusResult, configResult] = await Promise.allSettled([
    listWallpapers(),
    getStatus(),
    getConfig(),
  ]);

  if (itemsResult.status === "fulfilled") {
    wallpapers = itemsResult.value;
  } else {
    setMessage(`壁纸库读取失败：${errorMessage(itemsResult.reason)}`);
  }
  if (statusResult.status === "fulfilled") hostStatus = statusResult.value;
  if (configResult.status === "fulfilled") populateConfig(configResult.value);
  else setMessage(`设置读取失败：${errorMessage(configResult.reason)}`);

  renderStatus();
  renderLibrary();
  if (!isTauri()) setMessage("静态预览 · 示例数据");
}

void initialize();
