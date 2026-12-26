# GUI test for the real dist\magic_jewelry.exe via SendInput + screenshots.
#
# Scenario: boot (title) -> Enter starts the game -> move/rotate/soft drop -> pause
# check (the playfield crop stays byte-identical while the frame handler keeps the
# side animations running) -> resume -> F1 controls overlay (freezes the whole
# picture and music; on that frozen frame F2 cycles the video filter and F3 cycles
# the mod packs with byte-exact restoration; Esc closes the overlay without quitting)
# -> Esc quits with code 0.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\gui_test.ps1 -Exe .\dist\magic_jewelry.exe -OutDir .\build\gui
#requires -Version 5.1
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [string]$OutDir = (Join-Path $PSScriptRoot '..\build\gui')
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class GuiTest {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] public struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit)] public struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; [FieldOffset(8)] public MOUSEINPUT mi; }
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] a, int size);
    [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint mapType);
    public static void Key(ushort vk, bool down) {
        bool ext = (vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E || vk == 0x90 || vk == 0x6F || vk == 0xA3 || vk == 0xA5;
        INPUT[] a = new INPUT[1]; a[0].type = 1;
        a[0].ki.wVk = vk; a[0].ki.wScan = (ushort)MapVirtualKey(vk, 0);
        a[0].ki.dwFlags = (down ? 0u : 2u) | (ext ? 1u : 0u);
        SendInput(1, a, Marshal.SizeOf(typeof(INPUT)));
    }
    public static void Tap(ushort vk, int ms) { Key(vk, true); System.Threading.Thread.Sleep(ms); Key(vk, false); }
}
"@
[GuiTest]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

function Focus-Win([IntPtr]$h) {
    [GuiTest]::BringWindowToTop($h) | Out-Null
    [GuiTest]::SetForegroundWindow($h) | Out-Null
    Start-Sleep -Milliseconds 120
}
function Get-Sha([string]$path) { (Get-FileHash $path -Algorithm SHA256).Hash }
# Save the client area, optionally cropped to a logical 256x240 rectangle (lx, ly, lw, lh).
function Save-Shot([IntPtr]$h, [string]$path, [int]$lx = 0, [int]$ly = 0, [int]$lw = 256, [int]$lh = 240) {
    $cr = New-Object GuiTest+RECT; [GuiTest]::GetClientRect($h, [ref]$cr) | Out-Null
    $pt = New-Object GuiTest+POINT; [GuiTest]::ClientToScreen($h, [ref]$pt) | Out-Null
    $w = $cr.R - $cr.L; $hh = $cr.B - $cr.T
    $sx = $w / 256.0; $sy = $hh / 240.0
    $cx = [int][Math]::Round($lx * $sx); $cy = [int][Math]::Round($ly * $sy)
    $cw = [int][Math]::Round($lw * $sx); $ch = [int][Math]::Round($lh * $sy)
    if ($cx -lt 0) { $cx = 0 }; if ($cy -lt 0) { $cy = 0 }
    if ($cx + $cw -gt $w) { $cw = $w - $cx }; if ($cy + $ch -gt $hh) { $ch = $hh - $cy }
    $bmp = New-Object System.Drawing.Bitmap $cw, $ch
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($pt.X + $cx, $pt.Y + $cy, 0, 0, (New-Object System.Drawing.Size $cw, $ch)); $g.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
    Write-Host "shot: $path (${cw}x${ch})"
}
function Start-App([string]$exePath) {
    $p = Start-Process -FilePath $exePath -PassThru
    $h = [IntPtr]::Zero
    for ($i = 0; $i -lt 80 -and $h -eq [IntPtr]::Zero; $i++) {
        Start-Sleep -Milliseconds 100; $p.Refresh(); $h = $p.MainWindowHandle
    }
    if ($h -eq [IntPtr]::Zero) { try { $p.Kill() } catch { }; throw 'window did not appear' }
    Start-Sleep -Milliseconds 800
    Focus-Win $h
    return @{ Proc = $p; Win = $h }
}
function Stop-App($game, [string]$label) {
    $p = $game.Proc; $h = $game.Win
    Focus-Win $h
    [GuiTest]::Tap(0x1B, 60)          # Esc: close overlay or quit
    if (-not $p.WaitForExit(3000)) {
        try { Save-Shot $h (Join-Path $OutDir ('fail_' + $label + '.png')) } catch { }
        try { $p.Kill() } catch { }
        throw "$label`: Esc did not quit"
    }
    if ($p.ExitCode -ne 0) { throw "$label`: exit code $($p.ExitCode)" }
    Write-Host "$label`: clean exit, code 0"
}

$exePath = (Resolve-Path $Exe).Path
$game = Start-App $exePath
$h = $game.Win
Save-Shot $h (Join-Path $OutDir 'boot_title.png')

# Enter = Start: title attract -> screen build (about 6 frames) -> play
[GuiTest]::Tap(0x0D, 80)
Start-Sleep -Milliseconds 1000
Save-Shot $h (Join-Path $OutDir 'play_start.png')

# hold Right (VK_RIGHT 0x27), rotate with X (0x58), hold Down (VK_DOWN 0x28) for a soft drop
[GuiTest]::Key(0x27, $true); Start-Sleep -Milliseconds 260; [GuiTest]::Key(0x27, $false)
[GuiTest]::Tap(0x58, 70)
Start-Sleep -Milliseconds 150
[GuiTest]::Key(0x28, $true); Start-Sleep -Milliseconds 420; [GuiTest]::Key(0x28, $false)
Start-Sleep -Milliseconds 200
Save-Shot $h (Join-Path $OutDir 'play_moved.png')

