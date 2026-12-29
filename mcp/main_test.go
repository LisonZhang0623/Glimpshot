package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/LisonZhang0623/HongXian/bridge"
)

func TestRegistry(t *testing.T) {
	reg, err := tools()
	if err != nil {
		t.Fatal(err)
	}
	if len(reg.Definitions()) != len(permissions) {
		t.Fatal("missing grant entry")
	}
	for name := range permissions {
		if !reg.Has(name) {
			t.Fatal(name)
		}
	}
	for _, tc := range []struct {
		name, args string
		ok         bool
	}{
		{"capture", "{}", true}, {"capture", `{"x":0}`, false},
		{"capture", `{"path":"a.png"}`, false},
		{"capture", `{"x":0,"y":0,"width":16,"height":10}`, true},
		{"capture", `{"x":-1,"y":0,"width":16,"height":10}`, false},
		{"record_start", `{"seconds":3601}`, false},
		{"record_start", `{"seconds":5,"microphone":true,"systemAudio":true}`, true},
		{"gif", `{"seconds":11}`, false}, {"gif", `{"seconds":10}`, true},
		{"gif", `{"seconds":1,"microphone":true}`, false},
		{"color", `{"x":65536,"y":0}`, false},
		{"history", `{"historyId":"../../outside"}`, false},
		{"pin", `{"imageId":"0123456789abcdef0123456789abcdef","operationId":"short"}`, false},
		{"ocr", `{"language":"zh-Hans-CN"}`, true},
		{"ocr", `{"imageId":"0123456789abcdef0123456789abcdef","x":0,"y":0,"width":1,"height":1}`, false},
		{"annotate", `{"imageId":"0123456789abcdef0123456789abcdef","marks":[{"type":"arrow","x":1,"y":2,"x2":10,"y2":2,"color":"#ff3300"}]}`, true},
		{"annotate", `{"imageId":"0123456789abcdef0123456789abcdef","marks":[{"type":"text","x":1,"y":2}]}`, false},
		{"annotate", `{"imageId":"0123456789abcdef0123456789abcdef","marks":[{"type":"mosaic","x":1,"y":2,"x2":3,"y2":2}]}`, false},
		{"pointer", `{"ref":"0123456789abcdef0123456789abcdef","action":"click"}`, true},
		{"pointer", `{"ref":"0123456789abcdef0123456789abcdef","action":"execute"}`, false},
	} {
		if err := reg.Validate("glimpshot_"+tc.name, []byte(tc.args)); (err == nil) != tc.ok {
			t.Errorf("%s %s: %v", tc.name, tc.args, err)
		}
	}
}

func TestStdioOffline(t *testing.T) {
	reg, _ := tools()
	var out bytes.Buffer
	l := location{t.TempDir(), "test"}
	input := strings.NewReader(`{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"test"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"glimpshot_status"}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"glimpshot_capture"}}
`)
	if err := serveMCP(l, reg, input, &out); err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(out.String()), "\n")
	if len(lines) != 4 || !strings.Contains(lines[1], "glimpshot_receipt") || !strings.Contains(lines[2], `\"connected\":false`) || !strings.Contains(lines[3], `"isError":true`) {
		t.Fatalf("bad discovery or offline response (%d lines)", len(lines))
	}
}

type fakeHost struct {
	input        *io.PipeWriter
	output       *json.Decoder
	reader       *io.PipeReader
	done         chan error
	session, dir string
}

func startHost(t *testing.T, l location, perms int, lifetime time.Duration) *fakeHost {
	t.Helper()
	in, send := io.Pipe()
	receive, out := io.Pipe()
	h := &fakeHost{input: send, output: json.NewDecoder(bufio.NewReader(receive)), reader: receive, done: make(chan error, 1)}
	reg, err := tools()
	if err != nil {
		t.Fatal(err)
	}
	go func() {
		err := serveDesktop(l, reg, in, out)
		out.CloseWithError(err)
		in.Close()
		h.done <- err
	}()
	fmt.Fprintf(send, "{\"protocol\":1,\"permissions\":%d,\"expires\":%d}\n", perms, time.Now().Add(lifetime).UnixMilli())
	var ready struct {
		Ready              bool
		Directory, Session string
	}
	if err := h.output.Decode(&ready); err != nil || !ready.Ready {
		t.Fatalf("host setup failed: %v", err)
	}
	h.session, h.dir = ready.Session, ready.Directory
	return h
}

func (h *fakeHost) close(t *testing.T) {
	t.Helper()
	h.input.Close()
	select {
	case err := <-h.done:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("cleanup timeout")
	}
	h.reader.Close()
}

