package model

import (
	"regexp"
	"strings"
)

// AnswerText turns an agent's reply, written in Markdown, into the plain
// text the deck shows as its last answer: one line, at most LastAnswerMax
// characters (ending in "…" when cut). Its lines are AnswerLines', with all
// whitespace, line breaks included, collapsed to single spaces.
func AnswerText(md string) string {
	var out []string
	for _, l := range AnswerLines(md) {
		if l != "" {
			out = append(out, l)
		}
	}
	return clipRunes(strings.Join(strings.Fields(strings.Join(out, " ")), " "), LastAnswerMax)
}

// ReplyMax is how much of an agent's last reply the deck keeps for reading
// in full (GET /v1/agents/{id}/reply): enough for nearly every reply.
const ReplyMax = 24000

// ReplyText is the whole reply as plain text to read: AnswerLines one per
// line, at most ReplyMax characters (ending in "…" when cut).
func ReplyText(md string) string {
	return clipRunes(strings.Join(AnswerLines(md), "\n"), ReplyMax)
}

// AnswerLines turns a reply written in Markdown into plain text lines:
//
//   - code fences go; the code between them stays as written, indentation
//     included (tabs become spaces), with none of the changes below
//   - headings, quotes and horizontal rules lose their marks
//   - list bullets become "•"; numbered items keep their numbers
//   - table rows become their cells joined by " · "; separator rows go
//   - **bold**, __bold__, *italic*, `code`, ~~struck~~ lose their marks
//   - links and images keep their text: [text](url) is "text"
//   - blank lines between paragraphs become one "" (none first or last)
func AnswerLines(md string) []string {
	var out []string
	gap := false
	fence, indent := "", 0 // in a code block: its fence ("```", "~~~~") and how far that is indented
	blanks := -1           // blank lines in the code block, kept once code follows; -1: no code line yet
	for _, ln := range strings.Split(md, "\n") {
		t := strings.TrimSpace(ln)
		if fence != "" {
			if strings.HasPrefix(t, fence) && strings.Trim(t, fence[:1]) == "" { // the closing fence
				fence = ""
				continue
			}
			code := strings.TrimRight(trimIndent(expandTabs(ln), indent), " \r")
			switch {
			case code == "" && blanks >= 0:
				blanks++
			case code != "":
				if gap && len(out) > 0 {
					out = append(out, "")
				}
				for ; blanks > 0; blanks-- {
					out = append(out, "")
				}
				gap, blanks = false, 0
				out = append(out, code)
			}
			continue
		}
		switch {
		case t == "":
			gap = len(out) > 0
			continue
		case strings.HasPrefix(t, "```") && !strings.Contains(strings.TrimLeft(t, "`"), "`"), // not a code span: ```x```
			strings.HasPrefix(t, "~~~"):
			fence = t[:len(t)-len(strings.TrimLeft(t, t[:1]))]
			lead := expandTabs(ln)
			indent = len(lead) - len(strings.TrimLeft(lead, " "))
			blanks = -1
			continue
		case ruleLine.MatchString(t), tableRule.MatchString(t):
			continue
		}
		for strings.HasPrefix(t, ">") { // quotes, nested ones too
			t = strings.TrimSpace(t[1:])
		}
		if m := heading.FindStringSubmatch(t); m != nil {
			t = m[1]
		}
		if m := bullet.FindStringSubmatch(t); m != nil {
			t = "• " + m[1]
		}
		if strings.HasPrefix(t, "|") && strings.HasSuffix(t, "|") && len(t) > 1 {
			var cells []string
			for _, c := range strings.Split(t[1:len(t)-1], "|") {
				if c = strings.TrimSpace(c); c != "" {
					cells = append(cells, c)
				}
			}
			t = strings.Join(cells, " · ")
		}
		if gap {
			out = append(out, "")
			gap = false
		}
		out = append(out, inline(t))
	}
	return out
}

// trimIndent takes up to n spaces off the start of a line: a code block's
// own indentation (as in a list item), which its lines share.
func trimIndent(ln string, n int) string {
	for i := 0; i < n && strings.HasPrefix(ln, " "); i++ {
		ln = ln[1:]
	}
	return ln
}

// expandTabs turns tabs into spaces, to the next multiple of 4: the boards
// have no tab character.
func expandTabs(ln string) string {
	if !strings.Contains(ln, "\t") {
		return ln
	}
	var b strings.Builder
	col := 0
	for _, r := range ln {
		if r == '\t' {
			n := 4 - col%4
			b.WriteString(strings.Repeat(" ", n))
			col += n
			continue
		}
		b.WriteRune(r)
		col++
	}
	return b.String()
}

// clipRunes keeps at most n characters, the last one "…" when cut.
func clipRunes(s string, n int) string {
	if r := []rune(s); len(r) > n {
		return string(r[:n-1]) + "…"
	}
	return s
}

var (
	ruleLine  = regexp.MustCompile(`^([-*_])(\s*[-*_]){2,}$`)
	tableRule = regexp.MustCompile(`^\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?$`)
	heading   = regexp.MustCompile(`^#{1,6}\s+(.*?)\s*#*$`)
	bullet    = regexp.MustCompile(`^[-*+]\s+(.*)$`)

	image  = regexp.MustCompile(`!\[([^\]]*)\]\([^)]*\)`)
	link   = regexp.MustCompile(`\[([^\]]+)\]\([^)]*\)`)
	code   = regexp.MustCompile("`+([^`]+)`+")
	strong = regexp.MustCompile(`(\*\*|__)(\S(?:.*?\S)?)(\*\*|__)`)
	struck = regexp.MustCompile(`~~(\S(?:.*?\S)?)~~`)
	// *italic* and _italic_ only between word edges, so snake_case names,
	// globs like *.go and 2*3*4 keep their characters.
	em = regexp.MustCompile(`(^|[^\w*])[*_](\S(?:[^*_]*?\S)?)[*_]([^\w*]|$)`)
)

func inline(t string) string {
	t = image.ReplaceAllString(t, "$1")
	t = link.ReplaceAllString(t, "$1")
	// Code spans first, kept as they are: their insides are not formatting.
	var spans []string
	t = code.ReplaceAllStringFunc(t, func(m string) string {
		spans = append(spans, code.FindStringSubmatch(m)[1])
		return "\x00" + string(rune('0'+len(spans)-1)) + "\x00"
	})
	t = strong.ReplaceAllString(t, "$2")
	t = struck.ReplaceAllString(t, "$1")
	t = em.ReplaceAllString(t, "$1$2$3")
	t = em.ReplaceAllString(t, "$1$2$3") // again: a match takes the character after it, which may start the next one
	for i, s := range spans {
		t = strings.Replace(t, "\x00"+string(rune('0'+i))+"\x00", s, 1)
	}
	return t
}
