# 离线测试：时间轴求值 / JSON / 预设往返 / 面板协议
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_tests.ps1
param(
    [string]$Compiler = '',
    [string]$Zig = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$build = Join-Path $root 'build'
if (-not (Test-Path -LiteralPath $build)) { New-Item -ItemType Directory -Path $build | Out-Null }

$compilerExe = $Compiler
if ([string]::IsNullOrWhiteSpace($compilerExe)) { $compilerExe = $Zig }
if ([string]::IsNullOrWhiteSpace($compilerExe)) {
    $candidates = @(
        (Join-Path (Split-Path -Parent $root) 'tools_mingw\zigpkg\package\zig.exe'),
        (Join-Path (Split-Path -Parent $root) 'tools_mingw\zig\zig.exe')
    )
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { $compilerExe = $candidate; break }
    }
}
if ([string]::IsNullOrWhiteSpace($compilerExe)) {
    $onPath = Get-Command 'g++.exe' -ErrorAction SilentlyContinue
    if ($onPath) { $compilerExe = $onPath.Source }
}
if ([string]::IsNullOrWhiteSpace($compilerExe)) { throw '找不到编译器。' }

$exe = Join-Path $build 'timeline_test.exe'
$testArgs = @(
    '-std=c++20', '-O1',
    ('-I' + (Join-Path $root 'include')),
    '-o', $exe,
    (Join-Path $root 'tests\timeline_test.cpp'),
    '-static', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
    '-lkernel32', '-luser32'
)

if ((Split-Path -Leaf $compilerExe) -match '^zig') {
    $zigDir = Split-Path -Parent $compilerExe
    $env:ZIG_LIB_DIR = Join-Path $zigDir 'lib'
    $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $root '.zig\global'
    $env:ZIG_LOCAL_CACHE_DIR = Join-Path $root '.zig\local'
    $env:LOCALAPPDATA = Join-Path $root '.zig\tmp'
    $env:HOME = $env:LOCALAPPDATA
    $env:TMP = $env:LOCALAPPDATA
    $env:TEMP = $env:LOCALAPPDATA
    foreach ($dir in @($env:ZIG_GLOBAL_CACHE_DIR, $env:ZIG_LOCAL_CACHE_DIR, $env:LOCALAPPDATA)) {
        if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
    }
    $testArgs = @('c++', '-target', 'x86_64-windows-gnu') + $testArgs
}

& $compilerExe @testArgs
if ($LASTEXITCODE -ne 0) { throw "测试编译失败：$LASTEXITCODE" }
Push-Location $root
try { & $exe } finally { Pop-Location }
exit $LASTEXITCODE
