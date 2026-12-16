# 三家输入法基础词库格式与提取结果

样本来源（全部为本仓库 `input-method-skins/` 下的安装包，没有联网下载）：

| 厂商 | 拼音基础词库 | 五笔基础词库 |
|---|---|---|
| 搜狗 | `sogou_pinyin_16.10/16.10.0.5858/sgim_sys.bin` (4 438 030 B) | `sogou_wubi_5.5f/5.5.0.2594/wb86.bin` (1 356 448 B) |
| QQ | `QQPinyin_Setup_6.7.6600.400/$_35_/dict/sgim_core.bin` (27 013 411 B) | `QQWubi_Setup_2.4.629.400/$_21_/wubi.dict` (1 773 306 B) |
| 百度 | `BaiduPinyinSetup_6.1.13.13/dict/rawdict.dat.tmp` (11 036 526 B) | `input-method-skins/BaiduWubiSetup_1.2.0.67/dict/wbdict.dat.tmp` (2 275 364 B，由 `BaiduWubiSetup_1.2.0.67.exe` 拆出) |

结论先行：

六份基础词库现已**全部解码**，输出见 `analysis/extracted/`：

| 词库 | 条数 | 列 |
|---|---|---|
| 搜狗拼音 `sgim_sys.bin` | 631 454 词 + 8 582 单字 | 词 / 无调拼音 / 频度分 / kind |
| QQ 拼音 `sgim_core.bin` | 493 099 词 | 词 / 无调拼音 / 候选分数 |
| 百度拼音 `rawdict.dat.tmp` | 784 353 词 + 32 017 单字读音 | 词 / 无调拼音 / 词频 |
| 搜狗五笔 `wb86.bin` | 92 140 | 词 / 五笔码 / 优先级 |
| QQ 五笔 `wubi.dict` | 94 926 条编码（90 673 词） | 词 / 五笔码 / 词频 |
| 百度五笔 `wbdict.dat.tmp` | 103 534 | 词 / 五笔码 / 词频 |

三家拼音词库都**不存声调**，输出为无调拼音；QQ、搜狗给的是优先级分数而非原始词频。

---

## 1. 搜狗五笔 WB86（`wb86.bin`）——已完整解码

文件头（小端）：

| 偏移 | 类型 | 值 |
|---|---|---|
| 0x00 | char[4] | `"WB86"` |
| 0x04 | u32 | 0x28（头长度） |
| 0x08 | u32 | 0x013462FC（构建日期 2021-04-28） |
| 0x0C | u32 | 0 |
| 0x10 | u32 | 0x14B2A0（词条区长度） |
| 0x14.. | | 版本、段偏移表 |
| 0x30 | char[10] | `"Sep  3 2021"` |
| 0x34 起 | u32[5] | 段偏移 0x88 / 0x59FB0 / 0x167EC / 0x5A038 / 0xF1268 |

从 `0x40` 和 `0x44` 读取记录区起点 `0x5A038` 和长度 `0xF1268`。每条记录的布局如下。

```
u16 priority        优先级，值越小越靠前
u24 code            4 个五笔字母，每个 5 bit
u16 nbytes          词条 UTF-16LE 字节数（偶数）
u8  word[nbytes]    UTF-16LE 词条
```

编码解码：取低 20 bit，从高到低每 5 bit 一位，`1..26 → 'a'..'z'`，为 0 且后面无内容则结束
（`SogouWB7.ime` `sub_104118D0` 的同款逻辑）。例：`0x008421` → `aaaa`（恭恭敬敬/劳斯莱斯等）。

共 **92 140 条**，解析恰好到达 EOF。`priority-tsv` 对五笔使用 12 位优先级，保留符号区最高值 2545。拼音仍用 11 位。

- 解析器：`analysis/scripts/wb86.py`
- 文本：`analysis/extracted/sogou_wubi86.txt`（`word<TAB>code<TAB>priority`）

## 2. QQ 五笔 SBWQ（`wubi.dict`）——已完整解码

头部 16 字节：

```
char[4] "SBWQ"
u32     version = 0x10000
u32     file_size
u32     count
```

