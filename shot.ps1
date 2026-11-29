Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class C {
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lp);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  public delegate bool EnumProc(IntPtr h, IntPtr lp);
  public struct RECT { public int L,T,R,B; }
  public struct POINT { public int X,Y; }
}
"@
$proc = Get-Process RainbowSix -ErrorAction Stop | Select-Object -First 1
$script:pid_ = $proc.Id
$script:best = [IntPtr]::Zero; $script:area = 0
$cb = [C+EnumProc]{ param($h,$lp)
  $p = 0
  [C]::GetWindowThreadProcessId($h, [ref]$p) | Out-Null
  if ($p -ne $script:pid_) { return $true }
  if (-not [C]::IsWindowVisible($h)) { return $true }
  $r = New-Object C+RECT
  [C]::GetClientRect($h, [ref]$r) | Out-Null
  $a = ($r.R-$r.L)*($r.B-$r.T)
  if ($a -gt $script:area) { $script:area = $a; $script:best = $h }
  return $true
}
[C]::EnumWindows($cb, [IntPtr]::Zero) | Out-Null
if ($script:best -eq [IntPtr]::Zero) { Write-Output "no window"; exit 1 }
$r = New-Object C+RECT; [C]::GetClientRect($script:best, [ref]$r) | Out-Null
$pt = New-Object C+POINT; [C]::ClientToScreen($script:best, [ref]$pt) | Out-Null
$w = $r.R-$r.L; $h = $r.B-$r.T
$bmp = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($pt.X, $pt.Y, 0, 0, (New-Object System.Drawing.Size($w,$h)))
$g.Dispose()
$out = "C:\Users\Admin\Documents\Software\parabellum\esp\esp_shot.png"
$bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
Write-Output "saved $out  ${w}x${h} at ($($pt.X),$($pt.Y))"
