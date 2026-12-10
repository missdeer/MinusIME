# 拼音减减 · 五笔减减

Windows 桌面 TSF 输入法，使用 C++23 和 CMake。一个 MinusIME.dll 注册两套简体中文输入配置。Windows 输入法选择器显示 **拼音减减** 和 **五笔减减**，对应的英文产品名为 **Pinyin--** 和 **Wubi--**。

## 构建和测试

需要含 C++ 桌面开发工具的 Visual Studio 2022 17.14、Windows SDK、CMake 3.26 或更新版本与 Ninja。进入本目录，在 x64 Native Tools Command Prompt 执行以下命令。

```bat
cmake -S . -B build-msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-msvc-x64
ctest --test-dir build-msvc-x64 --output-on-failure
cmake --install build-msvc-x64 --prefix out/x64
```

如需 32 位宿主支持，在 x86 Native Tools Command Prompt 重复执行，将构建和输出目录分别改为 build-msvc-x86 和 out/x86。每个输出目录包含 MinusIME.dll、data 码表、联想示例和码表许可证。

## 安装和卸载

在项目目录运行 `deploy.bat check` 检查构建产物，然后双击 `install.bat` 安装，或双击 `uninstall.bat` 卸载。安装和卸载会在需要时弹出 Windows 用户账户控制提示。

```bat
.\deploy.bat check
.\install.bat
.\uninstall.bat
```

脚本直接注册 `out` 中的 DLL。在 x64 Windows 上，如果同时存在 x86 DLL，也会注册 32 位版本。请保留 `out` 目录。

注册后重开待测试应用，通过 Win+空格切换输入法。若列表里没有简体中文，先在 Windows 语言设置中添加中文（简体，中国），再检查该语言下的键盘列表。注册遵循 Windows TSF 的 COM 和语言配置流程。 [Microsoft TSF 注册文档](https://learn.microsoft.com/en-us/windows/win32/tsf/text-service-registration)

## 输入操作

| 操作 | 按键 |
| --- | --- |
| 全拼输入「你好」 | nihao |
| 五笔 86 输入「你好」 | wqvb |
| 选择普通候选 | 默认 1–6 |
| 选择第一页的联想候选 | 默认 7–9 |
| 移动高亮并上屏 | ↑ / ↓，空格确认 |
| 翻页 | Page Up / Page Down，或 Shift+Tab / Tab |
| 删除最后一码或取消组合 | Backspace 或 Esc |
| 原样上屏编码 | Enter |
| 直接输入大写字母 | Shift 或 Caps Lock |

五笔输入满四码后继续输入字母时，先确认当前首个完整码候选，再开始下一组。

拼音支持全拼和词条简拼。每个音节保留声母，可以省略部分或全部韵母字母。以元音开头的音节保留首字母。例如「知道」可以输入 `zhidao`、`zhdao`、`zhida`、`zhid` 或 `zhd`。完整匹配优先，简拼候选也参与联想重排。

## 状态窗口、设置和皮肤

状态窗在输入法取得焦点时显示在当前屏幕工作区右下角。四个按钮分别控制中英输入、全角半角、中文或英文标点，以及皮肤。状态窗优先显示当前皮肤的按钮图标。默认使用中文输入、半角字符、中文标点和竖排候选。右键单击状态窗可以选择候选窗口横版或竖版。横排按可用宽度换行。

按住鼠标左键即可拖动状态窗。当前应用切换输入焦点后，状态窗仍显示在拖到的位置。

右键单击状态窗并打开「设置」。拼音减减和五笔减减分别保存设置，点击「确定」即生效。

- 每页可显示 3、5 或 6 个普通候选。禁用数字键选字时，每页固定为 3 项并隐藏联想候选。
- 可启用 `-` / `=` 或 `,` / `.` 翻页。左右 Shift 默认选择第 2、3 项，也可关闭 Shift 选字，或启用 `;` 和 `'` 作为选字键。
- 启用「中文数字」后，输入 `123` 可选择「一二三」「一百二十三」或「壹佰贰拾叁」，按 Enter 则原样上屏。
- 候选检索可使用不限、GB2312 或 GBK 字符范围。也可跳过用户词库或关闭错误提示音。五笔支持四码自动调频。

点击皮肤按钮并选择「选择皮肤文件」，可导入搜狗 `.ssf`、QQ `.qpys` 或百度 `.bps`。导入后立即应用，两种输入法共用当前用户的皮肤。旧缓存会回退到内置样式，可从原始皮肤文件重新导入。「恢复默认皮肤」可切换回内置样式。

转换器支持搜狗 ZIP 和版本 3 的 `.ssf`、QQ 2.0 XML 的 `.qpys`，以及带窗口 XML 的百度 ZIP `.bps`。导入时提取候选背景、状态栏背景和按钮图标，以及切片、边距、候选字体和颜色。缺少某个按钮图标时显示内置图标。

ZIP 和 Deflate 由静态链接的 miniz 3.1.1 处理，许可证随部署包提供。图片解码与 PNG 编码使用 Windows Imaging Component。 [miniz 源码与许可证](https://github.com/richgel999/miniz/tree/3.1.1) · [Windows Imaging Component](https://learn.microsoft.com/en-us/windows/win32/wic/-wic-api)

## 联想和数据

- 上屏后记录最近两个词元。下一次组合的首键查询 bigram、trigram 和用户词对，先筛掉绝对证据不足的结果，再按最高来源分合并并加来源一致性分数。跳过主候选中已有的词，最多将三个联想候选以蓝色追加到第一页候选末尾，选中即结束组合并上屏。
- 输入过程中，根据上下文后继与键入记忆重排第一页普通候选。提权上限为 2.0 倍。预测候选单独计分，它们的选择不会写入键入记忆。
- 用户学习使用 30 天半衰期。两种方案分别在 TSF 会话结束时将增量批量保存到 %LOCALAPPDATA%\MinusIME\assoc。键入记忆存组合哈希，词对存实际学习到的词。退出使用这两套输入法的应用后，删除该目录可清空学习数据。
- data/association.txt 随项目附带少量人工示例，供冷启动和测试。每行由计数及空格分隔的词元构成。移除该文件后可运行纯用户学习。当前实现使用内存词表及按上下文缓存。融合文档中的大规模 mmap 词表、自动性能降级和语料回放指标留待有生产语料后验证。

## 码表来源

码表以原始 UTF-8 文件随项目分发，许可证和署名在 data 内。解码器和 TSF 服务由本项目实现。

- 拼音码表采用 Apache-2.0 的 Rime 袖珍简化字拼音词典。 [固定版本](https://github.com/rime/rime-pinyin-simp/tree/0c6861ef7420ee780270ca6d993d18d4101049d0)
- 五笔码表采用 LGPL-3.0 的 Rime 五笔 86 词典。 [固定版本](https://github.com/rime/rime-wubi/tree/152a0d3f3efe40cae216d1e3b338242446848d07)

## 许可证

MinusIME 项目采用 GNU GPLv3。完整条款见仓库根目录的 [LICENSE](../LICENSE)。
