package daemon

import (
	"errors"
	"testing"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/claude"
	"github.com/brushknight/agents-deck/backend/internal/model"
	"github.com/brushknight/agents-deck/backend/internal/rex"
	"github.com/brushknight/agents-deck/backend/internal/server"
	"github.com/brushknight/agents-deck/backend/internal/store"
)

type fakeRex struct {
	panes   []rex.Pane
	screen  string
	err     error // every action fails with it
	sent    []string
	keys    []string
	focused []string
}

func (f *fakeRex) Panes() ([]rex.Pane, error) { return f.panes, nil }
func (f *fakeRex) Screen(string) (string, error) {
	if f.err != nil {
		return "", f.err
	}
	return f.screen, nil
}
func (f *fakeRex) SendText(block, text string) error {
	f.sent = append(f.sent, block+" "+text)
	return f.err
}
func (f *fakeRex) SendKey(block, key string) error {
	f.keys = append(f.keys, key)
	return f.err
}
func (f *fakeRex) Focus(session, block string) error {
	f.focused = append(f.focused, session+" "+block)
	return f.err
}

const rexSessionID = "22222222-2222-4222-8222-222222222222"

func rexPanes(state string, at int) []rex.Pane {
	return []rex.Pane{{Session: "session:a", Block: "block:1", PID: 101,
		Cwd: "/work/api", State: state, Updated: time.Unix(int64(at), 0).UTC().Format(time.RFC3339Nano)}}
}

func rexDeck(f *fakeRex) *Daemon {
	d := &Daemon{Store: store.New("", "test", "0")}
	d.rex.client = func() rexAPI { return f }
	// Claude Code lists the pane's process with its session.
	d.live.reported = []claude.Live{{PID: 101, SessionID: rexSessionID, Cwd: "/work/api"}}
	return d
}

func TestRexAgentsOnTheDeck(t *testing.T) {
	f := &fakeRex{screen: questionScreen}
	d := rexDeck(f)
	id := rexAgentID("block:1")

	d.syncRex(rexPanes("working", 1))
	e, ok := d.Store.Get(id)
	if !ok || e.A.Status != model.Running || e.A.App != "rex" || e.A.Tool != "claude" || e.A.Title != "api" ||
		!e.A.External || e.RexBlock != "block:1" || e.RexSession != "session:a" || e.SessionID != rexSessionID {
		t.Fatalf("running agent: %+v", e)
	}

	// Blocked: the dialog's question and options, read off the screen.
	d.syncRex(rexPanes("blocked", 2))
	e, _ = d.Store.Get(id)
	p := e.A.Waiting
	if e.A.Status != model.Waiting || p == nil || p.Kind != "question" || p.Title != "do you prefer red or blue?" ||
		len(p.Options) != 4 || p.Options[1].Label != "blue" || p.Context != "answer it in rex" {
		t.Fatalf("waiting agent: %+v / %+v", e.A, p)
	}
	// The same report seen again keeps the prompt and its id.
	d.syncRex(rexPanes("blocked", 2))
	if e2, _ := d.Store.Get(id); e2.A.Waiting == nil || e2.A.Waiting.ID != p.ID {
		t.Fatal("prompt rebuilt for the same report")
	}

	// Answering types the key into the terminal; a stale prompt is refused.
	if err := d.Answer(id, "old", "1"); err != server.ErrStalePrompt {
		t.Fatalf("stale answer: %v", err)
	}
	if err := d.Answer(id, p.ID, "2"); err != nil || len(f.sent) != 1 || f.sent[0] != "block:1 2" {
		t.Fatalf("answer: %v, sent %q", err, f.sent)
	}
	// Until Claude reports again, the old report doesn't bring the prompt back.
	d.syncRex(rexPanes("blocked", 2))
	if e, _ = d.Store.Get(id); e.A.Status != model.Running {
		t.Fatalf("answered prompt came back: %+v", e.A)
	}
	if err := d.Interrupt(id); err != nil || len(f.keys) != 1 || f.keys[0] != "escape" {
		t.Fatalf("interrupt: %v, keys %q", err, f.keys)
	}

	// A finished turn is hungry until you look; looking focuses its terminal.
	d.syncRex(rexPanes("done", 3))
	if e, _ = d.Store.Get(id); e.A.Status != model.Idle || !e.A.Unseen {
		t.Fatalf("finished: %+v", e.A)
	}
	if err := d.Focus(id); err != nil || len(f.focused) != 1 || f.focused[0] != "session:a block:1" {
		t.Fatalf("focus: %v, %q", err, f.focused)
	}
	if e, _ = d.Store.Get(id); e.A.Unseen {
		t.Fatal("still hungry after focus")
	}

	// Hidden until Claude reports again; gone when the pane closes.
	if err := d.Dismiss(id); err != nil {
		t.Fatal(err)
	}
	d.syncRex(rexPanes("done", 3))
	if _, ok := d.Store.Get(id); ok {
		t.Fatal("hidden agent back")
	}
	d.syncRex(rexPanes("working", 4))
	if _, ok := d.Store.Get(id); !ok {
		t.Fatal("hidden agent stayed away after it started working")
	}
	d.syncRex(nil)
	if _, ok := d.Store.Get(id); ok {
		t.Fatal("agent stayed after its pane closed")
	}
}

