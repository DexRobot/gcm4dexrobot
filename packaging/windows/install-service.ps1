# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

param([string]$AppDirectory, [switch]$AddService, [string]$Interface)
$ErrorActionPreference = 'Stop'
$data = Join-Path $env:ProgramData 'DexRobot/GCM'
$config = Join-Path $data 'config/gcm4dr.windows.ini'
$source = if (Test-Path -LiteralPath $config) { $config } else { "$config.template" }
$text = Get-Content -LiteralPath $source -Raw
$selected = @($Interface.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ } | Select-Object -Unique)
foreach ($nic in $selected) {
    if ($nic -notmatch '^\\Device\\NPF_\{[0-9A-Fa-f-]{36}\}$') { throw "Invalid interface identifier: $nic" }
}
# Always replace machine-specific interface values, including during upgrade.
$lines = [Collections.Generic.List[string]]::new()
$inGlobal = $false
$foundGlobal = $false
foreach ($line in ($text -split '\r?\n')) {
    if ($line -match '^\s*\[([^]]+)\]') {
        $inGlobal = $Matches[1] -eq 'global'
        $lines.Add($line)
        if ($inGlobal) {
            $foundGlobal = $true
            $lines.Add('interfaces = ' + ($selected -join ', '))
        }
        continue
    }
    if ($inGlobal -and $line -match '^\s*(interfaces|device_config)\s*=') { continue }
    $lines.Add($line)
}
if (!$foundGlobal) { throw 'Missing [global] section in GCM configuration' }
$inventory = (Join-Path $data 'config/devices.ini').Replace('\','/')
$updated = ($lines -join "`r`n") -replace '(?m)^(interfaces = [^\r\n]*)', ('$1' + "`r`ndevice_config = $inventory")
[IO.File]::WriteAllText($config, $updated, (New-Object Text.UTF8Encoding($false)))
if ($AddService) {
    $script = Join-Path $AppDirectory 'scripts/windows-service.ps1'
    if (Get-Service GCM4DexRobot -ErrorAction SilentlyContinue) {
        & $script uninstall
    }
    & $script install -Executable (Join-Path $AppDirectory 'GCM4DexRobot.exe') -Config $config -Interface $Interface -DataDirectory $data
    # Registration is automatic-start; do not initiate hardware communication
    # during setup. The operator starts it after reviewing inventory.
}
