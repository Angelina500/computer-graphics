# Runs Vulkan lab 2 from the starter-project root, where shaders live.
param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
    $ProjectPath = Join-Path (Split-Path -Parent $scriptRoot) 'vulkan-starter-app-master'
}
$projectRoot = [System.IO.Path]::GetFullPath($ProjectPath)
if (!(Test-Path (Join-Path $projectRoot 'CMakeLists.txt'))) {
    throw "Starter project not found: $projectRoot"
}
$missing = @()
foreach ($name in @('torus.vert.spv', 'torus.frag.spv', 'marker.vert.spv', 'marker.frag.spv')) {
    $shaderPath = Join-Path $projectRoot ("shaders/" + $name)
    if (!(Test-Path $shaderPath -PathType Leaf)) {
        Write-Warning "MISSING: shaders/$name"
        $missing += $name
    } else {
        Write-Host "OK shaders/$name"
    }
}
if ($missing.Count -gt 0) {
    Write-Host 'Rebuild the project in VS Code first. Missing shader files will prevent startup.' -ForegroundColor Yellow
    exit 2
}
$buildRoot = Join-Path $projectRoot 'build-debug'
if (!(Test-Path $buildRoot)) { throw "Build directory not found: $buildRoot" }
$exe = Get-ChildItem -Path $buildRoot -Recurse -File -Filter 'vulkan-starter-app.exe' |
       Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (!$exe) { throw 'EXE not found in build-debug. Click Build in VS Code first.' }
Write-Host "Launching $($exe.FullName) from $projectRoot"
Push-Location $projectRoot
try {
    & $exe.FullName
    Write-Host "Exit code: $LASTEXITCODE"
    Write-Host "On failed startup, check $($exe.DirectoryName)\torus_lab2_startup.log"
} finally {
    Pop-Location
}
