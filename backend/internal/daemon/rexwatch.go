package daemon

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"log"
	"maps"
	"path/filepath"
	"sync"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/claude"
	"github.com/brushknight/agents-deck/backend/internal/model"
	"github.com/brushknight/agents-deck/backend/internal/rex"
	"github.com/brushknight/agents-deck/backend/internal/store"
)

// rexWatch mirrors the Claude agents running in Rex's terminals onto the
// board: their state from what Claude Code reports to Rex, numbers from
// their transcripts, and focus / answer / interrupt through the rex CLI.
type rexWatch struct {
	mu     sync.Mutex
	client func() rexAPI     // rex.Default(); a fake in tests
	hidden map[string]string // agent id -> its pane's last report when you hid it
}

// rexAPI is what the deck asks of Rex.
type rexAPI interface {
	Panes() ([]rex.Pane, error)
	Screen(block string) (string, error)
	SendText(block, text string) error
	SendKey(block, key string) error
	Focus(session, block string) error
}

func rexAgentID(block string) string {
	sum := sha256.Sum256([]byte("rex:" + block))
	return "r" + hex.EncodeToString(sum[:])[:5]
}

// WatchRex reads Rex's terminals every 2 seconds (no-op with "rex": false in
// config.json).
func (d *Daemon) WatchRex() {
	if d.Isolated { // a test deck: never other apps' sessions
		return
	}
	if d.Cfg.Rex != nil && !*d.Cfg.Rex {
		return
	}
	logged := ""
	for {
		panes, err := d.rexClient().Panes()
		switch {
		case errors.Is(err, rex.ErrNotRunning):
			d.syncRex(nil) // Rex quit: its agents go
			logged = ""
		case err != nil:
			if err.Error() != logged {
				log.Printf("rex: %v", err)
			}
			logged = err.Error()
		default:
			logged = ""
			d.syncRex(panes)
		}
		time.Sleep(2 * time.Second)
	}
}

func (d *Daemon) rexClient() rexAPI {
	d.rex.mu.Lock()
	defer d.rex.mu.Unlock()
	if d.rex.client != nil {
		return d.rex.client()
	}
	return rex.Default()
}

// syncRex puts Rex's Claude panes on the board, and takes off the ones that
// are gone.
func (d *Daemon) syncRex(panes []rex.Pane) {
	d.rex.mu.Lock()
	hidden := maps.Clone(d.rex.hidden) // rexHide writes it from a request
	d.rex.mu.Unlock()
	want := map[string]rex.Pane{}
	for _, p := range panes {
		id := rexAgentID(p.Block)
		if h, ok := hidden[id]; ok && h == p.Updated {
			continue // hidden until Claude reports something new
		}
		want[id] = p
	}
	for _, e := range d.Store.Entries() {
		if e.A.App == "rex" {
			if _, ok := want[e.A.ID]; !ok {
				d.Store.Remove(e.A.ID)
			}
		}
	}
	for id, p := range want {
		if _, ok := d.Store.Get(id); !ok {
			e := &store.Entry{External: true, RexSession: p.Session, RexBlock: p.Block}
			e.A = model.Agent{ID: id, Tool: "claude", External: true, App: "rex", Status: model.Idle,
				Title: filepath.Base(p.Cwd), Cwd: p.Cwd, Folder: filepath.Base(p.Cwd)}
			d.Store.Add(e)
		}
		cur, _ := d.Store.Get(id)
		live := d.rexSession(p.PID)
		// A new prompt: its options are on the terminal's screen. Read it
		// outside the store's lock.
		var screen string
		unread := false // the screen couldn't be read: try again next time
		if p.State == "blocked" && cur.RexTurn != p.Updated {
			var err error
			if screen, err = d.rexClient().Screen(p.Block); err != nil {
				log.Printf("rex: %v", err)
				unread = true
			}
		}
		d.Store.Update(id, func(e *store.Entry) bool {
			changed := false
			e.RexSession, e.RexBlock = p.Session, p.Block
			if live.SessionID != "" && e.SessionID != live.SessionID { // a new session (or /clear)
				e.SessionID, e.Transcript, e.Offset, e.Usage, e.Pending = live.SessionID, live.Transcript, 0, nil, ""
				changed = true
			}
			tool, interrupted, turn := "", time.Time{}, false
			if e.Transcript != "" {
				if claude.Tail(e) { // model, context, tokens, cost, title
					changed = true
				}
				turn, tool = claude.TranscriptTurn(e.Transcript, 10*time.Minute)
				interrupted = claude.InterruptedAt(e.Transcript)
			}
			changed = setSubagents(e, live.Started) || changed
			background := !turn && len(e.A.Subagents) > 0
			if p.Cwd != "" && p.Cwd != e.A.Cwd {
				e.A.Cwd, e.A.Folder, changed = p.Cwd, filepath.Base(p.Cwd), true
			}
			if at, err := time.Parse(time.RFC3339Nano, p.Updated); err == nil && e.MarkActiveStep(at) {
				changed = true
			}
			changed = rexApply(e, p, tool, screen, interrupted, background) || changed
			if unread {
				e.RexTurn = ""
			}
			return claude.FollowSubagents(e) || changed
		})
	}
}

