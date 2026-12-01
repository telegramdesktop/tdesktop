# test_call_microphone

[Harness guide](../../README.md) · [Helper index](README.md)

Type: Reusable API.
Source contract: [test_call_microphone.h](../../test_call_microphone.h).

## Use when

A group call campaign needs a known sound from this process's microphone: a
far end that speaks while something else is measured, a participant whose
sound must reach the others again after each return, or two processes told
apart by frequency (for example 440 Hz in one and 660 Hz in the other).
`Test::SetCallMicrophoneTone(hz)` makes every main group call engine this
process creates afterwards record a tone instead of its capture device. It
works also on a host whose only capture device opens but delivers no
samples, where a seam that only replaces captured samples never runs.

The tone enters WebRTC where a capture device's samples enter, so the call's
mute, audio processing and encoder apply to it as to a microphone, and the
call's playout stays on the real output device.

Not a meter: measure what a receiver plays in the overlay, for example on
the descriptor's `onPlayoutFrame` in `GroupCall::tryCreateController()`.
Not for 1:1 calls, which keep their own creator in
`Call::createAndStartController()`, nor for the screen-share engine, which
keeps its loopback module in `GroupCall::tryCreateScreencast()`.

## Preconditions and limits

- **When.** On the main thread, in a stage after session readiness and
  before the join. The value is read when `GroupCall::tryCreateController()`
  builds an engine; voice chats, video chats, conferences and RTC live story
  hosts all create their main engine there. A change reaches only engines
  created afterwards: an engine already running keeps the source it was
  created with for its whole life. Setting a tone while joined takes effect
  at the next engine, such as the renewal on a rejoin.
- **Renewals.** After an RTC join answer `GroupCall::rejoin()` destroys the
  reference engine and creates a new one through `tryCreateController()`;
  earlier campaigns saw the Test DC report each member left once within
  about 12 s of its first join, so a call usually goes through one. The new
  engine records the same tone with no second call. Each engine gets its own
  capture module and capturer; nothing is shared between engines.
- **Signal.** 48 kHz mono, 10 ms parts of 480 samples, timed by WebRTC's
  `TestAudioDeviceModule` on its own task queue. 300 ms sine bursts at a
  quarter of full scale (a peak of about -12 dBFS) with 5 ms linear ramps,
  then 300 ms of zeros; the sine phase starts over with each burst.
  `frequency` is a positive number of Hz below 24000.
- **Send path.** The parts reach the voice engine's transport where device
  samples do, ahead of WebRTC's audio processing (echo cancellation, gain
  control, noise suppression and the high-pass filter, on by default for the
  main engine), the call's own noise suppression when it is on, and Opus.
  How the call's noise suppression (off by default,
  `Core::Settings::groupCallNoiseSuppression()`) treats the tone has not
  been measured.
- **Mute.** The ordinary call mute applies. The reference engine deactivates
  its sender, which stops the test module's recording while muted and
  starts it again on unmute. The legacy engine
  (`tdesktop_voip_legacy_calls`) stops sending.
- **Devices.** Recording goes to the test module only: the call's capture
  device is never opened, and choosing another input device mid-call
  restarts the test module's recording, so the tone goes on. Playout, the
  output device, volumes and everything else stay with the call's own
  OpenAL device.
- **Scope.** One value per process. In a two-process run each process sets
  its own.
- **Builds.** Debug, and Release configured with
  `TDESKTOP_RELEASE_TEST_HARNESS`; those configurations also give the
  `Telegram` target WebRTC's headers (`desktop-app::external_webrtc` in
  `Telegram/CMakeLists.txt`). Without the harness `ApplyCallMicrophoneTone`
  is empty and the setter does not exist.
- **Platforms.** The module has no platform branches. The tone needs a
  platform WebRTC's test audio device supports: Windows, macOS, Linux and
  FreeBSD (`AudioDeviceModuleImpl::CheckPlatform()` in tg_owt). Elsewhere,
  OpenBSD included, the engine keeps its capture device (see Readings and
  refusals). See Verification for what has been exercised.
- **Not established by the helper.** That anything is sent or heard: only a
  receiver's playout reading shows that.

## Minimal use

```cpp
void SetupScenario(not_null<Runner*> runner) {
	runner->onFinish([] { Test::SetCallMicrophoneTone(0); });
	runner->waitForSessionReady();
	runner->add({
		.name = u"call microphone: a 440 Hz tone for the call"_q,
		.run = [] { Test::SetCallMicrophoneTone(440); },
	});
	// ... join the voice chat, for example through
	// Core::App().calls().startOrJoinGroupCall(), then meter the other
	// account's tone in this process's playout ...
}
```

The assertion belongs to the receiving side: the other process's playout
meter must read 440 Hz above its control (the sender muted).

## Readings and refusals

`SetCallMicrophoneTone` returns nothing and refuses nothing. Its return only
establishes that the value is stored: the next main engine this process
creates is armed with it. It says nothing about whether an engine exists,
whether one was armed, or whether anything is sent.

Each armed engine writes one app log row, just before its
`Call Info: Creating group instance` row:

