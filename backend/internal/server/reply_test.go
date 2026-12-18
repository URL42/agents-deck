package server

import (
	"encoding/json"
	"testing"
	"time"

	"github.com/brushknight/agents-deck/backend/internal/model"
	"github.com/brushknight/agents-deck/backend/internal/store"
)

func TestReplyEndpoint(t *testing.T) {
	s, _ := newTestServer()
	h := s.DeviceHandler()
	view := map[string]string{"Device": "viewer"}
	// a1 hasn't answered yet.
	if c := do(h, "GET", "/v1/agents/a1/reply", "", view).Code; c != 204 {
		t.Errorf("no answer yet: %d", c)
	}
	if c := do(h, "GET", "/v1/agents/zz/reply", "", view).Code; c != 404 {
		t.Errorf("unknown agent: %d", c)
	}
	at := time.Date(2026, 3, 2, 10, 0, 0, 0, time.UTC)
	s.Store.Add(&store.Entry{Reply: "Done\n\n• one\n• two", A: model.Agent{ID: "b1", LastAnswer: "Done • one • two", LastAnswerAt: at}})
	s.Store.Add(&store.Entry{A: model.Agent{ID: "c1", LastAnswer: "only the summary", LastAnswerAt: at}})
	for id, want := range map[string]string{"b1": "Done\n\n• one\n• two", "c1": "only the summary"} {
		w := do(h, "GET", "/v1/agents/"+id+"/reply", "", view)
		var r struct {
			Text string
			At   time.Time
		}
		if w.Code != 200 || json.Unmarshal(w.Body.Bytes(), &r) != nil || r.Text != want || !r.At.Equal(at) {
			t.Errorf("%s: %d %q", id, w.Code, w.Body.String())
		}
	}
}
