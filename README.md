<div align="center">
  <br>
  <a href="assets/readme/glimpshot-icon-design.png">
    <img src="assets/readme/glimpshot-icon.png" alt="掠影水墨图标，点击查看设计原稿" width="144" height="144">
  </a>

  <h1>掠影 · Glimpshot</h1>

  <p><em>浮光掠影</em></p>
  <p><strong>Windows 原生截图、标注、贴图与录屏工具</strong><br>截取一角，标出重点，或录下带讲解的操作过程。</p>

  <p>
    <img src="https://img.shields.io/badge/Platform-Windows%2011%20x64-6b5d4c?style=flat-square" alt="Windows 11 x64">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%2B%20Win32-383330?style=flat-square" alt="C++20 与 Win32">
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/latest">
      <img src="https://img.shields.io/badge/Release-v1.3.0-746c62?style=flat-square" alt="v1.3.0 正式版">
    </a>
  </p>

  <p>
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/download/v1.3.0/Glimpshot-v1.3.0-win-x64.zip"><strong>下载 v1.3.0 便携版</strong></a>
    &nbsp;·&nbsp;
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.3.0">更新说明</a>
    &nbsp;·&nbsp;
    <a href="#使用演示">使用演示</a>
    &nbsp;·&nbsp;
    <a href="#操作流程">操作流程</a>
    &nbsp;·&nbsp;
    <a href="#录制-mp4-视频">录制视频</a>
    &nbsp;·&nbsp;
    <a href="#红线-ai-协作">红线 AI 协作</a>
    &nbsp;·&nbsp;
    <a href="#技术栈">技术栈</a>
    &nbsp;·&nbsp;
    <a href="#本地构建">本地构建</a>
    &nbsp;·&nbsp;
    <a href="docs/windows-design.md">设计文档</a>
  </p>
</div>

---

## 使用演示

<div align="center">
  <img src="assets/readme/glimpshot-demo.gif" alt="在掠影中框选桌面区域，添加箭头和高亮，然后将截图贴到桌面并拖动贴图" width="820">
</div>

---

## 操作流程

