# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

param([string]$Root = (Join-Path $PSScriptRoot '..'))
$ErrorActionPreference = 'Stop'
$rootPath = (Resolve-Path -LiteralPath $Root).Path
$forbidden = Get-ChildItem -LiteralPath $rootPath -Recurse -File -Force |
    Where-Object {
        $_.FullName -notmatch '[\\/]\.git[\\/]' -and
        ($_.Name -match '^(wpcap|packet)\.dll$' -or
         $_.Name -match '^npcap.*\.(exe|dll|sys|zip|msi|cab|lib|a)$' -or
         $_.Name -match '^npfinstall\.exe$' -or
         $_.FullName -match '[\\/]npcap([\\/]|-sdk)')
    }
if ($forbidden) {
    $forbidden.FullName | Write-Output
    throw 'Packet-capture runtime/SDK payload found. Keep Npcap externally installed; do not package these files.'
}
Write-Output "No Npcap runtime, installer or SDK payload filenames found under $rootPath"
