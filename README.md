# MinusIME · 拼音减减与五笔减减

MinusIME 是 Windows 桌面的简体中文输入法，基于 Windows 文本服务框架（TSF）。同一个 DLL 提供两套输入方案，分别支持全拼与词条简拼、五笔 86。

- 支持上下文联想和本地词频学习。
- 支持横排和竖排候选窗口，以及搜狗 `.ssf`、QQ `.qpys` 和百度 `.bps` 皮肤导入。
- 右键点击状态栏，选择「设置」即可调整候选数量、翻页和选字键、中文数字及字库范围。两套输入方案分别保存设置。

## 独立安装包

可分别使用拼音减减和五笔减减的 [ZIP 便携包](MinusIME/README.md#便携包)。完整解压后双击 `install.bat`，确认管理员权限提示，重开应用并按 Win+空格切换。注册后请保留解压目录，移动或删除前先运行 `uninstall.bat`。

拼音减减和五笔减减可分别安装和卸载。使用 Inno Setup [生成独立安装包](MinusIME/README.md#生成独立安装包)，输出目录为 `MinusIME/out/installers`。

## 从源码安装合并版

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

右键单击状态窗，在「基础码表」中切换词库。拼音和五笔分别保存选择，默认均使用 Rime。下表按菜单顺序列出随包提供的 6 份拼音词库和 5 份五笔词库。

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

## 许可证

MinusIME 原创代码采用 NO CLAUDE Reciprocal License 1.0。完整条款见 [LICENSE](LICENSE)。随附码表和 miniz 的许可证分别位于[码表目录](MinusIME/data/)和 [miniz 许可证文件](MinusIME/third_party/miniz/LICENSE)。
