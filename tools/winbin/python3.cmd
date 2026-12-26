@echo off
REM SPDX-License-Identifier: MIT
REM Copyright (c) 2026 The RadioFoundry Authors
REM Shim so make and scripts that call "python3" find the Python that env.ps1 found, else py -3.
setlocal
set PY=py -3
if defined RFOUNDRY_PYTHON set PY="%RFOUNDRY_PYTHON%"
%PY% %*
