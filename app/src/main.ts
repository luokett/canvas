import {
  applyTaskbarTheme,
  assetUrl,
  checkUpdate,
  getConfig,
  getStatus,
  importPaths,
  isTauri,
  listWallpapers,
  normalizeTaskbarMode,
  onNativeDragDrop,
  pauseHost,
  removeWallpaper,
  resumeHost,
  saveConfig,
  selectWallpaperFiles,
  selectWallpaperFolder,
  setPlaylist,
  setWallpaper,
} from "./api.js";
import type {
  AppConfig,
  HostStatus,
  ImportResult,
  TaskbarThemeMode,
  WallpaperItem,
  WallpaperKind,
} from "./api.js";

// 无框架、无虚拟 DOM。轻量措施（主人强调开销）：
// - 列表分页渲染：每页 PAGE_SIZE 张，滚动到底/点按钮才追加，DOM 规模有界；
// - 缩略图懒加载：IntersectionObserver 进入视口附近才赋 src，loading=lazy；
// - 预览缓存限额：已加载预览 URL 的 LRU 上限 PREVIEW_CACHE_LIMIT，超限逐出最旧
//   且已不在 DOM 中的记录；图片加载失败回退渐变占位，不重试、不破图；
// - 状态轮询：页面隐藏即停（clearInterval + 停动画），可见才恢复；
// - 面板关闭释放：pagehide 时停轮询、退订拖拽事件、断开观察器、清空缓存与图片 src，
//   面板进程不留任何前端定时器/监听（常驻的只有 canvas-host）。

const PAGE_SIZE = 48;
const PREVIEW_CACHE_LIMIT = 72;
const POLL_INTERVAL_MS = 4000;
const TOAST_LIMIT = 4;

const KIND_LABELS: Record<WallpaperKind, string> = {
  image: "图片",
  video: "视频",
  scene: "场景",
  web: "网页",
  project_preview: "场景",
  unsupported: "未知",
};

const KIND_ICONS: Record<WallpaperKind, string> = {
  image: '<rect x="3.5" y="4.5" width="17" height="15" rx="2.5"/><path d="M3.5 15.5 9 10l4.5 4.5 2.5-2.5 4.5 4.5"/><circle cx="15.8" cy="8.6" r="1.1"/>',
  video: '<rect x="3.5" y="5" width="17" height="14" rx="2.5"/><path d="m10.5 9.5 4.5 2.5-4.5 2.5Z"/>',
  scene: '<path d="M12 3.5 20 8v8l-8 4.5L4 16V8Z"/><path d="M12 12 20 8M12 12v8.5M12 12 4 8"/>',
  web: '<circle cx="12" cy="12" r="8.5"/><path d="M3.5 12h17M12 3.5c2.6 2.4 3.9 5.3 3.9 8.5s-1.3 6.1-3.9 8.5c-2.6-2.4-3.9-5.3-3.9-8.5S9.4 5.9 12 3.5Z"/>',
  project_preview: '<path d="M12 3.5 20 8v8l-8 4.5L4 16V8Z"/><path d="M12 12 20 8M12 12v8.5M12 12 4 8"/>',
  unsupported: '<rect x="3.5" y="4.5" width="17" height="15" rx="2.5"/><path d="m8 9 8 6M16 9l-8 6"/>',
};

type ViewName = "library" | "settings";
type FilterKind = "all" | "image" | "video" | "scene" | "web";

function element<T extends HTMLElement>(id: string): T {
  const node = document.getElementById(id);
  if (!node) throw new Error(`缺少界面元素 #${id}`);
  return node as T;
}

const grid = element<HTMLDivElement>("wallpaper-grid");
const emptyState = element<HTMLDivElement>("empty-state");
const emptyTitle = element<HTMLHeadingElement>("empty-title");
const emptyDescription = element<HTMLParagraphElement>("empty-description");
const emptyClearButton = element<HTMLButtonElement>("empty-clear-button");
const itemCount = element<HTMLSpanElement>("item-count");
const navLibraryCount = element<HTMLSpanElement>("nav-library-count");
const loadMoreRow = element<HTMLDivElement>("load-more-row");
const loadMoreHint = element<HTMLSpanElement>("load-more-hint");
const searchInput = element<HTMLInputElement>("search-input");
const playlistBar = element<HTMLDivElement>("playlist-bar");
const playlistSummary = element<HTMLSpanElement>("playlist-summary");
const hostDot = element<HTMLSpanElement>("host-dot");
const hostStatusText = element<HTMLSpanElement>("host-status-text");
const hostCurrentText = element<HTMLSpanElement>("host-current-text");
const pauseButton = element<HTMLButtonElement>("pause-button");
const footerMessage = element<HTMLSpanElement>("footer-message");
const viewTitle = element<HTMLHeadingElement>("view-title");
const viewSubtitle = element<HTMLParagraphElement>("view-subtitle");
const libraryView = element<HTMLElement>("library-view");
const settingsView = element<HTMLElement>("settings-view");
const mainContent = element<HTMLElement>("main-content");
const dropOverlay = element<HTMLDivElement>("drop-overlay");
const importProgress = element<HTMLDivElement>("import-progress");
const importProgressText = element<HTMLSpanElement>("import-progress-text");
const importProgressCount = element<HTMLSpanElement>("import-progress-count");
const importProgressBar = element<HTMLSpanElement>("import-progress-bar");
const importReport = element<HTMLElement>("import-report");
const importReportTitle = element<HTMLElement>("import-report-title");
const importReportList = element<HTMLUListElement>("import-report-list");
const toastStack = element<HTMLDivElement>("toast-stack");
const detailScrim = element<HTMLDivElement>("detail-scrim");
const detailDrawer = element<HTMLElement>("detail-drawer");
const detailPreview = element<HTMLDivElement>("detail-preview");
const detailTitle = element<HTMLHeadingElement>("detail-title");
const detailKind = element<HTMLSpanElement>("detail-kind");
const detailMeta = element<HTMLDListElement>("detail-meta");
const detailApplyButton = element<HTMLButtonElement>("detail-apply-button");
const detailPlaylistButton = element<HTMLButtonElement>("detail-playlist-button");
const detailDeleteButton = element<HTMLButtonElement>("detail-delete-button");
const detailHint = element<HTMLParagraphElement>("detail-hint");
const rotationSummary = element<HTMLSpanElement>("rotation-summary");
const taskbarNote = element<HTMLSpanElement>("taskbar-note");
const updateResult = element<HTMLSpanElement>("update-result");

