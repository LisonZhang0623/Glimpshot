package main

import (
	"crypto/rand"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"
	"unsafe"

	"github.com/LisonZhang0623/HongXian/bridge"
	"golang.org/x/sys/windows"
)

// One slot per interactive Windows logon. The endpoint is protected by both a
// current-user DACL and DPAPI, and never travels on the native host's pipes.
type location struct {
	root, executable string
}
type grant struct {
	Endpoint             bridge.Endpoint
	Expires              int64
	Permissions          int
	Instance, Executable string
}

func findLocation() (location, error) {
	dir, err := os.UserCacheDir()
	if err != nil || !filepath.IsAbs(dir) {
		return location{}, bridge.ErrUnavailable
	}
	exe, err := os.Executable()
	if err != nil {
		return location{}, err
	}
	var session uint32
	if err = windows.ProcessIdToSessionId(uint32(os.Getpid()), &session); err != nil {
		return location{}, err
	}
	return location{filepath.Join(dir, "Glimpshot", fmt.Sprintf("HongXian-%d", session)), filepath.Clean(exe)}, nil
}

func plainDirectory(path string) bool {
	ptr, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return false
	}
	attrs, err := windows.GetFileAttributes(ptr)
	return err == nil && attrs&windows.FILE_ATTRIBUTE_REPARSE_POINT == 0 && attrs&windows.FILE_ATTRIBUTE_DIRECTORY != 0
}

func privateDirectory(path string, allowExisting bool) error {
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		return err
	}
	acl, err := windows.SecurityDescriptorFromString("D:P(A;OICI;FA;;;" + user.User.Sid.String() + ")(A;OICI;FA;;;SY)")
	if err != nil {
		return err
	}
	ptr, err := windows.UTF16PtrFromString(path)
	if err != nil {
		return err
	}
	sa := windows.SecurityAttributes{Length: uint32(unsafe.Sizeof(windows.SecurityAttributes{})), SecurityDescriptor: acl}
	if err = windows.CreateDirectory(ptr, &sa); err == nil {
		return nil
	}
	if !allowExisting || !errors.Is(err, windows.ERROR_ALREADY_EXISTS) {
		return err
	}
	if !plainDirectory(path) {
		return os.ErrPermission
	}
	dacl, _, err := acl.DACL()
	if err != nil {
		return err
	}
	return windows.SetNamedSecurityInfo(path, windows.SE_FILE_OBJECT, windows.DACL_SECURITY_INFORMATION|windows.PROTECTED_DACL_SECURITY_INFORMATION, nil, nil, dacl, nil)
}

func protect(data []byte, encrypt bool) ([]byte, error) {
	if len(data) == 0 || len(data) > 64<<10 {
		return nil, os.ErrInvalid
	}
	in := windows.DataBlob{Size: uint32(len(data)), Data: &data[0]}
	var out windows.DataBlob
	var err error
	if encrypt {
		err = windows.CryptProtectData(&in, nil, nil, 0, nil, windows.CRYPTPROTECT_UI_FORBIDDEN, &out)
	} else {
		err = windows.CryptUnprotectData(&in, nil, nil, 0, nil, windows.CRYPTPROTECT_UI_FORBIDDEN, &out)
	}
	if err != nil {
		return nil, err
	}
	defer windows.LocalFree(windows.Handle(unsafe.Pointer(out.Data)))
	buf := unsafe.Slice(out.Data, out.Size)
	result := append([]byte(nil), buf...)
	clear(buf)
	return result, nil
}

func (l location) endpointPath() string { return filepath.Join(l.root, "active.bin") }

func (l location) publish(g grant) error {
	bytes, err := json.Marshal(g)
	if err != nil {
		return err
	}
	data, err := protect(bytes, true)
	clear(bytes)
	if err != nil {
		return err
	}
	file, err := os.CreateTemp(l.root, "endpoint-*.tmp")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	_, err = file.Write(data)
	closeErr := file.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	return os.Rename(file.Name(), l.endpointPath())
}

