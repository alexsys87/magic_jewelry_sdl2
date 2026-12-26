#requires -Version 5.1
<#
.SYNOPSIS
  Builds a C + SDL2 project into ONE statically linked Windows .exe (no SDL2.dll).

.DESCRIPTION
  Toolchain: mingw-w64 (x86_64-w64-mingw32-gcc, winlibs UCRT) + official static SDL2
  (libSDL2main.a + libSDL2.a). The kit is installed automatically by setup.ps1 on first use.

  Sources : all *.c under <SrcDir>\src (recursive). If there is no src\ folder,
            all *.c under <SrcDir> (recursive).
  Resources: every *.rc under <SrcDir>\src is compiled with windres and linked in, e.g.
            src\app.rc containing `1 ICON "app.ico"` (make it with scripts\make-icon.ps1):
            the exe gets the icon (Explorer) and app.c puts it on the window automatically.
  Output  : <SrcDir>\dist\<Name>.exe  (GUI subsystem: no console window), or -OutFile.
  Checks  : after linking, verifies the import table contains only system DLLs
            (no SDL2.dll / libgcc / libwinpthread).
  -SmokeTest: additionally links a console-subsystem copy <SrcDir>\build\<Name>-console.exe
            and runs it as "<exe> --smoke-test" with a timeout; exit code 0 = pass.
            The app must handle --smoke-test: hidden window, a few frames, exit 0.

.PARAMETER SrcDir
  Project directory. Default: current directory.

.PARAMETER Name
  Output exe base name. Default: the SrcDir folder name.

.PARAMETER OutFile
  Explicit output .exe path (overrides dist\<Name>.exe).

.PARAMETER Console
  Link a console-subsystem exe (stdout/stderr visible; useful for debugging).

.PARAMETER SmokeTest
  Build a console copy and run "<exe> --smoke-test"; fails the build on non-zero exit.

.PARAMETER SmokeTimeoutSec
  Smoke test timeout in seconds. Default: 30.

.PARAMETER DebugBuild
  -O0 -g, no -s / --gc-sections (for gdb debugging).

.PARAMETER KitDir
  Kit location. Default: $env:SDL2_KIT_DIR or %LOCALAPPDATA%\sdl2-win-kit.

.PARAMETER NoSetup
  Do not auto-run setup.ps1 when the kit is missing (fail instead).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -SrcDir .\MyApp -Name MyApp -SmokeTest
#>
[CmdletBinding()]
param(
    [string]$SrcDir = ".",
    [string]$Name = "",
    [string]$OutFile = "",
    [switch]$Console,
    [switch]$SmokeTest,
    [int]$SmokeTimeoutSec = 30,
    [switch]$DebugBuild,
    [string]$KitDir = "",
    [switch]$NoSetup
)

$ErrorActionPreference = 'Stop'

if (-not $KitDir) {
    if ($env:SDL2_KIT_DIR) { $KitDir = $env:SDL2_KIT_DIR } else { $KitDir = Join-Path $env:LOCALAPPDATA 'sdl2-win-kit' }
}
$KitDir = [IO.Path]::GetFullPath($KitDir)

function Find-Sdl2Root([string]$Kit) {
    if (-not (Test-Path $Kit)) { return $null }
    $dirs = Get-ChildItem -Path $Kit -Directory -Filter 'SDL2-*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    foreach ($d in $dirs) {
        $lib = Join-Path $d.FullName 'x86_64-w64-mingw32\lib'
        if ((Test-Path (Join-Path $lib 'libSDL2.a')) -and (Test-Path (Join-Path $lib 'libSDL2main.a'))) { return $d.FullName }
    }
    return $null
}

function Test-Kit([string]$Kit) {
    $g = Join-Path $Kit 'mingw64\bin\x86_64-w64-mingw32-gcc.exe'
    if (-not (Test-Path $g)) { return $false }
    if (-not (Find-Sdl2Root $Kit)) { return $false }
    return $true
}

function Invoke-Link([string]$ExePath, [bool]$Gui) {
    # Library order matters: -lmingw32, then static SDL2main + SDL2, then SDL2's system deps.
    $flags = @('-static', '-static-libgcc')
    if (-not $DebugBuild) { $flags += @('-Wl,--gc-sections', '-Wl,-s') }
    if ($Gui) { $flags += '-mwindows' }
    $linkArgs = @($script:objs) + @('-o', $ExePath, '-lmingw32', $script:sdlMainA, $script:sdlA) + $script:deps + $flags
    & $script:gcc @linkArgs
    if ($LASTEXITCODE -ne 0) { throw "Linking failed: $ExePath" }
}