// ---------------------------------------------------------------------------
// 状态
// ---------------------------------------------------------------------------

let wallpapers: WallpaperItem[] = [];
let hostStatus: HostStatus = {
  state: "idle",
  current_id: null,
  attached: false,
  paused_reason: null,
};
let hostReachable = false;
let hostError = "";
let config: AppConfig | null = null;
let filter: FilterKind = "all";
let searchQuery = "";
let renderedCount = 0;
let detailItem: WallpaperItem | null = null;
let deleteConfirmArmed = false;
let importInProgress = false;
let pollTimer: number | undefined;
let saveTimer: number | undefined;
let dragDepth = 0;
let unlistenDragDrop: (() => void) | null = null;
let released = false;

// 播放列表 / 轮换间隔 / 任务栏偏好：界面侧持久化（localStorage），
// 生效动作走后端命令 set_playlist / apply_taskbar_theme，失败如实报错。
const playlistIds = new Set<string>(loadJson<string[]>("canvas.playlist", []));
let rotationIntervalSecs = loadJson<number>("canvas.rotationInterval", 300);
let taskbarMode = normalizeTaskbarMode(loadJson<string>("canvas.taskbarMode", "system"));
let taskbarOpacity = loadJson<number>("canvas.taskbarOpacity", 1);

function loadJson<T>(key: string, fallback: T): T {
  try {
    const raw = window.localStorage.getItem(key);
    return raw === null ? fallback : (JSON.parse(raw) as T);
  } catch {
    return fallback;
  }
}

function storeJson(key: string, value: unknown): void {
  try {
    window.localStorage.setItem(key, JSON.stringify(value));
  } catch {
    // 存储不可用不影响功能本身
  }
}

function errorMessage(error: unknown): string {
  if (error instanceof Error) return error.message;
  if (typeof error === "string") return error;
  try {
    return JSON.stringify(error);
  } catch {
    return String(error);
  }
}

function setMessage(message: string): void {
  footerMessage.textContent = message;
  footerMessage.title = message;
}

// ---------------------------------------------------------------------------
// Toast
// ---------------------------------------------------------------------------

function toast(message: string, kind: "info" | "success" | "error" = "info"): void {
  while (toastStack.children.length >= TOAST_LIMIT) {
    toastStack.firstElementChild?.remove();
  }
  const node = document.createElement("div");
  node.className = `toast toast-${kind}`;
  const dot = document.createElement("span");
  dot.className = "toast-dot";
  const text = document.createElement("span");
  text.className = "toast-text";
  text.textContent = message;
  node.append(dot, text);
  node.addEventListener("click", () => node.remove());
  toastStack.append(node);
  window.setTimeout(() => {
    node.classList.add("is-leaving");
    window.setTimeout(() => node.remove(), 260);
  }, kind === "error" ? 6500 : 3800);
}

function fail(action: string, error: unknown): void {
  const message = `${action}失败：${errorMessage(error)}`;
  setMessage(message);
  toast(message, "error");
}

// ---------------------------------------------------------------------------
// 预览图：懒加载 + 缓存限额 + 渐变占位回退
// ---------------------------------------------------------------------------

/** 已成功加载的预览 URL（LRU，Map 保持插入序）。 */
const previewCache = new Map<string, true>();

function rememberPreview(url: string): void {
  previewCache.delete(url);
  previewCache.set(url, true);
  while (previewCache.size > PREVIEW_CACHE_LIMIT) {
    const oldest = previewCache.keys().next().value;
    if (oldest === undefined) break;
    previewCache.delete(oldest);
  }
}

const previewObserver = new IntersectionObserver(
  (entries) => {
    for (const entry of entries) {
      if (!entry.isIntersecting) continue;
      const img = entry.target as HTMLImageElement;
      previewObserver.unobserve(img);
      const src = img.dataset.src;
      if (src) img.src = src;
    }
  },
  { root: mainContent, rootMargin: "320px 0px" },
);

/** 由 id/title 派生稳定色相，无预览图时也有大图质感的渐变占位。 */
function placeholderBackground(item: WallpaperItem): string {
  let hash = 0;
  const seed = item.id + item.title;
  for (let i = 0; i < seed.length; i += 1) {
    hash = (hash * 31 + seed.charCodeAt(i)) >>> 0;
  }
  const hue = hash % 360;
  const hue2 = (hue + 48 + (hash % 60)) % 360;
  return [
    `radial-gradient(120% 130% at 18% 8%, hsla(${hue}, 72%, 58%, 0.85), transparent 55%)`,
    `radial-gradient(110% 120% at 88% 92%, hsla(${hue2}, 68%, 46%, 0.8), transparent 58%)`,
    `linear-gradient(135deg, hsl(${hue}, 42%, 20%), hsl(${hue2}, 46%, 12%))`,
  ].join(", ");
}

function createPlaceholder(item: WallpaperItem): HTMLDivElement {
  const node = document.createElement("div");
  node.className = "preview-placeholder";
  node.style.background = placeholderBackground(item);
  node.setAttribute("aria-hidden", "true");
  node.innerHTML = `<svg viewBox="0 0 24 24">${KIND_ICONS[item.kind]}</svg>`;
  return node;
}

/**
 * 把预览填进容器：先铺渐变占位（零等待），有 preview_path 时懒加载真图覆盖；
 * 加载失败（asset 协议未放行等）静默保留占位，绝不破图。
 */
