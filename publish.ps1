# 一键发布：更新仓库简介 + 创建 GitHub Release
# 用法（需要先 gh auth login）：
#   powershell -ExecutionPolicy Bypass -File publish.ps1 -Version v0.9.95 -Zip .\dist\GakuLTM-v0.9.95.zip
# 不传 -Zip 时只更新简介与 Release 说明，不附安装包。
param(
    [string]$Version = 'v0.9.95',
    [string]$Zip = '',
    [string]$Repo = 'GakuLTM',
    [string]$Owner = '',
    [string]$Title = '',
    [switch]$NoLatest
)

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $MyInvocation.MyCommand.Path)

$description = '《学园偶像大师》PC 版 GakuLoader 插件：按 GakuMotion 时间轴给 Live 灯光打关键帧，支持点光/聚光、人物补光与多人独立灯组，并可与 Blender 双向互换灯光预设。'

gh auth status *> $null
if ($LASTEXITCODE -ne 0) {
    Write-Host "未登录 GitHub，请先执行: gh auth login" -ForegroundColor Yellow
    exit 1
}
if (-not $Owner) { $Owner = (gh api user --jq .login).Trim() }
$full = "$Owner/$Repo"

$notes = Join-Path "releases" (Join-Path $Version 'RELEASE_NOTES.md')
if (-not (Test-Path -LiteralPath $notes)) {
    throw "缺少发布说明：$notes"
}
if (-not $Title) { $Title = "GakuLTM $Version" }

Write-Host "更新仓库简介 → $full"
gh repo edit $full --description $description
if ($LASTEXITCODE -ne 0) { throw '设置仓库简介失败' }

$files = @()
if ($Zip -and (Test-Path -LiteralPath $Zip)) { $files = @($Zip) }
elseif ($Zip) { throw "安装包不存在：$Zip" }

$ghArgs = @('release', 'create', $Version) + $files + @(
    '--repo', $full, '--title', $Title, '--notes-file', $notes, '--verify-tag'
)
if (-not $NoLatest) { $ghArgs += '--latest' }

Write-Host "创建 Release $Version ..."
& gh @ghArgs
if ($LASTEXITCODE -ne 0) { throw '创建 Release 失败' }

Write-Host "完成：https://github.com/$full/releases/tag/$Version" -ForegroundColor Green
