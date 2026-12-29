package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"sync"
	"time"

	"github.com/LisonZhang0623/HongXian/bridge"
	"github.com/LisonZhang0623/HongXian/registry"
	"github.com/LisonZhang0623/HongXian/stdio"
)

const version = "1.3.0"
const protocol = 1
const help = "请运行同一目录的掠影，打开托盘的「红线 · AI 协作」，选择范围和权限并开启本次访问。"

var denied = errors.New("该动作未获本次授权，请在掠影中核对权限。")

func allowed(mask int, name string) bool {
	required, ok := permissions[name]
	return ok && (required == 0 || mask&required != 0)
}

func timeout(name string) time.Duration {
	if name == "glimpshot_ocr" {
		return 25 * time.Second
	}
	return 10 * time.Second
}

func asText(value any) (string, error) { b, err := json.Marshal(value); return string(b), err }

func invoke(l location, client, name string, args json.RawMessage) (string, error) {
	g, err := l.resolve()
	if err != nil {
		if name == "glimpshot_status" {
			return asText(map[string]any{"connected": false, "message": help})
		}
		return "", errors.New(help)
	}
	if !allowed(g.Permissions, name) {
		return "", denied
	}
	var opts struct {
		OperationID             string
		Microphone, SystemAudio bool
	}
	if json.Unmarshal(args, &opts) != nil {
		return "", errors.New("参数无效。")
	}
	if opts.Microphone && g.Permissions&allowMic == 0 || opts.SystemAudio && g.Permissions&allowSystem == 0 {
		return "", denied
	}
	id := opts.OperationID
	if id == "" {
		id = bridge.NewOperationID()
	}
	result, err := bridge.CallWithID(g.Endpoint, client, name, args, timeout(name), id)
	if errors.Is(err, bridge.ErrUnavailable) {
		return "", errors.New(help)
	}
	if errors.Is(err, bridge.ErrDuplicate) || errors.Is(err, bridge.ErrUncertain) {
		return "", fmt.Errorf("%w 操作编号 %s，可用 glimpshot_receipt 核对。", err, id)
	}
	if err != nil {
		return "", err
	}
	var reply map[string]json.RawMessage
	if json.Unmarshal([]byte(result), &reply) != nil || reply == nil {
		return "", errors.New("掠影返回了无效结果。")
	}
	reply["operationId"], _ = json.Marshal(id)
	return asText(reply)
}

func receipt(l location, raw json.RawMessage) (string, error) {
	var args map[string]string
	if json.Unmarshal(raw, &args) != nil || len(args) != 1 || !operationPattern.MatchString(args["operationId"]) {
		return "", bridge.ErrInvalidID
	}
	g, err := l.resolve()
	if err != nil {
		return "", bridge.ErrUnavailable
	}
	state, err := bridge.Lookup(g.Endpoint, args["operationId"], 2*time.Second)
	if err != nil {
		return "", err
	}
	return asText(state)
}

func serveMCP(l location, registry *registry.Registry, in io.Reader, out io.Writer) error {
	lookup := stdio.LocalTool{
		Name: "glimpshot_receipt", Description: "按 operationId 核对本次授权的操作回执。不会重新执行。录制结果另查 record_status。",
		InputSchema: json.RawMessage(`{"type":"object","properties":{"operationId":{"type":"string","minLength":16,"maxLength":64}},"required":["operationId"],"additionalProperties":false}`),
		Annotations: map[string]bool{"readOnlyHint": true, "openWorldHint": false},
		Call:        func(raw json.RawMessage) (string, error) { return receipt(l, raw) },
	}
	server := stdio.Server{Name: "glimpshot", Version: version, Tools: registry, Local: []stdio.LocalTool{lookup},
		Instructions: "先调用 glimpshot_status。坐标均为授权区域或图片内的物理像素，从左上角 (0,0) 开始。媒体文件只在本机授权期间临时保留。只在用户要求时录屏或采集声音。结果不明时查回执，不要重复调用。",
		Call:         func(client, name string, args json.RawMessage) (string, error) { return invoke(l, client, name, args) }}
	return server.Serve(in, out)
}

