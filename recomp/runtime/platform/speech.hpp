// Text read aloud by the system's own voice, for a player who sees the
// screen badly: Windows' speech (SAPI), macOS' `say`, and on Linux
// speech-dispatcher's `spd-say`, which its screen reader brings along; on
// Android its text-to-speech (Voice.java), on iOS AVSpeechSynthesizer.
// Nothing is downloaded, and nothing is started before the first words.
// The words are spoken by a thread of their own: no call here waits.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace qilin::platform {

enum class Say : uint8_t {
    Now,    // what is being said stops for it
    After,  // it waits its turn
};
// `language` is an XC_LANGUAGE (1 English, 3 German, 4 French, 5 Spanish,
// 6 Italian): its voice is used where the system has one. `rate` is in
// percent of the voice's usual speed, 50-300.
void say(std::string text, Say how, uint32_t language, uint32_t rate);
void stop_saying();  // what is being said, and what waits
// Whether this system has a voice to read with (asked once, kept).
bool can_say();
// Whether the system says that a screen reader is running (Windows, Android's TalkBack, iOS's VoiceOver; elsewhere false).
bool screen_reader_runs();

// The text as SAPI takes it: in the language's voice, its own signs (&, <) as words of the text.
std::string speech_markup(std::string_view text, uint32_t language);
// SAPI's -10 to 10 for a rate in percent: 10 is three times as fast, -10 a third.
long speech_rate(uint32_t percent);

}  // namespace qilin::platform
