# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Put Git's Unix tools, make, and python3 on PATH for this PowerShell session so site/build.py and make work on Windows.
#   . tools/winbin/env.ps1
#   python3 site/build.py --serve

$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not (Test-Path (Join-Path $Root "site\build.py"))) {
	$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
}
$Winbin = Join-Path $Root "tools\winbin"

# The newest Python 3, looked for before PATH changes: RFOUNDRY_PYTHON if set, else py -3, python3 or python. Windows
# puts stand-ins for the last two in the WindowsApps folder that only open the Store, so a command counts only when it
# names its own program
if ($env:RFOUNDRY_PYTHON -and -not (Test-Path $env:RFOUNDRY_PYTHON)) { $env:RFOUNDRY_PYTHON = $null }
$FromStore = "$($env:RFOUNDRY_PYTHON)" -match "WindowsApps"
foreach ($name in "py", "python3", "python") {
	foreach ($cmd in @(Get-Command $name -All -CommandType Application -ErrorAction SilentlyContinue)) {
		if ($env:RFOUNDRY_PYTHON -or (Split-Path $cmd.Source) -eq $Winbin) { continue }
		$opt = @(if ($name -eq "py") { "-3" })
		try {
			$exe = & $cmd.Source @opt -c "import sys; print(sys.executable if sys.version_info[0] == 3 else '')" 2>$null |
				Select-Object -Last 1
		} catch {
			$exe = $null
		}
		if ($exe -and (Test-Path $exe)) {
			$env:RFOUNDRY_PYTHON = $exe
			$FromStore = "$($cmd.Source) $exe" -match "WindowsApps"
		}
	}
}
if (-not $env:RFOUNDRY_PYTHON) {
	Write-Warning "no Python 3 found; install Python 3.11 or later (winget install Python.Python.3.12) or set RFOUNDRY_PYTHON"
}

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
# WindowsApps goes, for its stand-ins, unless the Python found is started from there
$env:Path = ($parts | Where-Object { $_ -and ($FromStore -or $_ -notmatch "WindowsApps") } | Select-Object -Unique) -join ";"

Write-Host "RadioFoundry Windows env: python3 -> $(Get-Command python3 -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  sh -> $(Get-Command sh -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  make -> $(Get-Command make -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source)"
Write-Host "  RFOUNDRY_PYTHON=$($env:RFOUNDRY_PYTHON)"