```
Test Info: Call microphone replaced by a <n> Hz tone.
```

A `Call Info: Creating group instance` without that row before it is an
engine on its capture device: the tone was set too late, or cleared.

When the call's own device module cannot be created, the armed creator
returns that failure unchanged. When WebRTC's test module cannot be created
or initialized, as on a platform it does not support, the armed creator
returns the call's own device unchanged, so that engine records from its
capture device, and writes one more row from the engine's thread:

```
Test Info: Call microphone tone unavailable, the capture device is kept.
```

## Lifetime and cleanup

The module keeps one process-wide integer. Each armed engine owns its test
module and capturer, released with the engine. Clear the value with
`Test::SetCallMicrophoneTone(0)` in a `Runner::onFinish` callback registered
during setup, so that engines created later in the same process use their
capture device again; an engine running at that moment keeps the tone until
it ends. No account, setting or device state is changed.

## Verification

Executed on 2026-12-01 in Run 1 of the consumer campaign of the task
`2026/11/30/synthesize-the-call-microphone-in-the-test-harness`: a Win32
Debug build with the reference group engine on the Windows host `pc-d`.
That task's record in the `ai-tdesktop` repository keeps the entry:
`work/test-overlay.patch`, the saved overlay, with the scenario
`test/test_scenario.cpp` and a one-call hook beside
`Test::ApplyCallMicrophoneTone()` in `GroupCall::tryCreateController()` that
meters each main engine's playout and capture; the campaign driver
`work/campaign/run.ps1` with `prepare_roots.py` and `analyze.py`; and the
run record `work/test.md`. `TDESKTOP_TEST_CALLS_ROLE` chooses the scenario's
role, `id`, `g` or `p`, `TDESKTOP_TEST_CALLS_INDEX` its account index, and
the paired processes meet through files in the directory named by
`TDESKTOP_TEST_CALLS_COORD`.

- Focused command: with the overlay applied and built, two
  `workspace.py test-run` launches ([launch](../launch.md)) run at the same
  time. G runs `out/Debug/Telegram.exe`, P a copy of it, with its `modules`
  folder, in another folder. Each has its own `--run-dir` and its own
  `--portable-root`, a copy of the golden `test_TelegramForcePortable` that
  keeps one Test account, so no auth key is open in two processes:

  ```
  python .agents/skills/process-inbox/scripts/workspace.py test-run --exe out/Debug/Telegram.exe --portable-root <g-root> --run-dir <run>/g --env TDESKTOP_TEST_CALLS_ROLE=g --env TDESKTOP_TEST_CALLS_COORD=<run>/coord --env TDESKTOP_TEST_CALLS_INDEX=<g-index>
  python .agents/skills/process-inbox/scripts/workspace.py test-run --exe <peer>/Telegram.exe --portable-root <p-root> --run-dir <run>/p --env TDESKTOP_TEST_CALLS_ROLE=p --env TDESKTOP_TEST_CALLS_COORD=<run>/coord --env TDESKTOP_TEST_CALLS_INDEX=<p-index>
  ```

  The run's remaining options, such as the watchdog, are in that
  `work/test.md`.
- Tones: G, one Test account, set 440 Hz and P, another, 660 Hz, once each,
  before joining a voice chat of the golden's "calls-engine test"
  supergroup. On both engines of each process, the first and the one the
  product made after the sender's own leave
  (`Rejoin after got 'left' with my ssrc.`), each
  `Call Info: Creating group instance` row came after a
  `Test Info: Call microphone replaced by a <n> Hz tone.` row. In the
  receivers' playout, as medians over three seconds of per-second maxima of
  40 ms Goertzel windows, P read 440 Hz at -8.3 dBFS on G's first engine and
  at -28.8 dBFS after G's renewal, and G read 660 Hz at -6.5 dBFS and
  -5.3 dBFS; in each of these the other frequency's median was 37 dB or
  more lower.
- Mute, the negative control: while G was muted P read at most -103.1 dBFS
  at 440 Hz, and while P was muted G read -120.0 dBFS at 660 Hz; each
  sender's capture tap showed no parts while muted, as the reference engine
  stops recording. After unmuting P read 440 Hz at -10.3 dBFS and G 660 Hz
  at -10.4 dBFS again.
- Dead input: a read-only OpenAL probe held the host's only capture device,
  `Microphone (USB Camera)`, open and started for 79 s, across every
  measured window, and counted 0 samples.
- Conditions: the call's own noise suppression was off, its default;
  WebRTC's audio processing was on, as always. The Test DC's own `left` did
  not come within 20 s of joining, so each renewal followed the sender's own
  `phone.leaveGroupCall` with the returned updates applied, which runs the
  same rejoin path.
- Not covered: Linux, macOS, a Release build with the harness, the legacy
  engine (`tdesktop_voip_legacy_calls`), the call's noise suppression on,
  and 1:1 calls, which the helper does not wrap.

## Related guidance

[Runner stages and onFinish](test_runner.md);
[session gate](test_session_gate.md);
[account fixtures](../account-fixtures.md);
[launch](../launch.md);
[teardown](../teardown.md).