// rexSession is the Claude session behind a pane's Claude process: the one
// Claude Code lists for that process (which follows /clear to the new
// session).
func (d *Daemon) rexSession(pid int) claude.Live {
	d.live.mu.Lock()
	reported := d.live.reported
	d.live.mu.Unlock()
	for _, l := range reported {
		if pid != 0 && l.PID == pid {
			return l
		}
	}
	return claude.Live{}
}

// rexApply maps the state Claude Code reports to Rex onto the agent; tool is
// the tool call the agent is in (from its transcript), screen (may be "")
// the terminal's text when a new prompt appeared, interrupted when the
// transcript last shows a turn interrupted (zero if not), background when
// only its subagents work (the main thread is between turns).
func rexApply(e *store.Entry, p rex.Pane, tool, screen string, interrupted time.Time, background bool) bool {
	changed := false
	state := p.State
	prev := e.RexSeen
	e.RexSeen = p.Updated
	// Claude reports nothing when a turn is interrupted: an interrupt after
	// its last report ends the turn it reported.
	stopped := false
	if at, err := time.Parse(time.RFC3339Nano, p.Updated); err == nil && !interrupted.IsZero() && interrupted.After(at) {
		state, stopped = "idle", true
	}
	switch state {
	case "working":
		if background {
			if e.A.Status == model.Running && !e.Background {
				e.SetStatus(model.Idle) // the main thread's turn is over; FollowSubagents shows the subagents
				e.A.Unseen = true
				changed = true
			}
			break
		}
		if e.A.Status != model.Running || e.Background {
			e.Background = false
			e.SetStatus(model.Running)
			e.A.Unseen = false
			changed = true
		}
		var act *model.Activity
		if tool != "" {
			act = &model.Activity{Tool: tool}
		}
		if !activityEqual(act, e.A.Activity) {
			e.A.Activity, changed = act, true
		}
	case "blocked":
		if e.RexTurn == p.Updated {
			break // handled this report already (or answered it from the deck)
		}
		pr := screenPrompt(e, tool, screen, "rex")
		e.RexTurn = p.Updated
		if e.A.Status == model.Waiting && samePrompt(e.A.Waiting, pr) {
			break // the same prompt, reported again
		}
		e.SetStatus(model.Waiting)
		e.A.Waiting = pr
		changed = true
	default: // done, idle, error, or no report yet
		if e.Background && e.A.Status == model.Running {
			break // its subagents work on (FollowSubagents ends it)
		}
		if e.A.Status == model.Running || e.A.Status == model.Waiting {
			e.SetStatus(model.Idle) // also clears the activity
			e.A.Unseen = !stopped   // a turn finished while we watched (you stopped it yourself)
			changed = true
		} else if state == "done" && prev != "" && prev != p.Updated && !e.A.Unseen {
			e.A.Unseen = true // a turn shorter than one look: it finished since the last report
			changed = true
		}
	}
	return changed
}

// ---- actions --------------------------------------------------------------

// rexSend types the option's key into the agent's terminal.
func (d *Daemon) rexSend(e store.Entry, key string) error {
	return d.rexClient().SendText(e.RexBlock, key)
}

// rexInterrupt presses Esc, which stops the agent's current turn.
func (d *Daemon) rexInterrupt(e store.Entry) error {
	return d.rexClient().SendKey(e.RexBlock, "escape")
}

// rexFocus shows the agent's terminal in Rex and brings Rex forward.
func (d *Daemon) rexFocus(e store.Entry) error {
	d.Store.Update(e.A.ID, func(x *store.Entry) bool { was := x.A.Unseen; x.A.Unseen = false; return was })
	if err := d.rexClient().Focus(e.RexSession, e.RexBlock); err != nil {
		return err
	}
	log.Printf("focus %s (rex)", e.A.ID)
	return nil
}

// rexPrompt types a prompt into the agent's terminal and presses Enter.
func (d *Daemon) rexPrompt(e store.Entry, text string) error {
	c := d.rexClient()
	if err := c.SendText(e.RexBlock, bracketed(text)); err != nil {
		return err
	}
	time.Sleep(beforeEnter)
	return c.SendKey(e.RexBlock, "enter")
}

// rexHide keeps a Rex agent off the board until Claude reports something new.
func (d *Daemon) rexHide(e store.Entry) {
	d.rex.mu.Lock()
	if d.rex.hidden == nil {
		d.rex.hidden = map[string]string{}
	}
	d.rex.hidden[e.A.ID] = e.RexSeen // its last report: hidden until a new one
	d.rex.mu.Unlock()
	d.Store.Remove(e.A.ID)
}
