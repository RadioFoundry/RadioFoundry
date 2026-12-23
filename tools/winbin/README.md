<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Windows helpers for the site and make

The site build and the Makefiles expect Unix tools (`make`, `sed`, `sh`) and `python3` (3.11+). On Windows:

1. Install [Git for Windows](https://git-scm.com/download/win) (provides `sh`, `sed`, …)
2. Install Python 3.11 or later, for example `winget install Python.Python.3.12`
3. `winget install ezwinports.make`
4. In PowerShell from the repo root:

```
. tools/winbin/env.ps1
python3 -m pip install -r site/requirements.txt
python3 site/build.py --serve
```

`env.ps1` puts this directory (python3/python shims), the Unix tools of the Git on `PATH` (its `usr\bin`), and make on
`PATH` for the session, and sets `RFOUNDRY_PYTHON` to the Python 3 it finds (`py -3`, else `python3` or `python`), which
the shims run. A Python from the Microsoft Store works too.
