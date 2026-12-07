# test_premium_hold

[Harness guide](../../README.md) · [Helper index](README.md)

Type: Reusable API, with its harness self-test.
Source contract: [test_premium_hold.h](../../test_premium_hold.h).

## Use when

A `-testagent` scenario tests a Premium gate and needs the account's own
Premium flag at a value it chooses: off on the golden Test account, which the
Test server serves as Premium today, on for an account served without it, or
a live change while the app runs. Hold the value with
`Test::HoldSelfPremium` and release it with `Test::ReleaseSelfPremium`, instead
of flipping `UserDataFlag::Premium` on `session->user()` in the overlay.

Do not re-pin the flag after the fact from a `flagsValue()` subscriber. Each
local change makes the client reload Premium-dependent data; the self-user
copies in those answers set the served bit back; the re-pin flips it again,
and that is one more round per round trip. In
`2026/11/27/make-auto-rewrite-a-premium-feature` (`work/test.md`, "Known
overlay side effects") that pin re-applied the flag 80 times in about 40 s.
The hold keeps the server's bit from being applied in the first place, so an
answer changes nothing and starts nothing.

It holds only the session's own user, and only locally. For another user's
Premium badge or a server decision that depends on real Premium, it is the
wrong tool (see "What it does not do" below).

## Preconditions and limits

Main thread only. One process has one hold, bound to one session at a time,
and its callers run serially; there is no nesting. The session must be alive
when `HoldSelfPremium` is called. Any session works; the usual one is the
primary window's Test session after the session gate
([test_session_gate](test_session_gate.md)).

**Where it acts.** `Data::Session::processUser()` builds the flags of every
incoming `MTPDuser`, min copies included, with `UserDataFlag::Premium` always
in its mask, and takes the bit from
`Test::IncomingUserPremium(result, data.is_premium())`. That entry point is
declared in `data_session.cpp` itself, so `data/` includes no `test/` header,
and defined in `test_premium_hold.cpp`; an ordinary Release build defines it
as `return served`. While a hold is set it answers the held bit for the bound
session's own `UserData` object, matched by object, not by id: the same
account in another session, and every other user, keep their served bit.
Every server copy of a user reaches that function: `processUsers()` of
answers and updates, `users.getFullUser` answers of
`ApiWrap::requestFullPeer()`, the `users` of `help.getPremiumPromo`,
`contacts.getBirthdays`, `messages.getDialogs` and history answers. Nothing
else writes the self user's Premium bit at runtime: the other user-flag
setters keep it, no production code adds or removes it locally, and
`Serialize::readPeer()` applies stored flags only to a peer that is not loaded
yet.

**Readers.** `Main::Session::premium()`, `Data::AmPremiumValue()` and every
`isPremium()` of the self user read the same flag, so the product reads the
held value at every gesture. There is no reader seam.

**What it does not do.** The server still knows the account's real status:
app config limits, the promo contents and any Premium-only request are
decided by it. A gesture whose outcome the server decides is not covered by
the hold, only what the client decides from the local flag.

## What a change sends

Each transition the hold or its release makes is one local
`UserData::addFlags()` or `removeFlags()`, which `Data::Flags` publishes once,
as it does a server change, and only when the bit differs: a hold or release
at the value already in force publishes nothing and sends nothing. The
existing subscribers then run their normal round, and these are the reads it
may contain:

- `Api::Premium` reloads: `help.getPremiumPromo` and the Premium stickers
  `messages.getStickers` (`reloadStickers()`), and on a change to Premium also
  the cloud set `messages.getStickers` (`reloadCloudSet()`). Each one is
  skipped while its own request is still outstanding, so a change can send
  fewer.
- `Window::SessionController::setupPremiumToast()`: `help.getConfig`, only
  once the self user is full-loaded and deduplicated by the config loader,
  and on a change to Premium the product's local success toast
  (`lng_premium_success`, "You've successfully subscribed to Telegram
  Premium!"), which sends nothing.
- The chats list top-bar suggestion: `contacts.getBirthdays` while the
  birthday suggestion is current and not yet answered that day.

Zero of each is valid. No subscriber writes to the server, and the helper
sends nothing itself. Under the hold the self copies in those answers are
held, so the change's own round is the only one.

## Minimal use

An overlay sketch against the real API; no translation unit compiles it. It
runs after the session gate and `waitForSessionReady()`:

```cpp
runner->add({
	.name = u"hold Premium off"_q,
	.run = [=] {
		const auto window = Core::App().activePrimaryWindow();
		const auto controller = window
			? window->sessionController()
			: nullptr;
		if (!controller) {
			Test::Fail(u"hold Premium off"_q, u"no session window"_q);
			return;
		}
		const auto session = &controller->session();
		Test::HoldSelfPremium(runner, session, false);
		Test::Check(
			!session->premium(),
			u"premium() reads the held value"_q,
			u"premium=%1"_q.arg(session->premium() ? 1 : 0));
	},
});
// ... the gestures that read Premium off ...
runner->addRecovery({
	.name = u"release the Premium hold"_q,
	.run = [=] {
		Test::ReleaseSelfPremium();
		const auto reading = Test::ReadSelfPremiumHold();
		Test::Note(u"premium hold: served=%1 restoring=%2"_q.arg(
			reading.served ? 1 : 0).arg(reading.restoring));
	},
});
```

A live change on the same session is another `HoldSelfPremium` call with the
other value: it keeps the reading and makes one change. Do not assert a
nonzero `restoring` unless the scenario makes sure a conflicting copy arrives;
see the self-test below.

## Readings and refusals

`ReadSelfPremiumHold()` returns `SelfPremiumHoldReading`:

| Field | Meaning |
| --- | --- |
| `held` | The held bit; empty when nothing is held. An engaged `false` is a hold. |
| `served` | The bit the server last served for the bound session's own user: its `premium()` at a fresh hold, then each incoming copy's bit. After the release, the bit the user was set back to. |
| `restoring` | The incoming copies during the hold whose bit differed from the held one and were kept from applying. |

A positive `restoring` is direct evidence that the hold met a conflicting
server copy and kept it out. Zero means none arrived, not that the hold
failed. After a release the reading keeps `served` and `restoring`, with
`held` empty, until the next fresh hold.

The rows, each a `NOTE:`:

| Row | When |
| --- | --- |
| `PREMIUM_HOLD: held premium=<0\|1> served=<0\|1> restoring=<n> fresh=<0\|1>` | Every hold; `fresh=1` when it bound the session and reset the reading. |
| `PREMIUM_HOLD: released served=<0\|1> restoring=<n> session=<live\|gone>` | A release; `gone` when the bound session was destroyed, so nothing was written. |
| `PREMIUM_HOLD: release skipped - not held` | A release with nothing held, such as the finish callback after an explicit release. |

There are no refusals: a hold and a release always act. A row is an
observation, never a PASS; the scenario's own checks decide.

## Lifetime and cleanup

The module owns its reading, a weak pointer to the bound session and one
finish registration, and nothing else: no subscription, timer or request. A
fresh hold - nothing held, or a hold bound to another or a destroyed session
- binds the session and, once per process, registers `ReleaseSelfPremium()`
with `Runner::onFinish`, so a stage timeout, the watchdog, a skip to the end
or a teardown never reached all release it before `Complete()`. The release
clears the hold and its binding first, so the next server copy applies again,
then sets the bound live session's own user to the last served bit: at most
one change. An explicit release followed by the finish callback makes no
second change; the callback writes the release-skipped row.

Release before holding on another session: a fresh hold there leaves the
first session's user at its held bit until that user's next server copy. A
destroyed bound session needs nothing restored.

Lasting side effects: none on the server. `Serialize::writePeer()` stores the
self user's flags, so a local self write during a hold can store the held bit
in the live portable copy; the next launch's first server copy of the self
user replaces it, and the golden copy is never touched. A change to Premium
shows the product's local success toast.

## Verification

`Test::AppendSelfPremiumHoldSelfTest(runner)` is the standing check. It needs
the golden Test account with Saved Messages and one ordinary private user
chat with nothing unread in its loaded main list, neither of them with a
manual unread mark when it is opened. Run it from a disposable
`test_scenario.cpp` overlay, inside its existing Debug/harness guard, with
`test/test_premium_hold.h`, `test/test_runner.h` and
`test/test_session_gate.h` included:

```cpp
void SetupScenario(not_null<Runner*> runner) {
	const auto selected = UseTestSession(runner);
	runner->waitEvent(u"launch_finished"_q);
	AppendSelfPremiumHoldSelfTest(runner);
	AppendTestSessionRestore(runner, selected);
}
```

Launch it with `workspace.py test-run --exe <out/Debug/Telegram.exe> --run-dir
<run dir> --env TDESKTOP_TEST_WATCHDOG=300 --deadline 420 --quiet 180`: the
startup, a strict chats-loaded wait of up to 120 s, the 60 s hold and the 20 s
release window exceed the default watchdog, and the chats-loaded wait is the
longest silent stretch.

**The self-test.** After `waitForSessionReady()` and
`waitForChatsLoadedStrict(120000)`, which waits out the main-list startup
without asking for another page, it binds the primary window's session, which
has to be the active Test one, and picks Saved Messages and the first loaded
main-list history of an ordinary user (no bot, no service or special user, not
deleted) with a known zero unread count, no unread mark, mentions or
reactions, and reads the active chat (or none) and the window state it found.
It then applies `KeepMainWindowNotMarkingRead`
([test_marking_read](test_marking_read.md)) once and waits, within
`kNotMarkingReadBound`, for `ReadMainWindowMarking` to satisfy `LeverHeld`.
A missing piece is one `fixture gate: premium hold self-test: ...` FAIL with
its reason, and every later stage of its `addGated` group is N/A: no hold, no
open. Then, in order:

1. it reads the served bit `b`, subscribes once to `Data::AmPremiumValue()`
   and records the initial value and every change as a bit string, notes the
   local time and holds `!b`; it checks the record started as `[b]`, that
   `premium()` reads `!b`, the record reads `[b,!b]` and the reading holds
   `!b` with `served=b`, all right after the call;
2. it opens Saved Messages, and about 30 s into the hold the other chat, each
   with `showPeerHistory(..., SectionShow(Way::ClearStack,
   anim::type::instant, anim::activation::background), ShowAtTheEndMsgId)`.
   Right before each dispatch it re-applies the lever, reads the target
   history's manual unread mark on the bound session: opening a marked
   history clears the mark and sends `messages.markDialogUnread`, and asks
   `Core::Application::windowForShowingHistory()` which window would show
   it: the product forwards an open to the chat's separate window, or to
   another window showing it, and activates that window even in the
   background. A marked target, a target another window would show or a
   lever that does not satisfy `LeverHeld` is one
   `fixture gate: premium hold self-test: <chat> has no manual unread mark
   ...` FAIL; that chat is not opened, the later stages of the group are N/A
   and the hold's finish release ends the hold. For each open it checks
   `premium()` reads `!b` at the dispatch, that the chat becomes the active
   one with `premium()` still `!b`, and that the window is still minimized
   and not marking read. Before the second open, only when no
   conflicting copy was counted yet, it sends one
   `session->api().requestFullPeer(session->user())`, a `users.getFullUser`
   read whose answer carries the self user, and notes its local time;
   otherwise it notes that none was sent;
3. at 60 s or later it checks the elapsed time, that `premium()` and the
   reading still hold `!b`, the record still reads `[b,!b]`, `restoring` is
   at least 1 and the last served bit is `b`; it notes the local time,
   releases, and checks right after the call that nothing is held, `premium()`
   reads `b` and the record reads `[b,!b,b]`;
4. after a 20 s release window it checks `premium()` and the record again and
   notes the local time and the final reading;
5. a `Runner::addRecovery` stage, so it also runs after a fixture-gate FAIL
   once the lever was applied, restores what it found. It first re-applies
   the lever, since the window can have been shown meanwhile, from the tray
   for one, and navigates only when that reading satisfies `LeverHeld`.
   It then leaves the self-test's chat for the chat found, or for the empty
   view when none was open; a found chat that has a manual unread mark by
   then, or that another window would show, is not opened, the empty view
   is shown instead and a note says so. It then reads the bound window's
   active chat: a return that did not happen is noted and the empty view is
   shown instead. Only once that chat or the empty view is confirmed, with
   the window's marking reading taken right then still satisfying
   `LeverHeld`, does it set the window state found (without
   `Qt::WindowActive`) and, after a 1.5 s settle within a 6 s bound, check
   the active chat and the window state. Otherwise the chat check FAILs
   with that reading, and the window state is left as it is.

A stage timeout or the watchdog ends the run before that stage, and the
window then stays minimized until the process quits. The self-test's
`onFinish` callback ends its subscription; the hold's own finish release then
writes the release-skipped row, or ends a hold a refusal left in force. Every
Check prints what it read: bits, counts, elapsed milliseconds, peer ids and
window states, never a name or a message text. The deciding evidence is all
of them passing with `SCENARIO_RESULT: PASS`; a fixture-gate FAIL, a stage
timeout or an N/A deciding stage leaves the run undecided, never passed.

**The network round.** `-testagent` writes the MTP log: the launch's
`DebugLogs/mtp_HH_MM.txt` parts in the portable working directory
(`out/Debug/TelegramForcePortable/` for a default `test-run`), selected by
quarter-hour, first-line day and this launch's
`NEW LOGGING INSTANCE STARTED!!!` block, never by file time (see the
transmission audit in [test_fixture_fence](test_fixture_fence.md#preconditions-and-limits)
and `Test::SelectThisLaunchLogs()` in [test_secrecy_scan](test_secrecy_scan.md)).
Match each method in a `Send:` dump to its `msg_id`, follow a request across a
resend through its `[rN] msg_id` rows, and match each `Recv:` `rpc_result` to
its send by `req_msg_id`; keep to the Test transport, named in the packet
trailer such as `dc:test_2`, because the outer `2_main` label also occurs for
Production. Assign first sends to the windows the notes' local times mark:
startup, hold, release. For each transition allow at most one
`help.getPremiumPromo`, one Premium stickers and, only on a change to Premium,
one cloud set `messages.getStickers` (the dump's `emoticon:` field tells them
apart), one `help.getConfig` and one `contacts.getBirthdays`, and none of them
answered `FLOOD_WAIT_*`. Chats-list pages (`messages.getDialogs` with a
`folder_id` and an advancing `offset_date`) come from
`ApiWrap::requestMoreDialogsIfNeeded()`, not from a change; the chat opens
and the restoration send the product's own reads for those chats, and a
`messages.markDialogUnread` or `messages.readHistory` among them is a write.
Print only times, ids, method names and answer types from those dumps: they
carry chat names and message texts.

**The negative control** is proposed, not executed: making
`Test::IncomingUserPremium()` return `served` in the harness branch lets the
first conflicting copy undo the hold, so the record gains an early `b`,
`premium()` reads `b` at a later open and that change starts a second round.
It is not run, to spare the shared account that round. The measured negative
is the re-pin's launch cited under "Use when". The executed results of the
self-test are in
`2026/11/28/hold-the-self-users-premium-flag-in-a-scenario-without-a-reload-loop`,
`work/test.md`.

## Related guidance

[Runner, `addGated` and `onFinish`](test_runner.md);
[Test-session helper](test_session_gate.md);
[marking read](test_marking_read.md);
[popup hold](test_popup_hold.md), the same seam and finish-release shape;
[launch-log selection](test_secrecy_scan.md);
[failure diagnosis](../diagnostics.md).
