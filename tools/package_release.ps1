# Package a release build: collect runtime files from the build dir into
# release/DesktopCanvas-<version>-win-x64 and zip it. Runtime files only;
# tests and build intermediates are excluded.
#
# Usage (from repo root):
#   powershell -ExecutionPolicy Bypass -File tools/package_release.ps1
#   powershell -ExecutionPolicy Bypass -File tools/package_release.ps1 -Version 1.2.1 -NoZip
#
# NOTE: PowerShell 5.1 reads .ps1 as ANSI, so keep this file ASCII-only.
param(
    [string]$Version = "",
    [string]$BuildDir = "build-ninja",
    [string]$OutDir = "release",
    [string]$WallpapersDir = "",   # bundled wallpapers source; defaults to the existing package
    [switch]$NoZip
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot   # repo root (this script lives in tools/)

if (-not $Version) {
    # Single source of the version: project(DesktopCanvas VERSION x.y.z) in CMakeLists.txt
    $cmake = Get-Content (Join-Path $root "CMakeLists.txt") -Raw
    if ($cmake -match 'project\(DesktopCanvas VERSION ([0-9][0-9.]*)[\s\)]') { $Version = $Matches[1] }
    else { throw "Cannot parse version from CMakeLists.txt" }
}

$build = Join-Path $root $BuildDir
$out = Join-Path $root $OutDir
$pkgName = "DesktopCanvas-$Version-win-x64"
$pkg = Join-Path $out $pkgName

if (-not (Test-Path $build)) { throw "Build dir not found: $build" }
if (Test-Path $pkg) { Remove-Item $pkg -Recurse -Force }
New-Item -ItemType Directory -Path $pkg -Force | Out-Null

# Top-level files: main app, video tools, shell runtime, WebView2 loader, MinGW runtime.
$files = @(
    "desktop_canvas.exe",
    "mf_video_player.exe",
    "mf_proxy_generator.exe",
    "canvas_shell_host.exe",
    "CanvasExplorerProbe.dll",
    "CanvasXamlPlugin.dll",
    "WebView2Loader.dll",
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "libwinpthread-1.dll"
) + @(Get-ChildItem $build -Filter "Qt6*.dll" -File | Select-Object -ExpandProperty Name)

# Runtime directories: Qt plugins, mpv runtime, brand font.
$dirs = @("platforms", "styles", "imageformats", "multimedia",
          "networkinformation", "tls", "iconengines", "generic", "mpv", "fonts")

foreach ($f in $files) {
    $src = Join-Path $build $f
    if (Test-Path $src) { Copy-Item $src $pkg -Force } else { Write-Warning "Missing file: $f" }
}
foreach ($d in $dirs) {
    $src = Join-Path $build $d
    if (Test-Path $src) { Copy-Item $src (Join-Path $pkg $d) -Recurse -Force } else { Write-Warning "Missing dir: $d" }
}

# Bundled wallpapers are content (not in the build dir); reuse the existing package's copy.
if (-not $WallpapersDir) {
    $WallpapersDir = Get-ChildItem $out -Directory -Filter "DesktopCanvas-*-win-x64" -ErrorAction SilentlyContinue |
        ForEach-Object { Join-Path $_.FullName "default-wallpapers" } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}
if ($WallpapersDir -and (Test-Path $WallpapersDir)) {
    Copy-Item $WallpapersDir (Join-Path $pkg "default-wallpapers") -Recurse -Force
} else {
    Write-Warning "default-wallpapers not found; pass -WallpapersDir or drop it in manually."
}

$readme = @"
DesktopCanvas $Version
===================

Run: double-click desktop_canvas.exe.

Included:
- DesktopCanvas and Qt runtime
- Media Foundation video player and proxy processes
- mpv video runtime
- WebView2Loader.dll
- Canvas Shell Host, Explorer Probe, and XAML plugin
- DesktopCanvas brand font
- Bundled sample wallpapers

Requirements: Windows 10/11 x64. WebView2 Runtime is recommended.

Shell effects:
- Taskbar and Explorer window effects are controlled by the Shell runtime.
- Canvas reconnects after Explorer restarts.
- Select the System Default mode in Canvas settings to restore the default look.
- Tests and build intermediates are excluded from this release package.
"@
Set-Content -Path (Join-Path $pkg "README.txt") -Value $readme -Encoding UTF8

Write-Output "Package dir: $pkg"
if (-not $NoZip) {
    $zip = Join-Path $out "$pkgName.zip"
    if (Test-Path $zip) { Remove-Item $zip -Force }
    Compress-Archive -Path $pkg -DestinationPath $zip -Force
    Write-Output "Zip: $zip"
}
