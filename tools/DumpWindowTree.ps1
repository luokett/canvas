param(
    [string]$RootClass = 'Shell_TrayWnd',
    [int]$Depth = 3
)

Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public class Tree
{
    public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr hWnd, EnumProc cb, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder text, int count);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT rect);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetParent(IntPtr h);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
"@

$root = [Tree]::FindWindowW($RootClass, $null)
if ($root -eq [IntPtr]::Zero) { Write-Output ("NO WINDOW FOR CLASS {0}" -f $RootClass); exit 1 }

function Describe([IntPtr]$h, [int]$depth)
{
    $cls = New-Object System.Text.StringBuilder 128
    [void][Tree]::GetClassNameW($h, $cls, 128)
    $txt = New-Object System.Text.StringBuilder 128
    [void][Tree]::GetWindowTextW($h, $txt, 128)
    $procId = 0
    [void][Tree]::GetWindowThreadProcessId($h, [ref]$procId)
    $r = New-Object Tree+RECT
    [void][Tree]::GetWindowRect($h, [ref]$r)
    $name = (Get-Process -Id $procId -ErrorAction SilentlyContinue).ProcessName
    '{0}{1,-8} pid={2,-6} {3,-18} vis={4,-5} {5},{6} {7}x{8} class="{9}" title="{10}"' -f (
        ('  ' * $depth)), ('0x{0:X}' -f $h.ToInt64()), $procId, $name, [Tree]::IsWindowVisible($h),
        $r.Left, $r.Top, ($r.Right - $r.Left), ($r.Bottom - $r.Top), $cls.ToString(), $txt.ToString()
}

Describe $root 0
$script:rows = New-Object System.Collections.ArrayList
$cb = [Tree+EnumProc] {
    param($h, $l)
    $depth = 0
    $parent = [Tree]::GetParent($h)
    while ($parent -ne [IntPtr]::Zero -and $depth -lt 8) { $depth++; $parent = [Tree]::GetParent($parent) }
    [void]$script:rows.Add([pscustomobject]@{ Handle = $h; Depth = $depth })
    return $true
}
[void][Tree]::EnumChildWindows($root, $cb, [IntPtr]::Zero)

# Depth relative to the root window itself.
$rootDepth = 0
$p = [Tree]::GetParent($root)
while ($p -ne [IntPtr]::Zero) { $rootDepth++; $p = [Tree]::GetParent($p) }
foreach ($row in $script:rows) {
    $relative = $row.Depth - $rootDepth
    if ($relative -gt $Depth) { continue }
    Describe $row.Handle $relative
}

