# 一键发布脚本（需要先 gh auth login）
# 用法：
#   powershell -ExecutionPolicy Bypass -File publish.ps1 `
#     -LegacyZip "D:\文档\deepseek-harness\default-workspace\gakultm\dist\GakuLTM_v0.8.2-photo_WIP.zip" `
#     -LatestZip "D:\文档\deepseek-harness\default-workspace\gakultm\dist\GakuLTM_v0.9.38-wip.zip"
param(
    [string]$LegacyZip = "",
    [string]$LatestZip = "",
    [string]$Repo = "GakuLTM",
    [string]$Owner = ""
)

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $MyInvocation.MyCommand.Path)

gh auth status *> $null
if ($LASTEXITCODE -ne 0) {
    Write-Host "未登录 GitHub，请先执行: gh auth login" -ForegroundColor Yellow
    exit 1
}
if (-not $Owner) {
    $Owner = (gh api user --jq .login).Trim()
}
$full = "$Owner/$Repo"

if ((gh repo view $full *> $null; $LASTEXITCODE) -ne 0) {
    Write-Host "创建仓库 $full ..."
    gh repo create $full --public --source . --push
} else {
    Write-Host "推送 main 到 $full ..."
    git push -u origin main
}

if ($LegacyZip -and (Test-Path -LiteralPath $LegacyZip)) {
    Write-Host "创建 Release v0.8.2-photo ..."
    gh release create v0.8.2-photo $LegacyZip `
        --title "v0.8.2-photo 古早测试版（仅供参考）" `
        --notes-file "releases/v0.8.2-photo/RELEASE_NOTES.md"
}
if ($LatestZip -and (Test-Path -LiteralPath $LatestZip)) {
    Write-Host "创建 Release v0.9.38-wip ..."
    gh release create v0.9.38-wip $LatestZip `
        --title "v0.9.38-wip 最新进度（开发中）" `
        --notes-file "releases/v0.9.38-wip/RELEASE_NOTES.md"
}

Write-Host "完成：https://github.com/$full/releases" -ForegroundColor Green
