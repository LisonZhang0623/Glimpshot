# 掠影 Glimpshot

掠影是一款面向 Windows 的截图、标注和贴图工具。按快捷键框选屏幕内容，可以在选区内直接标注，再复制、保存为 PNG，或贴在桌面上对照。也可以用独立快捷键把剪贴板里的图片贴到屏幕上。功能以 Snipaste 的常用工作流为基线。 [Snipaste 功能介绍](https://zh.snipaste.com/)

本文是产品与技术设计草案。已确定 Windows 和 C++/Win32 技术路线，首轮以 Windows 11 x64 为验收环境。快捷键和功能安排为首版提案。

## 首版功能

| 模块 | 能力 |
| --- | --- |
| 启动 | 托盘常驻。从全局快捷键或托盘菜单开始截图、贴剪贴板图片。快捷键可配置，注册失败时提示原因并保留托盘入口。 |
| 截图 | 冻结桌面后矩形框选、吸附窗口外框或截取单个显示器。支持跨屏框选、像素级微调、选区尺寸显示和局部放大镜。 |
| 标注 | 在选区内绘制箭头、矩形、画笔、高亮和文字。提供马赛克、实心遮挡、撤销和重做。 |
| 输出 | 将合成后的选区复制到剪贴板、保存为 PNG 或生成贴图。复制与保存保持选区的原始像素尺寸。 |
| 贴图 | 支持截图直接贴图和剪贴板图片贴图。每张贴图独立置顶，可拖动、缩放、调透明度和切换鼠标穿透。通过托盘恢复已穿透贴图的交互。 |

后续优先补齐取色、文字和色值贴图、截图历史、贴图分组和恢复，以及延时截图、重复上次选区。组件级吸附和独立窗口采集有各自的系统接口，适合在外框吸附稳定后单独验证。

### 默认操作提案

| 操作 | 入口 |
| --- | --- |
| 开始截图 | `F1` 或托盘菜单 |
| 把剪贴板图片贴到屏幕 | `F3` 或托盘菜单 |
| 完成截图并复制 | `Enter` 或选区工具栏 |
| 保存 PNG | `Ctrl+S` 或选区工具栏 |
| 取消本次截图 | `Esc` |
| 恢复鼠标穿透贴图的交互 | 托盘菜单 |

截图会话从冻结桌面开始。松开鼠标后可以继续调整选区，或使用选区旁的工具栏标注和输出。取消文件保存对话框时返回当前选区。取消截图时保留已有剪贴板内容。剪贴板贴图入口遇到空剪贴板或无法读取的图片时提示原因。

## 技术方案

使用 **C++20、Win32、CMake 和 MSVC**。应用采用 Unicode，在常规 Windows 消息循环里处理托盘、热键和窗口。图像使用 Windows 自带的 GDI、WIC 和剪贴板接口。本机已有 Visual Studio Build Tools 2022、Windows SDK 10.0.26100.0 和附带的 CMake。此前已用 MSVC 编译并运行了 C++20 的 Win32 GDI 位图测试。

| 模块 | 职责 |
| --- | --- |
| 应用与托盘 | 注册热键、派发 `WM_HOTKEY`、管理一次截图会话和多个贴图窗口，保存本地设置。 |
| 桌面采集与选区 | 获取冻结帧和窗口边界，管理分屏遮罩、矩形选区、窗口吸附及坐标换算。 |
| 标注与图像输出 | 管理标注对象和撤销历史，合成图像，读写图像剪贴板及 PNG。 |
| 贴图窗口 | 管理图片、位置、显示比例、不透明度、置顶和鼠标输入状态。 |

### 托盘和热键

用 `Shell_NotifyIconW` 创建托盘图标，用 `RegisterHotKey` 注册全局热键。截图时再次触发截图热键，沿用当前会话。修改快捷键时先注册新绑定，再释放旧绑定。退出应用时释放注册并移除托盘图标。全局热键在普通 Windows 桌面会话验收。此前在 Codex 执行会话直接调用 `RegisterHotKey` 返回了 `Access is denied`。 [微软热键文档](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerhotkey)

### 采集、DPI 和窗口吸附

1. 在本次遮罩显示前采集可见桌面。用 GDI `BitBlt` 将桌面像素复制到自上而下的 32 位 DIB，读取像素前调用 `GdiFlush` 等待绘制完成。遮罩绘制和最终裁切共享这份冻结图像。 [BitBlt 文档](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-bitblt) · [DIB 同步要求](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-createdibsection)
2. 声明 Per-Monitor V2 DPI 感知。遮罩覆盖虚拟桌面，选区和截图像素统一用虚拟桌面的物理坐标，允许左侧或上方副屏产生负坐标。工具栏和放大镜按所在显示器的缩放设置绘制。显示器布局在会话中变化时结束该会话，下次触发时重新枚举。 [微软高 DPI 指南](https://learn.microsoft.com/en-us/windows/win32/hidpi/high-dpi-desktop-application-development-on-windows)
3. 遮罩显示前枚举可见顶层窗口，使用 `DWMWA_EXTENDED_FRAME_BOUNDS` 取得用于吸附的边界。窗口模式输出该矩形内的可见桌面像素。需要独立捕获窗口时再评估 Windows Graphics Capture。 [窗口边界文档](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getwindowrect) · [Windows Graphics Capture](https://learn.microsoft.com/en-us/windows/apps/develop/media-authoring-processing/screen-capture)

### 标注与输出

在内存里分别保存冻结图像和标注对象。用方向键微调选区时，标注和遮挡仍覆盖冻结画面上的原始位置。预览和输出共用同一套坐标与合成规则，导出时将已完成的标注和遮挡绘入选区像素。不透明截图发布 `CF_DIBV5` 和传统 `CF_DIB`，带透明度的图像提供 PNG 和 `CF_DIBV5`。PNG 使用 WIC 编码。剪贴板被其他应用占用或文件写入失败时，保留当前选区和标注以便重试。 [Windows 剪贴板格式](https://learn.microsoft.com/en-us/windows/win32/dataxchg/standard-clipboard-formats) · [WIC PNG 编码](https://learn.microsoft.com/en-us/windows/win32/wic/png-format-overview)

### 贴图窗口

每张贴图使用一个无边框 Win32 窗口。显示和置顶时采用非激活方式，保留当前应用焦点。用 `UpdateLayeredWindow` 绘制分层窗口并处理透明度，切换 `WS_EX_TRANSPARENT` 控制鼠标穿透。恢复交互的命令放在应用托盘。贴图缩放使用原始图像重新绘制，并保留原始像素供复制或保存。 [Win32 窗口特性](https://learn.microsoft.com/en-us/windows/win32/winmsg/window-features#layered-windows)

## 实现顺序

1. 打通托盘和热键、冻结桌面、矩形框选、取消和复制。先验收双屏混合缩放与跨屏裁切。
2. 加入窗口吸附、像素微调、放大镜、选区工具栏、标注和 PNG 保存。
3. 加入截图贴图与独立剪贴板贴图入口，再完成移动、缩放、透明度、鼠标穿透和恢复。
4. 验证快捷键冲突、剪贴板占用、保存失败和显示器布局变化，并记录热键触发到选区可交互的耗时。

## 首版验收

| 场景 | 通过条件 |
| --- | --- |
| 热键与取消 | 任意普通应用在前台时可通过已注册的快捷键打开遮罩。按 `Esc` 退出后旧剪贴板内容保留。模拟快捷键冲突时出现提示，托盘仍能截图。 |
| 双屏裁切 | 分别使用 100% 和 150% 缩放，将副屏置于主屏左侧。跨屏选区的边缘与接缝正确，复制和保存的图像与选区像素尺寸一致。 |
| 窗口吸附 | 鼠标移到目标窗口上时，预选区域与可见外框对齐。输出反映冻结时的可见桌面，并保持原始像素尺寸。 |
| 标注与导出 | 框选后绘制箭头、文字和遮挡，执行撤销与重做。粘贴到画图和打开另存的 PNG 时，两张图都与最终预览一致。 |
| 贴图与穿透 | 分别从截图和剪贴板生成贴图。切换应用后贴图仍置顶，可移动、缩放和调透明度。开启穿透后能操作下方应用，托盘可恢复贴图交互。 |
| 出错与恢复 | 剪贴板被占用、保存路径不可写或显示器布局变化时，应用能回到约定的状态，托盘操作和下一次截图可正常使用。 |
