# Check and repair the mandatory integrity label on the project directory.
#
# WHY THIS EXISTS
#   Once a directory carries "Low Mandatory Level", every process started from it
#   runs at low integrity. UIPI then blocks all of its interaction with explorer:
#   the tray icon never appears, the desktop wallpaper cannot be attached, and
#   taskbar restyling silently does nothing. The app itself reports no error.
#   A known trigger is a security product deciding the directory is untrusted.
#
# USAGE
#   powershell -ExecutionPolicy Bypass -File tools\CheckIntegrity.ps1
#   powershell -ExecutionPolicy Bypass -File tools\CheckIntegrity.ps1 -Fix
#
# Without -Fix it only reports. -Fix needs an elevated shell.
#
# NOTE: keep this file ASCII-only. Windows PowerShell 5.1 reads .ps1 as ANSI,
# so non-ASCII characters get mangled and break the parser.

param(
    [switch]$Fix,
    [string]$Path = (Split-Path -Parent $PSScriptRoot)
)

$ErrorActionPreference = 'Stop'

$LowLabelSid = 'S-1-16-4096'
$MediumLabelSid = 'S-1-16-8192'

function Get-IntegrityLabel([string]$dir) {
    $sddl = (Get-Acl $dir).Sddl
    if ($sddl -match $LowLabelSid) { return 'Low' }
    if ($sddl -match $MediumLabelSid) { return 'Medium' }
    return 'None'
}

Write-Host "Directory: $Path"
if (-not (Test-Path $Path)) {
    Write-Host "ERROR: directory does not exist." -ForegroundColor Red
    exit 1
}

$label = Get-IntegrityLabel $Path
Write-Host "Integrity label: $label"

if ($label -ne 'Low') {
    Write-Host "OK: label is fine, nothing to do." -ForegroundColor Green
    exit 0
}

Write-Host ""
Write-Host "WARNING: Low Mandatory Level detected." -ForegroundColor Red
Write-Host "  Processes started from this directory run at low integrity, which causes:"
Write-Host "    - tray icon not showing"
Write-Host "    - desktop wallpaper failing to attach (floating small window)"
Write-Host "    - taskbar restyle / explorer injection having no effect"
Write-Host ""

if (-not $Fix) {
    Write-Host "Run again with -Fix to repair (needs an elevated shell):"
    Write-Host "  icacls `"$Path`" /setintegritylevel Medium /T /C"
    exit 2
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$isAdmin = (New-Object Security.Principal.WindowsPrincipal $identity).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host "ERROR: -Fix needs an elevated shell." -ForegroundColor Red
    exit 3
}

# Repair the directory itself first, then recurse. Two steps on purpose: the
# directory entry is the one that matters, so if the recursive pass is
# interrupted the root is already correct.
Write-Host "Repairing..."
& icacls $Path /setintegritylevel Medium | Out-Null
& icacls $Path /setintegritylevel Medium /T /C 2>&1 | Select-Object -Last 3

$after = Get-IntegrityLabel $Path
Write-Host "Integrity label after repair: $after"
if ($after -eq 'Low') {
    Write-Host "FAILED: something is protecting that label (likely a security product)." -ForegroundColor Red
    Write-Host "Try disabling its self-protection first, or repair from safe mode."
    exit 4
}

Write-Host "DONE. Restart desktop_canvas.exe." -ForegroundColor Green
exit 0
