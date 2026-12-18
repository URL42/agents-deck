package daemon

import (
	"errors"
	"sync"
	"testing"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/claude"
	"github.com/brushknight/agents-deck/backend/internal/model"
	"github.com/brushknight/agents-deck/backend/internal/server"
	"github.com/brushknight/agents-deck/backend/internal/store"
)

// opened records the URLs handed to the dictation app.
type opened struct {
	mu   sync.Mutex
	urls []string
}

func (o *opened) list() []string {
	o.mu.Lock()
	defer o.mu.Unlock()
	return append([]string(nil), o.urls...)
}

// dictateDeck: a deck with a Rex agent and dictation set up, opening URLs
// into a list instead of the Mac.
func dictateDeck(t *testing.T, f *fakeRex) (*Daemon, *opened) {
	t.Helper()
	o := &opened{}
	oldOpen, oldWait := openURL, afterFocus
	openURL = func(app, url string) error {
		o.mu.Lock()
		defer o.mu.Unlock()
		o.urls = append(o.urls, app+" "+url)
		return nil
	}
	afterFocus = 0
	t.Cleanup(func() { openURL, afterFocus = oldOpen, oldWait })
	d := rexDeck(f)
	d.Cfg.Dictation = &Dictation{App: "dev.example.dictate", Start: "dictate://start", Stop: "dictate://stop"}
	d.syncRex(rexPanes("idle", 1))
	return d, o
}

func TestDictateStartStopEnter(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	id := rexAgentID("block:1")

	if err := d.Dictate(id, "start"); err != nil {
		t.Fatal(err)
	}
	if got := o.list(); len(got) != 1 || got[0] != "dev.example.dictate dictate://start" {
		t.Fatalf("start opened %v", got)
	}
	if len(f.focused) != 1 {
		t.Fatalf("start must bring the agent forward first: %v", f.focused)
	}

	if err := d.Dictate(id, "stop"); err != nil {
		t.Fatal(err)
	}
	if got := o.list(); len(got) != 2 || got[1] != "dev.example.dictate dictate://stop" {
		t.Fatalf("stop opened %v", got)
	}
	if len(f.focused) != 2 {
		t.Fatalf("stop must bring the agent forward again: %v", f.focused)
	}
	// A second stop (the board lost track) does nothing.
	if err := d.Dictate(id, "stop"); err != nil || len(o.list()) != 2 {
		t.Fatalf("second stop: %v %v", err, o.list())
	}

	if err := d.Dictate(id, "enter"); err != nil {
		t.Fatal(err)
	}
	if len(f.keys) != 1 || f.keys[0] != "enter" {
		t.Fatalf("enter pressed %v", f.keys)
	}
}

func TestDictateOneAtATime(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	two := append(rexPanes("idle", 1), rexPanes("idle", 1)[0])
	two[1].Block, two[1].PID, two[1].Cwd = "block:2", 102, "/work/web"
	d.live.reported = append(d.live.reported, claude.Live{PID: 102, SessionID: "33333333-3333-4333-8333-333333333333", Cwd: "/work/web"})
	d.syncRex(two)

	if err := d.Dictate(rexAgentID("block:1"), "start"); err != nil {
		t.Fatal(err)
	}
	if err := d.Dictate(rexAgentID("block:2"), "start"); err != nil {
		t.Fatal(err)
	}
	got := o.list()
	if len(got) != 3 || got[1] != "dev.example.dictate dictate://stop" || got[2] != "dev.example.dictate dictate://start" {
		t.Fatalf("starting another agent must stop the first: %v", got)
	}
	if f.focused[1] != "session:a block:1" || f.focused[2] != "session:a block:2" {
		t.Fatalf("stop goes to the first agent, start to the second: %v", f.focused)
	}
}

func TestDictateStopsByItself(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	d.Cfg.Dictation.MaxSeconds = 1
	if err := d.Dictate(rexAgentID("block:1"), "start"); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(3 * time.Second)
	for len(o.list()) < 2 && time.Now().Before(deadline) {
		time.Sleep(20 * time.Millisecond)
	}
	if got := o.list(); len(got) != 2 || got[1] != "dev.example.dictate dictate://stop" {
		t.Fatalf("time's up should stop it: %v", got)
	}
}

func TestDictateOffAndUnknown(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	if err := d.Dictate("nope", "start"); !errors.Is(err, server.ErrNotFound) {
		t.Fatalf("unknown agent: %v", err)
	}
	d.Cfg.Dictation = &Dictation{App: "dev.example.dictate"} // no URLs: off
	if err := d.Dictate(rexAgentID("block:1"), "start"); !errors.Is(err, server.ErrDictationOff) {
		t.Fatalf("off: %v", err)
	}
	if len(o.list()) != 0 {
		t.Fatalf("nothing should open: %v", o.list())
	}
}

func TestDictateEnterReadOnly(t *testing.T) {
	f := &fakeRex{}
	d, _ := dictateDeck(t, f)
	// A Claude session in a terminal started by hand: no way to type into it.
	d.Store.Add(&store.Entry{External: true, A: model.Agent{ID: "live1", Tool: "claude", Status: model.Idle, External: true}})
	if err := d.Dictate("live1", "enter"); !errors.Is(err, server.ErrReadOnly) {
		t.Fatalf("enter into a read-only session: %v", err)
	}
}

func TestDictateStopAfterTheAgentWent(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	id := rexAgentID("block:1")
	if err := d.Dictate(id, "start"); err != nil {
		t.Fatal(err)
	}
	d.Store.Remove(id)
	// The board's stop still turns the mic off.
	if err := d.Dictate(id, "stop"); err != nil {
		t.Fatal(err)
	}
	if got := o.list(); len(got) != 2 || got[1] != "dev.example.dictate dictate://stop" {
		t.Fatalf("stop for a gone agent: %v", got)
	}
}

func TestDictateOffRefusesAll(t *testing.T) {
	f := &fakeRex{}
	d, o := dictateDeck(t, f)
	d.Cfg.Dictation = nil
	for _, do := range []string{"start", "stop", "enter"} {
		if err := d.Dictate(rexAgentID("block:1"), do); !errors.Is(err, server.ErrDictationOff) {
			t.Errorf("%s while off: %v", do, err)
		}
	}
	if len(o.list()) != 0 || len(f.keys) != 0 {
		t.Fatalf("nothing should happen: %v %v", o.list(), f.keys)
	}
}

func TestDictateEnterWhileAsking(t *testing.T) {
	f := &fakeRex{screen: questionScreen}
	d, _ := dictateDeck(t, f)
	d.syncRex(rexPanes("blocked", 2))
	if err := d.Dictate(rexAgentID("block:1"), "enter"); !errors.Is(err, server.ErrAsking) {
		t.Fatalf("enter on a question: %v", err)
	}
	if len(f.keys) != 0 {
		t.Fatalf("no Return on a question: %v", f.keys)
	}
}
