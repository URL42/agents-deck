// Package rex reads Rex (superlogical.com/rex), a terminal multiplexer: the
// Claude Code sessions in its terminals, with the state Claude Code reports
// to Rex itself (working, blocked on a permission or a question, done), and
// the terminal actions the deck needs (read the screen, type, press keys,
// focus).
//
// Everything goes through the rex CLI, never its socket: one Lua script per
// poll (`rex do -`) reads every terminal on this machine, and capture, send,
// send-key and focus_block do the actions. Every call passes
// --autostart=false, so the deck never starts a Rex server of its own.
package rex

import (
	"bytes"
	"context"
	_ "embed"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/proc"
)

// BundleID is the macOS app, for bringing it to the front.
const BundleID = "com.superlogical.rex"

// ErrNotRunning: the rex CLI is there but no Rex server is.
var ErrNotRunning = errors.New("Rex isn't running")

// Bin finds the rex CLI, "" when it isn't installed.
func Bin() string {
	if p, err := exec.LookPath("rex"); err == nil {
		return p
	}
	home, _ := os.UserHomeDir()
	for _, dir := range []string{"/opt/homebrew/bin", "/usr/local/bin", filepath.Join(home, ".local", "bin")} {
		p := filepath.Join(dir, "rex")
		if st, err := os.Stat(p); err == nil && !st.IsDir() && st.Mode()&0o111 != 0 {
			return p
		}
	}
	return ""
}

// Pane is a Rex terminal on this machine with Claude Code in it.
type Pane struct {
	Session string // session:… id
	Block   string // block:… id: the terminal; it keeps it when its tab moves
	PID     int    // Claude Code's process
	Cwd     string
	State   string // what Claude Code last reported: idle | working | done | blocked | error; "" for none
	Updated string // when it reported it (changes with every report)
}

// Client runs the rex CLI.
type Client struct {
	Bin     string
	Timeout time.Duration // per call; default 5 s
}

// Default is the rex CLI found on this machine.
func Default() Client { return Client{Bin: Bin()} }

//go:embed panes.lua
var panesScript string

// Panes lists the terminals running Claude Code, in every session of the
// local Rex server. Rex not installed is no Rex panes, not an error.
func (c Client) Panes() ([]Pane, error) {
	if c.Bin == "" {
		return nil, nil
	}
	out, err := c.run(panesScript, "do", "-")
	if err != nil {
		return nil, err
	}
	return parsePanes(out)
}

// The script's output: every local terminal, with its process and status
// as Rex's block methods return them.
type rawPane struct {
	Session string `json:"session"`
	Block   string `json:"block"`
	Process struct {
		Foreground struct {
			PID   int    `json:"pid"`
			Argv0 string `json:"argv0"`
			Cwd   string `json:"cwd"`
		} `json:"foreground"`
	} `json:"process"`
	Status struct {
		// Lua writes an empty list as {}: records is a list, or an empty object.
		Records json.RawMessage `json:"records"`
	} `json:"status"`
}

type record struct {
	ID      string `json:"id"`
	State   string `json:"state"`
	App     string `json:"effective_app"`
	Updated string `json:"updated_at"`
	Owner   struct {
		PID int `json:"pid"`
	} `json:"owner"`
}

func parsePanes(b []byte) ([]Pane, error) {
	var raw struct {
		Panes json.RawMessage `json:"panes"`
	}
	if err := json.Unmarshal(b, &raw); err != nil {
		return nil, fmt.Errorf("rex: reading its terminals: %w", err)
	}
	var list []rawPane
	if !emptyObject(raw.Panes) {
		if err := json.Unmarshal(raw.Panes, &list); err != nil {
			return nil, fmt.Errorf("rex: reading its terminals: %w", err)
		}
	}
	var panes []Pane
	for _, r := range list {
		var recs []record
		if !emptyObject(r.Status.Records) {
			_ = json.Unmarshal(r.Status.Records, &recs) // a status we can't read: no status
		}
		fg := r.Process.Foreground
		p := Pane{Session: r.Session, Block: r.Block, Cwd: fg.Cwd}
		// Claude Code's own report (the top record, which has no id), else a
		// claude process in front with no report yet.
		claude := false
		for _, rec := range recs {
			if rec.App == "claude-code" && rec.ID == "" {
				p.PID, p.State, p.Updated = rec.Owner.PID, rec.State, rec.Updated
				claude = true
			}
		}
		if !claude && filepath.Base(fg.Argv0) == "claude" {
			p.PID, claude = fg.PID, true
		}
		// A report from a Claude that has since exited: the shell is in front again.
		if claude && p.PID != fg.PID && filepath.Base(fg.Argv0) != "claude" {
			claude = false
		}
		if claude && p.PID != 0 {
			panes = append(panes, p)
		}
	}
	return panes, nil
}

