#requires -Version 5.1
<#
.SYNOPSIS
  Installs (only if missing) the portable SDL2 static Windows build kit.

.DESCRIPTION
  Kit directory: -KitDir, or $env:SDL2_KIT_DIR, or default %LOCALAPPDATA%\sdl2-win-kit

  Layout inside the kit directory:
    <kit>\mingw64\bin\x86_64-w64-mingw32-gcc.exe   winlibs GCC 16.2.0 (x86_64, UCRT, posix-seh)
    <kit>\mingw64\bin\objdump.exe
    <kit>\SDL2-2.32.10\x86_64-w64-mingw32\include\SDL2\SDL.h
    <kit>\SDL2-2.32.10\x86_64-w64-mingw32\lib\libSDL2.a, libSDL2main.a

  Missing parts are downloaded from GitHub releases and extracted with tar.exe
  (fallback: Expand-Archive). Safe to run repeatedly; does nothing if complete
  (use -Force to re-download). No administrator rights are needed.

.PARAMETER KitDir
  Where to install the kit. Default: %LOCALAPPDATA%\sdl2-win-kit

.PARAMETER Force
  Re-download and replace mingw64 and SDL2 even if they already exist.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File setup.ps1
#>
[CmdletBinding()]
param(
    [string]$KitDir = "",
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

# Pinned, verified download links (keep in sync with SKILL.md):
$Sdl2Version = '2.32.10'
$Sdl2Url     = "https://github.com/libsdl-org/SDL/releases/download/release-$Sdl2Version/SDL2-devel-$Sdl2Version-mingw.zip"
$WinlibsUrl  = 'https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-23.1.3-14.0.0-ucrt-r3/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r3.zip'

if (-not $KitDir) {
    if ($env:SDL2_KIT_DIR) { $KitDir = $env:SDL2_KIT_DIR } else { $KitDir = Join-Path $env:LOCALAPPDATA 'sdl2-win-kit' }
}
$KitDir = [IO.Path]::GetFullPath($KitDir)

$gcc      = Join-Path $KitDir 'mingw64\bin\x86_64-w64-mingw32-gcc.exe'
$objdump  = Join-Path $KitDir 'mingw64\bin\objdump.exe'
$sdlRoot  = Join-Path $KitDir "SDL2-$Sdl2Version"
$sdlLib   = Join-Path $sdlRoot 'x86_64-w64-mingw32\lib'
$sdlInc   = Join-Path $sdlRoot 'x86_64-w64-mingw32\include'
$sdlA     = Join-Path $sdlLib 'libSDL2.a'
$sdlMainA = Join-Path $sdlLib 'libSDL2main.a'

function Write-Step([string]$Msg) { Write-Host "==> $Msg" }

function Get-RemoteFile([string]$Url, [string]$Dest) {
    $parent = Split-Path -Parent $Dest
    if (-not (Test-Path $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    $part = "$Dest.part"
    if (Test-Path $part) { Remove-Item -Force $part }
    Write-Step "Downloading $Url"
    $curl = Get-Command curl.exe -ErrorAction SilentlyContinue
    if ($curl) {
        & $curl.Source -L --fail --retry 3 --connect-timeout 30 -sS -o $part $Url
        if ($LASTEXITCODE -ne 0) { throw "Download failed (curl exit $LASTEXITCODE): $Url" }
    } else {
        Invoke-WebRequest -Uri $Url -OutFile $part -UseBasicParsing
    }
    Move-Item -Force $part $Dest
    $size = [math]::Round((Get-Item $Dest).Length / 1MB, 1)
    Write-Step "Downloaded $size MB -> $(Split-Path -Leaf $Dest)"
}

function Expand-ZipArchive([string]$Zip, [string]$Dest) {
    if (-not (Test-Path $Dest)) { New-Item -ItemType Directory -Force -Path $Dest | Out-Null }
    Write-Step "Extracting $(Split-Path -Leaf $Zip) ..."
    $tar = Get-Command tar.exe -ErrorAction SilentlyContinue
    if ($tar) {
        & $tar.Source -xf $Zip -C $Dest
        if ($LASTEXITCODE -ne 0) { throw "Extraction failed (tar exit $LASTEXITCODE): $Zip" }
    } else {
        Expand-Archive -Path $Zip -DestinationPath $Dest -Force
    }
}

try {
    $needMingw = $Force -or -not (Test-Path $gcc) -or -not (Test-Path $objdump)
    $needSdl2  = $Force -or -not (Test-Path $sdlA) -or -not (Test-Path $sdlMainA) -or -not (Test-Path (Join-Path $sdlInc 'SDL2\SDL.h'))

    if (-not $needMingw -and -not $needSdl2) {
        Write-Step "Kit already installed: $KitDir"
    } else {
        if (-not (Test-Path $KitDir)) { New-Item -ItemType Directory -Force -Path $KitDir | Out-Null }
        $stage = Join-Path $KitDir '_stage'
        $dl    = Join-Path $KitDir '_download'
        if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
        if (Test-Path $dl)    { Remove-Item -Recurse -Force $dl }
        New-Item -ItemType Directory -Force -Path $stage | Out-Null
        New-Item -ItemType Directory -Force -Path $dl | Out-Null

        if ($needMingw) {
            $zip = Join-Path $dl 'winlibs-ucrt.zip'
            Get-RemoteFile -Url $WinlibsUrl -Dest $zip
            Expand-ZipArchive -Zip $zip -Dest $stage
            $newMingw = Join-Path $stage 'mingw64'
            if (-not (Test-Path (Join-Path $newMingw 'bin\x86_64-w64-mingw32-gcc.exe'))) {
                throw "Unexpected winlibs archive layout: mingw64\bin\x86_64-w64-mingw32-gcc.exe not found"
            }
            $target = Join-Path $KitDir 'mingw64'
            if (Test-Path $target) { Remove-Item -Recurse -Force $target }
            Move-Item -Path $newMingw -Destination $target
            Remove-Item -Force $zip
        }

        if ($needSdl2) {
            $zip = Join-Path $dl 'sdl2-mingw.zip'
            Get-RemoteFile -Url $Sdl2Url -Dest $zip
            Expand-ZipArchive -Zip $zip -Dest $stage
            $newSdl = Join-Path $stage "SDL2-$Sdl2Version"
            if (-not (Test-Path (Join-Path $newSdl 'x86_64-w64-mingw32\lib\libSDL2.a'))) {
                throw "Unexpected SDL2 archive layout: SDL2-$Sdl2Version\x86_64-w64-mingw32\lib\libSDL2.a not found"
            }
            $target = Join-Path $KitDir "SDL2-$Sdl2Version"
            if (Test-Path $target) { Remove-Item -Recurse -Force $target }
            Move-Item -Path $newSdl -Destination $target
            Remove-Item -Force $zip
        }

        if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
        if (Test-Path $dl)    { Remove-Item -Recurse -Force $dl }
    }

    # Final validation
    if (-not (Test-Path $gcc)) { throw "gcc not found after setup: $gcc" }
    if (-not (Test-Path $sdlA)) { throw "libSDL2.a not found after setup: $sdlA" }
    $verLines = @(& $gcc --version)
    if ($LASTEXITCODE -ne 0) { throw "gcc does not run: $gcc (exit code $LASTEXITCODE)" }
    $ver = $verLines | Select-Object -First 1

    Write-Host "Kit OK: $KitDir"
    Write-Host "  CC   : $gcc"
    Write-Host "  gcc  : $ver"
    Write-Host "  SDL2 : $sdlRoot"
    exit 0
} catch {
    Write-Host "SETUP FAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