func TestRexInterrupted(t *testing.T) {
	e := &store.Entry{}
	e.SetStatus(model.Running)
	// Claude last said working (at 100 s); the transcript shows an Esc after that.
	if !rexApply(e, rexPanes("working", 100)[0], "", "", time.Unix(105, 0), false) ||
		e.A.Status != model.Idle || e.A.Unseen {
		t.Fatalf("interrupted: %+v", e.A)
	}
	// A new turn: Claude reports again after the interrupt.
	rexApply(e, rexPanes("working", 110)[0], "", "", time.Unix(105, 0), false)
	if e.A.Status != model.Running {
		t.Fatalf("new turn: %+v", e.A)
	}
}

func TestRexActionErrors(t *testing.T) {
	f := &fakeRex{err: errors.New("rex send-key: block not found")}
	d := rexDeck(f)
	id := rexAgentID("block:1")
	d.syncRex(rexPanes("working", 1))
	if err := d.Interrupt(id); err == nil {
		t.Fatal("interrupt: want the CLI's error")
	}
}

// A question form in Rex: the tab on screen; "next" on a pick-any tab is typed as Tab.
func TestRexQuestionForm(t *testing.T) {
	f := &fakeRex{screen: "←  ☒ Color  ☐ Toppings  ✔ Submit  →\n\nWhich toppings?\n\n❯ 1. [ ] Cheese\n  2. [✔] Ham\n  3. [ ] Type something\n     Submit\n  4. Chat about this\n"}
	d := rexDeck(f)
	id := rexAgentID("block:1")
	d.syncRex(rexPanes("blocked", 2))
	e, _ := d.Store.Get(id)
	p := e.A.Waiting
	if p == nil || p.Title != "which toppings?" || len(p.Options) != 3 || p.Context != "form · 2 questions · pick any · in rex" {
		t.Fatalf("form tab: %+v", p)
	}
	if err := d.Answer(id, p.ID, "3"); err != nil || len(f.sent) != 1 || f.sent[0] != "block:1 \t" {
		t.Fatalf("next: %v, sent %q", err, f.sent)
	}
}

// A turn shorter than one look: Claude went from one "done" report to the
// next between two polls. The agent is hungry; a report seen before is not.
func TestRexShortTurn(t *testing.T) {
	e := &store.Entry{}
	if rexApply(e, rexPanes("done", 1)[0], "", "", time.Time{}, false); e.A.Unseen {
		t.Fatal("hungry from the first report seen (it may be days old)")
	}
	if rexApply(e, rexPanes("done", 1)[0], "", "", time.Time{}, false); e.A.Unseen {
		t.Fatal("hungry from the same report again")
	}
	if !rexApply(e, rexPanes("done", 2)[0], "", "", time.Time{}, false) || !e.A.Unseen {
		t.Fatalf("short turn: %+v", e.A)
	}
}

// A prompt whose screen couldn't be read is read again on the next look.
func TestRexScreenRetry(t *testing.T) {
	f := &fakeRex{screen: questionScreen, err: errors.New("rex capture: timed out")}
	d := rexDeck(f)
	id := rexAgentID("block:1")
	d.syncRex(rexPanes("blocked", 2))
	if e, _ := d.Store.Get(id); e.A.Waiting == nil || len(e.A.Waiting.Options) != 0 {
		t.Fatalf("unread screen: %+v", e.A.Waiting)
	}
	f.err = nil
	d.syncRex(rexPanes("blocked", 2))
	if e, _ := d.Store.Get(id); e.A.Waiting == nil || len(e.A.Waiting.Options) != 4 {
		t.Fatalf("read again: %+v", e.A.Waiting)
	}
}
