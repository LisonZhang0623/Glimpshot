package main

import (
	"encoding/json"
	"errors"
	"regexp"
	"strings"
	"unicode/utf8"

	"github.com/LisonZhang0623/HongXian/registry"
)

// The bit assignments are also checked by the native dispatcher in hongxian_tools.h.
const (
	allowCapture = 1 << iota
	allowWindow
	allowOCR
	allowColor
	allowPin
	allowHistory
	allowAnnotate
	allowGIF
	allowVideo
	allowSystem
	allowMic
	allowPointer
	allGrants = (allowPointer << 1) - 1
)

var permissions = map[string]int{
	"glimpshot_status": 0, "glimpshot_capture": allowCapture, "glimpshot_window": allowWindow,
	"glimpshot_ocr": allowOCR, "glimpshot_color": allowColor, "glimpshot_pin": allowPin,
	"glimpshot_history": allowHistory, "glimpshot_annotate": allowAnnotate,
	"glimpshot_gif": allowGIF, "glimpshot_record_start": allowVideo,
	"glimpshot_record_status": allowGIF | allowVideo, "glimpshot_record_stop": allowGIF | allowVideo,
	"glimpshot_pointer_targets": allowPointer, "glimpshot_pointer": allowPointer,
}

type fields = map[string]registry.Field

func str(desc string) registry.Field {
	return registry.Field{Type: "string", Description: desc, MinLength: 1}
}
func number(desc string, min int) registry.Field {
	return registry.Field{Type: "integer", Description: desc, Minimum: &min}
}
func flag(desc string) registry.Field { return registry.Field{Type: "boolean", Description: desc} }
func area() fields {
	return fields{"x": number("相对授权区域左上角的横坐标，物理像素。", 0),
		"y":      number("相对授权区域左上角的纵坐标，物理像素。", 0),
		"width":  number("宽度，物理像素。四个坐标参数一同传入或全部省略。", 1),
		"height": number("高度，物理像素。", 1)}
}
func tool(name, desc string, props fields, read bool, required ...string) registry.Tool {
	return registry.Tool{Name: "glimpshot_" + name, Description: desc,
		InputSchema: registry.Schema{Type: "object", Properties: props, Required: required},
		Annotations: map[string]any{"readOnlyHint": read, "destructiveHint": false, "openWorldHint": false}}
}

func tools() (*registry.Registry, error) {
	ocr := area()
	ocr["imageId"] = str("改为识别本次会话中交付的图片。不能与区域参数同时使用。")
	ocr["language"] = str("可选，Windows 已安装的语言标签，例如 zh-Hans-CN。")
	gif, video := area(), area()
	gif["seconds"] = number("1 到 10 秒，默认 10 秒。", 1)
	video["seconds"] = number("最长录制秒数，1 到 3600，默认 60。不会超出本次授权。", 1)
	video["systemAudio"] = flag("仅在用户单独授权后可设为 true。默认关闭。")
	video["microphone"] = flag("仅在用户单独授权后可设为 true。默认关闭。")
	video["pointer"] = flag("录制系统指针，默认开启。")
	mark := registry.Schema{Type: "object", Required: []string{"type", "x", "y"}, Properties: fields{
		"type": str("rectangle、arrow、pen、highlight、text、step、mosaic 或 redact。"),
		"x":    number("图片中的起点横坐标。", 0), "y": number("图片中的起点纵坐标。", 0),
		"x2": number("终点横坐标，文字、编号无需填写。", 0), "y2": number("终点纵坐标。", 0),
		"text": str("text 专用，最多 256 字符。"), "step": number("step 专用，1 到 999。", 1),
		"color": str("可选 #RRGGBB。马赛克不支持颜色。"),
	}}
	image := str("本次授权返回的 imageId，不接受外部文件路径。")
	recording := str("开始录制返回的 recordingId。")
	list := []registry.Tool{
		tool("status", "检查掠影版本、本次授权、区域尺寸、有效期和录制状态。未授权时提供接入提示。", fields{}, true),
		tool("capture", "获取授权范围内的实时桌面 PNG，返回 imageId 和临时文件路径。省略区域取整个授权范围。", area(), true),
		tool("window", "按授权范围内一点选取可见窗口，返回其外框与授权区域交集的桌面 PNG。", fields{
			"x": number("授权范围内相对横坐标。", 0), "y": number("授权范围内相对纵坐标。", 0)}, true, "x", "y"),
		tool("ocr", "识别授权范围内的屏幕文字或本次授权的图片，返回本机 OCR 文字。", ocr, true),
		tool("color", "读取授权范围内一个屏幕像素的 #RRGGBB 色号。", fields{
			"x": number("授权范围内相对横坐标。", 0), "y": number("授权范围内相对纵坐标。", 0)}, true, "x", "y"),
		tool("pin", "将本次会话的一张图片贴到桌面，保留用户剪贴板。", fields{"imageId": image}, false, "imageId"),
		tool("history", "不传 historyId 时列出最近截图的尺寸和编号。传编号取回对应 PNG。此独立权限涵盖选区外历史。", fields{"historyId": str("刚列出的 historyId。")}, true),
		tool("annotate", "在本次会话图片的副本上添加标注，生成新的 PNG 和 imageId。", fields{"imageId": image,
			"marks": {Type: "array", Description: "按照顺序绘制 1 到 32 项标注。", Items: &mark, MinItems: 1, MaxItems: 32}}, false, "imageId", "marks"),
		tool("gif", "开始录制授权区域的无声 GIF，最长 10 秒。返回 recordingId，再用 record_status 查询。", gif, false),
		tool("record_start", "开始录制授权范围的 MP4。两种声音均需独立授权。返回 recordingId。", video, false),
		tool("record_status", "查询指定录制任务，完成后取回临时文件路径。不传编号时查询当前或最近一次。", fields{"recordingId": recording}, true),
		tool("record_stop", "停止指定的 AI 录制并开始保存，稍后用 record_status 查询结果。", fields{"recordingId": recording}, false, "recordingId"),
	}
	list = append(list, registry.PointerTools("glimpshot")...)
	for i := range list {
		if list[i].Name != "glimpshot_pointer_targets" {
			list[i].InputSchema.Properties["operationId"] = str("可选。本次授权内唯一的 16–64 位字母、数字、连字符或下划线，用于防重复和查询回执。")
		}
	}
	return registry.New(list, validate)
}