function fillPreview(container: HTMLElement, item: WallpaperItem, eager = false): void {
  container.replaceChildren(createPlaceholder(item));
  if (!item.preview_path) return;
  const url = assetUrl(item.preview_path);
  const img = document.createElement("img");
  img.className = "preview-image";
  img.alt = "";
  img.loading = "lazy";
  img.decoding = "async";
  img.addEventListener("load", () => {
    img.classList.add("is-loaded");
    rememberPreview(url);
  });
  img.addEventListener("error", () => img.remove());
  container.append(img);
  if (eager || previewCache.has(url)) {
    img.src = url;
  } else {
    img.dataset.src = url;
    previewObserver.observe(img);
  }
}

// ---------------------------------------------------------------------------
// 壁纸库渲染（分页）
// ---------------------------------------------------------------------------

function matchesFilter(item: WallpaperItem): boolean {
  if (filter === "scene") {
    if (item.kind !== "scene" && item.kind !== "project_preview") return false;
  } else if (filter !== "all" && item.kind !== filter) {
    return false;
  }
  if (searchQuery) {
    const haystack = `${item.title}\n${item.source_path}`.toLowerCase();
    if (!haystack.includes(searchQuery)) return false;
  }
  return true;
}

function filteredItems(): WallpaperItem[] {
  return wallpapers.filter(matchesFilter);
}

function createCard(item: WallpaperItem, indexInPage: number): HTMLElement {
  const card = document.createElement("article");
  card.className = "wallpaper-card";
  card.dataset.id = item.id;
  card.tabIndex = 0;
  card.setAttribute("role", "button");
  card.setAttribute("aria-label", `${item.title}，${KIND_LABELS[item.kind]}，点击查看详情`);
  card.style.animationDelay = `${Math.min(indexInPage, 11) * 28}ms`;

  const isCurrent = hostStatus.current_id === item.id;
  if (isCurrent) card.classList.add("is-current");

  const preview = document.createElement("div");
  preview.className = "card-preview";
  fillPreview(preview, item);

  const shade = document.createElement("span");
  shade.className = "card-shade";
  preview.append(shade);

  const badges = document.createElement("span");
  badges.className = "card-badges";
  if (isCurrent) {
    const badge = document.createElement("span");
    badge.className = "badge badge-current";
    badge.textContent = "当前壁纸";
    badges.append(badge);
  }
  if (playlistIds.has(item.id)) {
    const badge = document.createElement("span");
    badge.className = "badge badge-playlist";
    badge.textContent = "播放列表";
    badges.append(badge);
  }
  if (badges.childElementCount > 0) preview.append(badges);

  const quickApply = document.createElement("button");
  quickApply.className = "card-quick-apply";
  quickApply.type = "button";
  quickApply.textContent = isCurrent ? "重新应用" : "设为壁纸";
  quickApply.addEventListener("click", (event) => {
    event.stopPropagation();
    void activateWallpaper(item, quickApply);
  });
  preview.append(quickApply);

  const info = document.createElement("div");
  info.className = "card-info";
  const title = document.createElement("h3");
  title.className = "card-title";
  title.textContent = item.title;
  title.title = item.title;
  const chip = document.createElement("span");
  chip.className = "kind-chip";
  chip.textContent = KIND_LABELS[item.kind];
  info.append(title, chip);

  card.append(preview, info);
  card.addEventListener("click", () => openDetail(item));
  card.addEventListener("keydown", (event) => {
    if (event.key === "Enter" || event.key === " ") {
      event.preventDefault();
      openDetail(item);
    }
  });
  return card;
}

function renderLibrary(resetPage = true): void {
  const items = filteredItems();
  if (resetPage) renderedCount = 0;
  const target = Math.min(items.length, renderedCount + PAGE_SIZE);

  // 只追加新页，不重建已有卡片（滚动位置与已加载缩略图都不丢）
  if (resetPage) {
    for (const img of grid.querySelectorAll("img")) previewObserver.unobserve(img);
    grid.replaceChildren();
  }
  const fragment = document.createDocumentFragment();
  for (let i = renderedCount; i < target; i += 1) {
    fragment.append(createCard(items[i], i - renderedCount));
  }
  grid.append(fragment);
  renderedCount = target;

  const hasItems = items.length > 0;
  grid.hidden = !hasItems;
  emptyState.hidden = hasItems;
  if (!hasItems) {
    const searching = searchQuery.length > 0 || filter !== "all";
    emptyTitle.textContent = searching ? "没有符合条件的壁纸" : "建立你的画布";
    emptyDescription.textContent = searching
      ? "换个关键词，或清除筛选看看全部壁纸。"
      : "导入图片、视频、网页或 scene.pkg 场景包，也可以把文件直接拖进窗口。";
    emptyClearButton.hidden = !searching;
  }

  loadMoreRow.hidden = renderedCount >= items.length;
  loadMoreHint.textContent = `已显示 ${renderedCount} / ${items.length}`;
  itemCount.textContent =
    items.length === wallpapers.length
      ? `共 ${wallpapers.length} 项`
      : `${items.length} / ${wallpapers.length} 项`;
  navLibraryCount.textContent = String(wallpapers.length);
  renderPlaylistBar();
}

/** 仅刷新卡片上的当前/播放列表标记，不整表重渲。 */
function refreshCardBadges(): void {
  for (const card of grid.querySelectorAll<HTMLElement>(".wallpaper-card")) {
    const id = card.dataset.id ?? "";
    card.classList.toggle("is-current", hostStatus.current_id === id);
  }
  renderPlaylistBar();
}

// 滚动接近底部自动加载下一页（按钮兜底）
const loadMoreObserver = new IntersectionObserver(
  (entries) => {
    if (entries.some((entry) => entry.isIntersecting) && renderedCount > 0) {
      renderLibrary(false);
    }
  },
  { root: mainContent, rootMargin: "480px 0px" },
);
loadMoreObserver.observe(loadMoreRow);

// ---------------------------------------------------------------------------
// Host 状态
// ---------------------------------------------------------------------------

function currentItem(): WallpaperItem | null {
  return wallpapers.find((item) => item.id === hostStatus.current_id) ?? null;
}