随后是 0xFE4C 字节的词首索引（由 `QQWBDictMerge.exe sub_45A460` 写入，`memset(...,0xFF)`），
记录区从 **0xFE5C** 开始：

```
u32 index      五笔编码索引，从 1 开始
u32 frequency  词频，值越大越靠前
u8  flag          单字：1-3 = 简码级别，4 = 仅全码；词组为 0
u8  const = 1
u16 pad
UTF-16LE word, NUL 结尾
```

实测：**94 939 条**，恰好到 EOF；90 673 个不同词；flag 分布 {0:69701, 4:17115, 3:6566, 2:1478, 1:79}。

索引按 a 到 y 的 1 至 4 字母编码依字典序排列，前缀先于其扩展。
例如 `a`、`aa`、`aaa`、`aaaa` 对应 1 至 4。每层子树大小依次为 16276、651、26、1。
逐层将索引减一后除以子树大小，商给出当前字母，余数为下一层索引，余数为零时结束。
共 406 900 个有效索引。相同字词和编码的重复记录保留最高词频。

- 解析器 `analysis/scripts/qq_wubi.py`
- 文本 `analysis/extracted/qq_wubi86.txt`（`word<TAB>code<TAB>freq`，94 926 行）

## 3. QQ 单字拼音表（`pinyincode.dict`）——已完整解码

QQ 五笔安装包里的明文表（不是拼音词库，是单字读音表）：

```
u8   version[2] = 1,1
char uuid[36]   = "e2fbe37f-32f8-477a-b369-aa731d845f07"
u32  file_size
u32  index[]    从 U+3440 起每个 UTF-16 码位一项；0xFFFFFFFF = 无数据，
                否则为记录文件偏移（记录区 0x1B2FA 起，共 20 946 条）
u8   nreadings; nreadings x (u8 len; ASCII 拼音+声调数字)
```

实测索引跨度 U+3440..U+A0B3，**20 946 个有读音的字**，例：`一 yi1`、`丁 ding1 zheng1`。

- 解析器：`analysis/scripts/qq_pinyincode.py`
- 文本：`analysis/extracted/qq_pinyin_chars.txt`

同目录 `Uni2Pinyin.bin` 是 1996 年的公开 Unicode→拼音文本表（`#\tName: Unicode Pinyin table`），
可直接读，不属于厂商词库。

## 4. 拼音基础词库

三家都是 IME 私有容器，现已全部解码（搜狗旧格式、QQ、百度）：

**搜狗 `sgim_sys.bin`（旧 “sys v8” 容器）——已完整解码**
- 头：`CC DD EE FF`（u32 0xFFEEDDCC）、版本 0x25904239、40 字节头；小端、LSB-first 位流。
- 0x3C 起 54 个 `(u32 size, u32 count)` 块，按 `i(2) × j(9) × k(3)` 排列；载荷从 0x1F4 开始；
  尾部单字表在 0x4268D2（85 820 B = 8 582 × 10），文件止于 0x43B80E。
- i=0 是 200 000 词的核心表，i=1 是其余 431 454；j 决定词长 `n = j+2`（2..10 字）；
  k 决定词尾下标位宽：<512 → 9 位，512..2047 → 11 位，2048..8191 → 13 位。
- 词记录（位打包）：`n × 下标(w 位); f1 11b 频度分（越小越常用）; f2 8b 标志;
  f3 17b; f4 1b [f5 6b]; f6 1b [f7 4b]`。
- 尾记录 10 B（同时是单字表）：`char16 | 音节9 | 频度存在1 | 频度11 | 标志8 | attr3 | id17 | 条件扩展`。
- 音节 id 0..412 = 413 个无调普通话音节（按声母、再按字母序，含 dei/den/dia/fiao/kei/lo/me/nun/nve/rua/shei/tei/yo/zhei/lv/lve/nv/nve）；
  413..448 = 字符 a-z 与 0-9。该映射使全部 54 块严格有序，是唯一自洽的分配。
- 实测：**631 454 条词** + **8 582 条单字**（7 771 个不同字）；k0/k1/k2 = 153 022/375 139/103 293；
  全部 54 块按拼音严格排序（631 454 条相邻记录 0 逆序）；同一词有 4 972 条多音。
