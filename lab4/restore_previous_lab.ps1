param([string]$ProjectPath = '')
$ErrorActionPreference = 'Stop'
$package = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrWhiteSpace($ProjectPath)) {
  $ProjectPath = Join-Path (Split-Path -Parent $package) 'vulkan-starter-app-master'
}
$project = [System.IO.Path]::GetFullPath($ProjectPath)
$ptr = Join-Path $project 'latest_lab4_backup.txt'
if (!(Test-Path -LiteralPath $ptr)) { throw "Backup pointer missing: $ptr" }
$backup = (Get-Content -LiteralPath $ptr | Select-Object -First 1).Trim()
if (!(Test-Path -LiteralPath (Join-Path $backup 'CMakeLists.txt'))) {
  throw "Backup incomplete: $backup"
}
$installed = Get-Content -LiteralPath (Join-Path $backup '_installed_file_list.txt')
foreach ($rel in $installed) {
  $src = Join-Path $backup $rel
  $dst = Join-Path $project $rel
  if (Test-Path -LiteralPath $src -PathType Leaf) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath $src -Destination $dst -Force
  } elseif (Test-Path -LiteralPath $dst -PathType Leaf) {
    Remove-Item -LiteralPath $dst -Force
  }
}
Copy-Item -LiteralPath (Join-Path $backup 'CMakeLists.txt') -Destination (Join-Path $project 'CMakeLists.txt') -Force
foreach ($name in @('torus.vert','torus.frag','marker.vert','marker.frag','shadow.vert')) {
  $rel = "shaders/$name.spv"
  $src = Join-Path $backup $rel; $dst = Join-Path $project $rel
  if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination $dst -Force }
  elseif (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Force }
}
Write-Host "Restored previous laboratory from $backup" -ForegroundColor Green
Write-Host 'In VS Code press Build to refresh the executable.'
