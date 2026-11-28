/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "test/test_premium_hold.h"

#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "core/application.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_unread_things.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "test/test_log.h"
#include "test/test_marking_read.h"
#include "test/test_panel.h"
#include "test/test_runner.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QTime>

namespace Test {
namespace {

struct HoldState {
	SelfPremiumHoldReading reading;
	base::weak_ptr<Main::Session> session;
	bool finishRegistered = false;
};

[[nodiscard]] HoldState &Hold() {
	static auto result = HoldState();
	return result;
}

[[nodiscard]] QString Bit(bool value) {
	return value ? u"1"_q : u"0"_q;
}

// The product's own local setters: the other bits stay, and Data::Flags
// publishes the change only when the Premium bit differs.
void SetSelfPremium(not_null<Main::Session*> session, bool premium) {
	if (premium) {
		session->user()->addFlags(UserDataFlag::Premium);
	} else {
		session->user()->removeFlags(UserDataFlag::Premium);
	}
}

} // namespace

// Called by Data::Session::processUser() on the main thread for every
// incoming MTPDuser, min copies included.
bool IncomingUserPremium(not_null<UserData*> user, bool served) {
	auto &hold = Hold();
	const auto session = hold.reading.held ? hold.session.get() : nullptr;
	if (!session || user != session->user()) {
		return served;
	}
	hold.reading.served = served;
	if (served != *hold.reading.held) {
		++hold.reading.restoring;
	}
	return *hold.reading.held;
}

void HoldSelfPremium(
		not_null<Runner*> runner,
		not_null<Main::Session*> session,
		bool premium) {
	auto &hold = Hold();
	const auto fresh = !hold.reading.held
		|| (hold.session.get() != session.get());
	if (fresh) {
		hold.session = base::make_weak(session);
		hold.reading = SelfPremiumHoldReading{
			.served = session->premium(),
		};
	}
	// The mask first, so a copy processed inside the change is held too.
	hold.reading.held = premium;
	SetSelfPremium(session, premium);
	Note(u"PREMIUM_HOLD: held premium=%1 served=%2 restoring=%3 "
		u"fresh=%4"_q.arg(
			Bit(premium),
			Bit(hold.reading.served),
			QString::number(hold.reading.restoring),
			Bit(fresh)));
	if (!hold.finishRegistered) {
		hold.finishRegistered = true;
		runner->onFinish([] {
			Hold().finishRegistered = false;
			ReleaseSelfPremium();
		});
	}
}

void ReleaseSelfPremium() {
	auto &hold = Hold();
	if (!hold.reading.held) {
		Note(u"PREMIUM_HOLD: release skipped - not held"_q);
		return;
	}
	hold.reading.held = std::nullopt;
	const auto session = base::take(hold.session).get();
	if (session) {
		SetSelfPremium(session, hold.reading.served);
	}
	Note(u"PREMIUM_HOLD: released served=%1 restoring=%2 session=%3"_q.arg(
		Bit(hold.reading.served),
		QString::number(hold.reading.restoring),
		session ? u"live"_q : u"gone"_q));
}

SelfPremiumHoldReading ReadSelfPremiumHold() {
	return Hold().reading;
}

namespace {

constexpr auto kChatsLoadedTimeout = crl::time(120000);
constexpr auto kHoldDuration = crl::time(60000);
constexpr auto kSecondOpenAt = crl::time(30000);
constexpr auto kReleaseWindow = crl::time(20000);
constexpr auto kOpenTimeout = crl::time(15000);
constexpr auto kRestoreSettle = crl::time(1500);
constexpr auto kRestoreBound = crl::time(6000);

struct OpenLeg {
	QString name;
	PeerId peer = 0;
	std::optional<bool> dispatched;
	crl::time dispatchedAfter = 0;
	MarkingReadReading lever;
};

struct SelfTestState {
	base::weak_ptr<Window::Controller> controller;
	base::weak_ptr<Window::SessionController> navigation;
	base::weak_ptr<Main::Session> session;
	QString refusal;
	crl::time leverStarted = 0;
	MarkingReadReading lever;
	OpenLeg saved;
	OpenLeg other;