var (
	operationPattern = regexp.MustCompile("^[A-Za-z0-9_-]{16,64}$")
	objectPattern    = regexp.MustCompile("^[a-f0-9]{32}$")
	colorPattern     = regexp.MustCompile("^#[a-fA-F0-9]{6}$")
	languagePattern  = regexp.MustCompile("^[A-Za-z0-9-]{2,48}$")
)

func validate(name string, raw json.RawMessage) error {
	if len(raw) > 64<<10 {
		return errors.New("工具参数过长。")
	}
	if name == "glimpshot_pointer" {
		if err := registry.ValidatePointer(raw); err != nil {
			return err
		}
	}
	var args map[string]any
	if json.Unmarshal(raw, &args) != nil {
		return errors.New("参数格式错误。")
	}
	for key, v := range args {
		switch key {
		case "operationId":
			if !operationPattern.MatchString(v.(string)) {
				return errors.New("无效的操作编号。")
			}
		case "imageId", "historyId", "recordingId":
			if !objectPattern.MatchString(v.(string)) {
				return errors.New("无效的会话对象编号。")
			}
		case "language":
			if !languagePattern.MatchString(v.(string)) {
				return errors.New("无效的语言标签。")
			}
		case "x", "y", "width", "height":
			if v.(float64) > 65535 {
				return errors.New("像素坐标过大。")
			}
		case "seconds":
			if v.(float64) > 3600 || name == "glimpshot_gif" && v.(float64) > 10 {
				return errors.New("录制时长超出范围。")
			}
		case "marks":
			for _, item := range v.([]any) {
				if err := validateMark(item.(map[string]any)); err != nil {
					return err
				}
			}
		}
	}
	if name != "glimpshot_window" && name != "glimpshot_color" {
		supplied := 0
		for _, key := range []string{"x", "y", "width", "height"} {
			if args[key] != nil {
				supplied++
			}
		}
		if supplied > 0 && (supplied != 4 || args["imageId"] != nil) {
			return errors.New("请同时填写 x、y、width、height，或全部省略。图片编号不能与选区混用。")
		}
	}
	return nil
}

func validateMark(m map[string]any) error {
	invalid := errors.New("请检查标注类型、坐标、文字、编号和颜色。")
	for _, key := range []string{"x", "y", "x2", "y2"} {
		if v, ok := m[key].(float64); ok && v > 65535 {
			return invalid
		}
	}
	if color, ok := m["color"].(string); ok && (!colorPattern.MatchString(color) || m["type"] == "mosaic") {
		return invalid
	}
	switch m["type"] {
	case "text":
		text, _ := m["text"].(string)
		if strings.TrimSpace(text) == "" || utf8.RuneCountInString(text) > 256 || m["step"] != nil || m["x2"] != nil || m["y2"] != nil {
			return invalid
		}
	case "step":
		num, _ := m["step"].(float64)
		if num < 1 || num > 999 || m["text"] != nil || m["x2"] != nil || m["y2"] != nil {
			return invalid
		}
	case "arrow", "rectangle", "pen", "highlight", "mosaic", "redact":
		if m["text"] != nil || m["step"] != nil || m["x2"] == nil || m["y2"] == nil {
			return invalid
		}
		if m["x"] == m["x2"] && m["y"] == m["y2"] {
			return invalid
		}
		if (m["type"] == "rectangle" || m["type"] == "mosaic" || m["type"] == "redact") && (m["x"] == m["x2"] || m["y"] == m["y2"]) {
			return invalid
		}
	default:
		return invalid
	}
	return nil
}
