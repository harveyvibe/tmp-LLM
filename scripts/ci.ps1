[CmdletBinding()]
param(
  [string]$Preset = "windows-mingw-release",
  [switch]$SkipFormat
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$repoRoot = Split-Path -Parent $PSScriptRoot
$totalWatch = [System.Diagnostics.Stopwatch]::StartNew()
$script:appVersion = ""

function Invoke-Stage {
  param(
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][scriptblock]$Action
  )

  Write-Host ""
  Write-Host "==> $Name" -ForegroundColor Cyan
  $watch = [System.Diagnostics.Stopwatch]::StartNew()
  try {
    & $Action
    $watch.Stop()
    Write-Host ("[PASS] $Name ({0:N2}s)" -f $watch.Elapsed.TotalSeconds) -ForegroundColor Green
  } catch {
    $watch.Stop()
    Write-Host ("[FAIL] $Name ({0:N2}s): $($_.Exception.Message)" -f $watch.Elapsed.TotalSeconds) -ForegroundColor Red
    throw
  }
}

function Invoke-Native {
  param(
    [Parameter(Mandatory = $true)][string]$FilePath,
    [string[]]$Arguments = @()
  )

  $global:LASTEXITCODE = 0
  & $FilePath @Arguments
  if ($LASTEXITCODE -ne 0) {
    throw "Command failed with exit code ${LASTEXITCODE}: $FilePath $($Arguments -join ' ')"
  }
}

function Invoke-HeadlessExe {
  param(
    [Parameter(Mandatory = $true)][string]$FilePath,
    [Parameter(Mandatory = $true)][string]$Argument
  )

  $outFile = [System.IO.Path]::GetTempFileName()
  $errFile = [System.IO.Path]::GetTempFileName()
  try {
    $proc = Start-Process -FilePath $FilePath `
      -ArgumentList $Argument `
      -NoNewWindow `
      -Wait `
      -PassThru `
      -RedirectStandardOutput $outFile `
      -RedirectStandardError $errFile

    $stdout = ""
    if (Test-Path $outFile) {
      $rawOut = Get-Content -Raw -Path $outFile
      if ($null -ne $rawOut) {
        $stdout = [string]$rawOut
      }
    }
    $stderr = ""
    if (Test-Path $errFile) {
      $rawErr = Get-Content -Raw -Path $errFile
      if ($null -ne $rawErr) {
        $stderr = [string]$rawErr
      }
    }

    if ($proc.ExitCode -ne 0) {
      throw "$FilePath $Argument exited with code $($proc.ExitCode). Stderr: $($stderr.Trim())"
    }
    return $stdout
  } finally {
    Remove-Item -Path $outFile, $errFile -Force -ErrorAction SilentlyContinue
  }
}

