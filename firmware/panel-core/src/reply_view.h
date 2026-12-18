#pragma once
// An agent's whole last answer on a page of its own (big panels,
// Screen::Reply): asked of the deck a page at a time (GetReply, answered by
// ReplyPage), wrapped into lines as it comes, and scrolled with a finger.
// Plain C++: the firmware sends what `want` asks for, the host tests drive it.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

// The most of a reply the board keeps, in bytes: the deck sends at most
// 24,000 characters, and few take more than 3 bytes.
constexpr uint32_t kReplyMaxBytes = 96 * 1024;

enum class ReplyState : uint8_t {
  Off,      // no page open
  Loading,  // pages on the way
  Done,     // all of it
  None,     // the agent hasn't answered yet (204)
  TooLong,  // more than the board can hold
  Failed,   // the deck couldn't send it
};

struct ReplyLine {
  uint32_t start;   // into ReplyView.text
  uint16_t len;     // bytes; 0: a blank line between paragraphs
  uint8_t indent;   // characters to leave before it: a wrapped line of indented code
};

struct ReplyView {
  ReplyState state = ReplyState::Off;
  char agent[12] = "";
  int32_t want = -1;   // the offset to ask for next (the firmware sends GetReply); -1: nothing
  uint32_t seq = 0;    // the GetReply on its way: a Result for it means it failed
  uint32_t askedMs = 0;   // when it went
  uint8_t retries = 0;    // pages that came from somewhere else than asked
  char* text = nullptr;
  uint32_t cap = 0, len = 0, total = 0;
  int64_t atMs = 0;    // when the agent gave this reply
  ReplyLine* line = nullptr;
  int lines = 0, lineCap = 0;
  uint32_t wrapped = 0;   // text[0, wrapped) is in line[]
  int per = 40;           // characters on a line
  // The finger: scroll is how far down the text is, in pixels.
  float scroll = 0, scroll0 = 0, velocity = 0;
  int y0 = 0, lastY = 0;
  uint32_t lastMs = 0;
  bool following = false;   // the text moves with the finger
  bool flinging = false;    // let go while moving: it glides to a stop
};

// Memory for the reply: PSRAM where the board has it. A board without it
// keeps only short replies in its own RAM.
static inline void* replyMem(void* old, size_t n) {
#if defined(ESP_PLATFORM)
  void* p = heap_caps_realloc(old, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p || n > 16 * 1024) return p;
#endif
  return realloc(old, n);
}

// Opens the page for an agent, its first page to be asked for. Lines hold
// `per` characters.
static inline void replyOpen(ReplyView& v, const char* agent, int per) {
  snprintf(v.agent, sizeof v.agent, "%s", agent);
  v.state = ReplyState::Loading;
  v.want = 0;
  v.seq = 0;
  v.retries = 0;
  v.len = v.total = v.wrapped = 0;
  v.lines = 0;
  v.atMs = 0;
  v.per = per > 0 ? per : 40;
  v.scroll = v.velocity = 0;
  v.following = v.flinging = false;
}

// Closes it; the memory stays for the next one.
static inline void replyClose(ReplyView& v) {
  v.state = ReplyState::Off;
  v.agent[0] = '\0';
  v.want = -1;
  v.seq = 0;
  v.following = v.flinging = false;
}

static inline bool replyPush(ReplyView& v, uint32_t start, uint32_t len, int indent = 0) {
  if (v.lines == v.lineCap) {
    const int cap = v.lineCap ? v.lineCap * 2 : 128;
    void* p = replyMem(v.line, (size_t)cap * sizeof(ReplyLine));
    if (!p) return false;
    v.line = (ReplyLine*)p;
    v.lineCap = cap;
  }
  v.line[v.lines++] = ReplyLine{start, (uint16_t)(len > 0xFFFF ? 0xFFFF : len), (uint8_t)indent};
  return true;
}

// One paragraph, text[p, e), into lines of at most v.per characters, broken
// at spaces where it can be. An empty one is one blank line. One that starts
// with spaces (indented code) goes on under its own indentation, up to half
// a line of it.
static inline bool replyWrapPara(ReplyView& v, uint32_t p, uint32_t e) {
  if (p == e) return replyPush(v, p, 0);
  const char* t = v.text;
  uint32_t lead = p;
  while (lead < e && t[lead] == ' ') lead++;
  const int hang = (int)(lead - p) < v.per / 2 ? (int)(lead - p) : v.per / 2;
  uint32_t s = p;
  int indent = 0;
  while (s < e) {
    uint32_t q = s, space = 0;
    bool spaced = false;
    for (int k = indent; q < e && k < v.per; k++) {
      if (t[q] == ' ' && q >= lead) { space = q; spaced = true; }   // not in the indentation
      q++;
      while (q < e && ((unsigned char)t[q] & 0xC0) == 0x80) q++;   // the rest of the character
    }
    uint32_t end = q;
    if (q < e && t[q] != ' ' && spaced && space > s) end = space;   // a word goes on: break before it
    if (!replyPush(v, s, end - s, indent)) return false;
    s = end;
    while (s < e && t[s] == ' ') s++;
    indent = hang;
  }
  return true;
}

// Wraps the paragraphs that have come in whole (all: the rest too).
static inline void replyWrap(ReplyView& v, bool all) {
  uint32_t p = v.wrapped;
  while (p < v.len) {
    const char* nl = (const char*)memchr(v.text + p, '\n', v.len - p);
    if (!nl && !all) break;
    const uint32_t e = nl ? (uint32_t)(nl - v.text) : v.len;
    if (!replyWrapPara(v, p, e)) { v.state = ReplyState::TooLong; break; }
    p = nl ? e + 1 : e;
  }
  v.wrapped = p;
}

