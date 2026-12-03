# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

param(
    [string]$QtRoot = 'C:/Qt6/6.9.0/msvc2022_64',
    [string]$VcpkgRoot = 'C:/workspace/share/vcpkg',
    [string]$Compiler = "$env:LOCALAPPDATA/Programs/Inno Setup 6/ISCC.exe"
)
$ErrorActionPreference = 'Stop'
Push-Location (Join-Path $PSScriptRoot '..')
try {
    & cmake -S . -B build/installer -G 'Visual Studio 17 2022' -A x64 "-DCMAKE_TOOLCHAIN_FILE=$VcpkgRoot/scripts/buildsystems/vcpkg.cmake" "-DCMAKE_PREFIX_PATH=$QtRoot" -DGCM4DR_BUILD_GUI_TOOLS=ON
    if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    & cmake --build build/installer --config Release --parallel
    if ($LASTEXITCODE) { throw 'Build failed' }
    & "$PSScriptRoot/check-no-npcap.ps1" -Root build/installer/bin/Release
    $notices = 'build/installer/third-party-notices'
    New-Item -ItemType Directory -Path "$notices/Qt" -Force | Out-Null
    Copy-Item "$QtRoot/../../Licenses/*" "$notices/Qt" -Recurse -Force
    foreach ($package in 'protobuf','abseil') {
        Copy-Item "$VcpkgRoot/installed/x64-windows/share/$package/copyright" "$notices/$package.txt" -Force
    }
    & $Compiler packaging/windows/setup.iss
    if ($LASTEXITCODE) { throw 'Installer compilation failed' }
} finally { Pop-Location }
