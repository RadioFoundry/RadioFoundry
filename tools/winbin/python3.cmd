@echo off
REM SPDX-License-Identifier: MIT
REM Copyright (c) 2026 The RadioFoundry Authors
REM Shim so make and scripts that call "python3" find Python 3.12 on Windows.
py -3.12 %*