- 文件不存声调（413 个音节全为无调），输出拼音无调。

- 解析器：`analysis/scripts/sogou_pinyin.py`（`--verify` 自校验）
- 文本：`analysis/extracted/sogou_pinyin.txt`（`word<TAB>pinyin<TAB>freq<TAB>kind`，631 454 词 + 8 582 单字）

**QQ `sgim_core.bin`（已完整解码）**
- 全文件没有 ASCII 拼音；拼音由 `sgim_py.bin` 的 439 项音节表（413 个无调拼音 + A-Z）
  经 441x441 转移矩阵和扁平化 trie 编码，词条在 0x8AB74B 起的长度前缀 UTF-16LE 流中。
- 493,099 条词条、330,766 个读音组；每条 9 字节记录带 11 位候选优先级分数
  （437..1673，越小越常用，不是原始词频）。格式细节、偏移和校验见
  `tmp/re/qq_pinyin/formats.md`，解码器为 `analysis/scripts/qq_pinyin.py`，
  输出 `analysis/extracted/qq_pinyin.txt`。
- 注意：文件不存声调，也没有原始频次；只有上述 11 位分数。
- 同安装包的 `QQWubi_Setup.../$_21_/pinyin.dict`（3.79 MB，magic `0x6FB832C9`，熵 6.0）
  同样不是明文。

**百度 `rawdict.dat.tmp`（0xBDBA1D56 / 0x5CB458FD）——已完整解码**

64 字节头（LE）：

| 偏移 | 含义 |
|---|---|
| 0x00 | magic1 0xBDBA1D56 |
| 0x04 | magic2 0x5CB458FD（按文件不同，五笔是 0x564AAEE7） |
| 0x08 | 版本/标志 |
| 0x0C | n_chars = 32 706（13 字节单字记录条数） |
| 0x10 | n_words = 784 353 |
| 0x14 | n_unused = 89 993 |
| 0x18 | n_extra = 23 714 |
| 0x1C | n_slots = 2 391 878（u16 词槽数） |
| 0x20 | n_ascii = 189 709（ASCII 池字节数） |
| 0x24 | n_pystr = 1 738（带调拼音池 u16 数） |
| 0x28..0x3F | 16 字节签名/种子，解码不用 |

文件总长恒等于
`64 + 0x630 + 13*n_chars + 2*n_pystr + 2*n_slots + n_ascii + 3*2*(n_words+n_extra) + n_words + 4`，
末尾 u32 是前面所有字节之和（mod 2^32）。本样本两条校验都精确成立。

段顺序：0x630 拼音索引表 → 13 字节单字记录 → 带调拼音池（UTF-16LE，NUL 分隔）→
u16 词槽流 → ASCII 池 → 三个 (n_words+n_extra) 的 u16 数组（辅助 / 词频 / 排名）→
n_words 个标志字节 → 校验和。

13 字节单字记录：`+0 simp; +2 trad; +4 (低 9 位=读音组, 高 7 位=类型); +6 字频;
+8 XOR mask; +10 24 位读音频`。解码：`simp = (+0) ^ mask ^ group`，`trad = (+2) ^ mask ^ group`。
**整个混淆就只有这个逐记录 mask，没有全局密钥或压缩。**

词槽流：每个 u16 低 15 位是单字记录下标，bit15 表示词结束。词按读音组元组排序
（单调性 0 逆序）。读音组 1..414 是无调音节（固定字典序），416..510 是 ASCII 0x20..0x7E；
ü 组（191/235/188/232）单列。词频取第二个 u16 数组，范围 7..22 980。

- 解析器：`analysis/scripts/baidu_pinyin.py`
- 单字从 13 字节记录提取，保留多音字的不同读音。同字同音取最高字频，跳过 ASCII 读音组。
- 文本：`analysis/extracted/baidu_pinyin.txt`（`word<TAB>无调拼音<TAB>词频`，816 370 条）

