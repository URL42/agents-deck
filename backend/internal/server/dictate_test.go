package server

import "testing"

// dictateCtl also talks to agents (Dictater).
type dictateCtl struct {
	fakeCtl
	did []string
}

func (f *dictateCtl) Dictate(id, do string) error {
	if id != "a1" {
		return ErrNotFound
	}
	f.did = append(f.did, do)
	return nil
}

func TestDictateEndpoint(t *testing.T) {
	s, _ := newTestServer()
	h := s.DeviceHandler()
	panel := map[string]string{"Device": "panel"}
	// A controller without dictation answers 409.
	if c := do(h, "POST", "/v1/agents/a1/dictate", `{"do":"start"}`, panel).Code; c != 409 {
		t.Errorf("no dictation: %d", c)
	}
	ctl := &dictateCtl{}
	s.Ctl = ctl
	for _, d := range []string{"start", "stop", "enter"} {
		if c := do(h, "POST", "/v1/agents/a1/dictate", `{"do":"`+d+`"}`, panel).Code; c != 204 {
			t.Errorf("%s: %d", d, c)
		}
	}
	if len(ctl.did) != 3 || ctl.did[0] != "start" || ctl.did[2] != "enter" {
		t.Errorf("did %v", ctl.did)
	}
	if c := do(h, "POST", "/v1/agents/a1/dictate", `{"do":"shout"}`, panel).Code; c != 400 {
		t.Errorf("bad do: %d", c)
	}
	if c := do(h, "POST", "/v1/agents/zz/dictate", `{"do":"start"}`, panel).Code; c != 404 {
		t.Errorf("unknown agent: %d", c)
	}
	// It acts on an agent: view may not.
	if c := do(h, "POST", "/v1/agents/a1/dictate", `{"do":"start"}`, map[string]string{"Device": "viewer"}).Code; c != 403 {
		t.Errorf("view dictates: %d", c)
	}
}
