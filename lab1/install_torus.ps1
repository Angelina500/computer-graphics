# Install variant 7 (torus) into the teacher's Vulkan starter project.
# Runs in PowerShell; Python is not required.
param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
    $desktop = Split-Path -Parent $sourceRoot
    $ProjectPath = Join-Path $desktop 'vulkan-starter-app-master'
}
$projectRoot = [System.IO.Path]::GetFullPath($ProjectPath)
$cmakePath = Join-Path $projectRoot 'CMakeLists.txt'
if (!(Test-Path -LiteralPath $cmakePath -PathType Leaf) -or !(Test-Path -LiteralPath (Join-Path $projectRoot 'source/main.cpp') -PathType Leaf)) {
    throw "Project folder not found or invalid: $projectRoot"
}
$cmake = [System.IO.File]::ReadAllText($cmakePath)
if (!$cmake.Contains('macro(compile_shader SHADER_FILE)')) {
    throw 'Cannot find the standard shader compilation macro in CMakeLists.txt. No files have been changed.'
}
$targetMarker = 'add_custom_target(shaders DEPENDS ${_SHADER_BINARIES})'
if (!$cmake.Contains($targetMarker)) {
    throw 'Cannot find the shader target in CMakeLists.txt. No files have been changed.'
}

# Preserve any prior work (e.g. an earlier lab implementation).
$backupRoot = Join-Path $projectRoot 'backup_before_torus'
New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
foreach ($rel in @('source/application.cpp','source/application.hpp','CMakeLists.txt','shaders/torus.vert','shaders/torus.frag')) {
    $old = Join-Path $projectRoot $rel
    if (Test-Path -LiteralPath $old -PathType Leaf) {
        $backupFile = Join-Path $backupRoot $rel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $backupFile) | Out-Null
        Copy-Item -LiteralPath $old -Destination $backupFile -Force
    }
}

$missingShaderCalls = @()
if ($cmake -notmatch '(?m)^\s*compile_shader\(torus\.vert\)\s*$') { $missingShaderCalls += 'compile_shader(torus.vert)' }
if ($cmake -notmatch '(?m)^\s*compile_shader\(torus\.frag\)\s*$') { $missingShaderCalls += 'compile_shader(torus.frag)' }
if ($missingShaderCalls.Count -gt 0) {
    $cmake = $cmake.Replace($targetMarker, ($missingShaderCalls -join "`r`n") + "`r`n`t" + $targetMarker)
    [System.IO.File]::WriteAllText($cmakePath, $cmake, [System.Text.UTF8Encoding]::new($false))
}

foreach ($rel in @('source/application.cpp','source/application.hpp','shaders/torus.vert','shaders/torus.frag')) {
    $src = Join-Path $sourceRoot $rel
    if (!(Test-Path -LiteralPath $src -PathType Leaf)) { throw "Missing lab file: $src" }
    $dst = Join-Path $projectRoot $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath $src -Destination $dst -Force
    Write-Host "Installed $rel"
}
Write-Host "OK. Torus source is installed in $projectRoot" -ForegroundColor Green
Write-Host "A backup of previous sources is in $backupRoot"
Write-Host 'Open that folder in VS Code and build with CMake.'