function renderStatus(): void {
  hostDot.className = "status-dot";
  if (!hostReachable) {
    hostDot.classList.add("is-offline");
    hostStatusText.textContent = hostError
      ? `引擎未连接：${hostError}`
      : "引擎未连接";
    pauseButton.textContent = "启动引擎";
  } else if (hostStatus.state === "playing") {
    hostDot.classList.add("is-online");
    hostStatusText.textContent = "正在播放";
    pauseButton.textContent = "暂停";
  } else if (hostStatus.state === "paused") {
    hostDot.classList.add("is-paused");
    hostStatusText.textContent = hostStatus.paused_reason
      ? `已暂停 · ${hostStatus.paused_reason}`
      : "已暂停";
    pauseButton.textContent = "恢复";
  } else {
    hostStatusText.textContent = "引擎待命";
    pauseButton.textContent = "恢复";
  }
  pauseButton.disabled = false;
  const current = currentItem();
  hostCurrentText.textContent = current
    ? `当前：${current.title}`
    : "尚未应用壁纸";
  hostCurrentText.title = hostCurrentText.textContent;
}

async function refreshStatus(): Promise<void> {
  if (document.hidden || released) return;
  try {
    const previousId = hostStatus.current_id;
    hostStatus = await getStatus();
    hostReachable = true;
    hostError = "";
    renderStatus();
    if (previousId !== hostStatus.current_id) refreshCardBadges();
  } catch (error) {
    hostReachable = false;
    hostError = errorMessage(error);
    renderStatus();
    hostStatusText.title = hostError;
  }
}

function startPolling(): void {
  window.clearInterval(pollTimer);
  pollTimer = undefined;
  if (document.hidden || released) return; // 隐藏即停，零后台轮询
  pollTimer = window.setInterval(() => void refreshStatus(), POLL_INTERVAL_MS);
}

// ---------------------------------------------------------------------------
// 应用 / 删除 / 播放列表
// ---------------------------------------------------------------------------

async function activateWallpaper(
  item: WallpaperItem,
  button?: HTMLButtonElement,
): Promise<void> {
  if (button) button.disabled = true;
  setMessage(`正在应用「${item.title}」…`);
  try {
    await setWallpaper(item.id);
    hostStatus = { ...hostStatus, state: "playing", current_id: item.id };
    hostReachable = true;
    renderStatus();
    refreshCardBadges();
    if (detailItem?.id === item.id) syncDetailButtons();
    setMessage(`已应用「${item.title}」`);
    toast(`已设为壁纸：${item.title}`, "success");
  } catch (error) {
    fail(`应用「${item.title}」`, error);
  } finally {
    if (button) button.disabled = false;
  }
}

function intervalLabel(secs: number): string {
  if (secs < 60) return `${secs} 秒`;
  if (secs < 3600) return `${Math.round(secs / 60)} 分钟`;
  return `${Math.round(secs / 3600)} 小时`;
}

function renderPlaylistBar(): void {
  const count = playlistIds.size;
  playlistBar.hidden = count === 0;
  if (count > 0) {
    playlistSummary.innerHTML =
      `播放列表 <strong>${count}</strong> 项 · 每 ${intervalLabel(rotationIntervalSecs)}轮换一次`;
  }
  rotationSummary.textContent =
    count === 0
      ? "播放列表为空，在壁纸详情里加入"
      : `播放列表 ${count} 项 · 每 ${intervalLabel(rotationIntervalSecs)}轮换`;
}

function persistPlaylist(): void {
  storeJson("canvas.playlist", [...playlistIds]);
  renderPlaylistBar();
}

async function applyPlaylist(button: HTMLButtonElement): Promise<void> {
  const ids = [...playlistIds].filter((id) =>
    wallpapers.some((item) => item.id === id),
  );
  if (ids.length === 0) {
    toast("播放列表为空，先在壁纸详情里加入壁纸", "error");
    return;
  }
  button.disabled = true;
  try {
    const applied = await setPlaylist(ids, rotationIntervalSecs);
    if (applied.length === 0) {
      throw new Error("后端未接受任何播放列表项（壁纸可能已被删除）");
    }
    if (config) {
      config = {
        ...config,
        playlist_ids: applied,
        playlist_enabled: true,
        playlist_interval_secs: rotationIntervalSecs,
      };
    }
    setMessage(`轮换已应用：${applied.length} 项 · 每 ${intervalLabel(rotationIntervalSecs)}`);
    toast(`轮换播放已开启（${applied.length} 项）`, "success");
  } catch (error) {
    fail("应用轮换", error);
  } finally {
    button.disabled = false;
  }
}

function clearPlaylist(): void {
  if (playlistIds.size === 0) {
    toast("播放列表已经是空的");
    return;
  }
  playlistIds.clear();
  persistPlaylist();
  renderLibrary();
  if (detailItem) syncDetailButtons();
  // 同步停用后端轮换（空列表 = 停用）；失败如实报错，不假装已停
  void setPlaylist([], rotationIntervalSecs)
    .then(() => {
      if (config) {
        config = { ...config, playlist_ids: [], playlist_enabled: false };
      }
      toast("播放列表已清空，轮换已停用", "success");
    })
    .catch((error: unknown) => fail("停用轮换", error));
}

// ---------------------------------------------------------------------------
// 详情抽屉
// ---------------------------------------------------------------------------

function metaRow(label: string, value: string): HTMLDivElement {
  const row = document.createElement("div");
  row.className = "detail-meta-row";
  const dt = document.createElement("dt");
  dt.textContent = label;
  const dd = document.createElement("dd");
  dd.textContent = value;
  row.append(dt, dd);
  return row;
}

function syncDetailButtons(): void {
  if (!detailItem) return;
  const isCurrent = hostStatus.current_id === detailItem.id;
  detailApplyButton.textContent = isCurrent ? "当前壁纸 · 重新应用" : "设为壁纸";
  detailPlaylistButton.textContent = playlistIds.has(detailItem.id)
    ? "移出播放列表"
    : "加入播放列表";
  detailDeleteButton.textContent = deleteConfirmArmed ? "确认删除？" : "删除";
  detailDeleteButton.classList.toggle("is-confirming", deleteConfirmArmed);
  detailHint.textContent = deleteConfirmArmed
    ? "再次点击确认从壁纸库移除（不删除源文件）"
    : "";
}

