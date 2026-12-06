# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Put Git's Unix tools, make, and python3 on PATH for this PowerShell session so site/build.py and make work on Windows.
#   . tools/winbin/env.ps1
#   py -3.12 site/build.py --serve

$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not (Test-Path (Join-Path $Root "site\build.py"))) {
	$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
}
$Winbin = Join-Path $Root "tools\winbin"
$GitUsr = "C:\Program Files\Git\usr\bin"
$GitBin = "C:\Program Files\Git\bin"

$parts = @($Winbin, $GitUsr, $GitBin)
$parts += [System.Environment]::GetEnvironmentVariable("Path", "Machine") -split ";"
$parts += [System.Environment]::GetEnvironmentVariable("Path", "User") -split ";"
$env:Path = ($parts | Where-Object { $_ -and $_ -notmatch "WindowsApps" } | Select-Object -Unique) -join ";"

try {
	$env:RFOUNDRY_PYTHON = (& py -3.12 -c "import sys; print(sys.executable)" 2>$null)
} catch {
	$env:RFOUNDRY_PYTHON = $null
}
if (-not $env:RFOUNDRY_PYTHON) {
	Write-Warning "Python 3.12 not found via py -3.12; install it (winget install Python.Python.3.12) or set RFOUNDRY_PYTHON"
}

Write-Host "RadioFoundry Windows env: python3 -> $(Get-Command python3 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  make -> $(Get-Command make -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  RFOUNDRY_PYTHON=$($env:RFOUNDRY_PYTHON)"
