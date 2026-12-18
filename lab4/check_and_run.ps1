param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$package = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
  $ProjectPath = Join-Path (Split-Path -Parent $package) 'vulkan-starter-app-master'
}
$project = [System.IO.Path]::GetFullPath($ProjectPath)
$shaders = @('torus.vert','torus.frag','marker.vert','marker.frag','shadow.vert')
foreach ($s in $shaders) {
  $path = Join-Path $project "shaders/$s.spv"
  if (!(Test-Path -LiteralPath $path)) { throw "Missing $path. Press Build in VS Code." }
}
$needed = @('ceramic_albedo.png','lava_albedo.png',
  'lava_specular.png','lava_emissive.png','circuit_albedo.png','circuit_specular.png',
  'circuit_emissive.png','copper_albedo.png','copper_specular.png')
foreach ($item in $needed) {
  if (!(Test-Path -LiteralPath (Join-Path $project "textures/$item"))) {
    throw "Missing texture $item. Run install_lab4.ps1 again."
  }
}
$programs = @(Get-ChildItem -LiteralPath (Join-Path $project 'build-debug') -Filter 'vulkan-starter-app.exe' -Recurse -File -ErrorAction SilentlyContinue)
if ($programs.Count -eq 0) { throw 'No vulkan-starter-app.exe in build-debug. Press Build.' }
$exe = $programs[0].FullName
Write-Host "Starting: $exe"
Push-Location $project
try {
  $process = Start-Process -FilePath $exe -WorkingDirectory $project -Wait -PassThru
  Write-Host "Exited with code $($process.ExitCode)"
  $log = Join-Path (Split-Path -Parent $exe) 'torus_lab4_startup.log'
  if (Test-Path -LiteralPath $log) {
    Write-Host "Startup log: $log"; Get-Content -LiteralPath $log -Tail 20
  }
} finally { Pop-Location }
