#pragma once
// What a board may do and what it asks the deck for, shared by every touch
// layout (square and round).
#include <stdint.h>
#include <stdio.h>

#include "deck_link.h"
#include "model.h"

// What the board may do (Welcome.scope).
enum class DeckScope : uint8_t { View, Act, Admin };

static inline bool canAct(DeckScope s) { return s != DeckScope::View; }

// What the board should send.
enum class DeckCmd : uint8_t { None, Answer, Focus, Interrupt, Dismiss, Resume, Hatch, TalkStart, TalkStop, TalkEnter };

// Whether this firmware's Deck Link can ask the deck to hatch a ready egg
// (HatchPet, Frame field 70): the generated code names its tag once
// link.proto has it.
#ifdef agentsdeck_link_v1_Frame_hatch_pet_tag
constexpr bool kCanHatch = true;
#else
constexpr bool kCanHatch = false;
#endif

// Whether this firmware's Deck Link can talk to agents through the Mac's
// dictation app (Dictate, Frame field 73).
#ifdef agentsdeck_link_v1_Frame_dictate_tag
constexpr bool kCanDictate = true;
#else
constexpr bool kCanDictate = false;
#endif

// Whether this firmware's Deck Link can ask for an agent's whole last answer
// (GetReply, Frame field 74).
#ifdef agentsdeck_link_v1_Frame_get_reply_tag
constexpr bool kCanReply = true;
#else
constexpr bool kCanReply = false;
#endif

// "send" stays offered this long after you stop talking.
constexpr uint32_t kEnterOfferMs = 30000;

struct DeckCommand {
  DeckCmd cmd = DeckCmd::None;
  char agent[12] = "", prompt[16] = "", key[8] = "";
};

static inline DeckCommand commandFor(DeckCmd cmd, const Agent& a) {
  DeckCommand c;
  c.cmd = cmd;
  snprintf(c.agent, sizeof c.agent, "%s", a.id);
  return c;
}

// Stop (Dismiss) fires after the button is held this long.
constexpr uint32_t kStopHoldMs = 1000;
