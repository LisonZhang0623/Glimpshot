package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"image/gif"
	"image/png"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
)

type object = map[string]any

func TestNativeIntegration(t *testing.T) {
	hostPath := os.Getenv("GLIMPSHOT_TEST_HOST")
	if hostPath == "" {
		t.Skip("run CTest to exercise the Win32 host")
	}
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "fixture-only"), nil, 0600); err != nil {
		t.Fatal(err)
	}
	t.Setenv("LOCALAPPDATA", root)
	t.Setenv("GLIMPSHOT_FIXTURE_ROOT", root)
	t.Setenv("GLIMPSHOT_SYNTHETIC_AUDIO", "")
	ctx, cancel := context.WithTimeout(t.Context(), 35*time.Second)
	defer cancel()
	start := func(path string) (*exec.Cmd, *bufio.Reader, func(string)) {
		cmd := exec.CommandContext(ctx, path)
		cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
		cmd.Stderr = os.Stderr
		input, err := cmd.StdinPipe()
		if err != nil {
			t.Fatal(err)
		}
		output, err := cmd.StdoutPipe()
		if err != nil {
			t.Fatal(err)
		}
		if err := cmd.Start(); err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() {
			input.Close()
			if cmd.ProcessState == nil {
				cmd.Wait()
			}
		})
		return cmd, bufio.NewReader(output), func(line string) {
			if _, err := fmt.Fprintln(input, line); err != nil {
				t.Fatal(err)
			}
		}
	}
	_, reader, write := start(filepath.Join(filepath.Dir(hostPath), "Glimpshot-MCP.exe"))
	write(`{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"Test Client"}}}`)
	if line, err := reader.ReadString('\n'); err != nil || !strings.Contains(line, "serverInfo") {
		t.Fatal("initialize", err)
	}
	write(`{"jsonrpc":"2.0","method":"notifications/initialized"}`)
	seq := 1
	call := func(name string, args object, allowFailure bool) object {
		t.Helper()
		seq++
		request, _ := json.Marshal(object{"jsonrpc": "2.0", "id": seq, "method": "tools/call", "params": object{"name": "glimpshot_" + name, "arguments": args}})
		write(string(request))
		line, err := reader.ReadBytes('\n')
		if err != nil {
			t.Fatal(name, err)
		}
		var reply struct {
			ID     int
			Result struct {
				Content []struct{ Text string }
				IsError bool
			}
		}
		if json.Unmarshal(line, &reply) != nil || reply.ID != seq || len(reply.Result.Content) != 1 {
			t.Fatalf("bad response from %s", name)
		}
		body := reply.Result.Content[0].Text
		if reply.Result.IsError != allowFailure {
			t.Fatalf("%s: unexpected result: %s", name, body)
		}
		if allowFailure {
			return nil
		}
		var value object
		if json.Unmarshal([]byte(body), &value) != nil {
			t.Fatal("non-JSON reply", name)
		}
		return value
	}
	ok := func(name string, args object) object { t.Helper(); return call(name, args, false) }
	if ok("status", object{})["connected"] != false {
		t.Fatal("offline status")
	}
	call("capture", object{}, true)
	connect := func() func() {
		host, output, send := start(hostPath)
		if line, err := output.ReadString('\n'); err != nil || strings.TrimSpace(line) != "ready" {
			t.Fatal("native host", err)
		}
		return func() {
			send("stop")
			if err := host.Wait(); err != nil {
				t.Fatal(err)
			}
		}
	}
	revoke := connect()
	state := ok("status", object{})
	if state["connected"] != true || state["width"] != 320.0 || state["height"] != 200.0 || state["microphone"] != false || state["systemAudio"] != false {
		t.Fatal("wrong grant", state)
	}
	call("record_start", object{"microphone": true}, true)
	call("record_start", object{"systemAudio": true}, true)
	call("capture", object{"x": 319, "y": 0, "width": 2, "height": 1}, true)
	call("color", object{"x": 320, "y": 0}, true)
	if v := ok("color", object{"x": 0, "y": 0}); v["color"] != "#2764B9" {
		t.Fatal("color", v)
	}
	win := ok("window", object{"x": 5, "y": 2})
	if win["width"] != 270.0 || win["height"] != 150.0 {
		t.Fatal("window escaped authorization", win)
	}
	shot := ok("capture", object{})
	inspect := func(reply object, wantBlack bool) {
		path := reply["path"].(string)
		if !strings.HasPrefix(path, root+string(os.PathSeparator)) {
			t.Fatal("path outside fixture")
		}
		f, err := os.Open(path)
		if err != nil {
			t.Fatal(err)
		}
		defer f.Close()
		pic, err := png.Decode(f)
		if err != nil {
			t.Fatal(err)
		}
		r, g, b, a := pic.At(10, 10).RGBA()
		if (r == 0 && g == 0 && b == 0) != wantBlack || a != 65535 {
			t.Fatal("annotation pixel invalid")
		}
	}
	inspect(shot, false)
	marks := []object{{"type": "redact", "x": 1, "y": 1, "x2": 20, "y2": 20, "color": "#000000"}, {"type": "arrow", "x": 170, "y": 30, "x2": 280, "y2": 80}, {"type": "text", "x": 15, "y": 130, "text": "已验证 · 浮光掠影"}}
	marked := ok("annotate", object{"imageId": shot["imageId"], "marks": marks})
	inspect(marked, true)
	inspect(shot, false)
	pin := object{"imageId": marked["imageId"], "operationId": "pin-unique-identifier"}
	if ok("pin", pin)["pinned"] != true {
		t.Fatal("pin failed")
	}
	call("pin", pin, true)
	if ok("receipt", object{"operationId": pin["operationId"]})["state"] != "succeeded" {
		t.Fatal("no receipt")
	}
	history := ok("history", object{})["items"].([]any)
	if len(history) != 1 {
		t.Fatal("history")
	}
	inspect(ok("history", object{"historyId": history[0].(object)["historyId"]}), false)
	call("history", object{"historyId": "11111111111111111111111111111111"}, true)
	// OCR is conditional on the Windows languages installed on this machine.
	checkOCR := os.Getenv("GLIMPSHOT_TEST_OCR") != ""
	if checkOCR {
		text := ok("ocr", object{"imageId": shot["imageId"]})["text"].(string)
		if !strings.Contains(strings.ReplaceAll(text, " ", ""), "2026") {
			t.Fatal("OCR did not recognize fixture", text)
		}
		t.Log("OCR recognized the synthetic test image")
	}
	wait := func(id any, state string) object {
		until := time.Now().Add(8 * time.Second)
		for time.Now().Before(until) {
			r := ok("record_status", object{"recordingId": id})
			if r["state"] == state {
				return r
			}
			if r["state"] == "failed" {
				t.Fatal("recording failed", r)
			}
			time.Sleep(75 * time.Millisecond)
		}
		t.Fatalf("recording did not reach %s", state)
		return nil
	}
	gifID := ok("gif", object{"seconds": 1})["recordingId"]
	final := wait(gifID, "ready")
	file, err := os.Open(final["path"].(string))
	if err != nil {
		t.Fatal(err)
	}
	animation, err := gif.DecodeAll(file)
	file.Close()
	if err != nil || len(animation.Image) < 1 {
		t.Fatal("GIF unreadable", err)
	}
	id := ok("record_start", object{"seconds": 10, "pointer": false})["recordingId"]
	wait(id, "recording")
	if prior := ok("record_status", object{"recordingId": gifID}); prior["state"] != "ready" || prior["path"] != final["path"] {
		t.Fatal("completed GIF no longer available", prior)
	}
	call("record_stop", object{"recordingId": gifID}, true)
	call("gif", object{}, true)
	ref := func() any {
		list := ok("pointer_targets", object{})["targets"].([]any)
		if len(list) != 2 {
			t.Fatal("unexpected controls")
		}
		return list[0].(object)["ref"]
	}
	old, fresh := ref(), ref()
	point := func(r any, action string) object { return object{"ref": r, "action": action} }
	call("pointer", point(old, "click"), true)
	ok("pointer", point(fresh, "move"))
	ok("pointer", point(fresh, "click"))
	wait(id, "paused")
	call("pointer", point(fresh, "click"), true)
	ok("pointer", point(ref(), "click"))
	wait(id, "recording")
	time.Sleep(200 * time.Millisecond)
	ok("record_stop", object{"recordingId": id})
	result := wait(id, "ready")
	data, err := os.ReadFile(result["path"].(string))
	if err != nil || !bytes.Contains(data, []byte("ftyp")) || !bytes.Contains(data, []byte("moov")) || bytes.Contains(data, []byte("mp4a")) {
		t.Fatal("silent MP4 failed", err)
	}
	last := ok("record_start", object{"seconds": 30})["recordingId"]
	wait(last, "recording")
	revoke()
	if _, err := os.Stat(filepath.Dir(shot["path"].(string))); !os.IsNotExist(err) {
		t.Fatal("session artifacts not cleaned")
	}
	if ok("status", object{})["connected"] != false {
		t.Fatal("still connected")
	}
	t.Setenv("GLIMPSHOT_SYNTHETIC_AUDIO", "1")
	revoke = connect()
	call("pin", object{"imageId": shot["imageId"]}, true)
	call("record_status", object{"recordingId": last}, true)
	both := ok("record_start", object{"systemAudio": true, "microphone": true, "seconds": 1})["recordingId"]
	mixed := wait(both, "ready")
	data, err = os.ReadFile(mixed["path"].(string))
	if err != nil || mixed["systemAudio"] != true || mixed["microphone"] != true || !bytes.Contains(data, []byte("mp4a")) {
		t.Fatal("synthetic two-source MP4 failed", err)
	}
	revoke()
	t.Log("Verified native channel, bounds, clip, annotation, pin, receipts, GIF, video, controls and revocation")
}
