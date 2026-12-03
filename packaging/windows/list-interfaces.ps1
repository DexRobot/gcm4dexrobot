# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

param([Parameter(Mandatory=$true)][string]$OutputFile)
$ErrorActionPreference = 'Stop'
# NDIS medium 0 is Ethernet (802.3); exclude Wi-Fi, Bluetooth and virtual NICs.
$lines = @(Get-NetAdapter -Physical | Where-Object {
    $_.NdisPhysicalMedium -eq 14 -or
    ($_.NdisPhysicalMedium -eq 0 -and $_.MediaType -eq '802.3')
} | Sort-Object Name | ForEach-Object {
    $identifier = '\Device\NPF_{' + ([guid]$_.InterfaceGuid).ToString().ToUpperInvariant() + '}'
    "{0}`t{1} - {2} ({3})" -f $identifier,$_.Name,$_.InterfaceDescription,$_.Status
})
[IO.File]::WriteAllLines($OutputFile, $lines, (New-Object Text.UTF8Encoding($true)))
