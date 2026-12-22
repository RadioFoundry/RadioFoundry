# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Put Git's Unix tools, make, and python3 on PATH for this PowerShell session so site/build.py and make work on Windows.
#   . tools/winbin/env.ps1
#   py -3 site/build.py --serve

$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not (Test-Path (Join-Path $Root "site\build.py"))) {
	$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
}
$Winbin = Join-Path $Root "tools\winbin"

$parts = @($Winbin)
$git = Get-Command git -ErrorAction SilentlyContinue
if ($git) {
	# git.exe is in <Git>\cmd or <Git>\bin; sh and sed are in <Git>\usr\bin
	$GitRoot = Split-Path (Split-Path $git.Source)
	$parts += @((Join-Path $GitRoot "usr\bin"), (Join-Path $GitRoot "bin"))
} else {
	Write-Warning "git not found on PATH; install Git for Windows (it provides sh and sed)"
}
$parts += [System.Environment]::GetEnvironmentVariable("Path", "Machine") -split ";"
$parts += [System.Environment]::GetEnvironmentVariable("Path", "User") -split ";"
$env:Path = ($parts | Where-Object { $_ -and $_ -notmatch "WindowsApps" } | Select-Object -Unique) -join ";"

try {
	$env:RFOUNDRY_PYTHON = (& py -3 -c "import sys; print(sys.executable)" 2>$null)
} catch {
	$env:RFOUNDRY_PYTHON = $null
}
if (-not $env:RFOUNDRY_PYTHON) {
	Write-Warning "no Python 3 found via py -3; install Python 3.11 or later (winget install Python.Python.3.12) or set RFOUNDRY_PYTHON"
}

Write-Host "RadioFoundry Windows env: python3 -> $(Get-Command python3 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  sh -> $(Get-Command sh -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  make -> $(Get-Command make -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  RFOUNDRY_PYTHON=$($env:RFOUNDRY_PYTHON)"