# Pause check: Enter toggles the game pause.  The side sprites keep animating in the
# frame handler (as in the original), so compare the playfield interior crop.
[GuiTest]::Tap(0x0D, 70)
Start-Sleep -Milliseconds 300
$pa = Join-Path $OutDir 'pause_a.png'; $pb = Join-Path $OutDir 'pause_b.png'
Save-Shot $h $pa 46 8 104 224
Start-Sleep -Milliseconds 800
Save-Shot $h $pb 46 8 104 224
$ha = (Get-FileHash $pa -Algorithm SHA256).Hash
$hb = (Get-FileHash $pb -Algorithm SHA256).Hash
if ($ha -ne $hb) { throw 'pause: playfield kept changing while paused' }
Write-Host 'pause: playfield crop frozen (two shots 0.8 s apart are byte-identical)'
[GuiTest]::Tap(0x0D, 70)               # resume
Start-Sleep -Milliseconds 350

# F1 controls overlay: freezes the whole picture; two shots half a second apart match.
[GuiTest]::Tap(0x70, 60)               # VK_F1
Start-Sleep -Milliseconds 350
$ha1 = Join-Path $OutDir 'help.png'; $ha2 = Join-Path $OutDir 'help_frozen.png'
Save-Shot $h $ha1
Start-Sleep -Milliseconds 500
Save-Shot $h $ha2
$hBase = Get-Sha $ha1
if ($hBase -ne (Get-Sha $ha2)) { throw 'help overlay: picture kept changing while help is open' }
Write-Host 'help: whole picture frozen while the overlay is open'

# While the overlay is open the game is frozen, so the frame is static.  Use it to verify
# F2 video filters and F3 mod packs with byte-exact restoration (toast lives ~2 s = 120 frames).
# F2 x4: OFF -> LINEAR -> SHARP -> SCANLINES -> SCALE2X
for ($i = 0; $i -lt 4; $i++) {
    Focus-Win $h
    [GuiTest]::Tap(0x71, 50)           # VK_F2
    Start-Sleep -Milliseconds 120
}
Start-Sleep -Milliseconds 250
$fs = Join-Path $OutDir 'filter_scale2x.png'
Save-Shot $h $fs
if ((Get-Sha $fs) -eq $hBase) { throw 'filter: F2 did not change the frozen frame' }
Write-Host 'filter: F2 changed the frozen frame (SCALE2X screenshot saved)'
# F2 x3 back to OFF; wait for the toast badge to expire
for ($i = 0; $i -lt 3; $i++) {
    Focus-Win $h
    [GuiTest]::Tap(0x71, 50)
    Start-Sleep -Milliseconds 120
}
Start-Sleep -Milliseconds 2300
$fr = Join-Path $OutDir 'filter_restored.png'
Save-Shot $h $fr
if ((Get-Sha $fr) -ne $hBase) { throw 'filter: OFF did not restore the frozen frame exactly' }
Write-Host 'filter: OFF restored the frozen frame byte-identically'

# F3 mod packs: sample packs must be reachable from the exe (mods next to it or one level up).
$exeDir = Split-Path -Parent $exePath
$modsDir = @((Join-Path $exeDir 'mods'), (Join-Path (Split-Path -Parent $exeDir) 'mods')) |
    Where-Object { Test-Path (Join-Path $_ 'hd_smooth_2x') } | Select-Object -First 1
if (-not $modsDir) { throw 'mod: mods\hd_smooth_2x not found next to the exe or one level up' }
# ORIGINAL -> hd_smooth_2x -> template_1x -> ORIGINAL (sorted pack order)
Focus-Win $h
[GuiTest]::Tap(0x72, 50)               # VK_F3
Start-Sleep -Milliseconds 300
$mm = Join-Path $OutDir 'mod_hd.png'
Save-Shot $h $mm
if ((Get-Sha $mm) -eq $hBase) { throw 'mod: F3 did not change the frozen frame (hd_smooth_2x missing?)' }
Write-Host 'mod: F3 switched to hd_smooth_2x (mod_hd.png saved)'
Focus-Win $h
[GuiTest]::Tap(0x72, 50)               # template_1x (exact 1x sheets -> same pixels as ORIGINAL)
Start-Sleep -Milliseconds 2300
$mt = Join-Path $OutDir 'mod_template_1x.png'
Save-Shot $h $mt
if ((Get-Sha $mt) -ne $hBase) { throw 'mod: template_1x sheets do not match the original frame' }
Write-Host 'mod: template_1x matches the original frozen frame byte-identically'
Focus-Win $h
[GuiTest]::Tap(0x72, 50)               # ORIGINAL
Start-Sleep -Milliseconds 2300
$mr = Join-Path $OutDir 'mod_restored.png'
Save-Shot $h $mr
if ((Get-Sha $mr) -ne $hBase) { throw 'mod: ORIGINAL did not restore the frozen frame exactly' }
Write-Host 'mod: ORIGINAL restored the frozen frame byte-identically'

[GuiTest]::Tap(0x1B, 60)               # Esc closes help only
Start-Sleep -Milliseconds 350
Save-Shot $h (Join-Path $OutDir 'help_closed.png')
if ($game.Proc.HasExited) { throw 'Esc on help overlay quit the app' }

Stop-App $game 'main'
Write-Host 'GUI TEST OK'