// A ReplyPage from the deck. It sets `want` to the next offset to ask for,
// or -1 when there is nothing more to ask.
static inline void replyAccept(ReplyView& v, const char* agent, uint32_t offset, uint32_t total, int64_t atMs,
                               const char* text, size_t n) {
  if (v.state != ReplyState::Loading || strcmp(agent, v.agent)) return;   // not what this page waits for
  v.seq = 0;
  v.want = -1;
  if (v.len && (atMs != v.atMs || total != v.total)) {   // a newer reply: start over
    v.len = v.wrapped = 0;
    v.lines = 0;
    v.scroll = v.velocity = 0;
    v.flinging = false;
    if (offset) { v.want = 0; return; }
  }
  if (offset != v.len) {   // not the page asked for: ask again, a few times
    if (++v.retries > 3) v.state = ReplyState::Failed;
    else v.want = (int32_t)v.len;
    return;
  }
  if (total > kReplyMaxBytes) { v.state = ReplyState::TooLong; return; }
  if (v.cap < total + 1) {
    void* p = replyMem(v.text, total + 1);
    if (!p) { v.state = ReplyState::TooLong; return; }
    v.text = (char*)p;
    v.cap = total + 1;
  }
  if (n > total - v.len) n = total - v.len;
  memcpy(v.text + v.len, text, n);
  v.len += (uint32_t)n;
  v.text[v.len] = '\0';
  v.total = total;
  v.atMs = atMs;
  const bool done = v.len >= total;
  replyWrap(v, done);
  if (v.state != ReplyState::Loading) return;
  if (done) v.state = ReplyState::Done;
  else if (!n) v.state = ReplyState::Failed;   // an empty page short of the end: it won't come
  else v.want = (int32_t)v.len;
}

// The deck's Result for the GetReply on its way: it has no answer yet (204),
// or couldn't send it.
static inline void replyResult(ReplyView& v, uint32_t code) {
  v.seq = 0;
  v.want = -1;
  if (v.state == ReplyState::Loading) v.state = code == 204 ? ReplyState::None : ReplyState::Failed;
}

// A page that hasn't come in this long isn't coming (the link dropped it).
constexpr uint32_t kReplyWaitMs = 8000;

static inline bool replyTimedOut(ReplyView& v, uint32_t ms) {
  if (v.state != ReplyState::Loading || v.want >= 0 || ms - v.askedMs < kReplyWaitMs) return false;
  replyResult(v, 504);
  return true;
}

// The rows the page scrolls: the lines, and one for what it says at the end
// ("loading…", "no answer yet") unless the whole reply is there.
static inline int replyRows(const ReplyView& v) {
  return v.lines + (v.state == ReplyState::Done && v.lines ? 0 : 1);
}

static inline float replyMaxScroll(const ReplyView& v, int lineH, int viewH) {
  const int m = replyRows(v) * lineH - viewH;
  return m > 0 ? (float)m : 0.f;
}

static inline float replyClamp(float s, float max) { return s < 0 ? 0 : s > max ? max : s; }

// The finger: down (a glide stops where it is), moving (the text follows it
// once it has gone `slop` pixels up or down), up (moving fast, it glides on).
static inline void replyDown(ReplyView& v, int y, uint32_t ms) {
  v.following = v.flinging = false;
  v.velocity = 0;
  v.y0 = v.lastY = y;
  v.lastMs = ms;
}

// Returns whether the text follows the finger.
static inline bool replyMove(ReplyView& v, int y, uint32_t ms, int slop, float maxScroll) {
  if (!v.following) {
    if (abs(y - v.y0) <= slop) return false;
    v.following = true;
    v.y0 = v.lastY = y;
    v.scroll0 = v.scroll;
    v.lastMs = ms;
    return true;
  }
  v.scroll = replyClamp(v.scroll0 - (float)(y - v.y0), maxScroll);
  const uint32_t dt = ms - v.lastMs;
  if (dt) {
    const float now = (float)(v.lastY - y) / (float)dt;   // px per ms, down the text
    v.velocity = v.velocity * 0.5f + now * 0.5f;
    v.lastY = y;
    v.lastMs = ms;
  }
  return true;
}

// Returns whether the finger was moving the text (then it was no tap).
static inline bool replyUp(ReplyView& v, uint32_t ms) {
  if (!v.following) return false;
  v.following = false;
  if (ms - v.lastMs > 80) v.velocity = 0;   // it stopped before it let go
  v.flinging = fabsf(v.velocity) > 0.05f;
  v.lastMs = ms;
  return true;
}

// The glide; true while it moves.
static inline bool replyTick(ReplyView& v, uint32_t ms, float maxScroll) {
  if (!v.flinging) {
    if (!v.following) v.scroll = replyClamp(v.scroll, maxScroll);
    return false;
  }
  uint32_t dt = ms - v.lastMs;
  if (dt > 50) dt = 50;
  v.lastMs = ms;
  v.scroll += v.velocity * (float)dt;
  v.velocity *= 1.f - 0.004f * (float)dt;
  if (v.scroll <= 0 || v.scroll >= maxScroll || fabsf(v.velocity) < 0.02f) {
    v.scroll = replyClamp(v.scroll, maxScroll);
    v.flinging = false;
    v.velocity = 0;
  }
  return v.flinging;
}
