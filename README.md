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

## 许可证

MinusIME 原创代码采用 NO CLAUDE Reciprocal License 1.0。完整条款见 [LICENSE](LICENSE)。随附码表和 miniz 的许可证分别位于[码表目录](MinusIME/data/)和 [miniz 许可证文件](MinusIME/third_party/miniz/LICENSE)。