function openDetail(item: WallpaperItem): void {
  detailItem = item;
  deleteConfirmArmed = false;
  fillPreview(detailPreview, item, true);
  detailTitle.textContent = item.title;
  detailKind.textContent = KIND_LABELS[item.kind];

  const rows: HTMLDivElement[] = [
    metaRow("类型", KIND_LABELS[item.kind]),
    metaRow("来源", item.source_path || "—"),
  ];
  if (item.entry_path && item.entry_path !== item.source_path) {
    rows.push(metaRow("入口文件", item.entry_path));
  }
  if (item.preview_path) rows.push(metaRow("预览图", item.preview_path));
  if (item.scale !== null && item.scale !== 1) {
    rows.push(metaRow("缩放", `${Math.round(item.scale * 100)}%`));
  }
  if (item.playback_rate !== null && item.playback_rate !== 1) {
    rows.push(metaRow("播放速度", `${item.playback_rate}×`));
  }
  rows.push(metaRow("标识", item.id));
  detailMeta.replaceChildren(...rows);

  syncDetailButtons();
  detailScrim.hidden = false;
  detailDrawer.hidden = false;
}

function closeDetail(): void {
  detailItem = null;
  deleteConfirmArmed = false;
  detailScrim.hidden = true;
  detailDrawer.hidden = true;
  detailPreview.replaceChildren(); // 释放大图
}

detailScrim.addEventListener("click", closeDetail);
element<HTMLButtonElement>("detail-close-button").addEventListener("click", closeDetail);
detailApplyButton.addEventListener("click", () => {
  if (detailItem) void activateWallpaper(detailItem, detailApplyButton);
});
detailPlaylistButton.addEventListener("click", () => {
  if (!detailItem) return;
  if (playlistIds.has(detailItem.id)) {
    playlistIds.delete(detailItem.id);
    toast(`已移出播放列表：${detailItem.title}`);
  } else {
    playlistIds.add(detailItem.id);
    toast(`已加入播放列表：${detailItem.title}（共 ${playlistIds.size} 项）`, "success");
  }
  persistPlaylist();
  renderLibrary();
  syncDetailButtons();
});
detailDeleteButton.addEventListener("click", () => {
  if (!detailItem) return;
  if (!deleteConfirmArmed) {
    deleteConfirmArmed = true;
    syncDetailButtons();
    window.setTimeout(() => {
      if (deleteConfirmArmed) {
        deleteConfirmArmed = false;
        syncDetailButtons();
      }
    }, 4000);
    return;
  }
  const item = detailItem;
  void (async () => {
    detailDeleteButton.disabled = true;
    try {
      const removed = await removeWallpaper(item.id);
      if (!removed) throw new Error("壁纸库中不存在该条目（可能已被删除）");
      wallpapers = wallpapers.filter((entry) => entry.id !== item.id);
      playlistIds.delete(item.id);
      persistPlaylist();
      closeDetail();
      renderLibrary();
      setMessage(`已删除「${item.title}」`);
      toast(`已从壁纸库移除：${item.title}`, "success");
    } catch (error) {
      fail(`删除「${item.title}」`, error);
    } finally {
      detailDeleteButton.disabled = false;
      deleteConfirmArmed = false;
      syncDetailButtons();
    }
  })();
});

// ---------------------------------------------------------------------------
// 导入（文件 / 文件夹 / 拖拽共用一条真链路）
// ---------------------------------------------------------------------------

function showImportProgress(done: number, total: number, label: string): void {
  importProgress.hidden = false;
  importProgressText.textContent = label;
  importProgressCount.textContent = total > 0 ? `${done} / ${total}` : "";
  importProgressBar.classList.toggle("is-indeterminate", total === 0);
  importProgressBar.style.width =
    total > 0 ? `${Math.round((done / total) * 100)}%` : "";
}

function hideImportProgress(): void {
  importProgress.hidden = true;
  importProgressBar.classList.remove("is-indeterminate");
  importProgressBar.style.width = "0";
}

function showImportReport(results: ImportResult[]): void {
  const failed = results.filter((result) => !result.ok);
  if (failed.length === 0) {
    importReport.hidden = true;
    return;
  }
  importReportTitle.textContent =
    `导入完成，${failed.length} 项失败`;
  const rows = failed.map((result) => {
    const li = document.createElement("li");
    const path = document.createElement("div");
    path.className = "report-path";
    path.textContent = result.path || "（未知路径）";
    const error = document.createElement("div");
    error.className = "report-error";
    error.textContent = result.error ?? "导入失败";
    li.append(path, error);
    return li;
  });
  importReportList.replaceChildren(...rows);
  importReport.hidden = false;
}

element<HTMLButtonElement>("import-report-close").addEventListener("click", () => {
  importReport.hidden = true;
});

async function runImport(paths: string[]): Promise<void> {
  if (paths.length === 0) return;
  if (importInProgress) {
    toast("已有导入正在进行，请稍候");
    return;
  }
  importInProgress = true;
  importReport.hidden = true;
  showImportProgress(0, paths.length, `正在导入 ${paths.length} 项…`);
  setMessage(`正在导入 ${paths.length} 项…`);
  try {
    // import_paths 一次提交全部路径；进度条以不确定态 + 完成计数呈现真实阶段
    importProgressBar.classList.add("is-indeterminate");
    const results = await importPaths(paths);
    const succeeded = results.filter((result) => result.ok).length;
    showImportProgress(results.length, paths.length, "导入完成，正在刷新壁纸库…");
    wallpapers = await listWallpapers();
    renderLibrary();
    showImportReport(results);
    const summary =
      succeeded === paths.length
        ? `已导入 ${succeeded} 项壁纸`
        : `已导入 ${succeeded} / ${paths.length} 项，${paths.length - succeeded} 项失败`;
    setMessage(summary);
    toast(summary, succeeded === paths.length ? "success" : "error");
  } catch (error) {
    fail("导入", error);
  } finally {
    importInProgress = false;
    hideImportProgress();
  }
}

