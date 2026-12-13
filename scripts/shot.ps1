# Screenshot every window of metro.exe from -GameDir into -Out (PNG), even on another virtual desktop
# (PrintWindow with PW_RENDERFULLCONTENT). usage: shot.ps1 -GameDir <install> -Out <dir> [-Tag name]
param([Parameter(Mandatory)][string]$GameDir, [Parameter(Mandatory)][string]$Out, [string]$Tag = (Get-Date -Format 'HHmmss'))
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Shot {
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, System.Text.StringBuilder s, int n);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  public struct RECT { public int L, T, R, B; }
}
'@
New-Item -ItemType Directory -Force $Out | Out-Null
$procs = @(Get-Process metro -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$GameDir\metro.exe" -and $_.Responding }  <# a hung window blocks PrintWindow #> | Sort-Object StartTime)
$i = 0
foreach ($p in $procs) {
    $i++
    $found = [IntPtr]::Zero
    [Shot]::EnumWindows({ param($h, $l) $pid2 = 0; [void][Shot]::GetWindowThreadProcessId($h, [ref]$pid2)
        $c = New-Object System.Text.StringBuilder 64; [void][Shot]::GetClassName($h, $c, 64)
        if ($pid2 -eq $p.Id -and $c.ToString() -eq '_uengine_') { $script:found = $h; return $false }; return $true }, [IntPtr]::Zero) | Out-Null
    if ($found -eq [IntPtr]::Zero) { "copy ${i}: no window"; continue }
    $r = New-Object Shot+RECT; [void][Shot]::GetClientRect($found, [ref]$r)
    $w = [math]::Max(1, $r.R - $r.L); $hgt = [math]::Max(1, $r.B - $r.T)
    $bmp = New-Object System.Drawing.Bitmap $w, $hgt
    $g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    $ok = [Shot]::PrintWindow($found, $dc, 3)  # PW_CLIENTONLY | PW_RENDERFULLCONTENT
    $g.ReleaseHdc($dc); $g.Dispose()
    if ($w -gt 960) { $s = New-Object System.Drawing.Bitmap $bmp, 960, ([int]($hgt * 960 / $w)); $bmp.Dispose(); $bmp = $s }
    $f = Join-Path $Out "$Tag-copy$i.png"; $bmp.Save($f, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    "copy ${i}: $f (${w}x$hgt, PrintWindow=$ok)"
}
