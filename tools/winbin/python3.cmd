@echo off
REM SPDX-License-Identifier: MIT
REM Copyright (c) 2026 The RadioFoundry Authors
REM Shim so make and scripts that call "python3" find the newest Python 3 on Windows.
py -3 %*