func TestBridgeConsentAndCleanup(t *testing.T) {
	l := location{filepath.Join(t.TempDir(), "Private"), "fixture"}
	h := startHost(t, l, allowPin|allowVideo, time.Minute)
	g, err := l.resolve()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(h.dir); err != nil {
		t.Fatal(err)
	}
	if _, _, closeLock, err := l.prepare(); err == nil {
		closeLock()
		t.Fatal("replaced live instance")
	}
	if _, err := (location{l.root, "other copy"}).resolve(); err == nil {
		t.Fatal("wrong installation")
	}
	data, err := os.ReadFile(l.endpointPath())
	if err != nil || bytes.Contains(data, []byte(g.Endpoint.Token)) {
		t.Fatal("endpoint not protected")
	}
	if _, err := invoke(l, "test", "glimpshot_capture", []byte("{}")); !errors.Is(err, denied) {
		t.Fatal("missing permission check")
	}
	for _, input := range []string{`{"microphone":true}`, `{"systemAudio":true}`} {
		if _, err := invoke(l, "test", "glimpshot_record_start", []byte(input)); !errors.Is(err, denied) {
			t.Fatal("missing audio grant")
		}
		if _, err := bridge.Call(g.Endpoint, "test", "glimpshot_record_start", []byte(input), time.Second); err == nil {
			t.Fatal("host accepted ungranted audio")
		}
	}
	const op = "native-operation-001"
	args := []byte(`{"imageId":"0123456789abcdef0123456789abcdef","operationId":"native-operation-001"}`)
	done := make(chan error, 1)
	go func() {
		r, e := invoke(l, "test", "glimpshot_pin", args)
		if e == nil && (!strings.Contains(r, op) || !strings.Contains(r, "pinned")) {
			e = errors.New("result missing operation number")
		}
		done <- e
	}()
	var req bridge.Request
	if err = h.output.Decode(&req); err != nil || req.Tool != "glimpshot_pin" || req.Session != h.session {
		t.Fatal("request missing")
	}
	fmt.Fprintln(h.input, `{"id":"wrong","result":{"pinned":false}}`)
	fmt.Fprintf(h.input, "{\"id\":%q,\"result\":{\"pinned\":true}}\n", req.ID)
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	if _, err = invoke(l, "test", "glimpshot_pin", args); !errors.Is(err, bridge.ErrDuplicate) {
		t.Fatal("duplicate was delivered")
	}
	r, err := receipt(l, []byte(`{"operationId":"native-operation-001"}`))
	if err != nil || !strings.Contains(r, "succeeded") {
		t.Fatal("receipt missing")
	}
	fixture := filepath.Join(h.dir, "0123456789abcdef0123456789abcdef.png")
	if err = os.WriteFile(fixture, []byte("fixture"), 0600); err != nil {
		t.Fatal(err)
	}
	h.close(t)
	if _, err := l.resolve(); err == nil {
		t.Fatal("live endpoint after revoke")
	}
	if _, err = os.Stat(h.dir); !os.IsNotExist(err) {
		t.Fatal("artifact retained")
	}
	if _, err = bridge.Lookup(g.Endpoint, op, time.Second); err == nil {
		t.Fatal("receipt after revoke")
	}
	h2 := startHost(t, l, allowCapture, time.Minute)
	if h2.session == h.session {
		t.Fatal("reused instance")
	}
	if _, err = receipt(l, []byte(`{"operationId":"native-operation-001"}`)); !errors.Is(err, bridge.ErrUnknown) {
		t.Fatal("receipt from old grant")
	}
	h2.close(t)
}

func TestTimeoutAndRevokeInFlight(t *testing.T) {
	l := location{filepath.Join(t.TempDir(), "Private"), "fixture"}
	h := startHost(t, l, allowCapture, time.Minute)
	g, err := l.resolve()
	if err != nil {
		t.Fatal(err)
	}
	done := make(chan error, 1)
	call := func(d time.Duration) {
		_, e := bridge.Call(g.Endpoint, "test", "glimpshot_capture", []byte("{}"), d)
		done <- e
	}
	go call(200 * time.Millisecond)
	var req bridge.Request
	if err := h.output.Decode(&req); err != nil {
		t.Fatal(err)
	}
	if err := <-done; err == nil {
		t.Fatal("missed timeout")
	}
	fmt.Fprintf(h.input, "{\"id\":%q,\"result\":{}}\n", req.ID)
	go call(3 * time.Second)
	if err := h.output.Decode(&req); err != nil {
		t.Fatal(err)
	}
	h.close(t)
	if err := <-done; err == nil {
		t.Fatal("reply survived revoke")
	}
	h = startHost(t, l, allowCapture, 700*time.Millisecond)
	time.Sleep(time.Second)
	if _, err := l.resolve(); err == nil {
		t.Fatal("expired grant active")
	}
	h.close(t)
}
