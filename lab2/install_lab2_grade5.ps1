# Lab 2, variant 7 (torus), grade 5. PowerShell 5.1+; no Python required.
param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
    $ProjectPath = Join-Path (Split-Path -Parent $sourceRoot) 'vulkan-starter-app-master'
}
$projectRoot = [System.IO.Path]::GetFullPath($ProjectPath)
$cmakePath = Join-Path $projectRoot 'CMakeLists.txt'
if (!(Test-Path -LiteralPath $cmakePath -PathType Leaf) -or
    !(Test-Path -LiteralPath (Join-Path $projectRoot 'source/main.cpp') -PathType Leaf)) {
    throw "Expected the original starter project, not cg folder: $projectRoot"
}

$required = @(
    'source/application.cpp', 'source/application.hpp',
    'shaders/torus.vert', 'shaders/torus.frag',
    'shaders/marker.vert', 'shaders/marker.frag'
)
foreach ($rel in $required) {
    if (!(Test-Path -LiteralPath (Join-Path $sourceRoot $rel) -PathType Leaf)) {
        throw "Missing in extracted archive: $rel"
    }
}
$cmake = [System.IO.File]::ReadAllText($cmakePath)
$marker = 'add_custom_target(shaders DEPENDS ${_SHADER_BINARIES})'
if (!$cmake.Contains('macro(compile_shader SHADER_FILE)') -or !$cmake.Contains($marker)) {
    throw 'Shader compile macros not found in the standard CMakeLists.txt. No changes made.'
}

# A fresh timestamped backup so earlier Lab 1 and Lab 2 work is preserved.
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$backupRoot = Join-Path $projectRoot "backup_before_lab2_grade5_$stamp"
if (Test-Path -LiteralPath $backupRoot) { $backupRoot += '_extra' }
New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
$backupList = $required + @(
    'CMakeLists.txt',
    'shaders/torus.vert.spv', 'shaders/torus.frag.spv',
    'shaders/marker.vert.spv', 'shaders/marker.frag.spv'
)
foreach ($rel in $backupList) {
    $old = Join-Path $projectRoot $rel
    if (Test-Path -LiteralPath $old -PathType Leaf) {
        $backupFile = Join-Path $backupRoot $rel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $backupFile) | Out-Null
        Copy-Item -LiteralPath $old -Destination $backupFile -Force
    }
}
Write-Host "Backup created: $backupRoot"

# Keep the previous torus shader calls. Add the two visualization shaders.
$needed = @()
foreach ($name in @('torus.vert', 'torus.frag', 'marker.vert', 'marker.frag')) {
    $escaped = [regex]::Escape($name)
    if ($cmake -notmatch "(?m)^\s*compile_shader\($escaped\)\s*$") {
        $needed += "compile_shader($name)"
    }
}
if ($needed.Count -gt 0) {
    $cmake = $cmake.Replace($marker, (($needed -join "`r`n") + "`r`n    " + $marker))
    [System.IO.File]::WriteAllText($cmakePath, $cmake, [System.Text.UTF8Encoding]::new($false))
    Write-Host 'CMakeLists.txt: new GLSL files registered'
}

foreach ($rel in $required) {
    $sourceFile = Join-Path $sourceRoot $rel
    $destFile = Join-Path $projectRoot $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destFile) | Out-Null
    Copy-Item -LiteralPath $sourceFile -Destination $destFile -Force
    Write-Host "Installed $rel"
}

# Avoid retaining stale SPIR-V from the previous laboratory.
foreach ($name in @('torus.vert', 'torus.frag', 'marker.vert', 'marker.frag')) {
    $compiled = Join-Path $projectRoot ("shaders/$name.spv")
    if (Test-Path -LiteralPath $compiled -PathType Leaf) {
        Remove-Item -LiteralPath $compiled -Force
    }
}
Write-Host "OK: grade 5 files installed in $projectRoot" -ForegroundColor Green
Write-Host 'Keep your current CMake preset (for example, mingw-debug). In VS Code: Build then Run.'
Write-Host 'To revert, run restore_previous_lab.ps1 from this extracted ZIP.'