下载 [Windows x64 便携包](https://github.com/LisonZhang0623/Glimpshot/releases/download/v1.3.0/Glimpshot-v1.3.0-win-x64.zip)，完整解压后运行 `Glimpshot.exe`。在任务栏通知区域右键掠影图标，可以找到录制、历史、首选项和红线入口。

升级时先退出旧版，再把 `Glimpshot.exe` 和 `Glimpshot-MCP.exe` 一起替换。日常截图、OCR、贴图和录屏只用主程序，红线协作默认关闭。

1. **截图。** 按 `F1` 开始，拖出选区、点击窗口，或按空格选中鼠标所在的显示器。拖动选区边缘或四角可以调整范围，已有标注保留在原图位置。用方向键逐像素移动选区，用 `M` 切换放大镜。
2. **标注。** 在选区工具栏选择工具，指针停留在图标上会显示名称。选用支持调色的工具后，点击色块或按 `C` 打开调色板，在 8 种预设色中选择，或点 `+` 自定义颜色。用 `Ctrl+Z` 撤销，用 `Ctrl+Y` 重做。
3. **输出。** 按 `Enter` 复制到剪贴板，`Ctrl+S` 保存 PNG，或 `Ctrl+T` 将截图贴到桌面。按 `Esc` 取消截图。

### 自定义截图工具栏

右键托盘图标，打开「首选项… → 截图工具栏…」。勾选要显示的按钮，选中一项后用「上移」「下移」改变位置。列表从上到下对应工具栏从左到右。点击「确定」再保存首选项，新截图会应用该布局。可以恢复默认布局。隐藏按钮时，对应快捷键仍可使用。

### 录制 GIF

从托盘选择「录制 GIF…」后框选，或在普通截图框选后点击工具栏上的播放图标，也可以按 `G`。1 秒倒计时后录制选区里的实时画面，最长 10 秒，可提前点「停止录制」或取消。录完后点击「保存 GIF…」选择路径。GIF 最高 10 帧/秒，大选区会等比缩放到 960 × 540 像素以内。

### 录制 MP4 视频

录制教程、讲解或超过 10 秒的操作时，用 MP4。按 `F1` 框选后按 `V` 即可打开录屏面板。

<div align="center">
  <img src="assets/readme/glimpshot-mp4.gif" alt="选择系统声音、麦克风和指针，倒计时后录屏，暂停、继续并保存 MP4" width="489">
</div>

1. 在托盘菜单选择「录制视频…」，拖动框选、点击窗口，或按空格选择当前显示器。也可以在常规截图的工具栏上点击摄像机图标。
2. 勾选需要的「系统声音」「麦克风」和「鼠标指针」。默认只录画面和指针。两路声音可分别开启，同时开启时会混成一条立体声音轨。建议用耳机监听，减少麦克风收进扬声器回声。
3. 点击「开始录制…」，选好保存位置。2 秒倒计时结束后开始录制。可以暂停、继续，暂停时间不计入成片。
4. 点击面板上的「停止并保存」，也可以在托盘菜单选「停止录屏并保存」。完成后点击「打开位置」查找视频。录制时按 `F1` 可找回面板。

**录制范围固定在选区的屏幕位置。** 窗口移走后会录到后面的内容。截图上的马赛克、遮挡和标注不会应用到视频。系统声音来自默认播放设备，可能包括其他应用的提示音。麦克风使用 Windows 默认输入设备。

视频采用 H.264，目标 24 帧/秒。横屏最大 1920 × 1080，竖屏最大 1080 × 1920。画面按比例缩放并调整到偶数像素，输出宽高均需至少 64 像素。音频采用 48 kHz AAC。视频持续写入目标目录，保存时需有足够的剩余空间。完成封装后才替换原文件。如果此时目标被占用，会提示可恢复文件的位置。

### 红线 AI 协作

需要让支持 MCP 的本地客户端读取指定区域、识别文字或协助录制时，可以开启一次限时访问。**默认不开启，也不会自动修改客户端配置。**

1. 将两个程序放在同一目录。右键托盘，打开「红线 · AI 协作…」，点击「复制 MCP 配置」。将配置合并到客户端的 `mcpServers`，已有的服务器可以保留。使用 Codex CLI 时可按[接入指南](docs/hongxian.md)注册。
2. 选择允许访问的区域、操作和时长。初始不勾选任何权限。可选 5、15、30 或 60 分钟。只需要读文字时，勾选「识别文字」即可。
3. 点击「开启本次访问」，让客户端先调用 `glimpshot_status`。悬浮面板会显示范围、剩余时间、最近操作和客户端自报的名称。
4. 点击「停止所有访问」或关闭面板即可撤权。锁屏、休眠、显示器布局变化或到期时也会停止访问。

<div align="center">
  <img src="assets/readme/glimpshot-hongxian.gif" alt="红线显示本次授权、截图请求、录制和虚拟鼠标操作，可暂停或停止访问" width="555">
</div>

**授权面向本机当前 Windows 登录会话中的客户端。** 客户端名称由其自行提供。历史图片可能含有选区外的内容。MP4、系统声音和麦克风须分别授权，两路声音默认都关闭。虚拟鼠标只能操作这次 AI 录制的暂停、继续和停止按钮。

掠影以本机临时文件交付 AI 截图和录制结果。请在结束访问前保存需要保留的文件。撤权会清理临时文件，客户端已经复制或发送的内容无法收回。请只使用可信客户端。

查看 [15 个工具、配置示例与权限说明](docs/hongxian.md)。

### 截图文字识别

框选后点击工具栏的「识别文字」或按 `O`。已经贴到桌面的图片也可以右键选择「识别文字」，直接识别原图。可以选取部分文字复制，也可以点击「复制全文」。识别在本机完成，可选语言由 Windows 已安装的 OCR 语言包决定。

### 屏幕取色

框选后，点击工具栏里的滴管图标，或按 `I`。单击要取色的像素，即可复制 `#RRGGBB` 并回到当前选区。按 `Esc` 也可返回选区。需要单独取色时，可以从托盘选择「屏幕取色…」。退出截图后按 `F3`，可把剪贴板上的色号贴成色卡。

### 默认全局快捷键

| 快捷键 | 操作 |
| --- | --- |
| `F1` | 开始截图，选定区域后可标注并输出 |
| `Ctrl+F1` | 选定区域后直接复制到剪贴板 |
| `Shift+F1` | 输入选区的像素宽高，移动选区后单击或按 `Enter` 确认位置 |
| `Ctrl+Shift+F1` | 按上次成功输出的选区截取当前屏幕，直接复制新图 |
| `F3` | 贴出剪贴板中的图片，或把 `#RGB`、`#RRGGBB` 色号贴成色卡 |
| `Shift+F3` | 隐藏贴图，或恢复显示当前贴图组 |
| `Ctrl+F3` | 切换到下一贴图组 |

### 托盘菜单

- **截图识别文字…** 从托盘直接框选要识别的区域。**最近截图**可把本次运行中的截图贴回桌面，最多保留 8 张，图像数据上限为 64 MiB。主菜单可直接**清空截图记录**。
- **延时截图**可选 3 秒或 5 秒。选好时间后打开目标菜单或悬浮提示，倒计时结束时冻结画面。倒计时期间可从同一菜单取消。
- **屏幕取色…** 可单独开启取色。贴出的色卡支持右键复制色号。
- **贴图管理**可新建和切换贴图组、删除空组、恢复鼠标交互或关闭本组贴图。双击或右键关闭单张贴图后，选「恢复刚关闭的贴图」可以恢复最近一张的位置、缩放和透明度。
- **首选项…** 可调整截图工具栏的顺序和显示项目，设置默认放大镜、是否记录最近截图和七个全局快捷键。关闭记录并保存会清空已有截图历史。
- **禁用全局快捷键**勾选时暂停热键，取消勾选后恢复。主菜单也提供「使用帮助」「检查更新…」「关于掠影」和重新启动入口。

### 步骤编号与滚动长截图

做教程时，点击截图工具栏的「步骤编号」图标或按 `N`，然后依次点击步骤位置，掠影会自动递增编号。可以更换颜色，也可以用撤销和重做调整步骤。

从托盘选「滚动长截图…」，框出网页或聊天记录的可视区域，再在目标窗口中手动向下滚动。每次保留一部分上一屏的内容，便于拼接。若提示无法匹配，向上滚回最近成功的位置，再小幅向下滚动。点击「完成并预览」可浏览长图，按原始尺寸复制或保存 PNG。单张长图最高 48,000 像素，图像数据上限 128 MiB。

---

## 主要功能

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>像素级截图</h3>
      <p>支持跨屏框选、窗口吸附和单屏截图。放大镜显示冻结画面中光标附近的像素及中心像素的颜色值。</p>
    </td>
    <td width="50%" valign="top">
      <h3>选区内标注</h3>
      <p>在选区内绘制箭头、矩形、画笔和高亮，或通过原生输入框添加文字。拖动马赛克或实心遮挡时显示临时边框，松手后边框消失，输出图片保留实际效果。</p>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>桌面置顶贴图</h3>
      <p>贴图可拖动、滚轮缩放、调整透明度和开启鼠标穿透。左键双击可交互的贴图即可关闭。右键菜单可复制或保存原尺寸图片，托盘可恢复已穿透贴图的交互。</p>
    </td>
    <td width="50%" valign="top">
      <h3>原始尺寸输出</h3>
      <p>复制到剪贴板或保存 PNG 时，保留选区的原始像素尺寸。输出图片包含已完成的标注和遮挡。</p>
    </td>
  </tr>
</table>

---

## 技术栈

掠影采用 **C++20 + Win32**，通过 CMake 和 MSVC 构建。桌面采集使用 GDI，工具栏图标使用 GDI+，PNG 和 GIF 编码使用 WIC。视频写入使用 [Media Foundation](https://learn.microsoft.com/en-us/windows/win32/medfound/tutorial--using-the-sink-writer-to-encode-video)，音频采集使用 [WASAPI](https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording)。红线辅助程序使用 Go 和 HongXian Kit，通过标准输入输出提供 MCP 工具。使用便携版无需安装 Go 或 FFmpeg。

参阅 [Windows 设计文档](docs/windows-design.md)、[v1.3.0 验收记录](docs/TODO.md) 和 [第三方声明](THIRD_PARTY_NOTICES.txt)。

## 本地构建

主程序使用 Visual Studio 2022 或 Build Tools 2022 的 C++ 桌面开发工具、Windows SDK 和 CMake。默认构建不需要 Go 或私有仓库访问权。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\Glimpshot.exe
```

若终端找不到 `cmake`，可从 Visual Studio 的开发人员终端运行，或使用 Visual Studio Build Tools 中附带的 `cmake.exe`。

构建红线辅助程序还需要 Go 1.26 或更高版本，以及 HongXian Kit 私有模块的读取权限。版本锁定在 [mcp/go.mod](mcp/go.mod)。有权限的开发者可单独建立完整构建目录。

```powershell
cmake -S . -B build/full -G "Visual Studio 17 2022" -A x64 -DGLIMPSHOT_BUILD_MCP=ON
cmake --build build/full --config Release
ctest --test-dir build/full -C Release --output-on-failure
```

录屏测试使用合成的画面和音频，测试程序不链接真实音频设备实现。需要验证已安装的 Windows OCR 语言包时，可在运行完整测试前设置 `$env:GLIMPSHOT_TEST_OCR = "1"`。

本地归档按 `release/v<版本>/` 保存 ZIP。最新的两个程序直接放在 `release/`，运行 `release/Glimpshot.exe` 即可。
