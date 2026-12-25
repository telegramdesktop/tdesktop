/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "test/test_session_end.h"

#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "main/main_account.h"
#include "mainwindow.h"
#include "test/test_agent.h"
#include "test/test_l10n_seams.h"
#include "test/test_log.h"

namespace Test {
namespace {

// Every started account publishes the same private teardown; it ends the
// account it is handed.
void (*SessionEnder)(Main::Account &account) = nullptr;

// Compared by address only, never dereferenced, and never cleared, so the
// domain, storage and intro checks stay in force through finish and quit.
const Main::Account *EndedAccount = nullptr;

int IntroBlocks = 0;

} // namespace

void PublishSessionEnder(void (*end)(Main::Account &account)) {
	SessionEnder = end;
}

bool KeepAccountAfterSessionEnd(not_null<Main::Account*> account) {
	if (account.get() != EndedAccount) {
		return false;
	}
	Note(u"session-end: domain keeps the ended account: no account "
		"activated in its windows, no account list change"_q);
	return true;
}

bool KeepAuthorizationAfterSessionEnd(not_null<Main::Account*> account) {
	if (account.get() != EndedAccount) {
		return false;
	}
	Note(u"session-end: saved authorization kept: writeMtpData() skipped "
		"for the ended account"_q);
	return true;
}

bool BlockIntroAfterSessionEnd(not_null<MainWindow*> window) {
	if (!EndedAccount || (&window->account() != EndedAccount)) {
		return false;
	}
	window->ui_hideSettingsAndLayer(anim::type::instant);
	window->clearWidgets();
	++IntroBlocks;
	Note(u"session-end: intro blocked count=%1: MainWindow::setupIntro() "
		"returned before constructing Intro::Widget for the ended "
		"account"_q.arg(IntroBlocks));
	return true;
}

bool EndSessionKeepingKeys(not_null<Main::Account*> account) {
	const auto refuse = [](const QString &reason) {
		Note(u"session-end: refused, nothing ended: "_q + reason);
		return false;
	};
	if (!Active()) {
		return refuse(u"not a -testagent run"_q);
	} else if (EndedAccount) {
		return refuse(u"a session was already ended in this process"_q);
	} else if (!SessionEnder) {
		return refuse(u"no session ender was published"_q);
	} else if (!account->sessionExists()) {
		return refuse(u"the account has no session"_q);
	} else if (account->loggingOut()) {
		return refuse(u"the account is logging out"_q);
	} else if (!HoldInstanceUntilExit(&account->mtp())) {
		return refuse(u"the account's requests are not held"_q);
	}
	EndedAccount = account.get();
	Note(u"session-end: ending the session, keys kept"_q);
	SessionEnder(*account);
	Note(u"session-end: ended sessionExists=%1 introBlocks=%2"_q.arg(
		account->sessionExists() ? u"1"_q : u"0"_q,
		QString::number(IntroBlocks)));
	return true;
}

} // namespace Test

#else // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS

namespace Test {

void PublishSessionEnder(void (*)(Main::Account &)) {
}

bool KeepAccountAfterSessionEnd(not_null<Main::Account*>) {
	return false;
}

bool KeepAuthorizationAfterSessionEnd(not_null<Main::Account*>) {
	return false;
}

bool BlockIntroAfterSessionEnd(not_null<MainWindow*>) {
	return false;
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