// The Go listener and the desktop use different lifetimes. The native host
// owns consent. EOF on its inherited stdin or expiry shuts the listener down.
func serveDesktop(l location, tools *registry.Registry, in io.Reader, out io.Writer) error {
	scanner := bufio.NewScanner(in)
	scanner.Buffer(make([]byte, 4096), 2<<20)
	var hello struct {
		Protocol, Permissions int
		Expires               int64
	}
	if !scanner.Scan() || json.Unmarshal(scanner.Bytes(), &hello) != nil || hello.Protocol != protocol ||
		hello.Permissions <= 0 || hello.Permissions&^allGrants != 0 {
		return errors.New("invalid host handshake")
	}
	remaining := time.Until(time.UnixMilli(hello.Expires))
	if remaining <= 0 || remaining > time.Hour+time.Second {
		return errors.New("invalid host expiry")
	}
	id, dir, release, err := l.prepare()
	if err != nil {
		return err
	}
	defer release()
	var desktop bridge.Desktop
	var write sync.Mutex
	encoder := json.NewEncoder(out)
	encoder.SetEscapeHTML(false)
	write.Lock()
	err = desktop.Start(id, bridge.Config{
		Tools: tools, Timeout: timeout,
		Allow: func(tool string) bool {
			return time.Now().UnixMilli() < hello.Expires && allowed(hello.Permissions, tool)
		},
		Publish: func(endpoint bridge.Endpoint) error {
			return l.publish(grant{endpoint, hello.Expires, hello.Permissions, id, l.executable})
		},
		Unpublish: l.unpublish,
		Emit: func(r bridge.Request) {
			// Canonicalize before crossing the JSON implementation boundary.
			var fields map[string]any
			if json.Unmarshal(r.Args, &fields) != nil {
				desktop.Reply(id, r.ID, "", "无效参数。")
				return
			}
			if fields["microphone"] == true && hello.Permissions&allowMic == 0 || fields["systemAudio"] == true && hello.Permissions&allowSystem == 0 {
				desktop.Reply(id, r.ID, "", denied.Error())
				return
			}
			r.Args, _ = json.Marshal(fields)
			write.Lock()
			defer write.Unlock()
			if desktop.Active(id, r.ID) && time.Now().UnixMilli() < hello.Expires {
				if encoder.Encode(r) != nil {
					desktop.Reply(id, r.ID, "", "桌面连接中断。")
				}
			}
		},
	})
	if err != nil {
		write.Unlock()
		return err
	}
	defer desktop.Stop(id)
	err = encoder.Encode(map[string]any{"ready": true, "protocol": protocol, "version": version, "session": id, "directory": dir})
	write.Unlock()
	if err != nil {
		return err
	}
	finished := make(chan error, 1)
	go func() {
		for scanner.Scan() {
			var reply struct {
				ID, Error string
				Result    json.RawMessage
			}
			if json.Unmarshal(scanner.Bytes(), &reply) != nil || reply.ID == "" {
				finished <- errors.New("invalid response")
				return
			}
			if time.Now().UnixMilli() >= hello.Expires {
				finished <- nil
				return
			}
			if reply.Error == "" && (len(reply.Result) == 0 || reply.Result[0] != '{' || len(reply.Result) > stdio.Limit-256) {
				reply.Error = "桌面返回内容过大或无效。"
			}
			desktop.Reply(id, reply.ID, string(reply.Result), reply.Error)
		}
		finished <- scanner.Err()
	}()
	ticker := time.NewTicker(250 * time.Millisecond)
	defer ticker.Stop()
	deadline := time.Now().Add(remaining)
	for {
		select {
		case err := <-finished:
			return err
		case now := <-ticker.C:
			if now.UnixMilli() >= hello.Expires || !now.Before(deadline) {
				return nil
			}
		}
	}
}

func run() error {
	l, err := findLocation()
	if err != nil {
		return err
	}
	reg, err := tools()
	if err != nil {
		return err
	}
	if len(os.Args) == 2 && os.Args[1] == "--desktop" {
		return serveDesktop(l, reg, os.Stdin, os.Stdout)
	}
	if len(os.Args) != 1 {
		return errors.New("unsupported invocation")
	}
	return serveMCP(l, reg, os.Stdin, os.Stdout)
}

func main() {
	if err := run(); err != nil {
		// Never emit request data, local paths or authorization material.
		fmt.Fprintln(os.Stderr, "掠影 MCP 未能建立连接，请检查版本、实例和本机权限。")
		os.Exit(1)
	}
}
