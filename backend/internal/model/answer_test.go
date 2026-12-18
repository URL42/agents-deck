package model

import (
	"strings"
	"testing"
)

func TestAnswerText(t *testing.T) {
	for _, c := range []struct{ in, want string }{
		{"Done. The tests pass.", "Done. The tests pass."},
		{"## Summary\n\nFixed the **refresh-token race** in `session.ts`.\n\n- added a lock\n- added a *regression* test\n", "Summary Fixed the refresh-token race in session.ts. • added a lock • added a regression test"},
		{"Run this:\n\n```sh\ngo test ./...\n```\n\nThen push.", "Run this: go test ./... Then push."},
		{"See [the guide](https://example.com/guide) and ![chart](c.png).", "See the guide and chart."},
		{"| file | lines |\n|---|---:|\n| a.go | 12 |\n", "file · lines a.go · 12"},
		{"> quoted\n> > twice\n\n---\n\n1. first\n2. second", "quoted twice 1. first 2. second"},
		{"keep snake_case_names, *.go globs and 2*3*4 as they are", "keep snake_case_names, *.go globs and 2*3*4 as they are"},
		{"`**not bold**` stays, ~~gone~~ goes, _a_ _b_", "**not bold** stays, gone goes, a b"},
		{"  lots   of\n\n\n   space  ", "lots of space"},
		{"", ""},
	} {
		if got := AnswerText(c.in); got != c.want {
			t.Errorf("AnswerText(%q)\n got %q\nwant %q", c.in, got, c.want)
		}
	}
	long := AnswerText(strings.Repeat("word ", 400))
	if r := []rune(long); len(r) != LastAnswerMax || !strings.HasSuffix(long, "…") {
		t.Errorf("long answer: %d runes, ends %q", len(r), string(r[len(r)-1]))
	}
}

func TestReplyKeepsCode(t *testing.T) {
	md := "Try this:\n\n```python\ndef f(**kw):\n    # a *comment*\n\n\n\tif kw:   \n\t\treturn 1\n\n```\nDone.\n\n" +
		"1. Then:\n   ```sh\n   cd x\n     ls\n   ```\n" +
		"````md\n```\nnot the end\n````\n" +
		"  - item\n    ```\n  \tx\n\n    ```\nNext ```js``` span\n" +
		"~~~\n  open to the end"
	want := "Try this:\n\ndef f(**kw):\n    # a *comment*\n\n\n    if kw:\n        return 1\nDone.\n\n" +
		"1. Then:\ncd x\n  ls\n```\nnot the end\n" +
		"• item\nx\nNext js span\n" +
		"  open to the end"
	if got := ReplyText(md); got != want {
		t.Fatalf("got %q\nwant %q", got, want)
	}
	// The one-line summary collapses the indentation.
	if got := AnswerText("```\n  a  b\n```"); got != "a b" {
		t.Fatalf("summary %q", got)
	}
}

func TestReplyTextKeepsLines(t *testing.T) {
	md := "# Done\n\nI changed **two** things:\n\n- the `login` check\n- a test\n\n```go\nx := 1\n```\n\n| a | b |\n|---|---|\n| 1 | 2 |\n"
	want := "Done\n\nI changed two things:\n\n• the login check\n• a test\n\nx := 1\n\na · b\n1 · 2"
	if got := ReplyText(md); got != want {
		t.Fatalf("got %q\nwant %q", got, want)
	}
	// The one-line summary is the same text, collapsed.
	if got := AnswerText(md); got != "Done I changed two things: • the login check • a test x := 1 a · b 1 · 2" {
		t.Fatalf("summary %q", got)
	}
	long := strings.Repeat("word ", ReplyMax)
	if r := []rune(ReplyText(long)); len(r) != ReplyMax || r[len(r)-1] != '…' {
		t.Fatalf("not cut at ReplyMax: %d", len(r))
	}
}
