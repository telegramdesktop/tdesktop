# test_session_end

[Harness guide](../../README.md) · [Helper index](README.md)

Type: Reusable API.
Source contract: [test_session_end.h](../../test_session_end.h).

## Use when

A scenario has to end the authorized Test session in process with its keys
kept, for example to free a session while a save dialog or a queued callback
still refers to it. `Test::EndSessionKeepingKeys(account)` is the only way to
do that: never call `logOut()`, `forcedLogOut()` or a key reset, and never
add an overlay seam that reaches the private
`Main::Account::destroySession()` another way. Without this guard the
account's window shows the intro, whose QR step sends `auth.exportLoginToken`
on the still-authorized key; the Test server answers `AUTH_RESTART` and the
shared golden Test account is logged out of every checkout that holds that
key. [Account fixtures](../account-fixtures.md#ending-a-test-session-in-process)
has the hazard, the next-launch proof and the stop rule every such run
follows.

A scenario that only needs another account's window or controller does not
end a session: use [test_session_gate](test_session_gate.md) or
[test_controller_ready](test_controller_ready.md).

## Preconditions and limits

- Debug or release-harness build, launched with `-testagent`, main thread.
  One end per process: a call after a successful one refuses.
- The runner's default [session gate](test_session_gate.md) has accepted
  the authorized Test account as active and primary. Do not use
  `UseTestSession` in such a run, and switch no account after the end:
  `Main::Domain::activate()` would drop the ended account from the saved
  account list. Set or clear no passcode lock after the end either:
  `MainWindow::clearPasscodeLock()` expects a main or intro widget, and the
  blocked window has neither.
- The account has a session and is not logging out; its `MTP::Instance` is in
  Test mode with a persistent key for its main DC.
- The four product calls are permanent and need no overlay hunk:
  `Main::Account::start()` publishes the private
  `destroySession(DestroyReason::Quitting)` through `PublishSessionEnder()`,
  which flushes the session's settings and pending search suggestions before
  it frees the session, as the account's destructor does; the null-session
  handler of `Main::Domain::watchSession()` returns first through
  `KeepAccountAfterSessionEnd()`; `Storage::Account::writeMtpData()` returns
  first through `KeepAuthorizationAfterSessionEnd()`; and
  `MainWindow::setupIntro()` returns first through
  `BlockIntroAfterSessionEnd()`, which hides the layer and clears the
  window's widgets as the intro path does. That window keeps an empty body.
- The hold is `Test::HoldInstanceUntilExit()` in
  [test_l10n_seams](test_l10n_seams.md): `Test::HoldRequest()`, the first
  statement of `MTP::details::Session::sendPrepared()`, takes every request
  of the armed instance, new requests and every `MTP::Instance::Private`
  resend, before an installed holder is asked; `Test::SendingScope`, which
  `MTP::details::SessionPrivate::tryToSend()` keeps for its whole call,
  keeps every session of that instance from writing anything: a request
  queued before the cut, a resend, a ping, an ack and the temporary key's
  bind all stay unsent. The arming refuses while any session's
  `tryToSend()` is still running, so no write begun before the cut ends
  after it.
- A request to a DC that has no session yet starts that DC's connection
  before the hold takes it, and on a DC without a persistent key that
  creates one in an unencrypted exchange the hold does not cover. The
  account's saved authorization is not rewritten for it (`writeMtpData()`
  is skipped from the end on), but the new key is a connection the run did
  not need. Send every deliberate request to the keyed main DC, and keep
  the run off media of other DCs.
- After the end the session, its `Window::SessionController`s and everything
  they own are freed: keep no pointer into them. The account, its
  `MTP::Instance` and its primary window remain. Every separate window of
  the account closes itself on the session change, which destroys its
  `Window::Controller` and `MainWindow`: look such a window up again after
  the end, or keep it only in a `QPointer` and check it.

## Minimal use

After the gate and the run's pre-end readings (for example a real self
lookup answered for the expected user):

```cpp
const auto end = [=] {
	if (state->ended) {
		return;
	}
	// The default session gate proved active() is the Test account.
	const auto account = &Core::App().domain().active();
	state->ended = Test::EndSessionKeepingKeys(account);
	if (state->ended) {
		// A post-end challenge: its id must appear in a held row.
		const auto challenge = account->mtp().send(
			MTPhelp_GetNearestDc());
		Test::Note(u"end: challenge request=%1"_q.arg(challenge));
	}
};
runner->add({
	.name = u"end: the Test session in process, keys kept"_q,
	.run = end,
});
runner->add({
	.name = u"end: retried after a refusal, then checked"_q,
	.run = [=] {
		end();
		Test::Check(
			state->ended,
			u"end: the Test session ended behind the guard"_q,
			u"see the session-end notes"_q);
	},
});
```

After an `a send is in progress` refusal the session is still live, so the
second stage, on a later event-loop turn, tries the end again. Gate every
later stage that needs the end on `state->ended` with `Runner::addGated`.
Nothing goes in `Runner::onFinish`.

## Readings and refusals

