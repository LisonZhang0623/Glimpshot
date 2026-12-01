<div align="center">
  <br>
  <a href="assets/readme/glimpshot-icon-design.png">
    <img src="assets/readme/glimpshot-icon.png" alt="掠影水墨图标，点击查看设计原稿" width="144" height="144">
  </a>

  <h1>掠影 · Glimpshot</h1>

  <p><em>浮光掠影</em></p>
  <p><strong>Windows 原生截图、标注与贴图工具</strong><br>截取屏幕上的一角，随手标出重点，复制、保存或贴到桌面。</p>

  <p>
    <img src="https://img.shields.io/badge/Target-Windows%2011%20x64-6b5d4c?style=flat-square" alt="首轮验收目标为 Windows 11 x64">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%2B%20Win32-383330?style=flat-square" alt="C++20 与 Win32">
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.0.0-preview">
      <img src="https://img.shields.io/badge/Preview-v1.0.0-746c62?style=flat-square" alt="预览版 v1.0.0">
    </a>
  </p>

  <p>
    <a href="https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.0.0-preview"><strong>下载预览版</strong></a>
    &nbsp;·&nbsp;
    <a href="#操作流程">操作流程</a>
    &nbsp;·&nbsp;
    <a href="#首版功能">首版功能</a>
    &nbsp;·&nbsp;
    <a href="#技术栈">技术栈</a>
    &nbsp;·&nbsp;
    <a href="#本地构建">本地构建</a>
    &nbsp;·&nbsp;
    <a href="docs/windows-design.md">设计文档</a>
  </p>
</div>

---

## 操作流程

首次运行后，掠影常驻 Windows 任务栏通知区域。

1. **截取。** 按 `F1` 或从托盘开始截图。可以拖出选区、点击吸附窗口外框，或按空格选择鼠标所在的显示器。方向键以一像素为单位移动选区。
2. **标注。** 在选区工具栏选择矩形或箭头。用 `Ctrl+Z` 撤销，用 `Ctrl+Y` 重做。
3. **输出。** 按 `Enter` 复制、`Ctrl+S` 保存 PNG，或 `Ctrl+T` 置顶贴图。按 `Esc` 取消本次截图。

独立的 `F3` 快捷键可以直接贴出剪贴板图片。快捷键可从托盘修改，注册冲突时仍可通过托盘开始截图或贴图。

---

## 首版功能

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>像素级截图</h3>
      <p>支持跨屏框选、窗口吸附和单屏截图。选择时显示像素尺寸，方向键支持逐像素移动。</p>
    </td>
    <td width="50%" valign="top">
      <h3>选区内标注</h3>
      <p>在选区内直接绘制箭头和矩形，支持撤销与重做。</p>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>桌面置顶贴图</h3>
      <p>把截图或剪贴板图片钉在屏幕上，边看边操作。拖动可移动贴图，滚轮可缩放。右键调整透明度或开启鼠标穿透，托盘菜单可以恢复交互。</p>
    </td>
    <td width="50%" valign="top">
      <h3>原始尺寸输出</h3>
      <p>复制与 PNG 保存都保留选区的原始像素尺寸，输出图像包含已经完成的标注。</p>
    </td>
  </tr>
</table>

---

## 技术栈

掠影采用 **C++20 + Win32**，通过 CMake 和 MSVC 构建。桌面采集使用 GDI，PNG 编码使用 WIC，托盘、热键和贴图窗口使用 Windows 原生接口。

完整的产品范围、默认快捷键提案、技术设计、实现顺序和验收清单见 [Windows 产品与技术方案](docs/windows-design.md)。

## 本地构建

使用 Visual Studio 2022 或 Build Tools 2022 的 C++ 桌面开发工具、Windows SDK 和 CMake。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
.\build\Release\Glimpshot.exe
```

若终端找不到 `cmake`，可从 Visual Studio 的开发人员终端运行，或使用 Visual Studio Build Tools 中附带的 `cmake.exe`。
