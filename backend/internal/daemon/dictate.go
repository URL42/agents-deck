package daemon

import (
	"fmt"
	"log"
	"os/exec"
	"sync"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/model"
	"github.com/brushknight/agents-deck/backend/internal/server"
	"github.com/brushknight/agents-deck/backend/internal/store"
	"github.com/brushknight/agents-deck/backend/internal/tmux"
)

// Dictation: talking to an agent from the deck. The deck brings the agent's
// terminal forward and starts a dictation app on the Mac through a URL (in
// config.json); you talk, and the app types your words where the focus is.
// The deck never hears the audio itself.
type Dictation struct {
	App        string `json:"app"`        // the app's bundle id, e.g. com.example.dictate
	Start      string `json:"start"`      // opened to start listening
	Stop       string `json:"stop"`       // opened to stop; the app types the text then
	MaxSeconds int    `json:"maxSeconds"` // stop by itself after this long (0 = 120)
}

// On: the config names an app and both URLs.
func (c *Dictation) On() bool { return c != nil && c.App != "" && c.Start != "" && c.Stop != "" }

// Timings and the opener, variables so tests can change them.
var (
	// afterFocus: how long the agent's window takes to come forward before
	// the dictation app starts or stops (it types where the focus is).
	afterFocus = 300 * time.Millisecond
	// openURL hands a URL to the dictation app without bringing it forward
	// (-g): forward, it would take the focus and the text with it.
	openURL = func(app, url string) error { return exec.Command("/usr/bin/open", "-g", "-b", app, url).Run() }
)

// dictating is the one dictation the deck has started, if any.
type dictating struct {
	mu    sync.Mutex
	agent string
	timer *time.Timer
	gen   int // which start the timer belongs to: an older timer's late call stops nothing
}

// Dictate starts ("start") or stops ("stop") dictation into an agent, or
// presses Return in its terminal ("enter") to send what was dictated.
func (d *Daemon) Dictate(id, do string) error {
	cfg := d.Cfg.Dictation
	if !cfg.On() {
		return server.ErrDictationOff
	}
	if do == "stop" { // also for an agent that has gone meanwhile: the mic goes off
		return d.dictateStop(id, cfg)
	}
	e, ok := d.Store.Get(id)
	if !ok {
		return server.ErrNotFound
	}
	if do == "start" {
		return d.dictateStart(e, cfg)
	}
	return d.pressEnter(e) // "enter"; the server checked the rest
}

// focusForDictation brings the agent forward now. Unlike a tap on "open
// in", it never counts as a double tap: start and stop come close together,
// and a skipped focus would type the words into another agent.
func (d *Daemon) focusForDictation(id string) error {
	d.mu.Lock()
	d.lastFocus = time.Time{}
	d.mu.Unlock()
	return d.Focus(id)
}

func (d *Daemon) dictateStart(e store.Entry, cfg *Dictation) error {
	d.dict.mu.Lock()
	defer d.dict.mu.Unlock()
	if d.dict.agent == e.A.ID { // listening to it already (a repeated tap)
		return nil
	}
	if d.dict.agent != "" { // one at a time: the other one's words go to it first
		d.stopLocked(cfg, "another agent")
	}
	if err := d.focusForDictation(e.A.ID); err != nil {
		return err
	}
	time.Sleep(afterFocus)
	if err := openURL(cfg.App, cfg.Start); err != nil {
		return fmt.Errorf("starting dictation: %w", err)
	}
	limit := time.Duration(cfg.MaxSeconds) * time.Second
	if limit <= 0 {
		limit = 120 * time.Second
	}
	id := e.A.ID
	d.dict.agent = id
	d.dict.gen++
	gen := d.dict.gen
	d.dict.timer = time.AfterFunc(limit, func() {
		d.dict.mu.Lock()
		defer d.dict.mu.Unlock()
		if d.dict.agent == id && d.dict.gen == gen {
			d.stopLocked(cfg, "time's up")
		}
	})
	log.Printf("dictate %s: listening", id)
	return nil
}

// dictateStop stops the dictation into this agent. Stopping one that isn't
// running is fine: the board may have lost track (the deck's timer ran out).
func (d *Daemon) dictateStop(id string, cfg *Dictation) error {
	d.dict.mu.Lock()
	defer d.dict.mu.Unlock()
	if d.dict.agent != id {
		return nil
	}
	return d.stopLocked(cfg, "stopped")
}

// stopLocked brings the agent forward again (you may have clicked elsewhere
// meanwhile), then stops the app, which types the words there. When the agent
// can't be brought forward (it has gone), it still stops the app: the mic
// going off matters more than where the words land. d.dict.mu held.
func (d *Daemon) stopLocked(cfg *Dictation, why string) error {
	id := d.dict.agent
	d.dict.agent = ""
	if d.dict.timer != nil {
		d.dict.timer.Stop()
		d.dict.timer = nil
	}
	if err := d.focusForDictation(id); err != nil {
		log.Printf("dictate %s: focus before stop: %v", id, err)
	} else {
		time.Sleep(afterFocus)
	}
	err := openURL(cfg.App, cfg.Stop)
	log.Printf("dictate %s: %s", id, why)
	if err != nil {
		return fmt.Errorf("stopping dictation: %w", err)
	}
	return nil
}

// pressEnter sends what was dictated: Return in the agent's terminal.
// Agents the deck can't type into (a terminal started by hand, the Claude
// or Codex app) answer ErrReadOnly: press Return on the Mac. An agent asking
// a question answers ErrAsking: Return would pick its highlighted option.
func (d *Daemon) pressEnter(e store.Entry) error {
	if e.A.Status == model.Waiting {
		return server.ErrAsking
	}
	if h, ok := d.harnessOf(e); ok {
		return h.enter(e)
	}
	if e.External || e.TmuxName == "" {
		return readOnlyErr(e)
	}
	return tmux.SendKeys(e.TmuxName, "", "Enter")
}