`EndSessionKeepingKeys()` returns true when this call ended the session.
False means only that this call ended no session: it armed nothing, and a
call after a successful end or on an account without a session finds no
live session either. False is never a pass. Rows in `test_log.txt`, in the order
of a successful end:

```
NOTE: session-end: held request=<id> time=<hh:mm:ss.zzz>
NOTE: session-end: hold armed main_dc=<dc> control request=<id>
NOTE: session-end: ending the session, keys kept
NOTE: session-end: domain keeps the ended account: no account activated in its windows, no account list change
NOTE: session-end: intro blocked count=<n>: MainWindow::setupIntro() returned before constructing Intro::Widget for the ended account
NOTE: session-end: ended sessionExists=0 introBlocks=<n>
```

The first held row is the arming's `help.getNearestDc` control, whose id
the armed row repeats; every later request of the instance, through quit,
writes one more held row. Each key or main DC change of the instance after
the end writes
`NOTE: session-end: saved authorization kept: writeMtpData() skipped for the ended account`
instead of a `Keys written` debug-log line. A refusal writes one of

```
NOTE: session-end: hold refused: <an instance is already held | the instance is not in Test mode | no persistent key for main DC <dc> | a send is in progress | control request=<id> not taken, last held=<id>>
NOTE: session-end: refused, nothing ended: <reason>
```

`a send is in progress` means a session's `tryToSend()`, of any instance,
was running when the hold was set: the hold is undone, nothing was cut and
the session stays live, so the scenario tries the end again from a later
stage. Once the hold is set with no `tryToSend()` running, the app and debug
logs get one cut line, `Test Info: Session end cut, every request of the
Test instance is held from here until exit.` From the cut on the instance's
sessions write nothing, so the MTP log has no Test-DC `Send:` after it: any
one fails the guard. Join each, the messages inside a container included,
to the MTP log's `[r<id>] msg_id` mappings and report whether it carried an
API request or only a ping, an ack or a temporary-key bind. A request
admitted before the cut does not explain a send after it, and its old id
alone proves nothing. Held requests never reach the MTP log, so the held
rows are their only record.

The rows prove the end, the domain and window paths and the hold in this
process. They do not prove the account is still authorized: only the next
launch's first Test-DC answers and a server self lookup do
([account fixtures](../account-fixtures.md#ending-a-test-session-in-process)).

## Lifetime and cleanup

There is nothing to release and no `Runner::onFinish` work. Once the end
succeeds the hold, the domain and storage checks and the intro block stay
in force until the process exits, through the scenario's finish and quit;
no call clears them. Held requests are never answered, and their callbacks
stay registered until exit; the ended account has no session, so they never
delay quit.
`SetRequestHolder()` keeps working for other instances: a fixture fence or
another holder installed there still decides their requests, and clearing it
at finish leaves the hold alone.

The end flushes the session's pending settings and search suggestions to
the live copy, as every quit does. It logs nothing out, changes no key and
writes no account list, and from then on the account's saved authorization
is never rewritten; the next launch starts from the saved authorized
account.

## Verification

No self-test: the only real check ends the session of the shared Test
account. Proposed for the module, not yet executed when it was written: an
`end` launch that passes a real self lookup, ends the session, reads the
held control, the blocked intro, no `Intro::Widget` in the primary window
and a held post-end challenge, shows that a read-only request queued with a
send delay (`msCanWait`) right before the end never reaches a `Send:`, also
when the end overlaps a session's running `tryToSend()` (the end refuses
with `a send is in progress`, or the read stays unsent after it), and
audits every Test-DC `Send:` after the cut through exit as above; then a
`probe` launch whose first Test-DC answers and self lookup return the same
user.

The before reading is Runs 1 and 2 of
`2026/12/07/keep-the-viewers-save-as-off-a-document-freed-during-its-save-dialog`
(`work/test.md`): a bare end showed the QR intro, which sent
`auth.exportLoginToken`, got `AUTH_RESTART`, and the next run got
`401 AUTH_KEY_UNREGISTERED` and logged the account out. The same design, as
disposable overlay seams, kept the account authorized in that task's Runs 3
to 5, in
`2026/12/07/keep-a-save-dialog-from-crashing-on-a-session-end-or-parent-window-close`
and in
`2026/12/08/keep-download-selected-off-documents-freed-during-its-folder-dialog`.

Static Release shape: the header declares everything in every
configuration; a Release build without the harness defines only the four
product calls here and `HoldRequest()` and `SendingScope` in
[test_l10n_seams](test_l10n_seams.md), as no-ops, and leaves
`EndSessionKeepingKeys()` and `HoldInstanceUntilExit()` undefined.

## Related guidance

[Account fixtures](../account-fixtures.md) (hazard, next-launch proof, stop
rule); [test_l10n_seams](test_l10n_seams.md) (the hold);
[test_session_gate](test_session_gate.md);
[test_fixture_fence](test_fixture_fence.md) (a holder that coexists);
[teardown](../teardown.md); [failure diagnosis](../diagnostics.md).
