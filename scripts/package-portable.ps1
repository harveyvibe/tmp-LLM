<#
.SYNOPSIS
  Builds the portable ZIP. Used by scripts/ci.ps1 and the release workflow, so that both ship the
  same files.
#>
param(
  [Parameter(Mandatory = $true)][string]$ExePath,
  [Parameter(Mandatory = $true)][string]$Version
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$distDir = Join-Path $repoRoot "dist"
$stageDir = Join-Path $distDir "portable-stage"
$zipPath = Join-Path $distDir "TempLLM-v$Version-win64-portable.zip"

if (Test-Path $stageDir) {
  Remove-Item $stageDir -Recurse -Force
}
try {
  New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

  Copy-Item $ExePath -Destination $stageDir
  foreach ($file in @("README.md", "LICENSE", "CHANGELOG.md")) {
    Copy-Item (Join-Path $repoRoot $file) -Destination $stageDir
  }

  if (Test-Path $zipPath) {
    Remove-Item $zipPath -Force
  }
  Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $zipPath -Force
} finally {
  if (Test-Path $stageDir) {
    Remove-Item $stageDir -Recurse -Force
  }
}
Write-Host "Created: $zipPath"
