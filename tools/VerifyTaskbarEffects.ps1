param(
    [string]$Exe = 'd:\VSCODE\Canvas\build-ninja\shell_effects_smoke_test.exe',
    [string]$OutDir = 'd:\VSCODE\Canvas\temp',
    [string]$Mode = 'clear',
    [int]$Alpha = 96,
    [int]$HoldMs = 4000
)

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class Tb
{
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr hWnd);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
"@

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# The taskbar window rect is not authoritative for where the taskbar is painted
# (Win11 composites it), so capture the bottom strip of the primary screen.
$screen = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$stripHeight = 120
Write-Output ("SCREEN {0}x{1}" -f $screen.Width, $screen.Height)

function Capture([string]$name)
{
    $bmp = New-Object System.Drawing.Bitmap $screen.Width, $stripHeight
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($screen.Left, ($screen.Bottom - $stripHeight), 0, 0,
        (New-Object System.Drawing.Size($screen.Width, $stripHeight)))
    $g.Dispose()
    $path = Join-Path $OutDir ("taskbar-$name.png")
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Output ("CAPTURED {0}" -f $path)
}

Capture 'base'

$log = Join-Path $OutDir 'shell_effects_smoke_test.log'
$handle = Start-Process -FilePath $Exe -ArgumentList @('--mode', $Mode, '--alpha', $Alpha, '--hold', $HoldMs) `
    -RedirectStandardOutput $log -NoNewWindow -PassThru
[System.Threading.Thread]::Sleep(1200)
Capture $Mode
$handle.WaitForExit()
[System.Threading.Thread]::Sleep(500)
Capture 'restored'

if (Test-Path $log) { (Get-Content $log -Raw).Trim() }
Write-Output ("EXIT={0}" -f $handle.ExitCode)