try {
    if (-not $SrcDir) { $SrcDir = "." }
    if (-not (Test-Path -LiteralPath $SrcDir)) { throw "Source directory not found: $SrcDir" }
    $SrcDir = (Resolve-Path -LiteralPath $SrcDir).Path

    # --- 1. Ensure the build kit is present (auto-download on first run) ---
    if (-not (Test-Kit $KitDir)) {
        if ($NoSetup) { throw "Build kit not found in $KitDir (run setup.ps1 first)" }
        $setup = Join-Path $PSScriptRoot 'setup.ps1'
        if (-not (Test-Path $setup)) { throw "setup.ps1 not found next to build.ps1: $setup" }
        Write-Host "==> Build kit not found in $KitDir - running setup.ps1 (first run downloads ~290 MB)"
        & $setup -KitDir $KitDir
        if ($LASTEXITCODE -ne 0) { throw "setup.ps1 failed with exit code $LASTEXITCODE" }
        if (-not (Test-Kit $KitDir)) { throw "Build kit is still incomplete after setup: $KitDir" }
    }

    $gccBin   = Join-Path $KitDir 'mingw64\bin'
    $script:gcc     = Join-Path $gccBin 'x86_64-w64-mingw32-gcc.exe'
    $objdump  = Join-Path $gccBin 'objdump.exe'
    $sdlRoot  = Find-Sdl2Root $KitDir
    $sdlInc   = Join-Path $sdlRoot 'x86_64-w64-mingw32\include'
    $sdlLib   = Join-Path $sdlRoot 'x86_64-w64-mingw32\lib'
    $script:sdlA     = Join-Path $sdlLib 'libSDL2.a'
    $script:sdlMainA = Join-Path $sdlLib 'libSDL2main.a'
    $script:deps = @('-ldinput8', '-ldxguid', '-ldxerr8', '-luser32', '-lgdi32', '-lwinmm', '-limm32',
                     '-lole32', '-loleaut32', '-lshell32', '-lsetupapi', '-lversion', '-luuid')

    if (-not $Name) { $Name = Split-Path -Leaf $SrcDir }
    $Name = ($Name -replace '[^\w\.\-]', '_')

    # --- 2. Collect sources ---
    $srcRoot = Join-Path $SrcDir 'src'
    if (-not (Test-Path $srcRoot)) { $srcRoot = $SrcDir }
    $sources = @(Get-ChildItem -LiteralPath $srcRoot -Recurse -Filter '*.c' -File | Sort-Object FullName)
    if ($sources.Count -eq 0) { throw "No .c source files found under $srcRoot" }

    $buildDir = Join-Path $SrcDir 'build'
    $objDir   = Join-Path $buildDir 'obj'
    if (Test-Path $objDir) { Remove-Item -Recurse -Force $objDir }
    New-Item -ItemType Directory -Force -Path $objDir | Out-Null

    # --- 3. Compile ---
    $cflags = @('-std=c11', '-Wall', '-Wextra', '-pedantic', '-ffunction-sections', '-fdata-sections',
                "-I$sdlInc", "-I$srcRoot", "-I$SrcDir")
    if ($DebugBuild) { $cflags += @('-O0', '-g') } else { $cflags += '-O2' }

    $script:objs = @()
    $idx = 0
    foreach ($s in $sources) {
        $idx++
        $rel = $s.FullName
        if ($rel.StartsWith($SrcDir, [StringComparison]::OrdinalIgnoreCase)) { $rel = $rel.Substring($SrcDir.Length).TrimStart('\') }
        $obj = Join-Path $objDir ("{0:d3}_{1}.o" -f $idx, $s.BaseName)
        Write-Host "  CC   $rel"
        $ccArgs = @($cflags) + @('-c', $s.FullName, '-o', $obj)
        & $script:gcc @ccArgs
        if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($s.FullName)" }
        $script:objs += $obj
    }

    # --- 3b. Windows resources (src\*.rc: icon, version info) ---
    $rcFiles = @(Get-ChildItem -LiteralPath $srcRoot -Recurse -Filter '*.rc' -File -ErrorAction SilentlyContinue | Sort-Object FullName)
    if ($rcFiles.Count -gt 0) {
        $windres = Join-Path $gccBin 'windres.exe'
        if (-not (Test-Path $windres)) { $windres = Join-Path $gccBin 'x86_64-w64-mingw32-windres.exe' }
        if (-not (Test-Path $windres)) { throw "windres.exe not found in $gccBin (needed to compile .rc resources)" }
        foreach ($rc in $rcFiles) {
            $idx++
            $relRc = $rc.FullName
            if ($relRc.StartsWith($SrcDir, [StringComparison]::OrdinalIgnoreCase)) { $relRc = $relRc.Substring($SrcDir.Length).TrimStart('\') }
            $resObj = Join-Path $objDir ("{0:d3}_{1}.res.o" -f $idx, $rc.BaseName)
            Write-Host "  RC   $relRc"
            & $windres '--include-dir' $rc.DirectoryName '--include-dir' $srcRoot '-O' 'coff' '-i' $rc.FullName '-o' $resObj
            if ($LASTEXITCODE -ne 0) { throw "Resource compilation failed: $($rc.FullName)" }
            $script:objs += $resObj
        }
    }

    # --- 4. Link ---
    $distDir = Join-Path $SrcDir 'dist'
    if (-not (Test-Path $distDir)) { New-Item -ItemType Directory -Force -Path $distDir | Out-Null }
    if ($OutFile) {
        $exePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
        $parent = Split-Path -Parent $exePath
        if ($parent -and -not (Test-Path $parent)) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    } else {
        $exePath = Join-Path $distDir "$Name.exe"
    }

    if ($Console) {
        Write-Host "==> Linking (console subsystem): $exePath"
        Invoke-Link $exePath $false
    } else {
        Write-Host "==> Linking (GUI subsystem, static SDL2): $exePath"
        Invoke-Link $exePath $true
    }

    # --- 5. Verify that no non-system DLLs are imported ---
    $imports = @()
    if (Test-Path $objdump) {
        $dump = & $objdump -p $exePath
        foreach ($line in $dump) {
            if ($line -match 'DLL Name:\s*(\S+)') { $imports += $Matches[1] }
        }
        $bad = @($imports | Where-Object { $_ -match '(?i)sdl|libgcc|libstdc|libwinpthread' })
        if ($bad.Count -gt 0) { throw "Executable is not statically linked (imports: $($bad -join ', '))" }
    }

    # --- 6. Optional smoke test (console copy + --smoke-test) ---
    if ($SmokeTest) {
        if ($Console) {
            $consoleExe = $exePath
        } else {
            $consoleExe = Join-Path $buildDir "$Name-console.exe"
            Write-Host "==> Linking console copy for smoke test: $consoleExe"
            Invoke-Link $consoleExe $false
        }
        $so = Join-Path $buildDir 'smoke-stdout.txt'
        $se = Join-Path $buildDir 'smoke-stderr.txt'
        if (Test-Path $so) { Remove-Item -Force $so }
        if (Test-Path $se) { Remove-Item -Force $se }

        Write-Host "==> Smoke test: $consoleExe --smoke-test (timeout ${SmokeTimeoutSec}s)"
        $p = Start-Process -FilePath $consoleExe -ArgumentList '--smoke-test' -PassThru -NoNewWindow -RedirectStandardOutput $so -RedirectStandardError $se
        try { $null = $p.Handle } catch { }
        $finished = $p.WaitForExit($SmokeTimeoutSec * 1000)
        if (-not $finished) {
            try { $p.Kill() } catch { }
            throw "Smoke test timed out after ${SmokeTimeoutSec}s (does the app handle --smoke-test and exit quickly?)"
        }
        if (Test-Path $so) {
            $outText = Get-Content -Raw $so
            if ($outText) { Write-Host $outText.TrimEnd() }
        }
        if (Test-Path $se) {
            $errText = Get-Content -Raw $se
            if ($errText) { Write-Host $errText.TrimEnd() -ForegroundColor Yellow }
        }
        $code = $p.ExitCode
        if ($code -ne 0) { throw "Smoke test failed with exit code $code" }
    }

    $sizeKb = [math]::Round((Get-Item $exePath).Length / 1KB, 0)
    Write-Host ""
    Write-Host "==> BUILD OK"
    Write-Host "  EXE    : $exePath"
    Write-Host "  Size   : $sizeKb KB"
    if ($imports.Count -gt 0) { Write-Host "  DLLs   : $($imports -join ', ')" }
    if ($SmokeTest) { Write-Host "  Smoke  : passed" }
    exit 0
} catch {
    Write-Host ""
    Write-Host "BUILD FAILED: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
