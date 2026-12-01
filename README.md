<div align="center">
  <br>
  <a href="assets/readme/glimpshot-icon-design.png">
    <img src="assets/readme/glimpshot-icon.png" alt="掠影水墨图标，点击查看设计原稿" width="144" height="144">
  </a>

  <h1>掠影 · Glimpshot</h1>

  <p><em>浮光掠影</em></p>
  <p><strong>Windows 原生截图、标注与贴图工具</strong><br>截取屏幕上的一角，随手标出重点，复制、保存或贴到桌面。</p>

  <p>
    <img src="https://img.shields.io/badge/Platform-Windows%2011%20x64-6b5d4c?style=flat-square" alt="Windows 11 x64">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%2B%20Win32-383330?style=flat-square" alt="C++20 与 Win32">
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.0.3">
      <img src="https://img.shields.io/badge/Release-v1.0.3-746c62?style=flat-square" alt="正式版 v1.0.3">
    </a>
  </p>

  <p>
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.0.3"><strong>下载正式版</strong></a>
    &nbsp;·&nbsp;
    <a href="#使用演示">使用演示</a>
    &nbsp;·&nbsp;
    <a href="#操作流程">操作流程</a>
    &nbsp;·&nbsp;
    <a href="#主要功能">主要功能</a>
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

从 [v1.0.3 正式版](https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.0.3) 下载 Windows x64 便携包，解压并运行 `Glimpshot.exe`。掠影会驻留在任务栏通知区域。

1. **截图。** 按 `F1` 开始，拖出选区、点击窗口，或按空格选中鼠标所在的显示器。用方向键逐像素移动选区，用 `M` 切换放大镜。
2. **标注。** 在选区工具栏选择工具，指针停留在图标上会显示名称。选用支持调色的工具后，点击色块或按 `C` 打开调色板，在 8 种预设色中选择，或点 `+` 自定义颜色。用 `Ctrl+Z` 撤销，用 `Ctrl+Y` 重做。
3. **输出。** 按 `Enter` 复制到剪贴板，`Ctrl+S` 保存 PNG，或 `Ctrl+T` 将截图贴到桌面。按 `Esc` 取消截图。

### 截图文字识别

框选后点击工具栏的「识别文字」或按 `O`。可以选取部分文字复制，也可以点击「复制全文」。识别在本机完成，依赖 Windows OCR。可选语言由系统已安装的 OCR 语言包决定。

### 默认全局快捷键

| 快捷键 | 操作 |
| --- | --- |
| `F1` | 开始截图，选定区域后可标注并输出 |
| `Ctrl+F1` | 选定区域后直接复制到剪贴板 |
| `Shift+F1` | 输入选区的像素宽高，移动选区后单击或按 `Enter` 确认位置 |
| `F3` | 贴出剪贴板中的图片 |
| `Shift+F3` | 隐藏贴图，或恢复显示当前贴图组 |
| `Ctrl+F3` | 切换到下一贴图组 |

### 托盘菜单

- **最近截图**保留本次运行期间成功输出的截图，最多 8 张，图像数据合计不超过 64 MiB。选择一条可贴到桌面，也可清空记录。
- **贴图管理**可新建和切换贴图组、恢复贴图鼠标交互或关闭当前组的贴图。
- 全局快捷键可从托盘暂停、恢复或重新配置。「帮助与更新」提供使用帮助、检查更新和版本信息，托盘菜单也可重新启动掠影。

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

掠影采用 **C++20 + Win32**，通过 CMake 和 MSVC 构建。桌面采集使用 GDI，工具栏图标使用 GDI+，PNG 编码使用 WIC。

架构设计和验收场景见 [Windows 产品与技术方案](docs/windows-design.md)。

## 本地构建

使用 Visual Studio 2022 或 Build Tools 2022 的 C++ 桌面开发工具、Windows SDK 和 CMake。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\Glimpshot.exe
```

若终端找不到 `cmake`，可从 Visual Studio 的开发人员终端运行，或使用 Visual Studio Build Tools 中附带的 `cmake.exe`。

各版本的原始发布文件分别保存在 `release/v<版本>/`。发布新正式版时，将发布包中的可执行文件解压到 `release/Glimpshot.exe`，可直接运行。