Push-Location $repoRoot
try {
  if ($Preset.StartsWith("windows-mingw", [System.StringComparison]::OrdinalIgnoreCase)) {
    $existingGxx = Get-Command g++ -ErrorAction SilentlyContinue
    $usingUcrt64 = ($null -ne $existingGxx) -and ($existingGxx.Source -match '\\ucrt64\\bin\\')
    if (-not $usingUcrt64) {
      $ucrtBin = "C:\msys64\ucrt64\bin"
      if (Test-Path $ucrtBin) {
        $env:PATH = "$ucrtBin;$env:PATH"
        Write-Host "Prepended $ucrtBin to PATH for preset '$Preset'." -ForegroundColor DarkGray
      }
    } else {
      Write-Host "Using existing UCRT64 toolchain: $($existingGxx.Source)" -ForegroundColor DarkGray
    }
  }

  # Stage 1: Format check
  Invoke-Stage -Name "1/6 Format check (clang-format)" -Action {
    if ($SkipFormat) {
      Write-Host "Skipped (-SkipFormat)." -ForegroundColor Yellow
      return
    }

    $clangFormat = Get-Command clang-format -ErrorAction SilentlyContinue
    if ($null -eq $clangFormat) {
      throw "clang-format not found on PATH. Install clang-format or re-run with -SkipFormat."
    }

    $sourceRoots = @()
    if (Test-Path "src") {
      $sourceRoots += "src"
    }
    if (Test-Path "tests") {
      $sourceRoots += "tests"
    }

    $cppFiles = @()
    foreach ($root in $sourceRoots) {
      $matched = Get-ChildItem -Path $root -Recurse -File | Where-Object {
        $_.Extension -ieq ".hpp" -or $_.Extension -ieq ".cpp"
      } | Sort-Object -Property FullName | ForEach-Object {
        $_.FullName
      }
      if ($null -ne $matched) {
        $cppFiles += $matched
      }
    }

    if ($cppFiles.Count -eq 0) {
      throw "No .hpp or .cpp files found under src/ or tests/."
    }

    Write-Host "Checking $($cppFiles.Count) C++ files..."
    Invoke-Native -FilePath $clangFormat.Source -Arguments (@("--dry-run", "--Werror") + $cppFiles)
  }

  # Stage 2: Prompt & version consistency check
  Invoke-Stage -Name "2/6 Prompt & version consistency check" -Action {
    if (-not (Test-Path "VERSION")) {
      throw "VERSION file not found."
    }
    $version = (Get-Content -Raw -Path "VERSION").Trim()
    if ($version -notmatch '^\d+\.\d+\.\d+$') {
      throw "VERSION must match strict semver (MAJOR.MINOR.PATCH), got: '$version'"
    }
    $script:appVersion = $version
    Write-Host "VERSION: $version"

    $expectedPrompts = @(
      "prompts\assistant.md",
      "prompts\attached-files.md",
      "prompts\clock.md",
      "prompts\freshness.md",
      "prompts\ocr.md",
      "prompts\retrieval-note.md",
      "prompts\runtime-context.md",
      "prompts\tool-loop.md",
      "prompts\web-evidence.md",
      "prompts\actions\explain-image.md",
      "prompts\actions\explain-text.md",
      "prompts\actions\refine.md",
      "prompts\actions\research.md",
      "prompts\actions\summarize.md",
      "prompts\capabilities\search-disabled.md",
      "prompts\capabilities\search-enabled.md",
      "prompts\capabilities\search-unavailable.md"
    )

    $missing = @()
    foreach ($promptPath in $expectedPrompts) {
      if (-not (Test-Path $promptPath)) {
        $missing += $promptPath
      }
    }
    if ($missing.Count -gt 0) {
      throw "Missing prompt file(s): $($missing -join ', ')"
    }

    $actualCount = @(Get-ChildItem -Path "prompts" -Recurse -File -Filter "*.md").Count
    if ($actualCount -ne 17) {
      throw "Expected 17 prompt markdown files under prompts/, found $actualCount."
    }
    Write-Host "Verified all 17 prompt files."

    if (-not (Test-Path "CHANGELOG.md")) {
      throw "CHANGELOG.md not found."
    }
    $changelog = Get-Content -Raw -Path "CHANGELOG.md"
    $headingPattern = "(?m)^## v" + [regex]::Escape($version) + "(\s|$)"
    if ($changelog -notmatch $headingPattern) {
      throw "CHANGELOG.md does not contain heading '## v$version'."
    }
    Write-Host "Verified CHANGELOG.md contains '## v$version'."
  }

  # Stage 3: CMake configure + build
  Invoke-Stage -Name "3/6 CMake configure + build ($Preset)" -Action {
    Invoke-Native -FilePath "cmake" -Arguments @("--preset", $Preset)
    Invoke-Native -FilePath "cmake" -Arguments @("--build", "--preset", $Preset)
  }

  # Stage 4: CTest full suite
  Invoke-Stage -Name "4/6 CTest suite ($Preset)" -Action {
    Invoke-Native -FilePath "ctest" -Arguments @("--preset", $Preset, "--output-on-failure")
  }

  # Stage 5: Headless binary smoke checks
  Invoke-Stage -Name "5/6 Headless binary smoke checks" -Action {
    $exePath = Join-Path $repoRoot ("build\" + $Preset + "\TempLLM.exe")
    if (-not (Test-Path $exePath)) {
      throw "Built executable not found: $exePath"
    }

    $verOut = (Invoke-HeadlessExe -FilePath $exePath -Argument "--version").Trim()
    Write-Host "version output: $verOut"
    $expectedVer = "TempLLM $($script:appVersion)"
    if ($verOut -ne $expectedVer) {
      throw "Expected '$expectedVer', got '$verOut'"
    }

    $smokeOut = (Invoke-HeadlessExe -FilePath $exePath -Argument "--smoke-test").Trim()
    Write-Host "smoke output: $smokeOut"
    if ($smokeOut -notmatch "SMOKE_TEST_OK") {
      throw "Expected output containing SMOKE_TEST_OK, got '$smokeOut'"
    }
  }

  # Stage 6: Portable ZIP packaging
  Invoke-Stage -Name "6/6 Portable ZIP packaging" -Action {
    $exePath = Join-Path $repoRoot ("build\" + $Preset + "\TempLLM.exe")
    $distDir = Join-Path $repoRoot "dist"
    $zipName = "TempLLM-v$($script:appVersion)-win64-portable.zip"
    $zipPath = Join-Path $distDir $zipName
    $sumsPath = Join-Path $distDir "SHA256SUMS.txt"

    & (Join-Path $repoRoot "scripts\package-portable.ps1") -ExePath $exePath -Version $script:appVersion

    $hash = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $sumsContent = "$hash  $zipName`n"
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($sumsPath, $sumsContent, $utf8NoBom)

    Write-Host "SHA256:  $hash  $zipName"
  }

  $totalWatch.Stop()
  Write-Host ""
  Write-Host ("All 6 CI stages passed in {0:N2}s." -f $totalWatch.Elapsed.TotalSeconds) -ForegroundColor Green
} finally {
  Pop-Location
}