	// The chat (or none) and window state found before anything changed,
	// the chat (or none) the restoration shows again, and whether it was
	// confirmed shown while the window was still minimized.
	PeerId foundPeer = 0;
	Qt::WindowStates foundWindow;
	PeerId restoredPeer = 0;
	bool restoredShown = false;
	crl::time restoredAt = 0;

	// The Data::AmPremiumValue() record, one bit per value in order: the
	// initial one, then each change.
	rpl::lifetime subscription;
	QString record;

	bool baseline = false;
	QString expectHeld;
	QString expectReleased;
	QString initialRecord;
	QString heldRecord;
	std::optional<bool> heldPremium;
	SelfPremiumHoldReading heldReading;
	crl::time heldAt = 0;
	crl::time releasedAt = 0;
	bool refreshed = false;
};

[[nodiscard]] QString OptionalBit(std::optional<bool> value) {
	return value ? Bit(*value) : u"none"_q;
}

[[nodiscard]] QString PeerText(PeerId id) {
	return QString::number(id.value);
}

// The local wall time in the format of the DebugLogs entry stamps.
[[nodiscard]] QString LocalTime() {
	return QTime::currentTime().toString(u"hh:mm:ss.zzz"_q);
}

[[nodiscard]] QString ReadingText(const SelfPremiumHoldReading &reading) {
	return u"held=%1 served=%2 restoring=%3"_q.arg(
		OptionalBit(reading.held),
		Bit(reading.served),
		QString::number(reading.restoring));
}

// Read on the bound session only: a lost session is no reading at all.
[[nodiscard]] std::optional<bool> ReadPremium(const SelfTestState &state) {
	const auto session = state.session.get();
	return session ? std::make_optional(session->premium()) : std::nullopt;
}

[[nodiscard]] PeerId ActivePeer(const SelfTestState &state) {
	const auto navigation = state.navigation.get();
	const auto peer = navigation
		? navigation->activeChatCurrent().peer()
		: nullptr;
	return peer ? peer->id : PeerId();
}

[[nodiscard]] ::MainWindow *WindowOf(const SelfTestState &state) {
	const auto controller = state.controller.get();
	return controller ? controller->widget().get() : nullptr;
}

// Qt::WindowActive is a reading, not a state to restore: setting it back
// through QWidget::setWindowState would activate the window.
[[nodiscard]] Qt::WindowStates WindowStateOf(not_null<::MainWindow*> window) {
	auto result = window->windowState();
	result.setFlag(Qt::WindowActive, false);
	return result;
}

[[nodiscard]] bool WindowRestored(const SelfTestState &state) {
	const auto window = WindowOf(state);
	return window && (WindowStateOf(window) == state.foundWindow);
}

[[nodiscard]] QString WindowText(const SelfTestState &state) {
	const auto window = WindowOf(state);
	return u"found=%1 now=%2"_q.arg(
		WindowStatesText(state.foundWindow),
		window ? WindowStatesText(WindowStateOf(window)) : u"gone"_q);
}

// Background, so the window stays minimized. PeerId() shows the empty
// view, as SessionNavigation::clearSectionStack() does.
void ShowInBackground(const SelfTestState &state, PeerId peer, MsgId msgId) {
	if (const auto navigation = state.navigation.get()) {
		navigation->showPeerHistory(
			peer,
			Window::SectionShow(
				Window::SectionShow::Way::ClearStack,
				anim::type::instant,
				anim::activation::background),
			msgId);
	}
}

// MainWidget forwards an open to the chat's separate window, or to another
// window showing it, and activates that window even in the background; only
// the bound window is minimized and not marking read.
[[nodiscard]] bool OpensInBoundWindow(
		const SelfTestState &state,
		PeerId peer) {
	const auto controller = state.controller.get();
	const auto navigation = state.navigation.get();
	if (!controller || !navigation) {
		return false;
	}
	const auto window = Core::App().windowForShowingHistory(
		navigation->session().data().peer(peer));
	return !window || (window == controller);
}

[[nodiscard]] bool RestoredShown(const SelfTestState &state) {
	return state.navigation.get()
		&& (ActivePeer(state) == state.restoredPeer);
}

// Re-applies the lever, since the window can have been shown meanwhile, from
// the tray for one, and only when it holds leaves the self-test's chat: for
// the chat found before it, or for the empty view when none was open, when
// the found chat has a manual unread mark now, which opening it would clear
// on the server, when it would open in another window, or when the return
// to it did not happen. Answers whether the bound window shows that view
// now, still minimized and not marking read; |lever| keeps the reading.
[[nodiscard]] bool RestoreChat(SelfTestState &state) {
	const auto navigation = state.navigation.get();
	state.restoredPeer = state.foundPeer;
	state.lever = KeepMainWindowNotMarkingRead(state.controller.get());
	if (!navigation || !LeverHeld(state.lever)) {
		return false;
	} else if (RestoredShown(state)) {
		return true;
	}
	const auto found = state.foundPeer;
	const auto marked = found
		&& navigation->session().data().history(found)->unreadMark();
	const auto elsewhere = found && !OpensInBoundWindow(state, found);
	if (marked || elsewhere) {
		state.restoredPeer = PeerId();
		Note(u"premium hold self-test: restore - the chat found before the "
			u"self-test, peer=%1, has a manual unread mark now (%2) or opens "
			u"in another window (%3); the empty view is shown instead"_q.arg(
				PeerText(found),
				Bit(marked),
				Bit(elsewhere)));
	}
	ShowInBackground(state, state.restoredPeer, ShowAtUnreadMsgId);
	if (state.restoredPeer && !RestoredShown(state)) {
		state.restoredPeer = PeerId();
		Note(u"premium hold self-test: restore - the return to the chat "
			u"found before the self-test, peer=%1, did not happen, active=%2; "
			u"the empty view is shown instead"_q.arg(
				PeerText(found),
				PeerText(ActivePeer(state))));
		ShowInBackground(state, PeerId(), ShowAtUnreadMsgId);
	}
	state.lever = ReadMainWindowMarking(state.controller.get());
	return RestoredShown(state) && LeverHeld(state.lever);
}

// The first loaded main-list history of an ordinary user other than self
// with nothing unread, so opening it has nothing to mark read.
[[nodiscard]] History *PickOtherChat(not_null<Main::Session*> session) {
	const auto self = session->userPeerId();
	for (const auto &row : session->data().chatsList()->indexed()->all()) {
		const auto history = row->history();
		const auto user = history ? history->peer->asUser() : nullptr;
		if (!user
			|| (user->id == self)
			|| user->isBot()
			|| user->isServiceUser()
			|| user->isRepliesChat()
			|| user->isVerifyCodes()
			|| user->isInaccessible()
			|| !history->unreadCountKnown()
			|| history->unreadCount()
			|| history->unreadMark()
			|| history->unreadMentions().has()
			|| history->unreadReactions().has()) {
			continue;
		}
		return history;
	}
	return nullptr;
}

// Binds the primary window's session, picks the two chats and reads the
// chat and window state to restore. Answers why the self-test cannot run,
// or an empty string; nothing is changed here.
[[nodiscard]] QString Bind(SelfTestState &state) {
	const auto controller = Core::App().activePrimaryWindow();
	const auto navigation = controller
		? controller->sessionController()
		: nullptr;
	if (!navigation) {
		return u"no primary window with a session controller"_q;
	}
	const auto session = &navigation->session();
	const auto &active = Core::App().domain().active();
	if (!session->isTestMode()) {
		return u"the primary window's session is not a Test session"_q;
	} else if (!active.sessionExists() || (&active.session() != session)) {
		return u"the primary window's session is not the active one"_q;
	}
	const auto other = PickOtherChat(session);
	if (!other) {
		return u"no loaded main-list chat with an ordinary user that has "
			u"nothing unread"_q;
	}
	state.controller = base::make_weak(controller);
	state.navigation = base::make_weak(navigation);
	state.session = base::make_weak(session);
	state.saved.peer = session->userPeerId();
	state.other.peer = other->peer->id;
	state.foundPeer = ActivePeer(state);
	state.foundWindow = WindowStateOf(controller->widget());
	return QString();
}

void RefreshSelfIfNoCopy(SelfTestState &state) {
	const auto restoring = ReadSelfPremiumHold().restoring;
	const auto session = state.session.get();
	if (!session || restoring > 0) {
		Note(u"premium hold self-test: self refresh not sent restoring=%1 "
			u"session=%2"_q.arg(
				QString::number(restoring),
				session ? u"live"_q : u"gone"_q));
		return;
	}
	state.refreshed = true;
	Note(u"premium hold self-test: self refresh users.getFullUser(self) "
		u"restoring=0 at=%1"_q.arg(LocalTime()));
	session->api().requestFullPeer(session->user());
}

void AppendOpen(
		not_null<Runner*> runner,
		const std::shared_ptr<SelfTestState> &state,
		not_null<OpenLeg*> leg,
		bool refreshIfNoCopy) {
	runner->add({
		.name = u"premium hold self-test: open "_q + leg->name,
		.run = [=] {
			if (refreshIfNoCopy) {
				RefreshSelfIfNoCopy(*state);
			}
			// Background, so the window stays minimized; re-asserted anyway.
			leg->lever = KeepMainWindowNotMarkingRead(
				state->controller.get());
			leg->dispatched = ReadPremium(*state);
			leg->dispatchedAfter = crl::now() - state->heldAt;
			// Opening a history clears its manual unread mark on the server.
			const auto navigation = state->navigation.get();
			const auto marked = navigation
				&& navigation->session().data().history(
					leg->peer)->unreadMark();
			const auto here = OpensInBoundWindow(*state, leg->peer);
			const auto safe = navigation
				&& !marked
				&& here
				&& LeverHeld(leg->lever);
			const auto what = u"fixture gate: premium hold self-test: "_q
				+ leg->name
				+ u" has no manual unread mark and opens in the main "
				u"window, which is minimized and not marking read at the "
				u"dispatch"_q;
			const auto details = u"navigation=%1 unreadMark=%2 "
				u"mainWindow=%3 | %4"_q.arg(
					navigation ? u"live"_q : u"gone"_q,
					Bit(marked),
					Bit(here),
					MarkingReadDetails(leg->lever));
			Check(safe, what, details);
			if (!safe) {
				state->refusal = what + u" - "_q + details;
				return;
			}
			ShowInBackground(*state, leg->peer, ShowAtTheEndMsgId);
		},
		.until = [=] {
			return !state->refusal.isEmpty()
				|| (ActivePeer(*state) == leg->peer);
		},
		.then = [=] {
			if (!state->refusal.isEmpty()) {
				return;
			}
			const auto held = std::optional<bool>(!state->baseline);
			Check(
				leg->dispatched == held,
				u"premium hold self-test: premium() reads the held value "
				u"when "_q + leg->name + u" is dispatched"_q,
				u"premium=%1 held=%2 elapsedMs=%3"_q.arg(
					OptionalBit(leg->dispatched),
					OptionalBit(held),
					QString::number(leg->dispatchedAfter)));
			const auto active = ActivePeer(*state);
			const auto premium = ReadPremium(*state);
			Check(
				(active == leg->peer) && (premium == held),
				u"premium hold self-test: "_q
					+ leg->name
					+ u" is the active chat and premium() reads the held "
					u"value"_q,
				u"active=%1 expected=%2 premium=%3 held=%4 record=[%5] "
				u"elapsedMs=%6"_q.arg(
					PeerText(active),
					PeerText(leg->peer),
					OptionalBit(premium),
					OptionalBit(held),
					state->record,
					QString::number(crl::now() - state->heldAt)));
			const auto lever = ReadMainWindowMarking(
				state->controller.get());
			Check(
				LeverHeld(lever),
				u"premium hold self-test: the main window is still "
				u"minimized and not marking read with "_q
					+ leg->name
					+ u" shown"_q,
				u"dispatch: %1 | shown: %2"_q.arg(
					MarkingReadDetails(leg->lever),
					MarkingReadDetails(lever)));
		},
		.timeout = kOpenTimeout,
		.timeoutDetails = [=] {
			return u"active=%1 expected=%2"_q.arg(
				PeerText(ActivePeer(*state)),
				PeerText(leg->peer));
		},
	});
}

void AppendSelfTestStages(
		not_null<Runner*> runner,
		const std::shared_ptr<SelfTestState> &state) {
	runner->add({
		.name = u"premium hold self-test: bind the Test session, pick two "
			u"chats and keep the window from marking read"_q,
		.run = [=] {
			const auto missing = Bind(*state);
			const auto what = u"fixture gate: premium hold self-test: the "
				u"primary window shows the active Test session, and its "
				u"main list has a loaded ordinary user chat with nothing "
				u"unread"_q;
			Check(
				missing.isEmpty(),
				what,
				missing.isEmpty()
					? u"self=%1 chat=%2 found=%3 window=%4"_q.arg(
						PeerText(state->saved.peer),
						PeerText(state->other.peer),
						PeerText(state->foundPeer),
						WindowStatesText(state->foundWindow))
					: missing);
			if (!missing.isEmpty()) {
				state->refusal = what + u" - "_q + missing;
				return;
			}
			state->leverStarted = crl::now();
			state->lever = KeepMainWindowNotMarkingRead(
				state->controller.get());
		},
		.until = [=] {
			return !state->refusal.isEmpty()
				|| LeverHeld(ReadMainWindowMarking(state->controller.get()))
				|| ((crl::now() - state->leverStarted)
					>= kNotMarkingReadBound);
		},
		.then = [=] {
			if (!state->refusal.isEmpty()) {
				return;
			}
			state->lever = ReadMainWindowMarking(state->controller.get());
			const auto held = LeverHeld(state->lever);
			const auto what = u"fixture gate: premium hold self-test: the "
				u"main window is minimized and not marking messages read "
				u"before any chat opens"_q;
			Check(held, what, MarkingReadDetails(state->lever));
			if (!held) {
				state->refusal = what
					+ u" - "_q
					+ MarkingReadDetails(state->lever);
			}
		},
		.timeout = kNotMarkingReadBound + kDefaultStageTimeout,
		.timeoutDetails = [=] {
			return MarkingReadDetails(
				ReadMainWindowMarking(state->controller.get()));
		},
	});

	runner->add({
		.name = u"premium hold self-test: hold the opposite of the served "
			u"value"_q,
		.run = [=] {
			const auto session = state->session.get();
			if (!session) {
				state->refusal = u"the bound session is gone before the "
					u"hold"_q;
				return;
			}
			const auto b = session->premium();
			state->baseline = b;
			state->expectHeld = Bit(b) + Bit(!b);
			state->expectReleased = state->expectHeld + Bit(b);
			const auto record = &state->record;
			Data::AmPremiumValue(session) | rpl::on_next([=](bool value) {
				*record += Bit(value);
			}, state->subscription);
			state->initialRecord = state->record;
			Note(u"premium hold self-test: hold premium=%1 baseline=%2 "
				u"at=%3"_q.arg(Bit(!b), Bit(b), LocalTime()));
			HoldSelfPremium(runner, session, !b);
			state->heldAt = crl::now();
			state->heldPremium = ReadPremium(*state);
			state->heldRecord = state->record;
			state->heldReading = ReadSelfPremiumHold();
		},
		.then = [=] {
			if (!state->heldAt) {
				Check(
					false,
					u"premium hold self-test: the hold is set on the bound "
					u"session"_q,
					state->refusal);
				return;
			}
			const auto b = state->baseline;
			Check(
				state->initialRecord == Bit(b),
				u"premium hold self-test: a Data::AmPremiumValue() "
				u"subscriber starts from the served value"_q,
				u"record=[%1] baseline=%2"_q.arg(
					state->initialRecord,
					Bit(b)));
			Check(
				state->heldPremium == std::optional<bool>(!b),
				u"premium hold self-test: premium() reads the held value "
				u"right after the hold"_q,
				u"premium=%1 held=%2"_q.arg(
					OptionalBit(state->heldPremium),
					Bit(!b)));
			Check(
				state->heldRecord == state->expectHeld,
				u"premium hold self-test: the hold reached the subscriber "
				u"once"_q,
				u"record=[%1] expected=[%2]"_q.arg(
					state->heldRecord,
					state->expectHeld));
			Check(
				(state->heldReading.held == std::optional<bool>(!b))
					&& (state->heldReading.served == b),
				u"premium hold self-test: the reading holds the opposite "
				u"of the served value"_q,
				ReadingText(state->heldReading)
					+ u" baseline="_q
					+ Bit(b));
		},
	});

	AppendOpen(runner, state, &state->saved, false);

	runner->add({
		.name = u"premium hold self-test: hold 30 s before the second "
			u"chat"_q,
		.until = [=] {
			return (crl::now() - state->heldAt) >= kSecondOpenAt;
		},
		.timeout = kSecondOpenAt + kDefaultStageTimeout,
	});

	AppendOpen(runner, state, &state->other, true);

	runner->add({
		.name = u"premium hold self-test: hold 60 s, then release"_q,
		.until = [=] {
			return (crl::now() - state->heldAt) >= kHoldDuration;
		},
		.then = [=] {
			const auto b = state->baseline;
			const auto held = std::optional<bool>(!b);
			const auto elapsed = crl::now() - state->heldAt;
			const auto premium = ReadPremium(*state);
			const auto reading = ReadSelfPremiumHold();
			Check(
				elapsed >= kHoldDuration,
				u"premium hold self-test: the hold lasted at least 60 s "
				u"before the release"_q,
				u"elapsedMs=%1"_q.arg(QString::number(elapsed)));
			Check(
				(premium == held) && (reading.held == held),
				u"premium hold self-test: premium() and the reading still "
				u"hold the value before the release"_q,
				u"premium=%1 %2"_q.arg(
					OptionalBit(premium),
					ReadingText(reading)));
			Check(
				state->record == state->expectHeld,
				u"premium hold self-test: no other change reached the "
				u"subscriber during the hold"_q,
				u"record=[%1] expected=[%2]"_q.arg(
					state->record,
					state->expectHeld));
			Check(
				reading.restoring >= 1,
				u"premium hold self-test: at least one incoming self copy "
				u"served the other value and was held"_q,
				u"restoring=%1 refreshed=%2"_q.arg(
					QString::number(reading.restoring),
					Bit(state->refreshed)));
			Check(
				reading.served == b,
				u"premium hold self-test: the last served bit is the "
				u"baseline"_q,
				u"served=%1 baseline=%2"_q.arg(
					Bit(reading.served),
					Bit(b)));
			Note(u"premium hold self-test: release at=%1 elapsedMs=%2"_q.arg(
				LocalTime(),
				QString::number(elapsed)));
			ReleaseSelfPremium();
			state->releasedAt = crl::now();
			const auto restored = ReadPremium(*state);
			const auto released = ReadSelfPremiumHold();
			Check(
				!released.held,
				u"premium hold self-test: the release clears the hold"_q,
				ReadingText(released));
			Check(
				restored == std::optional<bool>(b),
				u"premium hold self-test: premium() reads the served value "
				u"right after the release"_q,
				u"premium=%1 baseline=%2"_q.arg(
					OptionalBit(restored),
					Bit(b)));
			Check(
				state->record == state->expectReleased,
				u"premium hold self-test: the release reached the "
				u"subscriber once"_q,
				u"record=[%1] expected=[%2]"_q.arg(
					state->record,
					state->expectReleased));
		},
		.timeout = kHoldDuration + kDefaultStageTimeout,
	});

	runner->add({
		.name = u"premium hold self-test: 20 s after the release"_q,
		.until = [=] {
			return (crl::now() - state->releasedAt) >= kReleaseWindow;
		},
		.then = [=] {
			const auto b = state->baseline;
			const auto premium = ReadPremium(*state);
			Check(
				premium == std::optional<bool>(b),
				u"premium hold self-test: premium() still reads the served "
				u"value 20 s after the release"_q,
				u"premium=%1 baseline=%2 elapsedMs=%3"_q.arg(
					OptionalBit(premium),
					Bit(b),
					QString::number(crl::now() - state->releasedAt)));
			Check(
				state->record == state->expectReleased,
				u"premium hold self-test: no change reached the subscriber "
				u"after the release"_q,
				u"record=[%1] expected=[%2]"_q.arg(
					state->record,
					state->expectReleased));
			Note(u"premium hold self-test: end at=%1 refreshed=%2 %3"_q.arg(
				LocalTime(),
				Bit(state->refreshed),
				ReadingText(ReadSelfPremiumHold())));
		},
		.timeout = kReleaseWindow + kDefaultStageTimeout,
	});

	runner->addRecovery({
		.name = u"premium hold self-test: restore the chat and the window "
			u"state found before it"_q,
		.skipReason = [=] {
			return state->leverStarted
				? QString()
				: u"nothing was changed"_q;
		},
		.run = [=] {
			// The window is shown again only over a confirmed safe view.
			state->restoredShown = RestoreChat(*state);
			const auto window = WindowOf(*state);
			if (state->restoredShown && window) {
				window->setWindowState(state->foundWindow);
			}
			state->restoredAt = crl::now();
		},
		.until = [=] {
			const auto waited = crl::now() - state->restoredAt;
			return !state->restoredShown
				|| ((waited >= kRestoreSettle) && WindowRestored(*state))
				|| (waited >= kRestoreBound);
		},
		.then = [=] {
			const auto active = ActivePeer(*state);
			Check(
				state->restoredShown && RestoredShown(*state),
				u"premium hold self-test: restore - the chat found before "
				u"the self-test, or the empty view, is shown again, "
				u"confirmed while the window was still minimized and not "
				u"marking read"_q,
				u"active=%1 expected=%2 found=%3 confirmed=%4 | "
				u"confirmation: %5"_q.arg(
					PeerText(active),
					PeerText(state->restoredPeer),
					PeerText(state->foundPeer),
					Bit(state->restoredShown),
					MarkingReadDetails(state->lever)));
			if (!state->restoredShown) {
				Note(u"premium hold self-test: restore - the main window's "
					u"state is left as it is, since neither view was "
					u"confirmed: "_q
					+ WindowText(*state));
				return;
			}
			Check(
				WindowRestored(*state),
				u"premium hold self-test: restore - the main window's state "
				u"is the one found before the self-test once it settled"_q,
				WindowText(*state)
					+ u" waitedMs="_q
					+ QString::number(crl::now() - state->restoredAt));
		},
		.timeout = kRestoreBound + kDefaultStageTimeout,
		.timeoutDetails = [=] {
			return WindowText(*state);
		},
	});
}

} // namespace

void AppendSelfPremiumHoldSelfTest(not_null<Runner*> runner) {
	const auto state = std::make_shared<SelfTestState>();
	state->saved.name = u"Saved Messages"_q;
	state->other.name = u"the second chat"_q;
	runner->onFinish([=] {
		state->subscription.destroy();
	});
	runner->waitForSessionReady();
	runner->waitForChatsLoadedStrict(kChatsLoadedTimeout);
	runner->addGated([=] {
		return state->refusal;
	}, [=] {
		AppendSelfTestStages(runner, state);
	});
}

} // namespace Test

#else // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS

namespace Test {

bool IncomingUserPremium(not_null<UserData*>, bool served) {
	return served;
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
