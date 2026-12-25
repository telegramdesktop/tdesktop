/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

class MainWindow;

namespace Main {
class Account;
} // namespace Main

namespace Test {

// The one guarded way for a -testagent scenario to end an authorized Test
// session in process with its keys kept. Without the guard the account's
// window shows the intro, whose QR step sends auth.exportLoginToken on the
// still-authorized key, and the Test server's AUTH_RESTART then logs the
// shared account out of every client holding that key. Reference:
// docs/helpers/test_session_end.md; account rules: docs/account-fixtures.md.
//
// Main thread only; one end per process. A Release build without the
// harness defines the four product calls alone, as no-ops.

// Called by Main::Account::start() for every account, never by scenarios:
// |end| is that class's private destroySession(DestroyReason::Quitting),
// which flushes the session's settings and pending search suggestions
// before it frees the session, as Main::Account::~Account() does.
void PublishSessionEnder(void (*end)(Main::Account &account));

// Called first by the null-session handler of Main::Domain::watchSession(),
// never by scenarios: true for the account EndSessionKeepingKeys() ended,
// so the domain neither activates another account in its windows nor
// drops the ended one from the saved account list.
[[nodiscard]] bool KeepAccountAfterSessionEnd(
	not_null<Main::Account*> account);

// Called first by Storage::Account::writeMtpData(), never by scenarios:
// true for the account EndSessionKeepingKeys() ended, so a key or main DC
// change after the end, which would serialize user id 0 for the
// sessionless account, leaves its saved authorization as it was. Writes
// "NOTE: session-end: saved authorization kept: writeMtpData() skipped for
// the ended account".
[[nodiscard]] bool KeepAuthorizationAfterSessionEnd(
	not_null<Main::Account*> account);

// Called first by MainWindow::setupIntro(), never by scenarios: for a
// window of the ended account it hides the layer and clears the window's
// widgets as the intro path does, writes "NOTE: session-end: intro blocked
// count=<n>" and returns true, so the caller returns before Intro::Widget
// is constructed. The window is left with an empty body.
[[nodiscard]] bool BlockIntroAfterSessionEnd(not_null<MainWindow*> window);

// Ends |account|'s session in memory as Main::Account::~Account() does at
// quit, with its keys and its place in the saved account list kept. False
// means only that this call ended no session: it ends and arms nothing
// unless Test::Active(), no end ran in this process, the ender was
// published, |account| has a session and is not logging out, and
// HoldInstanceUntilExit() (test_l10n_seams.h) armed its MTP instance: Test
// mode, a persistent key for the main DC, no MTP send in progress, and the
// hold took the help.getNearestDc control the arming sent. After an
// earlier end, or for an account without a session, there is no live
// session either. A send in progress leaves the session live: call again
// from a later stage. A refusal writes "NOTE: session-end: refused,
// nothing ended: <reason>".
//
// Then it marks |account| for the three checks above, calls the ender and
// returns true. The hold and the marks stay in force until the process
// exits, through the scenario's finish and quit; nothing clears them.
// Afterwards the account, its MTP instance and its primary window stay.
// The freed session and its window controllers must not be used, and
// every separate window of the account closed itself on the session
// change, destroying its Window::Controller and MainWindow: look such a
// window up again, or keep it only in a QPointer and check it. Send
// nothing to a DC the account has no persistent key for: a request there
// still starts that DC's connection before the hold takes it.
[[nodiscard]] bool EndSessionKeepingKeys(not_null<Main::Account*> account);

} // namespace Test
