package link

import (
	"strings"
	"testing"
	"unicode/utf8"
)

func TestReplyPages(t *testing.T) {
	// Pages follow each other to the end, never cut inside a character, and
	// put back together they are the reply.
	reply := strings.Repeat("ünïcödé • ", 1000)
	var got strings.Builder
	for off := 0; off < len(reply); {
		text, at := replyPage(reply, off, 4096)
		if at != off || len(text) == 0 || len(text) > 2999 || !utf8.ValidString(text) {
			t.Fatalf("page at %d: starts %d, %d bytes, valid %v", off, at, len(text), utf8.ValidString(text))
		}
		got.WriteString(text)
		off += len(text)
	}
	if got.String() != reply {
		t.Fatal("pages don't add up to the reply")
	}
	// A board with small frames gets small pages.
	if text, _ := replyPage(reply, 0, 512); len(text) > 512-64 {
		t.Fatalf("page too big for a 512-byte frame: %d", len(text))
	}
	// An offset inside a character moves back to its start; past the end is empty.
	if _, at := replyPage("ü", 1, 4096); at != 0 {
		t.Fatalf("offset inside a character: %d", at)
	}
	if text, _ := replyPage("abc", 10, 4096); text != "" {
		t.Fatalf("past the end: %q", text)
	}
}