func (l location) load() (grant, error) {
	if !plainDirectory(filepath.Dir(l.root)) || !plainDirectory(l.root) {
		return grant{}, bridge.ErrUnavailable
	}
	file, err := os.Open(l.endpointPath())
	if err != nil {
		return grant{}, bridge.ErrUnavailable
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || info.Size() < 1 || info.Size() > 64<<10 {
		return grant{}, bridge.ErrUnavailable
	}
	data := make([]byte, info.Size())
	if _, err = file.ReadAt(data, 0); err != nil {
		return grant{}, bridge.ErrUnavailable
	}
	bytes, err := protect(data, false)
	if err != nil {
		return grant{}, bridge.ErrUnavailable
	}
	defer clear(bytes)
	var g grant
	if json.Unmarshal(bytes, &g) != nil || !strings.EqualFold(l.executable, g.Executable) || g.Instance == "" ||
		g.Endpoint.Token == "" || g.Endpoint.Port <= 0 || g.Endpoint.Port > 65535 {
		return grant{}, bridge.ErrUnavailable
	}
	return g, nil
}

func (l location) resolve() (grant, error) {
	g, err := l.load()
	if err != nil || time.Now().UnixMilli() >= g.Expires {
		return grant{}, bridge.ErrUnavailable
	}
	return g, nil
}

func (l location) unpublish(endpoint bridge.Endpoint) error {
	if current, err := l.load(); err == nil && current.Endpoint == endpoint {
		return os.Remove(l.endpointPath())
	}
	return nil
}

var sessionPattern = regexp.MustCompile("^session-[a-z2-7A-Z0-9]{20,64}$")
var artifactPattern = regexp.MustCompile("^(?:[0-9a-f]{32}\\.(?:png|mp4|gif)|Glimpshot-\\{[0-9a-fA-F-]{36}\\}\\.mp4|\\.glimpshot-\\{[0-9a-fA-F-]{36}\\}\\.tmp)$")

// Only remove known generated files inside a session we created. Never recurse
// through user-supplied paths or junctions, even during crash recovery.
func (l location) clean(instance string) {
	name := "session-" + instance
	if !sessionPattern.MatchString(name) {
		return
	}
	base, err := os.OpenRoot(l.root)
	if err != nil {
		return
	}
	defer base.Close()
	stat, err := base.Lstat(name)
	if err != nil || !stat.IsDir() || stat.Mode()&os.ModeSymlink != 0 {
		return
	}
	dir, err := base.OpenRoot(name)
	if err != nil {
		return
	}
	files, _ := fs.ReadDir(dir.FS(), ".")
	for _, file := range files {
		if file.Type().IsRegular() && artifactPattern.MatchString(file.Name()) {
			_ = dir.Remove(file.Name())
		}
	}
	dir.Close()
	_ = base.Remove(name)
}

func (l location) prepare() (string, string, func(), error) {
	if err := os.MkdirAll(filepath.Dir(l.root), 0700); err != nil {
		return "", "", nil, err
	}
	if !plainDirectory(filepath.Dir(l.root)) {
		return "", "", nil, os.ErrPermission
	}
	if err := privateDirectory(l.root, true); err != nil {
		return "", "", nil, err
	}
	// File sharing mode 0 is the lifetime lock. Windows releases it on crash.
	name, err := windows.UTF16PtrFromString(filepath.Join(l.root, "host.lock"))
	if err != nil {
		return "", "", nil, err
	}
	handle, err := windows.CreateFile(name, windows.GENERIC_READ|windows.GENERIC_WRITE, 0, nil, windows.OPEN_ALWAYS, windows.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return "", "", nil, err
	}
	closeLock := func() { windows.CloseHandle(handle) }
	files, _ := os.ReadDir(l.root)
	for _, file := range files {
		if file.IsDir() && sessionPattern.MatchString(file.Name()) {
			l.clean(strings.TrimPrefix(file.Name(), "session-"))
		}
	}
	id := rand.Text()
	dir := filepath.Join(l.root, "session-"+id)
	if err := privateDirectory(dir, false); err != nil {
		closeLock()
		return "", "", nil, err
	}
	return id, dir, func() { l.clean(id); closeLock() }, nil
}
