# GakuLTM 安装脚本
# 同时支持发布包根目录布局与传统 dist 构建布局。
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File install.ps1 -PluginsDir "...\GakuLoader\plugins"
param(
    [string]$PluginsDir = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

# 优先使用包内可直接安装的文件；若不存在，再兼容 dist 构建产物。
$packageDll = Join-Path $root 'GakuLTM.dll'
$packageUi = Join-Path $root 'GakuLTM.UI'
$distDll = Join-Path $root 'dist\GakuLTM.dll'
$distUi = Join-Path $root 'dist\GakuLTM.UI'
$packagePresets = Join-Path $root 'presets'
$distPresets = Join-Path $root 'dist\presets'

if ((Test-Path -LiteralPath $packageDll -PathType Leaf) -and
    (Test-Path -LiteralPath $packageUi -PathType Container)) {
    $dll = $packageDll
    $ui = $packageUi
} elseif ((Test-Path -LiteralPath $distDll -PathType Leaf) -and
          (Test-Path -LiteralPath $distUi -PathType Container)) {
    $dll = $distDll
    $ui = $distUi
} else {
    throw "找不到可安装文件。已检查：$packageDll / $packageUi，以及 $distDll / $distUi。"
}

# Validate the Web panel before replacing the installed copy.
foreach ($requiredUiFile in @('index.html', 'app.js', 'style.css')) {
    $requiredPath = Join-Path $ui $requiredUiFile
    if (-not (Test-Path -LiteralPath $requiredPath -PathType Leaf)) {
        throw "Web panel is missing required file: $requiredPath"
    }
}
if ((Get-Item -LiteralPath (Join-Path $ui 'app.js')).Length -lt 1000) {
    throw "Web panel app.js is empty or unexpectedly small; installation aborted."
}

if ([string]::IsNullOrWhiteSpace($PluginsDir)) {
    $PluginsDir = Read-Host '请输入游戏 GakuLoader\plugins 目录（例如 E:\学偶\gakumas\GakuLoader\plugins）'
}
if (-not (Test-Path -LiteralPath $PluginsDir -PathType Container)) {
    throw "插件目录不存在：$PluginsDir"
}

Copy-Item -LiteralPath $dll -Destination (Join-Path $PluginsDir 'GakuLTM.dll') -Force
$target = Join-Path $PluginsDir 'GakuLTM.UI'
if (Test-Path -LiteralPath $target) {
    Remove-Item -LiteralPath $target -Recurse -Force
}
Copy-Item -LiteralPath $ui -Destination $target -Recurse -Force

# 预设目录与 DLL 数据目录一致：<plugins>\GakuLTM\presets。
# 只覆盖同名内置预设，不删除用户自定义预设。
$presetsSource = $null
if (Test-Path -LiteralPath $packagePresets -PathType Container) {
    $presetsSource = $packagePresets
} elseif (Test-Path -LiteralPath $distPresets -PathType Container) {
    $presetsSource = $distPresets
}
if ($presetsSource) {
    $presetTarget = Join-Path (Join-Path $PluginsDir 'GakuLTM') 'presets'
    New-Item -ItemType Directory -Path $presetTarget -Force | Out-Null
    Get-ChildItem -LiteralPath $presetsSource -File -Filter '*.json' |
        Copy-Item -Destination $presetTarget -Force
    Write-Host "[+] 已安装预设到 $presetTarget" -ForegroundColor Green
} else {
    Write-Warning '安装包中没有 presets 目录；内置预设不会自动出现。'
}

Write-Host "[+] 已安装到 $PluginsDir" -ForegroundColor Green
Write-Host '    请完全退出游戏后重新启动，按 F1 选择 GakuLTM 灯光台。' -ForegroundColor Green
