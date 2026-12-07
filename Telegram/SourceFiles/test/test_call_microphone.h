/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Usage and limits: docs/helpers/test_call_microphone.md.

namespace tgcalls {
struct GroupInstanceDescriptor;
} // namespace tgcalls

namespace Test {

// GroupCall::tryCreateController() passes the main group call engine's
// descriptor here on the main thread, before it creates the engine. While
// no tone is set it leaves the descriptor untouched, and the branch of this
// module without the harness defines it alone, empty.
void ApplyCallMicrophoneTone(tgcalls::GroupInstanceDescriptor &descriptor);

// Harness-only, deliberately left undefined in a build without the harness,
// like the installers in test_l10n_seams.h. Main thread, before the engine
// that should send the tone is created. |frequency| is in Hz, positive and
// below 24000, the Nyquist frequency of the 48 kHz source. Every main group
// call engine created afterwards - each renewal on a rejoin and each later
// call included - records 300 ms sine bursts at a quarter of full scale,
// 300 ms of silence apart, instead of its capture device, through the
// call's own mute, audio processing and encoder; its playout stays on the
// real device. 0, the initial value, gives engines created afterwards their
// capture device back. An engine already created keeps its source.
void SetCallMicrophoneTone(int frequency);

} // namespace Test
