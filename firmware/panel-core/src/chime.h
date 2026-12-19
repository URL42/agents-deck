#pragma once
// When the board plays a sound (a board with a speaker: GridBoard.chime).
// Three sounds, most important last:
//
//   Done   an agent turned idle with an answer you haven't seen (from any other
//          state, so a turn too quick to show as running counts), unless its
//          card or reading page is open: you're looking at it
//   Error  an agent went into the error state
//   Ask    an agent started waiting on you (a question, a permission prompt)
//
// Only changes seen while the board is connected count: the first look after
// chimeReset() (boot, a new link, the link back after a drop) just notes how
// things are. Changes close together make one sound, the most important: a
// change waits kChimeGatherMs for others, and sounds are kChimeGapMs apart.
// An agent that leaves and comes back (the magic trick gives agents back; a
// busy deck pushes some past the board's kMaxAgents) is remembered as it was:
// its old question is no news. kChimeMemory agents are remembered, the ones
// on the board first, then the ones gone most recently.
//
// No display, no Arduino, no heap: host-tested in tests/test_chime.cpp.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "model.h"

enum class Chime : uint8_t { None, Done, Error, Ask };

constexpr uint32_t kChimeGatherMs = 400;   // a change waits this long for others to join it
constexpr uint32_t kChimeGapMs = 1500;     // at least this long from one sound to the next
constexpr int kChimeMemory = kMaxAgents * 2;

struct ChimeWatch {
  struct Seen {
    char id[12];
    Status status;
    bool unseen;
  };
  Seen seen[kChimeMemory];
  Seen next[kChimeMemory];         // the next `seen`, while it is made
  int n = 0;
  bool primed = false;             // false: the next look only notes how things are
  Chime pending = Chime::None;
  uint32_t pendingAt = 0;          // when the pending sound was first wanted
  uint32_t playedAt = 0;
  bool played = false;             // a sound has played (playedAt means something)
};

static inline void chimeReset(ChimeWatch& w) {
  w.n = 0;
  w.primed = false;
  w.pending = Chime::None;
}

// Finished with an answer you haven't seen.
static inline bool chimeDone(Status s, bool unseen) { return s == Status::Idle && unseen; }

// Looks at the fleet after a change. `openId`: the agent whose card or
// reading page is open ("" or nullptr: none).
static inline void chimeSee(ChimeWatch& w, const Fleet& f, const char* openId, uint32_t ms) {
  Chime want = Chime::None;
  if (w.primed) {
    for (int i = 0; i < f.count; i++) {
      const Agent& a = f.agents[i];
      int j = -1;
      for (int k = 0; k < w.n; k++)
        if (strcmp(w.seen[k].id, a.id) == 0) { j = k; break; }
      const bool known = j >= 0;
      const Status was = known ? w.seen[j].status : Status::Unknown;
      Chime c = Chime::None;
      if (a.status == Status::Waiting && was != Status::Waiting) c = Chime::Ask;
      else if (a.status == Status::Error && was != Status::Error) c = Chime::Error;
      else if (known && chimeDone(a.status, a.unseen) && !chimeDone(was, w.seen[j].unseen) &&
               !(openId && openId[0] && strcmp(openId, a.id) == 0))
        c = Chime::Done;
      if (c > want) want = c;
    }
  }
  // Remember: the agents on the board as they are now, then the ones that left.
  int m = 0;
  for (int i = 0; i < f.count && m < kChimeMemory; i++) {
    ChimeWatch::Seen& s = w.next[m++];
    memcpy(s.id, f.agents[i].id, sizeof s.id);
    s.status = f.agents[i].status;
    s.unseen = f.agents[i].unseen;
  }
  for (int k = 0; k < w.n && m < kChimeMemory; k++) {
    bool here = false;
    for (int i = 0; i < f.count && !here; i++) here = strcmp(w.seen[k].id, f.agents[i].id) == 0;
    if (!here) w.next[m++] = w.seen[k];
  }
  memcpy(w.seen, w.next, sizeof(ChimeWatch::Seen) * (size_t)m);
  w.n = m;
  w.primed = true;
  if (want == Chime::None) return;
  if (w.pending == Chime::None) w.pendingAt = ms;
  if (want > w.pending) w.pending = want;
}

// The sound to play now, if any (then it is gone).
static inline Chime chimeTake(ChimeWatch& w, uint32_t ms) {
  if (w.pending == Chime::None) return Chime::None;
  if (ms - w.pendingAt < kChimeGatherMs) return Chime::None;
  if (w.played && ms - w.playedAt < kChimeGapMs) return Chime::None;
  const Chime c = w.pending;
  w.pending = Chime::None;
  w.playedAt = ms;
  w.played = true;
  return c;
}
