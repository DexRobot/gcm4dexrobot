# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

param(
    [ValidateSet('install','start','stop','status','uninstall')][string]$Action = 'status',
    [string]$Executable = "$PSScriptRoot/../build/windows/bin/Release/GCM4DexRobot.exe",
    [string]$Config = "$PSScriptRoot/../config/gcm4dr.windows.ini",
    [string]$Interface,
    [string]$DataDirectory = "$env:ProgramData/DexRobot/GCM"
)
$ErrorActionPreference = 'Stop'
$name = 'GCM4DexRobot'
switch ($Action) {
    install {
        if (!$Interface) { throw 'Specify -Interface with the physical EtherCAT NIC name.' }
        $exe = (Resolve-Path -LiteralPath $Executable).Path
        $ini = (Resolve-Path -LiteralPath $Config).Path
        $directory = [IO.Path]::GetFullPath($DataDirectory)
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
        New-Item -ItemType Directory -Path (Join-Path $directory 'log') -Force | Out-Null
        $text = Get-Content -LiteralPath $ini -Raw
        if ($text -notmatch '(?m)^interfaces[ \t]*=[ \t]*[^ \t\r\n]') {
            $text = $text -replace '(?m)^interfaces[ \t]*=[^\r\n]*\r?\n?', ''
            $text = $text -replace '(?m)^\[global\]\s*$', "[global]`r`ninterfaces = $Interface"
            [IO.File]::WriteAllText($ini, $text, (New-Object Text.UTF8Encoding($false)))
        }
        $command = '"{0}" --service --ipc-config "{1}"' -f $exe,$ini
        New-Service -Name $name -DisplayName 'DexRobot EtherCAT Master' -BinaryPathName $command -StartupType Automatic | Out-Null
        New-ItemProperty -Path "HKLM:\SYSTEM\CurrentControlSet\Services\$name" -Name Environment -PropertyType MultiString -Value @("GCM4DR_SERVICE_DIRECTORY=$directory",'GCM4DR_SERVICE_IPC=1') -Force | Out-Null
        & sc.exe failure $name reset= 86400 actions= restart/5000/restart/15000/restart/60000
        if ($LASTEXITCODE) { throw 'Failed to configure service recovery.' }
        Write-Output 'Installed as LocalSystem. Use the start action when ready.'
    }
    start { Start-Service $name }
    stop { Stop-Service $name }
    status { Get-Service $name }
    uninstall {
        $service = Get-Service $name -ErrorAction SilentlyContinue
        if ($service -and $service.Status -ne 'Stopped') { Stop-Service $name }
        & sc.exe delete $name
        if ($LASTEXITCODE) { throw 'Failed to remove service.' }
    }
}
