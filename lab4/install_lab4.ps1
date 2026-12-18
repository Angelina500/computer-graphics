# Lab 4, torus variant 7, grade 3. Windows PowerShell; no Python required.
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
  'shaders/marker.vert', 'shaders/marker.frag', 'shaders/shadow.vert'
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
# Require the core Vulkan 1.3 feature before creating the logical device.
$graphicsFile = Join-Path $project 'source/graphics_internal.cpp'
$graphics = [System.IO.File]::ReadAllText($graphicsFile)
if (!$graphics.Contains('// CG_LAB4_DYNAMIC_RENDERING')) {
    $versionPattern = 'require_api_version\(\s*(?:VK_MAKE_VERSION\(\s*1\s*,\s*\d+\s*,\s*\d+\s*\)|VK_API_VERSION_1_[0-4]|1\s*,\s*\d+\s*,\s*\d+)\s*\)'
    $version = [regex]::new($versionPattern)
    $selector = [regex]::new('(?m)^([ \t]*)auto\s+pds_result\s*=\s*pds\.')
    if (!$version.IsMatch($graphics) -or !$selector.IsMatch($graphics)) {
        throw 'Unrecognized graphics_internal.cpp. No changes made. Send this file for adaptation.'
    }
    $graphics = $version.Replace($graphics, 'require_api_version(VK_API_VERSION_1_3)', 1)
    $graphics = $selector.Replace($graphics, {
        param($m)
        $indent = $m.Groups[1].Value
        $indent + '// CG_LAB4_DYNAMIC_RENDERING' + "`r`n" +
        $indent + 'VkPhysicalDeviceVulkan13Features lab4_features{};' + "`r`n" +
        $indent + 'lab4_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;' + "`r`n" +
        $indent + 'lab4_features.dynamicRendering = VK_TRUE;' + "`r`n" +
        $indent + 'pds.set_minimum_version(1, 3).set_required_features_13(lab4_features);' + "`r`n" + $m.Value
    }, 1)
    # Report instance creation failure instead of calling value() on an error.
    $instanceValue = [regex]::new('(?m)^([ \t]*)auto\s+vkb_instance\s*=\s*ibr\.value\(\);')
    if ($instanceValue.IsMatch($graphics)) {
        $graphics = $instanceValue.Replace($graphics, {
            param($m)
            $m.Groups[1].Value + 'if (!ibr) { std::cerr << ibr.error().message() << std::endl; return false; }' + "`r`n" + $m.Value
        }, 1)
    }
}
$timestamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$backup = Join-Path $project "backup_before_lab4_grade3_$timestamp"
if (Test-Path $backup) { $backup += '_extra' }
New-Item -ItemType Directory -Force -Path $backup | Out-Null
$priorFiles = $relativeFiles + @('CMakeLists.txt','source/graphics_internal.cpp')
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag','shadow.vert')) {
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
($relativeFiles + @('source/graphics_internal.cpp')) | Set-Content -LiteralPath (Join-Path $backup '_installed_file_list.txt') -Encoding UTF8
$backup | Set-Content -LiteralPath (Join-Path $project 'latest_lab4_backup.txt') -Encoding UTF8
Write-Host "Backup created: $backup"

$needed = @()
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag','shadow.vert')) {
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
[System.IO.File]::WriteAllText($graphicsFile, $graphics, [System.Text.UTF8Encoding]::new($false))
foreach ($name in $relativeFiles) {
    $dst = Join-Path $project $name
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath (Join-Path $package $name) -Destination $dst -Force
    Write-Host "Installed $name"
}
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag','shadow.vert')) {
    $spv = Join-Path $project "shaders/$name.spv"
    if (Test-Path -LiteralPath $spv) { Remove-Item -LiteralPath $spv -Force }
}
Write-Host ''
Write-Host "OK: Lab 4 grade 3 installed in $project" -ForegroundColor Green
Write-Host 'Open project folder in VS Code, keep your working MinGW preset, Build -> Run.'
Write-Host 'If CMake says cache has wrong source path: CMake: Delete Cache and Reconfigure.'