async function chooseAndImport(kind: "files" | "folder"): Promise<void> {
  try {
    const paths =
      kind === "files" ? await selectWallpaperFiles() : await selectWallpaperFolder();
    if (paths.length === 0) {
      setMessage("已取消选择");
      return;
    }
    await runImport(paths);
  } catch (error) {
    fail(kind === "files" ? "打开文件选择器" : "打开文件夹选择器", error);
  }
}

element<HTMLButtonElement>("import-files-button").addEventListener("click", () => void chooseAndImport("files"));
element<HTMLButtonElement>("import-folder-button").addEventListener("click", () => void chooseAndImport("folder"));
element<HTMLButtonElement>("empty-import-button").addEventListener("click", () => void chooseAndImport("files"));
element<HTMLButtonElement>("empty-folder-button").addEventListener("click", () => void chooseAndImport("folder"));
emptyClearButton.addEventListener("click", () => {
  searchQuery = "";
  searchInput.value = "";
  setFilter("all");
});

// 拖拽：Tauri 原生事件带真实路径；HTML5 只做视觉反馈，浏览器里如实提示
function setDragging(active: boolean): void {
  dropOverlay.hidden = !active;
}

void onNativeDragDrop((event) => {
  if (event.phase === "enter" || event.phase === "over") {
    setDragging(true);
  } else if (event.phase === "leave") {
    setDragging(false);
  } else if (event.phase === "drop") {
    setDragging(false);
    dragDepth = 0;
    if (event.paths.length > 0) void runImport(event.paths);
    else toast("拖放未提供文件路径，未导入任何内容", "error");
  }
})
  .then((unlisten) => {
    unlistenDragDrop = unlisten;
  })
  .catch((error: unknown) => {
    // 拖拽订阅失败不阻塞其它功能，但要让用户知道
    toast(`拖拽导入不可用：${errorMessage(error)}`, "error");
  });

document.addEventListener("dragenter", (event) => {
  event.preventDefault();
  dragDepth += 1;
  setDragging(true);
});
document.addEventListener("dragover", (event) => {
  event.preventDefault();
  if (event.dataTransfer) event.dataTransfer.dropEffect = "copy";
});
document.addEventListener("dragleave", (event) => {
  event.preventDefault();
  dragDepth = Math.max(0, dragDepth - 1);
  if (dragDepth === 0 && !isTauri()) setDragging(false);
});
document.addEventListener("drop", (event) => {
  event.preventDefault();
  dragDepth = 0;
  if (!isTauri()) {
    setDragging(false);
    toast("浏览器预览无法读取本地文件路径，请在 Canvas 应用内拖放导入", "error");
  }
  // Tauri 环境由原生 drag-drop 事件处理（含真实路径），此处不重复导入
});

// ---------------------------------------------------------------------------
// 导航 / 筛选 / 搜索
// ---------------------------------------------------------------------------

const VIEW_TEXT: Record<ViewName, [string, string]> = {
  library: ["壁纸库", "把桌面变成一块活的画布"],
  settings: ["设置", "播放、暂停策略、轮换与任务栏"],
};

function switchView(view: ViewName): void {
  libraryView.hidden = view !== "library";
  settingsView.hidden = view !== "settings";
  const [title, subtitle] = VIEW_TEXT[view];
  viewTitle.textContent = title;
  viewSubtitle.textContent = subtitle;
  for (const button of document.querySelectorAll<HTMLButtonElement>("[data-view]")) {
    const active = button.dataset.view === view;
    button.classList.toggle("is-active", active);
    if (active) button.setAttribute("aria-current", "page");
    else button.removeAttribute("aria-current");
  }
  mainContent.scrollTop = 0;
}

for (const button of document.querySelectorAll<HTMLButtonElement>("[data-view]")) {
  button.addEventListener("click", () => {
    const view = button.dataset.view;
    if (view === "library" || view === "settings") switchView(view);
  });
}

function setFilter(next: FilterKind): void {
  filter = next;
  for (const pill of document.querySelectorAll<HTMLButtonElement>("[data-filter]")) {
    const active = pill.dataset.filter === next;
    pill.classList.toggle("is-active", active);
    pill.setAttribute("aria-selected", String(active));
  }
  renderLibrary();
}

for (const pill of document.querySelectorAll<HTMLButtonElement>("[data-filter]")) {
  pill.addEventListener("click", () => {
    const value = pill.dataset.filter;
    if (
      value === "all" || value === "image" || value === "video" ||
      value === "scene" || value === "web"
    ) {
      setFilter(value);
    }
  });
}

let searchTimer: number | undefined;
searchInput.addEventListener("input", () => {
  window.clearTimeout(searchTimer);
  searchTimer = window.setTimeout(() => {
    searchQuery = searchInput.value.trim().toLowerCase();
    if (libraryView.hidden) switchView("library");
    renderLibrary();
  }, 140);
});

element<HTMLButtonElement>("load-more-button").addEventListener("click", () => {
  renderLibrary(false);
});

element<HTMLButtonElement>("playlist-apply-button").addEventListener("click", (event) => {
  void applyPlaylist(event.currentTarget as HTMLButtonElement);
});
element<HTMLButtonElement>("playlist-clear-button").addEventListener("click", clearPlaylist);
element<HTMLButtonElement>("rotation-apply-button").addEventListener("click", (event) => {
  void applyPlaylist(event.currentTarget as HTMLButtonElement);
});
element<HTMLButtonElement>("rotation-clear-button").addEventListener("click", clearPlaylist);

// ---------------------------------------------------------------------------
// Host 控制 / 刷新 / 更新
// ---------------------------------------------------------------------------

pauseButton.addEventListener("click", () => {
  void (async () => {
    pauseButton.disabled = true;
    try {
      if (hostReachable && hostStatus.state === "playing") {
        await pauseHost();
        toast("渲染已暂停");
      } else {
        await resumeHost();
        toast(hostReachable ? "渲染已恢复" : "引擎已启动");
      }
      await refreshStatus();
    } catch (error) {
      fail("引擎操作", error);
    } finally {
      pauseButton.disabled = false;
      renderStatus();
    }
  })();
});

