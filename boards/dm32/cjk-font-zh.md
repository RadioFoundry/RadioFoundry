<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# 中文字库刷入教程（DM-32UV）

语言：[English](cjk-font.md)

> 适用：已刷入中文固件、但信道名/区域名里的汉字显示为方框的 DM-32UV。
> 其他机型目前没有字库分区，本教程不适用（见文末说明）。

## 一分钟快速开始

```bash
# 1. 生成字库镜像（只需一次，之后可重复使用）
python tools/cjkfont.py --font C:/Windows/Fonts/NotoSansSC-VF.ttf --weight 500 \
    --font-name "Noto Sans SC" \
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." \
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 \
    --gb2312-level1 --out-bin build/cjkfont.bin

# 2. 电台进入 USB 网络模式，打开 Settings > Connections > TFTP codeplug write

# 3. 写入并自动回读校验
python tools/cjkfont_upload.py --host 192.168.10.2 build/cjkfont.bin
```

看到 `verified: the stored face is byte for byte the image` 即完成。电台会自动重读字库，无需重启。

---

## 1. 原理：为什么字库要单独刷

| | 固件（`rfoundry_dm32.bin`） | 字库镜像（`cjkfont.bin`） |
|---|---|---|
| 存放位置 | MCU 内部 flash（应用区） | 数据 flash 的 0xE00000 分区 |
| 写入方式 | 常规刷机工具 | 电台自带的 TFTP 服务 |
| 大小 | 受应用区限制 | 约 656 KB（671,776 字节） |

字库有 3755 个常用汉字，放不进固件，所以独立存放在 16 MB 数据 flash 里。**刷固件不会自动写入字库**，两者要分别操作。

没有字库时电台仍可使用：菜单、提示、标点和内置的常用名称字都正常，只有信道名/区域名里的其他汉字显示方框。

---

## 2. 第一步：刷入支持字库的固件

固件必须编译时打开三个开关（默认都是关闭的）：

```bash
make BOARD=dm32 CONFIG_LANG_ZH=y CONFIG_CJK_FONT_FLASH=y CONFIG_TFTP_CJKFONT=y
```

- 想让开机就是中文，再加 `CONFIG_LANG_DEFAULT_ZH=y`；否则默认英文，需要到 **Settings > Display > Language** 手动选中文。
- 按项目常规方式刷入生成的 `build/dm32/rfoundry_dm32.bin`。

> 只刷固件、不刷字库也能用：中文界面完整，信道名中目录外的汉字是方框。

---

## 3. 第二步：生成字库镜像

需要一个允许位图嵌入的开源字体（SIL OFL），例如 Noto Sans SC。Windows 自带的微软雅黑不允许位图嵌入，不要用它。
若系统里没有 NotoSansSC-VF.ttf，可从 Google Fonts 下载 Noto Sans SC 的变量字体，或直接使用发布页提供的 `cjkfont.bin`，跳过本步。
生成脚本需要 Python 3 和 Pillow（仅生成时需要；上传脚本不需要任何第三方库）。

Windows（按字体实际位置修改路径）：

```powershell
python tools/cjkfont.py --font C:\Windows\Fonts\NotoSansSC-VF.ttf --weight 500 `
    --font-name "Noto Sans SC (Windows variable font)" `
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." `
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 `
    --gb2312-level1 --out-bin build/cjkfont.bin
```

Linux / macOS：

```bash
python3 tools/cjkfont.py --font /path/to/NotoSansSC-VF.ttf --weight 500 \
    --font-name "Noto Sans SC" \
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." \
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 \
    --gb2312-level1 --out-bin build/cjkfont.bin
```

成功时输出类似：

```
cjkfont: flash image build/cjkfont.bin: U+4E00..U+9FFF, 20992 slots (3755 with a glyph), 671776 bytes
```

`--gb2312-level1` 就是“全部常用汉字（3755 个）”。如果从项目发布页下载了现成的 `cjkfont.bin`，可跳过本步。

先自检镜像（不连电台）：

```bash
python tools/cjkfont_upload.py --check build/cjkfont.bin
```

---

## 4. 第三步：连接电台

1. 用 USB 线连接电台，进入 **USB 网络模式**（与使用网页控制/日志时相同）。
2. 确认电脑能看到电台地址，一般是 `192.168.10.2`，或 mDNS 名 `rfoundry-xxxxxxx.local`。
3. 在电台上打开 **Settings > Connections > TFTP codeplug write**。
4. 关闭其他正在使用 TFTP 的工具（电台同一时间只接受一个传输）。

---

## 5. 第四步：写入字库

### 方式 A（推荐）：`tools/cjkfont_upload.py`

