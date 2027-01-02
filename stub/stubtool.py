#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""stubtool: flash access for RadioFoundry-supported radios through a RAM monitor (the stub). Today: read the program flash and the data flash of an HR_C7000 radio (DM-32UV, DM-1801 Pro) through the chip's
serial boot ROM, every reply checked, both memories in one power-on. Protocol, history and the stub's source:
stub/USER-GUIDE.md in the RadioFoundry repository.

    stubtool.py PORT --progmem progmem.bin --q128 q128.bin     both memories, one boot (1 MB + 16 MB)
    stubtool.py PORT --q128 q.bin --q128-range 0x7C000:0x7C200   part of one (any byte range)
    stubtool.py PORT --verify-q128 q128.bin                      compare flash with a file by CRC, no data transferred
    (radio on and running RadioFoundry, or a loader left running: found by itself; radio off: the boot ROM at power-on)
    stubtool.py PORT --write-app rfoundry_dm1801pro.bin   install a RadioFoundry build (changed sectors only), then restart into it
    stubtool.py PORT --boot reset                         leave a loader left running: restart into the firmware, no power cycle
    stubtool.py PORT --probe                                    chip IDs and a few registers, no files
    stubtool.py PORT --peek 0x14020000:16                       read radio memory (registers, SRAM, flash window)
    stubtool.py PORT out.bin --mem q128                         the old form: one memory into out.bin
    stubtool.py --self-test                                     against a simulated radio, no hardware

Radio OFF, cable in, run the script, then switch the radio ON within --wait seconds (or --rfoundry-enter with the radio running RadioFoundry).
Reads never write. Only --write-app (the application area from 0xC000, never the bootloader) and --write-test (reserved
test sectors: the program flash's, and the data flash's the board names in board.toml [flash.stub] write_test) write flash. The monitor the script loads into the radio's RAM is embedded below (source: the stub's own repository folder), so this file
needs only Python 3 and pyserial.
"""
import argparse
import base64
import contextlib
import hashlib
import io
import os
import random
import re
import sys
import time
import types
import zlib

# the board registry (tools/boards.py generates it): the boards with a stub profile, their pins and memories
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "rfoundry"))
from rfoundry import boards as rfoundryboards  # noqa: E402
from rfoundry import debuglink as rfdl  # noqa: E402  (debug link command names)
from rfoundry import protect  # noqa: E402  (protected flash regions, board.toml [[flash.protect]])
from rfoundry import stamp as rfstamp  # noqa: E402  (the image stamp, docs/spec/image-stamp.md)

# --- STUB begin (stub/embed.py rewrites everything up to the end marker)
STUB_SHA256 = "053a6b645d122dc85443616ed622c3a91229d8f949fc5e07aec68d14a8e4cbe1"
STUB_B64 = (
    "eNpdWA90U2WWvy/vpe+leW1e2wCusMNrAmnLvzYNfy0e06bQP9SFGUUr/uGlff2jfSkMgnYE10A7tR5QSpPFjM6OsM6pzhw9BhLW"
    "zO66p0qKXWFWUGASbbGQFEiLgiuObWj79n4Bj3Mm53zfe9/33fvd+/3u/e69L+4+cSsnQJ8oc0L7FiiqEJqFAZnh4ChtmmRheEQL"
    "DFDgBtDCKSMFA3UULKDbFenAmwkDmEdp41slhiIh0B4VxKLm9StpGY4AjjUJC8Do7PfFfqhyVvdJjrDolg6YE1pgRYgbisS4QZBO"
    "mDcYFtbIAk8jpbmfrqLDZveAnM59IsnW8K78TR3SgKzhoGh1m2vTD+xcGy8LHIzdBwJnGhWM7pG5ImW7sZVK8CD2hBXp6Oo206jG"
    "eJM1jWYZv2XFnv9Vws3fs2eMtEuNXVKRvyGTY5A/M8XPxAl/bk/f1rDiPHrASHj/muL9jj1k2+FI82iU1W0AnyO/w2XBs645WBen"
    "RDqRBtJBOq6KHiOT4AAWz0/cVKEI8scRsaXar1lIITPXI4bFB1e3kff7PKVxjahJTKkQIHueNqqxx1VA7p/OLrq7jYTW4TFdc4M5"
    "IHoojyNwG2POvsED4eGNTpTKK4y9Lm4Qeenv+W/Lmo+y7ClZRColmhLjKpF5BmWaUebPgOBxTSW0DO7zo7yOsHOjGFhUkxvIJTJX"
    "lcXdRcIRR2D+nV1oOGC0eyZYt+1px0cyFJf587hhW4tD8rO2Uv98f6O/yb+2uw41rChJ4yruvM3iKZu7+IGyPbKRqxCcR8FG6Fr8"
    "T/tlP2Wr8xPrAryNvsXavmQ52yhaIN24R76mfyK77mgCsXws29nT7ND08GiNz4xOxNHhYl3ECnoFrGrs+2k5ZRV0VJt8rMd4XNEr"
    "RGMNzkBxeYBw0LjRaSOF1Bemu42r206j9+QhdhuOO8J01bUoiO+NaMSMRBas9P84+w7OLo5zIvGvtm7p36AojYGF5sRoytbdRvJ+"
    "XU2ynxtvI7ItK51zeoZHNoO6NA/xIvp5jHWeH9h9smHLnn47nzEKsLxJ4DJQwv3hjKq+7t64Viy/l+d29y+GtU0G7qgUZ/cPgvju"
    "CMAYi72wOPFNSt6X7HsREA8dhtxrLLGleZQyPizAUnuAnNEe6CreWAaL9h5d0kOPzpk0f0xXOcMOcdi6vDSstB6lrNlFamzXNPFr"
    "prgi4C7SFv86oLFWBHLsauwuVWMVEXU1lqMeMBJbwLYvNpW6JXdl2T6lzr3VQbsHlLvsvKJpW93WIXXKL4/+K2g4gqO02x2uqcxQ"
    "hkcM4tdn3By1RV73rQK5+8L2yk65HWdfPtPOZSjX9IgYuKO0WLxTHFwJ+evcQxmiOLgK1vulwXvgSb8Yt4F75B602eEoAOSmNQWl"
    "ru1J/To/FFf7aYwdjE3yr27T2qZYcn8Kp5/PuTfH7mneNCD1SdIRyuY8QmScM+YaG/37XU/6ZD/YnNhgYZ1fa1vnuuJT/JlRtKit"
    "yL/Gf8UPQ5wo+d9QHlVo1yxFjX02TReHJNpK3m9MQyIDyBoZ/WWatynBNJsUpIz/YiRU3ImLD5GVwWkRLUQXc/0XN4YkMvP5tEMR"
    "E3GVUJHxSaQYUuPseWNPtho7O2XyfppNJR6B30cZsd77LnrqxYNrvDz6RnxkFnCjFNjDL8Ef0GP5xF2wJlgfNDJgrpEf4ucnHsQ5"
    "OjXnSnn1MnDbnnVAQZ9kDjYES7Ic3tLTDuiSKqVT2w/vhv4rG+mDMLYZI55jTIUyflB2yHIkXzwha/l5g/miGntoirlDsQYpbPxj"
    "DYSi4A5FAVKsmTporAvKkTzRVdueKIDyiEXEOGiXBy2i00tjDJK8ZOUuQLSDDQdRW9uW0zWM9dk5L/gl85bfsCeVmYxqMzLqsvdZ"
    "ytqH7VNWOtgnyYN4Tw7evqvXVRn3NSe+Vg/jybSJN9Xf41ibeEPVJEbU/GWvsc3ol0FsJA/Nm0FhXHa4NEUsxrINUwTn+6eY/uGN"
    "aqxqStiuxtZOfUJD0aOKR6mvhQWfYFZRY6unaLwFq6Zg2S8aOM5j3I1+ViTBdsi9zkKnGls01YAxiyBFI3WBCvPBMsZG0J+kbkcJ"
    "7fJ3v8XTJSxXWmLmy0pcPGX0GctLpvRuG5VgNPWOam9HVCfWhHdDjWwOi/wW74DkDC9GIf/U9Fddh9Ti5Zr6pJZgdTBm0NpmM1Ri"
    "DtqvzuFenuvtX9vp3NdwHLleVx6UtF41dm4KEplQ4bV4yejg1I8e2M+Ktius0wvFa/HmLXocFmia5nARyeSlx1RDR3NZ0BkMGH7k"
    "e24KbGVeWPgJ5s5t2a8q9UGNFWw5iFfJ9CEWb5oYbAaRzr3A1geJ/TS2T1kqUYh61TvcKz70jlR8HO4CvpHuF/mVj9PeN5ETpg85"
    "6VHVsK+BDn4YfF4/z6tR6CCVmIkRlRWOBGucbVk3g0/jfs8FfxVsCz4bfCa4I7gzeDRI2w6xdttZ9ivlVeW/WcLBj7phUXhRJYmN"
    "ctwBP/eSqEd59mG/rWmBh+XKV9XoZzH8KAffsGWr5vCaVZlcbqIWwGpfzo2qNBTEEPXhJjtHWR9mHKsm+WcRieuGZToKtdng7ZAo"
    "axdrxsgzz1MwwggcSophFCgMW6C2kecu9S+AK57R03nw0WkLDO7w7fhdg4uPRbXiP0uZy2tlQmuOpok6TCfb0e/Smx78dtc/UEAr"
    "hhFaSMQBJO7GcokxRzXidRzBkkQgca6UsSSOqRVjwLyuD7Jmj2GUh11yGhfDW68vCDcxHG1dEHiZvdSfB5fO5MKHL5ZvH1jb4TK9"
    "WFRaqxx/MYLvVk3truVVlzzl0mMSFQWhckxVLw6BcDev6S8AzZk8KIhQqHF+6WNKIqKBGxVhV0GEhpU43iSzHGPND9BDrKixnmQL"
    "UbN5gY0sh5mlckyE6/iMYfzbqV/Hhkt9O9JHDZDfWIlZ6m2XeM4C5OQZ3GAtrMgdyRSgUDc2DfdyF5+APMsQQD2iYwoXgFI3HF4A"
    "df0WWDIE4ljrEvSn3oYlnJnEtigrttYtOFsAg4/Y8QRmHMc9l51X1188nGllGilLBreyFpZfH8kWYIkB97+b+/ARsOAJYZ6HoL5L"
    "OhGYF5gfMLLDvQUj0wJYPmAteGcXIgVYWvAEA2zf4etkJXcYMb5js1WXPfkcOdPw2dvnuIKUWdwwamlA21+MZwp4eoFFiTO5tPD+"
    "FBbDvWbkjm8yIdVwfz7EnV808NwuyRJgrIvYG8u/YC+j1OlCsMRTOuSndCBoXsOKqMHxKtYiG9OcDrg6PRXD9dUkrpiZNJKraZfk"
    "ZRZSJRruANYg5O79ZUqNvTGpxn6Y/I4lcYx1UcvV2OUkYNVAYtmVJKkt04HwRWQtBymu/0KuC5O3839XlhqLTMoRP08nBFBjbyfl"
    "yGJzpuRO6ICJLDGrMd0tsMmDfv4A5sSIcRFmzMu3dgoGF+0hVdMzyfcFsDIYIX6ZVGMvJcGmxWjsPAb5sBCOPRkCjJQdybKVk3rA"
    "akUKQxXWD8n21p9GO5KOvxm1Jo+7yIhjjvxqxe9O3YnVtHJ7dXOSdv1EW5tc0G+eN6icVvqU9sQp1bHyf/S6/oLKx1p1Yxwzg4tm"
    "z26FFV+2PtFo5B5V8lqhGHEWnvRdku/mhB098hwerOlFNAPWTNRyavKP7E97L0i6MXdwg2idPGKdCyzsdmMdARjhqscoWM45bC24"
    "ugJ7Ch7AXgMPYk/DRuwZKMNeC1rs07DeaBlkgcMeq3zsddAyqMfGw7qhdMQ8mGyrbBnMgK3YZ0Iz9gbQDwqQtTR9VAsLtdVjHNi5"
    "qjEDSFcf1shZiDxmWvy6Qvxfm9BHAF4QyAwdAFsDZmOGW49W/sPEcwLzN5S/RkoKdqQomRRlwR1K78R+oQXvvUGoC2K+uqUNZghq"
    "bP4tCPL4zL1FBbcxaqzlVnWcEtLvka7O0OQJpaf3cFwbiWPEPs/icye2F7CtxnHVGH7bXKU0eyNa6CpfF2GgW6ks66rhXFk7GLTN"
    "d7rZGjV2M+kOm+aZ4jTWxndjvcY1dOnFTWASd4u9YJlg7Y/QufYeTX9Npb23c4gCzYmaytrqziENOHppC9Nww7CVZYorG0/pDLQa"
    "+3OyAOOo2H97x9zEbFjT2RlNA/7EosrKMr/SGcXKHrOoX6FzO6NYFX28qLK80a/cj3UybcGwtbSKheL8WjBVNhLa3ambOW64yVaN"
    "GeE13awcNfY6+t9MfL6KXjoDn54k3WrE53704Rx87k0eV95S6pW5ypmdxKaQsimVsqkGbUoDs3Qmq0Odt+nGIixcrVgXSYPfIjZX"
    "1w+4hnZUxHXQK8u6vRFdCjfu73B7WLcwqgUdWvAXuhysAh9ItiC2bynrFbq1PqTHqIQ6TVxryOOqx7Qwg0/HbPGWYvaZ0cq/mSBz"
    "DA9LyewDSj5WN+231Fg0uSStEGvMBZ2EyjfB4ypgdRhoJZERLFGW8H2p9ygrsgjFuxNi4px6jiU2NuiyMX4IyYVoZ6JJPn4lNDvy"
    "q2qUNbi7MPEQUnFg4zikmppAnxzH+5v4Hhow3pgT36K274xrB5eYKVz/eqKtJoUYlnzHXQQ1bVFzDcFtL+KmxhajrsfG1djD43Mk"
    "7eBiM4lk/zlOoR/7ebj65ykoOs1CajQbpfLwISeg9340sS6ih8qyhZF0qFTySyur3XG1sENxtL60fV7CD5rEe5DJED9uw7YLmxtb"
    "B7bnZpC4YyprfoRG5OXQa1wLnpJG7OtDXs6oIfeGnNnhW68cdzWE1Nj58cJU3T8XNbs5LmJVRsY6rPDJzBjO5NyewRqfzFzCmfTU"
    "jLydjL8Yh4QRiHVkX0RqDLltTocObdoUKsC4RazApizqYEhc+IZdSsdac7ZU+OYqrwyli/mowVe4Yynk+15UNHEV6pVXoumi1EOb"
    "9sg1zZP69NArmKnDT5FYoMaGJl7B3LhvRIWaMRDSfSautXE+7y5eU7YsJw+1sU5olFq8eRsqS3tbG/EK9bbLdG95b6OPsbzS8Ce9"
    "wzffR7R2jRPNzqd3+M6nOZQ/sUTDL1ltziWWeJoeTqZR6O9J/V6MPgxWDN/ry8opU3Xjt/rHszXx+4BUbCddSxuy+RaMZPIxsNUf"
    "U2PyDwzGhI3Z0v7SnoFdvKQ9tudYYZqpU+5Mi9LoZ9IhSWnoFP/oPES+cWkLZaLEC+znyljK9sf1HN6O8Lg4ohbSrnXRdChI/Iea"
    "ngipP9pQDh3Rt6BnUCUNoXf0s9D/3h0n1mwONfjqQrKvXWFDUqg4q9k3M2s3IpscNyLNfZNyXDXUh/Jau/Brg+SFZnw+GW6HxVmO"
    "+FaxQ1ob2lrcvcsrmSKF5rWr0jDyaiLX0D/PTB5q3MFRo0ViTTORUO9zhmYLsk8K2aVmX4UvzafGBsYv+7baTu86Kz0Vqo+uxNx7"
    "ZHyzosHclDPZMpIGmxUtvmdM6vH7ZDMiz00u2k6ezORTvs0KHbnKq7HpW/iGVMlbL6FWWXdqzWbT7XozfiefEt/uyiX+XT+yVXxB"
    "OFV3RdFHlqKEp/Csg7ee8oG5ooTc/+/1W23880ZnOP4Vf6W1I/4Dbz/4jpzNH2pkOKLzv+OtDI3X+w411qeQ2W6Aq+zkFddvWbt3"
    "s1J3RkQF1Fjg1jr8Iiq780W0dpzsjCkxpYOQifpgu4BtiYGCm9i6BQpmZlOwD9vPsN2N4y5s5CcL7//jgNha8k5R1NJdOvjMzZ+3"
    "tNQ6j96/+pfaDWJ76Otyj+HG1TfPn98XcJ70fyS/fvazzzvbLqUfmvN/H3yg4o/sQlrficXQ9zj6DvmTAJtINp/9Pvw/2PEC2Q=="
)
# --- STUB end
# --- STUB RadioFoundry begin (stub/embed.py rfoundry rewrites everything up to the end marker)
STUB_RFOUNDRY_SHA256 = "a014d3b1ad500448f3a26702ffc5025384339648feb61d768440e37aa3c2db7b"
STUB_RFOUNDRY_B64 = (
    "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"
)
# --- STUB RadioFoundry end
# --- STUB DB25D begin (stub/embed_stub.py rewrites everything up to the end marker)
STUB_DB25D_SHA256 = "08a1b669c42ec028131f2011c70b47e1867107e0d3058f3d8148559d54a9b9e4"
STUB_DB25D_B64 = (
    "eNpdWA90U1Wa/17eS95r89qkbURXmOU1KWkKhf4Jfy0e26bQUKrgH7SgDi/t6x/oS2EVtKO4E2inoqBCk8GMumMZ5xTHdY6hCWtm"
    "z7pbJcWOsGsZkU2hYCGp9LVVYNShLW3ffjfgcc7mnO++d+/97r3f/f78vu/F0y1s54zQLUicsWUb5JcbG4y9EsNBF22eYmEwTQcM"
    "UOAB0ILtDhpya2gopFtk8eA7igEsI4zpSJEh3xhs6TcK+Q3rltMSHAXsaxQBZtOuim7RERE84kGLogVWgLghX4gbjOIJy3rDgkop"
    "hX8+g45YPL1SMveZKBVEdtk2tYq9koaD/JXN7k032Ll2XjJyMHofGDnziNHkGZorUPZr2ymFB6E9IotdK5vNIxrT96x5JM10nRXa"
    "/0eONPzAnjbRbjV2WcX1takcg+tTE+uZOFmf2d69PSK7ug6ayNq/JdZ+x3bYdzp0Xo28shngrIkb6QCHu8Wdg3fMxpXt6e+esDm3"
    "RLWCJU4JlMLCligIdFwVDpk8hTteX1Xa20ArKUDZxVBmSKv8DGCRVVFUyAfbVVb00coN1RnVCS/L1WMUlPjMCgOu0Bj7mfhEWq80"
    "rBdff6VI/DCOOr9P+98s0excrxARHlnZTN7v85bENYJGmVYhSOTrM6mxe1VArTam0ajhAyZIWMPhNY95wBIUvJTXEbxlH654vRci"
    "gxtcKCsvM8XVcYPAi2TtLiNZS/YjnPPwjOLEGeQ0SjAr4yqZO41nsXjWPwLR6ZhKeBnc48ezWiOuDUIwtzIzmEnOW1Ea9+QbjzqC"
    "827vooeDJgZ9Bx6cpyE+pB6uYIq911mP/WnHJxIUlgayuEF7o0MMsPaSwLxAXaA+sPpANUpbXqTjym+/mXjK7il8uHSPlMY9kOHq"
    "Ajvhaww8HZAClL06QDyGtV9kOfs3aM9k0x7pqr4so7prjC3NcLU3ODTtPFr2LyYX6tHhZt20ogO9DAVq7PMZCeWk0R6UXTrWbjou"
    "62UiuQZHoLAsSFbQaO8+E4Xc4ZkDppXNfeiJ2UCPrD/uiNBrxvpB+GBII6QoabA88OPo+zi6MM4JxFebD4i/g3wdAwssykjCJ9Bi"
    "+H5VnWS/MN3SRHNaMufyDg5tBnVxNuqNyOc1VXtvsPslw7Y9PcV8ygjA0nojl4In3B9JWdN9oDOuFcru5bndPQthdb2B6xLj7GsD"
    "IPxxCGCUxda4UPk2cd559gP0147DkDnGEptSBQvz1Zh7hkRFkdHVvr/I1bUXIyA9/35vaRyW3h80j1AmoQsKWjZmdQld+4KLvJqR"
    "OVPmTzVrSiKlwmDB0pJW+YEg0UnFDIkdprA86MnXFv4qqCkoD2YUqzGjqikQ0BZqTK/e9oGnzm0q8YgeZ+l+udqz3UF7euW7inlZ"
    "07yyuVVsk14Z+RfQcES/4m5PpNKZIg8OGYRvTns4apu09roMmfsjxc42qQVHXzndwqXIY3ri+55+Wih8XhhYDra1ngspgjCwAtYF"
    "xIF7YEtAiNvBM3QP2vJwPwBk6upD4t4dk/q1ASisCNAYB4xdDKxs1tqnWRJX09MvZNybUext2NQrdoviUcruOkrO+NKUaaoLvObe"
    "4pcCYHchwYLqgNa+1n3FLwdS+9HS9vzAqsCVAFzgBDHwtvy4TLvvlNXYiRm6MCzSBeQ9PgOIEmSO9E7O8HY5pEPMoEy/NhEu7sSl"
    "R8lM34yAlqMLuZ5LG8IiGfl0xiELSlwlXKT/X8hxQY2zZxGb1Njvps2+z9MpZSP8vp8Ranx/RA++dGiVj0efiQ/dCdwIBcWRl+AP"
    "6Mm8chesCtWETAxYKqVH+XnKIzhGJ8bcCW9fAh77sw7I6RYtodpQUZrDV9LngL2iUzy14/Bu6LmygT4Eo5sRVR2jKpTyA5JDkqI2"
    "4YSk5bMGbIIay5pmbnOsQg47/0Qt4ci5zZGDHBnTh0zVISmaLbirWpQcKItaheo4VSwNWAUX4iUHoo/M3AWo7VDtIZTWvq2vkil4"
    "ds4vA6Jl22/Yk/IsRrWbGHXJhyxV0I30OSse6halAYyfQ7di+Koq4b4W5Rv1MN5Mq7yj/h77WuVtVaMMqbYlb7AREw1G9M18pL1I"
    "X5gcbk0+i1hXNk30XDLN9AxuQLydNu5QY/dMf4asj8teuaYK5n+GmUuN5U/TGEsLp2HJQ7Uc5zXtRj/LF2EHZF5loU2NCdO1iGFE"
    "UzRy56gwD6yjbBT9STzgKKLdgQNHeLqI5UqKLHxpkZunTH5TWdG03mOnFEZT46jwtfYnCZWR3VApWSICv83XK7oiC/GQB+r/ltQq"
    "Nvq4+m6xMVQRihm09tkMpcxB+1U7PEszfT2r21z7a4/jqjflR0StT439eRqUVCj3WX2k9/L0jx7Ywwr2K6zLB4WrMfJyn4T5mvo5"
    "XFQ0++hR1dDaUBpyhYKGH9c1TYO91AcLPsP8/FT663JNSFMA9gzUV9FMB4uRJoQaMD9mXmRrQsR+GvvnLKXkoVw1Ds+yj31D5Z9G"
    "9gJfR/cI/PInad87uBJmOlz0iGrYX0uHPg69oM/yaWQ6RCmzEGlZ49FQpas57fvQ07jfc6FfhJpDz4aeCe0MPR/qCtH2DrbYfob9"
    "Sn5d/k+WrOBHPJAbyXUSzJTiDnjQR9CQ8u7H9qn6+V6WK1tRqb+T4Uc4+JYtXTGH16xI5TKVKoCC4qXciEpDTgy1PlhfzFEFjzGO"
    "FVP8s6iJq4YlSRRKs97XKlIFe1kLIk+WN2eIMXJ4UgxRIC9ihao6nrvcMx+ueEf6suGTPisM7PTv/G2tm4/1a4V/FlOXVkmE19Kv"
    "E5IwzUTR75LrH7k++A800LJhiDYqcQCRu7ZUZCz9GuEq9mCRElS+LGGsyjG1fBSYN/Uh1uI1jPCwS9JxMYx6fU6knuHogvnBV9jL"
    "Pdlw+XQmfPxi2Y7e1a1u84v5JVXy8Rej+F6gqdq1dM1lb5n4hEj1g9E5qqqXLoDxbl7TkwOa09mQE6VQYlvJE7IS1cC18og7J0rD"
    "cuxvkliOKbAF6QusoCk4yeahZFnBDSyHGcc5KsBVfMYQ/57Xr2UjJf6dySMGsNU5MXu96xa+tAK5eQo3UAXLModSjZCXNDoD93KX"
    "fg7Z1gsANagdcyQH5OrByHyo7rHCogsgjDYtQn/qrF3EWQi29bNCU/X8MzkwsLEYb2DBftz7tWt43aXDqQVMHWVN4ZZXwdKrQ+lG"
    "WGTA/e/mPt4IVrwhZHmJ1neJJ4JZwXlBEzvYmTM0YwTrR6wVY3YBcoC1EW/Qy3YfvkpmMgdRx7dttuJrr40jdxo8c+seV5AzjRtE"
    "KQ1o+0vxVCPe3sjiibM4XeS1hC4GOy24Or7JjFyDPTaIu87V8twu0RpkCnLZa0vPsV/jqTN5YI0nZLAlZCDaHMMKqdbxOtYoG3Qu"
    "BwzPTMdwfiXBFQujIzmcdos+ZgFVpOEOYj4nsfe/02rs7Sk1dmPqO5bgGOumlqqxc5OA1QTBsvOTXhOjJANZF5W0HCRW/Qeuujh1"
    "qy7Ym6bGolNSNMDTihHU2DOTUnShJVX0KEnARBdZ1NjEJNilgQB/EHNi1JSLGfPczeeNBjftJdVU2eSHRihgECHum1RjjyGvFtHY"
    "dQxssACObQkDIuVDk6XLp/SAVYwYgTVYP0y2NP3Uc0w6/q63cvK4m/Q45ugvlv2WYDTBalq+Nbtwknb/xGudnN9jyRqQ++RuuUU5"
    "pTqW/1mf1JPjfKIpaZRj7uDOpc9ugmXnm35eZ+Iel7OboBD1bNzivyzdzRl3tktzeChIzqcZKEhFKaen3mN/2nt8woO5gxtA62QT"
    "61xkYbcH6whAhKsYpWAZ57A34uwybCl4GFsNPIItDRuwZaAUWy1oscVPKmxZ4LDlgC4EfCZB44AeiYe1A8mo9SOTzc7GgRTYjm0q"
    "NGBrAP2AEdIWJ49oIVdbMcpBMbdm1ADicJWmNg11j7kWv9vQAvUT+ihiRxoZoYNgr8V8zHDr0M7PTDxnZP6O8yHkpGCnMTGS4My5"
    "zemaOGBsxMg3GKtDasx2UxtKNWJOvwmhFHwKN6nQ04wa23qzIk4Zk+8Rh2dpbMaSvj0c13wLy4iNziN9hRRD8mOOXTOqQ2kpzb6o"
    "FvaWrY0ycEB2lu6t5NxpOxm0z3dJszVq7K+Tnog5yxynsW6+G2s2rvZFvbAJzMJuoROsE2zxRjqzuF3TU+ks7my7QIHmRKWzqqLt"
    "ggYcnbSVqb1m2MYyhc66U0kGGuuryRzEUqHn1o6ZymxY1dbWrwP+RK7TWRqQ2/qx6sdMGpDpzLZ+rIw+zXWW1QXk+7GGpq0IXYud"
    "LBTaqsDsrCO8uxPROW74nl0zaoI3ku7MUGO/QR+chc9fo6fegc+Dk3STCZ+voB9n4POlyePyEblGniuffp5YFRJWpRJW1aBVaWAW"
    "38EmocxPJY1GWRguXxvVwVuom+F1ve4LO8vjSdApSUn7okkJvXH/T2+PJS3o10IS2vChpAysBB+cbETdHpHXyXRTTViPyKTGfjUx"
    "VpvNVYxq4Q4+GTPGEdnit6Cd902QMYaHxWT0YdmGFc7um4gjk7m6PKwz57cRrpcneJwFrBCDTQQdwdrPknXn9V55WRrheHtCUL5U"
    "v2SJjQ1J6YghqZML0M5EEltJRG5w2NZUyqtwd93Eo8jFgZ3jkOvmhBp7cxxjWPkBahFzLMp1lPatce3AIguF86MTzZUJjWHZd9xN"
    "tKbNb6gketuHelNjC1DWd8bVmGV8jqgdWGghaPaHcQo9OcDD8MlpyO9jIdGbjafy8DFnRP/tnlgb1YOzdEE0GZyyrcRZ4Ymrea2y"
    "o+mlHVlKADTKB5DKED8eQBpEiiMNI11MYI+5tGEjjZqXwm9wjXhLGnVfE/ZxJvTf9glyZ4d/nXzcXRtWY73jeYnafy5K9vW4gJUZ"
    "6SdhlU9GLuBIxq0RrPPJyBkcSU6MSDtI/9Q4KCYg1pH8UbEu7LG7HElo0/pwDmIXsQKbsKiDIcjwLbuYjjVlbCv3z5VfvZAs2FCC"
    "07hjCdj8L8qauAo18qv9yYLYTpv3SJUNU/rk8KuYrSNb1VgL2uL8xKuYH/cPqVA5CsZkv5lrqpvHewpXlS7JyEZp8iY0chVG3npn"
    "SWdTHYZQZ4tEd5Z11vkZ66u1f9I7/PP8ROrN40Sys8mt/rM6h/wnlkh4ntVmXGaJp+nhpI5Cf5/U70P8YbBq+EFfWkaZK+qu659M"
    "18TvA1K1nXQvrk3nGxHLpGNgrzmGdfYNBjFhQ7r4Wkl77y5e1B7bcyxPZ26T2nT9NPqZ2CHKtW3Ce64O8v1LWykzJVxkv5BHE7Y/"
    "rucwOj4ZF4bUPNq9tj8ZcpR/V5OVsPqjDaXwUX0jegZVVBt+X38n+t+/jhNrNoRr/dVhyd8is2ExXJjW4J+Vths1Oz5uQp57p6S4"
    "aqgJZzftxS8Okhsa8Lkl0gIL0xzx7UKruDq8vfDALp9ojuZZVq/QIfZqomPon59PddTt5KiRfKGygZxQ43eFZxslvxguFhv85X6d"
    "H78dx7/2b7f37Tojbg3X9C/H/PvB+GZZg/kpbapxSAebZS2+66f0+I2yGTWvm8rdQZ6aqa3+zTIdHebV2NRNfEOu8ZsvoVRpt+vN"
    "U+ZbNafzNl4T3x7LJP5dM7Rd+KXxVPUVWR9djCdsDZMcv9UPlvIiEv8/6Lfb+RdMrkj8K/5KU2v8Bl986H0pne+oYzgicwij8t/G"
    "a/wddTUJzewwwLB26or7LbbYt1muPi0AIBIcvbkWv4pKb38VlY2TnTEtJmSQU2k4i3SPgYaXkdYbUTakp9IxDpGeQ3oG+3Ek8pOM"
    "H/6sV2gqej+/33qgZOCZ7x9sbKxydd2/8p+064WW8DdlXsO14XfOnt0fdJ0MfCK9eeYvX7Q1X07umPPXjz5S8UfhHoSE98qgYz/6"
    "DvmjgPSRPO+mU/8Hwb0j5Q=="
)
# --- STUB DB25D end
# --- STUB DB25D_DMR begin (stub/embed_stub.py rewrites everything up to the end marker)
STUB_DB25D_DMR_SHA256 = "bcff18981ddf6e08a4a8002dff6224000353a8438bba094d416f66fb95292dba"
STUB_DB25D_DMR_B64 = (
    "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"
    "vkP+KCBjbJ53Z1D/D0CrRrU="
)
# --- STUB DB25D_DMR end
# --- STUB UNIV begin (stub/embed_stub.py rewrites everything up to the end marker)
STUB_UNIV_SHA256 = "0dcc4615cccb3703891fa799cad053ab580bfebbecfe981b9458074d9e07a806"
STUB_UNIV_B64 = (
    "eNqFOQt4E2W2J5lJZ9pMm7SNgKAybUoBeTRteK0tbtrpkxZwd+WCsrtMkkka7KSgFqniSqRQWRe10ijxutctwhbX1bXSrDd3X7fa"
    "oNxdrhZFN9VUqkm1aVERSh/0Mff8aVF3v/2+m++b+f/zz5nzn/+8z8TTwe9M1UMHL0GvGm7Tbww+Ajv04a2W7xu43+k3WLfJ579H"
    "cWBasKXYoWaBnufeKIMXXqWyqAxqGb/2qi5BD/UAoAJPClA4oeCF+RR0xOf//2+TUFqmBsu3C6tqVeSicarMXOSXgRf/D29S0PUz"
    "Cpbo33gVTJX6Gv1piWbhJJU5wSTq1+nv+g78xA7o/T3y7pnhrctNQeednXeSkdBYTYlPHovpwPqkLk8Im/iGbhPf5tp4S4NkeRXi"
    "KxDjYS/FP1ncbC0/LVJBoycjpgHGaI/qTA19Or34ZsZtusV0NcfZgpkej6Rl94lS7v4H+S0Wcb+EcjPr5IL6ii3DzHwzJ+lZGPw+"
    "6NnMAb3B0zefV5kv7lTFOOAPB2XxZEF95oDaMMRkDqQavmb4w2/LQdcVpsuQYYCAEvlEmW8GHyfp4jR036GRcfjizqBsPakyNBkI"
    "hStxCpcYgBbzLiGhWY0cALxvaHB3ul9OOzhQCYfSjAMqQ1Wapb0qraQd8izt9qdCsjFmAOMAZVjQXBhV8eoYDa6wijcO0P+04gqp"
    "+GsrCSA2U1GFf8rgeooa3AbXsfPzTktzWQp5nBvn0RglPN5+2BjMsJS7VLF0EP1gtvoTYkaAnIWxPylggkW9DOF8IM7554zopWJf"
    "K4T70uZHZdsFFRR61bHPlYqtjqfOiKelT3XMU0pki/IxA72PMf+OMrpPb202Ik97+cwLHjC2N3QDH+lW8S/1KfwTeAntxraWHuA9"
    "PSreHjLxItGtWWiztjFmW1uTAaCkyYYnomKpIDaRExGZedFmrtkO3PPhnZk9L26itl5mPH17oCoEvC2qxjcmFL6toN5OWZvnN/NB"
    "/vaCeifOGxBnKeIUIo4acaC9oL7LoETemgKUmpuSmqkg72ky3I24QvM013yzqpm1CO0CcgjB3k1W5IOTaYstquM5kby3Z+a9gvq9"
    "+B4VTYc9Rr6pMGrBPSYVPq6VzNioQvbKwN2acLf5QOwnptSlg+/bvTxB6ya+fWl5RntR1GPicQcjyoRQFNoJRUKHBmJTluZRtCVA"
    "OXnM9wpvSAvYXnONILahFlF6C9qcbdVtpSg9hS/LT2DLZmYGTmX25P2oaJ+Uym5Ks50EM8Grabu3TWpTIS0wFdQz5h6GNX+BWk8y"
    "7JO+0lam2U9ewL0q0myHXQJ1mEPLfddgJVJ2l7kpPD/kamUlsnXKEdcV8meW/IcNnbIKYUAYTHR7HD/GQpdBK6tylUjxVJOByMPT"
    "txCogds6hSBVcQHt45U+NZ+M+l7Tdm31JVxdFmV5VUwL9U3i82DS0LDEGBtQqK1oIzi7qIwjf+8apiWxVz+btTUvRV96bGA+9PZt"
    "g5fQxh4buBEW8i/1aPjkAYivZCLnWvmwwd48wBySdDv2nbJw5Nmqaj2bjHuvDyZXtDQdiGr44oJk9uFTy6C0eg57UowyyoonwsC/"
    "3AcwwOBdvyz2hZIcBf2HzDXbvGaXT6CteY5CRgT5uztN1Uzs96yhKc3uJXJan2Y9yXgBPZRmiUw+mHR5ib+mxv11Xtxf58X9lUJ/"
    "BbNqScbhzp1Bl/VktpdIw2NKtygRZSrby6OulMjVqSfjsSYW99jP4jIJoL9CHtxc1H5n+8H4fHN7UyqdV9U+zUNV6j/y4P0HHgrj"
    "PBT+Sx4ItQrvMowF+13r2wv0mShxWMmfvEUPyxachFz+5G/blzerB26YyHxLXVEYLOJ7c1cV7pc3tKty00xKZNskiSV0Xlm7Ju/X"
    "7R5TWXu2l5znyDfnOTx1OH6ezvh5Ophvff+afOsrxJadFdYWV4WtxdhSUF/oET3lRYdkm2enQHlOy3MsnKyuL6jfLzZKjw38FtQs"
    "sTnxYU+wqjxZ7u3T8V+c9bCqHVLl1zJkHApayhslzCD8Y2cb2GT5gpbEoIwoZeqULSKJiBskQsHSzLoo41Xkx9NN8Xl7+PAaWFTp"
    "6Unm+fD3YGObGL4FtrfxUTN4+m4ByDvaTVJmQrVfPFh3VVvZBnnr2ijMWLRZxBilMU8yJAZdmdhKZRyW7giKHaJ4Er3xZJPhrGEv"
    "9Vx6UnNls6O52F9YWeIXKgv9V/OKigTMepDr9FN+JfKHCcilvUrktQkl8u4Eg5EcFoHf5n/S8IEh07DRvbw7EX31Lbe29q8+JWKc"
    "+rssWZk8viEgpssiRqFbp0QfxJIgXT4mb0NPzpriTGrD05h4NjguaBNiifCsrOSm45PFU3zsS+Uann5KY7rA/N2wwMANpEPSqsd7"
    "OAhYqTeryh/vSQbq1FebqFNLy1VmsRWjUoA2X7SLAWpep5upraz9sofRK5FXFcqdhL62LphUUVLAs2LjMYwZCzC/C1ETXzTIQw5H"
    "30SZT8h2eb4svqZEgpPavIDIN87H/T+dhNg8mH6mRP5nkluRLmsMRwxqsxh4PXBP6rUnDynrBlVAuS/q1qG3nmFgQfFayA5rY0zy"
    "is+ZEMrob75DvpTuZL6h9q1aS+Ad9xybEnlicq4VVnodc9gTXRlQXMfgvktkWKBEWidnOYVamoMswIy4RLb4duAuP59cKKsNPgO/"
    "f5A5h3Gecj/i/pt7o1uJ3DVJ4buauAQPTvKxubBZVuUR6MSkZQ0ENZp0+VfyVoSrJ2fLKoPXUIB23jZj6w/iqFr5FfM+0nzC7Wzb"
    "7pPiUR61vMTWpjHLGLnFNmeU5lO6Gb7fR7kr3aa2kjboQQjtTA81G4/J2VHaNBt3uFkpWUNznD/BLPpVhqcMx3Bfsj4nziOVS+ar"
    "Jok1XHty4yRnlv39DHnOvPnJv5G1BXiKrxUqjzn1yaaASFZumBRkHqsBgkVgA2L0Ku+gj7yHfD/ifpWCFeLTXZKGA7P4msrQbOAP"
    "QACykNYELADfJZTZM5QSuWd8Eca2O+B4dxK/3fsyWsOb3kovh3E5Gs0BS/AJeCXGABebA5X+7X4DDcYqaTO3ILYJ16j4mjueaVaD"
    "x7xbgMUd4mJ/jd+UXuEt7BLgoFgunqk7+jCc+mwTFY96OjYkCZIwqECnVCVLoWX8m8hjVngZr0QuXaVncErwuSBtcUzjLJ/BWY44"
    "vVe9Bpe/2uve0oA5vTi0FOsPlUUK4+gl+U6MP9GRTO13eLU0mKu7qujc3XP2toncgAqOMFZvh1jt355maZ6udRiQkAqFp1HMz+NZ"
    "NLEXleO4oom1KsrKY2ivWQadG+kFrAHUfGBPakPct5ej/W7oTuFru3XI19PoqWtBt7Le+ve4t85DnbyGa2awHJiukHJJ/Als6FHz"
    "y7H+eu8brPsRiwcl8vJVZ6pQe6D5qtkmSMEsz9KffUvpScRJQZyFCqFGuOYQ8l7NFsHxhY4z0egHOtMkozGNM++hJ6hNZegHlnFi"
    "82vHNad6NymR742/ozfUKZGV47PdH8lgykKdKpHl4xTmhiXjsxyz2GbDQzN+wPMUHMdx34xPyAhbGlgRlkIdGDG7NiqR1HEJaxyi"
    "SYpVIh9OoXdm96D9fWAQm4R8yt3W9CeOwlqoMD+TK8rfxz1tKM6f0nrMqtikyi6s8+7HKFkVfBiqJGOQ53Z4T4vW4DKsXTZUf5m4"
    "X6zxstUdYo1/nT+q05iNtCqWBZ7Vn5Zle63oeXQ3kcGNUD4I7PVsmTcDvU2DEXnvuMub7a2pBOO3a9snS9YwMx74F4ZffZ7xrDpV"
    "+rz1l463cN8M77Py7SLBe2acqiV+WIYUCHzHOPHDPuYT7w0/2SqHrErEP2HzMoOKrsNl83/i9+muYRaP27zlWI88LiWx26kjst2v"
    "zo3IRPa/mTjACH4a9a02v86oYjngyTUWela/7u0ru2PbfikzaOEekZlayrvmJ0rEOdFiVQ8ouoMOyv+636XN8qplyq+KzcKKjdG/"
    "6q+y7k0f8t+L+eYB//3+ev9u/33+Xf49/pN+ynyYseSeY87LR+Qg7pMC3IAHlgaXlv/Am+fd412KnlGc/32tgeYGWBhmivKv59T5"
    "WtYYqwKLSYel3QPeCcnMqsxVtJA/wO3GmuQrnTFRhfve5t0vqnKfYYa8u7x0Dqy63iuinoYcyaw6uAii3XP4/rM58PzZZTCxu273"
    "Q9UObpb3DTHF1CEd774eNTWb/6KP0vdHAbaxF00/pWH1e95jWMtBDiw63jOXd54ro/nY68r6QaA7dIcwY7zA1Hk5fF/DXufVLuGw"
    "k6XMe/yXGXUwB9RdRnilWwVn6pJPLSuv2rEjpIadwpD8SjcFyW+Rld2pQw/eVxntTufPiBNixy9KBxUFfjubG73zja4csD4ysdsl"
    "TMifd6tB92ZO+Zkd9kfqER6WEljafL8/5Feb/8rYtuzy/5GB7FLMiMBf72/U+hla0K0KVb+DGpsjq97ngZwwie2MpujpbQmDU7CQ"
    "7dsCCztaZnlPb83qnoXJ9ROUz3HrXGkhnoNGOYW3BsVMMXKOh+u8YXHUe5OoG0wBtlx17CbW+dPd/utRwh3iLtRqAQOrIae3ZWo5"
    "8O+iTyVV3/51XRYFr96/+jkeq5tFPeSDAItSPMsk3PFyX5p+jpiMPCSwji1gxB4PuhmSr8SWl/um9MBfQonGtZJ/HPWRxTYEc8qx"
    "goaj7+dA8kAKDEnJbKQvRc+jZnVIZxa7LOjBHb5ASsNeAeVehk867gjbh6tT2Q5xt582r2Z0Axcx6ZE6LTkM8BXuRGr0XuaLEN5b"
    "yRyy+xmP2SEckSG3PsEqaBIiyH2BSKIIh42M2EQvUeVPV4kZBlVuvMefVCK541irTIBv+vmQlnRg72HvzrhVK5XI26OkCyRx8Z3R"
    "ZgONPit66SXn0F6EuNd1IIXDExfiufC5NCVyCOu0qZFgKMgJ7gSsBqRQnpFkieuADpmNSuTLUTBL4SCnRP48KoVWGlMkCFIaKdzF"
    "HQ+vMjYbpFAXR2FnmR0bV6TQKuMGqxRabTwnXdbRiE34CSIu2S9kWIaV5dSYEglfBYyr/zNStGZCC1hxiUGoUCKvj1Dub6E/jAjf"
    "gdpHGr4DvTSC0egb6Ncjx4PGrJDcK3fIDbFzirDmrHZDwQslW9w05sok/XLuYbNdqHKYWchNwX2VideZa28XB+wo1f0jnlhAsfs6"
    "rOFdxb7EXCqWDsVOPZuEmluMmlpHtJXpdPRp+fs+daRykJtkCjPw/CVGZX5bD6sfRSt5Vt5W+1Htl2hZI0xhwSyuvMDSP6JWInde"
    "tf84Jb+OLdXbuhpYDnsukkNIznAuw94B54K5BvdZjXcV/Ajvargd7xRsMv9SXROmoQghDbB4TwA6rybMgs1bidtvqawMJ8JteE+C"
    "crxroSZMMt+9o/XlNeFk2In3FHDhXYdaNYE2jNVXOBVyKSm0AlKpmnAaYreO7aLM1AYxHeudlrEVFBl/OTP6ZkbvWD21itpEVZHv"
    "Zs37pERugzgb1w+OJQ4sAc2KrzWU8RJTulbDJWJtpF0R09SENOASKkM0HJLLi1yVp8X19yUOsvRF7bx0JVI3xp8yZglRildj/AZz"
    "lfNjrWUrGC37LK2QPcaId1KZYvOiSrE1o9VUWV+Z2WpvpbLLnUO6vzK0ucrxv9pEpPKDMWpZS3CaTmZsNjgasxtNhS4hKGc1WoJL"
    "IShTmQsb1xSWO4KyjD0ylf2VjvD3AuqoCiNBlSOrkX8esq/qrjC3rz2mNaA3LByj3Ok4GscEdxqO88ca3Kk4zhvrdOtxnD3WGa+O"
    "Z8tn9xApQ1zKqriU1ShhChIHaNjNJCKXD2gHQwz0l9WEEiAsu4T+jWesPbuqo4nwgSRra0KJcQmx/yShbVptN2obK707tfpUJfLx"
    "aE03jfXvDlnA7gRQYz8f6XfMY0sKkjluBVknFe6TIyUFy5PJ6bgVN2u4uTc3klXfCGDlxq2I2292H1NS8Ln2hHyLnjxrG+Fjnyi9"
    "qLVs7Szsfl4cXYI6q0GNLSoMIreLKqrEEqyIZo04SW858/12Lz/9rauBn/5W+sjM+At++nvpE/z099NmftrGd+JVh1c9Xg/iVb52"
    "HWtQExtVIr8YRg+P9U8dUUsYfYyxyBRZIzGGDpuNxhgNdHil8UbE/vFo/fq4rNfTuQ1uOrzaSGSuMbnWE6n/FqWONT5GxYPDeOYr"
    "c0Q6nGckZ2waVs3Erm3D/xi70Oev7KIojGDQ/8dJMP0XU0+R77lB7quEqrX/kTQXrTtjlO9TcqjaxbGnp2pC2ri2kr7R1mP3JcUO"
    "Ta0LGsv7RQr1JgX2JxGrJ98r7IGHktLQQmF0EOVZjTWZ4KZibjIzuQIesyQsx35oe2A75nPXKaH8rsBd6bDaEVjek4BN5jqf03da"
    "XOQTfHEdjpasodxGtsK3IA6fG57WqeBbFIe9w4t9Guykh0Y6tqPdolyPjTl9hflJnMNnjyqocwdW5s7A+zpuxcdOI+fJKynKScvB"
    "N/88opbry8XWneUfO62trnJba6cktVb7wHjISbVWB7DTKGD7FB2d/TtdtaxHW7BdJb5rYyAtinSHtcu7af4yI/hI/33rMDd3umP7"
    "yTAfqwduLjvTn21CeCeBsT8j8HqEXQiLdQQqRciKMUTyhUQt2q8jUINSKSmg0LpvoVlc+VzGXK4vShXQpz15hUX3osVXBx5HWU3T"
    "uhXrxozCBJTBPSNwlxI5OoK6G6v2KUZhEPRR7afO5fFT5+rJqYu+ObW19VPntVNTrQ4fnf2hFNSS0xC++q+UFKTQxIZJvCZ2fA+x"
    "Z4zZpN6g5KqkhxluxbvMLHU3jkeZjWvF/n2Tz6iPR09gMIeZr1iQq0SuG4JGAmHN4Rd/T7MbkfrCocLvU9gTUAtUqwe0BygHVYm1"
    "Gh39C1jalUh0WOOno2+gVZ8fVuHsTZx9OJzgh/6jk1iFOsT+9ZODIRUwWIF5KbG/dNJWpjJuwPXCyWLsTLOiO7BXqHR3ONK4Gqw3"
    "7sKqeLtfiSQNMbHrQXys1Hv6QU7U+vuRYv2krbER60OXcFEWX5QaxaOORutREi1VmaqM81g1DzK34dkMkzWhFKDyxX7dpJC/Crua"
    "81cE92PpKWjnh5Df5HTifzUYz6r98diG9yTcmXhODd45kPGeDG6864D2H/OTrtLp35MGeZCrMQno60LcM3OwQjg2hDn/ihJ5a3hJ"
    "wuY0W9cB9m/MgVPGRetw/3cmSKT+4TDxzgb34thbE9/6ndj/xoQW4yU7SIHY/6cJbn4C4hYM82bxxKLSnRsSTn26yXpiv+gIUAMB"
    "beErdtkWIB3n8h7gz8uCj8Zq4Mgo6Q8o94la0iP8Jm6NnqR1azezgs8u02hnp4coM6F0ulQ84RMdPuuJwle2IX4O+Rp0gGB8NMTH"
    "HoJmN4m86wZpuJ8ruRUWXNRxq67RCAyV3Cr23zzpyQNTSRGfCovQh68Q2/xXWWWem+SVtQm79cKpTLhX1sq/62H5xzGKlCLHw1d+"
    "183yRdWlvse7Gf4mdl2fgruCPqY9MVMf/2mmdz3+nZ6V2PT++dN23bJ+2rbVKKfSUxloq/YT+grJvKhCdSLzBO17HGVkC1gCREZ2"
    "3Jvhp/1PNUq5yW5K5DPkAVe7E/jtDLdqP1Ny66Na4nWr1OS096M8GpR9zDPxWF+MNeNp+UydMRYbr0Lb+mycjv430nChRfGx8wj9"
    "ESHrlU43dxMd7cT51itOb8eDLa/Nl0m9NvfyZlmDldxcjHYtlyj3kVqsWS5RtSpce+6SByPCweB+sPu6JNi1mNsa/+5Gj4hPU/lZ"
    "7BbK1pUJB+uSHDexYBRfM7o31yYNqHCP3MukwyW43GVPTAOAEW/ZZSUyPpwYO6uo4lUa9D86fnMsrEzT/HD4R/Ex6TKhcqT2Yya7"
    "G/jE2EdKms3u68U6qQJ1T3AFpxLpHH6b2Vx7hiEndo8noL9cHOqNYoZxHxywwsKYfbyyOwmSYtvGv2vPW8aJB6nyJZz/cJyNS+bc"
    "EMnTzoDkswXsvgaZCYgBc5rTx0bPcw+jfPKGyUyJ9I5JUUXnCPzK3RhV8TvNXQ/2ikJojbH0FhYjExXSJyuR+hHof2ACsp2I4d7m"
    "cxr7dvKFaeU2kVUNmPgqF9kDLTwwL9XuEwMW0ekr8y3EM8NwtXuaoitg7y7ESr9vaLOsRg38caymLwGmNfT7Me2p3k2bSb0xtrSO"
    "jC+NuXybZSrEJZPaE2eI9fzY3dvsuK899YztvKzF6nSz7MJzPI24YCzLx4wAV7Q7zdzPztfy2F8UGi9IaZzPSbOEEzfGi8XDDp/P"
    "aY+f9lEd9KdObHO/ykihMuNm2X6Wj+tyx1jNd77JPD5EqH5I/gNdP+0bD83/NsY3LcWImE6ByUDB03hdwKvgOgo+w2t0FgXLr6dg"
    "y434DMfbEf4SLywaoAmv22+Y/n9b0v/njaf52vyXTN3ZTYXh+4Z+UFOzxXpyfcHdmtv4hsAXxc26i/3HPvjgULv1b21vSM+ee/e9"
    "xvpPk1puuPTnP+s6Hvr84TkJ1/7PNgDQBjJT8EdgVfxvdYhXZf8HjO5ekA=="
)
# --- STUB UNIV end

BLOCK = 256
CHUNK = 1024                        # bytes per read request
SECTOR = 4096                       # the unit the stub checksums and the host fetches
WINDOW = 16                         # sectors per checksum request
PACK = 16                           # sectors per read request; the stub streams one frame per sector
BLANK_CRC = zlib.crc32(b"\xff" * SECTOR)
LOAD_ADDR = 0x10000                 # where the ROM puts the stub and where it starts it
SSI_PROG = 0x04000000               # the SSI that talks to the program flash (chip select is the SSI's own, SER)
SSI_DATA = 0x140A0000               # SPI0, the data flash
GPIOA = 0x14020000
IO_DIPLEX1 = 0x11000038
SYS_SOFT_RSTN = 0x11000000
QUAD_ENABLE = 0x1100005C
LCSFC_BAUDR = 0x11000030            # XIP flash SCLK divider; a soft reset keeps it
WDT_LOCK = 0x14010000               # watchdog: unlock key, then EN = 0, then lock (hardware-dm32.md 3.5)
WDT_EN = 0x14010010
WDT_KEY = 0x5ADA7200
CRASH_SOFT_MARK = 0x18007EF4        # RadioFoundry's restart-cause words (crash-log.md 1.3): HRC_CRASH_BOOT + 4, crash_boot_t.soft
CRASH_BOOT_SOFT = 0x54464F53        # "SOFT": the reset was asked for, so RadioFoundry's next start doesn't take it for the watchdog
TIMER2_VALUE = 0x14000018           # timer 2 current value (counts down; the stub runs it free)
# The universal stub's own LED pins until CONFIG: PTB1 = red, PTB0 = green on the DM-1801 Pro and the DM-32UV (both
# checked on the radio). A board profile names its own (pins.h): on another radio these pins may be anything
LED_RED, LED_GREEN = 33, 32
OK, BADSUM, BADOP, SPITIMEOUT, TOOLONG, NOWEL = 0x05, 0x0A, 0x0B, 0x0C, 0x0E, 0x0F
# BADOP is the stub's answer to any request it can't parse: an unknown op, a wrong length or an argument out of range
# (a reply larger than its frame buffer, for one)
STATUS_TEXT = {BADSUM: "checksum wrong", BADOP: "unknown op, or a length or argument out of range",
               SPITIMEOUT: "SPI timeout", TOOLONG: "request too long", NOWEL: "flash not write-enabled"}
# A NAND sector read or checksum (NAND_FLAG): a page of it has more bit errors than the chip's ECC corrects. It reads the
# same every time, so it is never asked for again: nand_raw takes the pages as the chip holds them instead
ECC = 0x0D
NAND_PAGE = 2048
WRITE_VERSION = 7                   # the stub has op 0E (WRITE): a sector erased, programmed and read back in one request,
                                    # and goes back to its home rate by itself when a raised rate's link goes quiet
# Raised rates (protocol 7): the UART has whole divisors only, so the stub offers clock / (16 * d). Auto tries those in
# this span, a binary search for the fastest that carries full frames both ways, and remembers the result per port and
# radio. LINK_WINDOW: the provisional window, and how long a raised link may stay quiet before the stub goes home
FAST_MIN, FAST_MAX, LINK_WINDOW = 200000, 1100000, 2.5
FAST_FALLBACK = 30                  # link score at which a raised rate is given up: +10 per damaged frame, -1 per clean one
PROOF_ROUNDS = 4                    # set_baud's full frames each way before a rate is kept
BAUD_CACHE = os.path.join(os.path.expanduser("~"), ".cache", "rfoundry", "stub-baud.json")
# memory: (SSI base, SER, GPIO chip-select pin or None, size, name). The data flash's chip select is the GPIO PTA18
# (hardware-dm32.md 10; dm1801pro-hardware.md 6.1); the SSI's own select is not wired to the flash on its own.
MEM = {"progmem": (SSI_PROG, True, None, 0x100000, "program flash"),
       "q128": (SSI_DATA, True, 18, 0x1000000, "data flash"),
       # the DB25-D's SPI NAND on the same bus and chip select (hardware-db25d.md 6.5): 2 KB pages without the spare
       # bytes, read by the universal stub's NAND path (flags bit 2), two pages per 4 KB sector; never written here
       "nand": (SSI_DATA, True, 18, 0x10000000, "NAND")}
NAND_FLAG = 4


# Writes are only allowed here (chosen from the dumps: blank in every dump, away from RadioFoundry). The data flash has
# no fixed region: each board's map differs, so its profile names one ([flash.stub] write_test, start and end from the
# registry, checked by tools/boards.py against the map) and a radio without one gets no data flash writes
WRITE_OK = {"progmem": [(0xF0000, 0xF4000)]}
PAGE = 256
# The application area of the program flash: an RadioFoundry image is linked for 0x0300C000, which is flash offset 0xC000. The
# bootloader below it (0..0xC000) is never written, so the radio can always be put in update mode by hand.
APP_START, APP_END = 0xC000, 0x100000
XIP_LO, XIP_HI = 0x03000000, 0x04000000     # the program flash as the CPU runs it: a jump there starts the firmware
LINK_READ_AT = 0x1000                # check_link reads the bootloader area from here up to APP_START
ROM_FLAG = b"thd\x0c"                    # the boot ROM's flag at flash 0, followed by the entry address (hardware-rt10.md 2)
# The first word of RadioFoundry's BL2 (boot/README.md), at APP_START on a radio that has one (the DB25-D, the GD-88). Its
# application is linked for 0x0300D000, so the image written at APP_START is the install image, which starts with it
STAGE_MAGIC = bytes.fromhex("2c1101c0")


class DumpError(Exception):
    pass


class FrameError(DumpError):
    """A damaged, short or missing frame, or a sector that failed its CRC: worth asking again."""


class LineNoise(DumpError):
    """The line never goes quiet: data keeps coming that nothing asked for (a faulty cable or adapter, a plug half in,
    or a device that talks by itself). No request can be told from it, so nothing is tried over it."""


class DeafRadio(DumpError):
    """The boot ROM's greeting arrived, the answers were already on their way (--slow-cable), and the ROM still started
    the firmware: nothing the cable sends reaches the radio. Slower sending can't help; another cable can."""


class NoAnswer(DumpError):
    """RadioFoundry's debug link did not answer a request at all (no radio running it on the port). A caller that
    retries with --attach (a stub an earlier run left running) tells it from other errors by this class's name."""


class StatusError(DumpError):
    """The stub answered a request with a status other than OK."""

    def __init__(self, msg, status):
        DumpError.__init__(self, msg)
        self.status = status


class EccError(StatusError):
    """The NAND's ECC failed on the sector being read (status ECC): not worth asking again."""


class Refusal(DumpError):
    """A request the tool or the stub turns down for what it is (wrong image, wrong radio, a protected or codec
    sector), before anything is written: the same again gives the same answer, so keep_installing never retries it
    and passes it on as it is."""


class LinkError(DumpError):
    """The link check before an install's first write failed (check_link) on a radio whose firmware is complete:
    nothing was erased or written."""


class NoReply(DumpError):
    """A request's whole retry budget passed with no clean reply: the link, not the radio's answer."""


class LinkLost(DumpError):
    """The link check failed on a radio whose flash may be incomplete: a link fault, never "nothing was erased"."""


class UncommittedError(DumpError):
    """An install stopped after its first write and its tries ran out: the radio has no complete firmware until an
    install finishes. The stub still runs from RAM, so the same command finishes it (keep_installing). A caller that
    reports this state tells it from other errors by this class's name. cause: what stopped it, without advice."""

    def __init__(self, message, cause=None):
        super().__init__(message)
        self.cause = cause if cause is not None else message


# The link check before an install's first erase (check_link): full-size frames both ways over the real link, every one
# checked, so a cable or USB path that damages long transfers stops the install while the radio still has its firmware.
# A run lasts LINK_CHECK_ROUNDS rounds or until LINK_CHECK_BYTES have moved, whichever is more, but never past
# LINK_CHECK_S once its first round is done (on a 115200 baud cable the time ends it). A damaged frame or a CRC that
# doesn't match fails it at once; LINK_CHECK_LOST replies may go missing
LINK_CHECK_BYTES, LINK_CHECK_S, LINK_CHECK_ROUNDS, LINK_CHECK_LOST = 256 * 1024, 5.0, 2, 1
RECONNECT_S = 20                    # how long reconnect waits for a port that went away to come back
INSTALL_TRIES = 3                   # runs of the install in one command when it stops after its first write
CABLE_ADVICE = ("Plug the radio straight into the computer, with no USB extension cable or hub, and use a short, good "
                "cable (for a programming cable, one with an FTDI chip)")


NO_RESET_TEXT = ("the radio has no complete firmware: an install stopped part way (%s). A restart now leaves the radio "
                 "without firmware, so nothing was sent. Run the same --write-app command again: the install carries on "
                 "through this loader")


def no_firmware_note(cause, tried=INSTALL_TRIES, again="run the same command again", lost=False):
    """What to do once an install stopped after its first write and its tries ran out (UncommittedError). Never a power
    cycle: the radio has no firmware to start, and the loader holding its power is the way to finish"""
    return ("the install did not finish (%s%s), and %d %s did not get it done. The radio may have no complete firmware "
            "right now. Do not switch the radio off: keep the radio on and connected, because the loader still runs "
            "from its RAM and holds its power. %s, and %s: the install carries on where it stopped"
            % (cause, "; then the loader did not answer again" if lost else "", tried, "try" if tried == 1 else "tries",
               CABLE_ADVICE, again))


def stopped_note(again="run the same command again"):
    """An install stopped by hand (Ctrl-C) after its first erase"""
    return ("the install was stopped part way. The radio may have no complete firmware right now. Do not switch the "
            "radio off: keep the radio on and connected, because the loader still runs from its RAM and holds its "
            "power. %s: the install carries on where it stopped" % (again[:1].upper() + again[1:]))


def install_app(radio, image, replace_stage=False, progress=None, err=None, log=print, again="run the same command again"):
    """--write-app and rfoundry flash: the one write path through keep_installing. Stopped by hand (Ctrl-C) past the
    first erase, the no-firmware note is said before the stop goes on, as the STM32F4 tool does (main prints only
    "stopped"). again: the rerun the notes name"""
    try:
        return keep_installing(radio, lambda: radio.write_image(image, replace_stage=replace_stage, progress=progress),
                               log=log, again=again)
    except KeyboardInterrupt:
        if radio.may_be_incomplete():
            print("\n" + stopped_note(again), file=err or sys.stderr)
        raise
    except Refusal as e:
        if not radio.may_be_incomplete():
            raise
        # the refusal alone would leave out that the radio has no complete firmware and must stay on (as f4stub.run)
        raise Refusal("%s. %s" % (str(e).rstrip("."), refused_note(again))) from e


def refused_note(again="run the same command again"):
    """A refusal on a radio whose install stopped part way: nothing more was written, and nothing restarts the radio"""
    return ("The radio has no complete firmware: an install stopped part way. Do not switch the radio off: keep the radio "
            "on and connected, because the loader still runs from its RAM and holds its power. Fix what was refused, "
            "then %s: the install carries on where it stopped" % again)


def keep_installing(radio, write, log=print, tries=INSTALL_TRIES, again="run the same command again"):
    """Run an install through the one write path (write(): only the sectors that differ are written, each checked) and,
    when the link drops after a run of this install erased or wrote (radio.run_wrote), get the link back and run it again: the stub
    still runs from RAM and holds the radio's power, and the next run writes only the sectors still differing. Each run
    and each reconnect that fails uses one of `tries`. A Refusal, or any failure on a radio whose firmware is complete
    (radio.may_be_incomplete() false), passes on as it is. Only a link fault (is_transport) after this install's first erase is
    tried again; other failures on a radio that may have no complete firmware end at once in an UncommittedError that says so and how to finish, with what stopped the install as its cause (never a
    reconnect's advice)."""
    tried = 0
    radio.run_wrote = False         # any run since the first erase: a rerun's read-only phase may fail and be tried again
    while True:
        tried += 1
        try:
            return write()
        except (DumpError, OSError) as e:
            if isinstance(e, Refusal) or not radio.may_be_incomplete():
                raise
            # a write path that wraps its stop (the STM32F4 tool) keeps what stopped it as the cause
            root = e.__cause__ if isinstance(e, UncommittedError) and e.__cause__ is not None else e
            if not (radio.run_wrote and is_transport(root)):
                if isinstance(e, UncommittedError):
                    raise
                raise UncommittedError(no_firmware_note(e, tried, again), e) from e
            last = e
        cause = getattr(last, "cause", None) or last
        lost = False
        while tried < tries:
            log("the install stopped (%s); the loader still runs, so the install carries on (try %d of %d)"
                % (cause, tried + 1, tries))
            try:
                radio.reconnect()
                break
            except (DumpError, OSError):
                tried += 1
                lost = True
        else:
            raise UncommittedError(no_firmware_note(cause, tried, again, lost), cause) from last


VERIFIED_NO_RESTART = ("installation complete and verified, but the radio did not restart (%s). Turn the radio off and on to "
                       "start the new firmware")


def restart_after_install(radio, log=print):
    """The restart after a verified install (leave_loader). A failure before the reset went out leaves the install
    done: the radio is told to be restarted by hand, as the web flasher does (flash.stub.verified_no_restart). A
    failure after the reset went out is the link going with the reset. Returns True when the reset went out"""
    try:
        radio.restart_firmware()
        return True
    except (DumpError, OSError) as e:
        if getattr(radio, "reset_sent", False):
            return True
        log(VERIFIED_NO_RESTART % e)
        return False


def is_transport(e):
    """A failure of the link itself (a port gone, a frame lost or damaged, no answer), which a reconnect can mend"""
    return isinstance(e, (OSError, FrameError, LineNoise, DeafRadio, NoAnswer, NoReply, LinkLost))


def stub_image():
    blob = zlib.decompress(base64.b64decode("".join(STUB_B64)))
    if hashlib.sha256(blob).hexdigest() != STUB_SHA256:
        raise DumpError("the embedded stub fails its own checksum")
    return blob


def _unpack(b64, sha, what):
    blob = zlib.decompress(base64.b64decode("".join(b64)))
    if hashlib.sha256(blob).hexdigest() != sha:
        raise DumpError("the embedded %s stub fails its own checksum" % what)
    return blob


def stub_rfoundry_image():
    """The stub linked for a running RadioFoundry on the DM-32UV / DM-1801 Pro (RAM at 0x17000, 84 MHz clock), for --rfoundry-enter."""
    return _unpack(STUB_RFOUNDRY_B64, STUB_RFOUNDRY_SHA256, "RadioFoundry")


def rfoundry_stubs():
    """The stubs embedded for --rfoundry-enter, by the load address the running firmware reports in STUB INFO (the
    monitor is position dependent, so the image has to be linked for exactly the span RadioFoundry offers): {base: (name, image)}.
    0x17000 DM-32UV / DM-1801 Pro; 0x30000 and 0x1D000 (with CONFIG_DMR=y) DB25-D. All are spans of older builds."""
    out = {0x17000: ("DM-32UV / DM-1801 Pro", stub_rfoundry_image())}
    for base, name, b64, sha in ((0x30000, "DB25-D", "STUB_DB25D_B64", "STUB_DB25D_SHA256"),
                                 (0x1D000, "DB25-D with DMR", "STUB_DB25D_DMR_B64", "STUB_DB25D_DMR_SHA256")):
        if b64 in globals():
            out[base] = (name, _unpack(globals()[b64], globals()[sha], name))
    return out


def stub_link(image):
    """(stack top, bss start, bss end) a stub image was linked with, read from the literal pool after its entry code
    (hrc7000/start.S: psrclr ie first, the three addresses at 0x28..0x30), or None if this is not such an image."""
    if len(image) < 0x34 or image[:4] != b"\x80\xc0\x20\x70":
        return None
    return tuple(int.from_bytes(image[o:o + 4], "little") for o in (0x28, 0x2C, 0x30))


def check_stub_fits(image, load, size):
    """Refuse a stub that was not linked for the span RadioFoundry offers: jumping into one built for another base runs wild
    (the radio then needs a power cycle). The image's bss and stack have to lie inside [load, load + size)."""
    link = stub_link(image)
    if link is None:
        raise DumpError("this does not look like a stub image (no HR_C7000 monitor entry code at its start)")
    top, bss0, bss1 = link
    # the raw image is the stub's text and data and ends where its bss starts, which pins the base it was linked for
    if not (load <= bss0 <= bss1 <= top <= load + size and bss0 - load - len(image) in range(4)):
        raise DumpError("this stub image is linked for a different RAM span (its data and stack are at 0x%X-0x%X) than the "
                        "0x%X-0x%X RadioFoundry offers. Use the image built for that base (see stub/README.md)"
                        % (bss0, top, load, load + size))


SRAM = (0x10000, 0x58000)               # the HR_C7000's main SRAM, 288 KB (hardware-dm32.md 2; the same on the DB25-D)


def stub_univ_image():
    """The universal stub: one image for every HR_C7000 radio and every way in (boot ROM, the DB25-D's BL2, a
    running RadioFoundry, a stock DB25-D through its console). It copies itself to its run address and asks the host for the
    board's values (CONFIG) after HELLO. stub/README.md has the RAM table."""
    return _unpack(STUB_UNIV_B64, STUB_UNIV_SHA256, "universal")


def univ_layout(image):
    """(run address, end of its RAM) of a universal stub image, read from its parameter block ('UCFG' at offset 0x80,
    layout 2 or later), or None for a position-dependent stub. The stub uses exactly [run, end): image, .bss, stack."""
    if len(image) < 0xC0 or image[0x80:0x84] != b"UCFG":
        return None
    ver, size = int.from_bytes(image[0x84:0x86], "little"), int.from_bytes(image[0x86:0x88], "little")
    if ver < 2 or size < 0x40:
        return None
    return int.from_bytes(image[0xB8:0xBC], "little"), int.from_bytes(image[0xBC:0xC0], "little")


UCFG_LED = 0xA8                         # the parameter block's led_red and led_green (u32 little endian each)
UCFG_UART, UCFG_LATCH, UCFG_KEY = 0x8C, 0x9C, 0xA0   # its UART before CONFIG, power latch and key (u32 each)


def univ_for_board(image, prof):
    """The universal stub with the board's LED pins in its parameter block (the host may patch it before the image is
    sent): the stub drives its LED pins from its first instruction, before CONFIG, so on a radio whose LEDs are elsewhere
    the built-in ones (PTB1, PTB0) would be driven although they do something else there. A SoC of a radio with two
    (pair) also gets the UART it listens on, its power latch and key, for the part of the run before CONFIG. No profile:
    the generic one, no LEDs, since the radio is not known. A position-dependent stub: the image as it is."""
    if univ_layout(image) is None:
        return image
    prof = prof or GENERIC
    words = [(UCFG_LED, prof["led"]["red"]), (UCFG_LED + 4, prof["led"]["green"])]
    if prof.get("pair"):
        words += [(UCFG_UART, prof.get("uart", 0)), (UCFG_LATCH, prof["latch"]), (UCFG_KEY, prof["key"])]
    b = bytearray(image)
    for off, v in words:
        b[off:off + 4] = v.to_bytes(4, "little")
    return bytes(b)


def second_soc(board):
    """The board id of a radio's second SoC (its part_of names board), or None"""
    return next((k for k, b in C7_BOARDS.items() if board and b.get("part_of") == board), None)


def check_univ_load(image, load, window=None):
    """Refuse a load of the universal stub that could go wrong, before anything is sent: its run area [run, end) must be
    inside SRAM; the image must land 4-byte aligned inside SRAM (and inside `window` = (base, size) when the firmware
    offers one); and unless it is loaded at its run address, the loaded copy must not overlap the copy the entry code
    makes (the stub would stop at its entry rather than copy over itself)."""
    lay = univ_layout(image)
    if lay is None:
        raise DumpError("this is not a universal stub image (no parameter block at offset 0x80)")
    run, end = lay
    n = len(image)
    if not (SRAM[0] <= run and run + n <= end <= SRAM[1]):
        raise DumpError("the stub's RAM 0x%X-0x%X is not inside SRAM 0x%X-0x%X" % (run, end, SRAM[0], SRAM[1]))
    if load % 4 or not (SRAM[0] <= load and load + n <= SRAM[1]):
        raise DumpError("load address 0x%X: the %d-byte stub must land 4-byte aligned inside SRAM" % (load, n))
    if window and not (window[0] <= load and load + n <= window[0] + window[1]):
        raise DumpError("the %d-byte stub does not fit the 0x%X-0x%X the firmware offers" % (n, window[0], window[0] + window[1]))
    if load != run and load < run + n and run < load + n:
        raise DumpError("load address 0x%X overlaps the stub's run address 0x%X: load it at 0x%X or at least %d bytes away"
                        % (load, run, run, n))
    return run, end


# Board profiles for the universal stub (CONFIG, op 0x0D), from each board's [flash.stub] (boards/<id>/board.toml):
# board id echoed by HELLO, power latch / power key pins (255 = none), whether the data memory is the SPI NAND, the
# program flash size, the status LED pins; where the board gives them, the UART the stub answers on before CONFIG and,
# for a second SoC (part_of), how the main SoC's stub reaches it (bridge: PASS's UART and pin mux); pair: a SoC of a
# radio with two, whose UART, latch and key go into the image too. VERSION's board= names them on the RadioFoundry
# route; --board at power-on. Unknown radio: GENERIC (no pins, nothing echoed but 0).
_PAIRED = {getattr(b, "part_of", None) for b in rfoundryboards.BOARDS.values()} - {None}
C7_BOARDS = {b.id: dict({"id": b.stub["id"], "name": b.model, "names": tuple(b.debuglink_names), "latch": b.stub["latch"],
                         "key": b.stub["key"], "nand": b.stub["nand"], "progmem": b.stub["progmem"],
                         "rom_entry": b.stub.get("rom_entry"), "led": b.stub.get("led") or {"red": LED_RED, "green": LED_GREEN},
                         "protect": b.protect, "write_test": b.stub.get("write_test"), "part_of": getattr(b, "part_of", None),
                         "bl2": b.bl2,
                         "pair": getattr(b, "part_of", None) is not None or b.id in _PAIRED},
                        **{k: v for k, v in b.stub.items() if k in ("uart", "bridge")})
             for b in rfoundryboards.BOARDS.values() if b.stub and b.stub["tool"] == "stubtool"}
GENERIC = {"id": 0, "name": "HR_C7000 radio", "names": (), "latch": 255, "key": 255, "nand": False, "progmem": 0x100000,
           "rom_entry": None, "bl2": None, "led": {"red": 255, "green": 255}, "protect": [], "write_test": None}   # an unknown radio: no pin driven as an LED
# The tool installs at one application start, which every board must use: a radio whose bootloader ends elsewhere has to
# give this tool and the web flasher a per-board start first, or an install would overwrite the end of that bootloader
for _b in rfoundryboards.BOARDS.values():
    if _b.stub and _b.stub["tool"] == "stubtool" and _b.app_base - _b.rom_base != APP_START:
        raise ImportError("stubtool: the %s's image starts at flash offset 0x%X, the tools know 0x%X only"
                          % (_b.id, _b.app_base - _b.rom_base, APP_START))
# This tool's memory names as board.toml [[flash.protect]] names them
PROTECT_MEM = {"progmem": "progmem", "q128": "data", "nand": "nand"}
CFG_UART_THIS = 3                        # CONFIG uart field: answer only on the UART the CONFIG came in on


def jedec_size(id_):
    """The bytes a 3-byte SPI NOR JEDEC ID's capacity code gives, as the firmware's driver reads it (drivers/flash/spi_nor):
    2^n for 0x10-0x18, 16 MB for a larger part (3-byte addresses reach no further), None for a code it doesn't know."""
    c = id_[2] if len(id_) >= 3 else 0
    if 0x10 <= c <= 0x18:
        return 1 << c
    return 0x1000000 if 0x19 <= c <= 0x22 else None


def image_board_check(image, board):
    """Why a RadioFoundry image is not for the board `board`, or None. Every RadioFoundry build names its board
    (rfoundry's boards.named_in), so an image that doesn't name the target is another radio's. Images that aren't
    RadioFoundry (a stock firmware being put back) and unknown boards are not judged."""
    target = rfoundryboards.BOARDS.get(board)
    if target is None or b"RadioFoundry" not in image:
        return None
    named = rfoundryboards.named_in(image)
    if target in named:
        return None
    return "this RadioFoundry image is %s, not for the %s" % (
        "for the " + ", ".join(b.name for b in named) if named else "for another radio", target.name)


def c7_board(name):
    """The C7_BOARDS key for a board id or a VERSION board= name, or None."""
    for bid, b in C7_BOARDS.items():
        if name == bid or name in b["names"]:
            return bid
    return None


def crc16_ccitt(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


STUB_MAGIC = 0x42533743                 # 'C7SB': the guard word of RadioFoundry's STUB command (docs/spec/debuglink.md 3.18)
DL_STUB = 0x1A
DL_RX2 = 0x1E                           # the second receiver's SoC (docs/spec/debuglink.md 3.22)
RX2_TOKEN = 0x47445242                  # 'BRDG'
BRIDGE_LISTEN = 0.5                   # s: B's BL2 greets more often than this; a stub is silent
BRIDGE_EXIT = bytes([0x7E, 0xE7, 0x81, 0x18])   # ends A's bridge, or A's stub's PASS: a burst of its own (rx2-link.md 4.1)
BRIDGE_QUIET = 0.02                     # quiet on the cable before and after it (the spec asks for 2 ms or more)
PASS_EXIT_TRIES = 3                     # how often it goes out to end PASS: it, or its reply, can be lost
CABLE_UARTS = (0x14030000, 0x14040000)  # UART0, UART1: the programming cable is on either; a stub holds it once CONFIG came in
OP_PASS = 0x0F                          # protocol 8: the stub passes the cable through to another UART
PASS_IDLE_MS = 0                        # no time-out: only the exit sequence ends PASS
PASS_GUARD_MS = 10                      # quiet around the exit sequence the stub looks for (BRIDGE_QUIET is more)
PASS_RATE_SLACK = 0.005                 # a whole-divisor rate this close to the cable's is left alone
PASS_PACE = 0.96                        # while passing, the host feeds at most this share of the UARTs' rate
PASS_CHUNK = 128                        # bytes per paced write: a burst at the cable's own rate stays in the FIFOs


CLOCK_SPAN, CLOCK_SAMPLES = 0.3, 8
CLOCK_JITTER, CLOCK_AGREE = 0.0015, 0.75
CLOCK_SLACK, CLOCK_GRAIN, CLOCK_MAX = 0.001, 0.001, 400
CLOCK_MOST, CLOCK_PAUSE = 10.0, 0.03    # s: the measurement gives up; between samples


def clock_mhz(at):
    """The radio's timer against this computer's clock, from samples (sent, received, value) in seconds: the timer (it
    counts down) read value somewhere between the two. The clock in whole MHz, which every APB clock here is, or None
    while the samples leave a doubt (stub.js clockMhz). Either of two proofs will do: the bounds every pair of samples
    sets leave one whole MHz; or the delay from sending to the reading is the same within CLOCK_JITTER for CLOCK_AGREE of
    the samples at one whole MHz only. A request sent late (a busy computer) shows up as a sample that doesn't agree."""
    n = len(at)
    if n < CLOCK_SAMPLES or at[-1][0] - at[0][0] < CLOCK_SPAN:
        return None
    ticks = [((at[0][2] - v) & 0xFFFFFFFF) / 1e6 for _, _, v in at]     # s at 1 MHz
    lo, hi = 1.0, float(CLOCK_MAX)
    for j in range(1, n):
        for i in range(j):
            d, most, least = ticks[j] - ticks[i], at[j][1] - at[i][0] + CLOCK_GRAIN, at[j][0] - at[i][1] - CLOCK_GRAIN
            lo = max(lo, d / most)
            if least > 0:
                hi = min(hi, d / least)
    left = [m for m in range(1, CLOCK_MAX + 1) if lo * (1 - CLOCK_SLACK) <= m <= hi * (1 + CLOCK_SLACK)]
    if len(left) < 2:
        return left[0] if left else None
    k = -int(-n * CLOCK_AGREE // 1) - 1

    def agrees(m):
        late = sorted(sent - x / m for (sent, _, _), x in zip(at, ticks))
        return any(late[i + k] - late[i] <= CLOCK_JITTER for i in range(n - k))
    agree = [m for m in left if agrees(m)]
    return agree[0] if len(agree) == 1 else None


def whole_rate(hz, nominal):
    """The rate an HR_C7000 UART really runs at for a nominal one: its clock over 16 times the nearest whole divisor (no
    fractional divider). The stub's PASS forwards byte by byte through 16-byte FIFOs, so the host must send at this rate:
    at 36 MHz 115200 is 112500, and a 4 KB frame sent 2.3 % fast overflows the main SoC's FIFO (rx2-link.md 4.2).
    None when the clock can't be right."""
    if not hz or not 1e6 < hz < 4e8:
        return None
    return int(hz / (16 * max(1, round(hz / (16 * nominal)))))


RX2_STUB = 0x05                         # the rx2 link's STUB frame (docs/spec/rx2-link.md 2): B enters its BL2
RX2_STUB_MAGIC = 0x53545542


def rx2_frame(typ, seq, payload):
    """One rx2 link frame (docs/spec/rx2-link.md 1): A5 5A len type seq payload crc16 (big endian)."""
    body = bytes([len(payload), typ, seq]) + payload
    return b"\xA5\x5A" + body + crc16_ccitt(body).to_bytes(2, "big")


def lz4_block(src, size):
    """Decode one LZ4 block (the open LZ4 block format) to exactly `size` bytes. Our own decoder, no library."""
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        if off == 0 or off > len(out):
            raise DumpError("corrupt LZ4 block")
        start = len(out) - off
        if off >= ml:
            out += out[start:start + ml]
        else:
            for k in range(ml):
                out.append(out[start + k])
    if len(out) != size:
        raise DumpError("LZ4 block decodes to %d bytes, wanted %d" % (len(out), size))
    return bytes(out)


def parse_led_spec(spec):
    """"255:0:300,0:255:300" = red 255 + green 0 for 300 ms, then red 0 + green 255 for 300 ms. Prefix `repeat;` or
    `hold;` for those flags. Returns (steps, repeat, hold)."""
    flags, _, body = spec.rpartition(";")
    steps = []
    for item in body.split(","):
        try:
            r, g, ms = (int(x, 0) for x in item.split(":"))
        except ValueError:
            raise DumpError("LED step %r: want RED:GREEN:MS, e.g. 255:0:300" % item)
        if not (0 <= r <= 255 and 0 <= g <= 255 and 0 <= ms <= 65535):
            raise DumpError("LED step %r out of range" % item)
        steps.append((r, g, ms))
    return steps, "repeat" in flags, "hold" in flags


# played when a run finishes (--done-led): three green flashes, then the yellow status blink resumes
DONE_LED = "0:255:150,0:0:150,0:255:150,0:0:150,0:255:150,0:0:150"


def sum8(b):
    return sum(b) & 0xFF


ROM_ACK = b"\x02\x05\x00\x03"
ROM_HELLO, ROM_REPLY = b"\x02\x24\x00\x03", b"\x02\x14\x00\x03"
# The boot ROM stops waiting (about 48 ms after its greeting when no answer came) and starts the firmware; its NAK is
# also how it answers a repeated greeting reply once it took the first one (docs/spec/hardware-dm32.md 13.3)
ROM_GAVE_UP, ROM_NAK = b"\x00\x10\x00\x03", b"\x02\x0a\x00\x03"


def rom_acked(b):
    """b (4 bytes) is the boot ROM's ack, also with bit 7 set in any byte: a sender 5 % fast against its receiver (the
    GD-88's second SoC under a BL2 from before divisor 20, docs/spec/rx2-link.md 4.2) has its last data bit read
    in the stop bit. The NAK (02 0a 00 03) and the ROM's other frames differ in the low 7 bits."""
    return len(b) == 4 and all(x & 0x7F == y for x, y in zip(b, ROM_ACK))


def rom_sign_off(b):
    """b (4 bytes) is the boot ROM saying it stopped waiting. What it sends then is the address it starts, little
    endian: 00 10 00 03 (0x03001000) on a radio with a loader at the start of its flash, 00 c0 00 03 (0x0300C000) on
    one whose flash names the application (a board with rom_entry). So: any address in the program flash (0x03......)
    on a 256-byte boundary past the first. The ROM's own frames all start with 02 and never match."""
    return len(b) == 4 and b[0] == 0x00 and b[3] == 0x03 and (b[1] or b[2]) != 0


def rom_sign_offs(buf):
    buf = bytes(buf)
    return sum(rom_sign_off(buf[i:i + 4]) for i in range(len(buf) - 3))


def rom_gave_up(buf, sent=b""):
    """The boot ROM said it stopped waiting. sent: the frame just written, which a cable that echoes sends back (the
    stub image holds such addresses, so the ones in an echo don't count)."""
    return rom_sign_offs(buf) > rom_sign_offs(sent)


# --slow-cable: the greeting reply goes out this often while the radio is switched on, and on for ROM_REPEAT_AFTER once
# the greeting is seen: the ROM drops what reaches it before its greeting, so only the answers sent after that count
ROM_REPEAT, ROM_REPEAT_AFTER = 0.03, 0.15


def rom_cmd(op, payload=b""):
    """02 op chk 03 payload; chk = sum of the payload. The ROM's own framing."""
    return bytes([0x02, op, sum8(payload), 0x03]) + payload


def leave_untouched(radio, board, log=print):
    """After a link check that failed with nothing erased (LinkError): the firmware is as it was, so the radio is
    restarted into it, as the web flasher does (leave_loader reads it first). The way to do it by hand if that fails"""
    try:
        radio.leave_loader()
        log("nothing was written; the radio was restarted into its unchanged firmware")
    except (DumpError, OSError) as e:
        log("nothing was written, but the restart failed (%s); %s" % (e, restart_hint(board)))


def restart_hint(board):
    return "to start the firmware: stubtool.py PORT --boot reset"


class Radio:
    """port: write(bytes), read(n) (what arrived within its timeout), reset_input_buffer(), a timeout attribute."""

    def __init__(self, port, log=print, retries=6, cable="", reopen=None):
        self.port = port
        self.log = log
        self.cable = cable              # the programming cable's chip, named in a boot ROM error
        self.echo = False               # the cable sends back what the host sends (seen in the boot ROM load)
        self.acks_high = 0              # boot ROM acks that came with bit 7 set (rom_acked)
        self.retries = retries
        self.retried = 0
        self.ecc = []                   # the last NAND dump's sectors whose ECC fails (read raw)
        self.ecc_failed = []            # the last verify's sectors whose ECC fails (no CRC to compare)
        self.stub_head = b""
        self.stub_base = LOAD_ADDR
        self.v6 = None                  # the universal stub's HELLO fields (protocol 6), None for an older stub
        self.sector_op = False          # protocol 7: whole-sector writes (op 0E); else one SPI request per step
        self.home_baud = None           # the rate before the first switch: where a lost raised link comes back to
        self.link_window = LINK_WINDOW  # the stub's quiet limit at a raised rate, as last sent with BAUD
        self.link_score = 0
        self.bad_rates = set()          # raised rates given up in this session
        self.uart_hz = None             # the clock CONFIG sent (the stub's rates are worked out from it)
        self.configured = None          # the board profile the stub confirmed after CONFIG
        self.profile = GENERIC
        self.slow = False               # --slow-cable: the boot ROM's greeting is answered ahead (wait_for_radio)
        self.passing = False            # the main SoC's stub passes the cable to the second SoC (pass_start)
        self.pass_pace = 0              # bit/s the host stays under while passing (send)
        self.max_payload = 0            # from HELLO
        # The flash may hold no complete firmware (nothing restarts the radio): an install erased or wrote in this
        # session, or the radio's own flash says so (app_committed). Never from a stub merely found running
        self.flash_touched = False
        self.run_wrote = False          # a run of this keep_installing erased or wrote (set before the first erase)
        self.flag_plan = None           # (entry, the boot ROM flag sector) an install planned, kept across its reruns
        self.reopen = reopen            # opens the port again after a fresh enumeration (reconnect), or None
        self.link_checked = False       # check_link passed in this session
        self.own_usb = False            # the port is the radio's own USB, no cable (F4Radio)

    def set_timeout(self, t):
        """Only when it changes: on macOS pyserial re-applies the terminal settings on every timeout assignment, which
        drops a custom baud rate (found 2026-10-15: every rate that is not a standard one stopped working)."""
        if self.port.timeout != t:
            self.port.timeout = t

    def read_exact(self, n, timeout):
        end = time.monotonic() + timeout
        out = b""
        self.set_timeout(0.02)
        while len(out) < n:
            chunk = self.port.read(n - len(out))
            if chunk:
                out += chunk
            elif time.monotonic() >= end:
                break
        return out

    # ---- boot ROM: wait for it, load the stub, start it
    def rom_ack(self, sent, timeout):
        """The boot ROM's acknowledgement of `sent`: (ok, got). A cable that echoes (some USB-serial cables loop TX back
        to RX) puts an exact copy of the frame first: it is dropped and the reading goes on. Other bytes ahead of the ack (a
        damaged echo, seen on a CH340 cable) are passed over: the ack is the last thing the ROM sends, so it counts when
        the bytes end with it. A NAK or the ROM giving up ends the wait. got: what came instead."""
        end = time.monotonic() + timeout
        buf = b""
        while True:
            if rom_acked(buf[:4]):
                self.ack_high(buf[:4])
                return True, b""
            n = min(len(buf), len(sent))
            echo = n > 0 and buf[:n] == sent[:n]
            if echo and len(buf) >= len(sent):
                buf = buf[len(sent):]
                if not self.echo:
                    self.log("the cable echoes what the host sends; the echo is ignored")
                self.echo = True
                continue
            if not echo and rom_acked(buf[-4:]):
                self.log("before the boot ROM's acknowledgement: %s" % buf[:-4][:16].hex(" "))
                self.ack_high(buf[-4:])
                return True, b""
            if not echo and (buf[-4:] == ROM_NAK or rom_gave_up(buf, sent)):
                return False, buf[:16]
            if time.monotonic() >= end:
                return False, buf[:16]
            want = len(sent) - len(buf) if echo else 4 - len(buf)
            buf += self.read_exact(max(1, want), max(0.0, min(0.05, end - time.monotonic())))

    def ack_high(self, ack):
        if ack != ROM_ACK and not self.acks_high:
            self.log("the acknowledgement came as %s: the other side's UART runs fast; taken as the ack" % ack.hex(" "))
        self.acks_high += ack != ROM_ACK

    def rom_error(self, what, got):
        if unsent_bytes(self.port):         # the frames never left the computer: not the radio, not the plug
            return DumpError("%s: %s" % (what, stalled_text(unsent_bytes(self.port))))
        bytes_ = "received %s" % got.hex(" ") if got else "nothing received"
        cable = "the %s programming cable" % self.cable if self.cable else "the programming cable"
        return DumpError("%s (%s%s). The radio's boot ROM did not take the loader over %s. Try a cable with an FTDI, "
                         "CP210x or PL2303 chip, %s, or use the stock firmware file instead of reading the radio"
                         % (what, bytes_, "; the cable echoes" if self.echo else "", cable,
                            "the radio's factory update mode" if self.slow else "--slow-cable"))

    def rom_late(self, got):
        return DumpError("the radio's boot ROM stopped waiting before the answer to its greeting reached it (received %s). %s"
                         % (got[:16].hex(" "), "It did so even with --slow-cable" if self.slow
                            else "The cable or a USB hub carries it too slowly: run again with --slow-cable"))

    def wait_for_radio(self, wait, slow=False):
        """Wait for the boot ROM's greeting. The ROM waits only about 48 ms for the answer; slow (--slow-cable): send the
        answer every ROM_REPEAT s all along, and on for ROM_REPEAT_AFTER after the greeting, so the ROM's window is
        covered however late the greeting shows here. Only with the radio off at the start: the firmware of a radio left
        on would get it too. True when the ROM took one of those (a NAK of a later one shows it, or the greeting and
        ROM_REPEAT_AFTER of answers after it without the ROM giving up)."""
        end = time.monotonic() + wait
        nxt = 0.0
        heard = 0.0
        last = b""
        self.set_timeout(0.005 if slow else 0.1)
        while time.monotonic() < end:
            if slow and time.monotonic() >= nxt:
                nxt = time.monotonic() + ROM_REPEAT
                self.port.write(ROM_REPLY)
            if heard and time.monotonic() - heard >= ROM_REPEAT_AFTER:
                return True
            b = self.port.read(1)
            if not b:
                continue
            last = (last + b)[-4:]
            if last == ROM_HELLO:
                if not slow:
                    return False
                heard = time.monotonic()
            elif slow and last == ROM_NAK:
                return True
            if rom_sign_off(last):
                if heard and unsent_bytes(self.port):
                    raise DeafRadio("the radio's boot ROM greeted, but the answers never left the computer: "
                                    + stalled_text(unsent_bytes(self.port)))
                if heard:
                    raise DeafRadio("the radio's boot ROM greeted, but none of the answers sent ahead reached it and it started "
                                    "the firmware: the radio does not receive what %s sends. Push the plug all the way into "
                                    "the radio, then use another cable. Unplug this one from the radio: a cable that holds "
                                    "the radio's line low can also hold its PTT"
                                    % ("the %s programming cable" % self.cable if self.cable else "this cable"))
                raise DumpError("the radio started its firmware%s" % (" without taking the loader, even with --slow-cable" if slow
                                else ": its boot ROM's greeting did not come through. Run again with --slow-cable"))
        raise DumpError("the radio did not start its serial boot ROM within %d s: radio off and cable in before the "
                        "script starts, then switch it on" % wait)

    def flush_input(self):
        """Drop what arrived. On a port whose device is gone pyserial raises termios.error here, which is no OSError:
        raised as one, so a pulled cable is a link fault like any other (is_transport)"""
        try:
            self.port.reset_input_buffer()
        except Exception as e:
            if type(e).__module__ != "termios":
                raise
            raise OSError(*e.args) from e

    def take_cable_back(self, remind=True):
        """end_left_pass, and what it means for the second SoC, unless this run goes on there (remind)"""
        if not self.end_left_pass():
            return False
        if remind:
            self.remind_second()
        return True

    def remind_second(self):
        self.reminded = True
        self.log("an earlier run for this radio's second SoC did not end, and that SoC stays in its loader: finish its "
                 "installation before the radio is switched off")

    def attach_for(self, board, remind=True):
        """--attach: the stub that runs, taken only when it serves `board` (None: whichever it serves), then configured.
        remind: take_cable_back"""
        # whether the flash is complete is read from the radio (write_image)
        self.attach(left_pass=board is None or bool(second_soc(board)), remind=remind)
        second = second_soc(board)
        if second and self.stub_uart() == C7_BOARDS[second]["uart"]:
            # the second SoC's stub, through a pass still on: the main one's takes over
            self.take_cable_back(remind)
        if board is not None:
            self.check_left_board(board)
        else:
            self.refuse_second()
        self.configure(board)

    def refuse_second(self):
        """No --board: a stub on a radio's second SoC is reached through a pass the main SoC's still has on. It names no
        board before CONFIG, and what goes in is most likely the main SoC's"""
        uart = self.stub_uart()
        for b in C7_BOARDS.values():
            if b.get("bridge") and uart == b["uart"]:
                raise Refusal("the loader left running on this port is on a radio's second SoC (%s): pass --board. Nothing "
                              "was sent" % b["name"])

    def attach(self, left_pass=False, remind=True):
        """Talk to a stub that is already running (a previous run left the radio on): no ROM load, no power cycle.
        left_pass: the radio may have a second SoC, and its main SoC's stub may still pass the cable to it."""
        info = self.find_rate()
        if info is None and left_pass and self.take_cable_back(remind):
            info = self.hello(retries=2)
        if info is None:
            raise DumpError("no stub answers: name the radio with --board <id>, or switch it off and on and run without --attach")
        self.log("attached to stub v%d (max payload %d, SSI burst %d / %d bytes)"
                 % (info[0], info[1], self.info >> 8 & 0xFF, self.info & 0xFF))

    def find_rate(self):
        """A stub left running answers HELLO at this port's rate or at one an earlier run raised it to: the HELLO
        fields, or None when none answers"""
        info = None
        for rate in (None, 921600, 460800, 230400, 750000, 500000, 375000, 250000, 115200):       # a stub left at a faster rate by an earlier run
            try:
                if rate:
                    self.set_timeout(0.02)
                    self.port.baudrate = rate
                    time.sleep(0.05)
                self.drain(0.3)
                info = self.hello()
                break
            except LineNoise:
                raise
            except DumpError:
                continue
        return info

    def start(self, wait=120, stub=None, load=LOAD_ADDR, slow=False, board=None, taken=False):
        """Boot a stub through the serial boot ROM at power-on, written to and started at load (the DB25-D's first
        stage answers the same way). Default: the universal stub at 0x10000, which copies itself to its run address;
        a position-dependent stub (--legacy-stub, --stub FILE) must be linked for `load` (--load-base). taken: the
        answer was taken already (took_answer), so no greeting comes."""
        stub = univ_for_board(stub_univ_image(), C7_BOARDS.get(board)) if stub is None else stub
        if univ_layout(stub):
            check_univ_load(stub, load)
            self.stub_head = stub[:0x80]            # the entry code: the same at the load address and the run address
        else:
            self.stub_head = stub[:CHUNK]
        stub += b"\xFF" * (-len(stub) % BLOCK)
        self.stub_base = load
        self.slow = slow
        answered = taken or self.wait_for_radio(wait, slow)
        if not answered:
            self.port.write(ROM_REPLY)
        # the ROM's reply to it isn't needed; an echo shows the cable loops back. After --slow-cable the NAKs of the answers
        # still on their way come in too: they must be gone before block 0. The ROM has no timeout once it took the answer
        time.sleep(0.2 if answered else 0.05)
        reply = self.read_exact(256, 0.02)
        if rom_gave_up(reply):
            raise self.rom_late(reply)
        if ROM_REPLY in reply:
            self.echo = True
            self.log("the cable echoes what the host sends; the echo is ignored")
        if reply:
            self.log("after the boot ROM greeting: %s" % reply[:16].hex(" "))
        blocks = len(stub) // BLOCK
        self.log("boot ROM answered; loading %d-byte stub (%d blocks)" % (len(stub), blocks))
        for i in range(blocks):
            payload = (load + i * BLOCK).to_bytes(4, "big") + b"\x00\x00\x00\x40" + stub[i * BLOCK:(i + 1) * BLOCK]
            got = b""
            for attempt in range(3):             # a block is a write to a fixed address: sending it again is safe
                self.flush_input()
                frame = rom_cmd(0x18, payload)
                self.send(frame)
                ok, got = self.rom_ack(frame, 1.0)
                if ok:
                    break
                if rom_gave_up(got, frame):
                    raise self.rom_late(got)
                self.log("stub block %d not acknowledged (%s), sending it again"
                         % (i, "received %s" % got.hex(" ") if got else "nothing received"))
            else:
                raise self.rom_error("stub block %d was not acknowledged" % i, got)
        self.flush_input()
        go = rom_cmd(0x1B, load.to_bytes(4, "big"))
        self.port.write(go)
        ok, got = self.rom_ack(go, 1.0)
        if not ok:
            raise self.rom_error("the start command was not acknowledged", got)
        end = time.monotonic() + 3
        while True:
            try:
                info = self.hello()
                break
            except DumpError:
                if time.monotonic() > end:
                    raise DumpError("the stub was started but does not answer")
        self.log("stub v%d running (max payload %d, SSI burst %d / %d bytes)"
                 % (info[0], info[1], self.info >> 8 & 0xFF, self.info & 0xFF))

    # ---- stub frames: 02 op len(2) chk 03 payload  ->  02 status len(2) chk 03 payload
    def exchange(self, op, payload=b"", timeout=1.0):
        """One frame out, one reply in: (status, body), or (None, why) when the link damaged or lost it."""
        frame = bytes([0x02, op, len(payload) >> 8, len(payload) & 0xFF, sum8(payload), 0x03]) + payload
        self.flush_input()
        self.send(frame)
        hdr = self.read_exact(6, timeout + len(frame) * 10 / self.rate())
        if len(hdr) != 6 or hdr[0] != 0x02 or hdr[5] != 0x03:
            return None, "no or malformed reply header"
        n = (hdr[2] << 8) | hdr[3]
        body = self.read_exact(n, 0.5 + n * 0.0002)
        if len(body) != n:
            return None, "reply short (%d of %d bytes)" % (len(body), n)
        if sum8(body) != hdr[4]:
            return None, "reply checksum"
        if hdr[1] == BADSUM:
            return None, "the radio saw a bad request checksum"
        if hdr[1] == TOOLONG:               # no request here is too long: its length came damaged (no checksum covers it)
            time.sleep(len(frame) * 10 / self.rate())       # the stub answered at the header: the rest is still on its way
            return None, "the radio saw a damaged request header"
        return hdr[1], body

    def send(self, frame):
        """A frame out. While the main SoC's stub passes the cable, in PASS_CHUNK pieces no faster than pass_pace: some
        cable drivers keep 115200 when asked for the UARTs' 112500, and a long frame 2.3 % fast overflows the FIFOs."""
        pace = self.pass_pace if self.passing else 0
        if not pace or len(frame) <= PASS_CHUNK:
            self.port.write(frame)
            return
        due = time.monotonic()
        for i in range(0, len(frame), PASS_CHUNK):
            wait = due - time.monotonic()
            if wait > 0:
                time.sleep(wait)
            self.port.write(frame[i:i + PASS_CHUNK])
            due = max(due, time.monotonic()) + min(PASS_CHUNK, len(frame) - i) * 10 / pace   # never a catch-up burst

    def rate(self):
        return getattr(self.port, "baudrate", 0) or 115200

    def raised(self):
        """At a raised rate the stub goes home by itself when the link is lost (protocol 7), so this side can too. Not
        while set_baud is proving a rate: a failure there has its own way back (the provisional window)."""
        return (self.sector_op and self.home_baud is not None and self.rate() != self.home_baud
                and not getattr(self, "switching", False))

    def request(self, op, payload=b"", retries=None, timeout=1.0):
        retries = self.retries if retries is None else retries
        why = ""
        for attempt in range(retries + 1):
            if self.raised() and self.link_score >= FAST_FALLBACK:
                self.fall_back(why or "damaged frames")
            status, body = self.exchange(op, payload, timeout)
            if status == OK:
                self.link_score = max(0, self.link_score - 1)
                return body
            if status == BADOP and attempt < retries:
                status, body = None, "the radio did not know the request"      # the op may have come damaged: no checksum covers it
            if status is not None:
                raise StatusError("stub op 0x%02X refused: status 0x%02X (%s)" % (op, status, STATUS_TEXT.get(
                    status, "unknown status")), status)
            why = body
            self.retried += 1
            if self.raised():
                self.link_score += 10
            if attempt < retries:
                self.log("op 0x%02X: %s, again (%d of %d)" % (op, why, attempt + 1, retries))
                time.sleep(0.02)
        if self.raised():                       # the whole budget spent at a raised rate: go home and try once more there
            self.fall_back(why)
            return self.request(op, payload, retries, timeout)
        raise NoReply("op 0x%02X: no clean reply after %d tries (%s)" % (op, retries + 1, why))

    def stream_damaged(self, why):
        """A streamed read (op 09) cut short or damaged, once the rest of it is drained: scored like a damaged reply, so a
        raised rate that stops holding is given up here too (that path writes its request itself, not through request()).
        True when the link went home, and the caller's retry budget starts again there."""
        if not self.raised():
            return False
        self.link_score += 10
        if self.link_score < FAST_FALLBACK:
            return False
        self.fall_back(why)
        return True

    def fall_back(self, why):
        """Give up a raised rate with nothing but silence: the stub goes back to its home rate on its own once the link
        has been quiet for its window (protocol 7), whatever state the link was in. Then carry on at the home rate."""
        bad = self.rate()
        self.bad_rates.add(bad)
        self.log("%d baud is not holding (%s): back to %d" % (bad, why, self.home_baud))
        self.set_timeout(0.02)
        self.port.baudrate = self.home_baud
        time.sleep(self.link_window + 0.5)
        self.flush_input()
        self.link_score = 0
        forget_baud(self.baud_key(), bad)
        for _ in range(3):
            status, body = self.exchange(0x01)
            if status == OK:
                return
        if self.may_be_incomplete():        # keep_installing says what that means: never a power cycle
            raise LinkLost("the loader does not answer at %d baud after leaving %d" % (self.home_baud, bad))
        raise DumpError("the stub does not answer at %d baud after leaving %d: power-cycle the radio" % (self.home_baud, bad))

    def hello(self, retries=0):
        r = self.request(0x01, retries=retries)
        if r[:6] != b"C7STUB":
            raise DumpError("unexpected hello %r" % r)
        self.info = int.from_bytes(r[13:17], "big") if len(r) >= 17 else 0      # the port's facts (HR_C7000: SSI bursts)
        self.max_payload = (r[7] << 8) | r[8]
        self.sector_op = r[6] >= WRITE_VERSION
        if len(r) >= 43 and r[6] >= 6:          # the universal stub: board, flags and its RAM footprint
            g = lambda o: int.from_bytes(r[o:o + 4], "big")
            self.v6 = {"load": g(9), "board": r[17], "flags": r[18], "run": g(19), "image": g(23), "bss_end": g(27),
                       "stack_lo": g(31), "stack_top": g(35), "stack_used": g(39)}
            self.stub_base = self.v6["run"]     # set_baud's read-back: the running copy
        else:
            self.v6 = None                      # an older stub (HELLO shorter than 19 bytes): no CONFIG
        return r[6], (r[7] << 8) | r[8]

    def footprint(self):
        """One line on the universal stub's RAM use, from HELLO."""
        v = self.v6
        return ("loaded at 0x%X, runs at 0x%X-0x%X: image %d B, .bss to 0x%X, stack %d B with %d B used at most"
                % (v["load"], v["run"], v["stack_top"], v["image"], v["bss_end"], v["stack_top"] - v["stack_lo"], v["stack_used"]))

    def configure(self, board=None):
        """Send the board's profile to the universal stub (CONFIG, op 0x0D) and check the echo in the next HELLO; writes
        are refused until this has succeeded. The timer and UART clock is the APB clock, measured here (24 MHz under the
        boot ROM, 36 MHz under the DB25-D's loader, its stock firmware and RadioFoundry's hand-over there, 84 MHz under RadioFoundry on the
        DM-32UV / DM-1801 Pro). An older stub has no CONFIG: nothing is sent."""
        if self.v6 is None:
            self.log("stub protocol before 6: no board configuration")
            if board:			# the stub can't take it, but its protected regions still apply here
                self.profile = C7_BOARDS[board]
            return
        if board is None and self.v6["board"]:     # attached to a stub configured earlier: keep its profile
            prof = next((b for b in C7_BOARDS.values() if b["id"] == self.v6["board"]), None)
            if prof is not None and self.v6["flags"] == (1 if prof["nand"] else 0):
                self.configured = self.profile = prof
                self.log("stub already configured for the %s; %s" % (prof["name"], self.footprint()))
                return
        prof = C7_BOARDS[board] if board else GENERIC
        hz = self.timer_hz()
        self.uart_hz = hz
        payload = (hz.to_bytes(4, "big") + hz.to_bytes(4, "big")
                   + bytes([prof["latch"], prof["key"], prof["led"]["red"], prof["led"]["green"], prof["id"], 1 if prof["nand"] else 0,
                            CFG_UART_THIS, 0]))
        self.request(0x0D, payload)
        self.hello(self.retries)                # a damaged reply here is asked for again
        want = (prof["id"], 1 if prof["nand"] else 0)
        if self.v6 is None or (self.v6["board"], self.v6["flags"]) != want:
            raise DumpError("the stub did not take the %s configuration (HELLO says board %s, flags %s): nothing written"
                            % (prof["name"], self.v6 and self.v6["board"], self.v6 and self.v6["flags"]))
        self.configured = prof
        self.profile = prof
        self.log("stub configured for the %s (clock %.1f MHz); %s" % (prof["name"], hz / 1e6, self.footprint()))

    def check_writable(self):
        """The universal stub writes nothing before its board configuration is confirmed (HELLO echo after CONFIG)."""
        if self.v6 is not None and self.configured is None:
            raise Refusal("the stub's board configuration is not confirmed: refusing to write")

    def mem_size(self, mem):
        if mem == "progmem":
            return self.profile["progmem"] if self.v6 is not None else MEM[mem][3]
        if mem == "nand":   # the chip's own size by its ID (the driver's table): MEM has the largest part's
            if getattr(self, "_nand_size", None) is None:
                self._nand_size = rfoundryboards.nand_size(self.jedec("nand").hex(), MEM[mem][3])
            return self._nand_size
        return MEM[mem][3]

    def mem_flags(self, mem):
        base, ser, cs, _, _ = MEM[mem]
        if mem == "nand" and not (self.v6 and self.v6["flags"] & 1):
            raise DumpError("the NAND is read through the universal stub on a radio configured with one (--board %s)"
                           % " or ".join(sorted(b for b, p in C7_BOARDS.items() if p["nand"])))
        return (1 if ser else 0) | (2 if cs is not None else 0) | (NAND_FLAG if mem == "nand" else 0)

    # ---- entering the stub from a running RadioFoundry (debug link frames: A5 5A cmd seq len(2 LE) payload crc16(2 LE))
    def check_stub(self, image, load, size):
        """Refuse an image that is not this SoC's stub or is linked for another span. A method so that the STM32 radios
        (f4stub.F4Radio), whose stub has another entry code and runs at the SRAM base, check their own image."""
        if univ_layout(image):
            run, end = check_univ_load(image, load, (load, size))
            self.log("universal stub: loaded at 0x%X, runs at 0x%X-0x%X" % (load, run, end))
            self.stub_head = image[:0x80]
        else:
            check_stub_fits(image, load, size)

    def dl_request(self, cmd, payload, timeout=1.0, retries=3):
        self.dl_seq = (getattr(self, "dl_seq", 0) + 1) & 0xFF
        for attempt in range(retries + 1):
            seq = self.dl_seq = (self.dl_seq + 1) & 0xFF
            body = bytes([cmd, seq]) + len(payload).to_bytes(2, "little") + bytes(payload)
            self.flush_input()
            self.send(b"\xA5\x5A" + body + crc16_ccitt(body).to_bytes(2, "little"))
            buf = b""
            end = time.monotonic() + timeout
            self.set_timeout(0.02)
            while time.monotonic() < end:
                buf += self.port.read(256)
                k = buf.find(b"\xA5\x5A")
                if k < 0 or len(buf) < k + 8:
                    continue
                n = buf[k + 4] | buf[k + 5] << 8
                if len(buf) < k + 6 + n + 2:
                    continue
                f = buf[k + 2:k + 6 + n]
                if crc16_ccitt(f) != int.from_bytes(buf[k + 6 + n:k + 8 + n], "little"):
                    buf = buf[k + 1:]
                    continue
                if f[1] == seq and f[0] == (cmd | 0x80):
                    return f[4:]
                buf = buf[k + 8 + n:]
        raise NoAnswer("no answer from RadioFoundry's debug link to command 0x%02X on %s" % (cmd, PORT_WHERE[port_kind(self.port)]))

    def check_left_board(self, board):
        """A stub found left running serves the radio `board` names (its HELLO's board, once configured), else nothing
        goes on: a wrong port, or a second radio on a look-alike cable"""
        have = self.v6 and self.v6["board"]
        if board is None and not have:
            raise Refusal("a loader an earlier run left running answers, but which radio it serves is unknown: pass "
                          "--board. Nothing was sent")
        if board in C7_BOARDS and have and have != C7_BOARDS[board]["id"]:
            other = next((b["name"] for b in C7_BOARDS.values() if b["id"] == have), "board %d" % have)
            raise Refusal("the loader left running on this port serves the %s, not the %s that --board names: wrong "
                          "port? Nothing was sent" % (other, C7_BOARDS[board]["name"]))
        # a stub that got no CONFIG yet has no board: on a radio with two SoCs its UART tells the second one's
        second = second_soc(board)
        if second and self.stub_uart() == C7_BOARDS[second]["uart"]:
            raise Refusal("the loader left running on this port is on the radio's second SoC (%s), not the %s that --board "
                          "names: switch the radio off and on (take its battery out if the switch does nothing), then "
                          "try again. Nothing was sent"
                          % (C7_BOARDS[second]["name"], C7_BOARDS[board]["name"]))

    def take_left_running(self, board):
        """Take over a stub an earlier run left running (RadioFoundry doesn't answer) and check its radio: a HELLO at
        this port's rate, then at the rates an earlier run may have raised the link to (find_rate). Whether the flash is
        complete is read from the radio later (write_image, restart_firmware), not assumed from this."""
        if self.find_rate() is None:
            raise NoAnswer("no stub answers at any rate")
        self.check_left_board(board)
        self.log("RadioFoundry doesn't answer, but the loader an earlier run left running does: carrying on with it")

    def restart_to_loader(self):
        """The running build's free RAM is too small for the stub: RadioFoundry restarts into its BL2's loader
        (debug link REBOOT mode 2), which offers the stub the RAM the application used. True once the loader offers stub
        entry on the port, opened again through `reopen`; False when the radio refuses (no such loader) or the loader
        doesn't answer within RECONNECT_S."""
        if self.reopen is None:
            return False
        try:
            r = self.dl_request(rfdl.CMD_INFO_CHIP, b"")
            if r[0] != 0 or len(r) < 11:
                return False
            r = self.dl_request(rfdl.CMD_REBOOT, bytes([rfdl.REBOOT_LOADER]) + r[7:11])     # the UID's low word: the token
        except (DumpError, OSError):
            return False
        if r[0] != 0:
            return False
        self.log("RadioFoundry has too little free RAM for the stub: restarting into its BL2's loader")
        time.sleep(1.0)
        try:
            self.port.close()
        except (OSError, AttributeError):
            pass
        end = time.monotonic() + RECONNECT_S
        while time.monotonic() < end:
            time.sleep(0.3)
            try:
                self.port = self.reopen()
                r = self.dl_request(DL_STUB, b"\x00", retries=1)
                if r[0] == 0 and int.from_bytes(r[1:5], "little") == STUB_MAGIC:
                    self.rfoundry_answered = None       # the loader answers VERSION for itself
                    return True
            except (DumpError, OSError):
                pass
        return False

    def rfoundry_enter(self, image=None, entry=None, board=None, force=False, version=None, restarted=False):
        """Load the stub into a running RadioFoundry's free RAM over its debug link and jump to it (radio ON, RadioFoundry running). Without
        `image` the embedded stub whose base is the span RadioFoundry reports in STUB INFO is used; a given image must be linked
        for that span (checked). Afterwards the stub answers on the same port; --boot reset leaves it. A stub an earlier
        run left running (an install that stopped part way) is taken over instead, so the same command carries on.
        version: what debuglink_version already read from this port, so the debug link is probed once."""
        answered, name = version if version is not None else debuglink_version(self)
        if not answered:
            # An install that stopped after its first write leaves the stub running (and the radio with no firmware
            # to answer): the same command carries on with that stub, with no power cycle
            try:
                self.take_left_running(board)
            except (DumpError, OSError) as e:
                if isinstance(e, Refusal):
                    raise
                raise NoAnswer(nothing_answers_text(port_kind(self.port)))
            self.configure(board)
            return
        if board is None:                       # the profile the stub gets: from VERSION's board= (a library caller)
            board = c7_board(name) if name else None
        elif name and board in C7_BOARDS and name not in C7_BOARDS[board]["names"]:
            # Two cables with one serial number can swap names when they re-enumerate: a GD-88 image once went into a
            # DM-32UV this way, because --board was trusted over what the radio said it is
            why = ("the radio on this port runs RadioFoundry for the %s, not the %s that --board names"
                   % (name, C7_BOARDS[board]["name"]))
            if not force:
                raise DumpError(why + ": wrong port? Nothing was sent (--force goes ahead anyway)")
            self.log("warning: %s; going ahead (--force)" % why)
        r = self.dl_request(DL_STUB, b"\x00")
        if r[0] != 0 or len(r) < 19 or int.from_bytes(r[1:5], "little") != STUB_MAGIC:
            raise DumpError("RadioFoundry's STUB info refused or malformed (%s): firmware built without CONFIG_STUB_ENTRY?" % r.hex())
        load, size = int.from_bytes(r[5:9], "little"), int.from_bytes(r[9:13], "little")
        chunk = min(int.from_bytes(r[13:15], "little"), 59)
        given = image
        if image == "legacy":                   # the position-dependent stubs, one per span (the fallback)
            known = rfoundry_stubs()
            if load not in known:
                raise DumpError("RadioFoundry offers RAM at 0x%X and no legacy stub is linked for that base (have %s): give the "
                                "matching image with --rfoundry-stub" % (load, ", ".join("0x%X %s" % (k, v[0]) for k, v in sorted(known.items()))))
            self.log("the firmware's stub span 0x%X: using the legacy stub for %s" % (load, known[load][0]))
            image = known[load][1]
        elif image is None:
            image = univ_for_board(stub_univ_image(), C7_BOARDS.get(board))
        if len(image) > size and not restarted and self.restart_to_loader():
            return self.rfoundry_enter(given, entry, board, force, restarted=True)
        self.check_stub(image, load, size)
        if len(image) > size:
            raise DumpError("stub image (%d bytes) does not fit RadioFoundry's free RAM (%d bytes)" % (len(image), size))
        entry = load if entry is None else entry
        self.log("RadioFoundry offers %d bytes of RAM at 0x%X; sending the %d-byte stub in %d-byte chunks" % (size, load, len(image), chunk))
        r = self.dl_request(DL_STUB, b"\x01" + STUB_MAGIC.to_bytes(4, "little") + len(image).to_bytes(4, "little")
                            + (zlib.crc32(image) & 0xFFFFFFFF).to_bytes(4, "little") + entry.to_bytes(4, "little"))
        if r[0] != 0:
            raise DumpError("RadioFoundry refused the stub transfer (status %d)" % r[0])
        for off in range(0, len(image), chunk):
            r = self.dl_request(DL_STUB, b"\x02" + off.to_bytes(4, "little") + image[off:off + chunk])
            if r[0] != 0:
                raise DumpError("RadioFoundry refused the chunk at offset %d (status %d)" % (off, r[0]))
        r = self.dl_request(DL_STUB, b"\x03" + STUB_MAGIC.to_bytes(4, "little"))
        if r[0] == 3:
            raise DumpError("RadioFoundry refused to enter the stub: the radio is transmitting. Release PTT and run again")
        if r[0] == 7 and len(r) > 1 and r[1] == 1:
            raise DumpError("RadioFoundry refused to enter this stub: its watchdog runs and the stub doesn't feed it, so the radio "
                            "would reset part way through. Use the stub from a current stubtool.py / f4stub.py")
        if r[0] != 0:
            raise DumpError("RadioFoundry refused to enter the stub (status %d): image incomplete or CRC mismatch" % r[0])
        self.log("RadioFoundry is jumping to the stub")
        time.sleep(0.3)
        self.attach()
        self.configure(board)

    def rx2_bridge(self):
        """GD-88 SoC B: ask RadioFoundry on A (on this port) to hand the cable to B (DL_CMD_RX2 BRIDGE). A sends B to its first
        stage, which then offers the boot ROM's handshake through A for up to a minute: start() takes it from there. A
        restarts 10 s after the last byte from here."""
        r = self.dl_request(DL_RX2, b"\x00")
        if r[0] != 0 or len(r) < 2:
            raise DumpError("RadioFoundry's RX2 info refused (%s): not a radio with a second receiver, or older firmware" % r.hex())
        if not r[1] & 0x01:
            raise DumpError("this radio has no second receiver")
        if not r[1] & 0x04:
            raise DumpError("this firmware has no bridge to the second receiver")
        answering = bool(r[1] & 0x02)
        if not answering:
            self.log("the second receiver does not answer A: trying anyway (its BL2 may still start, or a stub "
                     "from an earlier run may be running)")
        r = self.dl_request(DL_RX2, b"\x01" + RX2_TOKEN.to_bytes(4, "little"))
        if r[0] == 7:
            raise DumpError("RadioFoundry refused the bridge: the radio is transmitting. Release PTT and run again")
        if r[0] != 0:
            raise DumpError("RadioFoundry refused the bridge (status %d)" % r[0])
        self.log("A is bridging the cable to the second receiver")
        return answering

    def bridge_start(self, wait, stub, load, board):
        """Open A's bridge and get a stub running on B. B normally goes to its BL2, which offers the boot ROM's
        handshake again and again: start() loads the stub. A B that doesn't answer A may still be in the stub an earlier
        run left (one that ended without --boot reset): that one is silent on the line and answers a HELLO, so it is
        used as it is, and nobody has to pull the battery to get B back. Returns True when it attached."""
        if not self.rx2_bridge():
            self.set_timeout(0.05)
            heard, t0 = b"", time.monotonic()
            while time.monotonic() - t0 < BRIDGE_LISTEN and not heard:
                heard = self.port.read(4)       # one greeting at most: start() takes the next
            if not heard:
                try:
                    self.hello(retries=2)       # a lost reply would leave start() waiting for a greeting that never comes
                    self.log("the second receiver's stub from an earlier run answers: using it")
                    return True
                except DumpError:
                    pass
        self.start(wait, stub, load, board=board)
        return False

    def bridge_exit(self):
        """End A's bridge (docs/spec/rx2-link.md 4.1): the exit sequence alone, with quiet before and after, so A sees it
        as a burst of its own. A restarts at once instead of 10 s after our last byte. Whatever B was doing stops
        reaching the cable."""
        self.exit_burst()
        self.log("bridge ended: A restarts")

    def pass_start(self, board, wait, stub=None, load=LOAD_ADDR):
        """A second SoC (board: its id, a part_of board with [flash.stub] bridge) through the stub running on the main SoC
        on this port (PASS, op 0F; docs/spec/rx2-link.md 4.2): the main SoC's UART to it gets its pins, the stub passes the
        cable through, and the rx2 STUB frame sends the second SoC's RadioFoundry to its BL2, which takes a stub
        as the boot ROM would. A second SoC still in a stub from an earlier run is silent and answers HELLO: it is used
        as it is. Returns True when it attached. pass_exit() gives the cable back to the main SoC's stub."""
        self.pass_open(board)
        self.port.write(rx2_frame(RX2_STUB, 0, RX2_STUB_MAGIC.to_bytes(4, "little")))
        self.set_timeout(0.05)
        heard, t0 = b"", time.monotonic()
        while time.monotonic() - t0 < BRIDGE_LISTEN and not heard:
            heard = self.port.read(4)           # one greeting at most: start() takes the next
        if not heard:
            try:
                self.hello(retries=2)           # a lost reply would leave start() waiting for a greeting that never comes
            except DumpError:
                pass
            else:
                self.check_second(board)
                self.log("the second SoC's stub from an earlier run answers: using it")
                return True
            stub = univ_for_board(stub_univ_image(), C7_BOARDS[board]) if stub is None else stub
            if self.took_answer(stub, load):
                self.log("the second SoC's BL2 still waits for the stub from an earlier run")
                self.start(wait, stub, load, board=board, taken=True)
                self.check_second(board)
                return False
        self.start(wait, stub, load, board=board)
        self.check_second(board)
        return False

    def pass_open(self, board):
        """PASS alone: the cable reaches the second SoC, which gets nothing yet"""
        via = C7_BOARDS[board]["bridge"]
        self.main_state = (self.profile, self.configured)   # the main SoC's stub keeps its CONFIG through PASS
        hz = self.timer_hz()                    # for every pass: a kept one could be wrong
        rate = whole_rate(hz, self.port.baudrate)
        addr, bits = via["mux"]
        v = int.from_bytes(self.peek(addr, 4), "little")
        if v & bits != bits:
            self.poke(addr, (v | bits).to_bytes(4, "little"))
        self.passing = True                     # a lost reply may still have started it: the exit sequence ends it
        try:
            # no retry: once the stub passes, a second request would go to the other SoC
            self.request(OP_PASS, via["uart"].to_bytes(4, "big") + PASS_IDLE_MS.to_bytes(4, "big")
                         + PASS_GUARD_MS.to_bytes(4, "big"), retries=0)
        except StatusError as e:
            self.passing = False
            raise DumpError("the main SoC's stub refused PASS (status 0x%02X): it needs stub protocol 8, at its home rate"
                            % e.status)
        self.log("the main SoC's stub passes the cable to the second SoC")
        self.pass_home = None
        self.pass_pace = int((rate or self.port.baudrate) * PASS_PACE)
        if rate and abs(rate - self.port.baudrate) > self.port.baudrate * PASS_RATE_SLACK:
            self.pass_home = self.port.baudrate
            self.port.baudrate = rate
            self.log("the cable runs at %d baud while it passes (the UARTs' rate at %.1f MHz)" % (rate, hz / 1e6))

    def second_in_loader(self, board):
        """Whether the second SoC waits in a loader (its BL2 greets, or a stub answers), so its installation did not end.
        Only a HELLO goes to it, nothing that would take it out of its firmware. False too when the main SoC's stub
        can't pass the cable now (an older one, or a raised rate)"""
        try:
            self.pass_open(board)
        except DumpError:
            if not self.passing:
                return False
        try:
            self.set_timeout(0.05)
            heard, t0 = b"", time.monotonic()
            while time.monotonic() - t0 < BRIDGE_LISTEN and ROM_HELLO not in heard:
                heard += self.port.read(4)
            if ROM_HELLO in heard:
                return True
            self.hello(retries=1)
            return self.stub_uart() == C7_BOARDS[board]["uart"] or self.stub_uart() == 0
        except DumpError:
            return False
        finally:
            if not self.pass_exit():
                raise DumpError("the main SoC's stub did not come back after PASS: power-cycle the radio")

    def took_answer(self, stub, load):
        """Whether the second SoC's BL2 took the answer in an earlier run whose load then broke off: it waits for blocks
        and greets no more, and acknowledges block 0 of the stub. A block only goes to RAM."""
        frame = rom_cmd(0x18, load.to_bytes(4, "big") + b"\x00\x00\x00\x40" + stub[:BLOCK])
        for _ in range(2):
            self.flush_input()
            self.send(frame)
            if self.rom_ack(frame, 0.5)[0]:
                return True
        return False

    def stub_uart(self):
        """The UART in the settings block of the stub that answers (0: any, before CONFIG), or None for an older stub"""
        block = self.peek(self.v6["run"] + 0x80, UCFG_UART - 0x80 + 4) if self.v6 else b""
        return int.from_bytes(block[UCFG_UART - 0x80:], "little") if block[:4] == b"UCFG" else None

    def end_left_pass(self):
        """The main SoC's stub may still pass the cable from a run that broke off, and the second SoC's BL2 then offers
        what the main SoC's boot ROM offers at power-on. The exit sequence ends that: True when the main SoC's stub
        answers now. The pass has no time limit and the sequence can be lost, so it goes out a few times"""
        for _ in range(PASS_EXIT_TRIES):
            self.exit_burst()
            try:
                self.drain(0.3)
                self.hello()
                if self.stub_uart() in (0, None, *CABLE_UARTS):   # the second SoC's stub may answer through a pass still on
                    return True
            except DumpError:
                pass
        return False

    def check_second(self, board):
        """The stub that answers must run on the second SoC: its settings block names the UART it listens on"""
        if self.stub_uart() != C7_BOARDS[board]["uart"]:
            raise DumpError("the stub that answers does not run on the radio's second SoC: nothing was written. Switch the "
                            "radio off and on, then try again")

    def pass_exit(self):
        """Give the cable back to the main SoC's stub (stub/PROTOCOL.md, pass-through): the exit sequence alone, quiet
        before and after. The stub sends what the second SoC still had, then 05 + why, and answers again. Then this side
        talks to it: its HELLO, and the profile it had before PASS. True when it answered."""
        self.passing = False
        self.exit_burst()
        if getattr(self, "pass_home", None):    # A's stub at home takes the cable's nominal rate as before
            self.port.baudrate, self.pass_home = self.pass_home, None
        want = bytes([0x02, OK, 0x00, 0x01, 0x01, 0x03, 0x01])     # 05, why 1: the exit sequence
        buf, end = b"", time.monotonic() + 1.5
        while want not in buf and time.monotonic() < end:
            buf = (buf + self.read_exact(1, 0.05))[-256:]
        if want not in buf and not self.end_left_pass():
            self.log("the main SoC's stub did not confirm the end of PASS")
            return False
        self.hello(retries=2)
        self.profile, self.configured = getattr(self, "main_state", (GENERIC, None))
        self.log("the cable is back on the main SoC's stub")
        return True

    def exit_burst(self):
        """The exit sequence as a burst of its own: what is still on its way goes first, then quiet, the 4 bytes, quiet."""
        try:
            self.port.flush()                   # what is still on its way to B goes first
        except (OSError, AttributeError):
            pass
        time.sleep(BRIDGE_QUIET)
        self.port.write(BRIDGE_EXIT)
        try:
            self.port.flush()
        except (OSError, AttributeError):
            pass
        time.sleep(BRIDGE_QUIET)

    def send_noreply(self, op, payload=b""):
        """A request the radio will not answer because it is about to reset or jump away. Waits until the bytes have
        left: the caller often exits next, and closing the port drops what the USB-serial adapter still holds (a GD-88
        never got `--boot reset`)."""
        self.flush_input()
        frame = bytes([0x02, op, len(payload) >> 8, len(payload) & 0xFF, sum8(payload), 0x03]) + payload
        self.send(frame)
        self.port.flush()                       # nothing comes back to wait on: without this the program could exit and
        time.sleep(0.05 + len(frame) * 10 / self.rate())    # close the port before the frame left (the reset never ran)

    def reset_chip(self):
        """Soft-reset the SoC (hardware-dm32.md 1.1: XIP quad off and the reset divider, then SYS_SOFT_RSTN = 0). The boot
        ROM runs again, offers its serial window briefly, then starts the firmware from flash: the same as a power cycle
        without the cycle. The soft reset keeps the divider, and the ROM can't read flash at RadioFoundry's divider 2. The watchdog
        goes off first: RadioFoundry leaves it running while the stub feeds it, a soft reset may keep it, and the bootloader never
        feeds it (its update mode waits for the PC). RadioFoundry starts it again. The restart-cause mark goes first, so RadioFoundry
        reports a software restart (it counts only when the memory was kept: a stub loaded at power-on leaves it)."""
        self.poke(CRASH_SOFT_MARK, CRASH_BOOT_SOFT.to_bytes(4, "little"))
        self.poke(WDT_LOCK, WDT_KEY.to_bytes(4, "little"))
        self.poke(WDT_EN, (0).to_bytes(4, "little"))
        self.poke(WDT_LOCK, (0).to_bytes(4, "little"))
        self.poke(QUAD_ENABLE, (0).to_bytes(4, "little"))
        self.poke(LCSFC_BAUDR, (4).to_bytes(4, "little"))
        self.send_noreply(0x03, SYS_SOFT_RSTN.to_bytes(4, "big") + (0).to_bytes(4, "little"))

    def jump(self, addr):
        """Call/jump to `addr` (op CALL); no reply is expected if it never returns."""
        self.send_noreply(0x04, addr.to_bytes(4, "big") + bytes(16))

    def peek(self, addr, n):
        return self.request(0x02, addr.to_bytes(4, "big") + n.to_bytes(2, "big"))

    def poke(self, addr, data):
        self.request(0x03, addr.to_bytes(4, "big") + bytes(data))

    def spi(self, base, tx, rx_len, ser=True, cs=None, retries=None):
        flags = (1 if ser else 0) | (2 if cs is not None else 0)
        payload = (base.to_bytes(4, "big") + bytes([flags, cs or 0]) + len(tx).to_bytes(2, "big")
                   + rx_len.to_bytes(2, "big") + bytes(tx))
        r = self.request(0x05, payload, retries)
        if len(r) != rx_len:
            raise DumpError("SPI reply is %d bytes, wanted %d" % (len(r), rx_len))
        return r

    # ---- flash
    def jedec(self, mem):
        base, ser, cs, _, _ = MEM[mem]
        if mem == "nand":                       # 0x9F, a dummy byte, then maker and device (hardware-db25d.md 6.5)
            return self.spi(base, b"\x9F\x00", 2, ser, cs)
        return self.spi(base, b"\x9F", 3, ser, cs)

    def read_flash(self, mem, addr, n):
        base, ser, cs, _, _ = MEM[mem]
        return self.spi(base, bytes([0x03, addr >> 16 & 0xFF, addr >> 8 & 0xFF, addr & 0xFF]), n, ser, cs)

    # ---- flash writes (generic SPI ops: write enable 06, status 05, sector erase 20, page program 02)
    def _status(self, mem):
        base, ser, cs, _, _ = MEM[mem]
        return self.spi(base, b"\x05", 1, ser, cs)[0]

    def _wait_ready(self, mem, what, timeout):
        end = time.monotonic() + timeout
        while True:
            st = self._status(mem)
            if not st & 1:
                return st
            if time.monotonic() > end:
                raise DumpError("%s: flash still busy after %.1f s (status 0x%02X)" % (what, timeout, st))

    def _write_cmd(self, mem, tx, what, timeout):
        self._guard(mem, tx)
        base, ser, cs, _, _ = MEM[mem]
        self.spi(base, b"\x06", 0, ser, cs)                     # write enable
        if not self._status(mem) & 2:
            raise DumpError("%s: write enable did not stick (status 0x%02X): chip write-protected?" % (what, self._status(mem)))
        self.spi(base, tx, 0, ser, cs)
        self._wait_ready(mem, what, timeout)

    def _guard(self, mem, tx):
        """The last check before a flash command goes out, whoever built it: a sector erase (0x20) or page program
        (0x02) must miss the board's protected regions, a chip erase (0x60, 0xC7) is refused on a memory that has any,
        and a 64 KB or 32 KB block erase (0xD8, 0x52) is checked over its block. Nothing here sends the last three."""
        op = tx[0]
        pm = PROTECT_MEM[mem]
        try:
            if op in (0x60, 0xC7):
                protect.check_whole(self.profile, pm)
            elif op in (0x20, 0x52, 0xD8, 0x02) and len(tx) >= 4:
                a = int.from_bytes(tx[1:4], "big")
                n = {0x20: SECTOR, 0x52: 0x8000, 0xD8: 0x10000}.get(op, len(tx) - 4)
                a -= a % n if op != 0x02 else 0
                protect.check(self.profile, pm, a, a + max(n, 1), "erase" if op != 0x02 else "program")
        except protect.ProtectedError as e:
            raise DumpError(str(e))

    def check_write_range(self, mem, start, end, app=False, rom_flag=False):
        """Refuse a write or erase of [start, end) before anything is sent: whole sectors, never the NAND, only the
        allowed regions, and never a protected region of the board the stub is configured for (board.toml
        [[flash.protect]], rfoundry/protect.py)."""
        if start % SECTOR or end % SECTOR or start >= end:
            raise Refusal("writes are whole 4 KB sectors")
        try:
            protect.check(self.profile, PROTECT_MEM[mem], start, end)
        except protect.ProtectedError as e:
            raise Refusal(str(e))
        if mem == "nand":
            raise Refusal("the NAND is read only here")
        ok = self.write_ok(mem) + ([(APP_START, APP_END)] if app and mem == "progmem" else [])
        ok += [(0, SECTOR)] if rom_flag and mem == "progmem" else []
        if not any(a <= start and end <= b for a, b in ok):
            raise Refusal("%s 0x%X-0x%X is outside the allowed write regions: %s" %
                            (MEM[mem][4], start, end, ", ".join("0x%X-0x%X" % r for r in self.write_ok(mem))
                             or "none for the %s (board.toml [flash.stub] write_test)" % self.profile["name"]))

    def write_ok(self, mem):
        """The regions a write or erase may touch besides the application: the program flash's test sectors, and the data
        flash's the board profile names (none on a radio without one)."""
        if mem == "q128":
            wt = self.profile.get("write_test")
            return [tuple(wt)] if wt is not None else []
        return list(WRITE_OK.get(mem, []))

    def erase_sectors(self, mem, start, end):
        self.check_writable()
        self.check_write_range(mem, start, end)
        self.check_id(mem, end)
        for a in range(start, end, SECTOR):
            if self.sector_op:
                self.write_sector(mem, a, None)
            else:
                self._write_cmd(mem, bytes([0x20, a >> 16 & 0xFF, a >> 8 & 0xFF, a & 0xFF]), "erase 0x%X" % a, 3.0)

    def write_sector(self, mem, a, sec):
        """Erase the sector at `a` and program `sec` (4096 bytes, None = leave it erased) into it. A protocol 7 stub does all
        of it in one request (op 0E) and replies with the CRC-32 it reads back; an older one takes write enable, status,
        command and busy polls as separate SPI requests, four or more per page. Returns the radio's CRC of the sector, or
        None when only the final verify will tell. The caller has checked the range."""
        if not self.sector_op:
            self._write_cmd(mem, bytes([0x20, a >> 16 & 0xFF, a >> 8 & 0xFF, a & 0xFF]), "erase 0x%X" % a, 3.0)
            for p in range(0, SECTOR, PAGE) if sec else ():
                page = sec[p:p + PAGE]
                if page != b"\xff" * PAGE:
                    q = a + p
                    self._write_cmd(mem, bytes([0x02, q >> 16 & 0xFF, q >> 8 & 0xFF, q & 0xFF]) + page, "program 0x%X" % q, 1.0)
            return None
        base, ser, cs, _, _ = MEM[mem]
        flags = (1 if ser else 0) | (2 if cs is not None else 0)
        payload = base.to_bytes(4, "big") + bytes([flags, cs or 0]) + a.to_bytes(4, "big") + (bytes(sec) if sec else b"")
        try:                                    # the frame's time on the wire, then erase and program (worst case about 2 s)
            r = self.request(0x0E, payload, timeout=4.0 + len(payload) * 10 / (getattr(self.port, "baudrate", 0) or 115200))
        except DumpError as e:
            if "status 0x%02X" % NOWEL in str(e):
                raise DumpError("write 0x%X: write enable did not stick: chip write-protected?" % a)
            if "status 0x%02X" % SPITIMEOUT in str(e):
                raise DumpError("write 0x%X: the flash stayed busy past its erase or program time" % a)
            raise
        if len(r) != 4:
            raise DumpError("write 0x%X: reply is %d bytes, wanted 4" % (a, len(r)))
        return int.from_bytes(r, "big")

    def write_sectors(self, mem, data, start, todo, progress=None):
        """Write the sectors at the addresses `todo` from `data` (which starts at `start`). Each is checked against the
        radio's read-back CRC at once where the stub sends one, and written again up to 3 times."""
        for n, a in enumerate(todo):
            if progress:
                progress(n, len(todo))
            sec = data[a - start:a - start + SECTOR]
            want = zlib.crc32(sec) & 0xFFFFFFFF
            for attempt in range(1, 4):
                crc = self.write_sector(mem, a, None if sec == b"\xff" * SECTOR else sec)
                if crc is None or crc == want:
                    break
                self.retried += 1
                if attempt == 3:
                    raise DumpError("0x%X: the sector reads back wrong after 3 writes" % a)
                self.log("0x%X: read back differs, writing it again (%d of 3)" % (a, attempt))

    def write_image(self, image, progress=None, replace_stage=False):
        """Program an RadioFoundry application image into the program flash at 0xC000 (where it is linked to run): only the 4 KB
        sectors whose CRC differs from the flash are erased and written, then everything is verified by CRC. The
        bootloader below 0xC000 is never touched. Returns (sectors written, sectors left alone)."""
        mem = "progmem"
        image = bytes(image)
        end = APP_START + (len(image) + SECTOR - 1) // SECTOR * SECTOR
        if not image or end > APP_END:
            raise Refusal("image is %d bytes: it must fit 0x%X-0x%X of the program flash" % (len(image), APP_START, APP_END))
        if image[:4] == b"\x00" * 4 or len(set(image[:64])) < 2:
            raise Refusal("this does not look like an application image (starts with %s)" % image[:8].hex())
        padded = image + b"\xff" * (end - APP_START - len(image))
        self.read_state()                       # first, before any step that can fail: an earlier install that stopped
        self.check_writable()
        self.check_write_range(mem, APP_START, end, app=True)
        self.check_id(mem)
        # The application alone over a BL2 leaves the radio in its update loader (white screen, red LED). The
        # board says whether it has one: the flash can't, an install that stopped leaves the start sector blank, and a
        # radio without a BL2 can hold the same first word. Only an unknown radio falls back to the flash word
        profile = self.profile or GENERIC
        stage = profile.get("bl2")
        head = stage[1] if stage else STAGE_MAGIC
        if (not replace_stage and image[:len(head)] != head
                and (stage or (not profile.get("id") and self.read_flash(mem, APP_START, 4) == STAGE_MAGIC))):
            raise Refusal("this radio starts with RadioFoundry's BL2 at 0x%X and the image does not: write the "
                            "install image (rfoundry_<board>_install.bin), not the application alone" % APP_START)
        todo = self.verify(mem, padded, APP_START)
        flag = self.rom_flag_wanted()           # its write range checked here, before the link check and any erase
        if (todo or flag) and APP_START not in todo:
            todo.insert(0, APP_START)           # the start sector goes blank first and comes back last (below)
        if todo and not self.link_checked:
            self.check_link()                   # nothing erased yet: a link that damages frames stops here
            self.link_checked = True
        if todo:
            # The application's start sector is erased first and written last, after the boot ROM's flag and after
            # every other sector verified, and its first page goes in last of all: until then the radio has no start
            # address (app_committed reads the first page from the flash) rather than an old one over half-new code,
            # a flag naming an entry not yet written, or a commit over a sector that went in wrong
            blank = self.read_sums_blank(mem, APP_START)
            self.flash_touched = self.run_wrote = True      # right before the first erase
            if not blank:
                self.write_sector(mem, APP_START, None)
            rest = [a for a in todo if a != APP_START]
            total = len(todo) + bool(flag)      # every sector this run writes, the flag and the start sector included
            self.write_sectors(mem, padded, APP_START, rest, progress and (lambda n, _: progress(n, total)))
            if flag:
                if progress:
                    progress(len(rest), total)
                self.write_rom_flag(flag)
            # A stub that sends no CRC per sector (protocol 6) is checked here, before the commit
            bad = [a for a in self.verify(mem, padded, APP_START) if a != APP_START]
            if bad:
                raise DumpError("verify after write: sectors differ at %s" % ", ".join("0x%X" % x for x in bad))
            if progress:
                progress(total - 1, total)
            self.write_start_sector(mem, padded[:SECTOR])
            if progress:
                progress(total, total)
            self.flag_plan = None
            self.flash_touched = False          # the commit (and the flag) written and verified: complete again
        return len(todo) + bool(flag), (end - APP_START) // SECTOR - len(todo)

    def write_start_sector(self, mem, sec):
        """The application's start sector, written blank first (the caller erased it): all but its first page, then
        the first page alone (page program 02, no erase), then the whole sector checked by CRC. A stop at any point
        before the last page leaves the first page blank, which app_committed reads as not committed. The rest is
        checked before the first page goes in: a commit mark over a body that went in wrong would read committed"""
        head = sec[:PAGE]
        rest = b"\xff" * PAGE + sec[PAGE:]
        want = zlib.crc32(sec) & 0xFFFFFFFF
        for attempt in range(1, 4):
            crc = self.write_sector(mem, APP_START, None if rest == b"\xff" * SECTOR else rest)
            if crc is None:
                crc = self.sums(mem, APP_START, 1)[0][0]
            if crc == zlib.crc32(rest) & 0xFFFFFFFF:     # else the first page stays blank and the sector goes again
                if head != b"\xff" * PAGE:
                    self._write_cmd(mem, bytes([0x02, APP_START >> 16 & 0xFF, APP_START >> 8 & 0xFF, APP_START & 0xFF]) + head,
                                    "program 0x%X" % APP_START, 1.0)
                    crc = self.sums(mem, APP_START, 1)[0][0]
                if crc == want:
                    return
            self.retried += 1
            if attempt == 3:
                raise DumpError("0x%X: the start sector reads back wrong after 3 writes" % APP_START)
            self.log("0x%X: read back differs, writing the start sector again (%d of 3)" % (APP_START, attempt))

    def read_sums_blank(self, mem, a):
        return self.sums(mem, a, 1)[0][1]

    UNCOMMITTED = "the application's first page reads blank"

    def read_commit_page(self):
        """The application's first page, the last part of an install written (write_start_sector)"""
        return bytes(self.read_flash("progmem", APP_START, PAGE))

    def app_committed(self):
        """The application's first page holds something: an install that stopped part way leaves it blank
        (write_image writes it last, after every other sector verified and the boot ROM's flag), and so does a radio
        whose application was erased. The HR_C7000 application has no vector table to check (its first bytes are
        code), so the page written last is the mark. On a board the boot ROM starts directly the flag sector must hold
        a flag naming some entry: the original firmware's counts too (a radio never installed, or restored). Only
        write_image wants RadioFoundry's entry, and checks the flag it wrote"""
        if self.read_commit_page() == b"\xff" * PAGE:
            return False
        if (self.profile or {}).get("rom_entry") is None:
            return True
        head = bytes(self.read_flash("progmem", 0, 8))
        return head[:4] == ROM_FLAG and head[4:8] != b"\xff" * 4

    def read_state(self):
        """The one "may be incomplete" fact (may_be_incomplete), read from the radio before any step of a write that
        can fail. A read that fails leaves the fact as it was: only an erase of ours makes a radio maybe incomplete"""
        self.flash_touched = not self.app_committed()

    def may_be_incomplete(self):
        """The radio may have no complete firmware: it read uncommitted when last read (read_state), or an erase went
        out since. Every message and every way out of the loader decides from this"""
        return self.flash_touched

    def leave_loader(self, jump=None):
        """The one way out of the loader into the firmware (--boot reset or jump:ADDR into the program flash, a
        restart after an install or a refusal): the radio is read first and left only when its firmware is complete. A
        read that fails stops it too (fails closed): the restart would leave the radio without firmware and the loader
        gone. That read's failure leaves the fact as it was: a verified install whose restart lost the link is still
        complete. A jump into RAM has nothing to do with the flash and goes out as it is. reset_sent: the reset or
        jump went out (restart_after_install)"""
        self.reset_sent = False
        if jump is not None and not XIP_LO <= jump < XIP_HI:
            self.reset_sent = True
            self.jump(jump)
            return
        if not self.app_committed():
            self.flash_touched = True
        if self.may_be_incomplete():
            raise Refusal(NO_RESET_TEXT % self.UNCOMMITTED)
        self.reset_sent = True
        if jump is None:
            self.reset_chip()
        else:
            self.jump(jump)

    def restart_firmware(self):
        """--boot reset (leave_loader)"""
        self.leave_loader()

    def rom_flag_wanted(self):
        """On a board the boot ROM starts directly (profile rom_entry), the flag sector at flash 0 as it must be to
        name the application's entry, or None when it already does (or the board has none). The rest of the sector
        is kept; a sector without the flag gets the flag, the entry and 0xFF"""
        entry = (self.profile or {}).get("rom_entry")
        if entry is None:
            return None
        if self.flag_plan and self.flag_plan[0] == entry:
            # a rerun keeps the first plan's sector: a drop between its erase and its program left it blank
            want = self.flag_plan[1]
        else:
            cur = b"".join(bytes(self.read_flash("progmem", a, CHUNK)) for a in range(0, SECTOR, CHUNK))
            want = ROM_FLAG + entry.to_bytes(4, "little") + (cur[8:] if cur[:4] == ROM_FLAG else b"\xff" * (SECTOR - 8))
            if cur == want:
                return None
            self.flag_plan = (entry, want)
        if not self.verify("progmem", want, 0):
            return None
        self.check_write_range("progmem", 0, SECTOR, rom_flag=True)     # refused before the link check and any erase
        return want

    def write_rom_flag(self, want):
        """Write the flag sector rom_flag_wanted gave: before the application's start sector, which comes back last,
        so a radio whose flag names the entry and start sector holds something has both in place"""
        mem = "progmem"
        self.write_sectors(mem, want, 0, [0])
        if self.verify(mem, want, 0):
            raise DumpError("verify after write: the boot ROM flag sector differs")
        self.log("boot ROM flag at 0 now names 0x%08X" % int.from_bytes(want[4:8], "little"))

    def write_flash(self, mem, start, data):
        """Erase and program whole sectors at `start`, then check by CRC against the radio's own read of them."""
        end = start + len(data)
        self.check_writable()
        self.check_write_range(mem, start, end)
        self.check_id(mem, end)
        self.write_sectors(mem, data, start, range(start, end, SECTOR))
        bad = self.verify(mem, data, start)
        if bad:
            raise DumpError("verify after write: sectors differ at %s" % ", ".join("0x%X" % x for x in bad))

    def sums(self, mem, addr, count):
        """[(crc32, blank)] for `count` sectors from addr, computed by the radio."""
        base, ser, cs, _, _ = MEM[mem]
        flags = self.mem_flags(mem)
        payload = (base.to_bytes(4, "big") + bytes([flags, cs or 0]) + addr.to_bytes(4, "big")
                   + count.to_bytes(2, "big"))
        r = self.request(0x07, payload, timeout=1.0 + count * 0.15)
        if len(r) != count * 5:
            raise DumpError("sector sums reply is %d bytes, wanted %d" % (len(r), count * 5))
        return [(int.from_bytes(r[i * 5:i * 5 + 4], "big"), r[i * 5 + 4] == 1) for i in range(count)]

    def set_baud(self, baud, window=4.0, tries=None):
        """Ask the stub to switch its UART to `baud`, prove the new rate with full-size reads, then confirm. Provisional on
        the radio's side: unless the confirm arrives inside `window` seconds it goes back to the old rate by itself, and
        this side goes back too. Returns True if the new rate is now in force, False (still at the old rate) if not."""
        self.switching = True
        try:
            return self._set_baud(baud, window, PROOF_ROUNDS if tries is None else tries)
        finally:
            self.switching = False

    def _set_baud(self, baud, window, tries):
        old = self.rate()
        hz = self.uart_hz or self.timer_hz()
        if self.sector_op:                      # the proof is full frames both ways (prove_link), and the window is also
            window = max(LINK_WINDOW, 2.5 * tries * (SECTOR + CHUNK + 40) * 10 / baud + 0.5)     # the stub's quiet limit
        else:                                   # older stubs: about 9 * tries full-size reads, with room to spare
            window = max(window, 2 * 9 * tries * (CHUNK + 20) * 10 / baud + 1.0)
        try:
            reply = self.request(0x0B, baud.to_bytes(4, "big") + int(window * hz).to_bytes(4, "big"), retries=0)
        except DumpError as e:
            self.log("%d baud not offered by the stub (%s)" % (baud, e))
            return False
        actual = int.from_bytes(reply, "big")
        t0 = time.monotonic()
        ok = False
        try:
            self.set_timeout(0.02)
            self.port.flush()
            self.port.baudrate = actual
            time.sleep(0.05)
            self.flush_input()
            ref = None
            if self.sector_op:
                self.prove_link(tries)
            for _ in range(0 if self.sector_op else tries):
                self.hello()
                for _ in range(8):            # a sustained stretch of full frames: a marginal link shows up here, not in one frame
                    got = self.peek(self.stub_base, CHUNK)
                    if got != (ref or got):
                        raise DumpError("read-back differs")
                    ref = got
                got = self.peek(self.stub_base, CHUNK)    # the stub's own first bytes: same every time, and a full-size frame
                ref = got if ref is None else ref
                if got != ref or (self.stub_head and got[:len(self.stub_head)] != self.stub_head):
                    raise DumpError("read-back differs")
            self.request(0x0C, retries=3)
            ok = True
            if self.home_baud is None:
                self.home_baud = old
            self.link_window = window
            self.link_score = 0
        except (DumpError, ValueError, OSError) as e:
            self.log("%d baud failed (%s); going back to %d" % (actual, e, old))
        if not ok:
            self.bad_rates.add(actual)
            try:
                self.port.baudrate = old
            except (ValueError, OSError):
                pass
            time.sleep(max(0.0, window + 0.3 - (time.monotonic() - t0)))      # the stub reverts when its window ends
            self.flush_input()
            try:
                self.hello()
            except DumpError:
                if self.home_baud is None or old == self.home_baud:
                    raise
                self.switching = False          # back at a raised rate that no longer answers: go home by silence
                self.fall_back("no answer after a failed try")
            return False
        self.log("serial now %d baud" % actual)
        return True

    def probe_len(self):
        """The payload of check_link's frames to the radio: a WRITE's on a protocol 7 stub, else the longest it takes"""
        return SECTOR + 10 if self.sector_op else self.max_payload

    @staticmethod
    def probe_payload(n):
        """n bytes for op 0E with a flag no stub takes (0x80): refused with BADOP once its checksum checked out, so
        nothing is written (check_link, prove_link)"""
        return bytes(4) + b"\x80\x00" + bytes(4) + os.urandom(n - 10)

    def link_blocks(self, count):
        """check_link's read: `count` sectors of the bootloader area below APP_START (never erased, so full sectors on a
        rerun too; sector 0, a boot ROM flag on some boards, left out) streamed (op 09), each checked against the radio's
        CRC (FrameError if one doesn't match). Yields the bytes each took on the cable."""
        for crc, method, data in self.sectors("progmem", LINK_READ_AT, min(count, (APP_START - LINK_READ_AT) // SECTOR),
                                              compress=False):
            if self.unpack(crc, method, data) is None:
                raise FrameError("a sector does not match the radio's CRC")
            yield len(data) + 13

    def check_link(self):
        """Before an install's first erase: full-size frames to the radio (op 0E with a flag no stub takes, refused with
        BADOP once its checksum checked out: nothing is written) and streamed reads back, each checked by CRC, until
        LINK_CHECK_BYTES have moved or LINK_CHECK_S have passed. A damaged frame, a CRC that doesn't match or more than
        LINK_CHECK_LOST lost replies (damaged frames too on the radio's own USB port) raise LinkError, with the radio as
        it was. At a raised rate the check runs once more at the home rate first."""
        try:
            self._check_link()
        except (LinkError, LinkLost) as e:      # a rerun on a radio that may be incomplete: as tolerant as the first
            if not self.raised():
                raise
            self.fall_back(getattr(e, "why", str(e)))
            self._check_link()

    def _check_link(self):
        t0 = time.monotonic()
        moved = rounds = lost = 0
        n = self.probe_len()

        def bad(why, damaged):
            nonlocal lost
            self.retried += 1
            if (damaged and not self.own_usb) or lost >= LINK_CHECK_LOST:
                try:
                    self.drain(0.3)     # the rest of a streamed read (3 s at 115200 baud), or it hides the next replies
                except (DumpError, OSError):
                    pass                # the fault found is the one to report
                why = "the cable or USB link to the radio is unreliable (%s, after %d KB)" % (why, moved // 1024)
                if self.may_be_incomplete():        # keep_installing says what that means: never "nothing was erased"
                    raise LinkLost(why)
                advice = "Turn the radio off and on, or use another USB port" if self.own_usb else \
                    CABLE_ADVICE + ", or try another USB port"
                e = LinkError("%s: nothing was erased or written, so the radio keeps its firmware. %s. Then run the "
                              "same command again" % (why, advice))
                e.why = why
                raise e
            lost += 1
            self.log("link check: %s, once more" % why)
            self.drain(0.3)

        while not rounds or ((rounds < LINK_CHECK_ROUNDS or moved < LINK_CHECK_BYTES)
                             and time.monotonic() - t0 < LINK_CHECK_S):
            rounds += 1
            for _ in range(4):
                status, body = self.exchange(0x0E, self.probe_payload(n), 2.0)
                if status == BADOP:
                    moved += n + 12
                elif status is None:
                    bad(body, body != "no or malformed reply header")
                else:
                    raise DumpError("the loader answered the link check with status 0x%02X%s" % (
                        status, "" if self.may_be_incomplete() else ": nothing was erased or written"))
            try:
                for k in self.link_blocks(8):
                    moved += k
            except FrameError as e:
                bad(str(e), "no or malformed" not in str(e))
        self.log("link check: %d KB both ways in %.1f s, %s" % (moved // 1024, time.monotonic() - t0,
                                                                "one frame sent again" if lost else "every frame intact"))

    def reconnect(self):
        """After an install stopped mid-write: the stub still runs from RAM. Let it finish what it was doing, drop what
        came late and get a HELLO back; at a raised rate the stub goes home by itself once the link is quiet. A port
        that went away (a USB serial adapter enumerated again) is opened again through `reopen`, as the STM32F4 tool
        does, for up to RECONNECT_S."""
        time.sleep(0.3)
        try:
            if self.raised():
                self.fall_back("the install stopped")
                return
            self.drain(0.3)
            self.hello(retries=3)
            return
        except (DumpError, OSError):
            pass
        if self.reopen is None:
            self.attach()
            return
        try:
            self.port.close()
        except (OSError, AttributeError):
            pass
        end = time.monotonic() + RECONNECT_S
        while True:
            try:
                self.port = self.reopen()
                if self.home_baud and self.port.baudrate != self.home_baud:
                    self.port.baudrate = self.home_baud
                self.drain(0.3)
                self.hello(retries=1)
                self.log("the loader answers again on the port that came back")
                return
            except (DumpError, OSError):
                if time.monotonic() > end:
                    raise DumpError("the loader's port did not come back within %d s" % RECONNECT_S)
                time.sleep(0.3)

    def prove_link(self, rounds):
        """Full-size frames both ways at the new rate, each of which must arrive whole: a WRITE-size frame to the radio
        (op 0E with a flag no stub takes, so it is refused with 0B after its checksum is checked and nothing is written),
        then a full-size read of the stub's own image. A cable that manages the replies may still damage long frames
        towards the radio (seen at 276644 baud on a DM-32UV: the PEEK-only proof passed, then WRITE frames failed)."""
        ref = None
        for i in range(rounds):
            status, body = self.exchange(0x0E, self.probe_payload(SECTOR + 10), 1.0)
            if status != BADOP:
                raise DumpError("a full frame to the radio: %s" % (body if status is None else "status 0x%02X" % status))
            status, body = self.exchange(0x02, self.stub_base.to_bytes(4, "big") + CHUNK.to_bytes(2, "big"), 1.0)
            if status != OK or len(body) != CHUNK or body != (ref or body) or (self.stub_head and body[:len(self.stub_head)] != self.stub_head):
                raise DumpError("a full frame from the radio: %s" % (body if status is None else "read-back differs"))
            ref = body

    def baud_key(self):
        """The cable and the radio a remembered rate belongs to: the port's device (or URL) and the board."""
        return "%s|%s" % (getattr(self.port, "port", None) or getattr(self.port, "name", "?"), self.profile["name"])

    def baud_candidates(self):
        """Raised rates this stub can make (whole divisors of its UART clock) in FAST_MIN..FAST_MAX, fastest first."""
        hz = self.uart_hz or self.timer_hz()
        out = []
        for d in range(1, 4096):
            r = int(hz / (16 * d))
            if r < FAST_MIN:
                break
            if r <= FAST_MAX and r > self.rate() * 1.5:
                out.append(r)
        return out

    def auto_baud(self):
        """The fastest rate that proves itself, from a remembered one or by a binary search over baud_candidates (the
        failures are a cable's bandwidth edge, so above a failing rate nothing is tried). Every step falls back by
        itself; the link ends at the home rate when nothing faster holds. Protocol 7 only. Returns the rate."""
        if not self.sector_op:
            return self.rate()
        cands = [r for r in self.baud_candidates() if r not in self.bad_rates]
        if not cands:
            return self.rate()
        key = self.baud_key()
        known = recall_baud(key)
        if known == 0:
            self.log("no raised rate held on this cable lately: staying at %d baud" % self.rate())
            return self.rate()
        if known:
            near = min(cands, key=lambda r: abs(r - known))
            if abs(near - known) <= known * 0.02 and self.set_baud(near):
                return self.rate()                      # what the stub made, not this side's estimate of it
            forget_baud(key, known)
        lo, hi, best = 0, len(cands) - 1, None         # cands[lo..hi] still open; fastest first
        while lo <= hi:
            mid = (lo + hi) // 2
            if self.set_baud(cands[mid]):              # from a working raised rate a failed try comes back to it
                best = self.rate()                      # the rate the stub made
                hi = mid - 1                            # try faster
            else:
                lo = mid + 1                            # slower
        if best is None:
            remember_baud(key, None)
            return self.rate()
        if self.rate() != best and not self.set_baud(best):
            return self.rate()
        remember_baud(key, self.rate())
        return self.rate()

    def timer_hz(self):
        """The APB clock, from timer 2 (clock_mhz): sampled until it is certain, normally about 0.4 s. An error when it
        can't be measured: a UART rate from a wrong clock damages what goes through it."""
        at = []
        while True:
            sent = time.perf_counter()
            v = int.from_bytes(self.peek(TIMER2_VALUE, 4), "little")
            at.append((sent, time.perf_counter(), v))
            mhz = clock_mhz(at)
            if mhz:
                return mhz * 1000000
            if time.perf_counter() - at[0][0] > CLOCK_MOST:
                raise DumpError("the radio's clock could not be measured because this computer or the cable responds too "
                                "irregularly: close other programs, then try again")
            time.sleep(CLOCK_PAUSE)

    def setup_led(self, red=LED_RED, green=LED_GREEN, status="both"):
        """Status blink on the chosen LED(s): 500 ms per phase while waiting, 125 ms while data moves. Pin 255 = absent;
        status is "red", "green" or "both"."""
        hz = self.uart_hz
        if not hz:
            try:
                hz = self.timer_hz()
            except DumpError as e:
                self.log("%s; assuming 24 MHz for the LED" % e)
                hz = 24e6
        mask = {"red": 1, "green": 2, "both": 3, "off": 0}[status]
        self.led_per_ms = int(hz / 1000)
        self.request(0x08, bytes([red & 0xFF, green & 0xFF, mask]) + int(hz * 0.5).to_bytes(4, "big")
                     + int(hz * 0.125).to_bytes(4, "big") + self.led_per_ms.to_bytes(4, "big"))

    def led_sequence(self, steps, repeat=False, hold=False):
        """Play [(red, green, ms)] (brightness 0-255 each; PWM mixes them) on the radio by itself; it keeps playing
        after this program exits. Without repeat or hold the status blink resumes at the end; [] cancels."""
        if len(steps) > 32:
            raise DumpError("at most 32 LED steps")
        payload = bytes([(1 if repeat else 0) | (2 if hold else 0), len(steps)])
        for r, g, ms in steps:
            payload += min(int(ms), 65535).to_bytes(2, "big") + bytes([r & 0xFF, g & 0xFF])
        self.request(0x0A, payload)

    def read_frame(self, timeout):
        hdr = self.read_exact(6, timeout)
        if len(hdr) != 6 or hdr[0] != 0x02 or hdr[5] != 0x03:
            raise FrameError("no or malformed frame header")
        n = (hdr[2] << 8) | hdr[3]
        body = self.read_exact(n, 0.5 + n * 0.0002)
        if len(body) != n:
            raise FrameError("frame short (%d of %d bytes)" % (len(body), n))
        if sum8(body) != hdr[4]:
            raise FrameError("frame checksum")
        return hdr[1], body

    DRAIN_LIMIT = 8.0   # s: the longest thing a stub still sends is the rest of one read, under 6 s at 115200 baud

    def drain(self, quiet=0.4, limit=None):
        """Read and drop what the stub is still streaming, until the line has been quiet for `quiet` seconds. A line
        still not quiet after `limit` seconds (DRAIN_LIMIT) carries data nothing asked for: LineNoise, where the wait
        once never ended."""
        limit = self.DRAIN_LIMIT if limit is None else limit
        self.set_timeout(0.05)
        start = last = time.monotonic()
        got = 0
        while time.monotonic() - last < quiet:
            n = len(self.port.read(4096))
            if n:
                got += n
                last = time.monotonic()
                if last - start >= limit:
                    raise LineNoise("the line never goes quiet: %d bytes in %.0f s that nothing asked for. The programming "
                                    "cable or its adapter is at fault: unplug it from the computer, plug it back in, push "
                                    "the plug fully into the radio, or use another cable" % (got, last - start))
        self.flush_input()

    def sectors(self, mem, addr, count, compress=True):
        """Generator of (crc32, method, data) for `count` sectors from addr. The stub reads each sector, CRCs it and
        LZ4-compresses it when that is smaller (method 1; 0 raw, 2 blank), sending one frame per sector and preparing the
        next sector while the previous one is on the wire. A frame error raises FrameError; the rest of the stream
        must then be drained."""
        base, ser, cs, _, _ = MEM[mem]
        flags = self.mem_flags(mem)
        payload = (base.to_bytes(4, "big") + bytes([flags, cs or 0]) + addr.to_bytes(4, "big")
                   + bytes([count, 1 if compress else 0]))
        self.flush_input()
        self.port.write(bytes([0x02, 0x09, 0, len(payload), sum8(payload), 0x03]) + payload)
        for i in range(count):
            status, r = self.read_frame(3.0 if i == 0 else 1.5)
            if status != OK:
                if status == ECC and mem == "nand":
                    raise EccError("0x%X: the NAND's ECC fails" % (addr + i * SECTOR), status)
                raise FrameError("stub op 0x09: status 0x%02X" % status)
            if len(r) < 7 or len(r) != 7 + ((r[5] << 8) | r[6]):
                raise FrameError("sector record malformed")
            yield int.from_bytes(r[:4], "big"), r[4], r[7:]

    def unpack(self, crc, method, data):
        """The sector's 4096 bytes if they match the radio's CRC-32 of it, else None."""
        try:
            if method == 2:
                sec = b"\xff" * SECTOR
            elif method == 1:
                sec = lz4_block(data, SECTOR)
            else:
                sec = data
        except (DumpError, IndexError):
            return None
        return sec if len(sec) == SECTOR and zlib.crc32(sec) == crc else None

    def check_id(self, mem, end=None):
        """The chip answers its ID; with end (a data flash write or erase up to it), the ID's capacity holds end: a smaller
        chip wraps an address past its end to a low one, the radio's own data."""
        id_ = self.jedec(mem)
        self.log("%s JEDEC ID %s" % (MEM[mem][4], id_.hex()))
        if id_ in (b"\xff" * len(id_), b"\x00" * len(id_)):
            raise DumpError("%s does not answer the ID command (%s): chip select or pin mux wrong, nothing was dumped"
                            % (MEM[mem][4], id_.hex()))
        if end is not None and mem == "q128":
            size = jedec_size(id_)
            if size is None or end > size:
                raise DumpError("%s up to 0x%X: the chip (JEDEC %s) is %s" % (MEM[mem][4], end, id_.hex(),
                                "of unknown size" if size is None else "only 0x%X bytes" % size))

    def windows(self, mem, start, end):
        size = self.mem_size(mem)
        if not 0 <= start < end <= size:
            raise DumpError("%s range must lie within 0..0x%X" % (mem, size))
        for w in range(start // SECTOR * SECTOR, end, WINDOW * SECTOR):
            yield w, min(WINDOW, (end - w + SECTOR - 1) // SECTOR)

    def dump(self, out, mem, start, end, progress=None, compress=True):
        """The radio reads each sector, CRCs it and sends it blank (a flag), LZ4-compressed or raw; every sector must
        match the radio's CRC-32. A sector that doesn't is asked for again, uncompressed from the second try. A record
        carries no address, so one left over from a stream cut short could pass for another sector: at the end every
        sector is checked against the radio's sector CRCs (op 07) and read again until it matches. A NAND sector whose ECC
        fails is taken as the chip holds it (nand_raw), without a CRC to check it by; self.ecc lists them after the read."""
        self.check_id(mem)
        size = self.mem_size(mem)
        if not 0 <= start < end <= size:
            raise DumpError("%s range must lie within 0..0x%X" % (mem, size))
        out.seek(0)
        out.truncate(end - start)
        self.skipped = self.packed = 0
        self.wire = 0
        total = fails = 0
        sa = lo = start // SECTOR * SECTOR
        full = bytearray((end + SECTOR - 1) // SECTOR * SECTOR - lo)
        ecc = set() if mem == "nand" else None
        self.ecc = []
        want = compress
        while sa < end:
            count = min(PACK, (end - sa + SECTOR - 1) // SECTOR)
            try:
                for crc, method, data in self.sectors(mem, sa, count, want):
                    sec = self.unpack(crc, method, data)
                    if sec is None:
                        raise FrameError("0x%X: sector does not match the radio's CRC" % sa)
                    self.skipped += method == 2
                    self.packed += method == 1
                    self.wire += len(data)
                    self.put(out, full, lo, start, end, sa, sec)
                    sa += SECTOR
                    total += 1
                    fails = 0
                    self.link_score = max(0, self.link_score - 1)
                    want = compress
                    if progress and total % 64 == 0:
                        progress(sa, end)
            except EccError:
                self.drain(0.1)                     # the stub sends nothing after its error; this only makes sure
                self.put(out, full, lo, start, end, sa, self.ecc_sector(ecc, sa))
                sa += SECTOR
                total += 1
                fails = 0
                want = compress
            except FrameError as e:
                fails += 1
                self.retried += 1
                self.drain()
                if self.stream_damaged(str(e)):
                    fails = 0                       # at the home rate now: a fresh budget there
                elif fails > self.retries:
                    raise DumpError("0x%X: no clean read after %d tries (%s)" % (sa, fails, e))
                else:
                    self.log("0x%X: %s, resuming here (%d of %d)" % (sa, e, fails, self.retries))
                want = compress and fails < 2       # a second failure at the same sector: ask for it uncompressed
        for attempt in range(self.retries + 1):
            bad = self.verify(mem, bytes(full), lo, ecc)
            if not bad:
                break
            if attempt == self.retries:
                raise DumpError("0x%X: the read does not match the radio's sector CRC after %d tries" % (bad[0], attempt + 1))
            self.log("%d sector(s) read wrong (first 0x%X), reading them again" % (len(bad), bad[0]))
            self.retried += len(bad)
            for sa in bad:
                try:
                    for crc, method, data in self.sectors(mem, sa, 1, False):
                        sec = self.unpack(crc, method, data)
                        if sec is not None:
                            self.put(out, full, lo, start, end, sa, sec)
                except EccError:
                    self.drain(0.1)
                    self.put(out, full, lo, start, end, sa, self.ecc_sector(ecc, sa))
                except FrameError as e:
                    self.log("0x%X: %s" % (sa, e))
                    self.drain()
                    self.stream_damaged(str(e))
        out.flush()
        if ecc:
            self.ecc = sorted(ecc)
            self.log("%d NAND sector(s) fail the chip's ECC, kept as the chip holds them: %s"
                     % (len(self.ecc), ", ".join("0x%X" % a for a in self.ecc)))
        if total == self.skipped:
            self.log("warning: every sector was blank (0xFF)")

    def ecc_sector(self, ecc, sa):
        """A NAND sector whose ECC fails: its pages as the chip holds them, recorded in ecc."""
        sec = self.nand_raw(sa)
        ecc.add(sa)
        self.log("0x%X: the NAND's ECC can't correct this sector; kept as the chip holds it" % sa)
        return sec

    def nand_raw(self, addr):
        """The 4 KB at addr of the SPI NAND as the chip holds it, whatever its ECC says, by generic SPI requests: for each
        2 KB page a page read (0x13 and the page), the status feature (0x0F 0xC0) until it is not busy, then the cache
        (0x03, a column, a dummy byte) in halves that fit a reply: the standard SPI NAND commands, as the stub's own NAND
        reads use them. Read twice; both must be the same."""
        base, ser, cs, _, _ = MEM["nand"]

        def once():
            out = bytearray()
            for h in range(SECTOR // NAND_PAGE):
                pg = (addr + h * NAND_PAGE) // NAND_PAGE
                self.spi(base, bytes([0x13]) + pg.to_bytes(3, "big"), 0, ser, cs)
                n = 0
                while self.spi(base, b"\x0F\xC0", 1, ser, cs)[0] & 1:
                    n += 1
                    if n > 50:
                        raise DumpError("0x%X: the NAND stays busy after a page read" % addr)
                for col in range(0, NAND_PAGE, CHUNK):
                    out += self.spi(base, bytes([0x03, col >> 8, col & 0xFF, 0]), CHUNK, ser, cs)
            return bytes(out)

        for _ in range(self.retries + 1):
            a, b = once(), once()
            if a == b:
                return a
        raise DumpError("0x%X: the NAND's ECC fails here and the page reads differently each time" % addr)

    @staticmethod
    def put(out, full, lo, start, end, sa, sec):
        """A sector read at sa: into the whole-sector copy (for the final check) and the part of it in [start, end) out"""
        full[sa - lo:sa - lo + SECTOR] = sec
        a, b = max(start, sa), min(end, sa + SECTOR)
        out.seek(a - start)
        out.write(sec[a - sa:b - sa])

    def verify(self, mem, data, start=0, ecc=None):
        """Sector addresses where the flash differs from `data` (a multiple of 4096 bytes at a 4096 boundary), by
        comparing CRC-32s: no flash data crosses the cable. ecc: a NAND's sectors whose ECC fails (dump), which have no
        CRC of the radio's: a window holding one is summed sector by sector without them, and a sector that fails its
        ECC only now counts as differing (read again, it joins them). Those are also in self.ecc_failed."""
        if start % SECTOR or len(data) % SECTOR:
            raise DumpError("verify needs whole 4 KB sectors")
        self.check_id(mem)
        ecc = set() if ecc is None and mem == "nand" else ecc
        bad = []
        self.ecc_failed = []
        for w, count in self.windows(mem, start, start + len(data)):
            try:
                sums = self.sums(mem, w, count)
            except StatusError as e:
                if ecc is None or e.status != ECC:
                    raise
                sums = []
                for a in range(w, w + count * SECTOR, SECTOR):
                    if a in ecc:
                        sums.append(None)
                        continue
                    try:
                        sums.append(self.sums(mem, a, 1)[0])
                    except StatusError as e1:
                        if e1.status != ECC:
                            raise
                        self.ecc_failed.append(a)
                        sums.append((-1, False))
            for i, sum_ in enumerate(sums):
                off = w + i * SECTOR - start
                if sum_ is not None and zlib.crc32(data[off:off + SECTOR]) != sum_[0]:
                    bad.append(w + i * SECTOR)
        return bad


def _baud_cache():
    try:
        import json
        with open(BAUD_CACHE) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


BAUD_NONE_DAYS = 7                  # "nothing faster held" is believed this long, then auto searches again


def recall_baud(key):
    """The raised rate that last held for this cable and radio; 0 when none did (lately); None when not known."""
    v = _baud_cache().get(key)
    if not isinstance(v, dict) or not isinstance(v.get("rate"), int):
        return None
    if v["rate"] == 0 and time.time() - v.get("t", 0) > BAUD_NONE_DAYS * 86400:
        return None
    return v["rate"]


def remember_baud(key, rate):
    """Keep `rate` (None: nothing faster held) for the next run; a cache that can't be written is only slower."""
    import json
    d = _baud_cache()
    d[key] = {"rate": rate or 0, "t": int(time.time())}
    try:
        os.makedirs(os.path.dirname(BAUD_CACHE), exist_ok=True)
        with open(BAUD_CACHE, "w") as f:
            json.dump(d, f, indent=1, sort_keys=True)
    except OSError:
        pass


def forget_baud(key, rate):
    """A remembered rate that failed is not tried first again (auto searches next time)."""
    if recall_baud(key) == rate:
        import json
        d = _baud_cache()
        d.pop(key, None)
        try:
            with open(BAUD_CACHE, "w") as f:
                json.dump(d, f, indent=1, sort_keys=True)
        except OSError:
            pass


def fingerprint(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# --------------------------------------------------------------------------------------------------------------
# simulated radio (self-test): the ROM handshake and loader upload, then the stub's frames over two simulated flashes.
# The data flash answers only while its GPIO chip select is low, as on the radio (a read without it returns 0xFF).
# Faults: `drop` = {request number: (offset, count)} bytes removed from a reply, `flip` = request numbers with a flipped
# bit in the data, `silent` = request numbers with no reply, `misplace` = request numbers whose first sector record
# carries the next sector's data with its own CRC (as a record left over from a stream cut short would).

def lz4_encode(src, dictionary=b""):
    """A greedy LZ4 block encoder, for the simulated radio and the fast codeplug protocol's hosts (the radio's own is
    stub/lz4enc.h). With a dictionary, matches may also reach into it as if it came just before src (a patch block,
    docs/spec/cps-fast.md 3.7): each 4-byte key keeps its last few places, and the longest match among them wins."""
    dn = len(dictionary)
    buf = bytes(dictionary) + bytes(src)
    out = bytearray()
    seen = {}
    n = len(src)
    ways = 4 if dn else 1

    def ext(v):
        while v >= 255:
            out.append(255)
            v -= 255
        out.append(v)

    def remember(key, at):
        lst = seen.get(key)
        if lst is None:
            seen[key] = [at]
        else:
            lst.append(at)
            if len(lst) > ways:
                del lst[0]

    for i in range(max(0, dn - 3)):
        remember(buf[i:i + 4], i)
    ip = anchor = 0
    while n >= 13 and ip <= n - 12:
        at = dn + ip
        key = buf[at:at + 4]
        best = bref = 0
        for ref in reversed(seen.get(key, ())):
            if at - ref >= 65536:
                continue
            ml = 4
            while ip + ml < n - 5 and buf[ref + ml] == buf[at + ml]:
                ml += 1
            if ml > best:
                best, bref = ml, ref
        remember(key, at)
        if best:
            lit = ip - anchor
            out.append((min(lit, 15) << 4) | min(best - 4, 15))
            if lit >= 15:
                ext(lit - 15)
            out += src[anchor:ip]
            out += (at - bref).to_bytes(2, "little")
            if best - 4 >= 15:
                ext(best - 19)
            if dn:
                for k in range(1, best):
                    if ip + k <= n - 12:
                        remember(buf[at + k:at + k + 4], at + k)
            ip += best
            anchor = ip
            continue
        ip += 1
    lit = n - anchor
    out.append(min(lit, 15) << 4)
    if lit >= 15:
        ext(lit - 15)
    out += src[anchor:]
    return bytes(out)


def lz4_block_dict(src, size, dictionary):
    """Decode a block whose matches may reach into dictionary (lz4_encode with one): the reference for the tests"""
    dn = len(dictionary)
    full = lz4_block_any(src, size + dn, bytes(dictionary))
    return full[dn:]


def lz4_block_any(src, size, prefix):
    out = bytearray(prefix)
    i, n = 0, len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        if off == 0 or off > len(out):
            raise DumpError("corrupt LZ4 block")
        start = len(out) - off
        for k in range(ml):
            out.append(out[start + k])
    if len(out) != size:
        raise DumpError("LZ4 block decodes to %d bytes, wanted %d" % (len(out) - len(prefix), size - len(prefix)))
    return bytes(out)


class FakeRadio:
    def __init__(self, images, drop=None, flip=(), silent=(), swap=(), misplace=(), stub_len=1536, load=LOAD_ADDR,
                 rom_echo=False, rom_nak=False, rom_late=False, ecc=(), sign_off=ROM_GAVE_UP, rom_ack_high=False):
        self.images = images                # {"progmem": bytes, "q128": bytes}
        self.data_code = 0x18               # the data flash's JEDEC capacity code: 16 MB
        self.id_reads = 0                   # JEDEC ID requests answered
        self.ecc = set(ecc)                 # NAND sectors whose ECC fails: reads and sums of them answer status ECC
        self.nand_page = None               # the page a generic SPI NAND page read (0x13) put in the chip's cache
        self.ecc_reads = 0                  # sector reads (op 09) that ended in status ECC
        self.rom_echo = rom_echo            # the cable sends back every byte written while the boot ROM listens
        self.rom_nak = rom_nak              # the boot ROM answers the load with something other than its ack
        self.rom_ack_high = rom_ack_high    # its acks arrive with bit 7 set in bytes 0 and 2 (a UART 5 % fast)
        self.rom_late = rom_late            # the answer to the greeting comes too late: the ROM stops waiting
        self.rom_taken = False              # the ROM took the answer to its greeting (a second one is NAKed)
        self.drop, self.flip, self.silent, self.swap = drop or {}, set(flip), set(silent), set(swap)
        self.misplace = set(misplace)
        self.data_bytes = 0                 # flash bytes sent over the cable
        self.sectors_sent = 0
        self.pokes = []
        self.led = self.led_seq = None
        self.out = bytearray(b"\x02\x24\x00\x03" + (sign_off if rom_late else b""))
        self.inb = bytearray()
        self.loaded = bytearray()
        self.running = False
        self.requests = 0
        self.timeout = 0.02
        self.stub_len = stub_len
        self.load = load                    # where the ROM (or the DB25-D's BL2) expects the stub
        self.errors = []
        self.mem = {0x14020000: 0, 0x11000038: 0xFFFFFE07}
        self.t_hz = 24e6
        self.baudrate = self.stub_baud = 115200   # the host's setting and the stub's; the "cable" only works if they agree
        self.max_baud = None                      # the fastest rate the cable manages
        self.max_in = None                        # the fastest at which long frames to the radio still arrive whole
        self.home = self.idle = None              # protocol 7: the stub's home rate, and how long it stays away unheard
        self.last_ok = 0.0
        self.pending = None                       # (old rate, deadline) of a provisional baud change
        self.baud_log = []
        self.switch_to = None
        self.wel = False
        self.writes = []
        self.univ = None                    # a universal stub: {"run", "end", "board", "flags", "honor"} (protocol 6)
        self.write_op = False               # protocol 7: op 0E writes a whole sector
        self.bad_write = 0                  # this many of the next op 0E writes read back with a bit wrong
        self.write_status = 0               # every op 0E answers this status instead (0F protected, 0C busy), 0 = none
        self.configs = []
        self.probe_badsum = 0               # this many link check frames (op 0E, flag 80) arrive damaged: BADSUM

    def revert_check(self):
        if self.pending and time.monotonic() >= self.pending[1]:
            self.stub_baud = self.pending[0]
            self.pending = None
            self.last_ok = time.monotonic()             # the stub's quiet limit counts from the revert
            self.baud_log.append("reverted")
        if (self.write_op and self.home and not self.pending and self.stub_baud != self.home
                and time.monotonic() - self.last_ok >= self.idle):
            self.stub_baud = self.home
            self.baud_log.append("home")

    def linked(self):
        self.revert_check()
        return self.baudrate == self.stub_baud and (self.max_baud is None or self.baudrate <= self.max_baud)

    def flush(self):
        self.flushed = len(self.inb) + self.requests      # what had been written when the host last waited for it to go

    def reset_input_buffer(self):
        self.out.clear()

    def read(self, n):
        if not self.linked():
            return b""
        r = bytes(self.out[:n])
        del self.out[:n]
        if not self.out and self.switch_to:          # the BAUD reply has left at the old rate: now the stub switches
            self.stub_baud, self.switch_to = self.switch_to, None
        return r

    def write(self, b):
        if self.running and not self.linked():
            return                              # garbled on the wire: the stub sees nothing it can use
        if self.rom_echo and not self.running:
            self.out += b
        if self.running and self.max_in and self.stub_baud > self.max_in and len(b) > 1100:
            b = bytes(b[:600]) + bytes([b[600] ^ 0x20]) + bytes(b[601:])
        self.inb += b
        while self.step():
            pass

    def frame(self, status, body):
        return bytes([0x02, status, len(body) >> 8, len(body) & 0xFF, sum8(body), 0x03]) + bytes(body)

    def step(self):
        ib = self.inb
        if not self.running:
            if len(ib) < 4:
                return False
            if self.rom_late:                   # it stopped waiting: the firmware runs, and ignores all of it
                ib.clear()
                return False
            if bytes(ib[:4]) == b"\x02\x14\x00\x03":
                del ib[:4]
                if self.rom_taken:
                    self.out += ROM_NAK
                self.rom_taken = True
                return True
            op, chk = ib[1], ib[2]
            n = {0x18: 4 + 8 + BLOCK, 0x1B: 4 + 4}.get(op)
            if n is None:
                self.errors.append("unexpected %s" % bytes(ib[:8]).hex())
                ib.clear()
                return False
            if len(ib) < n:
                return False
            payload = bytes(ib[4:n])
            del ib[:n]
            if sum8(payload) != chk:
                self.errors.append("rom checksum")
                return True
            if op == 0x18:
                addr = int.from_bytes(payload[:4], "big")
                if addr != self.load + len(self.loaded) or payload[4:8] != b"\x00\x00\x00\x40":
                    self.errors.append("load block address")
                self.loaded += payload[8:]
            else:
                if int.from_bytes(payload, "big") != self.load or len(self.loaded) != self.stub_len:
                    self.errors.append("start command")
                self.running = True
            self.out += b"\x02\x0a\x00\x03" if self.rom_nak else b"\x82\x05\x80\x03" if self.rom_ack_high else ROM_ACK
            return True
        if len(ib) < 6:
            return False
        if ib[0] != 0x02:
            del ib[0]
            return True
        op, ln, chk = ib[1], (ib[2] << 8) | ib[3], ib[4]
        if len(ib) < 6 + ln:
            return False
        payload = bytes(ib[6:6 + ln])
        del ib[:6 + ln]
        if sum8(payload) != chk or (op == 0x0E and len(payload) > 4 and payload[4] == 0x80 and self.probe_badsum):
            self.probe_badsum = max(0, self.probe_badsum - (sum8(payload) == chk))
            self.out += self.frame(BADSUM, b"")
            return True
        self.requests += 1
        self.last_ok = time.monotonic()
        n = self.requests
        if n in self.silent:
            return True
        status, body = OK, b""
        if op == 0x01:
            body = b"C7STUB" + bytes([1, 1032 >> 8, 1032 & 255]) + LOAD_ADDR.to_bytes(4, "big")
            u = self.univ
            if u:
                body = (b"C7STUB" + bytes([7 if self.write_op else 6, 1032 >> 8, 1032 & 255]) + self.load.to_bytes(4, "big") + (0x0808).to_bytes(4, "big")
                        + bytes([u["board"], u["flags"]]) + u["run"].to_bytes(4, "big") + len(self.loaded).to_bytes(4, "big")
                        + (u["end"] - 0x1004).to_bytes(4, "big") + (u["end"] - 0x1000).to_bytes(4, "big")
                        + u["end"].to_bytes(4, "big") + (600).to_bytes(4, "big"))
        elif op == 0x0E and self.write_op:
            base, flags, cs, a = int.from_bytes(payload[:4], "big"), payload[4], payload[5], int.from_bytes(payload[6:10], "big")
            mem = "progmem" if base == SSI_PROG else "q128"
            if len(payload) not in (10, 10 + SECTOR) or a % SECTOR or flags & ~3:
                status = BADOP
            elif not (flags & 1 and (mem == "progmem" or (flags & 2 and cs == 18))):
                status = NOWEL                                    # nothing selected: the status reads 0xFF... or 0
            elif self.write_status:
                status = self.write_status
            else:
                img = bytearray(self.images[mem])
                img[a:a + SECTOR] = payload[10:] or b"\xff" * SECTOR
                if self.bad_write and payload[10:]:
                    self.bad_write -= 1
                    img[a + 100] ^= 0x10
                self.images[mem] = bytes(img)
                self.writes.append((mem, 0x0E, a, bool(payload[10:])))
                body = zlib.crc32(bytes(img[a:a + SECTOR])).to_bytes(4, "big")
        elif op == 0x0D and self.univ:
            if len(payload) != 16 or payload[14] > 3:
                status = BADOP
            else:
                self.configs.append(bytes(payload))
                if self.univ["honor"]:
                    self.univ["board"], self.univ["flags"] = payload[12], payload[13]
        elif op == 0x02:
            a = int.from_bytes(payload[:4], "big")
            c = int.from_bytes(payload[4:6], "big")
            if a == TIMER2_VALUE:
                self.mem[a] = (-int(time.perf_counter() * self.t_hz)) & 0xFFFFFFFF
            run = self.univ["run"] if self.univ else LOAD_ADDR
            if run <= a < run + len(self.loaded):
                body = bytes(self.loaded[a - run:a - run + c])
            else:
                body = b"".join(self.mem.get(a + i, 0).to_bytes(4, "little") for i in range(0, c, 4))[:c]
        elif op == 0x0B:
            want = int.from_bytes(payload[:4], "big")
            body = want.to_bytes(4, "big")
            self.pending = (self.stub_baud, time.monotonic() + int.from_bytes(payload[4:8], "big") / self.t_hz)
            self.home = self.home or self.stub_baud
            self.idle = int.from_bytes(payload[4:8], "big") / self.t_hz
            self.out += self.frame(OK, body)           # goes out at the old rate, then the stub switches
            self.switch_to = want
            self.baud_log.append("to %d" % want)
            return True
        elif op == 0x0C:
            self.revert_check()
            self.pending = None
            self.baud_log.append("confirmed")
        elif op == 0x07:
            base = int.from_bytes(payload[:4], "big")
            flags, cs = payload[4], payload[5]
            addr, cnt = int.from_bytes(payload[6:10], "big"), int.from_bytes(payload[10:12], "big")
            mem = "progmem" if base == SSI_PROG else "nand" if flags & NAND_FLAG else "q128"
            sel = bool(flags & 1) and (mem == "progmem" or (flags & 2 and cs == 18))
            self.nand_page = None
            for i in range(cnt):
                sec = self.images[mem][addr + i * SECTOR:addr + (i + 1) * SECTOR] if sel else b"\xff" * SECTOR
                body += zlib.crc32(sec).to_bytes(4, "big") + bytes([1 if sec == b"\xff" * SECTOR else 0])
            if mem == "nand" and sel and any(addr + i * SECTOR in self.ecc for i in range(cnt)):
                status, body = ECC, b""
        elif op == 0x03:
            a = int.from_bytes(payload[:4], "big")
            for i in range(0, len(payload) - 4, 4):
                self.mem[a + i] = int.from_bytes(payload[4 + i:8 + i], "little")
                self.pokes.append((a + i, self.mem[a + i]))
        elif op == 0x08:
            if len(payload) != 15:
                status = BADOP
            self.led = tuple(payload[:3])
            self.led_ticks = (int.from_bytes(payload[3:7], "big"), int.from_bytes(payload[7:11], "big"),
                              int.from_bytes(payload[11:15], "big"))
        elif op == 0x0A:
            if len(payload) < 2 or len(payload) != 2 + 4 * payload[1]:
                status = BADOP
            self.led_seq = (payload[0], [(int.from_bytes(payload[2 + 4 * i:4 + 4 * i], "big"), payload[4 + 4 * i], payload[5 + 4 * i])
                                         for i in range(payload[1])])
        elif op == 0x09:
            base = int.from_bytes(payload[:4], "big")
            flags, cs = payload[4], payload[5]
            addr, cnt, mode = int.from_bytes(payload[6:10], "big"), payload[10], payload[11]
            mem = "progmem" if base == SSI_PROG else "nand" if flags & NAND_FLAG else "q128"
            sel = bool(flags & 1) and (mem == "progmem" or (flags & 2 and cs == 18))
            frames = bytearray()
            self.nand_page = None
            for i in range(cnt):
                at = addr + (i + 1 if i == 0 and n in self.misplace else i) * SECTOR
                if mem == "nand" and sel and at in self.ecc:
                    frames += self.frame(ECC, b"")             # the stub stops the stream at its error
                    self.ecc_reads += 1
                    break
                sec = self.images[mem][at:at + SECTOR] if sel else b"\xff" * SECTOR
                crc = zlib.crc32(sec).to_bytes(4, "big")
                if sec == b"\xff" * SECTOR:
                    rec = crc + bytes([2, 0, 0])
                else:
                    z = lz4_encode(sec) if mode else sec
                    m = 1 if mode and len(z) < SECTOR - 16 else 0
                    z = z if m else sec
                    rec = crc + bytes([m]) + len(z).to_bytes(2, "big") + z
                    self.sectors_sent += 1
                fr = bytearray(self.frame(OK, rec))
                if i == 0 and n in self.flip:
                    fr[6 + len(rec) // 2] ^= 0x04
                if i == 0 and n in self.drop:
                    off, c = self.drop[n]
                    del fr[6 + off:6 + off + c]
                if i == 0 and n in self.swap:
                    k = next((j for j in range(7 + 5, len(rec) - 1) if rec[j] != rec[j + 1]), None)
                    if k is not None:
                        fr[6 + k], fr[7 + k] = fr[7 + k], fr[6 + k]     # frame sum unchanged, sector CRC not
                frames += fr
            self.data_bytes += len(frames)
            self.out += frames
            return True
        elif op == 0x05:
            base = int.from_bytes(payload[:4], "big")
            flags, cs = payload[4], payload[5]
            txn, rxn = int.from_bytes(payload[6:8], "big"), int.from_bytes(payload[8:10], "big")
            tx = payload[10:10 + txn]
            mem = "progmem" if base == SSI_PROG else "q128"
            selected = bool(flags & 1) and (mem == "progmem" or (flags & 2 and cs == 18))
            if not selected:
                body = b"\xff" * rxn
            elif tx[:1] == b"\x13" and "nand" in self.images:     # SPI NAND page read into the chip's cache
                self.nand_page = int.from_bytes(tx[1:4], "big")
            elif tx == b"\x0F\xC0" and "nand" in self.images:     # SPI NAND status feature: never busy here
                body = b"\x00"
            elif tx[:1] == b"\x03" and self.nand_page is not None:  # SPI NAND cache read: column, dummy byte
                a = self.nand_page * NAND_PAGE + ((tx[1] << 8) | tx[2])
                body = self.images["nand"][a:a + rxn]
            elif tx[:1] == b"\x03":
                a = int.from_bytes(tx[1:4], "big")
                body = self.images[mem][a:a + rxn]
            elif tx[:1] == b"\x06":
                self.wel = True
            elif tx[:1] == b"\x05":
                body = bytes([2 if self.wel else 0])
            elif tx[:1] in (b"\x20", b"\x02"):
                a = int.from_bytes(tx[1:4], "big")
                img = bytearray(self.images[mem])
                if not self.wel:
                    pass                                          # ignored without write enable
                elif tx[0] == 0x20:
                    img[a:a + SECTOR] = b"\xff" * SECTOR
                else:
                    for i, b in enumerate(tx[4:]):
                        img[a + i] &= b                           # programming only clears bits
                self.images[mem] = bytes(img)
                self.wel = False
                self.writes.append((mem, tx[0], a))
            elif tx == b"\x9F\x00" and getattr(self, "nand_id", None):    # SPI NAND ID: a dummy byte, maker, device
                body = self.nand_id[:rxn]
            elif tx[:1] == b"\x9F":
                self.id_reads += 1
                body = bytes([0xC8, 0x40, 0x14 if mem == "progmem" else self.data_code])[:rxn]
            else:
                self.errors.append("unknown flash command %s" % tx.hex())
        else:
            status = BADOP
        if n in self.swap and body:        # two bytes swapped: the frame's 8-bit sum can't see it, the sector CRC can
            b = bytearray(body)
            i = next((k for k in range(len(b) - 1) if b[k] != b[k + 1]), None)
            if i is not None:
                b[i], b[i + 1] = b[i + 1], b[i]
            frame = bytearray(self.frame(status, bytes(b)))
            frame[4] = sum8(body)
            body = bytes(b)
        else:
            frame = bytearray(self.frame(status, body))
        if op == 0x05 and rxn_big(payload):
            self.data_bytes += len(body)
        if n in self.flip and body:
            frame[6 + len(body) // 2] ^= 0x04
        if n in self.drop and body:
            off, cnt = self.drop[n]
            del frame[6 + off:6 + off + cnt]
        self.out += frame
        return True


class FakeRFoundry:
    """A running RadioFoundry's debug link STUB command (docs/spec/debuglink.md 3.18) for the self-tests: offers `span`,
    takes the image, enters if its CRC matches. Also used by f4stub.py's self-test."""

    def __init__(self, span=(0x17000, 0x18000), loader=None):
        self.span = span                            # (base, size) the "firmware" offers in STUB INFO
        self.loader = loader                        # the span the BL2's loader offers after REBOOT mode 2; None: refused
        self.restarted = False
        self.timeout = 0.02
        self.out = b""
        self.mem = bytearray(span[1])
        self.total = self.crc = None
        self.entered = False

    def reset_input_buffer(self):
        self.out = b""

    def read(self, n):
        r, self.out = self.out[:n], self.out[n:]
        return r

    def write(self, b):
        assert b[:2] == b"\xA5\x5A" and crc16_ccitt(b[2:-2]) == int.from_bytes(b[-2:], "little")
        cmd, seq, n = b[2], b[3], b[4] | b[5] << 8
        p = b[6:6 + n]
        if cmd == 0x02:                             # VERSION: the board rfoundry_enter picks the stub profile by
            rep = bytes([cmd | 0x80, seq]) + (14).to_bytes(2, "little") + b"\0board=DB25-D\n"
            self.out = b"\xA5\x5A" + rep + crc16_ccitt(rep).to_bytes(2, "little")
            return
        if cmd in (rfdl.CMD_INFO_CHIP, rfdl.CMD_REBOOT):
            st, body = 0, bytes(4) + bytes(2) + (0x1234ABCD).to_bytes(4, "little") + bytes(18)
            if cmd == rfdl.CMD_REBOOT:
                ok = self.loader is not None and p == bytes([rfdl.REBOOT_LOADER]) + (0x1234ABCD).to_bytes(4, "little")
                st, body = (0, b"\x00") if ok else (7, b"\x06")
                if ok:
                    self.restarted, self.span = True, self.loader
            rep = bytes([cmd | 0x80, seq]) + (1 + len(body)).to_bytes(2, "little") + bytes([st]) + body
            self.out = b"\xA5\x5A" + rep + crc16_ccitt(rep).to_bytes(2, "little")
            return
        assert cmd == DL_STUB
        op, st, body = p[0], 0, b""
        if op == 0:
            body = (STUB_MAGIC.to_bytes(4, "little") + self.span[0].to_bytes(4, "little") + self.span[1].to_bytes(4, "little")
                    + (59).to_bytes(2, "little") + b"\0" + (0).to_bytes(4, "little"))
        elif op == 1:
            self.total, self.crc = int.from_bytes(p[5:9], "little"), int.from_bytes(p[9:13], "little")
            self.mem = bytearray(self.span[1])
        elif op == 2:
            off = int.from_bytes(p[1:5], "little")
            self.mem[off:off + len(p) - 5] = p[5:]
        elif op == 3:
            st = 0 if zlib.crc32(bytes(self.mem[:self.total])) == self.crc else 4
            self.entered = st == 0
        rep = bytes([cmd | 0x80, seq]) + (1 + len(body)).to_bytes(2, "little") + bytes([st]) + body
        self.out = b"\xA5\x5A" + rep + crc16_ccitt(rep).to_bytes(2, "little")


class FakeBridged(FakeRadio):
    """GD-88 SoC B behind A's bridge for the self-tests: RadioFoundry on A answers DL_CMD_RX2 (flags), and once BRIDGE has been
    answered the port carries B's BL2, as FakeRadio's boot ROM."""

    def __init__(self, images, flags=0x07, in_stub=False, **kw):
        super().__init__(images, **kw)
        self.out = bytearray()
        self.flags, self.bridged, self.armed = flags, False, False
        self.running = in_stub              # B still runs a stub from an earlier run: no BL2, no greeting
        self.wire = []                      # (time, bytes) of every write: the exit sequence's quiet is checked
        self.exited = False                 # A took the exit sequence: it restarts, nothing reaches B any more

    def read(self, n):
        if self.armed and not self.out:
            self.armed, self.bridged = False, True
            if not self.running:
                self.out += b"\x02\x24\x00\x03" * 2     # the BL2 greets again and again
        return super().read(n)

    def write(self, b):
        self.wire.append((time.monotonic(), bytes(b)))
        if self.exited:
            return
        if self.bridged:
            if bytes(b) == BRIDGE_EXIT:
                self.exited = True
                return
            return super().write(b)
        assert b[:2] == b"\xA5\x5A" and crc16_ccitt(b[2:-2]) == int.from_bytes(b[-2:], "little")
        cmd, seq, p = b[2], b[3], b[6:-2]
        assert cmd == DL_RX2
        if p[0] == 0:
            st, body = 0, bytes([self.flags])
        else:
            st, body = (0, b"") if p[1:5] == RX2_TOKEN.to_bytes(4, "little") else (7, b"")
            self.armed = st == 0
        rep = bytes([cmd | 0x80, seq]) + (1 + len(body)).to_bytes(2, "little") + bytes([st]) + body
        self.out += b"\xA5\x5A" + rep + crc16_ccitt(rep).to_bytes(2, "little")


class FakePass:
    """GD-88 for the self-tests: the stub on A (PEEK, POKE, PASS, a soft reset) and, once PASS is answered, B behind it:
    the rx2 STUB frame sends B's RadioFoundry to its BL2 (FakeRadio's boot ROM). The exit sequence ends PASS:
    A answers 05 + 1 and its own requests again. A has no version for older stubs to test: PASS refused is status 0B."""

    def __init__(self, b, has_pass=True, b_in_stub=False, t_hz=36e6, b_took=False):
        self.b_took = b_took                # B's BL2 took the answer in an earlier run: it greets no more
        self.t_hz = t_hz                    # the APB clock, which timer 2 counts
        self.b = b                          # SoC B: a FakeRadio, silent until it gets STUB
        self.b.out.clear()
        self.b.running = b_in_stub
        self.has_pass = has_pass
        self.timeout, self.baudrate = 0.02, 115200
        self.out, self.inb = bytearray(), bytearray()
        self.mem = {0x11000034: 0x10}       # IO_DIPLEX0, UART3's bits not set yet
        self.pokes, self.pass_args, self.wire = [], None, []
        self.passing = self.b_up = False    # A passes the cable; B's RadioFoundry took STUB
        self.exits = self.resets = 0
        self.uart = 0                       # what its settings block holds
        self.board = bytes(2)               # the board id and flags of its CONFIG
        self.exits_lost = 0                 # exit sequences the cable loses

    def flush(self):
        pass

    def reset_input_buffer(self):
        self.out.clear()
        if self.passing:
            self.b.reset_input_buffer()

    def read(self, n):
        if self.out or not self.passing:
            r = bytes(self.out[:n])
            del self.out[:n]
            return r
        return self.b.read(n)

    def write(self, data):
        data = bytes(data)
        self.wire.append((time.monotonic(), data))
        if self.passing:
            if data == BRIDGE_EXIT and self.exits_lost:
                self.exits_lost -= 1
            elif data == BRIDGE_EXIT:
                self.passing, self.exits = False, self.exits + 1
                self.out += FakeRadio.frame(self, OK, b"\x01")
            elif not self.b_up and data[:2] == b"\xA5\x5A":
                assert data == rx2_frame(RX2_STUB, data[4], RX2_STUB_MAGIC.to_bytes(4, "little")), data.hex()
                self.b_up = True
                if not self.b.running and not self.b_took:
                    self.b.out += b"\x02\x24\x00\x03" * 2       # the BL2 greets again and again
            else:
                self.b.write(data)
            return
        self.inb += data
        at = self.inb.find(b"\x02")
        del self.inb[:at if at >= 0 else len(self.inb)]        # what is no request (an exit sequence) is skipped
        while len(self.inb) >= 6 and len(self.inb) >= 6 + ((self.inb[2] << 8) | self.inb[3]):
            n = 6 + ((self.inb[2] << 8) | self.inb[3])
            op, p = self.inb[1], bytes(self.inb[6:n])
            del self.inb[:n]
            st, body = OK, b""
            if op == 0x01:
                body = b"C7STUB" + bytes([8, 0x04, 0x08]) + bytes(8) + self.board + (0x30000).to_bytes(4, "big") + bytes(20)
            elif op == 0x0D:
                self.board = p[12:14]
                self.uart = CABLE_UARTS[1]      # CFG_UART_THIS
            elif op == 0x02:
                addr = int.from_bytes(p[:4], "big")
                v = -int(time.perf_counter() * self.t_hz) & 0xFFFFFFFF if addr == TIMER2_VALUE else self.mem.get(addr, 0)
                body = v.to_bytes(4, "little")
                if addr == 0x30080:             # its settings block
                    body = b"UCFG" + bytes(UCFG_UART - 0x84) + self.uart.to_bytes(4, "little")
            elif op == 0x03:
                addr = int.from_bytes(p[:4], "big")
                if addr == SYS_SOFT_RSTN:
                    self.resets += 1
                    return
                self.pokes.append((addr, p[4:]))
                self.mem[addr] = int.from_bytes(p[4:8], "little")
            elif op == 0x05:                    # A's program flash, written
                body = bytes(int.from_bytes(p[8:10], "big"))
            elif op == 0x08:                    # the LED
                pass
            elif op == OP_PASS and self.has_pass:
                self.pass_args = p
            else:
                st = BADOP
            self.out += FakeRadio.frame(self, st, body)
            if op == OP_PASS and st == OK:
                self.passing = True


def rxn_big(payload):
    return int.from_bytes(payload[8:10], "big") >= 256


def low_latency(port):
    """An FTDI cable holds received bytes for its latency timer, 16 ms by default; 1 ms halves every request's round
    trip. pyserial sets it on Linux only; elsewhere, and on URLs and fakes, nothing changes."""
    try:
        port.set_low_latency_mode(True)
    except (AttributeError, NotImplementedError, OSError, ValueError):
        pass
    return port


WRITE_LIMIT = 5.0    # s for one write to leave the computer: the longest frame takes under 0.5 s at 115200 baud


def open_port(serial, path):
    """A device or a pyserial URL: rfc2217://HOST:PORT reaches a radio on a networked serial server. A write the
    adapter never takes ends after WRITE_LIMIT (stalled_text) instead of holding the tool for good."""
    return low_latency(serial.serial_for_url(path, 115200, timeout=0.1, write_timeout=WRITE_LIMIT))


def stalled_text(unsent=0):
    """A write timed out: the adapter (or its driver) stopped sending. Seen on a PL2303 cable whose port took about
    1 KB into the computer's buffers and sent none of it, while everything the radio sent still arrived."""
    return ("the programming cable stopped taking data from the computer%s: its USB adapter or the adapter's driver does "
            "not send. Unplug the cable from the computer, wait a few seconds and plug it back in, directly into the "
            "computer rather than a hub. If it happens again, use another cable"
            % (" (%d bytes are waiting to be sent)" % unsent if unsent else ""))


SETTLE_LIMIT = 2.0   # s the tool waits on exit for what it wrote to leave


def settle(port, limit=SETTLE_LIMIT):
    """Before the port closes (the tool's exit closes it), what was written leaves: a Prolific adapter on macOS whose
    port was closed with data still going out took no data at all from then on, through every later open, until it was
    unplugged. Waits on the system's count, never on a drain, which never returns on an adapter that stopped sending."""
    if port is None:
        return
    end = time.monotonic() + limit
    try:
        while unsent_bytes(port) and time.monotonic() < end:
            time.sleep(0.01)
        time.sleep(0.05)                # the adapter's own FIFO
    except KeyboardInterrupt:
        pass


def unsent_bytes(port):
    """Bytes the computer still holds for the port, where the system tells (0 elsewhere, and on fakes)."""
    try:
        return int(port.out_waiting)
    except (AttributeError, NotImplementedError, OSError, ValueError, TypeError):
        return 0


def self_test():
    import io
    fails = []
    # a board with neither a BL2 nor a boot ROM flag: an application image goes in as it is
    PLAIN = next(k for k in sorted(C7_BOARDS) if not C7_BOARDS[k]["bl2"] and C7_BOARDS[k]["rom_entry"] is None)

    def check(c, what):
        if not c:
            fails.append(what)
            print("FAIL: " + what)

    quiet = lambda *a: None
    check(restart_hint("dm32").endswith("stubtool.py PORT --boot reset"), "the restart hint needs no switches")
    try:
        import serial
    except ImportError:
        serial = None
    if serial is not None:	# the port argument takes pyserial URLs (rfc2217:// through a serial server)
        p = open_port(serial, "loop://")
        p.write(b"\x5a")
        check(p.read(1) == b"\x5a", "a pyserial URL opens as the port")
        check(p.write_timeout == WRITE_LIMIT, "a write that the adapter never takes ends: the port has a write limit")
        p.close()
    def image(seed, blank_from):
        d = bytearray(bytes((i * seed + (i >> 8) * 13 + 1) & 0xFF for i in range(64 * SECTOR)))
        d[blank_from * SECTOR:] = b"\xff" * (len(d) - blank_from * SECTOR)          # erased tail
        d[5 * SECTOR:7 * SECTOR] = b"\xff" * (2 * SECTOR)                           # and a hole
        return bytes(d)
    prog, data = image(7, 40), image(5, 20)
    images = {"progmem": prog, "q128": data}
    stub = bytes(range(256)) * 7
    # faults land on the requests after the hello: drops, flips, silence (frame checks) and a byte swap (sector CRC)
    radio = FakeRadio(images, drop={4: (124, 18), 12: (0, 1)}, flip={5, 13}, silent={6, 14}, swap={7, 15, 21},
                      stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    for mem, img in (("progmem", prog), ("q128", data)):     # both memories in the one boot
        out = io.BytesIO()
        r.dump(out, mem, 0, len(img))
        check(out.getvalue() == img, "%s image exact despite drops, flips, swaps and silent replies" % mem)
        check(r.skipped >= 24, "%s blank sectors skipped (%d)" % (mem, r.skipped))
        check(r.packed > 0, "%s sectors arrived LZ4-compressed (%d)" % (mem, r.packed))
    check(r.retried >= 6, "retries counted (%d)" % r.retried)
    check(not radio.errors, "radio saw errors: %s" % radio.errors)
    check(radio.data_bytes < (len(prog) + len(data)) * 0.7, "blank sectors stay off the cable (%d bytes)" % radio.data_bytes)

    # a cable that echoes what the host sends: the echo is dropped and the load goes on
    radio = FakeRadio(images, stub_len=len(stub), rom_echo=True)
    lines = []
    r = Radio(radio, log=lines.append)
    r.start(wait=2, stub=stub)
    check(radio.running and r.echo and not radio.errors, "the boot ROM load works through an echoing cable")
    check(sum("echoes what" in l for l in lines) == 1, "the echo is logged once")
    # acks with bit 7 set (a BL2 whose UART runs 5 % fast): taken, logged once
    radio = FakeRadio(images, stub_len=len(stub), rom_ack_high=True)
    lines = []
    r = Radio(radio, log=lines.append)
    r.start(wait=2, stub=stub)
    check(radio.running and not radio.errors and r.acks_high == len(stub) // BLOCK + 1,
          "the boot ROM load takes acks with bit 7 set (%d)" % r.acks_high)
    check(sum("runs fast" in l for l in lines) == 1, "acks with bit 7 set are logged once")
    check(not rom_acked(ROM_NAK) and not rom_acked(ROM_HELLO) and rom_acked(b"\x82\x85\x80\x83"), "rom_acked")
    # the ROM answers with something else: the error names the bytes, the cable and the way out
    radio = FakeRadio(images, stub_len=len(stub), rom_nak=True)
    r = Radio(radio, log=quiet, cable="CH340")
    try:
        r.start(wait=2, stub=stub)
        check(False, "a refused boot ROM load fails")
    except DumpError as e:
        m = str(e)
        check("received 02 0a 00 03" in m and "CH340 programming cable" in m and "stock firmware file" in m,
              "a refused boot ROM load says what came back, the cable and the way out: %s" % m)
    # the answer to the greeting came too late: the ROM says it stopped waiting, and the error names --slow-cable
    radio = FakeRadio(images, stub_len=len(stub), rom_late=True)
    try:
        Radio(radio, log=quiet).start(wait=2, stub=stub)
        check(False, "a boot ROM that stopped waiting fails the load")
    except DumpError as e:
        check("stopped waiting" in str(e) and "--slow-cable" in str(e), "a late answer is reported as one: %s" % e)
    # a board the ROM starts directly signs off with its application's address: the same report
    radio = FakeRadio(images, stub_len=len(stub), rom_late=True, sign_off=b"\x00\xc0\x00\x03")
    try:
        Radio(radio, log=quiet).start(wait=2, stub=stub)
        check(False, "a boot ROM that signed off with the application's address fails the load")
    except DumpError as e:
        check("stopped waiting" in str(e) and "00 c0 00 03" in str(e), "the application's address is a sign-off too: %s" % e)
    # with the answers sent ahead and the greeting seen, a sign-off means the radio hears nothing from this cable
    radio = FakeRadio(images, stub_len=len(stub), rom_late=True, sign_off=b"\x00\xc0\x00\x03")
    try:
        Radio(radio, log=quiet, cable="PL2303").start(wait=2, stub=stub, slow=True)
        check(False, "a radio that hears nothing fails the load")
    except DeafRadio as e:
        check("does not receive" in str(e) and "PL2303" in str(e) and "another cable" in str(e), "a deaf radio is named: %s" % e)
    except DumpError as e:
        check(False, "a deaf radio is reported as one, not as: %s" % e)
    # the same with bytes still waiting in the computer: the adapter is what doesn't send, and the report says so
    radio = FakeRadio(images, stub_len=len(stub), rom_late=True, sign_off=b"\x00\xc0\x00\x03")
    radio.out_waiting = 259
    try:
        Radio(radio, log=quiet, cable="PL2303").start(wait=2, stub=stub, slow=True)
        check(False, "an adapter that doesn't send fails the load")
    except DeafRadio as e:
        check("never left the computer" in str(e) and "259 bytes are waiting" in str(e) and "plug it back in" in str(e),
              "an adapter that doesn't send is named: %s" % e)
    check(unsent_bytes(io.BytesIO()) == 0 and "waiting" not in stalled_text(), "a port that can't tell holds nothing back")

    class Leaving:                      # out_waiting falls as the bytes leave; a stuck one never does
        def __init__(self, n, step):
            self.n, self.step = n, step

        @property
        def out_waiting(self):
            self.n = max(0, self.n - self.step)
            return self.n
    leaving = Leaving(300, 100)
    settle(leaving)
    check(leaving.n == 0, "on exit the tool waits for what it wrote to leave")
    t0 = time.monotonic()
    settle(Leaving(300, 0), limit=0.2)
    check(time.monotonic() - t0 < 1.0, "a cable that sends nothing doesn't hold the exit")
    settle(None)
    # an echo that holds such an address (the stub image does) is not the ROM signing off
    check(not rom_gave_up(b"\x02\x18\x00\xc0\x00\x03", b"\x02\x18\x00\xc0\x00\x03") and rom_gave_up(b"\x00\xc0\x00\x03")
          and rom_gave_up(b"\x02\x18\x00\xc0\x00\x03\x00\xc0\x00\x03", b"\x02\x18\x00\xc0\x00\x03"),
          "a start address inside an echoed frame is not a sign-off")
    check(all(rom_sign_off(bytes(b)) for b in ([0, 0x10, 0, 3], [0, 0xC0, 0, 3], [0, 0x80, 0x0E, 3], [0, 0, 0x10, 3]))
          and not any(rom_sign_off(bytes(b)) for b in (ROM_HELLO, ROM_ACK, ROM_NAK, ROM_REPLY, [0, 0, 0, 3], [0, 0x10, 0, 2], [4, 0x10, 0, 3])),
          "a sign-off is any 256-byte-aligned program flash address, never one of the ROM's frames")
    # --slow-cable: the answer goes out before the greeting is seen; the load goes on, the NAKs of the extra answers dropped
    radio = FakeRadio(images, stub_len=len(stub))
    sent = []
    write = radio.write
    radio.write = lambda b: (sent.append(bytes(b)), write(b))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub, slow=True)
    check(radio.running and not radio.errors and sent[0] == ROM_REPLY, "the boot ROM load works with --slow-cable")
    radio = FakeRadio(images, stub_len=len(stub))
    radio.out = bytearray(ROM_GAVE_UP)
    try:
        Radio(radio, log=quiet).start(wait=2, stub=stub)
        check(False, "a radio that started its firmware fails the wait")
    except DumpError as e:
        check("started its firmware" in str(e) and "--slow-cable" in str(e), "the ROM giving up with no greeting seen: %s" % e)
    # a near-echo is not an echo: it stays in the error, and only an ack after it counts (a damaged echo on a CH340 cable)
    r = Radio(io.BytesIO(), log=quiet)
    r.read_exact = lambda n, t, q=[b"\x02\x1b\x01\x03\x00\x01\x00\x07"]: q.pop() if q else b""
    ok, got = r.rom_ack(b"\x02\x1b\x01\x03\x00\x01\x00\x00", 0.1)
    check(not ok and got[:4] == b"\x02\x1b\x01\x03" and not r.echo, "a frame that differs from the one sent is not taken for an echo")
    r = Radio(io.BytesIO(), log=quiet)
    r.read_exact = lambda n, t, q=[ROM_ACK, b"\x47\x02\x00\x40\x00\x00"]: q.pop() if q else b""
    ok, got = r.rom_ack(b"\x02\x1b\x01\x03\x00\x01\x00\x00", 0.5)
    check(ok, "bytes ahead of the acknowledgement are passed over")
    r = Radio(io.BytesIO(), log=quiet)
    r.read_exact = lambda n, t, q=[ROM_NAK, b"\x00\x00"]: q.pop() if q else b""
    t0 = time.monotonic()
    ok, got = r.rom_ack(b"\x02\x1b\x01\x03\x00\x01\x00\x00", 5)
    check(not ok and got.endswith(ROM_NAK) and time.monotonic() - t0 < 1, "a NAK ends the wait at once")
    # an echo that arrives in pieces, then the acknowledgement; and silence
    frame = b"\x02\x1b\x01\x03\x00\x01\x00\x00"
    r = Radio(io.BytesIO(), log=quiet)
    r.read_exact = lambda n, t, q=[ROM_ACK, frame[5:], frame[:5]]: q.pop() if q else b""
    ok, got = r.rom_ack(frame, 0.5)
    check(ok and r.echo, "an echo in pieces is dropped and the acknowledgement after it taken")
    r = Radio(io.BytesIO(), log=quiet)
    r.read_exact = lambda n, t: b""
    check(r.rom_ack(frame, 0.1) == (False, b""), "silence: not acknowledged, nothing received")

    # a record that belongs to the next sector passes its own CRC: the final check against the radio's sector CRCs
    # catches it and reads the sector again
    radio = FakeRadio(images, misplace={4}, stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    out = io.BytesIO()
    r.dump(out, "progmem", 0, len(prog))
    check(out.getvalue() == prog, "a misplaced sector record is caught by the sector CRCs and read again")
    check(r.retried >= 1, "the misplaced sector was read again")
    out = io.BytesIO()
    r.dump(out, "q128", 0, len(data), compress=False)
    check(out.getvalue() == data and r.packed == 0, "uncompressed mode works")
    radio.t_hz = 84e6
    r.setup_led(32, 33, "red")
    check(radio.led == (32, 33, 1) and abs(radio.led_ticks[0] / 84e6 / 0.5 - 1) < 0.05
          and abs(radio.led_ticks[1] / 84e6 / 0.125 - 1) < 0.05 and abs(radio.led_ticks[2] / 84e3 - 1) < 0.05,
          "LED set up from the measured timer rate (%s)" % (radio.led_ticks,))
    steps, rep, hold = parse_led_spec("hold;255:0:300,0:255:300,128:64:50")
    r.led_sequence(steps, rep, hold)
    check(radio.led_seq == (2, [(300, 255, 0), (300, 0, 255), (50, 128, 64)]), "LED sequence sent (%s)" % (radio.led_seq,))
    r.led_sequence(parse_led_spec(DONE_LED)[0])
    check(radio.led_seq[0] == 0 and len(radio.led_seq[1]) == 6, "default done sequence")
    r.led_sequence([])
    check(radio.led_seq == (0, []), "LED sequence cancelled")
    # baud switching: a cable that manages 500000 keeps it; one that tops out lower falls back by itself
    radio = FakeRadio(images, stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    radio.max_baud = 600000
    check(r.set_baud(500000, window=0.3) and radio.baudrate == 500000 and radio.stub_baud == 500000
          and radio.pending is None, "baud switch kept when the link works (%s)" % radio.baud_log)
    radio.baud_log.clear()
    check(not r.set_baud(750000, window=0.3) and radio.baudrate == 500000 and radio.stub_baud == 500000
          and "reverted" in radio.baud_log, "baud switch refused and reverted when the cable cannot do it (%s)" % radio.baud_log)
    check(r.hello()[0] > 0 and radio.pending is None, "link still works after the revert")
    radio = FakeRadio({"progmem": prog + b"\xff" * (0x100000 - len(prog)), "q128": data + b"\xff" * (0x1000000 - len(data))},
                      stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    try:                                    # no board, no data flash test region
        r.write_flash("q128", 0xC00000, b"\0" * SECTOR)
        check(False, "a data flash write without the board's test region refused")
    except DumpError as e:
        check("write_test" in str(e) and radio.writes == [], "a data flash write without the board's test region refused (%s)" % e)
    r.profile = dict(GENERIC, write_test=[0x71C000, 0x720000])
    lo, hi = r.write_ok("q128")[0]
    check((lo, hi) == (0x71C000, 0x720000), "the data flash test region comes from the board profile")
    for code, why in ((0x15, "only 0x200000 bytes"), (0x0F, "unknown size")):
        radio.data_code = code              # a smaller chip: 0x71C000 would wrap to 0x11C000
        try:
            r.write_flash("q128", lo, b"\0" * SECTOR)
            check(False, "a data flash write past a %s chip refused" % why)
        except DumpError as e:
            check(why in str(e) and radio.writes == [], "a data flash write past the chip refused (%s)" % e)
    radio.data_code = 0x18
    check(jedec_size(bytes([0xC8, 0x40, 0x18])) == 0x1000000 and jedec_size(bytes([0xEF, 0x40, 0x20])) == 0x1000000
          and jedec_size(bytes([0x85, 0x20, 0x15])) == 0x200000 and jedec_size(b"\xff\xff\xff") is None,
          "jedec_size reads the capacity code as the firmware's driver does")
    pat = bytes((i * 3 + 1) & 0xFF for i in range(hi - lo))
    radio.id_reads = 0
    r.write_flash("q128", lo, pat)
    check(radio.id_reads == 2, "a data flash write reads the chip's ID once before (its answer and its size) and once in "
          "the verify (%d)" % radio.id_reads)
    check(radio.images["q128"][lo:hi] == pat, "write_flash programs and verifies a test region")
    r.erase_sectors("q128", lo, lo + SECTOR)
    check(radio.images["q128"][lo:lo + SECTOR] == b"\xff" * SECTOR and radio.images["q128"][lo + SECTOR:hi] == pat[SECTOR:],
          "erase touches only its sector")
    for bad_args in (("q128", 0x7C000, b"\0" * SECTOR), ("progmem", 0xF0000, b"\0" * (SECTOR + 1)), ("progmem", 0x1000, b"\0" * SECTOR)):
        try:
            r.write_flash(*bad_args)
            check(False, "write outside the test regions refused %s" % (bad_args[:2],))
        except DumpError:
            pass
    appimg = bytes((i * 7 + 3) & 0xFF for i in range(5 * SECTOR + 100))
    nw, nk = r.write_image(appimg)
    check(radio.images["progmem"][APP_START:APP_START + len(appimg)] == appimg and nw == 6, "write_image programs an app image (%d sectors)" % nw)
    check(radio.images["progmem"][:APP_START] == (prog + b"\xff" * (0x100000 - len(prog)))[:APP_START], "bootloader area untouched")
    radio.writes.clear()
    appimg2 = appimg[:2 * SECTOR] + b"\x55" + appimg[2 * SECTOR + 1:]
    nw, nk = r.write_image(appimg2)
    check(nw == 2 and nk == 4 and len(radio.writes) >= 2,
          "second image writes only the changed sector and the start sector last (%d written, %d kept)" % (nw, nk))
    try:
        r.write_image(b"\x01" * (APP_END - APP_START + 1))
        check(False, "oversized image refused")
    except DumpError:
        pass
    # protected regions (board.toml [[flash.protect]]): refused before anything is erased, whoever builds the command
    r.profile = dict(r.profile, protect=[
        {"mem": "progmem", "start": APP_START + 2 * SECTOR, "end": APP_START + 3 * SECTOR, "what": "test (x.md 1)"},
        {"mem": "data", "start": lo + SECTOR, "end": lo + 2 * SECTOR, "what": "test (x.md 1)"}])
    radio.writes.clear()
    for what, call in (("write_image over a protected sector", lambda: r.write_image(appimg)),
                       ("write_flash over a protected sector", lambda: r.write_flash("q128", lo, pat)),
                       ("erase of a protected sector", lambda: r.erase_sectors("q128", lo + SECTOR, lo + 2 * SECTOR)),
                       ("a raw sector erase in a protected region", lambda: r._write_cmd(
                           "q128", bytes([0x20]) + (lo + SECTOR).to_bytes(3, "big"), "erase", 1.0)),
                       ("a chip erase of a memory with a protected region", lambda: r._write_cmd(
                           "q128", b"\x60", "chip erase", 1.0))):
        try:
            call()
            check(False, "%s refused" % what)
        except DumpError as e:
            check("protected region" in str(e), "%s refused with the reason (%s)" % (what, e))
    check(radio.writes == [], "nothing written by a refused write (%s)" % radio.writes[:3])
    r.erase_sectors("q128", lo, lo + SECTOR)
    check(radio.images["q128"][lo:lo + SECTOR] == b"\xff" * SECTOR, "the sector beside a protected one still erases")
    r.profile = GENERIC
    r.setup_led(32, 33, "red")
    r.reset_chip()
    check(getattr(radio, "flushed", None) == len(radio.inb) + radio.requests,
          "reset_chip waits for its last frame to leave: nothing answers it, and the program exits next")
    check(radio.pokes[-3:] == [(QUAD_ENABLE, 0), (LCSFC_BAUDR, 4), (SYS_SOFT_RSTN, 0)],
          "reset_chip pokes XIP quad off and the reset divider, then the soft reset (%s)" % (radio.pokes[-3:],))
    check(radio.pokes[-7] == (CRASH_SOFT_MARK, CRASH_BOOT_SOFT),
          "reset_chip marks the restart as software's first (%s)" % (radio.pokes[-7:],))
    hdr = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "platform", "hrc7000", "platform.h")
    if os.path.exists(hdr):                     # in the repository: the mark's address is RadioFoundry's crash_boot_t.soft
        m = re.search(r"#define HRC_CRASH_BOOT\s+0x([0-9A-Fa-f]+)u", open(hdr).read())
        check(m is not None and int(m.group(1), 16) + 4 == CRASH_SOFT_MARK, "CRASH_SOFT_MARK is HRC_CRASH_BOOT + 4")
    try:
        parse_led_spec("255:0")
        check(False, "bad LED spec refused")
    except DumpError:
        pass
    check(r.verify("q128", data) == [], "verify: identical image")
    bad = bytearray(data)
    bad[9 * SECTOR + 17] ^= 1
    bad[30 * SECTOR] ^= 0xFF
    check(r.verify("q128", bytes(bad)) == [9 * SECTOR, 30 * SECTOR], "verify names the differing sectors")
    radio = FakeRadio(images, stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    out = io.BytesIO()
    r.dump(out, "q128", 0x123, 0x123 + 300)
    check(out.getvalue() == data[0x123:0x123 + 300], "unaligned range, two chunks")
    check(r.peek(0x11000038, 4) == b"\x07\xfe\xff\xff", "peek, little-endian words")
    # a data flash read without its GPIO chip select returns 0xFF: the dump must refuse, not write a file of FF
    radio = FakeRadio(images, stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    saved = MEM["q128"]
    MEM["q128"] = (SSI_DATA, True, None) + saved[3:]
    try:
        r.dump(io.BytesIO(), "q128", 0, 256)
        check(False, "a dead chip select stops the dump")
    except DumpError as e:
        check("does not answer" in str(e), "dead-select message: %s" % e)
    MEM["q128"] = saved
    # a request that never gets a reply ends the run and names the op
    radio = FakeRadio(images, stub_len=len(stub))
    r = Radio(radio, log=quiet, retries=2)
    r.start(wait=2, stub=stub)
    radio.silent = set(range(radio.requests, radio.requests + 100))
    try:
        r.sums("q128", 0, 1)
        check(False, "a block that never answers stops the dump")
    except DumpError as e:
        check("0x07" in str(e), "error names the op: %s" % e)
    try:
        r.dump(io.BytesIO(), "progmem", 0, 0x200000)
        check(False, "range beyond the chip refused")
    except DumpError:
        pass
    # entering the stub from RadioFoundry (FakeRFoundry: the debug link STUB command)
    def fake_stub(base, length):                       # an image with the entry code's literal pool, linked at `base`
        return (b"\x80\xc0\x20\x70" + bytes(0x24) + (base + length).to_bytes(4, "little") + (base + 0x34 + 1024).to_bytes(4, "little")
                + (base + 0x632C).to_bytes(4, "little") + bytes(range(256)) * 4)

    spans = {0x17000: (0x18000, "DM-32UV"), 0x30000: (0x20000, "DB25-D"), 0x1D000: (0x12000, "DB25-D with DMR")}
    known = rfoundry_stubs()
    check(set(known) == set(spans), "embedded RadioFoundry stubs cover %s" % sorted(hex(k) for k in spans))
    for base, (size, name) in spans.items():
        link = stub_link(known[base][1])
        check(link is not None and base <= link[1] <= link[2] <= link[0] <= base + size,
              "embedded %s stub is linked inside its span (%s)" % (name, link and [hex(x) for x in link]))
        rfoundry = FakeRFoundry((base, size))                    # no image given: chosen by the span the firmware reports
        ro = Radio(rfoundry, log=quiet)
        ro.attach = lambda: None
        ro.rfoundry_enter("legacy")
        check(rfoundry.entered and bytes(rfoundry.mem[:len(known[base][1])]) == known[base][1],
              "rfoundry_enter picks the legacy stub for the %s span 0x%X" % (name, base))
        rfoundry = FakeRFoundry((base, size))                    # default: the universal stub, at the span's base
        ro = Radio(rfoundry, log=quiet)
        ro.attach = lambda: None
        ro.rfoundry_enter()
        univ = stub_univ_image()
        check(rfoundry.entered and bytes(rfoundry.mem[:len(univ)]) == univ, "rfoundry_enter loads the universal stub into the %s span 0x%X" % (name, base))
        for other, (_, img) in known.items():           # every stub linked for another base is refused, nothing is sent
            if other == base:
                continue
            rfoundry = FakeRFoundry((base, size))
            ro = Radio(rfoundry, log=quiet)
            ro.attach = lambda: None
            try:
                ro.rfoundry_enter(img)
                check(False, "a stub linked for 0x%X is refused by the 0x%X span" % (other, base))
            except DumpError:
                check(not rfoundry.entered and rfoundry.total is None, "stub for 0x%X refused before BEGIN on the 0x%X span" % (other, base))
    rfoundry = FakeRFoundry((0x40000, 0x10000))
    try:
        Radio(rfoundry, log=quiet).rfoundry_enter("legacy")
        check(False, "an unknown span with no legacy image is refused")
    except DumpError as e:
        check("--rfoundry-stub" in str(e), "unknown span message names --rfoundry-stub")
    rfoundry = FakeRFoundry((0x17000, 0x18000))
    try:
        Radio(rfoundry, log=quiet).rfoundry_enter(stub)           # not a stub at all (no entry code)
        check(False, "an image without the monitor's entry code is refused")
    except DumpError:
        pass
    ro = Radio(rfoundry, log=quiet)
    ro.attach = lambda: None
    ro.rfoundry_enter(fake_stub(0x17000, 0x18000))
    check(rfoundry.entered, "rfoundry_enter loads a given image that fits the span")
    # too little free RAM: a restart into the BL2's loader, which offers more, then the stub from there
    img = fake_stub(0x17000, 0x18000)
    rfoundry = FakeRFoundry((0x17000, len(img) - 1), loader=(0x17000, 0x18000))
    ro = Radio(rfoundry, log=quiet, reopen=lambda: rfoundry)
    ro.attach = lambda: None
    ro.rfoundry_enter(img)
    check(rfoundry.restarted and rfoundry.entered, "too little free RAM: restarted into the loader, the stub entered there")
    rfoundry = FakeRFoundry((0x17000, len(img) - 1))
    ro = Radio(rfoundry, log=quiet, reopen=lambda: rfoundry)
    ro.attach = lambda: None
    try:
        ro.rfoundry_enter(img)
        check(False, "too little free RAM and no loader: refused")
    except DumpError as e:
        check(not rfoundry.entered and not rfoundry.restarted, "too little free RAM and no loader: refused (%s)" % e)
    mute = FakeRadio(images)
    mute.out.clear()
    try:
        Radio(mute, log=quiet).start(wait=0.3, stub=stub)
        check(False, "no radio: the wait ends")
    except DumpError as e:
        check("switch it on" in str(e), "no-radio message: %s" % e)
    # --load-base: the DB25-D's BL2 takes the stub at its own RAM base, not the boot ROM's
    at = FakeRadio(images, stub_len=len(stub), load=0x30000)
    Radio(at, log=quiet).start(wait=2, stub=stub, load=0x30000)
    check(at.running and not at.errors, "a stub written and started at a given base: %s" % at.errors)
    try:
        check(len(stub_image()) > 0, "embedded stub decodes")
    except DumpError as e:
        check(False, "embedded stub: %s" % e)
    # ---- the universal stub (stub/README.md: RAM placement)
    univ = stub_univ_image()
    lay = univ_layout(univ)
    check(lay is not None and lay[0] == 0x30000 and lay[0] + len(univ) <= lay[1] <= 0x40000,
          "universal stub runs at 0x30000 and stays below 0x40000 (%s)" % (lay and [hex(x) for x in lay]))
    check(univ_layout(stub_image()) is None and all(univ_layout(v[1]) is None for v in rfoundry_stubs().values()),
          "legacy stubs are told apart from the universal one")
    # every way in: ROM / BL2 at 0x10000, RadioFoundry's spans, run address itself, a factory DB25-D's console window
    for load, win in ((0x10000, None), (0x17000, (0x17000, 0x18000)), (0x1D000, (0x1D000, 0x12000)), (0x30000, (0x30000, 0x20000)),
                      (0x54000, (0x54000, 0x4000))):
        try:
            check_univ_load(univ, load, win)
        except DumpError as e:
            check(False, "universal stub loads at 0x%X: %s" % (load, e))
    for load, win, why in ((0x30800, None, "overlapping its run copy"), (0x2F000, None, "overlapping from below"),
                           (0x17002, None, "unaligned"), (0x57000, None, "past the end of SRAM"), (0x8000, None, "below SRAM"),
                           (0x1D000, (0x1D000, 0x1000), "a window smaller than the image")):
        try:
            check_univ_load(univ, load, win)
            check(False, "universal stub refused %s (0x%X)" % (why, load))
        except DumpError:
            pass
    rfoundry = FakeRFoundry((0x44000, 0x14000))                   # it says board=DB25-D: a --board for another radio is refused
    other = next(b for b in sorted(C7_BOARDS) if "DB25-D" not in C7_BOARDS[b]["names"])
    try:
        ro = Radio(rfoundry, log=quiet)
        ro.attach = lambda: None
        ro.rfoundry_enter(board=other)
        check(False, "rfoundry_enter refuses a --board the running firmware does not report")
    except DumpError as e:
        check(rfoundry.total is None and "wrong port" in str(e), "--board %s on a DB25-D refused before BEGIN: %s" % (other, e))
    rfoundry = FakeRFoundry((0x44000, 0x14000))
    ro = Radio(rfoundry, log=quiet)
    ro.attach = lambda: None
    ro.rfoundry_enter(board=other, force=True)
    check(rfoundry.entered, "--force enters anyway")
    nm = {k: C7_BOARDS[k]["names"][0].encode() + b"\0" for k in C7_BOARDS if C7_BOARDS[k]["names"]}
    a_, b_ = sorted(nm)[:2]
    img = b"\0" * 64 + b"RadioFoundry\0" + nm[a_] + b"\xff" * 64
    check(image_board_check(img, a_) is None, "an image naming its own board passes")
    why = image_board_check(img, b_)
    check(why is not None and C7_BOARDS[a_]["name"] in why, "an image for the %s refused for the %s: %s" % (a_, b_, why))
    check(image_board_check(b"stock firmware" + nm[a_], b_) is None, "a stock image is not judged")
    check(image_board_check(img, None) is None, "no target board: not judged")
    rfoundry = FakeRFoundry((0x44000, 0x14000))
    ro = Radio(rfoundry, log=quiet)
    ro.attach = lambda: None
    ro.rfoundry_enter(board=c7_board("DB25-D"))
    check(rfoundry.entered, "rfoundry_enter takes a --board the running firmware reports")
    rfoundry = FakeRFoundry((0x2F000, 0x4000))                    # a span that would overlap the run copy: refused before BEGIN
    try:
        Radio(rfoundry, log=quiet).rfoundry_enter()
        check(False, "rfoundry_enter refuses a span overlapping the universal stub's run address")
    except DumpError:
        check(rfoundry.total is None, "overlapping span refused before BEGIN")
    # power-on with the universal stub, CONFIG, the HELLO echo, writes gated on it, the NAND path
    nand = bytearray(images["q128"][:16 * SECTOR])
    nand[SECTOR:2 * SECTOR] = b"\xff" * SECTOR
    for board in sorted(C7_BOARDS) + [None]:
        b = rfoundryboards.get(board) if board else None
        imgs = dict(images, nand=bytes(nand))
        radio = FakeRadio(imgs, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
        radio.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        r = Radio(radio, log=quiet)
        r.start(wait=2, board=board)
        prof = C7_BOARDS[board] if board else GENERIC
        led = prof["led"]["red"].to_bytes(4, "little") + prof["led"]["green"].to_bytes(4, "little")
        got = bytes(radio.loaded[:len(univ)])
        check(radio.running and not radio.errors and got == univ_for_board(univ, prof),
              "the universal stub is the default power-on image, at 0x10000 (%s)" % radio.errors)
        check(got[UCFG_LED:UCFG_LED + 8] == led,
              "the stub sent names the %s's LED pins %d / %d from its first instruction"
              % (prof["name"], prof["led"]["red"], prof["led"]["green"]))
        check(prof.get("pair") or (got[:UCFG_LED] == univ[:UCFG_LED] and got[UCFG_LED + 8:] == univ[UCFG_LED + 8:]),
              "only the LED pins differ in the %s's image" % prof["name"])
        check(r.v6 is not None and r.v6["run"] == 0x30000 and r.v6["load"] == 0x10000, "HELLO v6 parsed")
        try:
            r.write_image(images["progmem"][APP_START:APP_START + 4 * SECTOR])
            check(False, "a write before CONFIG is refused")
        except DumpError as e:
            check("configuration" in str(e), "write before CONFIG refused: %s" % e)
        r.configure(board)
        cfg = radio.configs[-1]
        check(cfg[8:10] == bytes([prof["latch"], prof["key"]]) and cfg[12] == prof["id"] and cfg[14] == CFG_UART_THIS,
              "CONFIG carries the %s profile" % prof["name"])
        check(cfg[10:12] == bytes([prof["led"]["red"], prof["led"]["green"]]),
              "CONFIG carries the %s's LED pins" % prof["name"])
        check(23e6 < int.from_bytes(cfg[:4], "big") < 25e6, "CONFIG carries the measured clock")
        check(r.configured is prof, "the %s profile is confirmed by the HELLO echo" % prof["name"])
        app4 = images["progmem"][APP_START:APP_START + 4 * SECTOR]
        if prof["bl2"]:		# the install image of a board with a BL2 starts with it
            app4 = prof["bl2"][1] + app4[len(prof["bl2"][1]):]
            radio.images["progmem"] = images["progmem"][:APP_START] + app4 + images["progmem"][APP_START + len(app4):]
        nw, nk = r.write_image(app4)
        if prof["rom_entry"] is not None:	# the boot ROM's flag sector at 0 is made to name the entry, once
            pm = radio.images["progmem"]
            seq = [(w[1], w[2]) for w in radio.writes if w[0] == "progmem"]
            check(nw == 2 and nk == 3 and pm[:8] == ROM_FLAG + prof["rom_entry"].to_bytes(4, "little"),
                  "the flag sector names 0x%X after the first write (%d, %d)" % (prof["rom_entry"], nw, nk))
            check(pm[8:SECTOR] == images["progmem"][8:SECTOR] or images["progmem"][:4] != ROM_FLAG,
                  "the rest of a flag sector is kept")
            last0 = max(i for i, w in enumerate(seq) if w[1] == 0)
            check(seq[0][1] == APP_START and last0 < len(seq) - 1
                  and all(APP_START <= w[1] < APP_START + SECTOR for w in seq[last0 + 1:]),
                  "the flag sector goes in while the start sector is blank, which comes back last: %s" % seq)
            nw, nk = r.write_image(app4)
        check(nw == 0 and nk == 4, "writing the same image after CONFIG changes nothing")
        if prof["rom_entry"] is not None:
            entry, good = prof["rom_entry"], radio.images["progmem"]
            other = ROM_FLAG + (entry ^ 0x1000).to_bytes(4, "little") + bytes((i * 5) & 0xFF for i in range(SECTOR - 8))
            radio.images["progmem"] = other + good[SECTOR:]         # the original firmware's flag (never installed, restored)
            sent, real_reset = [], r.reset_chip
            r.reset_chip = lambda: sent.append(1)
            r.leave_loader()
            check(sent and not r.may_be_incomplete(), "a flag naming another entry: complete, the restart goes out")
            radio.images["progmem"] = b"\xff" * SECTOR + good[SECTOR:]  # no flag at all: the boot ROM starts nothing
            try:
                r.leave_loader()
                check(False, "a radio without a boot ROM flag is not committed")
            except Refusal:
                check(len(sent) == 1 and r.may_be_incomplete(), "no flag: no restart")
            radio.images["progmem"] = other + good[SECTOR:]
            r.reset_chip = real_reset
            steps = []
            nw, nk = r.write_image(app4, progress=lambda n, t: steps.append((n, t)))
            check(nw == 2 and steps[-1] == (2, 2) and all(t == 2 for _, t in steps) and not r.may_be_incomplete()
                  and radio.images["progmem"][8:SECTOR] == other[8:],
                  "a flag-only run: the flag and the start sector counted, the rest kept (%d, %s)" % (nw, steps))
            radio.images["progmem"] = other + good[SECTOR:]
            want = r.rom_flag_wanted()
            radio.images["progmem"] = b"\xff" * SECTOR + good[SECTOR:]   # a drop between sector 0's erase and program
            check(want is not None and r.rom_flag_wanted() == want, "a rerun keeps the first plan's flag sector")
            r.flag_plan = None
            radio.images["progmem"] = other + good[SECTOR:]
            before, linked, real_range, real_link = len(radio.writes), [], r.check_write_range, r.check_link
            r.link_checked, r.check_link = False, lambda: linked.append(1)
            r.check_write_range = lambda mem, s_, e_, app=False, rom_flag=False: (
                (_ for _ in ()).throw(Refusal("protected")) if rom_flag else real_range(mem, s_, e_, app=app))
            try:
                r.write_image(app4)
                check(False, "a protected flag sector refuses the install")
            except Refusal:
                check(len(radio.writes) == before and not linked, "the flag sector's range: refused before the link check")
            r.check_write_range, r.check_link, r.link_checked, r.flag_plan = real_range, real_link, True, None
            radio.images["progmem"] = good
        if b and b.bl2:		# a BL2 in the radio: only an image that starts with one goes over it
            pm = bytearray(radio.images["progmem"])
            pm[APP_START:APP_START + 4] = STAGE_MAGIC
            radio.images["progmem"] = bytes(pm)
            alone = images["progmem"][APP_START:APP_START + 4 * SECTOR]
            try:
                r.write_image(alone)
                check(False, "the application alone over a BL2 is refused")
            except DumpError as e:
                check("install image" in str(e), "application over a BL2 refused: %s" % e)
            stopped = bytearray(pm)                 # an install that stopped: the start sector blank, no stage to read
            stopped[APP_START:APP_START + SECTOR] = b"\xff" * SECTOR
            radio.images["progmem"] = bytes(stopped)
            before = len(radio.writes)
            try:
                r.write_image(alone)
                check(False, "the application alone is refused on a board with a BL2, start sector blank")
            except Refusal as e:
                check(len(radio.writes) == before and "install image" in str(e),
                      "the board's BL2 decides, not the blank flash: %s" % e)
            radio.images["progmem"] = bytes(pm)
            size = prof["bl2"][0]
            inst = bytes(pm[APP_START:APP_START + size]) + alone[size:]
            check(with_bl2(alone[size:], prof["bl2"], install=inst, log=lambda m: None) == inst,
                  "the application alone: the install image next to it that holds it is taken")
            for other, what in ((None, "none"), (inst[:-1] + b"\x00", "one holding another application")):
                try:
                    with_bl2(alone[size:], prof["bl2"], install=other, log=lambda m: None)
                    check(False, "the application alone with %s beside it is refused" % what)
                except Refusal as e:
                    check("_install.bin" in str(e), "the application alone, %s beside it: refused (%s)" % (what, e))
            # --replace-stage: the manufacturer's firmware goes in as given; RadioFoundry's application alone doesn't
            # (replaces_stage keeps every BL2 rule for it, the flash check of a radio without a profile included)
            factory = b"\x00\x10\x00\x20" + bytes(range(256)) * 16
            rfapp = alone[size:] if b"RadioFoundry" in alone[size:] else alone[size:] + b"RadioFoundry"
            check(replaces_stage(factory, True) and not replaces_stage(rfapp, True) and not replaces_stage(factory, False)
                  and not replaces_stage(factory + b"OpenDigitalRadio", True),
                  "replaces_stage: only a firmware that isn't ours, and only when asked")
            check(with_bl2(factory, prof["bl2"], replace=replaces_stage(factory, True), log=lambda m: None) == factory,
                  "--replace-stage: a firmware that isn't RadioFoundry's is taken as given")
            try:
                with_bl2(rfapp, prof["bl2"], replace=replaces_stage(rfapp, True), log=lambda m: None)
                check(False, "--replace-stage: RadioFoundry's application alone is refused")
            except Refusal as e:
                check("_install.bin" in str(e), "--replace-stage: RadioFoundry's application alone refused (%s)" % e)
            # A radio that reports its model and an application with a blank stamp: the install image beside it is
            # taken first, then stamped (stamping first made the application differ from the install image's)
            blank = rfstamp.MAGIC + bytes([rfstamp.VERSION]) + bytes(rfstamp.SIZE - len(rfstamp.MAGIC) - 1)
            app2 = bytearray(alone[size:])
            app2[0x200:0x200 + rfstamp.SIZE] = blank
            inst2 = inst[:size] + bytes(app2)
            reports = type("R", (), {"rfoundry_version": {"model": "Q0TEST"}})()
            got = prepare_app(bytes(app2), None, reports, prof["bl2"], install=inst2, log=lambda m: None)
            check(got.startswith(inst2[:size]) and rfstamp.read(got, size + 0x200) == "Q0TEST" and len(got) == len(inst2),
                  "the application alone on a radio that reports its model: the install image beside it, stamped")
            radio.images["progmem"] = bytes(pm)
            app = alone
            nw, nk = r.write_image(app, replace_stage=True)
            check(nw >= 1, "the self-tests can still put the application over the BL2")
            radio.images["progmem"] = bytes(pm)
            nw, nk = r.write_image(bytes(pm[APP_START:APP_START + 4 * SECTOR]))
            check(nk == 4, "an install image over a BL2 is written")
        else:                           # another image can start with the same word as a BL2
            pm = bytearray(radio.images["progmem"])
            pm[APP_START:APP_START + 4] = STAGE_MAGIC
            radio.images["progmem"] = bytes(pm)
            if b:
                nw, nk = r.write_image(app4)
                check(nw >= 1, "the %s has no BL2, so the application is written over that word" % b.id)
            else:
                before = len(radio.writes)
                try:
                    r.write_image(app4)
                    check(False, "an unknown radio keeps the BL2 guard")
                except Refusal as e:
                    check(len(radio.writes) == before and "install image" in str(e), "unknown radio guard: %s" % e)
        check(r.mem_size("progmem") == prof["progmem"], "the %s's program flash is %d KB" % (prof["name"], prof["progmem"] >> 10))
        if prof["nand"]:
            check(r.mem_size("nand") == MEM["nand"][3], "an SPI NAND the driver's table doesn't know: the largest size")
            r._nand_size, radio.nand_id = None, b"\x98\xC2"
            check(r.mem_size("nand") == 128 << 20, "a 1 Gbit SPI NAND (98 C2) is 128 MB")
            out = io.BytesIO()
            r.dump(out, "nand", 0, 16 * SECTOR)
            check(out.getvalue() == bytes(nand), "NAND read through the stub's NAND path")
            # a block whose ECC fails: op 09 and op 07 answer ECC there; its sectors are read raw, listed, and verify
            # passes without them
            radio.ecc = {5 * SECTOR, 6 * SECTOR, 12 * SECTOR}
            out = io.BytesIO()
            r.dump(out, "nand", 0, 16 * SECTOR)
            check(out.getvalue() == bytes(nand), "NAND sectors whose ECC fails are read as the chip holds them")
            check(r.ecc == sorted(radio.ecc) and radio.ecc_reads == 3, "the ECC sectors are listed, each asked for once")
            check(r.verify("nand", bytes(nand), 0, set(r.ecc)) == [], "verify skips the known ECC sectors")
            check(r.verify("nand", bytes(nand), 0) == sorted(radio.ecc) and r.ecc_failed == sorted(radio.ecc),
                  "verify without them counts them as differing and names them")
            radio.ecc = set()
        else:
            try:
                r.dump(io.BytesIO(), "nand", 0, SECTOR)
                check(False, "NAND refused on a radio without one")
            except DumpError:
                pass
    # GD-88 B: the image pinned to UART3 with no latch, key or LEDs; through A's bridge; refusals
    pb = univ_for_board(univ, C7_BOARDS["gd88b"])
    words = [int.from_bytes(pb[o:o + 4], "little") for o in (0x8C, 0x9C, 0xA0, 0xA8, 0xAC)]
    check(words == [0x14090000, 255, 255, 16, 49], "gd88b image: UART3, no latch or key, its LEDs (%s)" % words)
    pa = univ_for_board(univ, C7_BOARDS["gd88"])
    words = [int.from_bytes(pa[o:o + 4], "little") for o in (0x8C, 0x9C, 0xA0, 0xA8, 0xAC)]
    check(words == [0, 45, 44, 255, 255], "gd88 image: both UARTs, latch and key, no LEDs (%s)" % words)
    check(univ_layout(pb) == univ_layout(univ) and pb[:0x80] == univ[:0x80] and pb[0xC0:] == univ[0xC0:],
          "the patch touches the parameter block only")
    bridge = FakeBridged(images, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
    bridge.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    r = Radio(bridge, log=quiet)
    check(r.bridge_start(2, None, LOAD_ADDR, "gd88b") is False, "B answering A: its BL2 loads the stub")
    r.configure("gd88b")
    check(bridge.bridged and bridge.running and bytes(bridge.loaded[:len(pb)]) == pb, "gd88b stub loaded through the bridge")
    check(r.configured is C7_BOARDS["gd88b"] and bridge.configs[-1][10:12] == bytes([16, 49]), "gd88b configured, its LEDs")
    r.reset_chip()
    t_last = bridge.wire[-1][0]
    r.bridge_exit()
    t_done = time.monotonic()
    t_exit, sent = bridge.wire[-1]
    check(bridge.exited and sent == bytes([0x7E, 0xE7, 0x81, 0x18]), "the bridge ends on exactly 7E E7 81 18 in one write")
    check(t_exit - t_last >= 0.005 and t_done - t_exit >= 0.005,
          "quiet around the exit sequence (%.1f ms before, %.1f ms after)" % ((t_exit - t_last) * 1e3, (t_done - t_exit) * 1e3))
    # B left in a stub by an earlier run: it doesn't answer A and is silent on the line, and the stub answers HELLO
    left = FakeBridged(images, flags=0x05, in_stub=True)
    left.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    r = Radio(left, log=quiet)
    check(r.bridge_start(2, None, LOAD_ADDR, "gd88b") is True and not left.loaded, "B's stub from an earlier run is used")
    # B not answering A but in its BL2 (greeting): loaded as usual
    late = FakeBridged(images, flags=0x05, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
    late.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    r = Radio(late, log=quiet)
    check(r.bridge_start(2, None, LOAD_ADDR, "gd88b") is False and late.running and bytes(late.loaded[:len(pb)]) == pb,
          "B silent to A but in its BL2: the stub is loaded")
    for flags, what in ((0x00, "no second receiver"), (0x03, "no bridge")):
        try:
            Radio(FakeBridged(images, flags=flags), log=quiet).rx2_bridge()
            check(False, "a radio with %s is refused" % what)
        except DumpError as e:
            check(what in str(e), "refused: %s" % e)
    # GD-88 B through the stub on A (PASS): UART3's pins, PASS, rx2 STUB, B's BL2 loads the stub; the exit
    # sequence gives the cable back to A's stub
    b = FakeRadio(images, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
    b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    fp = FakePass(b)
    r = Radio(fp, log=quiet)
    check(r.pass_start("gd88b", 2, None, LOAD_ADDR) is False, "PASS: B's BL2 loads the stub")
    check(fp.mem[0x11000034] == 0x6010, "PASS: UART3's pins set, the rest kept (0x%X)" % fp.mem[0x11000034])
    check(fp.pass_args == bytes.fromhex("14090000") + PASS_IDLE_MS.to_bytes(4, "big") + PASS_GUARD_MS.to_bytes(4, "big"),
          "PASS: UART3, the idle and guard times")
    r.configure("gd88b")
    check(b.running and bytes(b.loaded[:len(pb)]) == pb and r.configured is C7_BOARDS["gd88b"], "PASS: gd88b stub loaded and configured")
    r.reset_chip()
    t_last = fp.wire[-1][0]
    ok = r.pass_exit()
    t_exit = next(t for t, d in reversed(fp.wire) if d == BRIDGE_EXIT)
    check(ok and fp.exits == 1 and not fp.passing, "PASS ends on the exit sequence, A's stub confirms")
    check(t_exit - t_last >= 0.005, "quiet before the exit sequence (%.1f ms)" % ((t_exit - t_last) * 1e3))
    r.reset_chip()
    check(fp.resets == 1, "A reset after PASS")
    # The cable at the UARTs' whole-divisor rate while it passes, its own again after (a 36 MHz clock: 112500)
    check(whole_rate(36e6, 115200) == 112500 and whole_rate(24e6, 115200) == 115384 and whole_rate(0, 115200) is None,
          "whole_rate: 36 MHz 112500, 24 MHz 115384, no clock none")
    for hz, during in ((36000000, 112500), (24000000, 115200)):
        b = FakeRadio(images, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
        b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        fp = FakePass(b, t_hz=hz)
        r = Radio(fp, log=quiet)
        r.uart_hz = 34000000                    # measured wrong before: every pass measures again
        r.pass_start("gd88b", 2, None, LOAD_ADDR)
        check(fp.baudrate == during, "PASS at %d MHz: the cable at %d baud (%d)" % (hz // 10**6, during, fp.baudrate))
        pace = int(whole_rate(hz, 115200) * PASS_PACE)
        n, t0 = len(fp.wire), time.monotonic()
        r.send(bytes(300))                      # B's stub skips bytes until a frame starts
        sizes = [len(d) for _, d in fp.wire[n:]]
        check(r.pass_pace == pace and sizes == [128, 128, 44] and fp.wire[-1][0] - t0 >= 256 * 10 / pace * 0.95,
              "PASS at %d MHz: a long frame in pieces under %d bit/s (%s)" % (hz // 10**6, pace, sizes))
        r.pass_exit()
        check(fp.baudrate == 115200, "after PASS at %d MHz: 115200 again (%d)" % (hz // 10**6, fp.baudrate))
    # The clock's samples with requests that leave late: the right clock or none, never another
    def clock_samples(mhz, n, out, back):
        at, t = [], 0.0
        for i in range(n):
            there = t + out(i)
            got = there + back(i)
            at.append((t, got, -int((5 + there) * mhz * 1e6) & 0xFFFFFFFF))
            t = got + CLOCK_PAUSE
        return at
    rng = random.Random(7)
    for mhz in (24, 36, 84):
        check(clock_mhz(clock_samples(mhz, 12, lambda i: 0.001, lambda i: 0.016)) == mhz, "clock %d MHz: replies held 16 ms" % mhz)
        check(clock_mhz(clock_samples(mhz, 24, lambda i: 0.001 if i else 0.018, lambda i: 0.003)) == mhz,
              "clock %d MHz: the first request 17 ms late" % mhz)
        late = {clock_mhz(clock_samples(mhz, 8 + k % 40, lambda i: 0.001 + 0.04 * rng.random(), lambda i: 0.001 + 0.04 * rng.random()))
                for k in range(200)}
        check(late <= {mhz, None}, "clock %d MHz: every request late by another amount (%s)" % (mhz, late))
    check(clock_mhz(clock_samples(36, 3, lambda i: 0.001, lambda i: 0.003)) is None, "clock: too few samples")
    fp = FakePass(FakeRadio(images), b_in_stub=True)
    fp.b.loaded += pb
    fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    r = Radio(fp, log=quiet)
    check(r.pass_start("gd88b", 2, None, LOAD_ADDR) is True and fp.b.loaded == pb, "PASS: B's stub from an earlier run is used")
    fp = FakePass(FakeRadio(images, silent={1}), b_in_stub=True)    # the first HELLO's reply lost on the way
    fp.b.loaded += pb
    fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    r = Radio(fp, log=quiet)
    check(r.pass_start("gd88b", 2, None, LOAD_ADDR) is True and fp.b.loaded == pb,
          "PASS: B's stub from an earlier run is used when its first HELLO reply is lost")
    # A stub that answers but listens on another UART (the main SoC's): refused, nothing configured
    fp = FakePass(FakeRadio(images), b_in_stub=True)
    fp.b.loaded += univ_for_board(univ, C7_BOARDS["gd88"])
    fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    try:
        Radio(fp, log=quiet).pass_start("gd88b", 2, None, LOAD_ADDR)
        check(False, "PASS: another SoC's stub is refused")
    except DumpError as e:
        check("second SoC" in str(e) and not fp.b.configs, "PASS: another SoC's stub is refused (%s)" % e)
    # B's stub without CONFIG, left behind a pass that is still on, is never taken for A's; the exit sequence brings A's back
    fp = FakePass(FakeRadio(images), b_in_stub=True)
    fp.b.loaded += pb
    fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    fp.passing = fp.b_up = True
    r = Radio(fp, log=quiet)
    try:
        fp.exits_lost = PASS_EXIT_TRIES
        r.attach_for("gd88")
        check(False, "B's stub is refused for A")
    except Refusal as e:
        check("second SoC" in str(e) and not fp.b.configs, "B's stub is refused for A (%s)" % e)
    check(r.end_left_pass() and not fp.passing and fp.exits == 1, "a pass left on ends: A's stub answers")
    fp = FakePass(FakeRadio(images))            # B's BL2 greets behind the pass: the boot ROM route for A must not load it
    fp.b.out += b"\x02\x24\x00\x03"
    fp.passing = fp.b_up = True
    check(Radio(fp, log=quiet).end_left_pass() and not fp.passing and not fp.b.loaded,
          "B's greeting behind a left pass gets no stub")
    for lost, ok in ((2, True), (9, False)):    # the sequence itself lost on the cable: sent again, not for ever
        for running in (False, True):           # B silent, or its stub answering through the pass
            fp = FakePass(FakeRadio(images), b_in_stub=running)
            if running:
                fp.b.loaded += pb
                fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
            fp.passing = fp.b_up = True
            fp.exits_lost = lost
            check(Radio(fp, log=quiet).end_left_pass() is ok and fp.passing is not ok, "%d exit sequences lost" % lost)
    fp = FakePass(FakeRadio(images))
    fp.passing = fp.b_up = True
    fp.exits_lost = 1
    r = Radio(fp, log=quiet)
    r.attach(left_pass=True)
    check(not fp.passing, "--attach ends a pass left on")

    def left_run(fp, *args, on=True):           # the command line, on: a pass left on. (error, what it printed)
        said, keep, had = io.StringIO(), globals()["open_port"], sys.modules.get("serial")
        fp.passing = fp.b_up = on
        fp.close = lambda: None
        try:
            globals()["open_port"] = lambda *_: fp
            sys.modules["serial"] = types.SimpleNamespace(SerialException=OSError)
            with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
                main(["cable", "--wait", "2", "--peek", "0x11000034:4", *args], raise_errors=True)
        except (DumpError, OSError) as e:
            return e, said.getvalue()
        finally:
            globals()["open_port"] = keep
            if had is None:
                del sys.modules["serial"]
            else:
                sys.modules["serial"] = had
        return None, said.getvalue()

    def left_b(running):
        fp = FakePass(FakeRadio(images), b_in_stub=running)
        if running:
            fp.b.loaded += pb
            fp.b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        return fp

    for args in ([], ["--attach"]):             # no --board: B's stub without CONFIG names none, and gets nothing
        fp = left_b(True)
        e, _ = left_run(fp, *args)
        check(isinstance(e, Refusal) and "second SoC" in str(e) and not fp.b.configs, "no --board, B's stub left: refused (%s)" % e)
    bid = C7_BOARDS["gd88b"]["id"]              # --attach with a board: the pass ends first, B configured or not
    for name, have in (("gd88", 0), ("gd88", bid), ("gd88b", bid)):
        fp = left_b(True)
        fp.b.univ["board"] = have
        fp.board, fp.uart = bytes([C7_BOARDS["gd88"]["id"], 0]), CABLE_UARTS[1]  # A's stub has its CONFIG
        e, said = left_run(fp, "--attach", "--board", name)
        check(e is None and fp.exits, "--attach --board %s, B's stub left (board %d): goes on (%s)" % (name, have, e))
        check(("finish its installation" in said) == (name == "gd88"), "--board %s: B's installation is still to be finished" % name)
    for name, b_left, greets in (("gd88", True, False), ("gd88", False, True), ("gd88", False, False), (None, True, False)):
        fp = left_b(b_left)                     # the pass already ended: --boot reset still asks B, and restarts A
        fp.board, fp.uart = bytes([C7_BOARDS["gd88"]["id"], 1 if C7_BOARDS["gd88"]["nand"] else 0]), CABLE_UARTS[1]
        fp.b.out += ROM_HELLO * (2 if greets else 0)
        e, said = left_run(fp, "--attach", *(["--board", name] if name else []), "--boot", "reset", on=False)
        check(e is None and fp.resets == 1 and not fp.passing and not fp.b.configs, "--boot reset restarts A alone (%s)" % e)
        check(("finish its installation" in said) == (b_left or greets), "--boot reset, B in a loader: %s (%s)" % (b_left or greets, said[-200:]))
        check(not any(w[:2] == b"\xA5\x5A" for _, w in fp.wire), "--boot reset sends B nothing that leaves its firmware")
    fp = left_b(False)                          # RadioFoundry expected, no --board: A's stub, once the pass ended
    e, _ = left_run(fp, "--rfoundry-enter")
    check(isinstance(e, Refusal) and "--board" in str(e), "--rfoundry-enter, no --board, a pass left on: asks for it (%s)" % e)
    fp = left_b(False)                          # B silent: A's stub, found once the pass ended, isn't left waiting for a power-on
    e, said = left_run(fp)
    check(isinstance(e, Refusal) and "--board" in str(e) and "radio OFF" not in said, "no --board, A's stub found: asks for it (%s)" % e)
    for args in ([], ["--attach"], ["--rfoundry-enter"]):       # A's stub with its CONFIG names its radio: goes on
        fp = left_b(False)
        fp.board, fp.uart = bytes([C7_BOARDS["gd88"]["id"], 0]), CABLE_UARTS[1]
        e, said = left_run(fp, *args)
        check("finish its installation" in said, "no --board %s: B's installation is still to be finished" % args)
        check(e is None and fp.exits, "no --board %s, A's configured stub behind a pass: goes on (%s)" % (args, e))
    fp = left_b(True)
    fp.exits_lost = 99
    e, said = left_run(fp, "--board", "gd88b", "--attach", on=False)
    check(fp.passing and "could not end PASS" in said and "is back on" not in said, "a pass that didn't end isn't called ended (%s)" % said.strip()[-120:])
    check(second_soc("gd88") == "gd88b" and second_soc("gd88b") is None and second_soc(None) is None, "second_soc")
    # A request whose header came damaged (no checksum covers it): too long or unknown to the stub, sent again
    fr = FakeRadio(images)
    fr.running, fr.loaded = True, bytearray(pb)
    r, write, hurt = Radio(fr, log=quiet), fr.write, [TOOLONG, BADOP]
    fr.write = lambda b: fr.out.extend(fr.frame(hurt.pop(0), b"")) if hurt else write(b)
    check(r.hello(retries=2) and not hurt, "a damaged request header is sent again")
    hurt[:] = [TOOLONG, BADOP]
    got = io.BytesIO()
    r.dump(got, "progmem", 0, SECTOR)
    check(not hurt and got.getvalue() == images["progmem"][:SECTOR], "so is a streamed read's")
    for st, exc in ((BADOP, StatusError), (TOOLONG, NoReply)):
        hurt[:] = [st] * 9
        try:
            r.hello(retries=2)
            check(False, "status 0x%02X every time ends the request" % st)
        except DumpError as e:
            check(isinstance(e, exc) and len(hurt) == 6, "status 0x%02X every time ends the request (%s)" % (st, e))
    # B's BL2 took the answer in an earlier run whose load broke off: no greeting, the blocks go in at once
    b = FakeRadio(images, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
    b.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
    step, first = b.step, []

    def step_again():                           # block 0 comes twice: a write to the same RAM
        if not b.running and len(b.loaded) == BLOCK and b.inb[:2] == b"\x02\x18" and not first:
            first.append(1)
            b.loaded.clear()
        return step()
    b.step = step_again
    fp = FakePass(b, b_took=True)
    r, t0 = Radio(fp, log=quiet), time.monotonic()
    check(r.pass_start("gd88b", 20, None, LOAD_ADDR) is False and b.running and bytes(b.loaded[:len(pb)]) == pb
          and time.monotonic() - t0 < 10, "PASS: B's BL2 that took the answer before gets the blocks without a greeting")
    fp = FakePass(FakeRadio(images), has_pass=False)
    r = Radio(fp, log=quiet)
    try:
        r.pass_start("gd88b", 2, None, LOAD_ADDR)
        check(False, "a stub without PASS is refused")
    except DumpError as e:
        check("protocol 8" in str(e) and not r.passing, "refused: %s" % e)
    radio = FakeRadio(images, stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
    radio.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": False}
    r = Radio(radio, log=quiet)
    r.start(wait=2)
    try:
        r.configure(sorted(C7_BOARDS)[0])
        check(False, "a stub that ignores CONFIG is caught by the HELLO echo")
    except DumpError:
        try:
            r.write_image(images["progmem"][APP_START:APP_START + SECTOR])
            check(False, "no write after a failed CONFIG")
        except DumpError:
            pass
    # protocol 7: one WRITE request per changed sector, its read-back CRC checked at once; a v6 stub keeps the SPI path
    for wop in (True, False):
        pm = images["progmem"] + b"\xff" * (0x100000 - len(images["progmem"]))
        radio = FakeRadio(dict(images, progmem=pm), stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
        radio.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        radio.write_op = wop
        r = Radio(radio, log=quiet)
        r.start(wait=2)
        r.configure(PLAIN)
        check(r.sector_op == wop, "HELLO v%d: whole-sector writes %s" % (7 if wop else 6, "on" if wop else "off"))
        app = bytes((i * 13 + 5) & 0xFF for i in range(5 * SECTOR)) + b"\xff" * SECTOR + bytes(range(256)) * 4
        radio.images["progmem"] = radio.images["progmem"][:APP_START + 5 * SECTOR] + b"\x00" * SECTOR + radio.images["progmem"][APP_START + 6 * SECTOR:]
        nw, nk = r.write_image(app)
        ok = radio.images["progmem"][APP_START:APP_START + len(app)] == app
        ops = [w[1] for w in radio.writes]
        if wop:
            check(ok and nw == 7 and ops == [0x0E] * 8 + [0x02], "WRITE: each changed sector is one request, the start "
                  "sector's erase first, its first page a page program last (%d written, %s)" % (nw, ops))
            # The application's start sector goes blank first and is written last, its first page after the rest: a
            # stop in between leaves the first page blank, which app_committed reads back from the flash
            addrs = [(w[2], w[3] if w[1] == 0x0E else "page") for w in radio.writes]
            check(addrs[0] == (APP_START, False) and addrs[-2:] == [(APP_START, True), (APP_START, "page")]
                  and all(a != APP_START for a, _ in addrs[1:-2]),
                  "WRITE: the start sector erased first and written last, its first page last of all (%s)" % addrs)
        else:
            progs = [w[2] for w in radio.writes if w[1] == 0x02]
            check(ok and nw == 7 and 0x0E not in ops and ops.count(0x20) == 8 and progs[-1] == APP_START
                  and APP_START not in progs[:-1] and progs[-2] == APP_START + SECTOR - PAGE,
                  "v6 stub: written by SPI requests, the start sector's first page last of all")
        # A stop anywhere in the start sector before its first page: not committed, so no restart and a rerun
        r.flag_plan, real_cmd = None, r._write_cmd

        def cut(mem, tx, what, timeout):
            if tx[0] == 0x02 and int.from_bytes(tx[1:4], "big") == APP_START:
                raise OSError("cable pulled")
            real_cmd(mem, tx, what, timeout)
        r._write_cmd = cut
        app3 = bytes((i * 11 + 9) & 0xFF for i in range(2 * SECTOR))
        try:
            r.write_image(app3)
            check(False, "a stop before the start sector's first page fails the write")
        except OSError:
            body = radio.images["progmem"][APP_START + PAGE:APP_START + SECTOR] == app3[PAGE:SECTOR]
            check(body and not r.app_committed() and r.may_be_incomplete(),
                  "v%d: the start sector's body in, its first page not: not committed" % (7 if wop else 6))
        r._write_cmd = real_cmd
        # A middle sector that went in wrong with no CRC from the stub (protocol 6) is found before the commit
        real_ws = r.write_sector

        def bad_middle(mem, a, sec):
            crc = real_ws(mem, a, sec)
            if a == APP_START + SECTOR and sec:
                img = bytearray(radio.images[mem])
                img[a + 7] ^= 0x40
                radio.images[mem] = bytes(img)
                return None
            return crc
        r.write_sector = bad_middle
        try:
            r.write_image(app)
            check(False, "a middle sector that reads back wrong fails the write")
        except DumpError as e:
            check("0x%X" % (APP_START + SECTOR) in str(e) and not r.app_committed()
                  and radio.images["progmem"][APP_START:APP_START + PAGE] == b"\xff" * PAGE,
                  "v%d: a bad middle sector stops the install before the commit (%s)" % (7 if wop else 6, e))

        # The start sector's body that reads back wrong never gets its first page: no commit mark over a bad body
        def bad_start(mem, a, sec):
            crc = real_ws(mem, a, sec)
            if a == APP_START and sec:
                img = bytearray(radio.images[mem])
                img[a + PAGE + 3] ^= 0x08
                radio.images[mem] = bytes(img)
                return zlib.crc32(bytes(img[a:a + SECTOR])) & 0xFFFFFFFF if crc is not None else None
            return crc
        r.write_sector = bad_start
        try:
            r.write_image(app3)
            check(False, "a start sector body that reads back wrong fails the write")
        except DumpError as e:
            check("3 writes" in str(e) and not r.app_committed()
                  and radio.images["progmem"][APP_START:APP_START + PAGE] == b"\xff" * PAGE,
                  "v%d: a bad start sector body never gets its first page (%s)" % (7 if wop else 6, e))
        r.write_sector = real_ws
        r.write_image(app)
        if wop:
            app2 = app[:SECTOR] + bytes(SECTOR) + app[2 * SECTOR:]
            radio.bad_write = 1
            n0 = r.retried
            nw, _ = r.write_image(app2)
            check(nw == 2 and radio.images["progmem"][APP_START:APP_START + len(app2)] == app2 and r.retried == n0 + 1,
                  "WRITE: a sector that reads back wrong is written again (%d retried)" % (r.retried - n0))
            radio.bad_write = 3
            try:
                r.write_image(app)
                check(False, "a sector that never reads back right fails the write")
            except DumpError as e:
                check("3 writes" in str(e), "WRITE: gives up after 3 tries: %s" % e)
            for st, why in ((NOWEL, "write-protected"), (SPITIMEOUT, "stayed busy")):
                radio.write_status = st
                before = radio.images["progmem"]
                try:
                    r.write_image(app2)
                    check(False, "WRITE status 0x%02X stops the write" % st)
                except DumpError as e:
                    check(why in str(e) and radio.images["progmem"] == before, "WRITE status 0x%02X: %s" % (st, e))
            radio.write_status = 0
            # The link check before the first erase: long frames to the radio arrive damaged, so the install stops
            # with nothing erased or written and the error names the cable
            r.write_image(app[:3 * SECTOR] + bytes(SECTOR) + app[4 * SECTOR:])  # a complete application again
            r.flash_touched = r.link_checked = False
            radio.max_in, before, radio.writes = 1, radio.images["progmem"], []
            try:
                keep_installing(r, lambda: r.write_image(app), log=quiet)
                check(False, "link check: a damaged link stops the install")
            except LinkError as e:
                check(radio.writes == [] and radio.images["progmem"] == before and not r.flash_touched
                      and "USB extension cable" in str(e), "link check: nothing erased or written, the cable named (%s)" % e)
            radio.max_in = None
            # A link that drops mid-install and comes back while the stub runs: the same run carries on with only the
            # sectors still differing; a link that stays down says the radio has no firmware and to keep it on
            real_write, calls = radio.write, [0]

            def drop_once(b, after=[1]):
                if len(b) > 1100 and b[1] == 0x0E and b[10] != 0x80:
                    calls[0] += 1
                    if calls[0] == after[0]:
                        raise OSError("cable pulled")
                return real_write(b)
            radio.write = drop_once
            logs = []
            nw, _ = keep_installing(r, lambda: r.write_image(app2), log=logs.append)
            check(radio.images["progmem"][APP_START:APP_START + len(app2)] == app2 and any("carries on" in m for m in logs),
                  "a drop mid-install: carried on in the same run (%d written, %s)" % (nw, logs))
            radio.write = lambda b: (_ for _ in ()).throw(OSError("cable pulled")) if len(b) > 1100 and b[1] == 0x0E else real_write(b)
            try:
                keep_installing(r, lambda: r.write_image(app), log=quiet)
                check(False, "a link that stays down: raises")
            except UncommittedError as e:
                check("no complete firmware" in str(e) and "Do not switch the radio off" in str(e),
                      "a link that stays down: no firmware, keep it on, said (%s)" % e)
            radio.write = real_write
            # The next command: a new session finds the start sector blank (decided from the flash, not the session)
            # and a link check that fails says the radio may have no firmware, never "nothing was erased"
            r2 = Radio(radio, log=quiet)
            r2.attach()
            r2.configure(PLAIN)
            check(not r2.app_committed(), "after the stop: the start sector reads blank (uncommitted)")
            try:
                r2.restart_firmware()
                check(False, "--boot reset on an uncommitted radio: refused")
            except DumpError as e:
                check("nothing was sent" in str(e), "--boot reset on an uncommitted radio: refused (%s)" % e)
            radio.max_in = 1
            try:
                keep_installing(r2, lambda: r2.write_image(app), log=quiet, tries=2)
                check(False, "a rerun whose link check fails: raises")
            except LinkError as e:
                check(False, "a rerun whose link check fails: said the firmware is intact (%s)" % e)
            except UncommittedError as e:
                check(r2.flash_touched and "nothing was erased" not in str(e) and "Do not switch" in str(e),
                      "a rerun whose link check fails: no firmware, keep it on (%s)" % e)
            radio.max_in = None
            r2 = Radio(radio, log=quiet)
            r2.attach()
            r2.configure(PLAIN)
            nw, _ = keep_installing(r2, lambda: r2.write_image(app), log=quiet)
            check(radio.images["progmem"][APP_START:APP_START + len(app)] == app and r2.app_committed(),
                  "a rerun against the running stub finishes")
            # A stub found left running (RadioFoundry silent) serves only the radio --board names, and the debug link
            # is asked once: rfoundry_enter takes what the caller read
            r3 = Radio(radio, log=quiet)
            asked = []
            r3.dl_request = lambda *a, **k: asked.append(a) or (_ for _ in ()).throw(NoAnswer("silent"))
            other = next(b for b in sorted(C7_BOARDS) if C7_BOARDS[b]["id"] != C7_BOARDS[PLAIN]["id"])
            ncfg = len(radio.configs)
            try:
                r3.rfoundry_enter(board=other, version=debuglink_version(r3))
                check(False, "a stub left running for another radio: refused")
            except DumpError as e:
                check("serves the" in str(e) and "Nothing was sent" in str(e) and len(radio.configs) == ncfg,
                      "a stub left running for another radio: refused, not configured (%s)" % e)
            check(len(asked) == 1, "the debug link asked once on a rerun (%d)" % len(asked))
            # Taken over, a stub left running says nothing about the flash: a healthy radio whose link check then fails
            # hears about the cable (its firmware intact), not that it may have none
            r3 = Radio(radio, log=quiet)
            r3.rfoundry_enter(board=PLAIN, version=(False, None))
            check(not r3.flash_touched and r3.configured is not None, "a stub left running for this radio: taken over, "
                  "the flash judged from the radio")
            radio.max_in, before = 1, radio.images["progmem"]
            try:
                keep_installing(r3, lambda: r3.write_image(app2), log=quiet)
                check(False, "a healthy radio's stub left running, a damaged link: refused")
            except LinkError as e:
                check(radio.images["progmem"] == before, "a healthy radio's stub left running, a damaged link: the "
                      "cable named, firmware intact (%s)" % e)
            except DumpError as e:
                check(False, "a healthy radio's stub left running: said the firmware may be gone (%s)" % e)
            radio.max_in = None
            # A USB serial adapter that enumerated again: the old port is dead, reconnect opens it again and the stub
            # still answers there
            class Gone:
                timeout, baudrate = 0.1, 115200

                def write(self, b):
                    raise OSError("device disconnected")

                def read(self, n):
                    raise OSError("device disconnected")

                def reset_input_buffer(self):       # what pyserial's flush raises on a device that is gone
                    raise type("error", (Exception,), {"__module__": "termios"})(6, "Device not configured")

                def close(self):
                    pass
            opened = []
            r5 = Radio(Gone(), log=quiet, reopen=lambda: opened.append(1) or radio)
            r5.attach = lambda *a, **k: check(False, "a port gone: reconnect searched rates on the dead port")
            try:
                r5.reconnect()
                check(opened and r5.port is radio, "a port gone and back: reconnect opened the port again (%d)" % len(opened))
            except DumpError as e:
                check(False, "a port gone and back: reconnect did not open the port again (%s)" % e)
            except Exception as e:
                check(False, "a port gone and back: reconnect let %r out" % e)
            # The link check reads the bootloader area below APP_START, never the start sector a stopped install left
            # blank (a blank sector compresses to nothing and checks no long frame)
            seen, real_sectors = [], r3.sectors
            r3.sectors = lambda mem, a, n, compress=True: seen.append((a, n)) or real_sectors(mem, a, n, compress=compress)
            moved = sum(r3.link_blocks(8))
            check(seen and all(LINK_READ_AT <= a and a + n * SECTOR <= APP_START for a, n in seen) and moved > 0,
                  "the link check reads sectors below APP_START (%s, %d bytes)" % (seen, moved))
            # Silent on the port (no debug link, no stub): a HELLO at each rate a stub may have been left at, on
            # the same port (no port search), then NoAnswer
            asked, rates = [], []
            r4 = Radio(radio, log=quiet)
            r4.hello = lambda retries=0: (asked.append(retries), rates.append(getattr(radio, "baudrate", None)),
                                          (_ for _ in ()).throw(DumpError("silent")))[2]
            r4.reopen = lambda: check(False, "no answer: another port opened")
            r4.drain = lambda *a: None
            try:
                r4.rfoundry_enter(board=PLAIN, version=(False, None))
                check(False, "nothing answers: raises")
            except NoAnswer:
                check(len(asked) == 9 and 921600 in rates and rates[-1] == 115200,
                      "nothing answers: a HELLO at each rate on the same port, then NoAnswer (%s)" % rates)
            # A stub left at a raised rate is found there (the rate search --attach has)
            r4b = Radio(radio, log=quiet)
            r4b.drain = lambda *a: None
            r4b.hello = lambda retries=0: (7, 1032) if getattr(radio, "baudrate", None) == 460800 else (
                _ for _ in ()).throw(DumpError("silent"))
            r4b.check_left_board = lambda board: None
            r4b.take_left_running(PLAIN)
            check(radio.baudrate == 460800, "a stub left at 460800 baud is taken over there")
            radio.baudrate = 115200
            lo, hi = WRITE_OK["progmem"][0]
            r.write_flash("progmem", lo, bytes(range(256)) * 16 * ((hi - lo) // SECTOR))
            r.erase_sectors("progmem", lo, hi)
            check(radio.images["progmem"][lo:hi] == b"\xff" * (hi - lo), "WRITE without data erases the sector")
            try:
                r.write_flash("progmem", 0x1000, b"\0" * SECTOR)
                check(False, "WRITE outside the allowed regions refused")
            except DumpError:
                pass
    # keep_installing's tries: a reconnect that fails uses a try and the next one is tried within the budget; the
    # count said is the one used, and the final message carries what stopped the install, never a reconnect's advice
    class Stopped:
        flash_touched = True
        may_be_incomplete = Radio.may_be_incomplete

        def __init__(self, fails):
            self.fails, self.reconnects = fails, 0

        def reconnect(self):
            self.reconnects += 1
            if self.reconnects <= self.fails:
                raise DumpError("power-cycle the radio: it needs its bootloader's update mode")
    runs = []

    def stop_once():
        runs.append(1)
        rad.run_wrote = True
        if len(runs) == 1:
            raise OSError("cable pulled")
        return 1, 0

    def cut():
        rad.run_wrote = True
        raise OSError("cable pulled")
    rad = Stopped(1)
    check(keep_installing(rad, stop_once, log=quiet) == (1, 0) and rad.reconnects == 2 and len(runs) == 2,
          "keep_installing: a reconnect that fails is tried again within the tries (%d reconnects)" % rad.reconnects)
    for tries in (2, 3):
        rad = Stopped(9)
        try:
            keep_installing(rad, cut, log=quiet, tries=tries)
            check(False, "keep_installing: a link that stays down raises")
        except UncommittedError as e:
            check("%d tries" % tries in str(e) and "power-cycle" not in str(e) and "cable pulled" in str(e)
                  and "Do not switch the radio off" in str(e),
                  "keep_installing, %d tries: the count used, the stop's cause, no power cycle (%s)" % (tries, e))
    # A refusal (wrong image, wrong radio, the codec guard) is the same on every try: it passes through as itself,
    # tried once, even on a radio that may have no complete firmware; so does a check that fails before any write
    for err in (Refusal("image is 2000000 bytes: it must fit"), DumpError("op 0x07: refused")):
        rad, runs = Stopped(0), []
        try:
            keep_installing(rad, lambda: runs.append(1) or (_ for _ in ()).throw(err), log=quiet)
            check(False, "keep_installing: a failure before any write raises")
        except UncommittedError as e:
            check(not isinstance(err, Refusal) and len(runs) == 1 and str(err) in str(e),
                  "keep_installing: %s tried once, its own text kept (%d runs, %s)" % (type(err).__name__, len(runs), e))
        except DumpError as e:
            check(e is err and len(runs) == 1 and rad.reconnects == 0,
                  "keep_installing: a refusal passes through as itself, once (%d runs)" % len(runs))
    # A link fault before this run wrote anything is not tried again either (a rerun would erase nothing new)
    rad, runs = Stopped(0), []
    try:
        keep_installing(rad, lambda: runs.append(1) or (_ for _ in ()).throw(OSError("cable pulled")), log=quiet)
    except UncommittedError as e:
        check(len(runs) == 1 and rad.reconnects == 0, "keep_installing: a link fault before any write: no retry (%d)" % len(runs))
    # The one "may be incomplete" fact and the one way out of the loader, on a radio through the real write path
    def plain_radio():
        pm = images["progmem"] + b"\xff" * (0x100000 - len(images["progmem"]))
        fake = FakeRadio(dict(images, progmem=pm), stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
        fake.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        rr = Radio(fake, log=quiet)
        rr.start(wait=2)
        rr.configure(PLAIN)
        rr.link_checked = True
        return fake, rr
    new_app = bytes((i * 7 + 3) & 0xFF for i in range(3 * SECTOR))
    fake, rr = plain_radio()
    real, calls = rr.read_sums_blank, []

    def sums_then_drop(mem, a):     # the pre-erase read loses the link (read_state reads the first page)
        calls.append(a)
        if len(calls) == 1:
            raise NoReply("no clean reply")
        return real(mem, a)
    rr.read_sums_blank = sums_then_drop
    try:
        keep_installing(rr, lambda: rr.write_image(new_app), log=quiet)
        check(False, "a link fault on the read before the first erase raises")
    except UncommittedError as e:
        check(False, "a link fault before the first erase: said the radio may have no firmware (%s)" % e)
    except NoReply:
        check(not rr.may_be_incomplete() and not [w for w in fake.writes if w[0] == "progmem"],
              "a link fault on the read before the first erase: the radio as it was, not 'may be incomplete'")
    rr.read_sums_blank = real
    fake, rr = plain_radio()
    rr.flash_touched = True         # what an earlier run believed: read from the radio again at the start of this one
    rr.write_image(fake.images["progmem"][APP_START:APP_START + 3 * SECTOR])
    check(not rr.may_be_incomplete(), "each run reads the radio's commit state again")
    fake.images["progmem"] = fake.images["progmem"][:APP_START] + b"\xff" * SECTOR + fake.images["progmem"][APP_START + SECTOR:]
    rr.flash_touched, jumped, reset = False, [], []
    rr.jump, rr.reset_chip = jumped.append, lambda: reset.append(1)
    for how in (None, 0x0300C000):
        try:
            rr.leave_loader(jump=how)
            check(False, "leaving the loader of an uncommitted radio is refused")
        except Refusal:
            check(not jumped and not reset and rr.may_be_incomplete(),
                  "--boot %s on an uncommitted radio: refused, nothing sent" % ("reset" if how is None else "jump"))
    rr.read_commit_page = lambda: (_ for _ in ()).throw(NoReply("no clean reply"))
    rr.flash_touched = False
    try:
        rr.leave_loader(jump=0x0300C000)
        check(False, "a jump whose commit read fails is refused")
    except NoReply:
        check(not jumped, "a jump whose commit read fails: nothing sent (fails closed)")
    rr.flash_touched = True
    rr.leave_loader(jump=0x20000)
    check(jumped == [0x20000], "--boot jump into RAM goes out with no commit check, on an uncommitted radio too")
    jumped.clear()
    import inspect
    body = inspect.getsource(main)
    check("radio.jump(" not in body and body.count("radio.reset_chip(") == 1 and body.count("radio.leave_loader(") == 2
          and body.index("radio.pass_exit()") < body.index("radio.reset_chip("),
          "every --boot leaves the loader through leave_loader (the main SoC after PASS alone is reset as it is)")
    # A rerun's link check on a radio that may be incomplete falls back to the home rate as a first install's does
    fake, rr = plain_radio()
    rr.flash_touched, seen = True, []
    rr.raised = lambda: not seen
    rr.fall_back = seen.append

    def flaky():
        if not seen:
            raise LinkLost("the cable or USB link to the radio is unreliable")
    rr._check_link = flaky
    rr.check_link()
    check(len(seen) == 1, "a rerun's link check that fails at a raised rate is tried again at the home rate")
    # Ctrl-C past the first erase: the no-firmware note, as the STM32F4 tool says it
    fake, rr = plain_radio()
    real_ws = rr.write_sector

    def stop_after_erase(mem, a, data):
        real_ws(mem, a, data)
        raise KeyboardInterrupt
    rr.write_sector = stop_after_erase
    err = io.StringIO()
    try:
        install_app(rr, new_app, err=err)
        check(False, "Ctrl-C stops the install")
    except KeyboardInterrupt:
        check("Do not switch the radio off" in err.getvalue(), "Ctrl-C after the erase: the no-firmware note (%r)" % err.getvalue())
    # A refusal on a radio whose install stopped part way: the no-firmware note with it (as f4stub.run); on a complete
    # radio the refusal alone
    for blank in (True, False):
        fake, rr = plain_radio()
        if blank:
            pm = bytearray(fake.images["progmem"])
            pm[APP_START:APP_START + PAGE] = b"\xff" * PAGE
            fake.images["progmem"] = bytes(pm)

        def refuse(*x, **k):
            rr.read_state()
            raise Refusal("the build would write over a protected region: nothing was written")
        rr.write_image = refuse
        try:
            install_app(rr, new_app, again="run the same rfoundry flash command again")
            check(False, "a refusal stops the install")
        except Refusal as e:
            noted = "no complete firmware" in str(e) and "Do not switch the radio off" in str(e)
            check("protected region" in str(e) and noted == blank and (not blank or "rfoundry flash command" in str(e)),
                  "a refusal %s: the no-firmware note %s (%s)" % ("after a stopped install" if blank else "on a complete radio",
                                                                  "added" if blank else "left out", e))
    # The state is read before any step that can fail; a read that fails counts the radio as maybe incomplete
    fake, rr = plain_radio()
    pm = bytearray(fake.images["progmem"])
    pm[APP_START:APP_START + SECTOR] = b"\xff" * SECTOR          # an earlier install stopped part way
    fake.images["progmem"] = bytes(pm)
    rr.check_id = lambda *a: (_ for _ in ()).throw(DumpError("JEDEC id read failed"))
    try:
        rr.write_image(new_app)
        check(False, "a failed id check stops the install")
    except DumpError:
        check(rr.may_be_incomplete(), "a stopped install read before the id check: the no-firmware wording")
    fake, rr = plain_radio()
    rr.read_commit_page = lambda: (_ for _ in ()).throw(NoReply("no clean reply"))
    try:
        rr.write_image(new_app)
        check(False, "a failed state read stops the install")
    except NoReply:
        check(not rr.may_be_incomplete(), "a state read that fails, nothing erased: not 'may be incomplete'")
    # A rerun's read-only phase that loses the link is tried again: any run since the first erase counts
    fake, rr = plain_radio()
    runs = []
    rr.reconnect = lambda: None

    def drops():
        runs.append(1)
        if len(runs) == 1:
            rr.flash_touched = rr.run_wrote = True
            raise NoReply("the link dropped after the erase")
        if len(runs) == 2:
            raise NoReply("the link dropped in the rerun's reads")
        return (1, 0)
    check(keep_installing(rr, drops, log=quiet) == (1, 0) and len(runs) == 3,
          "a drop in a rerun's reads, before its own erase, is tried again (%d runs)" % len(runs))
    # A verified install is complete: a restart that then loses the link does not say "no complete firmware"
    fake, rr = plain_radio()
    steps = []
    nw, _ = rr.write_image(new_app, progress=lambda n, t: steps.append((n, t)))
    check(not rr.may_be_incomplete(), "the commit written and verified: complete again")
    check(steps and steps[-1] == (nw, nw) and all(t == nw for _, t in steps),
          "the progress count takes in the start sector written last: %s for %d" % (steps, nw))
    rr.read_commit_page = lambda: (_ for _ in ()).throw(NoReply("no clean reply"))
    try:
        rr.leave_loader()
        check(False, "a restart whose read fails raises")
    except NoReply:
        check(not rr.may_be_incomplete(), "a failed restart after a verified install keeps it complete")
    # ... and is reported done, the radio restarted by hand (the web flasher's verified_no_restart)
    said = []
    check(restart_after_install(rr, log=said.append) is False and said and "complete and verified" in said[0]
          and "off and on" in said[0], "a verified install whose restart read fails: done, restart by hand (%s)" % said)
    rr.read_commit_page = lambda: b"\x01" * PAGE
    rr.reset_chip = lambda: (_ for _ in ()).throw(NoReply("the link went with the reset"))
    rr.poke = lambda *a: None
    check(restart_after_install(rr, log=said.append) is True and len(said) == 1,
          "a restart whose link goes with the reset: restarted, no by-hand note")
    body = inspect.getsource(main)
    check("restart_after_install(radio" in body and "leave_untouched(radio" in body,
          "--write-app --boot reset reports a verified install done; a failed link check restarts the radio")
    check('"\\rwriting: %d of %d sectors written" % (i, n)' in body,
          "--write-app's progress line counts sectors written so far (progress gives done, total), never N+1 of N")
    # After a link check that failed with nothing erased the radio is restarted into its firmware as it was
    fake, rr = plain_radio()
    reset, said = [], []
    rr.reset_chip = lambda: reset.append(1)
    rr.read_state()
    leave_untouched(rr, PLAIN, log=said.append)
    check(reset and "restarted" in said[0], "a failed link check, nothing erased: the radio restarted (%s)" % said)
    # ... also when the check stopped in the middle of a streamed read: at a low rate the rest arrives for seconds, and
    # the restart's own replies must not be lost in it
    fake, rr = plain_radio()
    tail, real_read = [0.0], fake.read
    fake.read = lambda n: b"\x55" * min(n, 64) if time.monotonic() < tail[0] else real_read(n)

    def cut_stream(count):
        tail[0] = time.monotonic() + 1.0
        raise FrameError("frame checksum")
        yield
    rr.link_blocks = cut_stream
    reset, said = [], []
    rr.reset_chip = lambda: reset.append(1)
    try:
        rr.check_link()
        check(False, "a link check stopped mid-stream raises")
    except LinkError as e:
        check("restarted" not in str(e), "a failed link check doesn't claim the restart before it is done (%s)" % e)
    leave_untouched(rr, PLAIN, log=said.append)
    check(reset and "was restarted" in said[0], "a link check stopped mid-stream: the radio restarted (%s)" % said)
    # --attach to a loader configured for another radio: refused before CONFIG (main attaches through attach_for)
    other = next(k for k, b in C7_BOARDS.items() if b["id"] != C7_BOARDS[PLAIN]["id"])
    fake, rr = plain_radio()
    rr = Radio(fake, log=quiet)
    try:
        rr.attach_for(other)
        check(False, "--attach, a loader serving another radio: refused")
    except Refusal as e:
        check("serves the" in str(e) and rr.configured is None and fake.univ["board"] == C7_BOARDS[PLAIN]["id"],
              "--attach, a loader serving another radio: refused, its configuration kept (%s)" % e)
    for same in (PLAIN, None):
        rr = Radio(fake, log=quiet)
        rr.attach_for(same)
        check(rr.configured["id"] == C7_BOARDS[PLAIN]["id"], "--attach, --board %s: attached and configured" % same)
    import inspect
    check("radio.attach()" not in inspect.getsource(main).replace("# ", ""), "main attaches through attach_for only")
    # A rerun with no --board and RadioFoundry silent: the HR_C7000 loader left running answers the shared HELLO probe
    # as itself, so pick_route attaches and this side serves it; its own reply names the radio (take_left_running)
    fake, rr = plain_radio()
    a = argparse.Namespace(board=None, rfoundry_enter=True, attach=False)
    pick_route(Radio(fake, log=quiet), a, log=quiet)
    check(a.attach and not a.rfoundry_enter and not a.f4_stub and a.board is None,
          "a rerun with no --board: the HR_C7000 loader left running is attached to, on this side")
    rr = Radio(fake, log=quiet)
    rr.rfoundry_enter(version=(False, None))
    check(rr.configured is not None and rr.configured["id"] == C7_BOARDS[PLAIN]["id"],
          "a rerun with no --board: taken over, the radio from the loader's reply")
    # Nothing answers: the words fit the port (no UART on a USB radio, no boot ROM load either), --board named
    for kind in ("usb", "cable", None):
        words = nothing_answers_text(kind)
        check("--board" in words and ("UART0" in words) == (kind != "usb") and ("boot ROM" in words) == (kind == "cable"),
              "nothing answers on a %s port: %s" % (kind or "unknown", words))
    check(port_kind(fake) is None and port_kind(argparse.Namespace(port="rfc2217://x:7001")) is None,
          "a stand-in or network port: kind unknown")
    # A refusal from the loader left running passes on as it is, whatever its words; other failures say no answer
    for exc, want in ((Refusal("pass --board"), Refusal), (DumpError("left running, then silent"), NoAnswer)):
        rr = Radio(fake, log=quiet)
        rr.take_left_running = lambda board, exc=exc: (_ for _ in ()).throw(exc)
        try:
            rr.rfoundry_enter(board=PLAIN, version=(False, None))
        except DumpError as e:
            check(type(e) is want, "a left-running take-over failing with %s: %s" % (type(exc).__name__, type(e).__name__))
    # Losing the raised rate for good on a radio that may be incomplete: never "power-cycle"
    saved_forget = globals()["forget_baud"]
    globals()["forget_baud"] = lambda *a: None
    try:
        for touched in (True, False):
            fake, rr = plain_radio()
            rr.flash_touched, rr.link_window, rr.home_baud = touched, 0, 115200
            rr.rate, rr.set_timeout, rr.exchange = (lambda: 921600), (lambda t: None), (lambda op: (0xFF, b""))
            try:
                rr.fall_back("test")
                check(False, "a stub that never answers at home raises")
            except DumpError as e:
                check(("power-cycle" in str(e)) != touched, "home rate lost, touched %s: %s" % (touched, e))
    finally:
        globals()["forget_baud"] = saved_forget
    import io
    out = line_buffered(io.TextIOWrapper(io.BytesIO()))
    check(out.line_buffering, "stdout is line buffered, so progress reaches a pipe as it happens")
    # raised rates (protocol 7): auto finds the fastest rate that carries full frames both ways and remembers it; a rate
    # that stops holding is given up by silence alone, because the stub goes home when its link goes quiet
    import io
    import shutil
    import tempfile
    saved = {k: globals()[k] for k in ("LINK_WINDOW", "PROOF_ROUNDS", "BAUD_CACHE")}
    tmp = tempfile.mkdtemp()
    globals().update(LINK_WINDOW=0.2, PROOF_ROUNDS=1, BAUD_CACHE=os.path.join(tmp, "baud.json"))

    def v7(max_baud, max_in=None):
        pm = images["progmem"] + b"\xff" * (0x100000 - len(images["progmem"]))
        radio = FakeRadio(dict(images, progmem=pm), stub_len=(len(univ) + BLOCK - 1) // BLOCK * BLOCK)
        radio.univ = {"run": 0x30000, "end": lay[1], "board": 0, "flags": 0, "honor": True}
        radio.write_op, radio.t_hz, radio.max_baud, radio.max_in = True, 84e6, max_baud, max_in
        r = Radio(radio, log=quiet)
        r.start(wait=2)
        r.configure(PLAIN)
        return radio, r

    try:
        radio, r = v7(600000, max_in=400000)
        check(not r.set_baud(437500) and r.rate() == 115200 and 437500 in r.bad_rates and r.hello()[0] == 7,
              "a rate whose replies hold but whose long frames to the radio are damaged is refused")
        radio, r = v7(600000, max_in=400000)
        got = r.auto_baud()
        check(got == 375000 and radio.stub_baud == 375000 and r.home_baud == 115200 and recall_baud(r.baud_key()) == 375000,
              "auto: the fastest rate that holds both ways, remembered (%s, tried %s)" % (got, radio.baud_log))
        radio, r = v7(600000, max_in=400000)
        check(r.auto_baud() == 375000 and [x for x in radio.baud_log if x.startswith("to")] == ["to 375000"],
              "auto: the remembered rate is tried first and alone (%s)" % radio.baud_log)
        want = r.sums("progmem", APP_START, 2)
        radio.max_baud = 300000                         # the cable gets worse mid-session
        check(r.sums("progmem", APP_START, 2) == want and r.rate() == 115200 and radio.stub_baud == 115200
              and "home" in radio.baud_log and recall_baud(r.baud_key()) is None,
              "a raised rate that stops holding: both sides go home by silence, the request is answered, the rate "
              "is forgotten (%s)" % radio.baud_log)
        radio, r = v7(600000, max_in=400000)
        check(r.auto_baud() == 375000, "auto again after the rate was forgotten")
        check_id = r.check_id                           # worse once the streamed read (op 09) is under way, not before

        def worse(mem):
            check_id(mem)
            radio.max_baud = 300000
        r.check_id = worse
        out = io.BytesIO()
        r.dump(out, "progmem", APP_START, APP_START + 2 * PACK * SECTOR)
        check(out.getvalue() == radio.images["progmem"][APP_START:APP_START + 2 * PACK * SECTOR] and r.rate() == 115200
              and radio.stub_baud == 115200, "a raised rate that stops holding during a streamed read: the read goes home "
              "and finishes there (%s)" % radio.baud_log)
        radio, r = v7(150000)
        check(r.auto_baud() == 115200 and r.rate() == 115200 and recall_baud(r.baud_key()) == 0 and r.hello()[0] == 7,
              "auto: nothing faster holds, so the link stays at the home rate and that is remembered")
        radio, r = v7(150000)
        check(r.auto_baud() == 115200 and not radio.baud_log, "auto: a cable known to hold nothing faster is not tried again")
    finally:
        globals().update(saved)
        shutil.rmtree(tmp, ignore_errors=True)
    # an old stub (HELLO without the v6 fields): no CONFIG, writes allowed as before
    radio = FakeRadio(images, stub_len=len(stub))
    r = Radio(radio, log=quiet)
    r.start(wait=2, stub=stub)
    r.configure(sorted(C7_BOARDS)[0])
    check(r.v6 is None and not radio.configs, "an old stub gets no CONFIG")
    r.write_image(images["progmem"][APP_START:APP_START + SECTOR], replace_stage=True)
    # the board named still brings its protected regions
    for p in (x for x in C7_BOARDS[sorted(C7_BOARDS)[0]]["protect"] if x["mem"] in PROTECT_MEM.values()):
        mem = next(m for m, n in PROTECT_MEM.items() if n == p["mem"])
        try:
            r.check_write_range(mem, p["start"] - p["start"] % SECTOR, p["start"] - p["start"] % SECTOR + SECTOR)
            check(False, "an old stub: a protected region still refused")
        except DumpError as e:
            check("protected region" in str(e), "an old stub: a protected region still refused (%s)" % e)
    # a line that never goes quiet (a faulty cable): the wait for quiet ends, and attach says why instead of trying on
    class NoisyPort:
        timeout = 0.05
        baudrate = 115200

        def read(self, n):
            time.sleep(0.002)
            return b"\x55"

        def write(self, b):
            return len(b)

        def reset_input_buffer(self):
            pass

    noisy = Radio(NoisyPort(), log=quiet)
    noisy.DRAIN_LIMIT = 0.2
    t0 = time.monotonic()
    try:
        noisy.attach()
        check(False, "a line that never goes quiet ends the attach")
    except LineNoise as e:
        check("never goes quiet" in str(e) and "cable" in str(e), "a noisy line is named with what to do (%s)" % e)
    except DumpError as e:
        check(False, "a noisy line is LineNoise, not %r" % e)
    check(time.monotonic() - t0 < 2, "the wait for a quiet line ends")
    # pick_route: --attach and --rfoundry-enter take the route what answers needs
    import f4stub

    class Answers:
        def __init__(self, hello=None, version=None):
            self.hello, self.version = hello, version

        def exchange(self, op, payload=b"", timeout=1.0):
            return (OK, self.hello) if self.hello else (None, "no reply")

        def dl_request(self, op, payload):
            if self.version is None:
                raise DumpError("no debug link")
            return b"\x00" + self.version

    def route(radio, **k):
        a = argparse.Namespace(**dict(dict(attach=False, rfoundry_enter=False), **k))
        pick_route(radio, a, log=quiet)
        return a
    gd = next(t.hello for t in f4stub.TARGETS.values())
    a = route(Answers(hello=b"C7STUB"), rfoundry_enter=True)
    check(a.attach and not a.rfoundry_enter and not a.f4_stub, "picker: an HR_C7000 stub runs, --rfoundry-enter attaches")
    a = route(Answers(hello=gd + b"\x00" * 10), rfoundry_enter=True)
    check(a.attach and a.f4_stub, "picker: a Cortex-M stub runs: attached, f4stub drives it")
    a = route(Answers(version=b"board=d578uv\ngit=x\n"), attach=True)
    check(a.rfoundry_enter and not a.attach and not a.f4_stub, "picker: RadioFoundry answers, --attach sends the stub first")
    a = route(Answers(), attach=True)
    check(a.attach and not a.rfoundry_enter, "picker: nothing answers, the route given stays")
    a = route(Answers(version=b"board=dm32\ngit=x\n"))
    check(a.rfoundry_enter and not a.attach, "picker, no switches: RadioFoundry answers, the stub goes in over the debug link")
    a = route(Answers(hello=b"C7STUB"))
    check(a.attach and not a.rfoundry_enter, "picker, no switches: a stub left running is attached to")
    a = route(Answers())
    check(not a.attach and not a.rfoundry_enter, "picker, no switches: nothing answers, the boot ROM route (radio off)")
    print("stubtool self-test %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                    "" if len(fails) == 1 else "s"))
    return 0 if not fails else 1


def parse_range(s, size):
    if not s:
        return 0, size
    a, _, b = s.partition(":")
    return int(a, 0) if a else 0, int(b, 0) if b else size


class UdpPort:
    """The debug link over UDP (port 3334 of the radio's address in USB network mode, docs/spec/usb-network.md), shaped
    like the pyserial calls this tool makes. Used only to send the hand-over to an STM32 radio."""

    def __init__(self, addr):
        import socket
        host, _, port = addr.partition(":")
        self.addr = (socket.gethostbyname(host), int(port or 3334))
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.timeout = 0.1
        self.pending = bytearray()

    def read(self, n=1):
        if not self.pending:
            self.sock.settimeout(self.timeout or 0.001)
            try:
                self.pending += self.sock.recvfrom(2048)[0]
            except OSError:
                return b""
        out = bytes(self.pending[:n])
        del self.pending[:n]
        return out

    def write(self, data):
        self.sock.sendto(bytes(data), self.addr)
        return len(data)

    def reset_input_buffer(self):
        self.pending.clear()
        self.sock.setblocking(False)
        try:
            while self.sock.recv(2048):
                pass
        except OSError:
            pass

    def flush(self):
        pass

    def close(self):
        self.sock.close()


def version_kv(radio, quiet=True):
    """A running RadioFoundry's debug link VERSION reply as {key: value} ({} when it doesn't answer; quiet=False raises
    then). Kept as radio.rfoundry_version: --write-app keeps its model= after the stub went in (stamp_app)."""
    answered = True
    try:
        r = radio.dl_request(0x02, b"")
    except DumpError as e:
        if not quiet:
            raise
        answered = not isinstance(e, NoAnswer)     # a refusal still says RadioFoundry runs
        r = None
    radio.rfoundry_answered = answered
    kv = {}
    if r and r[0] == 0:
        for line in r[1:].decode("ascii", "replace").splitlines():
            k, eq, v = line.partition("=")
            if eq:
                kv[k.strip()] = v.strip()
    radio.rfoundry_version = kv
    return kv


def what_answers(radio):
    """What runs behind a port that is on: "stub" (a flash stub's HELLO answers), "rfoundry" (the debug link's VERSION
    answers: RadioFoundry, or BL2's loader with no application), or None. HELLO goes first: its frame holds no debug link
    sync, so RadioFoundry ignores it, and a stub never sees a debug link frame. A stub left at a raised rate answers
    neither (None): the caller keeps the route it was given."""
    import f4stub
    status, body = radio.exchange(0x01, timeout=0.3)
    if status == OK and body[:6] == b"C7STUB":
        return "stub"
    if status == OK and any(body[:6] == t.hello for t in f4stub.TARGETS.values()):
        return "f4stub"
    return "rfoundry" if version_kv(radio) else None


def pick_route(radio, a, log=print):
    """The route what answers needs, so the caller never has to know whether a stub, RadioFoundry (or BL2's loader) or
    nothing runs: a stub is attached to, RadioFoundry gets the stub over the debug link, and with nothing answering the
    radio is taken to be off (the boot ROM route, waiting for power-on). --attach and --rfoundry-enter say only "the radio
    is on". Sets a.attach / a.rfoundry_enter."""
    kind = what_answers(radio)
    a.f4_stub = kind == "f4stub"    # a Cortex-M stub: stub/f4stub.py drives it, with or without --board
    if kind in ("stub", "f4stub") and not a.attach:
        log("a flash stub already runs: attaching to it")
        a.rfoundry_enter, a.attach = False, True
    elif kind == "rfoundry" and not a.rfoundry_enter:
        log("RadioFoundry answers (or the BL2's loader, with no application): sending the stub first")
        a.rfoundry_enter, a.attach = True, False
    return kind


def debuglink_version(radio):
    """(answered, board= name or None) from a running RadioFoundry's debug link VERSION reply. answered False: nothing
    answers the debug link (no RadioFoundry running: a stub left running, or the radio off). The reply pick_route
    already read on this port is used again, so the debug link is probed once."""
    if getattr(radio, "rfoundry_answered", None) is None:
        version_kv(radio)
    return radio.rfoundry_answered, radio.rfoundry_version.get("board")


def port_kind(port):
    """"usb" for the radio's own USB serial port (RadioFoundry's USB ID, which the STM32 stub keeps), "cable" for a
    programming cable, None when unknown (a network port, a test's stand-in)"""
    dev = getattr(port, "port", None)
    if not isinstance(dev, str) or "://" in dev:
        return None
    try:
        from serial.tools import list_ports
        real = os.path.realpath(dev)
        p = next((p for p in list_ports.comports() if os.path.realpath(p.device) == real), None)
    except (ImportError, OSError):
        return None
    if p is None or p.vid is None:
        return None
    return "usb" if (p.vid, p.pid) == (0x1FC9, 0x0094) else "cable"


PORT_WHERE = {"usb": "the radio's USB port", "cable": "this programming cable (UART0, 115200 baud)", None: "this port"}


def nothing_answers_text(kind):
    """rfoundry_enter's NoAnswer: neither RadioFoundry nor a loader left running answers. What to check depends on the
    port's kind (port_kind): a USB radio has no rate or UART, a cable radio has a boot ROM to load the stub through"""
    head = "no answer on %s from RadioFoundry's debug link or from a loader an earlier run left running" % PORT_WHERE[kind]
    if kind == "usb":
        return (head + ". Check that this is the radio's port and that the radio is on and runs RadioFoundry built with "
                "CONFIG_STUB_ENTRY=y; --board <id> names the radio when RadioFoundry can't. A radio switched off after an "
                "install stopped part way installs from its update mode (rfoundry flash)")
    if kind == "cable":
        return (head + ", at any rate. Check that the cable is in all the way and that the radio is on and runs "
                "RadioFoundry built with CONFIG_STUB_ENTRY=y. To load the stub through the radio's boot ROM instead, "
                "switch the radio off, run without --rfoundry-enter and with --board <id>, and switch it on when asked")
    return (head + ". Check the port (the radio's USB port, or a programming cable on UART0 at 115200 baud) and that the "
            "radio is on and runs RadioFoundry built with CONFIG_STUB_ENTRY=y; --board <id> names the radio when "
            "RadioFoundry can't")


def image_board(image, boards):
    """The one board of `boards` (by id) a RadioFoundry image names (rfoundry's boards.named_in), or None: not a
    RadioFoundry image, or no board or more than one named"""
    if b"RadioFoundry" not in image:
        return None
    hits = [b.id for b in rfoundryboards.named_in(image) if b.id in boards]
    return hits[0] if len(hits) == 1 else None


def stamp_app(image, model=None, radio=None, log=print):
    """--write-app's image with the radio's model in its image stamp (docs/spec/image-stamp.md): model (--model), else,
    on an image whose stamp is blank, the model= the RadioFoundry the stub replaced reported (an update keeps it). Else
    the image as it is"""
    try:
        if model is None:
            running = (getattr(radio, "rfoundry_version", None) or {}).get("model")
            off = rfstamp.find(image) if running else None
            if off is None or rfstamp.read(image, off):
                return image
            model, why = running, "the model the radio reported, kept"
        else:
            why = "--model"
        out = rfstamp.patch(image, model)
    except rfstamp.StampError as e:
        raise DumpError(str(e))
    log("image stamp: model %s (%s)" % (model, why))
    return out


def sibling_install(path):
    """The install image make writes next to an application build (rfoundry_<board>.bin -> rfoundry_<board>_install.bin),
    its bytes, or None"""
    if not path or not path.endswith(".bin") or path.endswith("_install.bin"):
        return None
    try:
        with open(path[:-4] + "_install.bin", "rb") as f:
            return f.read()
    except OSError:
        return None


def replaces_stage(image, asked):
    """Whether --replace-stage (asked) writes this image as it is over the BL2: only a firmware that isn't RadioFoundry's
    (the manufacturer's put back), by the product name every build carries (the project's earlier name too).
    RadioFoundry's own keeps every BL2 rule, with or without the option"""
    return bool(asked) and not any(n in image for n in (b"RadioFoundry", b"OpenDigitalRadio"))


def with_bl2(image, bl2, install=None, name="radio", board_id="<board>", log=print, replace=False):
    """--write-app's image on a board that starts its firmware through RadioFoundry's BL2 (bl2: (size, first bytes);
    None: the image as it is). An install image comes back as it is (the installers keep a BL2 the radio already holds).
    The application alone is taken only as the install image make wrote next to it (install: its bytes) when that holds
    exactly this application: where an application runs is never guessed, as one written after the BL2 that was linked
    for the application base starts and crashes. Anything else is refused before the radio is touched.
    replace: replaces_stage's answer for the image, which then goes in as it is"""
    if bl2 is None:
        return image
    size, sig = bl2
    if image.startswith(sig):
        return image
    if replace:
        return image
    if install is not None and install.startswith(sig) and install[size:] == image:
        log("installing the install image next to it, which holds this application and the BL2")
        return install
    raise Refusal("the %s starts its firmware through RadioFoundry's BL2: install rfoundry_%s_install.bin, which "
                  "carries it, not the application alone. Nothing was written" % (name, board_id))


def prepare_app(raw, model, radio, bl2, install=None, name="radio", board_id="<board>", log=print, replace=False):
    """--write-app's image as written: the install image beside it on a board with a BL2 (with_bl2), then the model
    stamped in (stamp_app). In that order: the install image holds the application as built, its stamp blank"""
    return stamp_app(with_bl2(raw, bl2, install, name=name, board_id=board_id, log=log, replace=replace), model, radio, log)


def find_running_radio():
    """The one radio running RadioFoundry: its serial port (1FC9:0094), else udp:ADDR of the one in USB network mode.
    None when there isn't exactly one."""
    try:
        from serial.tools import list_ports
        ports = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x1FC9, 0x0094)]
    except ImportError:
        ports = []
    if not ports:
        from rfoundry import debuglink
        ports = debuglink.find_network_radios()
        if len(ports) == 1:
            print("the radio is in USB network mode: %s" % ports[0])
    return ports[0] if len(ports) == 1 else None


def find_rfoundry_port():
    """The one serial port with RadioFoundry's USB identity (1FC9:0094), which the STM32 stub also uses"""
    from serial.tools import list_ports
    ports = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x1FC9, 0x0094)]
    if len(ports) != 1:
        raise OSError("%d serial ports with USB ID 1FC9:0094: give --stub-port" % len(ports))
    return ports[0]


def line_buffered(stream):
    """Progress reaches a pipe or a log file as each line is printed, not at exit"""
    try:
        stream.reconfigure(line_buffering=True)
    except (AttributeError, ValueError):
        pass
    return stream


def main(argv=None, raise_errors=False):
    """The command line. Returns the exit code; an error is printed and gives 1. raise_errors: raise it instead
    (DumpError, OSError), for a caller that acts on which error it was (rfoundry's stub route, stubroute.py)."""
    line_buffered(sys.stdout)
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    ap.add_argument("port", nargs="?", help="serial port or pyserial URL (rfc2217://HOST:PORT), or udp:ADDR[:PORT] for an "
                    "STM32 radio in USB network mode (then a write ends with --boot reset). With --rfoundry-enter and "
                    "no PORT: the one radio running RadioFoundry, on serial or in network mode")
    ap.add_argument("--stub-port", metavar="PORT", help="with a udp: port: the serial port the stub comes up on "
                    "(default: the one USB device 1FC9:0094)")
    ap.add_argument("out", nargs="?", help="old form: output file for the memory chosen with --mem")
    ap.add_argument("--mem", choices=sorted(MEM), default="progmem", help="memory for the old form")
    ap.add_argument("--progmem", metavar="FILE", help="read the 1 MB program flash into FILE")
    ap.add_argument("--q128", metavar="FILE", help="read the 16 MB data flash into FILE")
    ap.add_argument("--progmem-range", metavar="START:END", help="byte range, any alignment (default all)")
    ap.add_argument("--q128-range", metavar="START:END")
    ap.add_argument("--nand", metavar="FILE", help="read the SPI NAND into FILE (main areas: 2 KB pages without the spare "
                    "bytes), the whole chip as its ID sizes it, or --nand-range: the DB25-D, and a radio whose board.toml names "
                    "one ([flash.stub] spi_nand)")
    ap.add_argument("--nand-range", metavar="START:END")
    ap.add_argument("--verify-nand", metavar="FILE", help="compare the NAND from --nand-range's start (default 0) with FILE by CRC")
    ap.add_argument("--start", type=lambda s: int(s, 0), help="old form: first byte")
    ap.add_argument("--end", type=lambda s: int(s, 0), help="old form: end (exclusive)")
    ap.add_argument("--verify-progmem", metavar="FILE", help="compare the program flash with FILE by CRC (no data transfer)")
    ap.add_argument("--verify-q128", metavar="FILE", help="compare the data flash with FILE by CRC")
    ap.add_argument("--write-q128", metavar="FILE", help="STM32 radios: write FILE into the SPI flash from --q128-range's "
                    "start (default 0), changed 4 KB sectors only, each verified by CRC")
    ap.add_argument("--secreg", metavar="FILE", help="STM32 radios: read the SPI flash's three 256-byte security registers "
                    "(the DM-1701 family's factory calibration and flags) into FILE (768 bytes), and print their lock bits")
    ap.add_argument("--write-secreg", metavar="FILE", help="STM32 radios: write FILE (768 bytes, registers 1-3) into the "
                    "security registers, only those that differ, each read back; the old content is saved to --backup-dir "
                    "first. Refused for a locked register. Needs --confirm-secreg")
    ap.add_argument("--confirm-secreg", action="store_true", help="confirm --write-secreg: it rewrites factory data")
    ap.add_argument("--probe", action="store_true", help="chip IDs, a first block of each flash and some registers")
    ap.add_argument("--peek", metavar="ADDR:LEN", help="print LEN bytes of radio memory (hex dump)")
    ap.add_argument("--retries", type=int, default=6)
    ap.add_argument("--wait", type=int, default=120, help="seconds to wait for the radio to be switched on")
    ap.add_argument("--slow-cable", action="store_true", help="boot ROM: send the answer to its greeting every 30 ms "
                    "from the start, for a cable or USB hub too slow for the ROM's 48 ms window. Radio OFF before the "
                    "tool starts: a running firmware would get the answers too")
    ap.add_argument("--led-red", type=int, help="GPIO pin index of the red LED (default the board's, none without --board; 255 = none)")
    ap.add_argument("--led-green", type=int, help="GPIO pin index of the green LED (default the board's, none without --board; 255 = none)")
    ap.add_argument("--led-status", choices=("red", "green", "both", "off"), default="both",
                    help="which LED blinks while the stub is up: 500 ms phases waiting, 125 ms while data moves")
    ap.add_argument("--led-seq", metavar="SPEC", help="play an LED sequence now, e.g. 255:0:300,0:255:300 (RED:GREEN:MS "
                    "per step, brightness 0-255; prefix repeat; or hold;)")
    ap.add_argument("--done-led", metavar="SPEC", default=DONE_LED,
                    help="sequence to play when the run finishes (default: three green flashes; `none` to skip)")
    ap.add_argument("--led-test", action="store_true", help="walk the LEDs through red, green, both and PWM mixes (watch the radio)")
    ap.add_argument("--boot", metavar="reset|jump:ADDR", help="when done, restart the radio into its firmware: `reset` soft-resets the chip, "
                    "`jump:0x0300C000` jumps to an address. --write-app restarts by itself (reset) unless --stay")
    ap.add_argument("--stay", action="store_true", help="after --write-app, leave the radio in the stub for further "
                    "commands (--attach) instead of restarting it")
    ap.add_argument("--baud", metavar="N|auto|off", help="serial link rate after the boot. Default with a protocol 7 stub "
                    "and a read or --write-app: auto, the fastest rate that carries full frames both ways (the UART has "
                    "whole divisors only: clock / (16 * d)), remembered per port and radio; if it stops holding the link "
                    "goes back to the starting rate by itself. N asks for one rate (tested before it is kept); off stays")
    ap.add_argument("--write-test", choices=("progmem", "q128", "both"), help="erase, program a test pattern into, read back and erase "
                    "again the sectors reserved for write tests (WRITE_OK; the data flash's from the board's [flash.stub] "
                    "write_test, refused on a radio without one); nothing else is touched")
    ap.add_argument("--rfoundry-enter", action="store_true", help="the radio is ON: load the stub into its RAM over the debug link "
                    "(RadioFoundry with CONFIG_STUB_ENTRY=y, or the BL2's loader with no application) and jump to it, "
                    "instead of the boot-ROM load. A stub already running is attached to instead")
    ap.add_argument("--rfoundry-stub", metavar="FILE", help="with --rfoundry-enter: this stub image instead of the embedded one (which is chosen by the RAM span the "
                    "firmware reports); refused unless it is linked for that span")
    ap.add_argument("--write-app", metavar="IMAGE", help="program an RadioFoundry application image (raw .bin linked for 0x0300C000) into the "
                    "program flash at 0xC000: only changed 4 KB sectors are written, then verified; the bootloader is never touched. "
                    "Use with --rfoundry-enter (radio running RadioFoundry) or the boot-ROM load; finish with --boot reset. On a radio with "
                    "RadioFoundry's BL2 give the _install.bin, which starts with it")
    ap.add_argument("--replace-stage", action="store_true", help="--write-app: write the image as it is over RadioFoundry's "
                    "BL2, for the manufacturer's firmware put back through the stub. The radio then starts what the image holds "
                    "at the application base")
    ap.add_argument("--attach", action="store_true", help="the radio is ON with the stub from an earlier run: skip the boot. "
                    "Where RadioFoundry or the BL2's loader answers instead, the stub is sent first (as --rfoundry-enter). "
                    "For a second SoC (--board gd88b): the main SoC's stub")
    ap.add_argument("--via-bridge", action="store_true", help="a second SoC (--board gd88b) through the bridge in RadioFoundry "
                    "on the main SoC instead of the main SoC's stub: for trying second-SoC builds; the main SoC restarts "
                    "when it ends")
    ap.add_argument("--stub", metavar="FILE", help="load this stub image instead of the embedded universal one (a universal "
                    "image, or a position-dependent one linked for the load address)")
    ap.add_argument("--legacy-stub", action="store_true", help="use the position-dependent stubs embedded before the universal "
                    "one (one per RAM span: the boot ROM's 0x10000, RadioFoundry's 0x17000, the DB25-D's 0x30000 / 0x1D000), for older builds. Fallback only")
    ap.add_argument("--load-base", metavar="ADDR", type=lambda s: int(s, 0),
                    help="power-on load: write and start the stub at ADDR (default 0x%X). The universal stub runs from any "
                         "base that doesn't overlap its run area; a legacy stub must be linked for it (the DB25-D's BL2 "
                         "took the legacy 0x30000 stub at 0x30000)" % LOAD_ADDR)
    ap.add_argument("--model", metavar="TEXT", help="--write-app: the model the radio shows, written into the image's "
                    "stamp (docs/spec/image-stamp.md). Default with --rfoundry-enter: the model the running RadioFoundry "
                    "reports, kept, when the image's stamp is blank")
    ap.add_argument("--force", action="store_true",
                    help="write even when the radio's firmware or the image names another board than the one targeted. Two "
                         "cables with one serial number can swap port names, so a refusal usually means the wrong port")
    import f4stub
    ap.add_argument("--board", choices=sorted(b.id for b in rfoundryboards.BOARDS.values()
                                              if b.stub or b.id in f4stub.BOARDS),
                    help="the radio: a Cortex-M one (%s: stub/f4stub.py, the STM32F4, GD32F30x or AT32F43x stub) "
                         "or an HR_C7000 one (%s: the board profile the "
                         "universal stub gets). Found from the radio's VERSION reply with --rfoundry-enter; give it at "
                         "power-on and with --attach (without it the stub gets a profile that drives no board pins)"
                         % (", ".join(sorted(f4stub.BOARDS)), ", ".join(sorted(C7_BOARDS))))
    ap.add_argument("--backup-dir", metavar="DIR", help="STM32 --write-app: where a sector that also holds codec bytes "
                    "is saved before it is erased (default the home directory, never a git tree)")
    ap.add_argument("--kept", metavar="FILE", action="append", help="STM32 --write-app after an install stopped part way: "
                    "the sector copy saved for this radio, when the tool asks which one holds the codec bytes")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args(argv)
    if a.self_test:
        import f4stub
        return self_test() | f4stub.self_test()
    if not a.port and a.rfoundry_enter:
        a.port = find_running_radio()
    if not a.port:
        ap.error("give PORT")
    if (a.write_app or a.write_q128) and not a.boot and not a.stay and not a.via_bridge:
        a.boot = "reset"	# an install ends in the new firmware; the restart is refused unless it is committed
    jobs = []                                   # (mem, file, start, end, twice)
    installed = False                           # --write-app finished and verified this run
    if a.out:
        size = MEM[a.mem][3]
        jobs.append((a.mem, a.out, a.start or 0, a.end if a.end is not None else size))
    for mem, f, rng in (("progmem", a.progmem, a.progmem_range), ("q128", a.q128, a.q128_range), ("nand", a.nand, a.nand_range)):
        if f:
            jobs.append((mem, f, rng))
    only_boot = not (jobs or a.probe or a.peek or a.verify_progmem or a.verify_q128 or a.verify_nand or a.led_test
                     or a.led_seq or a.write_test or a.write_app or a.write_q128 or a.secreg or a.write_secreg)
    if only_boot and not a.boot:
        ap.error("nothing to do: give --progmem, --q128, --verify-*, --probe, --peek or OUT")
    if (a.secreg or a.write_secreg) and a.board in C7_BOARDS:
        ap.error("--secreg and --write-secreg are for the STM32 radios; the HR_C7000 stub has no security register ops")
    if a.write_secreg:
        # checked before the radio is touched
        if not a.confirm_secreg:
            ap.error("--write-secreg rewrites the radio's factory calibration: add --confirm-secreg")
        if os.path.getsize(a.write_secreg) != 768:
            ap.error("%s is %d bytes: --write-secreg takes the 768 bytes --secreg reads (registers 1-3)"
                     % (a.write_secreg, os.path.getsize(a.write_secreg)))
    try:
        import serial
    except ImportError:
        print("pyserial is missing: pip install pyserial", file=sys.stderr)
        return 1
    bridge_on = False                           # the cable goes through A's bridge: end it when done (or on an error)
    pass_on = False                             # the cable goes through A's stub (PASS): end it when done
    radio = None
    # A stand-in serial module (tests, wrappers) may lack it; an except clause that fails would hide the real error.
    write_stalled = getattr(serial, "SerialTimeoutException", ())
    port = None
    try:
        stub = open(a.stub, "rb").read() if a.stub else None
        if a.port.startswith("udp:"):
            # a radio in USB network mode: the hand-over goes over UDP; the stub then enumerates as a serial port
            port = UdpPort(a.port[4:])
            reopen = lambda: open_port(serial, a.stub_port or find_rfoundry_port())
        else:
            port = open_port(serial, a.port)
            import f4stub
            reopen = f4stub.PortFollower(serial, a.port)
        radio = Radio(port, retries=a.retries, reopen=None if a.port.startswith("udp:") else reopen)
        if not a.port.startswith("udp:") and not (a.via_bridge or (C7_BOARDS.get(a.board) or {}).get("part_of")):
            if pick_route(radio, a, log=(lambda m: None) if only_boot else print) == "rfoundry" and only_boot:
                print("RadioFoundry (or its BL2) answers: no loader to leave")
                return 0
        # The Cortex-M radios (STM32F4, GD32F30x, AT32F43x) run their own stub over USB: stub/f4stub.py
        a.dl_version = debuglink_version(radio) if a.rfoundry_enter else None    # the one debug link probe
        if a.board is None and a.rfoundry_enter:
            name = a.dl_version[1]
            a.board = f4stub.board_for(name) if name else None
            if a.board is None and name:
                a.board = c7_board(name)
                if a.board is None:
                    print("RadioFoundry reports board %r: not one with a stub profile, using the generic one" % name)
        if a.board in f4stub.BOARDS or getattr(a, "f4_stub", False):
            return f4stub.run(a, port, reopen)
        if a.write_app:                         # before the stub goes in: a refusal leaves the radio as it was
            why = image_board_check(open(a.write_app, "rb").read(), a.board)
            if why and not a.force:
                raise DumpError(why + ": wrong image or wrong port? Nothing was sent (--force writes it anyway)")
            if why:
                print("warning: %s; writing it anyway (--force)" % why)
        if a.write_q128:
            raise DumpError("--write-q128 is for the STM32 radios (DM-1701, MD-380)")
        if a.secreg or a.write_secreg:
            raise DumpError("--secreg and --write-secreg are for the STM32 radios (DM-1701, MD-380); the HR_C7000 stub has "
                            "no security register ops")
        bridged = bool(C7_BOARDS.get(a.board, {}).get("bridge"))
        # The radio has, or without --board may have, a second SoC: the main one's stub may still pass the cable to it
        left = ((a.rfoundry_enter or not a.attach) and not bridged
                and (second_soc(a.board) or (a.board is None and not (a.dl_version and a.dl_version[0])))
                and radio.take_cable_back())
        if a.via_bridge and not bridged:
            raise DumpError("--via-bridge is for a second SoC (--board %s)" % " or ".join(k for k, b in C7_BOARDS.items() if b.get("bridge")))
        if bridged and a.baud not in (None, "off"):
            raise DumpError("--board %s is reached through the other SoC: no --baud (the link to it runs at 115200)" % a.board)
        if bridged and a.via_bridge:
            if a.rfoundry_enter:
                raise DumpError("--via-bridge goes through RadioFoundry on the other SoC: no --rfoundry-enter")
            bridge_on = True                    # with --attach: the bridge from an earlier run, still up
            if a.attach:
                radio.attach_for(a.board)
            else:
                radio.bridge_start(min(a.wait, 70), stub, LOAD_ADDR if a.load_base is None else a.load_base, a.board)
                radio.configure(a.board)
        elif bridged:
            # the main SoC's stub: still up (--attach), else from RadioFoundry there; then PASS to the second
            main = C7_BOARDS[a.board]["part_of"]
            if a.attach or radio.end_left_pass():
                radio.attach_for(main, remind=False)
            else:
                radio.rfoundry_enter(open(a.rfoundry_stub, "rb").read() if a.rfoundry_stub else None, board=main, force=a.force)
            pass_on = True
            radio.pass_start(a.board, min(a.wait, 70), stub, LOAD_ADDR if a.load_base is None else a.load_base)
            radio.configure(a.board)
        elif a.rfoundry_enter and not left:
            radio.rfoundry_enter(open(a.rfoundry_stub, "rb").read() if a.rfoundry_stub else ("legacy" if a.legacy_stub else None),
                                 board=a.board, force=a.force, version=a.dl_version)
        elif a.attach or left:
            if left and a.board is None:
                radio.check_left_board(None)    # a loader that doesn't name its radio: --board is needed
            radio.attach_for(a.board)
        else:
            load = LOAD_ADDR if a.load_base is None else a.load_base
            if stub is None and a.legacy_stub:
                if load == LOAD_ADDR:
                    stub = stub_image()
                elif load in rfoundry_stubs():
                    stub = rfoundry_stubs()[load][1]
                else:
                    raise DumpError("no legacy stub is linked for 0x%X: give --stub" % load)
            print("radio OFF? switch it on now (waiting up to %d s)" % a.wait)
            radio.start(a.wait, stub, load, slow=a.slow_cable, board=a.board)
            radio.configure(a.board)
        jobs = [(mem, f) + parse_range(rng, radio.mem_size(mem)) for mem, f, rng in jobs]
        if a.nand or a.verify_nand:
            print("SPI NAND %s: %d MB" % (radio.jedec("nand").hex(), radio.mem_size("nand") >> 20))
        if a.baud == "off" or bridged:
            pass
        elif radio.sector_op and (a.baud == "auto" or (a.baud is None and (jobs or a.write_app))):
            b = radio.auto_baud()               # protocol 7: proven both ways, and it falls back by itself if it stops holding
            print("serial link at %d baud" % b)
        elif a.baud == "auto":                  # an older stub: no way back from a raised rate that stops holding
            for b in sorted((r for r in (radio.baud_candidates() if radio.uart_hz else [750000, 500000, 375000, 250000])
                             if r <= 750000), reverse=True)[:4]:
                if radio.set_baud(b):
                    break
        elif a.baud:
            radio.set_baud(int(a.baud))
        led = (radio.profile or GENERIC)["led"]
        radio.setup_led(led["red"] if a.led_red is None else a.led_red, led["green"] if a.led_green is None else a.led_green,
                        a.led_status)
        if a.led_test:
            for what, steps in (("red only", [(255, 0, 1500)]), ("green only", [(0, 255, 1500)]),
                                ("both full", [(255, 255, 1500)]), ("red 255 + green 40", [(255, 40, 1500)]),
                                ("red 40 + green 255", [(40, 255, 1500)]), ("red 90 + green 90", [(90, 90, 1500)]),
                                ("fade red to green", [(255 - i * 16, i * 16, 100) for i in range(16)])):
                print("LED:", what)
                radio.led_sequence(steps)
                time.sleep(sum(x[2] for x in steps) / 1000 + 0.3)
        if a.led_seq:
            steps, rep, hold = parse_led_spec(a.led_seq)
            radio.led_sequence(steps, rep, hold)
        if a.write_app:
            image = open(a.write_app, "rb").read()
            if a.board is None:                 # the profile a stub attached to already had: checked before any write
                why = image_board_check(image, next((k for k, b in C7_BOARDS.items() if b is radio.profile), None))
                if why and not a.force:
                    raise DumpError(why + ": wrong image or wrong port? Nothing was written (--force writes it anyway)")
                if why:
                    print("warning: %s; writing it anyway (--force)" % why)
            prof = radio.profile or {}
            bid = a.board or next((k for k, b in C7_BOARDS.items() if b is radio.profile), "<board>")
            try:
                replace = replaces_stage(image, a.replace_stage)
                image = prepare_app(image, a.model, radio, prof.get("bl2"), sibling_install(a.write_app),
                                    name=prof.get("name", "radio"), board_id=bid, replace=replace)
            except Refusal:
                leave_untouched(radio, a.board)  # nothing written: back into the firmware as it was
                raise
            t0 = time.monotonic()
            try:
                nw, nk = install_app(radio, image, replace, lambda i, n: print(
                    "\rwriting: %d of %d sectors written" % (i, n), end="", flush=True))
            except LinkError:
                leave_untouched(radio, a.board)
                raise
            installed = True
            print("\n%s: %d bytes, %d sectors written, %d unchanged, verified by CRC, %.0f s" % (a.write_app, len(image), nw, nk, time.monotonic() - t0))
            print("sha256", hashlib.sha256(image).hexdigest())
            if not a.boot and bridge_on:
                print("the bridge ends now: power-cycle the radio to start the new firmware (or give --boot reset)")
            elif not a.boot and pass_on:
                print("both SoCs stay in their stubs: power-cycle the radio to start the new firmware (or give --boot reset)")
            elif not a.boot:
                print(restart_hint(a.board))
        if a.write_test:
            regions = {}
            for mem in (("progmem", "q128") if a.write_test == "both" else (a.write_test,)):
                ok = radio.write_ok(mem)        # every memory's region before the first write, so "both" writes all or none
                if not ok:
                    raise DumpError("the %s has no %s test region (board.toml [flash.stub] write_test; --board names the "
                                    "radio): nothing written" % (radio.profile["name"], MEM[mem][4]))
                lo, hi = regions[mem] = ok[0]
                radio.check_write_range(mem, lo, hi)
                radio.check_id(mem, hi)                     # the chip's size, before anything is read there
                before = b"".join(radio.read_flash(mem, x, CHUNK) for x in range(lo, hi, CHUNK))
                if before != b"\xff" * (hi - lo):
                    raise DumpError("%s 0x%X-0x%X is not blank any more: something else uses it, pick another region" % (MEM[mem][4], lo, hi))
            for mem, (lo, hi) in regions.items():
                pattern = bytes((i * 131 + (i >> 8) * 7 + 5) & 0xFF for i in range(hi - lo))
                radio.write_flash(mem, lo, pattern)
                back = b"".join(radio.read_flash(mem, x, CHUNK) for x in range(lo, hi, CHUNK))
                print("%s 0x%X-0x%X: written, verified by CRC, read back %s" % (MEM[mem][4], lo, hi, "identical" if back == pattern else "DIFFERENT"))
                if back != pattern:
                    raise DumpError("read-back differs from what was written")
                radio.erase_sectors(mem, lo, hi)
                after = b"".join(radio.read_flash(mem, x, CHUNK) for x in range(lo, hi, CHUNK))
                print("%s: erased again, %s" % (MEM[mem][4], "blank" if after == b"\xff" * (hi - lo) else "NOT BLANK"))
                if after != b"\xff" * (hi - lo):
                    raise DumpError("region not blank after the final erase")
        if a.probe:
            for mem in sorted(MEM):
                print("%-8s JEDEC %s, first 16 bytes %s" % (mem, radio.jedec(mem).hex(), radio.read_flash(mem, 0, 16).hex()))
            for name, addr in (("GPIOA DR", GPIOA), ("GPIOA DDR", GPIOA + 4), ("IO_DIPLEX1", IO_DIPLEX1)):
                print("%-10s %s" % (name, radio.peek(addr, 4)[::-1].hex()))
        if a.peek:
            addr, n = parse_range(a.peek, 0)
            data = b"".join(radio.peek(addr + i, min(CHUNK, n - i)) for i in range(0, n, CHUNK))
            for i in range(0, len(data), 16):
                print("%08X  %s" % (addr + i, data[i:i + 16].hex(" ")))
        for mem, path in (("progmem", a.verify_progmem), ("q128", a.verify_q128), ("nand", a.verify_nand)):
            if path:
                data = open(path, "rb").read()
                data += b"\xff" * (-len(data) % SECTOR)
                start = parse_range(a.nand_range, radio.mem_size(mem))[0] if mem == "nand" and a.nand_range else 0
                bad = radio.verify(mem, data, start)
                ecc = [x for x in bad if x in radio.ecc_failed]     # no CRC of the radio's to compare them by
                bad = [x for x in bad if x not in ecc]
                print("%s vs %s: %s" % (MEM[mem][4], path, "identical" if not bad else
                      "%d sectors differ, first at 0x%X" % (len(bad), bad[0])))
                if ecc:
                    print("  %d sector(s) not compared, their ECC fails: %s" % (len(ecc), ", ".join("0x%X" % x for x in ecc)))
        if radio.v6 is not None and (jobs or a.write_app or a.verify_progmem or a.verify_nand):
            print("stub RAM:", radio.footprint())
        for mem, path, start, end in jobs:
            with open(path, "wb") as f:
                t0 = time.monotonic()
                radio.dump(f, mem, start, end,
                           progress=lambda x, e: print("\r%s 0x%X / 0x%X" % (mem, x, e), end="", flush=True))
            print()
            print("%s: %d bytes in %.0f s, %d retries; %d blank sectors not sent, %d LZ4-compressed, %d bytes on the cable"
                  % (path, end - start, time.monotonic() - t0, radio.retried, radio.skipped, radio.packed, radio.wire))
            print("sha256", fingerprint(path))
            if radio.ecc:
                print("%d sector(s) fail the NAND's ECC, kept as the chip holds them: %s"
                      % (len(radio.ecc), ", ".join("0x%X" % x for x in radio.ecc)))
        if jobs and a.done_led != "none" and not a.boot:
            radio.led_sequence(*parse_led_spec(a.done_led))
        if a.boot:
            if a.boot == "reset":
                second = second_soc(a.board or next((k for k, b in C7_BOARDS.items() if radio.v6 and b["id"] == radio.v6["board"]), None))
                if second and not pass_on and not bridge_on and not getattr(radio, "reminded", False) and radio.second_in_loader(second):
                    radio.remind_second()
                if installed:
                    if restart_after_install(radio, log=lambda m: print("stubtool: " + m, file=sys.stderr)):
                        print("chip reset sent: the radio restarts into its firmware")
                else:
                    radio.leave_loader()
                    print("chip reset sent: the radio restarts into its firmware")
                if pass_on:                     # then the main SoC, back from PASS: its own flash was not written
                    pass_on = False
                    if not radio.pass_exit():
                        raise DumpError("the main SoC's stub did not come back after PASS: power-cycle the radio")
                    radio.reset_chip()
                    print("main SoC reset sent: it restarts and finds the second SoC")
            elif a.boot.startswith("jump:"):
                radio.leave_loader(jump=int(a.boot[5:], 0))
                print("jump sent")
            else:
                raise DumpError("--boot wants reset or jump:ADDR")
        return 0
    except write_stalled:
        if raise_errors:
            raise
        print("\nstubtool: %s" % stalled_text(unsent_bytes(port)), file=sys.stderr)
        return 1
    except (DumpError, OSError) as e:
        if raise_errors:
            raise
        print("\nstubtool: %s" % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nstubtool: stopped", file=sys.stderr)
        return 1
    finally:
        if pass_on and radio is not None:
            try:
                if not radio.pass_exit():
                    raise DumpError("the main SoC's stub does not answer")
                print("the cable is back on the main SoC's stub (--attach --board %s reaches it)" % C7_BOARDS[a.board]["part_of"])
            except (OSError, DumpError) as e:
                print("stubtool: could not end PASS (%s): power-cycle the radio" % e, file=sys.stderr)
        if bridge_on and radio is not None:
            try:
                radio.bridge_exit()
            except OSError as e:
                print("stubtool: could not end the bridge (%s): A restarts 10 s after the last byte" % e, file=sys.stderr)
        settle(port)


if __name__ == "__main__":
    # f4stub imports this file as "stubtool": without this it would load a second copy, and its DumpError would be a
    # different class from the one main() catches (an STM32 error printed as a traceback)
    sys.modules.setdefault("stubtool", sys.modules[__name__])
    sys.exit(main())