element<HTMLButtonElement>("refresh-button").addEventListener("click", () => {
  void (async () => {
    try {
      wallpapers = await listWallpapers();
      renderLibrary();
      await refreshStatus();
      setMessage(`已刷新，共 ${wallpapers.length} 项壁纸`);
    } catch (error) {
      fail("刷新壁纸库", error);
    }
  })();
});

async function runCheckUpdate(button: HTMLButtonElement): Promise<void> {
  const original = button.textContent;
  button.disabled = true;
  button.textContent = "检查中…";
  try {
    const info = await checkUpdate();
    let message: string;
    if (info.noRelease) {
      message = `仓库尚无发布版本（当前 v${(info.currentVersion ?? "0.1.0").replace(/^v/, "")}）`;
    } else if (info.available === true) {
      message = `发现新版本${info.version ? ` v${info.version.replace(/^v/, "")}` : ""}` +
        (info.notes ? `：${info.notes}` : "") +
        (info.url ? `（${info.url}）` : "");
    } else if (info.available === false) {
      message = `已是最新版本${info.currentVersion ? `（v${info.currentVersion.replace(/^v/, "")}）` : ""}`;
    } else {
      message = `更新检查返回：${JSON.stringify(info.raw)}`;
    }
    updateResult.textContent = message;
    setMessage(message);
    toast(message, info.available ? "info" : "success");
  } catch (error) {
    updateResult.textContent = `检查更新失败：${errorMessage(error)}`;
    fail("检查更新", error);
  } finally {
    button.disabled = false;
    button.textContent = original;
  }
}

element<HTMLButtonElement>("check-update-button").addEventListener("click", (event) => {
  void runCheckUpdate(event.currentTarget as HTMLButtonElement);
});
element<HTMLButtonElement>("sidebar-update-button").addEventListener("click", (event) => {
  const button = event.currentTarget as HTMLButtonElement;
  switchView("settings");
  void runCheckUpdate(element<HTMLButtonElement>("check-update-button"));
  button.blur();
});

// ---------------------------------------------------------------------------
// 设置
// ---------------------------------------------------------------------------

function checked(id: string): boolean {
  return element<HTMLInputElement>(id).checked;
}
function setChecked(id: string, value: boolean): void {
  element<HTMLInputElement>(id).checked = value;
}

function syncSegmented(containerId: string, attr: string, value: string): void {
  for (const button of element<HTMLDivElement>(containerId).querySelectorAll<HTMLButtonElement>("button")) {
    button.classList.toggle("is-active", button.dataset[attr] === value);
  }
}

function syncSlider(input: HTMLInputElement, output: HTMLOutputElement): void {
  const percent = Number(input.value);
  input.style.setProperty("--fill", `${percent}%`);
  output.value = `${percent}%`;
}

const volumeInput = element<HTMLInputElement>("volume");
const volumeOutput = element<HTMLOutputElement>("volume-output");
const taskbarOpacityInput = element<HTMLInputElement>("taskbar-opacity");
const taskbarOpacityOutput = element<HTMLOutputElement>("taskbar-opacity-output");

function populateSettings(value: AppConfig): void {
  config = value;
  setChecked("pause-fullscreen", value.pause_on_fullscreen);
  setChecked("pause-lock", value.pause_on_lock);
  setChecked("pause-battery", value.pause_on_battery);
  setChecked("muted", value.muted);
  setChecked("autostart", value.autostart);
  syncSegmented("fps-segmented", "fps", String(nearestFps(value.fps_cap)));
  volumeInput.value = String(Math.round(Math.min(1, Math.max(0, value.volume)) * 100));
  syncSlider(volumeInput, volumeOutput);
  // 后端 Config 是播放列表/轮换/任务栏的持久化真相，优先于界面侧缓存
  if (value.playlist_ids.length > 0 || value.playlist_enabled) {
    playlistIds.clear();
    for (const id of value.playlist_ids) playlistIds.add(id);
    persistPlaylist();
  }
  if (value.playlist_interval_secs > 0) {
    rotationIntervalSecs = value.playlist_interval_secs;
    storeJson("canvas.rotationInterval", rotationIntervalSecs);
  }
  taskbarMode = normalizeTaskbarMode(value.taskbar_mode);
  taskbarOpacity = Math.min(1, Math.max(0, value.taskbar_opacity));
  syncSegmented("interval-segmented", "interval", String(nearestInterval(rotationIntervalSecs)));
  syncSegmented("taskbar-segmented", "taskbarMode", taskbarMode);
  taskbarOpacityInput.value = String(Math.round(taskbarOpacity * 100));
  syncSlider(taskbarOpacityInput, taskbarOpacityOutput);
  renderPlaylistBar();
}

const FPS_OPTIONS = [15, 24, 30, 60];
function nearestFps(fps: number): number {
  return FPS_OPTIONS.reduce((best, option) =>
    Math.abs(option - fps) < Math.abs(best - fps) ? option : best,
  );
}
const INTERVAL_OPTIONS = [30, 60, 300, 900, 3600];
function nearestInterval(secs: number): number {
  return INTERVAL_OPTIONS.reduce((best, option) =>
    Math.abs(option - secs) < Math.abs(best - secs) ? option : best,
  );
}

/** 配置保存：合并回完整 Config（不覆盖 current_wallpaper_id / library_path 等），防抖。 */
function scheduleSaveConfig(patch: Partial<AppConfig>): void {
  if (!config) {
    toast("设置尚未加载完成，请稍候再试", "error");
    return;
  }
  config = { ...config, ...patch };
  window.clearTimeout(saveTimer);
  saveTimer = window.setTimeout(() => {
    if (!config) return;
    const snapshot = config;
    void saveConfig(snapshot)
      .then(() => setMessage("设置已保存"))
      .catch((error: unknown) => fail("保存设置", error));
  }, 350);
}

for (const [id, key] of [
  ["pause-fullscreen", "pause_on_fullscreen"],
  ["pause-lock", "pause_on_lock"],
  ["pause-battery", "pause_on_battery"],
  ["muted", "muted"],
  ["autostart", "autostart"],
] as Array<[string, keyof AppConfig]>) {
  element<HTMLInputElement>(id).addEventListener("change", (event) => {
    scheduleSaveConfig({ [key]: (event.currentTarget as HTMLInputElement).checked });
  });
}

