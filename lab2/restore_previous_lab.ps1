# Restore the files existing immediately before the latest grade-5 installation.
param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
    $ProjectPath = Join-Path (Split-Path -Parent $sourceRoot) 'vulkan-starter-app-master'
}
$projectRoot = [System.IO.Path]::GetFullPath($ProjectPath)
$backup = Get-ChildItem -LiteralPath $projectRoot -Directory -Filter 'backup_before_lab2_grade5_*' |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($null -eq $backup) { throw 'No backup_before_lab2_grade5_* folder found.' }
Write-Host "Restoring from: $($backup.FullName)"
$entries = @(
    'source/application.cpp', 'source/application.hpp', 'CMakeLists.txt',
    'shaders/torus.vert', 'shaders/torus.frag',
    'shaders/torus.vert.spv', 'shaders/torus.frag.spv',
    'shaders/marker.vert', 'shaders/marker.frag',
    'shaders/marker.vert.spv', 'shaders/marker.frag.spv'
)
foreach ($rel in $entries) {
    $old = Join-Path $backup.FullName $rel
    $dest = Join-Path $projectRoot $rel
    if (Test-Path -LiteralPath $old -PathType Leaf) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dest) | Out-Null
        Copy-Item -LiteralPath $old -Destination $dest -Force
        Write-Host "Restored $rel"
    } elseif (Test-Path -LiteralPath $dest -PathType Leaf) {
        # If that resource didn't exist before installation, remove it.
        Remove-Item -LiteralPath $dest -Force
        Write-Host "Removed new file $rel"
    }
}
Write-Host 'OK: original files restored; rebuild in VS Code.' -ForegroundColor Green