纯 Python 标准库，Windows / Linux / macOS 通用，无需安装任何包：

```bash
python tools/cjkfont_upload.py --host 192.168.10.2 build/cjkfont.bin
```

它会：

1. 校验镜像（magic、版本、字形尺寸、槽数、CRC）；
2. 读取 `info.txt`，显示电台的 board 与固件版本，并检查写入开关；
3. 询问确认后写入（传输中断会丢失原字库，头最后写，不会留下半个字库）；
4. 回读并逐字节比对。

常用参数：

| 参数 | 作用 |
|---|---|
| `--check` | 只检查镜像，不连电台 |
| `--backup old.bin` | 写入前先把电台里的旧字库读回保存 |
| `--no-verify` | 跳过回读比对（更快） |
| `--force` | 跳过确认提示（脚本化时用） |
| `--blksize 554` | 每块字节数，默认 554（电台上限） |
| `--host rfoundry-1234567.local` | 用 mDNS 名代替 IP |

### 方式 B：直接用 curl

```bash
curl -T build/cjkfont.bin tftp://192.168.10.2/cjkfont.bin
```

Windows 上如果 `curl` 指向 PowerShell 别名，请用 `curl.exe`。

### 方式 C：tftp 客户端

```bash
tftp 192.168.10.2
tftp> binary
tftp> put build/cjkfont.bin cjkfont.bin
tftp> quit
```

---

## 6. 验证

**脚本方式**：结尾出现 `verified: the stored face is byte for byte the image`。

**手动方式**：读回并比较哈希。

```bash
# Linux / macOS
curl -o readback.bin tftp://192.168.10.2/cjkfont.bin
sha256sum build/cjkfont.bin readback.bin
```

```powershell
# Windows PowerShell
curl.exe -o readback.bin tftp://192.168.10.2/cjkfont.bin
Get-FileHash build/cjkfont.bin, readback.bin
```

**屏幕验证**：在 Settings > Display > Language 选中文，然后看信道名/区域名——常用汉字应正常显示。

---

## 7. 常见问题

| 现象 | 原因与处理 |
|---|---|
| `cannot resolve ...` / 连不上 | 地址不对或未进入 USB 网络模式；`.local` 不解析时改用 IP（如 `192.168.10.2`） |
| `error 2 (access denied)` | 电台的 **TFTP codeplug write** 没打开 |
| `error 0` / busy | 已有另一个 TFTP 传输在进行，关掉网页/工具后重试 |
| 传输中断、屏幕又变回方框 | 正常：头最后写，中断等于没有字库；重新执行一次即可 |
| 已刷字库，仍有个别字是方框 | 该字不在 GB2312 一级 3755 常用字内（生僻字、繁体等） |
| 启用字库后 DMR 名字消失 | 旧 IDDB 的记录越过 14 MB 的新上限；重新上传能放下的 `iddb.bin`（约 44.8 万条以内） |
| 只有英文界面 | 默认语言是英文：Settings > Display > Language 选中文，或固件加 `CONFIG_LANG_DEFAULT_ZH=y` |
| 上传成功但没变化 | 确认固件编译时带了 `CONFIG_CJK_FONT_FLASH=y` 和 `CONFIG_TFTP_CJKFONT=y` |

### 技术细节（排查用）

字库镜像格式（`core/ui/cjk_font.h`）：

- 32 字节头：magic `CJK1`、起始码点（U+4E00）、槽数（20992）、字形 32 字节、版本、CRC32；
- 之后每个码点一个槽，共 `20992 × 32` 字节，空槽全 0；
- 电台按码点直接索引，不需要查找表。

---

## 8. 其他机型

本教程只适用于带字库分区的机型。目前只有 DM-32UV 的分区表包含字库区（0xE00000，0xA5000 字节），哪些机型支持中文见
[feature-matrix.md](../../docs/feature-matrix.md)。

没有字库分区的中文机型：
- 菜单、文本正常；
- 信道名/区域名使用固件内置的字形（目录 506 字 + 名称表 297 字）；
- 名称表以外的汉字显示方框；
- 上传 `cjkfont.bin` 会被拒绝（无对应分区）。

---

## 9. 注意事项

- 字库区只在启用 `CONFIG_CJK_FONT_FLASH` 的固件里保留；刷回未启用字库的固件后，若 IDDB 超过约 44.8 万条而写到 14 MB 以上，会覆盖字库区，需要重新上传。
- 字库是数据，刷写固件通常不会擦除数据 flash，但若刷机工具同时格式化数据 flash，需要重新写入字库。
- 传输时不要断电；中断后重跑上传即可。
- 字库镜像由 OFL 字体生成，随字体许可证分发；不要用禁止位图嵌入的商用字体重生成。
