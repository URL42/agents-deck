// chime.h: when the board plays a sound. Nothing for how things were when it
// connected; Ask, Error and Done on the changes after; a burst folds into the
// most important one; nothing too soon after the last sound. chime_synth.h:
// each sound's length, its peak, and silence at both ends.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "chime.h"
#include "chime_synth.h"

static Fleet fleet;

static Agent& put(const char* id, Status s, bool unseen = false) {
  for (int i = 0; i < fleet.count; i++)
    if (strcmp(fleet.agents[i].id, id) == 0) {
      fleet.agents[i].status = s;
      fleet.agents[i].unseen = unseen;
      return fleet.agents[i];
    }
  Agent& a = fleet.agents[fleet.count++];
  memset(&a, 0, sizeof a);
  snprintf(a.id, sizeof a.id, "%s", id);
  a.status = s;
  a.unseen = unseen;
  return a;
}

// What plays once the changes are gathered (and the gap since the last sound is over).
static Chime settle(ChimeWatch& w, uint32_t& ms) {
  ms += kChimeGapMs;
  return chimeTake(w, ms);
}

int main() {
  static ChimeWatch w;
  uint32_t ms = 1000;

  // ---- the first look only notes how things are: a waiting agent from before is no news
  put("a1", Status::Waiting);
  put("a2", Status::Idle, true);
  put("a3", Status::Error);
  put("a4", Status::Running);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::None);

  // ---- an agent finishes with an answer you haven't seen: Done, once gathered
  put("a4", Status::Idle, true);
  chimeSee(w, fleet, "", ms);
  assert(chimeTake(w, ms) == Chime::None);                       // still gathering
  assert(chimeTake(w, ms + kChimeGatherMs - 1) == Chime::None);
  assert(chimeTake(w, ms + kChimeGatherMs) == Chime::Done);
  assert(chimeTake(w, ms + kChimeGatherMs + 1) == Chime::None);  // gone once taken
  ms += kChimeGatherMs;
  // Seeing the same thing again is no news.
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::None);

  // ---- Done not for the agent you're looking at
  put("a4", Status::Running);
  chimeSee(w, fleet, "", ms);
  put("a4", Status::Idle, true);
  chimeSee(w, fleet, "a4", ms);
  assert(settle(w, ms) == Chime::None);
  // …nor for an answer you've seen
  put("a4", Status::Running);
  chimeSee(w, fleet, "", ms);
  put("a4", Status::Idle, false);
  chimeSee(w, fleet, nullptr, ms);
  assert(settle(w, ms) == Chime::None);
  // …nor for a new agent that turns up already finished
  put("n1", Status::Idle, true);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::None);

  // ---- Ask: a status change into waiting, and a new agent that is waiting
  put("a4", Status::Waiting);
  chimeSee(w, fleet, "a4", ms);                                  // even when its card is open
  assert(settle(w, ms) == Chime::Ask);
  put("n2", Status::Waiting);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::Ask);

  // ---- Error
  put("a4", Status::Error);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::Error);

  // ---- a burst: several changes close together make one sound, the most important
  put("a4", Status::Running);
  put("n2", Status::Running);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::None);
  put("a4", Status::Idle, true);                                 // Done…
  chimeSee(w, fleet, "", ms);
  put("n2", Status::Waiting);                                    // …then Ask 100 ms later
  chimeSee(w, fleet, "", ms + 100);
  assert(chimeTake(w, ms + kChimeGatherMs - 1) == Chime::None);  // the gathering runs from the first change
  assert(chimeTake(w, ms + kChimeGatherMs) == Chime::Ask);
  ms += kChimeGatherMs;

  // ---- sounds are kChimeGapMs apart: a change right after a sound waits for the gap
  put("n2", Status::Running);
  chimeSee(w, fleet, "", ms);
  put("n2", Status::Idle, true);
  chimeSee(w, fleet, "", ms + 10);
  assert(chimeTake(w, ms + kChimeGatherMs + 10) == Chime::None);   // gathered, but too soon after the Ask
  assert(chimeTake(w, ms + kChimeGapMs) == Chime::Done);
  ms += kChimeGapMs;

  // ---- after a reset (the link came back) the first look is quiet again, and a pending sound is dropped
  put("a4", Status::Running);
  chimeSee(w, fleet, "", ms);
  put("a4", Status::Waiting);
  chimeSee(w, fleet, "", ms);                                    // pending Ask…
  chimeReset(w);                                                 // …the link went down
  put("a1", Status::Running);
  put("a3", Status::Waiting);                                    // changed while away
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::None);
  put("a1", Status::Waiting);                                    // a change seen while connected
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::Ask);

  // ---- an agent that leaves and comes back as it was is no news (the magic
  // trick gives agents back); one that comes back changed is
  {
    const Fleet before = fleet;                                  // a1 and a3 waiting, a4 running…
    fleet.count = 0;
    put("z9", Status::Running);
    chimeSee(w, fleet, "", ms);                                  // taken away
    assert(settle(w, ms) == Chime::None);
    fleet = before;
    chimeSee(w, fleet, "", ms);                                  // given back: still waiting, no news
    assert(settle(w, ms) == Chime::None);
    fleet.count = 0;
    put("a1", Status::Running);
    chimeSee(w, fleet, "", ms);
    put("a3", Status::Error);                                    // back, now in error
    chimeSee(w, fleet, "", ms);
    assert(settle(w, ms) == Chime::Error);
  }
  // A new agent's question is news.
  put("q7", Status::Waiting);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::Ask);

  // ---- Done from any state into idle with an unseen answer (a turn too quick to show as running)
  put("q7", Status::Idle, true);
  chimeSee(w, fleet, "", ms);
  assert(settle(w, ms) == Chime::Done);

  // ---- the memory is bounded: many agents passing through don't overflow it
  for (int r = 0; r < 5; r++) {
    fleet.count = 0;
    for (int i = 0; i < kMaxAgents; i++) {
      char id[12];
      snprintf(id, sizeof id, "r%d-%d", r, i);
      put(id, Status::Idle);
    }
    chimeSee(w, fleet, "", ms);
    assert(w.n <= kChimeMemory);
  }
  assert(settle(w, ms) == Chime::None);

  // ---- millis() wrapping round doesn't stop the sounds
  ms = 0xFFFFFFFFu - 100;
  put("a1", Status::Waiting);
  chimeSee(w, fleet, "", ms);
  assert(chimeTake(w, ms + kChimeGapMs) == Chime::Ask);          // wraps past 0

  // ---- the sounds
  {
    static int16_t pcm[16000];
    const Chime kinds[] = {Chime::Ask, Chime::Done, Chime::Error};
    for (Chime k : kinds) {
      const uint32_t want = chimeFrames(k, 16000);
      assert(want >= 16000 / 2 && want <= 16000);                  // half a second to a second
      const uint32_t n = chimeRender(k, 16000, pcm, 16000, 0.7f);
      assert(n == want);
      int peak = 0;
      for (uint32_t i = 0; i < n; i++) peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
      assert(abs(peak - (int)(0.7f * 32767)) <= 1);                  // its loudest sample at the gain asked
      assert(abs(pcm[0]) < 200);                                     // starts near silence (the attack)…
      assert(pcm[n - 1] == 0);                                       // …and ends at it (the fade)
    }
    // Full gain doesn't wrap round.
    const uint32_t n = chimeRender(Chime::Error, 16000, pcm, 16000, 1.f);
    int peak = 0;
    for (uint32_t i = 0; i < n; i++) peak = abs(pcm[i]) > peak ? abs(pcm[i]) : peak;
    assert(peak >= 32766);
    // Cut short to the room there is, still ending at silence; and None is nothing.
    assert(chimeRender(Chime::Ask, 16000, pcm, 1000, 0.7f) == 1000 && pcm[999] == 0);
    assert(chimeRender(Chime::None, 16000, pcm, 16000, 0.7f) == 0);
  }

  printf("chime: ok\n");
  return 0;
}
