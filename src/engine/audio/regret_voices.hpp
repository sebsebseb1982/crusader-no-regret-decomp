#pragma once
// Port addition (@orig none): voice lines the game never had, cut from its own
// computer voice. No Regret's voice names the menu ("Main Menu", COMP53) and the
// options screen ("Options menu", COMP54); the port's enhancements window gets
// "Enhancements" the same way, built from five pieces of the English SOUND.FLX:
//
//   "En"    COMP18 (0x17E)  "Warning. Entering high radiation area."  1.12 .. 1.31 s
//   "h"     COMP31 (0x18B)  "The alarm has been activated."           0.76 .. 0.82 s
//   "ance"  COMP14 (0x17A)  "Lunar Defense Battery Active"            0.65 .. 0.95 s
//   "men"   COMP54 (0x1A2)  "Options menu"                            0.67 .. 0.90 s
//   "ts"    COMP05 (0x171)  "Five minutes to self-destruction."       1.03 .. 1.21 s
//
// The pieces were chosen so that the pitch runs on as in "Options menu": "En"
// rises from 212 to 245 Hz, "ance" falls from 239 to 145 Hz and "men" goes on
// from 162 to 143 Hz. Each cut moves to the quietest sample within 10 ms; each
// piece is brought to the loudness of "Main Menu" (times a gain) and joined to
// the previous one by a 10 ms cross-fade.
//
// Nothing is built unless the five sources and "Main Menu" are those of the
// English No Regret 1.06 (length and FNV-1a of their samples): the German data
// has its own voice, No Remorse none.

#include "core/sound_flex.hpp"

#include <cstdint>
#include <vector>

namespace crusader {

constexpr std::uint16_t kRegretVoiceRate = 11025;

// Signed 8-bit mono samples at kRegretVoiceRate, empty when the data does not match.
std::vector<std::int8_t> enhancements_voice_pcm(const SoundFlex& flex);

}  // namespace crusader