带调拼音（428 个词条）只是独立显示池，没有逐词引用，因此输出为无调拼音。
同目录 `cz5.bin.tmp`（10.4 MB）是另一套 `"cz5 "` 容器，未纳入本次提取。

**百度五笔 `wbdict.dat.tmp`（0xBDBA1D56 / 0x564AAEE7）——已完整解码**
- 与百度拼音同族：只共享 magic1、1584 字节固定表、13 字节单字记录尺寸和字节和校验；
  头字段、段顺序、记录语义不同。
- 校验：`sum(data[:-4]) & 0xFFFFFFFF == u32@EOF`（本样本 0x08B2F7C7），长度公式逐字节成立。
- 段：0x38 固定 1584；0x668 3072；0x1268 起 24 985 条 13 字节记录；0x5072D 段 A；
  0x7D4B6 双字池；0x11638C 段 C；0x12A543 多字词流；0x1BA85A 目录；0x22B820 校验。
- 13 字节记录：`+0 简; +2 繁（均 XOR (u16@+4 & 0x1FF)); +4 低 9 位=读音组, 高 7 位=类型;
  +6..+9 五笔码字母（1..26 = a..z，0 结束）; +10 词频; +12 标志`。
- 双字池：`u32 size` 后是子表 `u8 count, 3 跳过字节, count × {u16 id0, u16 id1, u16 freq}`；
  多字流：`u32 size` 后是 `u16 id0, u16 id1, u16 freq, u16 字...`，末字 bit15 标记。
- 词组码：单字用原码；双字各取前 2 码；3 字 = `c0[0]+c1[0]+c2[0]+c2[1]`；
  4 字以上 = `c0[0]+c1[0]+c2[0]+末字[0]`。
- 目录之前的 `0x1B9D62` 和 `0x1B9DCA` 分别为一级 `u32[26]` 和二级 `u32[26][26]` 简码表。
  字母 a 到 y 对应下标 1 到 25，表内非零值为单字记录索引。简码采用同字最高词频。
- 共 **103 534 条**，含 20 636 单字、62 717 双字、19 540 多字、25 个一级简码和 616 个二级简码。
  与搜狗五笔交叉校验：单字 20 634/20 635 码一致（仅 餸 wyvp vs wyvd），
  双字 47 522/47 522、三字以上 10 972/10 972 一致。

- 解析器：`analysis/scripts/baidu_wubi.py`
- 文本：`analysis/extracted/baidu_wubi.txt`（`word<TAB>code<TAB>freq`）

三份拼音词库的解码路径：搜狗走 `SogouPY64.ime` 的旧 sys v8 加载器；QQ 走
`QQPinyin_x64.ime` 的矩阵 + trie 结构；百度 `rawdict.dat.tmp` 只需按 13 字节单字记录的
mask 解码，无需加载器。三家都不存声调，因此输出均为无调拼音。

---

## 复现

```bash
python -I analysis/scripts/wb86.py
python -I analysis/scripts/qq_wubi.py
python -I analysis/scripts/qq_pinyincode.py
python -I analysis/scripts/sogou_pinyin.py \
    input-method-skins/sogou_pinyin_16.10/16.10.0.5858/sgim_sys.bin \
    analysis/extracted/sogou_pinyin.txt
python -I analysis/scripts/qq_pinyin.py --out analysis/extracted/qq_pinyin.txt
python -I analysis/scripts/baidu_pinyin.py \
    input-method-skins/BaiduPinyinSetup_6.1.13.13/dict/rawdict.dat.tmp \
    -o analysis/extracted/baidu_pinyin.txt
python -I analysis/scripts/baidu_wubi.py \
    input-method-skins/BaiduWubiSetup_1.2.0.67/dict/wbdict.dat.tmp \
    -o analysis/extracted/baidu_wubi.txt
```

输出在 `analysis/extracted/`。文本均为 UTF-8、`\n` 换行、首行 `#` 注释说明列含义。
三份五笔、三份拼音词表都是厂商安装包自带的基础词库；单字简码/全码差异和 QQ 编码 id 的覆盖度见上文。
百度五笔的输入文件在 `tmp/extract/`（NSIS 拆包产物），其余直接来自 `input-method-skins/`。
