package rex

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

// What panes.lua prints for three terminals: Claude blocked on a
// permission, a shell (no status: Lua writes the empty list as {}), and a
// shell where a Claude reported once and has since exited.
const panesJSON = `{"panes":[
 {"session":"session:a","label":"api-work","window":"window:1","block":"block:1",
  "process":{"foreground":{"pid":101,"argv0":"claude","cwd":"/work/api"}},
  "status":{"records":[{"state":"blocked","kind":"permission","app":"claude-code","effective_app":"claude-code",
   "updated_at":"2026-01-02T03:04:05Z","owner":{"pid":101,"name":"2.1.0"}}]}},
 {"session":"session:a","label":"api-work","window":"window:1","block":"block:2",
  "process":{"foreground":{"pid":102,"argv0":"-zsh","cwd":"/work/api"}},
  "status":{"records":{}}},
 {"session":"session:b","label":"docs","window":"window:2","block":"block:3",
  "process":{"foreground":{"pid":104,"argv0":"-zsh","cwd":"/work/docs"}},
  "status":{"records":[{"state":"done","effective_app":"claude-code","updated_at":"2026-01-02T03:00:00Z","owner":{"pid":103}}]}}
]}`

func TestParsePanes(t *testing.T) {
	panes, err := parsePanes([]byte(panesJSON))
	if err != nil {
		t.Fatal(err)
	}
	if len(panes) != 1 {
		t.Fatalf("want only the Claude pane, got %+v", panes)
	}
	p := panes[0]
	if p.Session != "session:a" || p.Block != "block:1" ||
		p.PID != 101 || p.Cwd != "/work/api" || p.State != "blocked" ||
		p.Updated != "2026-01-02T03:04:05Z" {
		t.Fatalf("pane: %+v", p)
	}
}

func TestParsePanesClaudeWithoutReport(t *testing.T) {
	// A Claude in front that hasn't reported a status yet: on the deck, idle.
	panes, err := parsePanes([]byte(`{"panes":[{"session":"session:a","block":"block:1",
	 "process":{"foreground":{"pid":7,"argv0":"/usr/local/bin/claude","cwd":"/w"}},"status":{"records":{}}}]}`))
	if err != nil || len(panes) != 1 || panes[0].PID != 7 || panes[0].State != "" {
		t.Fatalf("got %+v, %v", panes, err)
	}
}

func TestParsePanesEmpty(t *testing.T) {
	for _, s := range []string{`{"panes":{}}`, `{"panes":[]}`} {
		panes, err := parsePanes([]byte(s))
		if err != nil || len(panes) != 0 {
			t.Fatalf("%s: %+v, %v", s, panes, err)
		}
	}
	if _, err := parsePanes([]byte("not json")); err == nil {
		t.Fatal("bad output: want an error")
	}
}

func TestAppClients(t *testing.T) {
	ids := appClients([]byte(`{"clients":[{"client_id":"client:1","info":{"kind":"app"}},
	 {"client_id":"client:2"},{"client_id":"client:3","info":{"kind":"cli"}}]}`))
	if len(ids) != 1 || ids[0] != "client:1" {
		t.Fatalf("got %v", ids)
	}
}

// fakeRex writes a rex CLI that logs its arguments and stdin, and prints
// out (or fails with stderr and exit 1).
func fakeRex(t *testing.T, out, stderr string) (Client, string) {
	t.Helper()
	if runtime.GOOS == "windows" {
		t.Skip("shell script CLI")
	}
	dir := t.TempDir()
	log := filepath.Join(dir, "calls")
	script := "#!/bin/sh\necho \"$@\" >> " + log + "\ncat >> " + log + "\necho >> " + log + "\n"
	if stderr != "" {
		script += "echo '" + stderr + "' >&2\nexit 1\n"
	} else {
		script += "cat <<'EOF'\n" + out + "\nEOF\n"
	}
	bin := filepath.Join(dir, "rex")
	if err := os.WriteFile(bin, []byte(script), 0o755); err != nil {
		t.Fatal(err)
	}
	return Client{Bin: bin}, log
}

func calls(t *testing.T, log string) string {
	b, _ := os.ReadFile(log)
	return string(b)
}

func TestClientCalls(t *testing.T) {
	c, log := fakeRex(t, panesJSON, "")
	panes, err := c.Panes()
	if err != nil || len(panes) != 1 {
		t.Fatalf("panes: %+v, %v", panes, err)
	}
	if err := c.SendText("block:1", "2"); err != nil {
		t.Fatal(err)
	}
	if err := c.SendKey("block:1", "escape"); err != nil {
		t.Fatal(err)
	}
	if _, err := c.Screen("block:1"); err != nil {
		t.Fatal(err)
	}
	got := calls(t, log)
	for _, want := range []string{
		"--autostart=false do -\n-- Every terminal", // the script on stdin
		"--autostart=false send -b block:1\n2\n",    // the text on stdin, no Enter
		"--autostart=false send-key -b block:1 escape",
		"--autostart=false capture -b block:1 --trim",
	} {
		if !strings.Contains(got, want) {
			t.Errorf("calls lack %q:\n%s", want, got)
		}
	}
}

func TestNotRunning(t *testing.T) {
	c, _ := fakeRex(t, "", "Error: no Rex server is running at /tmp/x.sock, and autostart is disabled")
	if _, err := c.Panes(); err != ErrNotRunning {
		t.Fatalf("want ErrNotRunning, got %v", err)
	}
	if panes, err := (Client{}).Panes(); err != nil || panes != nil {
		t.Fatalf("not installed: want no panes and no error, got %v, %v", panes, err)
	}
}