for (const button of element<HTMLDivElement>("fps-segmented").querySelectorAll<HTMLButtonElement>("button")) {
  button.addEventListener("click", () => {
    const fps = Number(button.dataset.fps);
    syncSegmented("fps-segmented", "fps", String(fps));
    scheduleSaveConfig({ fps_cap: fps });
  });
}

volumeInput.addEventListener("input", () => {
  syncSlider(volumeInput, volumeOutput);
  scheduleSaveConfig({ volume: Number(volumeInput.value) / 100 });
});

for (const button of element<HTMLDivElement>("interval-segmented").querySelectorAll<HTMLButtonElement>("button")) {
  button.addEventListener("click", () => {
    rotationIntervalSecs = Number(button.dataset.interval);
    storeJson("canvas.rotationInterval", rotationIntervalSecs);
    syncSegmented("interval-segmented", "interval", String(rotationIntervalSecs));
    renderPlaylistBar();
    setMessage(`轮换间隔已设为 ${intervalLabel(rotationIntervalSecs)}，点「应用轮换」生效`);
  });
}

for (const button of element<HTMLDivElement>("taskbar-segmented").querySelectorAll<HTMLButtonElement>("button")) {
  button.addEventListener("click", () => {
    taskbarMode = (button.dataset.taskbarMode ?? "off") as TaskbarThemeMode;
    storeJson("canvas.taskbarMode", taskbarMode);
    syncSegmented("taskbar-segmented", "taskbarMode", taskbarMode);
    taskbarNote.textContent = "模式已选，点「应用任务栏主题」生效";
  });
}

taskbarOpacityInput.addEventListener("input", () => {
  syncSlider(taskbarOpacityInput, taskbarOpacityOutput);
  taskbarOpacity = Number(taskbarOpacityInput.value) / 100;
  storeJson("canvas.taskbarOpacity", taskbarOpacity);
  taskbarNote.textContent = "不透明度已调整，点「应用任务栏主题」生效";
});

element<HTMLButtonElement>("taskbar-apply-button").addEventListener("click", (event) => {
  const button = event.currentTarget as HTMLButtonElement;
  void (async () => {
    button.disabled = true;
    try {
      const detail = await applyTaskbarTheme(taskbarMode, taskbarOpacity);
      if (config) {
        config = { ...config, taskbar_mode: taskbarMode, taskbar_opacity: taskbarOpacity };
      }
      const label = { system: "关闭", clear: "全透明", blur: "毛玻璃", acrylic: "亚克力" }[taskbarMode];
      taskbarNote.textContent = `已应用：${label} · 不透明度 ${Math.round(taskbarOpacity * 100)}% · ${detail}`;
      setMessage(taskbarNote.textContent);
      toast("任务栏主题已应用", "success");
    } catch (error) {
      taskbarNote.textContent = `应用失败：${errorMessage(error)}`;
      fail("应用任务栏主题", error);
    } finally {
      button.disabled = false;
    }
  })();
});

// ---------------------------------------------------------------------------
// 键盘 / 可见性 / 关闭释放
// ---------------------------------------------------------------------------

document.addEventListener("keydown", (event) => {
  if (event.key === "Escape") {
    if (!detailDrawer.hidden) closeDetail();
    else if (!importReport.hidden) importReport.hidden = true;
    return;
  }
  if (event.key === "/" && document.activeElement !== searchInput) {
    const target = event.target as HTMLElement | null;
    if (target && (target.tagName === "INPUT" || target.tagName === "TEXTAREA")) return;
    event.preventDefault();
    switchView("library");
    searchInput.focus();
  }
});

document.addEventListener("visibilitychange", () => {
  document.body.classList.toggle("is-hidden", document.hidden);
  if (document.hidden) {
    window.clearInterval(pollTimer); // 隐藏停轮询
    pollTimer = undefined;
  } else {
    startPolling();
    void refreshStatus();
  }
});

/** 面板关闭释放：停一切定时器/观察器/订阅，清缓存与图片，进程不留前端残留。 */
function releaseResources(): void {
  if (released) return;
  released = true;
  window.clearInterval(pollTimer);
  window.clearTimeout(saveTimer);
  window.clearTimeout(searchTimer);
  previewObserver.disconnect();
  loadMoreObserver.disconnect();
  unlistenDragDrop?.();
  unlistenDragDrop = null;
  previewCache.clear();
  for (const img of document.querySelectorAll("img")) img.removeAttribute("src");
  toastStack.replaceChildren();
}
window.addEventListener("pagehide", releaseResources);
window.addEventListener("beforeunload", releaseResources);

// ---------------------------------------------------------------------------
// 初始化
// ---------------------------------------------------------------------------

async function initialize(): Promise<void> {
  renderLibrary();
  renderPlaylistBar();
  startPolling();
  const [itemsResult, statusResult, configResult] = await Promise.allSettled([
    listWallpapers(),
    getStatus(),
    getConfig(),
  ]);

  if (itemsResult.status === "fulfilled") {
    wallpapers = itemsResult.value;
    // 清掉播放列表里已不存在的 id
    const known = new Set(wallpapers.map((item) => item.id));
    for (const id of [...playlistIds]) {
      if (!known.has(id)) playlistIds.delete(id);
    }
    persistPlaylist();
  } else {
    fail("读取壁纸库", itemsResult.reason);
  }
  if (statusResult.status === "fulfilled") {
    hostStatus = statusResult.value;
    hostReachable = true;
  }
  if (configResult.status === "fulfilled") {
    populateSettings(configResult.value);
  } else {
    fail("读取设置", configResult.reason);
  }

  renderStatus();
  renderLibrary();
  if (!isTauri()) {
    setMessage("浏览器预览 · 示例数据（写操作需在 Canvas 应用内执行）");
  } else if (wallpapers.length > 0) {
    setMessage(`共 ${wallpapers.length} 项壁纸，拖放文件可继续导入`);
  }
}

void initialize();
