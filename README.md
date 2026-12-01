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
    <img src="https://img.shields.io/badge/Status-Design-746c62?style=flat-square" alt="当前处于设计阶段">
  </p>

  <p>
    <a href="#操作流程"><strong>操作流程</strong></a>
    &nbsp;·&nbsp;
    <a href="#首版功能">首版功能</a>
    &nbsp;·&nbsp;
    <a href="#技术栈">技术栈</a>
    &nbsp;·&nbsp;
    <a href="docs/windows-design.md">设计文档</a>
  </p>
</div>

---

## 操作流程

掠影目前处于设计阶段。首版围绕这三步展开。

1. **截取。** 用全局快捷键或托盘入口冻结桌面，拖出选区、吸附窗口外框，或截取单个显示器。
2. **标注。** 在选区内画箭头、圈出重点、加上文字，或遮住需要隐藏的内容。
3. **输出。** 将结果复制到剪贴板、保存为 PNG，或置顶贴到桌面。已经在剪贴板里的图片也可以直接贴上屏幕。

---

## 首版功能

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>像素级截图</h3>
      <p>支持跨屏框选、窗口吸附和单屏截图。放大镜、选区尺寸和像素级微调用于对齐截图边缘。</p>
    </td>
    <td width="50%" valign="top">
      <h3>选区内标注</h3>
      <p>提供箭头、矩形、画笔、高亮、文字、马赛克和实心遮挡，支持撤销与重做。</p>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>桌面置顶贴图</h3>
      <p>把截图或剪贴板图片钉在屏幕上，边看边操作。贴图可移动、缩放、调透明度，也可切换鼠标穿透。</p>
    </td>
    <td width="50%" valign="top">
      <h3>原始尺寸输出</h3>
      <p>复制与 PNG 保存都保留选区的原始像素尺寸，输出图像包含已经完成的标注和遮挡。</p>
    </td>
  </tr>
</table>

---

## 技术栈

掠影采用 **C++20 + Win32**，通过 CMake 和 MSVC 构建。桌面采集使用 GDI，PNG 编码使用 WIC，托盘、热键和贴图窗口使用 Windows 原生接口。

完整的产品范围、默认快捷键提案、技术设计、实现顺序和验收清单见 [Windows 产品与技术方案](docs/windows-design.md)。
