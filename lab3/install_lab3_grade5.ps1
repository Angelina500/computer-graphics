# Lab 3, torus variant 7, grade 5. Windows PowerShell; no Python required.
param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$package = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
    $ProjectPath = Join-Path (Split-Path -Parent $package) 'vulkan-starter-app-master'
}
$project = [System.IO.Path]::GetFullPath($ProjectPath)
$cmakeFile = Join-Path $project 'CMakeLists.txt'
if (!(Test-Path -LiteralPath $cmakeFile -PathType Leaf) -or
    !(Test-Path -LiteralPath (Join-Path $project 'source/main.cpp') -PathType Leaf)) {
    throw "Wrong project folder: $project. Pass path to vulkan-starter-app-master."
}
$relativeFiles = @(
  'source/application.cpp', 'source/application.hpp',
  'shaders/torus.vert', 'shaders/torus.frag',
  'shaders/marker.vert', 'shaders/marker.frag'
)
$textureNames = @(
  'ceramic_albedo.png',
  'lava_albedo.png','lava_specular.png','lava_emissive.png',
  'circuit_albedo.png','circuit_specular.png','circuit_emissive.png',
  'copper_albedo.png','copper_specular.png'
)
foreach ($name in $textureNames) { $relativeFiles += 'textures/' + $name }
foreach ($name in $relativeFiles) {
    if (!(Test-Path -LiteralPath (Join-Path $package $name) -PathType Leaf)) {
        throw "Missing file in ZIP: $name"
    }
}
$cmake = [System.IO.File]::ReadAllText($cmakeFile)
$marker = 'add_custom_target(shaders DEPENDS ${_SHADER_BINARIES})'
if (!$cmake.Contains($marker) -or !$cmake.Contains('macro(compile_shader SHADER_FILE)')) {
    throw 'Expected original CMake shader macro. No changes made.'
}
$timestamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$backup = Join-Path $project "backup_before_lab3_grade5_$timestamp"
if (Test-Path $backup) { $backup += '_extra' }
New-Item -ItemType Directory -Force -Path $backup | Out-Null
$priorFiles = $relativeFiles + @('CMakeLists.txt')
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag')) {
    $priorFiles += "shaders/$name.spv"
}
foreach ($name in $priorFiles) {
    $oldFile = Join-Path $project $name
    if (Test-Path -LiteralPath $oldFile -PathType Leaf) {
        $backupFile = Join-Path $backup $name
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $backupFile) | Out-Null
        Copy-Item -LiteralPath $oldFile -Destination $backupFile -Force
    }
}
# Keep an exact inventory of files added, so restoration never deletes unrelated assets.
$relativeFiles | Set-Content -LiteralPath (Join-Path $backup '_installed_file_list.txt') -Encoding UTF8
$backup | Set-Content -LiteralPath (Join-Path $project 'latest_lab3_backup.txt') -Encoding UTF8
Write-Host "Backup created: $backup"

$needed = @()
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag')) {
    $escaped = [regex]::Escape($name)
    if ($cmake -notmatch "(?m)^\s*compile_shader\($escaped\)\s*$") {
        $needed += "compile_shader($name)"
    }
}
if ($needed.Count -gt 0) {
    $cmake = $cmake.Replace($marker, (($needed -join "`r`n") + "`r`n    " + $marker))
}
if (!$cmake.Contains('# CG_LAB3_WIC_LIBS')) {
    $cmake += "`r`n# CG_LAB3_WIC_LIBS`r`nif(WIN32)`r`n  target_link_libraries(`${PROJECT_NAME} PRIVATE ole32 uuid windowscodecs)`r`nendif()`r`n"
}
[System.IO.File]::WriteAllText($cmakeFile, $cmake, [System.Text.UTF8Encoding]::new($false))
foreach ($name in $relativeFiles) {
    $dst = Join-Path $project $name
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath (Join-Path $package $name) -Destination $dst -Force
    Write-Host "Installed $name"
}
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag')) {
    $spv = Join-Path $project "shaders/$name.spv"
    if (Test-Path -LiteralPath $spv) { Remove-Item -LiteralPath $spv -Force }
}
Write-Host ''
Write-Host "OK: Lab 3 grade 5 installed in $project" -ForegroundColor Green
Write-Host 'Open project folder in VS Code, keep your working MinGW preset, Build -> Run.'
Write-Host 'If CMake says cache has wrong source path: CMake: Delete Cache and Reconfigure.'
