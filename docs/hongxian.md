# 掠影 × 红线

掠影 v1.3.0 的 Windows 便携包附带 `Glimpshot-MCP.exe`。它用红线 HongXian Kit 为支持 MCP 标准输入输出模式的本机客户端提供 15 个工具。主程序负责弹出授权窗口、校验操作、采集选区和处理图片。常规截图和手动录屏不需要开启红线。

## 首次连接

1. 从 [正式版下载页](https://github.com/LisonZhang0623/Glimpshot/releases/tag/v1.3.0) 获取便携包，将两个程序解压到同一固定目录。运行 `Glimpshot.exe`。
2. 右键托盘图标，打开「红线 · AI 协作…」，点击「复制 MCP 配置」。把其中的 `glimpshot` 项合并到客户端的 `mcpServers`，保留原有配置。客户端会按需启动辅助程序，无需手动双击它。
3. 在掠影中点击「选择区域…」。拖动框选、单击窗口或按空格选中当前显示器，按 `Esc` 取消。只勾选需要的操作，选择 5、15、30 或 60 分钟，点击「开启本次访问」。
4. 让客户端调用 `glimpshot_status` 检查 `connected`、实际可用工具和选区尺寸。首次试用可只勾选「识别文字」，让它读取所选区域的文字。

<div align="center">
  <img src="../assets/readme/hongxian-access.gif" width="555" alt="红线授权窗口从默认关闭到选择区域、勾选操作并授权">
</div>

### 配置示例

下例假设文件放在 `D:\Apps\Glimpshot`。实际使用时以「复制 MCP 配置」给出的路径为准。两个程序移动后需同步修改客户端路径。

```json
{
  "mcpServers": {
    "glimpshot": {
      "command": "D:/Apps/Glimpshot/Glimpshot-MCP.exe",
      "args": []
    }
  }
}
```

使用 Codex CLI 时，也可以在 PowerShell 中注册同一个辅助程序。只需选择一种配置方式。

```powershell
codex mcp add glimpshot -- "D:\Apps\Glimpshot\Glimpshot-MCP.exe"
```

注册后按客户端要求重新加载配置或重启客户端。注册只让客户端知道怎样启动工具，每次允许访问哪些内容仍由掠影的授权窗口决定。

## 授权和数据边界

- **范围固定在屏幕上。** 选中窗口只确定授权矩形。移动窗口后，该位置的新内容也可能被读取。窗口截图返回可见桌面与授权范围的交集，可能包含遮挡窗口。不要在授权区域内显示敏感内容。
- **授权按本机当前 Windows 登录会话生效。** 同一用户会话中能运行对应程序的其他客户端也可能调用已勾选功能。面板显示的是客户端自报名称，不能作为身份凭证。不要在不可信的客户端中开启访问。
- **声音与历史有独立权限。** 勾选「录制 MP4」后才能选择「系统声音」或「麦克风」。客户端还要为单次录制显式请求对应来源。系统声音包含默认播放设备上其他程序的声音。读取历史可能取回授权选区外的截图。
- **操作可见。** 悬浮面板显示剩余时间、最近操作、录制和声音状态。虚拟鼠标只在该面板内显示红色指针，只能控制当前 AI 录制。它不会移动系统指针、发送系统按键或操作其他应用。
- **文件仅临时保留。** PNG、GIF、MP4 保存在当前用户的本地会话目录。图片缓存最多 16 张，原始像素合计不超过 128 MiB。最多保留最近 4 项录制。超过上限会淘汰最早的项目，请及时另存。接口只接受会话对象编号，不接受任意文件读写路径。
- **随时停止。** 关闭面板、点击「停止所有访问」或托盘「停止所有 AI 访问」即可撤权。锁屏、断开登录会话、休眠、显示器布局变化、到期或主程序退出也会结束访问。正在进行的 AI 录制会停止，临时文件会被清理。文件被占用或异常退出时，下次启动授权会再次尝试清理。需要保留视频时，先停止录制，等状态为 `ready`，将文件另存后再撤权。
- **客户端处理范围由其自身决定。** 掠影通过标准输入输出和本机回环连接交付结果，使用 Windows 用户目录访问控制和 DPAPI 保护本次连接信息。已显示的贴图、已复制或已发送给外部服务的内容无法通过撤权收回。

## 工具速查

坐标以授权范围左上角为 `(0,0)`，使用物理像素。下表中的“区域”指 `x`、`y`、`width`、`height` 四个整数，要么同时传入，要么全部省略。省略时使用整块授权区域。图片标注使用图片自身的坐标。响应正文为 JSON，文件结果包含本机路径 `path` 和到期时间 `expires`，时间单位为 Unix 毫秒。

| 工具 | 面板权限 | 参数与用途 |
| --- | --- | --- |
| `glimpshot_status` | 随时可查 | 无参数。未授权时返回 `connected: false` 和使用提示。 |
| `glimpshot_capture` | 区域截图 | 可选区域。返回 PNG、尺寸和 `imageId`。 |
| `glimpshot_window` | 窗口截图 | 传 `x`、`y` 定位窗口，返回裁剪后的 PNG 及其在授权区域中的位置。 |
| `glimpshot_ocr` | 识别文字 | 区域或 `imageId` 二选一。可指定本机已安装的 `language`。返回 `text`。 |
| `glimpshot_color` | 屏幕取色 | 传 `x`、`y`，返回 `#RRGGBB`。 |
| `glimpshot_pin` | 置顶贴图 | 传 `imageId`，创建桌面贴图，保留系统剪贴板。 |
| `glimpshot_history` | 读取历史 | 不传参数列出当前运行期间的最近截图。传 `historyId` 获取 PNG。 |
| `glimpshot_annotate` | 图片标注 | 传 `imageId` 和 1 至 32 项 `marks`，返回标注后的副本和新编号。 |
| `glimpshot_gif` | 录制 GIF | 可选区域和 `seconds`，1 至 10 秒，默认 10 秒，无声。返回 `recordingId`。 |
| `glimpshot_record_start` | 录制 MP4 | 可选区域和 `seconds`，1 至 3600 秒，默认 60 秒，受授权截止时间限制。`pointer` 默认开启，`systemAudio` 和 `microphone` 默认关闭。 |
| `glimpshot_record_status` | 录制 GIF 或 MP4 | 传 `recordingId` 查询最近 4 项之一。省略时查当前或最近一次录制。 |
| `glimpshot_record_stop` | 录制 GIF 或 MP4 | 传当前 `recordingId` 停止录制。待封装完成后再查询文件。 |
| `glimpshot_pointer_targets` | 虚拟鼠标 | 列出可操作控件及短期引用 `ref`。GIF 只提供停止按钮。 |
| `glimpshot_pointer` | 虚拟鼠标 | 传 `ref` 和 `action`，支持 `move` 或 `click`。引用最长有效 30 秒，再次列出或点击后需重新获取。 |
| `glimpshot_receipt` | 当前会话 | 传 `operationId` 查询操作回执，不重做操作。 |

### 截图、标注和贴图

先调用 `glimpshot_capture`，再把它返回的 `imageId` 填入下例。调用 `glimpshot_annotate` 后，把新编号交给 `glimpshot_pin`。示例假设图片至少有 320 × 180 像素。

```json
{
  "imageId": "0123456789abcdef0123456789abcdef",
  "marks": [
    { "type": "rectangle", "x": 60, "y": 38, "x2": 260, "y2": 112, "color": "#E5484D" },
    { "type": "step", "x": 40, "y": 38, "step": 1 },
    { "type": "text", "x": 60, "y": 125, "text": "请核对这里" }
  ]
}
```

还支持 `arrow`、`pen`、`highlight`、`mosaic` 和 `redact`。线条或区域需指定起点和终点。文字最多 256 个字符，步骤编号为 1 至 999。马赛克不接受颜色参数。

### 开始、查询和停止录制

用 `glimpshot_record_start` 启动一段 30 秒的无声录制，参数如下。

```json
{ "seconds": 30, "pointer": true, "operationId": "record-demo-0001" }
```

用返回的 `recordingId` 调用 `glimpshot_record_status`。状态包括 `idle`、`starting`、`recording`、`paused`、`finishing`、`ready` 和 `failed`。可随时用当前编号调用 `glimpshot_record_stop`。同一时间只允许一项录制。手动录屏的时间上限与这里的工具参数无关。

### 超时和重试

多数工具可以传入唯一的 `operationId`，由 16 至 64 个英文字母、数字、下划线或连字符组成。省略时由辅助程序生成。遇到重复或结果不确定的提示时，先用 `glimpshot_receipt` 核对回执。回执最多保留 10 分钟、256 条，随授权一起失效。录制开始的回执只表示启动请求的处理情况，视频是否可用要看 `glimpshot_record_status`。

## 常见问题

- **工具能列出，状态却是未连接。** 检查掠影是否正在运行、是否已开启本次访问、客户端路径是否指向同一目录下同一版本的辅助程序。
- **能截图却无法标注或录制。** 查看 `glimpshot_status` 返回的工具列表。要扩大权限，先结束当前访问，再重新勾选并授权。
- **找不到图片或录制。** 会话已结束、文件已被淘汰或编号属于旧会话时需要重新获取。切勿把本机临时路径直接当作外部服务可访问的地址。
- **识别或录制不可用。** 检查 Windows OCR 语言包和媒体功能组件。设备访问失败时先核对 Windows 隐私设置和默认输入、输出设备。