func emptyObject(b json.RawMessage) bool {
	s := strings.TrimSpace(string(b))
	return s == "" || s == "{}" || s == "null"
}

// Screen is the terminal's text: the screen and the end of its scrollback.
func (c Client) Screen(block string) (string, error) {
	out, err := c.run("", "capture", "-b", block, "--trim")
	if err != nil {
		return "", err
	}
	lines := strings.Split(string(out), "\n")
	if len(lines) > 120 { // a dialog sits at the bottom
		lines = lines[len(lines)-120:]
	}
	return strings.Join(lines, "\n"), nil
}

// SendText types text into the terminal (no Enter).
func (c Client) SendText(block, text string) error {
	_, err := c.run(text, "send", "-b", block)
	return err
}

// SendKey presses a key in the terminal ("escape", "enter", "tab").
func (c Client) SendKey(block, key string) error {
	_, err := c.run("", "send-key", "-b", block, key)
	return err
}

// Focus selects the terminal and its tab, shows its session in every Rex
// app on this machine, and brings Rex to the front.
func (c Client) Focus(session, block string) error {
	args, _ := json.Marshal(map[string]string{"block_id": block})
	if _, err := c.run("", "api", "call", "-s", session, "session.focus_block", string(args)); err != nil {
		return err
	}
	if out, err := c.run("", "client", "ls", "--json"); err == nil {
		for _, id := range appClients(out) {
			// Needs Remote Control on in the app (Settings, General); without it
			// the app stays on the session it shows.
			if _, err := c.run("", "-C", id, "do", "session.select", "session_id="+session); err != nil {
				log.Printf("rex: showing %s in the app: %v", session, err)
			}
		}
	}
	return exec.Command("/usr/bin/open", "-b", BundleID).Run()
}

// appClients are the Rex apps connected to the server (not CLI connections).
func appClients(b []byte) []string {
	var l struct {
		Clients []struct {
			ID   string `json:"client_id"`
			Info struct {
				Kind string `json:"kind"`
			} `json:"info"`
		} `json:"clients"`
	}
	_ = json.Unmarshal(b, &l)
	var ids []string
	for _, c := range l.Clients {
		if c.Info.Kind == "app" {
			ids = append(ids, c.ID)
		}
	}
	return ids
}

func (c Client) run(stdin string, args ...string) ([]byte, error) {
	if c.Bin == "" {
		return nil, errors.New("rex isn't installed")
	}
	t := c.Timeout
	if t == 0 {
		t = 5 * time.Second
	}
	ctx, cancel := context.WithTimeout(context.Background(), t)
	defer cancel()
	cmd := exec.CommandContext(ctx, c.Bin, append([]string{"--autostart=false"}, args...)...)
	proc.Tidy(cmd)
	cmd.Stdin = strings.NewReader(stdin)
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	out, err := cmd.Output()
	if err != nil {
		msg := strings.TrimSpace(stderr.String())
		if ctx.Err() != nil {
			return nil, fmt.Errorf("rex %s: no answer in %s", args[0], t)
		}
		if notRunning(msg) {
			return nil, ErrNotRunning
		}
		if msg == "" {
			msg = err.Error()
		}
		return nil, fmt.Errorf("rex %s: %s", args[0], msg)
	}
	return out, nil
}

// notRunning: the CLI found no server to talk to ("no Rex server is running
// at …, and autostart is disabled").
func notRunning(stderr string) bool {
	s := strings.ToLower(stderr)
	return strings.Contains(s, "no rex server") || strings.Contains(s, "autostart is disabled") ||
		strings.Contains(s, "connection refused")
}
