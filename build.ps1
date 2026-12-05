# GakuLTM 灯光台 · 构建脚本
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Test
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Compiler "C:\msys64\mingw64\bin\g++.exe"
#
# 默认优先使用仓库同级的便携 Zig：..\tools_mingw\zigpkg\package\zig.exe
param(
    [string]$Output = 'dist\GakuLTM.dll',
    [string]$Compiler = '',
    [string]$Zig = '',
    [switch]$Test
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$outPath = Join-Path $root $Output
$outDir = Split-Path -Parent $outPath
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }

$source = Join-Path $root 'src\GakuLTM.cpp'
$include = Join-Path $root 'include'
$uiSource = Join-Path $root 'ui'
$uiTarget = Join-Path $outDir 'GakuLTM.UI'

# Prevent packaging a blank Web panel.
$uiEntry = Join-Path $uiSource 'app.js'
if (-not (Test-Path -LiteralPath $uiEntry -PathType Leaf)) {
    throw "Web panel is missing app.js: $uiEntry"
}
if ((Get-Item -LiteralPath $uiEntry).Length -lt 1000) {
    throw "Web panel app.js is empty or unexpectedly small; build aborted: $uiEntry"
}

$compileArgs = @(
    '-std=c++20', '-O2', '-shared', '-s',
    '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX',
    '-I' + $include,
    '-o', $outPath,
    $source,
    '-static',
    '-lkernel32', '-luser32'
)

# ---------------------------------------------------------------- 选择编译器
$compilerExe = $Compiler
if ([string]::IsNullOrWhiteSpace($compilerExe)) { $compilerExe = $Zig }
if ([string]::IsNullOrWhiteSpace($compilerExe)) {
    $candidates = @(
        (Join-Path (Split-Path -Parent $root) 'tools_mingw\zigpkg\package\zig.exe'),
        (Join-Path (Split-Path -Parent $root) 'tools_mingw\zig\zig.exe'),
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
if ([string]::IsNullOrWhiteSpace($compilerExe)) {
    throw '找不到编译器：请把便携 Zig 放到 ..\tools_mingw\，或传 -Compiler <g++.exe 路径>。'
}
if (-not (Test-Path -LiteralPath $compilerExe -PathType Leaf)) {
    $resolved = Get-Command $compilerExe -ErrorAction SilentlyContinue
    if (-not $resolved) { throw "找不到编译器：$compilerExe" }
    $compilerExe = $resolved.Source
}

$isZig = (Split-Path -Leaf $compilerExe) -match '^zig'

if ($isZig) {
    # 便携 Zig 包不会自动找到自己的 lib 目录，且 C++ 模式需要可写的临时目录。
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
    $compileArgs = @('c++', '-target', 'x86_64-windows-gnu') + $compileArgs
}

Write-Host "[+] 编译器：$compilerExe"
Write-Host "[+] 编译 $source"
& $compilerExe @compileArgs
if ($LASTEXITCODE -ne 0) { throw "编译失败：$LASTEXITCODE" }

# ------------------------------------------------------------- Web 面板资源
if (-not (Test-Path -LiteralPath $uiTarget)) { New-Item -ItemType Directory -Path $uiTarget | Out-Null }
Copy-Item -Path (Join-Path $uiSource '*') -Destination $uiTarget -Recurse -Force

# 预设（灯光秀）也跟着发布包走
$presetSource = Join-Path $root 'presets'
if (Test-Path -LiteralPath $presetSource -PathType Container) {
    $presetTarget = Join-Path $outDir 'presets'
    if (Test-Path -LiteralPath $presetTarget) { Remove-Item -LiteralPath $presetTarget -Recurse -Force }
    New-Item -ItemType Directory -Path $presetTarget -Force | Out-Null
    Copy-Item -Path (Join-Path $presetSource '*') -Destination $presetTarget -Recurse -Force
}

Write-Host "[+] 已生成 $outPath" -ForegroundColor Green
Write-Host "[+] Web 面板资源：$uiTarget" -ForegroundColor Green

# ---------------------------------------------------------------- 离线测试
if ($Test) {
    & (Join-Path $root 'tests\run_tests.ps1') -Compiler $compilerExe
    if ($LASTEXITCODE -ne 0) { throw '离线测试失败' }
}
