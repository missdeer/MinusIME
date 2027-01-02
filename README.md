# MinusIME · 拼音减减与五笔减减

MinusIME 是面向 Windows 和 macOS 的简体中文输入法。两端共用 C++23 输入核心，分别通过 Windows TSF 和 macOS InputMethodKit 接入系统。拼音支持全拼与词条简拼，五笔支持 86 版、98 版和新世纪版。

- 支持上下文联想和本地词频学习。
- 支持横排和竖排候选窗口，以及搜狗 `.ssf`、QQ `.qpys`、百度 `.bps` 和小鸭五笔 `.skn` 皮肤导入。
- 右键点击状态栏，选择「设置」即可调整候选数量、翻页和选字键、中文数字及字库范围。两套输入方案分别保存设置。

## macOS

[从源码构建并安装](MinusIME/README.md#macos-构建和安装)本机签名的 `MinusIME.app`。合并版包含拼音减减和五笔减减两个输入模式。也可以构建两套独立版，三种产品都可生成 ZIP 和 PKG。macOS 版仍需在已启用输入源的真实应用中验证。

## Windows 下载安装

在 [Windows CI](https://github.com/missdeer/MinusIME/actions/workflows/windows-ci.yml) 成功运行的 Artifacts 中，选择「减减输入法」的 ZIP 便携包或 EXE 安装包即可同时安装拼音减减和五笔减减。只需要一种输入法时，可下载对应的独立包。合并版和独立版共用注册标识，切换前请先卸载原版本。

使用 [ZIP 便携包](MinusIME/README.md#便携包) 时，完整解压后双击 `install.bat`，确认管理员权限提示，重开应用并按 Win+空格切换。注册后请保留解压目录，移动或删除前先运行 `uninstall.bat`。

使用 Inno Setup [生成 EXE 安装包](MinusIME/README.md#生成-exe-安装包)，输出目录为 `MinusIME/out/installers`。

## Windows 从源码安装合并版

需要 Visual Studio 2022 17.14 的 C++ 桌面开发工具、Windows SDK、CMake 3.26 或更新版本及 Ninja。在 x64 Native Tools Command Prompt 中，从仓库根目录运行：

```bat
cd MinusIME
cmake -S . -B build-msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-msvc-x64
ctest --test-dir build-msvc-x64 --output-on-failure
cmake --install build-msvc-x64 --prefix out/x64
deploy.bat check
```

然后双击 `MinusIME` 目录下的 `install.bat`，在 Windows 弹出用户账户控制提示时确认。重开要输入文字的应用，按 Win+空格选择「拼音减减」或「五笔减减」。用 `nihao` 或 `wqvb` 输入「你好」。如需卸载，双击同目录的 `uninstall.bat`。

32 位构建、输入按键、联想数据和皮肤格式的详细说明见[项目使用文档](MinusIME/README.md)。

## 基础词库来源与许可证

右键单击状态窗，在「基础码表」中切换词库。拼音和五笔分别保存选择，默认均使用 Rime。拼音有 6 份基础词库。五笔有 5 个词库来源，每个来源都可选 86 版、98 版或新世纪版，共 15 份。

五笔减减可在「设置 → 系统设置」中勾选[启用万象扩展词库](MinusIME/README.md#万象五笔扩展词库)。输入第四码时，输入法会按当前五笔版本补充万象候选。

| 基础码表 | 来源 | 词库许可证 |
| --- | --- | --- |
| Rime拼音 | [Rime 袖珍简化字拼音](https://github.com/rime/rime-pinyin-simp/tree/0c6861ef7420ee780270ca6d993d18d4101049d0)，源自 Android Pinyin IME | [Apache-2.0](MinusIME/data/pinyin-LICENSE) |
| QQ拼音 | QQ 拼音 6.7.6600.400 的 `sgim_core.bin` | 未注明 |
| 搜狗拼音 | 搜狗拼音 16.10.0.5858 的 `sgim_sys.bin` | 未注明 |
| 百度拼音 | 百度拼音 6.1.13.13 的 `rawdict.dat.tmp` | 未注明 |
| 万象拼音 | [万象拼音 Lite](https://github.com/amzxyz/rime-wanxiang/tree/dd57164b16ee4b227b8e155bd0e1041f54437ec2/dicts) 的单字、基础词、多音词和地名表 | [CC BY 4.0](MinusIME/data/wanxiang-LICENSE) |
| 雾凇拼音 | [雾凇拼音](https://github.com/iDvel/rime-ice/tree/a324536f15d62f0f46315c4ee93f58d01d294342/cn_dicts) 的 `8105`、`base` 和 `ext` 表 | [GPL-3.0-only](LICENSE) |
| Rime 86五笔 | [Rime 五笔 86](https://github.com/rime/rime-wubi/tree/152a0d3f3efe40cae216d1e3b338242446848d07)，源自 ibus-table | [LGPL-3.0](MinusIME/data/wubi-LICENSE) |
| QQ 86五笔 | QQ 五笔 2.4.629.400 的 `wubi.dict` | 未注明 |
| 搜狗 86五笔 | 搜狗五笔 5.5.0.2594 的 `wb86.bin` | 未注明 |
| 百度 86五笔 | 百度五笔 1.2.0.67 的 `wbdict.dat.tmp` | 未注明 |
| 极点 86五笔 | [KyleBing 的极点五笔 86 主码表](https://github.com/KyleBing/rime-wubi86-jidian/blob/4d08110b8080f6577dad733ada7e5ae5c5e878fd/wubi86_jidian.dict.yaml) 4.3 | [MIT](MinusIME/data/jidian-LICENSE) |

「未注明」表示本仓库未收录该词库的授权条款。QQ、搜狗和百度的六份词库提取自各自的输入法安装包，详见[样本来源和格式说明](analysis/base-dict-formats.md)。再分发前请向相应权利人确认授权。

### 98 五笔和新世纪五笔的编码来源

菜单中的 Rime、QQ、搜狗、百度和极点表示词条来源。项目从上表的五份 86 版词库分别生成 98 版和新世纪版，保留各自的词组和词频。转换表的许可见下表，原词库的授权情况见上表。

| 版本 | 单字编码来源 | 编码表许可 |
| --- | --- | --- |
| 98 五笔 | [98 五笔小组 Unicode 码表 3.1](https://github.com/yanhuacuo/98wubi-tables/blob/6b8b6fb9d3c34e0d5e3b17211e1f1c100e7eb697/wubi98_U.dict.yaml) | [Unlicense](MinusIME/data/wubi98-LICENSE) |
| 新世纪五笔 | [byujiang 的新世纪五笔码表 0.9](https://github.com/byujiang/wubi06_rime/blob/fc1cedbb21cde3ca160ce291888fa70697720ab3/dicts/wubi06.dict.yaml) | 仓库标注 [GPL-3.0](LICENSE)，原始码表授权未核实 |

编码来源参考[水杉输入法的来源说明](https://github.com/metasequoiaime/msime-dictionary/blob/3e20ff03c88643a71a8e8fb70c79a82bd44236f3/NOTICE.md)。新世纪版单字表覆盖范围较小，部分生僻字缺码。详见[转换规则和覆盖范围](MinusIME/README.md#五笔码表转换)。

## 许可证

MinusIME 原创代码采用 NO CLAUDE Reciprocal License 1.0。完整条款见 [LICENSE](LICENSE)。随附码表和 miniz 的许可证分别位于[码表目录](MinusIME/data/)和 [miniz 许可证文件](MinusIME/third_party/miniz/LICENSE)。
