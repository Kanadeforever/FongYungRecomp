# SPDX-License-Identifier: GPL-3.0-only
# 在下载任何依赖前检查玩家选中的文件，复制到本地编译输入目录，再校验副本。
$ErrorActionPreference = 'Stop'
$selected = Get-Item -LiteralPath $env:FY_SELECTED_GAME_EXE
if ($selected.PSIsContainer) { throw '请选择游戏 EXE 文件。' }
$manifest = Join-Path $env:FY_ROOT 'source\config\samples.json'
$samples = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
$hash = (Get-FileHash -LiteralPath $selected.FullName -Algorithm SHA256).Hash
if ($hash -ne $samples.original -and $hash -ne $samples.provided) {
    throw "无法识别选中的 EXE 版本。实际 SHA-256：$hash"
}
$assetPath = $env:FY_PLAYER_ASSETS
$resource = 'resource\msoul.res'
if (-not (Test-Path -LiteralPath (Join-Path $assetPath $resource) -PathType Leaf) -and
    -not (Test-Path -LiteralPath (Join-Path $selected.DirectoryName $resource) -PathType Leaf)) {
    throw '未找到原版资源。请选择位于完整游戏目录的 EXE，或将游戏资源提前放入 assets。'
}
$inputDir = Join-Path $env:FY_STATE 'input'
New-Item -ItemType Directory -Path $inputDir -Force | Out-Null
$destination = Join-Path $inputDir 'FongYung.exe'
if ($selected.FullName -ne $destination) {
    $pending = Join-Path $inputDir ('game-' + [Guid]::NewGuid().ToString('N') + '.tmp')
    try {
        [IO.File]::Copy($selected.FullName,$pending)
        if ((Get-FileHash -LiteralPath $pending -Algorithm SHA256).Hash -ne $hash) {
            throw '复制后校验失败，请检查磁盘及原版文件。'
        }
        if ([IO.File]::Exists($destination)) {
            [IO.File]::Replace($pending,$destination,[NullString]::Value)
        } else {
            [IO.File]::Move($pending,$destination)
        }
    } finally { if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) } }
}
Write-Host "已验证游戏 EXE，并准备编译副本：$destination"
Write-Host '[progress] 5'
