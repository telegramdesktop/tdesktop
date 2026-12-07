/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_widget_conformance_profile.h"

#include "data/data_changes.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "info/profile/info_profile_bot_widget_page.h"
#include "info/profile/info_profile_widget.h"
#include "info/info_controller.h"
#include "info/info_layer_widget.h"
#include "info/info_wrap_widget.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "test/test_capture.h"
#include "test/test_log.h"
#include "test/test_qpa_mouse.h"
#include "test/test_runner.h"
#include "test/test_widget_bot.h"
#include "test/test_widget_conformance.h"
#include "test/test_widget_conformance_actions.h"
#include "test/test_widget_conformance_context.h"
#include "test/test_widget_conformance_death.h"
#include "test/test_widget_conformance_state.h"
#include "test/test_widget_fixture.h"
#include "test/test_widget_host.h"
#include "test/test_widget_ops.h"
#include "test/test_widgets.h"
#include "tgw/tgw_media.h"
#include "tgw/tgw_renderer.h"
#include "tgw/tgw_runtime.h"
#include "ui/style/style_core_scale.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonValue>
#include <QtCore/QPoint>
#include <QtCore/QPointer>
#include <QtCore/QRect>
#include <QtWidgets/QWidget>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace Test::Conformance {

// One profile run's page: the bot it opened, the full-user observation
// and its admission boundary (|applications| and |applied|: the bot's
// synchronous FullInfo emissions since it and the first, the one admitted
// on; |fullInfo| and |staleFullInfo|: its batched notifications, only
// diagnostics), the value it installed (as the setter stored it, with its
// revision) and the watch of it (|dataChanges|: the data-only changes of
// that revision seen), the admitted page, held weakly, and what each stage
// read. Every stage reads the page again through CurrentPage(), so nothing
// dangles across turns.
struct ProfileRun {
	// One manifest action: |json| is what ActionReading::reading gets.
	struct Action {
		QJsonObject manifest;
		QJsonObject json;
		crl::time gapFrom = 0;
		crl::time firstAt = 0;
		crl::time lastAt = 0;
		bool tap = false;
		bool finished = false;
	};

	PeerId bot = 0;
	rpl::lifetime observation;
	rpl::lifetime ownership;
	WidgetFixtureWait wait;
	std::optional<BotProfileWidget> installed;
	std::optional<BotProfileWidget> replacement;
	QPointer<Info::Profile::BotWidgetPage> page;
	std::optional<bool> htmlMatches;
	std::optional<bool> keyMatches;
	QStringList controls;
	QString native;
	QString pageText;
	QString runtimeKey;
	QString replacedDuring;
	QJsonObject snapshot;
	QJsonObject cleanup;
	QJsonObject replacedHolding;
	std::vector<Action> actions;
	crl::time openedAt = 0;
	crl::time boundaryFull = 0;
	crl::time appliedFull = 0;
	crl::time fullAt = 0;
	crl::time admittedAt = 0;
	crl::time setAt = 0;
	crl::time pageAt = 0;
	crl::time replacedAt = 0;
	crl::time actionsAt = 0;
	crl::time lastInputAt = 0;
	crl::time windowAt = 0;
	int applications = 0;
	int applied = 0;
	int fullInfo = 0;
	int staleFullInfo = 0;
	int batchedBefore = 0;
	int staleBefore = 0;
	int dataChanges = 0;
	int layers = 0;
	int window = -1;
	bool opened = false;
	bool admitted = false;
	bool set = false;
	bool replaced = false;
	bool closed = false;
};

namespace {

using Native = Info::Profile::Widget;
using Page = Info::Profile::BotWidgetPage;
using RuntimeState = Tgw::Runtime::State;

// The bound on the open: the profile layer and the bot's full-user read,
// a Test DC round trip.
constexpr auto kOpenBound = crl::time(20000);

// A CSS px tolerance for comparing a size request with its source.
constexpr auto kCssTolerance = 0.01;

// The test-only private-member accessor of test_chat_show.cpp, kept
// file-private here: the page's runtime, body, chrome and installed value,
// the content widget's scroll and maximal visible height, the wrap's
// content, the runtime's and the live core's size request, the peer's
// last full-user application time and the peer changes' synchronous
// streams. Every use only reads or observes.
template <typename Tag, typename Tag::type Member>
struct PrivateMember {
	friend typename Tag::type Get(Tag) {
		return Member;
	}
};

struct PageRuntimeTag {
	using type = std::unique_ptr<Tgw::Runtime> Page::*;
	friend type Get(PageRuntimeTag);
};

template struct PrivateMember<PageRuntimeTag, &Page::_runtime>;

struct PageBodyTag {
	using type = const not_null<Ui::RpWidget*> Page::*;
	friend type Get(PageBodyTag);
};

template struct PrivateMember<PageBodyTag, &Page::_body>;

struct PageBackingTag {
	using type = const not_null<Ui::RpWidget*> Page::*;
	friend type Get(PageBackingTag);
};

template struct PrivateMember<PageBackingTag, &Page::_backing>;

struct PageTitleTag {
	using type = const not_null<Ui::RpWidget*> Page::*;
	friend type Get(PageTitleTag);
};

template struct PrivateMember<PageTitleTag, &Page::_title>;

struct PageMenuToggleTag {
	using type = base::unique_qptr<Ui::IconButton> Page::*;
	friend type Get(PageMenuToggleTag);
};

template struct PrivateMember<PageMenuToggleTag, &Page::_menuToggle>;

struct PageWarningTag {
	using type = const not_null<Ui::VerticalLayout*> Page::*;
	friend type Get(PageWarningTag);
};

template struct PrivateMember<PageWarningTag, &Page::_warning>;

struct PageBackTag {
	using type = base::unique_qptr<Ui::IconButton> Page::*;
	friend type Get(PageBackTag);
};

template struct PrivateMember<PageBackTag, &Page::_back>;

struct PageCloseTag {
	using type = base::unique_qptr<Ui::IconButton> Page::*;
	friend type Get(PageCloseTag);
};

template struct PrivateMember<PageCloseTag, &Page::_close>;

struct PageActionTag {
	using type = base::unique_qptr<Ui::RoundButton> Page::*;
	friend type Get(PageActionTag);
};

template struct PrivateMember<PageActionTag, &Page::_action>;

struct PageWidgetTag {
	using type = const BotProfileWidget Page::*;
	friend type Get(PageWidgetTag);
};

template struct PrivateMember<PageWidgetTag, &Page::_widget>;

struct PageChromeTopTag {
	using type = int Page::*;
	friend type Get(PageChromeTopTag);
};

template struct PrivateMember<PageChromeTopTag, &Page::_chromeTop>;

struct PageChromeBottomTag {
	using type = int Page::*;
	friend type Get(PageChromeBottomTag);
};

template struct PrivateMember<PageChromeBottomTag, &Page::_chromeBottom>;

struct ContentScrollTag {
	using type = object_ptr<Ui::ScrollArea> Info::ContentWidget::*;
	friend type Get(ContentScrollTag);
};

template struct PrivateMember<
	ContentScrollTag,
	&Info::ContentWidget::_scroll>;

struct ContentMaxVisibleTag {
	using type = rpl::variable<int> Info::ContentWidget::*;
	friend type Get(ContentMaxVisibleTag);
};

template struct PrivateMember<
	ContentMaxVisibleTag,
	&Info::ContentWidget::_maxVisibleHeight>;

struct WrapContentTag {
	using type = object_ptr<Info::ContentWidget> Info::WrapWidget::*;
	friend type Get(WrapContentTag);
};

template struct PrivateMember<WrapContentTag, &Info::WrapWidget::_content>;

struct RuntimeContextTag {
	using type = const Tgw::MessageContext Tgw::Runtime::*;
	friend type Get(RuntimeContextTag);
};

template struct PrivateMember<RuntimeContextTag, &Tgw::Runtime::_context>;

struct RuntimeLiveTag {
	using type = std::unique_ptr<Tgw::RendererCore> Tgw::Runtime::*;
	friend type Get(RuntimeLiveTag);
};

template struct PrivateMember<RuntimeLiveTag, &Tgw::Runtime::_live>;

struct RuntimeWidthTag {
	using type = int Tgw::Runtime::*;
	friend type Get(RuntimeWidthTag);
};

template struct PrivateMember<RuntimeWidthTag, &Tgw::Runtime::_width>;

struct RuntimeMaxHeightTag {
	using type = double Tgw::Runtime::*;
	friend type Get(RuntimeMaxHeightTag);
};

template struct PrivateMember<RuntimeMaxHeightTag, &Tgw::Runtime::_maxHeight>;

struct RuntimeViewportTag {
	using type = double Tgw::Runtime::*;
	friend type Get(RuntimeViewportTag);
};

template struct PrivateMember<
	RuntimeViewportTag,
	&Tgw::Runtime::_viewportHeight>;

struct RuntimeHostViewportTag {
	using type = double Tgw::Runtime::*;
	friend type Get(RuntimeHostViewportTag);
};

template struct PrivateMember<
	RuntimeHostViewportTag,
	&Tgw::Runtime::_hostViewportHeight>;

struct RuntimeSafeAreaTag {
	using type = Tgw::ContentSafeArea Tgw::Runtime::*;
	friend type Get(RuntimeSafeAreaTag);
};

template struct PrivateMember<RuntimeSafeAreaTag, &Tgw::Runtime::_safeArea>;

struct RuntimeHostSafeAreaTag {
	using type = Tgw::ContentSafeArea Tgw::Runtime::*;
	friend type Get(RuntimeHostSafeAreaTag);
};

template struct PrivateMember<
	RuntimeHostSafeAreaTag,
	&Tgw::Runtime::_hostSafeArea>;

struct RuntimeTestKeyTag {
	using type = GlobalMsgId (Tgw::Runtime::*)() const;
	friend type Get(RuntimeTestKeyTag);
};

template struct PrivateMember<RuntimeTestKeyTag, &Tgw::Runtime::testKey>;

struct CoreSizeTag {
	using type = Tgw::RendererSize Tgw::RendererCore::*;
	friend type Get(CoreSizeTag);
};

template struct PrivateMember<CoreSizeTag, &Tgw::RendererCore::_size>;

// PeerData::fullUpdated() sets it to crl::now() in Data::ApplyUserUpdate(),
// which only ApiWrap::gotUserFull() calls; read only for the run record's
// diagnostics: two applications within one millisecond carry one value.
struct PeerFullUpdateTag {
	using type = crl::time PeerData::*;
	friend type Get(PeerFullUpdateTag);
};

template struct PrivateMember<PeerFullUpdateTag, &PeerData::_lastFullUpdate>;

// Data::Changes::peerUpdated() fires the stream of each of its flags
// synchronously, before it queues the batched notification that
// peerUpdates() delivers later; Data::Changes keeps the peer streams
// private (Manager::_realtimeStreams of its _peerChanges).
struct PeerChangesTag {
	friend rpl::producer<Data::PeerUpdate> RealtimePeerUpdates(
		PeerChangesTag,
		Data::Changes &changes,
		Data::PeerUpdate::Flag flag);
};

template <auto Peers, auto Streams>
struct PeerChangesAccess {
	friend rpl::producer<Data::PeerUpdate> RealtimePeerUpdates(
			PeerChangesTag,
			Data::Changes &changes,
			Data::PeerUpdate::Flag flag) {
		const auto index = Data::details::CountBit(flag);
		return ((changes.*Peers).*Streams)[index].events();
	}
};

template struct PeerChangesAccess<
	&Data::Changes::_peerChanges,
	&Data::Changes::Manager<
		PeerData,
		Data::PeerUpdate>::_realtimeStreams>;

[[nodiscard]] crl::time FullMarker(not_null<PeerData*> peer) {
	return peer.get()->*Get(PeerFullUpdateTag());
}

// The synchronous updates of |bot| with |flag|, fired inside
// Data::Changes::peerUpdated() itself.
[[nodiscard]] rpl::producer<Data::PeerUpdate> BotRealtimeUpdates(
		not_null<UserData*> bot,
		Data::PeerUpdate::Flag flag) {
	return RealtimePeerUpdates(
		PeerChangesTag(),
		bot->session().changes(),
		flag
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		return (update.peer.get() == bot.get());
	});
}

[[nodiscard]] Tgw::Runtime *PageRuntime(Page *page) {
	return page ? (page->*Get(PageRuntimeTag())).get() : nullptr;
}

[[nodiscard]] Ui::RpWidget *PageBody(Page *page) {
	return page ? (page->*Get(PageBodyTag())).get() : nullptr;
}

[[nodiscard]] Ui::ScrollArea *PageScroll(Page *page) {
	return page ? (page->*Get(ContentScrollTag())).data() : nullptr;
}

[[nodiscard]] const BotProfileWidget &PageWidget(not_null<Page*> page) {
	return page.get()->*Get(PageWidgetTag());
}

[[nodiscard]] int PageMaxVisible(not_null<Page*> page) {
	return (page.get()->*Get(ContentMaxVisibleTag())).current();
}

// BotWidgetPage::viewportHeight(): the layer's visible height once it was
// applied, else the scroll's.
[[nodiscard]] int PageViewport(not_null<Page*> page) {
	const auto applied = PageMaxVisible(page);
	const auto scroll = PageScroll(page);
	return (applied > 0) ? applied : scroll ? scroll->height() : 0;
}

[[nodiscard]] Info::ContentWidget *WrapContent(Info::WrapWidget *wrap) {
	return wrap ? (wrap->*Get(WrapContentTag())).data() : nullptr;
}

[[nodiscard]] Info::WrapWidget *WrapOf(QWidget *widget) {
	for (auto w = widget ? widget->parentWidget() : nullptr
		; w
		; w = w->parentWidget()) {
		if (const auto wrap = dynamic_cast<Info::WrapWidget*>(w)) {
			return wrap;
		}
	}
	return nullptr;
}

[[nodiscard]] QString PeerText(PeerId peer) {
	return peer ? NumberText(qint64(peer.value)) : u"none"_q;
}

[[nodiscard]] QString KeyText(GlobalMsgId key) {
	return u"%1:%2@%3"_q.arg(
		PeerText(key.itemId.peer),
		NumberText(qint64(key.itemId.msg.bare)),
		QString::number(key.sessionUniqueId));
}

[[nodiscard]] QString AddressText(const void *address) {
	return address
		? (u"0x"_q + QString::number(quint64(quintptr(address)), 16))
		: u"none"_q;
}

[[nodiscard]] QJsonValue Since(crl::time from, crl::time at) {
	return (from && at)
		? QJsonValue(qint64(at - from))
		: QJsonValue(QJsonValue::Null);
}

[[nodiscard]] QJsonValue OptionalBool(std::optional<bool> value) {
	return value ? QJsonValue(*value) : QJsonValue(QJsonValue::Null);
}

[[nodiscard]] QJsonValue OptionalNumber(std::optional<double> value) {
	return value ? QJsonValue(*value) : QJsonValue(QJsonValue::Null);
}

[[nodiscard]] QString ValueText(const QJsonValue &value) {
	return value.isString()
		? value.toString()
		: QString::fromUtf8(QJsonDocument(QJsonArray{ value }).toJson(
			QJsonDocument::Compact));
}

[[nodiscard]] QJsonArray PointArray(QPoint point) {
	return QJsonArray{ point.x(), point.y() };
}

[[nodiscard]] QJsonArray PointArray(QPointF point) {
	return QJsonArray{ point.x(), point.y() };
}

[[nodiscard]] QJsonArray RectFArray(QRectF rect) {
	return QJsonArray{ rect.x(), rect.y(), rect.width(), rect.height() };
}

[[nodiscard]] QJsonObject ContentAreaObject(Tgw::ContentSafeArea area) {
	return QJsonObject{
		{ u"top"_q, area.top },
		{ u"bottom"_q, area.bottom },
		{ u"cornerLeft"_q, area.cornerLeft },
		{ u"cornerRight"_q, area.cornerRight },
	};
}

[[nodiscard]] QJsonObject SizeObject(const Tgw::RendererSize &size) {
	return QJsonObject{
		{ u"width"_q, size.width },
		{ u"viewport"_q, size.viewport },
		{ u"maxHeight"_q, size.maxHeight },
		{ u"cardWidth"_q, size.cardWidth },
		{ u"scale"_q, size.scale },
		{ u"page"_q, size.page },
	};
}

// The launch's chat, loaded as a user in the fixture's session, or null.
[[nodiscard]] UserData *LoadedBot(const ConformanceState &state) {
	const auto session = state.fixture
		? WidgetFixtureSession(*state.fixture)
		: nullptr;
	const auto id = state.args.chat;
	return (session && peerIsUser(id))
		? session->data().userLoaded(peerToUser(id))
		: nullptr;
}

[[nodiscard]] Window::SessionController *Navigation(
		const ConformanceState &state) {
	return state.fixture
		? WidgetFixtureNavigation(*state.fixture)
		: nullptr;
}

[[nodiscard]] QWidget *FixtureWindow(const ConformanceState &state) {
	const auto navigation = Navigation(state);
	return navigation ? navigation->widget().get() : nullptr;
}

// Every Info layer's wrap of |bot|'s profile in |window|.
[[nodiscard]] std::vector<Info::WrapWidget*> ProfileWraps(
		QWidget *window,
		PeerData *bot) {
	auto result = std::vector<Info::WrapWidget*>();
	if (!window || !bot) {
		return result;
	}
	for (const auto layer : FindAll<Info::LayerWidget>(window)) {
		for (const auto wrap : FindAll<Info::WrapWidget>(layer)) {
			if ((wrap->wrap() == Info::Wrap::Layer)
				&& (wrap->key().peer() == bot)) {
				result.push_back(wrap);
			}
		}
	}
	return result;
}

[[nodiscard]] std::vector<Info::WrapWidget*> BotWraps(
		const ConformanceState &state) {
	return ProfileWraps(FixtureWindow(state), LoadedBot(state));
}

// The native profile of the one Info layer in |wraps|, or null.
[[nodiscard]] Native *SoleNative(
		const std::vector<Info::WrapWidget*> &wraps) {
	return (wraps.size() == 1)
		? dynamic_cast<Native*>(WrapContent(wraps.front()))
		: nullptr;
}

[[nodiscard]] QString ContentText(Info::ContentWidget *content) {
	return content ? WidgetDescription(content) : u"none"_q;
}

// The admitted page while it is still its wrap's content, or null.
[[nodiscard]] Page *CurrentPage(const ProfileRun &profile) {
	const auto page = profile.page.data();
	const auto wrap = page ? WrapOf(page) : nullptr;
	return (wrap && (WrapContent(wrap) == page)) ? page : nullptr;
}

// Why the launch's chat cannot be a profile run's bot, or empty.
[[nodiscard]] QString BotRefusal(const ConformanceState &state) {
	const auto chat = PeerText(state.args.chat);
	const auto user = LoadedBot(state);
	if (!WidgetFixtureSession(*state.fixture)) {
		return u"the fixture has no session"_q;
	} else if (!Navigation(state)) {
		return u"the fixture has no session controller to open the "
			u"profile with"_q;
	} else if (!user) {
		return u"the launch's chat %1 is no user loaded in the "
			u"fixture's session"_q.arg(chat);
	} else if (!user->isBot()) {
		return u"the launch's chat %1 is no bot"_q.arg(chat);
	} else if (user->isInaccessible()) {
		return u"the bot %1 is inaccessible, so its profile widget "
			u"is never set"_q.arg(chat);
	}
	const auto unavailable = user->computeUnavailableReason();
	if (unavailable.isEmpty()) {
		return QString();
	}
	return u"the bot %1 is unavailable here (%2), so its page is never "
		u"shown"_q.arg(chat, unavailable);
}

// Whether |value| is still the value |profile| installed: the revision
// UserData::setBotProfileWidget() stamped it with, which Info's page
// matches its own by. A data-only change (the same payload and flags,
// other chat or public data) keeps the revision; a new definition gets a
// new one, and a removal leaves none. The case's own copy before the
// setter stored it has revision 0, which the setter never stores.
[[nodiscard]] bool StillInstalled(
		const ProfileRun &profile,
		const BotProfileWidget *value) {
	return value
		&& profile.installed
		&& profile.installed->revision
		&& (value->revision == profile.installed->revision);
}

// The revision of the installed value, null before the setter stored it.
[[nodiscard]] QJsonValue RevisionValue(const ProfileRun &profile) {
	const auto &installed = profile.installed;
	return (installed && installed->revision)
		? QJsonValue(installed->revision)
		: QJsonValue(QJsonValue::Null);
}

// The page of the installed value in the bot's profile layer, with its
// runtime, or null.
[[nodiscard]] Page *MatchingPage(
		const ConformanceState &state,
		const ProfileRun &profile) {
	for (const auto wrap : BotWraps(state)) {
		const auto page = dynamic_cast<Page*>(WrapContent(wrap));
		if (page
			&& StillInstalled(profile, &PageWidget(page))
			&& PageRuntime(page)) {
			return page;
		}
	}
	return nullptr;
}

// What shows the bot's profile now, for a wait's details.
[[nodiscard]] QString ShownText(const ConformanceState &state) {
	const auto bot = LoadedBot(state);
	const auto wraps = BotWraps(state);
	const auto own = bot && bot->botProfileWidget();
	auto contents = QStringList();
	for (const auto wrap : wraps) {
		contents.push_back(ContentText(WrapContent(wrap)));
	}
	return u"layers=%1 content=[%2] widget=%3"_q.arg(
		NumberText(int(wraps.size())),
		contents.join(u"; "_q),
		own ? u"present"_q : u"absent"_q);
}

void ProfileRow(
		const ConformanceRun &run,
		const QString &stage,
		QJsonObject fields) {
	fields.insert(u"run"_q, run.key);
	fields.insert(u"stage"_q, stage);
	Row(u"CONFORMANCE_PROFILE"_q, fields);
}

// ---------------------------------------------------------------------
// The open.

// A synchronous FullInfo emission of the bot since the boundary: the
// application of a full-user reply, which ApiWrap::gotUserFull() emits
// right after Data::ApplyUserUpdate(), before the batched notification is
// delivered. The first is the one the open is admitted on, whatever the
// bot's full-update time says; that time and the batched notifications
// delivered before it are kept as diagnostics.
void CountApplication(ProfileRun &profile, not_null<UserData*> bot) {
	++profile.applications;
	if (!profile.applied) {
		profile.applied = profile.applications;
		profile.appliedFull = FullMarker(bot);
		profile.fullAt = crl::now();
		profile.batchedBefore = profile.fullInfo;
		profile.staleBefore = profile.staleFullInfo;
	}
}

// A batched FullInfo notification of the bot since the boundary, only a
// diagnostic: stale when the bot's full-update time has not moved past the
// boundary's, as for one queued for a read applied before the boundary, or
// for an application within the boundary's millisecond or coalesced with
// such a notification, which this time cannot tell apart.
void CountFullInfo(ProfileRun &profile, not_null<UserData*> bot) {
	++profile.fullInfo;
	if (FullMarker(bot) <= profile.boundaryFull) {
		++profile.staleFullInfo;
	}
}

// The campaign's control, if any, then the admission boundary, the
// observations and the open, in one turn: the control's own synchronous
// emissions precede the observation, and a pending request the open joins
// is applied after the boundary as well.
void OpenProfile(ConformanceState &state, ConformanceRun &run) {
	state.currentRun = run.key;
	run.progress = u"opening the bot's profile"_q;
	auto &profile = *run.profile;
	profile.bot = state.args.chat;
	StartFixtureWait(profile.wait);
	const auto refusal = BotRefusal(state);
	if (!refusal.isEmpty()) {
		run.notRun = u"not opened: "_q + refusal;
		return;
	}
	const auto bot = not_null(LoadedBot(state));
	if (const auto &control = state.args.beforeProfileOpen) {
		profile.controls.push_back(u"beforeProfileOpen"_q);
		control(run.key, bot);
	}
	profile.openedAt = crl::now();
	profile.boundaryFull = FullMarker(bot);
	const auto raw = run.profile.get();
	BotRealtimeUpdates(
		bot,
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::on_next([=] {
		CountApplication(*raw, bot);
	}, profile.observation);
	bot->session().changes().peerUpdates(
		bot,
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::on_next([=] {
		CountFullInfo(*raw, bot);
	}, profile.observation);
	profile.opened = true;
	Navigation(state)->showPeerInfo(
		bot,
		Window::SectionShow(
			anim::type::instant,
			anim::activation::background));
}

[[nodiscard]] bool OpenDecided(
		const ConformanceState &state,
		ConformanceRun &run) {
	if (!run.notRun.isEmpty()) {
		return true;
	}
	auto &profile = *run.profile;
	const auto bot = LoadedBot(state);
	const auto native = SoleNative(BotWraps(state));
	const auto own = bot && bot->botProfileWidget();
	profile.wait.details = u"realtime=%1 applied=%2 batched=%3 stale=%4 "
		u"%5"_q.arg(
			NumberText(profile.applications),
			NumberText(profile.applied),
			NumberText(profile.fullInfo),
			NumberText(profile.staleFullInfo),
			ShownText(state));
	return ((profile.applied > 0) && (native || own))
		|| FixtureBoundReached(profile.wait, kOpenBound);
}

// Why the open is not admitted, or empty: it needs one Info layer of the
// bot's profile showing its native profile after a full-user reply's
// synchronous application after the boundary, and no profile widget of
// the bot's own, whose live page would share the case's key.
[[nodiscard]] QString OpenRefusal(
		const ConformanceState &state,
		ProfileRun &profile) {
	const auto bot = LoadedBot(state);
	const auto wraps = BotWraps(state);
	const auto content = (wraps.size() == 1)
		? WrapContent(wraps.front())
		: nullptr;
	const auto waited = crl::now() - profile.wait.started;
	profile.layers = int(wraps.size());
	profile.native = ContentText(content);
	if (!bot) {
		return u"not admitted: the bot is no longer loaded"_q;
	} else if (!profile.applied) {
		return u"not admitted: no full-user reply of the bot was "
			u"applied after the open's admission boundary within "
			u"%1 ms (no synchronous "
			u"Data::PeerUpdate::Flag::FullInfo emission since "
			u"it; %2 batched notifications delivered, %3 of them "
			u"stale, which admit nothing): %4"_q.arg(
				NumberText(waited),
				NumberText(profile.fullInfo),
				NumberText(profile.staleFullInfo),
				profile.wait.details);
	} else if (bot->botProfileWidget()) {
		return u"not admitted: the bot's full user carries a profile "
			u"widget of its own, whose page would share the "
			u"case's key; the launch needs a Test bot without "
			u"one"_q;
	} else if (wraps.size() != 1) {
		return u"not admitted: %1 Info layers show the bot's profile "
			u"in the fixture's window, not one: %2"_q.arg(
				NumberText(int(wraps.size())),
				profile.wait.details);
	} else if (!SoleNative(wraps)) {
		return u"not admitted: the bot's profile layer shows %1, not "
			u"its native profile"_q.arg(profile.native);
	}
	return QString();
}

// The boundary, relative to which every time of the open is given: the
// bot's full-update time then (0 or less unless a control set it ahead;
// null for a bot never read in full), a diagnostic, and the controls that
// ran before it.
[[nodiscard]] QJsonObject BoundaryObject(const ProfileRun &profile) {
	const auto last = profile.boundaryFull
		? QJsonValue(qint64(profile.boundaryFull - profile.openedAt))
		: QJsonValue(QJsonValue::Null);
	const auto controls = QJsonArray::fromStringList(profile.controls);
	return QJsonObject{
		{ u"lastFullMs"_q, last },
		{ u"controls"_q, controls },
	};
}

// The synchronous application the open was admitted on, null without one:
// its ordinal among the bot's realtime FullInfo emissions since the
// boundary and its time; then diagnostics, never read by the admission:
// the bot's full-update time then, whether it had moved past the
// boundary's, and the batched notifications delivered before it.
[[nodiscard]] QJsonValue AdmittedOnValue(const ProfileRun &profile) {
	if (!profile.applied) {
		return QJsonValue(QJsonValue::Null);
	}
	const auto marker = profile.appliedFull
		? QJsonValue(qint64(profile.appliedFull - profile.openedAt))
		: QJsonValue(QJsonValue::Null);
	const auto moved = (profile.appliedFull > profile.boundaryFull);
	return QJsonObject{
		{ u"realtime"_q, profile.applied },
		{ u"appliedMs"_q, Since(profile.openedAt, profile.fullAt) },
		{ u"markerMs"_q, marker },
		{ u"markerMoved"_q, moved },
		{ u"batchedBefore"_q, profile.batchedBefore },
		{ u"staleBefore"_q, profile.staleBefore },
	};
}

[[nodiscard]] QJsonObject OpenObject(const ProfileRun &profile) {
	const auto started = profile.openedAt;
	return QJsonObject{
		{ u"requested"_q, profile.opened },
		{ u"boundary"_q, BoundaryObject(profile) },
		{ u"realtimeFullInfo"_q, profile.applications },
		{ u"fullInfo"_q, profile.fullInfo },
		{ u"staleFullInfo"_q, profile.staleFullInfo },
		{ u"admittedOn"_q, AdmittedOnValue(profile) },
		{ u"fullMs"_q, Since(started, profile.fullAt) },
		{ u"layers"_q, profile.layers },
		{ u"content"_q, profile.native },
		{ u"admitted"_q, profile.admitted },
		{ u"admittedMs"_q, Since(started, profile.admittedAt) },
	};
}

// A refused open closes the profile at once: nothing was armed yet.
void CheckOpened(ConformanceState &state, ConformanceRun &run) {
	auto &profile = *run.profile;
	if (run.notRun.isEmpty()) {
		run.notRun = OpenRefusal(state, profile);
		profile.admitted = run.notRun.isEmpty();
	}
	if (profile.admitted) {
		profile.admittedAt = crl::now();
		run.progress = u"profile open, full user read"_q;
	}
	auto fields = OpenObject(profile);
	fields.insert(u"bot"_q, PeerText(profile.bot));
	fields.insert(u"notRun"_q, run.notRun);
	ProfileRow(run, u"open"_q, fields);
	if (!profile.admitted) {
		CloseProfileRun(state, run, u"open"_q);
	}
}

// ---------------------------------------------------------------------
// The case.

// The entry's HTML packed as the server packs a payload, with its kind's
// flags and its first spec's state.
[[nodiscard]] BotProfileWidget CaseWidget(
		const ManifestTest &test,
		const QByteArray &payload) {
	const auto &fields = test.message.fields;
	return {
		.payload = payload,
		.chatData = fields.state.chatData,
		.publicData = fields.state.publicData,
		.canQuery = fields.flags.canQuery,
		.backgroundQuery = fields.flags.backgroundQuery,
	};
}

// What the registrations under the page's key took so far: the tap's
// selected factories, the host watch's applied constructions and the
// played bot's requests. Only reads.
[[nodiscard]] QJsonObject HoldingObject(const ConformanceRun &run) {
	const auto &message = *run.message;
	const auto tap = message.tap
		? ReadWidgetOps(*message.tap)
		: WidgetOpsReading();
	const auto hosts = message.host
		? int(ReadWidgetHost(*message.host).applied.size())
		: 0;
	const auto requests = run.bot
		? int(ReadWidgetBot(*run.bot).size())
		: 0;
	return QJsonObject{
		{ u"factoriesSelected"_q, tap.factoriesSelected },
		{ u"hostsApplied"_q, hosts },
		{ u"botRequests"_q, requests },
	};
}

[[nodiscard]] QJsonObject WidgetObject(const BotProfileWidget &widget) {
	return QJsonObject{
		{ u"revision"_q, widget.revision },
		{ u"payloadBytes"_q, int(widget.payload.size()) },
		{ u"canQuery"_q, widget.canQuery },
		{ u"backgroundQuery"_q, widget.backgroundQuery },
		{ u"chatData"_q, widget.chatData.has_value() },
		{ u"publicData"_q, widget.publicData.has_value() },
	};
}

// The bot's value got a new definition, or none, while the run owned the
// page's key, inside the setter that changed it: before Info's queued
// refresh can build a page of the new value, the run is interrupted, its
// registrations' takings kept, the profile closed (the new value left in
// place, the tap and host watch disarmed), and the played bot disarmed
// after that close.
void Interrupt(
		ConformanceState &state,
		ConformanceRun &run,
		const BotProfileWidget *now) {
	auto &profile = *run.profile;
	profile.replaced = true;
	profile.replacedAt = crl::now();
	profile.replacedDuring = run.progress;
	profile.replacement = now ? std::make_optional(*now) : std::nullopt;
	profile.replacedHolding = HoldingObject(run);
	const auto by = now
		? u"by another definition, revision %1"_q.arg(now->revision)
		: u"by no value"_q;
	if (run.notRun.isEmpty()) {
		run.notRun = u"interrupted: the bot's profile widget was "
			u"replaced (%1) while the page's key was armed "
			u"(%2); the replacement was left in place and the "
			u"run's registrations retired before a page of it "
			u"was built"_q.arg(by, profile.replacedDuring);
	}
	run.progress = u"interrupted"_q;
	CloseProfileRun(state, run, u"replaced"_q);
	if (run.bot) {
		DisarmWidgetBot(run.message->key);
	}
	auto fields = QJsonObject{
		{ u"during"_q, profile.replacedDuring },
		{ u"value"_q, now
			? QJsonValue(WidgetObject(*now))
			: QJsonValue(QJsonValue::Null) },
		{ u"holding"_q, profile.replacedHolding },
		{ u"notRun"_q, run.notRun },
	};
	ProfileRow(run, u"replaced"_q, fields);
}

// Watches the bot's value from right after the set, synchronously, until
// the run's close. The setter announces a new definition (a new revision)
// or a removal with BotProfileWidget, which interrupts the run unless the
// installed revision is still there; a data-only change of that revision
// it announces only on BotInfo::profileWidgetDataChanges(), and the page
// and its host carry it live: it interrupts nothing and is counted.
void WatchOwnership(
		ConformanceState &state,
		ConformanceRun &run,
		not_null<UserData*> bot) {
	const auto raw = &state;
	const auto index = int(&run - state.runs.data());
	BotRealtimeUpdates(
		bot,
		Data::PeerUpdate::Flag::BotProfileWidget
	) | rpl::on_next([=] {
		auto &owner = raw->runs[index];
		const auto &profile = *owner.profile;
		const auto now = bot->botProfileWidget();
		if (!profile.closed && !StillInstalled(profile, now)) {
			Interrupt(*raw, owner, now);
		}
	}, run.profile->ownership);
	bot->botInfo->profileWidgetDataChanges(
	) | rpl::on_next([=] {
		++raw->runs[index].profile->dataChanges;
	}, run.profile->ownership);
}

// Arms the page's key in the run's fixture record, then sets the value and
// watches it; the page the setter's change rebuilds builds its host only
// later. The value the setter stored, with the revision it stamped, must
// carry the case's definition and data, and becomes the installed value.
// A failure before the arming closes the profile at once.
void SetCase(ConformanceState &state, ConformanceRun &run) {
	run.progress = u"setting the case"_q;
	auto &profile = *run.profile;
	auto &message = *run.message;
	const auto &test = state.tests[run.test];
	StartFixtureWait(profile.wait);
	const auto bot = LoadedBot(state);
	const auto payload = PackWidgetPayload(test.html);
	if (!bot) {
		run.notRun = u"not set: the bot is no longer loaded"_q;
		CloseProfileRun(state, run, u"set"_q);
		return;
	} else if (payload.isEmpty()
		|| (Tgw::UnpackPayload(payload) != test.html)) {
		run.notRun = u"not set: the zlib payload does not unpack to "
			u"the file's bytes"_q;
		CloseProfileRun(state, run, u"set"_q);
		return;
	}
	const auto widget = CaseWidget(test, payload);
	message.html = test.html;
	message.fields = test.message.fields;
	message.payloadBytes = int(payload.size());
	message.key = GlobalMsgId{
		.itemId = FullMsgId(bot->id, MsgId()),
		.sessionUniqueId = bot->session().uniqueId(),
	};
	StartFixtureWait(message.wait);
	message.tap = ArmWidgetOpsTap(message.key);
	message.watchHost = WidgetHostOverride();
	message.host = ArmWidgetHostWatch(message.key, *message.watchHost);
	message.armed = true;
	run.bot = ArmWidgetBot(message.key, test.bot);
	profile.installed = widget;
	profile.setAt = crl::now();
	bot->setBotProfileWidget(widget);
	const auto now = bot->botProfileWidget();
	const auto defined = now && now->sameDefinition(widget);
	if (defined) {
		profile.installed = *now;
	}
	const auto left = !now
		? u"no value"_q
		: !defined
		? u"another definition"_q
		: ((now->chatData != widget.chatData)
			|| (now->publicData != widget.publicData))
		? u"other chat or public data"_q
		: QString();
	if (!left.isEmpty()) {
		run.notRun = u"not set: UserData::setBotProfileWidget() left "
			u"%1"_q.arg(left);
		return;
	}
	profile.set = true;
	WatchOwnership(state, run, not_null(bot));
	if (const auto &control = state.args.afterProfileSet) {
		profile.controls.push_back(u"afterProfileSet"_q);
		control(run.key, not_null(bot));
	}
}

[[nodiscard]] bool PageDecided(
		const ConformanceState &state,
		ConformanceRun &run) {
	if (!run.notRun.isEmpty()) {
		return true;
	}
	auto &profile = *run.profile;
	profile.wait.details = ShownText(state);
	return MatchingPage(state, profile)
		|| FixtureBoundReached(profile.wait, kWidgetLayoutBound);
}

// Admits the page of the case: its runtime's context becomes the run's,
// and the case's HTML and the page's key are checked on the runtime.
void AdmitPage(const ConformanceState &state, ConformanceRun &run) {
	auto &profile = *run.profile;
	auto &message = *run.message;
	const auto page = MatchingPage(state, profile);
	if (!page) {
		const auto waited = crl::now() - profile.wait.started;
		run.notRun = u"not admitted: no BotWidgetPage of the case in "
			u"the bot's profile layer within %1 ms: %2"_q.arg(
				NumberText(waited),
				profile.wait.details);
		return;
	}
	const auto runtime = PageRuntime(page);
	const auto context = runtime->*Get(RuntimeContextTag());
	const auto key = (runtime->*Get(RuntimeTestKeyTag()))();
	const auto &html = state.tests[run.test].html;
	profile.page = page;
	profile.pageAt = crl::now();
	profile.pageText = WidgetDescription(page);
	profile.runtimeKey = KeyText(key);
	profile.keyMatches = (key == message.key);
	profile.htmlMatches = runtime->matches(html, context);
	run.context = context;
	message.shape = u"profile page %1 of bot %2, key %3, payload %4 "
		u"bytes"_q.arg(
			profile.pageText,
			PeerText(profile.bot),
			KeyText(message.key),
			NumberText(message.payloadBytes));
	if (!*profile.keyMatches) {
		const auto detail = u"the page's runtime has key %1, not the "
			u"armed %2"_q.arg(
				profile.runtimeKey,
				KeyText(message.key));
		AddRefusal(run, u"page-key-mismatch"_q, detail);
	}
	if (!*profile.htmlMatches) {
		const auto detail = u"the page's runtime holds other HTML "
			u"than the case's file"_q;
		AddRefusal(run, u"page-html-mismatch"_q, detail);
	}
	run.progress = u"page shown"_q;
}

void CheckPage(const ConformanceState &state, ConformanceRun &run) {
	auto &profile = *run.profile;
	const auto &message = *run.message;
	if (run.notRun.isEmpty()) {
		AdmitPage(state, run);
	}
	const auto fields = QJsonObject{
		{ u"set"_q, profile.set },
		{ u"revision"_q, RevisionValue(profile) },
		{ u"key"_q, KeyText(message.key) },
		{ u"payloadBytes"_q, message.payloadBytes },
		{ u"pageMs"_q, Since(profile.setAt, profile.pageAt) },
		{ u"page"_q, profile.pageText },
		{ u"runtimeKey"_q, profile.runtimeKey },
		{ u"keyMatches"_q, OptionalBool(profile.keyMatches) },
		{ u"htmlMatches"_q, OptionalBool(profile.htmlMatches) },
		{ u"notRun"_q, run.notRun },
	};
	ProfileRow(run, u"set"_q, fields);
}

// ---------------------------------------------------------------------
// The page snapshot.

[[nodiscard]] QJsonObject LogicalObject(not_null<Page*> page) {
	const auto body = PageBody(page);
	const auto scroll = PageScroll(page);
	const auto top = page.get()->*Get(PageChromeTopTag());
	const auto bottom = page.get()->*Get(PageChromeBottomTag());
	return QJsonObject{
		{ u"width"_q, body->width() },
		{ u"viewport"_q, PageViewport(page) },
		{ u"maxVisibleHeight"_q, PageMaxVisible(page) },
		{ u"scrollHeight"_q, scroll ? scroll->height() : 0 },
		{ u"scrollTop"_q, scroll ? scroll->scrollTop() : 0 },
		{ u"bodyHeight"_q, body->height() },
		{ u"chromeTop"_q, top },
		{ u"chromeBottom"_q, bottom },
	};
}

// What the runtime holds: its size, viewport and content safe area as set
// and as last sent to its host.
[[nodiscard]] QJsonObject RuntimeObject(not_null<Tgw::Runtime*> runtime) {
	const auto raw = runtime.get();
	const auto area = raw->*Get(RuntimeSafeAreaTag());
	const auto sent = raw->*Get(RuntimeHostSafeAreaTag());
	const auto viewport = raw->*Get(RuntimeViewportTag());
	const auto hostViewport = raw->*Get(RuntimeHostViewportTag());
	return QJsonObject{
		{ u"state"_q, RuntimeStateName(raw->state()) },
		{ u"width"_q, raw->*Get(RuntimeWidthTag()) },
		{ u"maxHeight"_q, raw->*Get(RuntimeMaxHeightTag()) },
		{ u"viewportHeight"_q, viewport },
		{ u"hostViewportHeight"_q, hostViewport },
		{ u"contentSafeArea"_q, ContentAreaObject(area) },
		{ u"hostContentSafeArea"_q, ContentAreaObject(sent) },
	};
}

[[nodiscard]] std::optional<Tgw::RendererSize> LiveSize(
		not_null<Tgw::Runtime*> runtime) {
	const auto live = (runtime.get()->*Get(RuntimeLiveTag())).get();
	return live
		? std::make_optional(live->*Get(CoreSizeTag()))
		: std::nullopt;
}

[[nodiscard]] bool Within(double a, double b) {
	return std::abs(a - b) <= kCssTolerance;
}

// What the page's geometry gives in CSS px, as BotWidgetPage's own
// refreshGeometry() computes it, beside what the runtime holds and the
// live core was asked for.
[[nodiscard]] QJsonObject Snapshot(
		not_null<Page*> page,
		not_null<Tgw::Runtime*> runtime) {
	const auto raw = runtime.get();
	const auto scale = style::Scale();
	const auto width = Tgw::CssFromLogical(PageBody(page)->width());
	const auto hundredths = int64(PageViewport(page)) * 100 * 100 / scale;
	const auto viewport = std::min(
		double(hundredths) / 100.,
		Tgw::kPageMaxHeight);
	const auto top = page.get()->*Get(PageChromeTopTag());
	const auto bottom = page.get()->*Get(PageChromeBottomTag());
	const auto expected = Tgw::ContentSafeArea{
		.top = int(std::ceil(Tgw::CssFromLogical(top))),
		.bottom = int(std::ceil(Tgw::CssFromLogical(bottom))),
	};
	const auto held = raw->*Get(RuntimeViewportTag());
	const auto sent = raw->*Get(RuntimeHostViewportTag());
	const auto area = raw->*Get(RuntimeSafeAreaTag());
	const auto hostArea = raw->*Get(RuntimeHostSafeAreaTag());
	const auto size = LiveSize(runtime);
	const auto core = raw->core();
	const auto coreWidth = core
		? std::make_optional(core->width())
		: std::nullopt;
	const auto coreHeight = core ? core->height() : std::nullopt;
	const auto css = QJsonObject{
		{ u"width"_q, width },
		{ u"viewport"_q, viewport },
		{ u"contentSafeArea"_q, ContentAreaObject(expected) },
	};
	const auto coreObject = QJsonObject{
		{ u"address"_q, AddressText(core) },
		{ u"width"_q, OptionalNumber(coreWidth) },
		{ u"height"_q, OptionalNumber(coreHeight) },
	};
	const auto agrees = QJsonObject{
		{ u"width"_q, size && Within(size->width, width) },
		{ u"viewport"_q, size
			&& Within(size->viewport, viewport)
			&& Within(held, viewport) },
		{ u"hostViewport"_q, Within(sent, held) },
		{ u"contentSafeArea"_q, (area == expected)
			&& (hostArea == expected) },
		{ u"pageRequest"_q, size
			&& size->page
			&& Within(size->maxHeight, Tgw::kPageMaxHeight) },
	};
	return QJsonObject{
		{ u"read"_q, true },
		{ u"page"_q, WidgetDescription(page) },
		{ u"interfaceScale"_q, scale },
		{ u"devicePixelRatio"_q, style::DevicePixelRatio() },
		{ u"logical"_q, LogicalObject(page) },
		{ u"css"_q, css },
		{ u"runtime"_q, RuntimeObject(runtime) },
		{ u"liveSize"_q, size
			? QJsonValue(SizeObject(*size))
			: QJsonValue(QJsonValue::Null) },
		{ u"core"_q, coreObject },
		{ u"agrees"_q, agrees },
	};
}

// ---------------------------------------------------------------------
// The actions.

[[nodiscard]] QString ActionTitle(const ConformanceRun &run, int i) {
	return u"action #%1 %2"_q.arg(NumberText(i), run.actions[i].kind);
}

[[nodiscard]] QString StageName(
		const ConformanceRun &run,
		int i,
		const QString &what) {
	const auto title = ActionTitle(run, i);
	return Prefixed(run.key + u": "_q + title + u": "_q + what);
}

void Publish(ConformanceRun &run, int i) {
	run.actions[i].reading = run.profile->actions[i].json;
}

void EmitRow(const ConformanceRun &run, int i) {
	const auto &reading = run.actions[i];
	const auto fields = QJsonObject{
		{ u"run"_q, run.key },
		{ u"index"_q, i },
		{ u"kind"_q, reading.kind },
		{ u"performed"_q, reading.performed },
		{ u"refusal"_q, reading.refusal },
		{ u"skipReason"_q, reading.skipReason },
		{ u"reading"_q, reading.reading },
	};
	Row(u"CONFORMANCE_ACTION"_q, fields);
}

// The action's end: performed when |refusal| is empty, else refused by
// that name. Its row goes out now, unless its window of widget events is
// open: CloseWindow() sends it.
void Conclude(
		ConformanceRun &run,
		int i,
		const QString &refusal,
		const QString &detail) {
	auto &profile = *run.profile;
	auto &live = profile.actions[i];
	auto &reading = run.actions[i];
	const auto started = profile.actionsAt;
	live.finished = true;
	reading.performed = refusal.isEmpty();
	reading.refusal = refusal;
	if (!refusal.isEmpty()) {
		live.json.insert(u"refusalDetail"_q, detail);
	}
	const auto sinceInput = Since(live.gapFrom, live.firstAt);
	live.json.insert(u"firstEventMs"_q, Since(started, live.firstAt));
	live.json.insert(u"lastEventMs"_q, Since(started, live.lastAt));
	live.json.insert(u"sinceLastInputMs"_q, sinceInput);
	Publish(run, i);
	if (profile.window != i) {
		EmitRow(run, i);
	}
}

// Ends the open window: the trusted widget events since the tap's mark,
// then its row.
void CloseWindow(ConformanceRun &run) {
	auto &profile = *run.profile;
	if (profile.window < 0) {
		return;
	}
	const auto i = std::exchange(profile.window, -1);
	const auto reading = ReadWidgetOps(*run.message->tap);
	auto types = QJsonArray();
	for (const auto &type : reading.trustedEventTypes) {
		types.push_back(QString::fromStdString(type));
	}
	const auto trusted = QJsonObject{
		{ u"events"_q, reading.trustedEvents },
		{ u"clicks"_q, reading.trustedClicks },
		{ u"types"_q, types },
		{ u"windowMs"_q, qint64(crl::now() - profile.windowAt) },
	};
	profile.actions[i].json.insert(u"trusted"_q, trusted);
	Publish(run, i);
	EmitRow(run, i);
}

[[nodiscard]] bool GapKept(const ProfileRun &profile) {
	return !profile.lastInputAt
		|| (crl::now() - profile.lastInputAt >= kActionGap);
}

// Why the run's page can take no input now, or empty.
[[nodiscard]] QString LiveRefusal(const ConformanceRun &run) {
	const auto page = CurrentPage(*run.profile);
	const auto runtime = PageRuntime(page);
	const auto reading = ReadWidgetOps(*run.message->tap);
	if (!page) {
		return u"the admitted page is no longer its wrap's content"_q;
	} else if (!runtime) {
		return u"the page has no runtime"_q;
	} else if (runtime->state() != RuntimeState::Live) {
		const auto name = RuntimeStateName(runtime->state());
		return u"the runtime is "_q + name;
	} else if (WidgetTapCharged(reading)) {
		return DeathPlaceholder(true);
	}
	return QString();
}

[[nodiscard]] QString ActionSkip(
		const ConformanceState &state,
		const ConformanceRun &run,
		int i) {
	const auto skip = RunSkip(state, run);
	if (!skip.isEmpty()) {
		return skip;
	} else if (run.profile->actions[i].finished) {
		return u"not performed: "_q + run.actions[i].refusal;
	}
	return QString();
}

// The page chrome |hit| lies in, by name: empty for the body or for a
// widget outside the page.
[[nodiscard]] QString ChromeName(Page *page, QWidget *hit) {
	const auto title = (page->*Get(PageTitleTag())).get();
	const auto menu = (page->*Get(PageMenuToggleTag())).get();
	const auto back = (page->*Get(PageBackTag())).get();
	const auto close = (page->*Get(PageCloseTag())).get();
	const auto action = (page->*Get(PageActionTag())).get();
	const auto warning = (page->*Get(PageWarningTag())).get();
	const auto backing = (page->*Get(PageBackingTag())).get();
	const auto parts = std::array<std::pair<QWidget*, const char*>, 7>{ {
		{ title, "the title pill" },
		{ menu, "the menu button" },
		{ back, "the navigation button" },
		{ close, "the navigation button" },
		{ action, "the action button" },
		{ warning, "the warning" },
		{ backing, "the header backing" },
	} };
	const auto body = PageBody(page);
	for (auto w = hit; w; w = w->parentWidget()) {
		if (w == body) {
			return QString();
		}
		for (const auto &[widget, name] : parts) {
			if (widget && (w == widget)) {
				return QString::fromLatin1(name);
			}
		}
		if (w == page) {
			return u"the page's own chrome"_q;
		}
	}
	return QString();
}

[[nodiscard]] QJsonObject DeliveryObject(const QpaMouseDelivery &delivery) {
	return QJsonObject{
		{ u"sent"_q, delivery.sent },
		{ u"delivered"_q, delivery.delivered },
		{ u"accepted"_q, delivery.accepted },
		{ u"receiver"_q, delivery.receiver },
		{ u"receiverSpontaneous"_q, delivery.receiverSpontaneous },
		{ u"grabber"_q, delivery.grabber },
		{ u"windowEvents"_q, delivery.windowEvents },
		{ u"spontaneous"_q, delivery.spontaneous },
		{ u"local"_q, PointArray(delivery.local) },
		{ u"global"_q, PointArray(delivery.global) },
		{ u"refusal"_q, QpaMouseRefusalName(delivery.refusal) },
		{ u"reason"_q, delivery.reason },
	};
}

void PlanAction(
		ProfileRun::Action &live,
		ActionReading &reading,
		const QJsonObject &manifest) {
	live.manifest = manifest;
	live.tap = (reading.kind == u"tap"_q);
	live.json = QJsonObject{
		{ u"index"_q, reading.index },
		{ u"kind"_q, reading.kind },
		{ u"manifest"_q, manifest },
	};
	if (!live.tap) {
		const auto detail = u"a profile run performs manifest taps "
			u"alone; a %1 on the page is not performed, never "
			u"skipped"_q.arg(reading.kind);
		live.finished = true;
		reading.refusal = u"page-action-unsupported"_q;
		live.json.insert(u"refusalDetail"_q, detail);
	}
	reading.reading = live.json;
}

// CLIENTS.md performs the actions on a widget awaiting them: any other
// first result leaves every tap not performed, by name.
void StartActions(ConformanceRun &run) {
	auto &profile = *run.profile;
	profile.actionsAt = crl::now();
	run.progress = u"performing the actions"_q;
	for (auto i = 0; i != int(run.actions.size()); ++i) {
		if (!profile.actions[i].tap) {
			EmitRow(run, i);
		}
	}
	if (run.resultOutcome == u"awaiting"_q && !run.died) {
		return;
	}
	const auto death = run.died
		? (u", the widget died: "_q + run.dead)
		: QString();
	const auto detail = u"the first result wait ended [%1] with status "
		u"[%2]%3"_q.arg(
			run.resultOutcome,
			run.result.status,
			death);
	for (auto i = 0; i != int(run.actions.size()); ++i) {
		if (!profile.actions[i].finished) {
			Conclude(run, i, u"not-awaiting"_q, detail);
		}
	}
}

void MarkGap(ConformanceRun &run, int i) {
	auto &profile = *run.profile;
	profile.actions[i].gapFrom = profile.lastInputAt;
}

// The gap's end: the previous tap's window closed and the page still live.
void BeginTap(ConformanceRun &run, int i) {
	auto &profile = *run.profile;
	auto &live = profile.actions[i];
	CloseWindow(run);
	const auto began = crl::now();
	live.json.insert(u"gapMs"_q, Since(live.gapFrom, began));
	live.json.insert(u"beganMs"_q, Since(profile.actionsAt, began));
	const auto dead = LiveRefusal(run);
	if (!dead.isEmpty()) {
		Conclude(run, i, u"not-live"_q, dead);
	}
}

[[nodiscard]] QString UnresolvedText(
		const ConformanceResult &result,
		const QJsonValue &value) {
	if (result.present) {
		const auto names = result.targets.keys().join(u","_q);
		return u"[%1] names no target of the newest value (targets: "
			u"%2)"_q.arg(
				ValueText(value),
				names);
	} else if (!result.error.isEmpty()) {
		return u"the newest value is refused: "_q + result.error;
	}
	return u"the widget has no value of its own to take targets from"_q;
}

// The body's visible viewport in its own coordinates, the document's.
[[nodiscard]] QRect VisibleRect(not_null<Page*> page) {
	const auto body = PageBody(page);
	const auto scroll = PageScroll(page);
	const auto viewport = PageViewport(page);
	return QRect(
		0,
		scroll ? scroll->scrollTop() : 0,
		body->width(),
		scroll ? std::min(viewport, scroll->height()) : viewport);
}

// Why a tap at |local| of the body sends nothing, by name and detail, or
// empty ones: outside the visible viewport, or not the body under Qt's own
// hit test, the routing a press takes.
[[nodiscard]] std::pair<QString, QString> PlaceRefusal(
		not_null<Page*> page,
		QPoint local,
		QJsonObject &json) {
	const auto body = PageBody(page);
	const auto visible = VisibleRect(page);
	const auto window = body->window();
	const auto at = window->mapFromGlobal(body->mapToGlobal(local));
	const auto hit = window->childAt(at);
	const auto description = WidgetDescription(body);
	const auto hitText = hit ? WidgetDescription(hit) : u"none"_q;
	const auto chrome = ChromeName(page, hit);
	json.insert(u"local"_q, PointArray(local));
	json.insert(u"visible"_q, RectArray(visible));
	json.insert(u"body"_q, description);
	json.insert(u"hit"_q, hitText);
	json.insert(u"chrome"_q, chrome);
	if (!visible.contains(local)) {
		return {
			u"target-outside-viewport"_q,
			u"the target's centre at %1,%2 of the body is "
				u"outside its visible viewport %3: nothing "
				u"was sent"_q.arg(
					NumberText(local.x()),
					NumberText(local.y()),
					RectText(visible)),
		};
	} else if (hit == body) {
		return {};
	}
	const auto where = chrome.isEmpty()
		? QString()
		: (u", "_q + chrome);
	return {
		chrome.isEmpty() ? u"target-covered"_q : u"chrome-hit"_q,
		u"Qt's hit test at the target's centre finds %1%2, not the "
			u"page's body %3: nothing was sent"_q.arg(
				hitText,
				where,
				description),
	};
}

// One press and one release through Qt's own routing, at |local| of the
// body, and what each reached.
void Deliver(ConformanceRun &run, int i, QPoint local) {
	auto &profile = *run.profile;
	auto &live = profile.actions[i];
	const auto body = PageBody(CurrentPage(profile));
	const auto description = WidgetDescription(body);
	MarkWidgetOpsEvents(*run.message->tap);
	profile.window = i;
	profile.windowAt = live.firstAt = crl::now();
	auto sequence = QpaMouseSequence(body);
	const auto press = sequence.deliver({
		.type = QpaMouseType::Press,
		.point = local,
		.button = Qt::LeftButton,
		.buttons = Qt::LeftButton,
	});
	const auto release = sequence.deliver({
		.type = QpaMouseType::Release,
		.point = local,
		.button = Qt::LeftButton,
		.buttons = Qt::NoButton,
	});
	const auto end = sequence.end();
	profile.lastInputAt = live.lastAt = crl::now();
	live.json.insert(u"press"_q, DeliveryObject(press));
	live.json.insert(u"release"_q, DeliveryObject(release));
	live.json.insert(u"end"_q, QpaMouseEndText(end));
	if (!press.delivered || !release.delivered) {
		const auto detail = u"press{%1} release{%2}"_q.arg(
			QpaMouseDeliveryText(press),
			QpaMouseDeliveryText(release));
		Conclude(run, i, u"input-not-delivered"_q, detail);
	} else if ((press.receiver != description)
		|| (release.receiver != description)) {
		const auto detail = u"the press reached [%1] and the release "
			u"[%2], not the page's body [%3]"_q.arg(
				press.receiver,
				release.receiver,
				description);
		Conclude(run, i, u"receiver-not-body"_q, detail);
	} else {
		Conclude(run, i, QString(), QString());
	}
}

// The newest value's target, in the body's logical px, then the checks of
// where it lands, then the press and the release.
void PerformTap(ConformanceRun &run, int i) {
	auto &profile = *run.profile;
	auto &live = profile.actions[i];
	const auto dead = LiveRefusal(run);
	if (!dead.isEmpty()) {
		Conclude(run, i, u"not-live"_q, dead);
		return;
	}
	RefreshResult(run);
	const auto &result = run.result;
	const auto value = live.manifest.value(u"tap"_q);
	const auto target = result.present
		? TargetOf(result.targets, value)
		: std::nullopt;
	if (!target) {
		const auto detail = UnresolvedText(result, value);
		Conclude(run, i, u"target-unresolved"_q, detail);
		return;
	}
	const auto scale = style::Scale() / 100.;
	const auto local = QPoint(
		int(std::lround(target->point.x() * scale)),
		int(std::lround(target->point.y() * scale)));
	const auto aimed = QJsonObject{
		{ u"name"_q, target->name },
		{ u"point"_q, PointArray(target->point) },
		{ u"rect"_q, RectFArray(target->rect) },
		{ u"resultSerial"_q, result.serial },
	};
	live.json.insert(u"target"_q, aimed);
	const auto page = CurrentPage(profile);
	const auto [refusal, detail] = PlaceRefusal(page, local, live.json);
	if (!refusal.isEmpty()) {
		Conclude(run, i, refusal, detail);
		return;
	}
	Deliver(run, i, local);
}

void EndActions(ConformanceRun &run) {
	CloseWindow(run);
	auto performed = 0;
	auto refused = QStringList();
	for (const auto &action : run.actions) {
		if (action.performed) {
			++performed;
		} else {
			refused.push_back(u"#%1 %2 (%3)"_q.arg(
				NumberText(action.index),
				action.kind,
				action.refusal));
		}
	}
	run.progress = u"actions done"_q;
	const auto fields = QJsonObject{
		{ u"run"_q, run.key },
		{ u"actions"_q, int(run.actions.size()) },
		{ u"performed"_q, performed },
		{ u"notPerformed"_q, refused.join(u"; "_q) },
		{ u"elapsedMs"_q, Since(run.profile->actionsAt, crl::now()) },
	};
	Row(u"CONFORMANCE_ACTIONS"_q, fields);
}

[[nodiscard]] QJsonValue ObjectOrNull(const QJsonObject &object) {
	return object.isEmpty()
		? QJsonValue(QJsonValue::Null)
		: QJsonValue(object);
}

[[nodiscard]] QJsonObject CaseObject(
		const ProfileRun &profile,
		const WidgetFixtureMessage &message) {
	const auto installed = profile.installed;
	const auto key = installed ? KeyText(message.key) : QString();
	const auto query = installed && installed->canQuery;
	const auto background = installed && installed->backgroundQuery;
	return QJsonObject{
		{ u"set"_q, profile.set },
		{ u"revision"_q, RevisionValue(profile) },
		{ u"dataChanges"_q, profile.dataChanges },
		{ u"key"_q, key },
		{ u"payloadBytes"_q, message.payloadBytes },
		{ u"canQuery"_q, query },
		{ u"backgroundQuery"_q, background },
		{ u"pageMs"_q, Since(profile.setAt, profile.pageAt) },
		{ u"page"_q, profile.pageText },
		{ u"runtimeKey"_q, profile.runtimeKey },
		{ u"keyMatches"_q, OptionalBool(profile.keyMatches) },
		{ u"htmlMatches"_q, OptionalBool(profile.htmlMatches) },
	};
}

// The interruption, when the bot's value changed while the run owned the
// key: when and during what, the value found (null for none), whether it
// was left in place, and what the registrations had taken then and have
// taken now, equal unless something acquired them after it.
[[nodiscard]] QJsonValue ReplacementValue(const ConformanceRun &run) {
	const auto &profile = *run.profile;
	if (!profile.replaced) {
		return QJsonValue(QJsonValue::Null);
	}
	const auto &value = profile.replacement;
	const auto cleared = profile.cleanup.value(u"cleared"_q).toBool();
	return QJsonObject{
		{ u"afterSetMs"_q, Since(profile.setAt, profile.replacedAt) },
		{ u"during"_q, profile.replacedDuring },
		{ u"value"_q, value
			? QJsonValue(WidgetObject(*value))
			: QJsonValue(QJsonValue::Null) },
		{ u"preserved"_q, !cleared },
		{ u"holdingThen"_q, profile.replacedHolding },
		{ u"holdingNow"_q, HoldingObject(run) },
	};
}

[[nodiscard]] QJsonObject PageObject(const ConformanceRun &run) {
	const auto &profile = *run.profile;
	return QJsonObject{
		{ u"bot"_q, PeerText(profile.bot) },
		{ u"open"_q, OpenObject(profile) },
		{ u"case"_q, CaseObject(profile, *run.message) },
		{ u"snapshot"_q, ObjectOrNull(profile.snapshot) },
		{ u"replacement"_q, ReplacementValue(run) },
		{ u"cleanup"_q, ObjectOrNull(profile.cleanup) },
	};
}

// Hides the fixture window's layers at once, the profile's Info layer, its
// page and its runtime with them.
void CloseLayers(const ConformanceState &state, QJsonObject &cleanup) {
	const auto window = FixtureWindow(state);
	const auto navigation = Navigation(state);
	const auto controller = navigation ? &navigation->window() : nullptr;
	cleanup.insert(u"layersBefore"_q, int(BotWraps(state).size()));
	if (controller) {
		controller->hideSettingsAndLayer(anim::type::instant);
	}
	const auto pages = window ? int(FindAll<Page>(window).size()) : 0;
	cleanup.insert(u"layersHidden"_q, controller != nullptr);
	cleanup.insert(u"layersAfter"_q, int(BotWraps(state).size()));
	cleanup.insert(u"pagesAfter"_q, pages);
}

// Clears the bot's profile widget only while it is the revision |run|
// installed, whatever data-only changes it got; any other value, or none,
// is left and named.
void ClearValue(
		const ConformanceState &state,
		const ConformanceRun &run,
		const QString &path,
		QJsonObject &cleanup) {
	const auto bot = LoadedBot(state);
	const auto current = bot ? bot->botProfileWidget() : nullptr;
	const auto ours = StillInstalled(*run.profile, current);
	if (ours) {
		bot->setBotProfileWidget(std::nullopt);
	}
	const auto found = !bot
		? u"bot-gone"_q
		: ours
		? u"installed"_q
		: current
		? u"replaced"_q
		: u"absent"_q;
	cleanup.insert(u"cleared"_q, ours);
	cleanup.insert(u"found"_q, found);
	if (!ours) {
		Note(Prefixed(u"%1: at its close (%2) the bot's profile "
			u"widget was not the revision this run installed "
			u"(%3), so it was left as it was"_q.arg(
				run.key,
				path,
				found)));
	}
}

// The scheme the page's renderer was given, judged as ReadView() of
// test_widget_conformance.cpp judges a card's (CheckWidgetTheme()): a
// scheme that is not the run's theme is a measured runner refusal, never a
// condition waited for.
void ReadPageScheme(ConformanceRun &run) {
	auto &view = run.view;
	const auto latest = ReadWidgetOpsLatest(*run.message->tap);
	view.scheme = QString::fromStdString(latest.scheme);
	view.themeMessage = QString::fromStdString(latest.themeMessage);
	view.generation = latest.generation;
	view.schemeChanges = latest.schemeChanges;
	const auto theme = CheckWidgetTheme(latest, run.theme.toStdString());
	const auto detail = QString::fromStdString(theme.detail);
	if (theme.verdict == WidgetThemeVerdict::Wrong) {
		AddRefusal(run, u"scheme-mismatch"_q, detail);
	} else if ((theme.verdict == WidgetThemeVerdict::Unobserved)
		&& run.loaded
		&& !run.died) {
		AddRefusal(run, u"scheme-unmeasured"_q, detail);
	}
}

[[nodiscard]] bool ProfileRunTouched(const ConformanceRun &run) {
	if (!run.profile) {
		return false;
	}
	const auto &message = *run.message;
	return run.profile->opened || message.armed || message.tap;
}

[[nodiscard]] QString ProfileRunKey(const QString &id, const QString &theme) {
	return u"%1|%2|profile"_q.arg(id, theme);
}

[[nodiscard]] QString ProfileOmission(
		const ManifestTest &test,
		const QStringList &ids) {
	if (!test.profile || ids.contains(test.id)) {
		return QString();
	}
	return u"it is a bot profile page case (surface profile), which runs "
		u"only when the launch names its id in ids, on a launch "
		u"whose chat is a Test bot without a profile widget of its "
		u"own"_q;
}

[[nodiscard]] bool OmittedProfile(
		const ConformanceState &state,
		const OmittedRun &omitted) {
	return std::any_of(
		begin(state.tests),
		end(state.tests),
		[&](const ManifestTest &test) {
			return test.profile && (test.id == omitted.id);
		});
}

// ---------------------------------------------------------------------
// The self-checks.

// A profile entry, whose widths lack 390, and a chat entry.
constexpr auto kSelectionControl = std::array{
	R"({"id":"auto/q","set":"auto","file":"q.html","themes":["light"],)"
		R"("widths":[360,430],"surface":"profile","message":)"
		R"([{"kind":"profile-prestart","view":"before Start"}]})",
	R"({"id":"auto/d","set":"auto","file":"d.html","themes":["light"],)"
		R"("widths":[390]})",
};

// The probe's selection of kSelectionControl, in both themes, on |chat|
// with |ids|.
[[nodiscard]] std::unique_ptr<ConformanceState> ControlSelection(
		const ProfileSelectionProbe &probe,
		PeerId chat,
		const QStringList &ids) {
	auto result = std::make_unique<ConformanceState>();
	result->args.framework = u"v0.0.0"_q;
	result->args.chat = chat;
	result->args.ids = ids;
	result->fixture = MakeWidgetFixture({ .chat = chat });
	auto known = QSet<QString>();
	for (const auto json : kSelectionControl) {
		const auto entry = QJsonDocument::fromJson(QByteArray(json));
		auto test = probe.parse(entry.object(), known);
		test.html = QByteArray("<p>control</p>");
		test.read = true;
		result->tests.push_back(std::move(test));
	}
	probe.select(*result);
	return result;
}

// The selection's runs, a profile run's key and " page", a chat run's
// "<id>|<theme> chat", then each omission as
// "<id>|<theme>|<elsewhere or permanent>", " page" after a profile
// entry's.
[[nodiscard]] QJsonArray SelectionKeys(const ConformanceState &state) {
	auto result = QJsonArray();
	for (const auto &run : state.runs) {
		result.push_back(run.profile
			? (run.key + u" page"_q)
			: (run.id + u"|"_q + run.theme + u" chat"_q));
	}
	for (const auto &omitted : state.omitted) {
		const auto page = OmittedProfile(state, omitted)
			? u" page"_q
			: QString();
		result.push_back(u"%1|%2|%3%4"_q.arg(
			omitted.id,
			omitted.theme,
			omitted.elsewhere ? u"elsewhere"_q : u"permanent"_q,
			page));
	}
	return result;
}

[[nodiscard]] QStringList SelectionReasons(const ConformanceState &state) {
	auto result = QStringList();
	for (const auto &omitted : state.omitted) {
		result.push_back(omitted.reason);
	}
	return result;
}

// The first entry of |file|'s array |key|.
[[nodiscard]] QJsonObject FirstOf(
		const QJsonObject &file,
		const QString &key) {
	return file.value(key).toArray().at(0).toObject();
}

// The entry of |runs| with id |id|, or an empty one.
[[nodiscard]] QJsonObject RunWithId(
		const QJsonArray &runs,
		const QString &id) {
	for (const auto &run : runs) {
		const auto object = run.toObject();
		if (object.value(u"id"_q).toString() == id) {
			return object;
		}
	}
	return QJsonObject();
}

[[nodiscard]] QJsonArray ModelChecks() {
	return QJsonArray{
		QJsonArray{
			u"tw.surface"_q,
			u"surface"_q,
			u"pass"_q,
			QString(),
		},
	};
}

// The run file's note on a profile run's insets: the chat runs' caption
// and zero-inset rule is not its rule, measured chrome insets are
// permitted, and an absent required reading is still refused
// (SafeAreaRefusal() of test_widget_conformance_hosts.h).
[[nodiscard]] QString ProfileInsetNote() {
	return u"profile insets: the chat runs' caption and zero-inset "
		u"rule (safe-area-not-zero for a nonzero area outside the "
		u"safeArea entries) does not apply to a profile run. A page "
		u"has no caption (safeArea.caption is null), and its host's "
		u"content safe area is the page chrome's measured insets: "
		u"the header band, with any warning, at the top and the "
		u"Start, Restart or Open App button's band at the bottom (0 "
		u"without a button), no corners; its device safe area is "
		u"the host defaults' (all 0 on the desktop). "
		u"safeArea.applied records the content safe area each "
		u"construction of the page's host got, and measured chrome "
		u"insets, nonzero ones included, are permitted, never "
		u"safe-area-not-zero. An absent required measurement can "
		u"still be refused: a loaded profile run whose host watch "
		u"recorded no construction carries safe-area-unmeasured, as "
		u"a chat run does."_q;
}

// What the notes of a run file say about insets: whether the chat runs'
// caption and zero-inset statements are scoped to chat runs, whether any
// note states them for every run, and whether ProfileInsetNote() is there.
[[nodiscard]] QJsonObject InsetGuidance(const QJsonArray &notes) {
	const auto chatCaption = u"chat runs: every run's message "_q;
	const auto chatZero = u"A chat run that is no safeArea entry and "
		u"got a nonzero area carries safe-area-not-zero"_q;
	const auto anyCaption = u"every run's message "_q;
	const auto anyZero = u"A run that is no safeArea entry"_q;
	const auto insets = ProfileInsetNote();
	auto caption = false;
	auto zero = false;
	auto unscoped = false;
	auto profile = false;
	for (const auto &note : notes) {
		const auto text = note.toString();
		caption = caption || text.startsWith(chatCaption);
		zero = zero || text.contains(chatZero);
		unscoped = unscoped
			|| text.startsWith(anyCaption)
			|| text.contains(anyZero);
		profile = profile || (text == insets);
	}
	return QJsonObject{
		{ u"chatCaption"_q, caption },
		{ u"chatZeroInset"_q, zero },
		{ u"unscoped"_q, unscoped },
		{ u"profileInsets"_q, profile },
	};
}

} // namespace

void PrepareProfileRun(const ManifestTest &test, ConformanceRun &run) {
	if (!test.profile) {
		return;
	}
	run.key = ProfileRunKey(test.id, run.theme);
	run.message->name = run.key;
	run.profile = std::make_shared<ProfileRun>();
	for (auto &stage : run.stages) {
		stage.refusal = u"page-crop-unsupported"_q;
	}
}

QString ElsewhereReason(
		const ManifestTest &test,
		const WidgetConformanceArgs &args) {
	const auto unnamed = ProfileOmission(test, args.ids);
	return unnamed.isEmpty() ? ChatPartition(test, args.chat) : unnamed;
}

QString RunWidthsText(const ConformanceState &state, int width) {
	const auto page = [](const ConformanceRun &run) {
		return (run.profile != nullptr);
	};
	const auto pages = std::count_if(
		begin(state.runs),
		end(state.runs),
		page);
	return !pages
		? u"each at %1 CSS px"_q.arg(NumberText(width))
		: u"each chat run at %1 CSS px and each of the %2 profile "
			u"runs at its page's own width (its width "
			u"field)"_q.arg(
				NumberText(width),
				NumberText(pages));
}

QJsonObject ProfileOmittedEntry(
		const ConformanceState &state,
		const OmittedRun &omitted,
		QJsonObject entry) {
	if (OmittedProfile(state, omitted)) {
		entry.insert(u"width"_q, QJsonValue(QJsonValue::Null));
		entry.insert(u"surface"_q, u"profile"_q);
	}
	return entry;
}

QString ProfileFocusNote(const ConformanceState &state) {
	const auto pages = std::count_if(
		begin(state.runs),
		end(state.runs),
		[](const ConformanceRun &run) {
			return run.completed && (run.profile != nullptr);
		});
	return !pages
		? QString()
		: u" profilePages=%1: no compose field on a page, not "
			u"judged"_q.arg(NumberText(pages));
}

WidgetOpsSelfCheckRow CheckProfileSelection(
		const ProfileSelectionProbe &probe) {
	const auto user = peerFromUser(UserId(BareId(1)));
	const auto group = peerFromChat(ChatId(BareId(1)));
	const auto named = QStringList{ u"auto/q"_q };
	const auto all = ControlSelection(probe, user, {});
	const auto picked = ControlSelection(probe, user, named);
	const auto grouped = ControlSelection(probe, group, named);
	const auto allFile = probe.file(*all, u"self-check"_q);
	const auto pickedFile = probe.file(*picked, u"self-check"_q);
	const auto omitted = FirstOf(allFile, u"omittedRuns"_q);
	const auto incomplete = FirstOf(pickedFile, u"incompleteRuns"_q);
	const auto message = incomplete.value(u"message"_q).toObject();
	const auto allReasons = SelectionReasons(*all);
	const auto groupReasons = SelectionReasons(*grouped);
	const auto keys = QJsonObject{
		{ u"all"_q, SelectionKeys(*all) },
		{ u"named"_q, SelectionKeys(*picked) },
		{ u"grouped"_q, SelectionKeys(*grouped) },
	};
	const auto expected = QJsonObject{
		{ u"all"_q, QJsonArray{
			u"auto/d|light chat"_q,
			u"auto/d|dark chat"_q,
			u"auto/q|light|elsewhere page"_q,
			u"auto/q|dark|elsewhere page"_q,
		} },
		{ u"named"_q, QJsonArray{
			u"auto/q|light|profile page"_q,
			u"auto/q|dark|profile page"_q,
		} },
		{ u"grouped"_q, QJsonArray{
			u"auto/q|light|elsewhere page"_q,
			u"auto/q|dark|elsewhere page"_q,
		} },
	};
	const auto bot = u"the bot whose profile page opens"_q;
	const auto key = incomplete.value(u"key"_q).toString();
	const auto kind = message.value(u"kind"_q).toString();
	const auto passed = all->invalid.isEmpty()
		&& picked->invalid.isEmpty()
		&& grouped->invalid.isEmpty()
		&& (keys == expected)
		&& (allReasons.size() == 2)
		&& allReasons[0].contains(u"names its id in ids"_q)
		&& (groupReasons.size() == 2)
		&& groupReasons[0].contains(bot)
		&& omitted.value(u"width"_q).isNull()
		&& (omitted.value(u"surface"_q).toString() == u"profile"_q)
		&& (key == u"auto/q|light|profile"_q)
		&& incomplete.value(u"width"_q).isNull()
		&& (incomplete.value(u"surface"_q).toString() == u"profile"_q)
		&& incomplete.value(u"page"_q).isObject()
		&& (kind == u"profile-prestart"_q);
	return WidgetOpsSelfCheckRow{
		.name = Prefixed(u"profile selection self-check: a "
			u"profile entry runs only when ids names it, in "
			u"both themes, keyed without a width; every other "
			u"launch, and one on a group's chat, leaves it "
			u"elsewhere, written without a width and with its "
			u"surface"_q),
		.details = CompactJson(QJsonObject{
			{ u"keys"_q, keys },
			{ u"reasons"_q, QJsonArray::fromStringList(
				allReasons + groupReasons) },
			{ u"omittedEntry"_q, omitted },
			{ u"incomplete"_q, incomplete },
		}),
		.passed = passed,
	};
}

ConformanceRun ProfileModelRun() {
	auto result = ConformanceRun{
		.id = u"auto/p"_q,
		.set = u"auto"_q,
		.theme = u"light"_q,
		.key = ProfileRunKey(u"auto/p"_q, u"light"_q),
	};
	result.message = std::make_shared<WidgetFixtureMessage>();
	result.profile = std::make_shared<ProfileRun>();
	auto &profile = *result.profile;
	profile.bot = peerFromUser(UserId(BareId(1)));
	profile.opened = profile.admitted = profile.set = true;
	profile.applied = profile.applications = profile.fullInfo = 1;
	profile.installed = BotProfileWidget{
		.payload = QByteArray("x"),
		.revision = 1,
	};
	profile.pageText = u"Info::Profile::BotWidgetPage"_q;
	profile.snapshot = QJsonObject{ { u"read"_q, true } };
	result.result.present = true;
	result.result.status = u"done"_q;
	result.result.checks = ModelChecks();
	result.view.read = true;
	result.view.view = profile.pageText;
	result.height = 900.;
	result.width = 392;
	result.loaded = true;
	result.measured = true;
	result.completed = true;
	return result;
}

WidgetOpsSelfCheckRow CheckProfileRecord(const QJsonObject &file) {
	const auto runs = file.value(u"runs"_q).toArray();
	const auto guidance = InsetGuidance(file.value(u"notes"_q).toArray());
	const auto scoped = QJsonObject{
		{ u"chatCaption"_q, true },
		{ u"chatZeroInset"_q, true },
		{ u"unscoped"_q, false },
		{ u"profileInsets"_q, true },
	};
	const auto chat = RunWithId(runs, u"auto/x"_q);
	const auto page = RunWithId(runs, u"auto/p"_q);
	const auto chatView = chat.value(u"view"_q).toObject();
	const auto pageView = page.value(u"view"_q).toObject();
	const auto record = page.value(u"page"_q).toObject();
	const auto open = record.value(u"open"_q).toObject();
	const auto pageCase = record.value(u"case"_q).toObject();
	const auto snapshot = record.value(u"snapshot"_q).toObject();
	const auto admittedOn = open.value(u"admittedOn"_q).toObject();
	const auto passed = chatView.value(u"loadView"_q).isString()
		&& chatView.value(u"viewChanged"_q).isBool()
		&& (page.value(u"surface"_q).toString() == u"profile"_q)
		&& (page.value(u"width"_q).toInt() == 392)
		&& (page.value(u"widthMeasured"_q) == QJsonValue(true))
		&& (page.value(u"checks"_q).toArray() == ModelChecks())
		&& (page.value(u"status"_q).toString() == u"done"_q)
		&& pageView.value(u"read"_q).toBool()
		&& !pageView.contains(u"loadView"_q)
		&& !pageView.contains(u"viewChanged"_q)
		&& open.value(u"admitted"_q).toBool()
		&& open.contains(u"boundary"_q)
		&& (admittedOn.value(u"realtime"_q).toInt() == 1)
		&& pageCase.value(u"set"_q).toBool()
		&& snapshot.value(u"read"_q).toBool()
		&& record.value(u"replacement"_q).isNull()
		&& (guidance == scoped);
	return WidgetOpsSelfCheckRow{
		.name = Prefixed(u"run file self-check: a completed "
			u"profile run goes through the shared run file "
			u"model with its surface, measured width, verbatim "
			u"checks and page record, admitted on a realtime "
			u"application, and without the chat load-view "
			u"comparison, which a chat run keeps; the notes "
			u"scope the caption and zero-inset rule to chat "
			u"runs and state the profile inset rule"_q),
		.details = CompactJson(QJsonObject{
			{ u"view"_q, pageView },
			{ u"chatView"_q, chatView },
			{ u"page"_q, record },
			{ u"guidance"_q, guidance },
		}),
		.passed = passed,
	};
}

void AppendProfileRunStart(
		not_null<Runner*> runner,
		const std::shared_ptr<ConformanceState> &state,
		int index) {
	const auto prefix = Prefixed(state->runs[index].key + u": "_q);
	const auto open = prefix
		+ u"open the bot's profile and wait for its full user"_q;
	const auto set = prefix
		+ u"set the case as the bot's profile widget and wait for "
			u"its page"_q;
	const auto entry = [=]() -> ConformanceRun& {
		return state->runs[index];
	};
	const auto skip = [=] { return RunSkip(*state, entry()); };
	const auto details = [=] { return entry().profile->wait.details; };
	runner->add({
		.name = open,
		.skipReason = skip,
		.run = [=] { OpenProfile(*state, entry()); },
		.until = [=] { return OpenDecided(*state, entry()); },
		.then = [=] { CheckOpened(*state, entry()); },
		.timeout = kOpenBound + kDefaultStageTimeout,
		.timeoutDetails = details,
	});
	runner->add({
		.name = set,
		.skipReason = skip,
		.run = [=] { SetCase(*state, entry()); },
		.until = [=] { return PageDecided(*state, entry()); },
		.then = [=] { CheckPage(*state, entry()); },
		.timeout = kWidgetLayoutBound + kDefaultStageTimeout,
		.timeoutDetails = details,
	});
}

void AppendProfileRunActions(
		not_null<Runner*> runner,
		const std::shared_ptr<ConformanceState> &state,
		int index) {
	auto &run = state->runs[index];
	if (run.actions.empty() || !run.profile) {
		return;
	}
	const auto &manifest = state->tests[run.test].actions;
	auto &profile = *run.profile;
	profile.actions.resize(run.actions.size());
	for (auto i = 0; i != int(run.actions.size()); ++i) {
		PlanAction(
			profile.actions[i],
			run.actions[i],
			manifest[i].toObject());
	}
	const auto entry = [=]() -> ConformanceRun& {
		return state->runs[index];
	};
	const auto skip = [=] { return RunSkip(*state, entry()); };
	const auto gap = [=] { return GapKept(*entry().profile); };
	runner->add({
		.name = Prefixed(run.key + u": start the actions"_q),
		.skipReason = skip,
		.run = [=] { StartActions(entry()); },
	});
	for (auto i = 0; i != int(run.actions.size()); ++i) {
		if (!profile.actions[i].tap) {
			continue;
		}
		const auto actionSkip = [=] {
			return ActionSkip(*state, entry(), i);
		};
		const auto keep = StageName(run, i, u"keep the gap"_q);
		const auto tap = StageName(
			run,
			i,
			u"tap the target through the page"_q);
		runner->add({
			.name = keep,
			.skipReason = actionSkip,
			.run = [=] { MarkGap(entry(), i); },
			.until = gap,
			.then = [=] { BeginTap(entry(), i); },
			.timeout = kActionGap + kDefaultStageTimeout,
		});
		runner->add({
			.name = tap,
			.skipReason = actionSkip,
			.run = [=] { PerformTap(entry(), i); },
		});
	}
	runner->add({
		.name = Prefixed(run.key + u": close the last action"_q),
		.skipReason = skip,
		.until = gap,
		.then = [=] { EndActions(entry()); },
		.timeout = kActionGap + kDefaultStageTimeout,
	});
}

Tgw::Runtime *RunRuntime(
		const ConformanceState &state,
		const ConformanceRun &run) {
	return run.profile
		? PageRuntime(CurrentPage(*run.profile))
		: FixtureOwnRuntime(*state.fixture, run.message->id);
}

bool RunHostPresent(
		const ConformanceState &state,
		const ConformanceRun &run) {
	if (run.profile) {
		return (CurrentPage(*run.profile) != nullptr);
	}
	return WidgetFixtureItem(*state.fixture, run.message->id) != nullptr;
}

void RequestRunLog(const ConformanceState &state, const ConformanceRun &run) {
	RequestRuntimeLog(run.message, RunRuntime(state, run));
}

bool RunLogDecided(const ConformanceState &state, const ConformanceRun &run) {
	return RuntimeLogDecided(*run.message, RunRuntime(state, run));
}

void ReadProfilePage(ConformanceRun &run) {
	auto &profile = *run.profile;
	auto &view = run.view;
	view = ViewReading();
	view.read = true;
	const auto page = CurrentPage(profile);
	const auto runtime = PageRuntime(page);
	const auto core = runtime ? runtime->core() : nullptr;
	if (page && runtime) {
		view.view = WidgetDescription(page);
		view.state = RuntimeStateName(runtime->state());
		view.core = AddressText(core);
		profile.snapshot = Snapshot(page, runtime);
	} else {
		const auto detail = page
			? u"the page has no runtime"_q
			: u"the admitted page is no longer its wrap's "
				u"content"_q;
		profile.snapshot = QJsonObject{
			{ u"read"_q, false },
			{ u"detail"_q, detail },
		};
	}
	if (core) {
		view.width = core->width();
		run.width = int(std::lround(*view.width));
	} else if (run.loaded && !run.died) {
		const auto detail = u"the widget loaded, but its page showed "
			u"no core to read the width of"_q;
		AddRefusal(run, u"width-unmeasured"_q, detail);
	}
	ReadPageScheme(run);
	const auto fields = QJsonObject{
		{ u"key"_q, KeyText(run.message->key) },
		{ u"width"_q, run.width },
		{ u"snapshot"_q, profile.snapshot },
	};
	ProfileRow(run, u"snapshot"_q, fields);
}

void ReadProfileHeight(ConformanceRun &run) {
	const auto page = run.profile ? CurrentPage(*run.profile) : nullptr;
	const auto body = PageBody(page);
	const auto runtime = PageRuntime(page);
	const auto core = runtime ? runtime->core() : nullptr;
	if (body) {
		run.height = Tgw::CssFromLogical(body->height());
	}
	run.contentHeight = core ? core->height() : std::nullopt;
	if (!run.height && run.loaded) {
		const auto detail = u"the widget loaded, but no current page "
			u"of its own was left to measure before the close"_q;
		AddRefusal(run, u"height-unmeasured"_q, detail);
	}
}

bool ProfileRunArmed(const ConformanceRun &run) {
	return run.profile && run.message && (run.message->tap != nullptr);
}

RunEndNames RunEndStageNames(const ConformanceRun &run) {
	const auto page = (run.profile != nullptr);
	return {
		.log = page
			? u"read the runtime log and the page height"_q
			: u"read the runtime log and the card height"_q,
		.removal = page
			? u"close the profile page and wait for its hosts"_q
			: u"remove the message and wait for its hosts"_q,
	};
}

void CloseProfileRun(
		ConformanceState &state,
		ConformanceRun &run,
		const QString &path) {
	if (!ProfileRunTouched(run) || run.profile->closed) {
		return;
	}
	auto &profile = *run.profile;
	auto &message = *run.message;
	auto cleanup = QJsonObject{ { u"path"_q, path } };
	profile.closed = true;
	profile.ownership.destroy();
	profile.observation.destroy();
	if (profile.opened) {
		CloseLayers(state, cleanup);
	}
	if (profile.installed) {
		ClearValue(state, run, path, cleanup);
	}
	if (message.armed) {
		DisarmWidgetOpsTap(message.key);
		if (message.host) {
			DisarmWidgetHostWatch(message.key);
		}
		message.armed = false;
		cleanup.insert(u"disarmed"_q, true);
	}
	if (message.tap && !message.removed) {
		message.removed = true;
		message.removedAt = crl::now();
	}
	profile.cleanup = cleanup;
	ProfileRow(run, u"close"_q, cleanup);
}

void CloseProfileRuns(ConformanceState &state, const QString &path) {
	for (auto &run : state.runs) {
		CloseProfileRun(state, run, path);
	}
}

void InsertProfileExtra(QJsonObject &entry, const ConformanceRun &run) {
	if (!run.profile) {
		return;
	}
	const auto width = (run.width > 0)
		? QJsonValue(run.width)
		: run.completed
		? QJsonValue(0)
		: QJsonValue(QJsonValue::Null);
	entry.insert(u"width"_q, width);
	if (entry.contains(u"view"_q)) {
		auto view = entry.value(u"view"_q).toObject();
		view.remove(u"loadView"_q);
		view.remove(u"viewChanged"_q);
		entry.insert(u"view"_q, view);
	}
	entry.insert(u"surface"_q, u"profile"_q);
	entry.insert(u"page"_q, PageObject(run));
}

QStringList ProfileNotes(const ConformanceState &state) {
	const auto page = [](const ConformanceRun &run) {
		return (run.profile != nullptr);
	};
	const auto left = [&](const OmittedRun &run) {
		return OmittedProfile(state, run);
	};
	const auto runs = std::count_if(
		begin(state.runs),
		end(state.runs),
		page);
	const auto omitted = std::count_if(
		begin(state.omitted),
		end(state.omitted),
		left);
	if (!runs && !omitted) {
		return {};
	}
	auto result = QStringList();
	result.push_back(u"profile: a manifest entry with surface profile, a "
		u"bot's profile page (CLIENTS.md's \"The bot's profile "
		u"page\"), runs only when the launch names its id in ids, on "
		u"the bot profile page (Info::Profile::BotWidgetPage) of the "
		u"launch's chat, which must be a loaded, accessible Test bot "
		u"whose full user has no profile widget of its own; any "
		u"other launch omits it elsewhere. This launch: %1 profile "
		u"runs, %2 left elsewhere."_q.arg(
			NumberText(runs),
			NumberText(omitted)));
	result.push_back(u"profile run: the runner opens the bot's profile "
		u"with Window::SessionNavigation::showPeerInfo() (instant, "
		u"background) and waits for the application of a full-user "
		u"reply of the bot after the open's admission boundary, "
		u"right before the open: the synchronous "
		u"Data::PeerUpdate::Flag::FullInfo emission that "
		u"ApiWrap::gotUserFull() makes inside the application, "
		u"observed from the boundary on, admits whatever the bot's "
		u"full-update time says, and a control's emission before "
		u"the boundary is never seen; no batched notification "
		u"admits, neither one still queued for a read applied before "
		u"the boundary nor one coalesced with it "
		u"(page.open.admittedOn: the realtime application and its "
		u"time in ms from the boundary, beside the diagnostics: the "
		u"full-update time then, whether it had moved past the "
		u"boundary's, and the batched notifications delivered "
		u"before it; boundary.lastFullMs, fullInfo and "
		u"staleFullInfo are diagnostics too), with its native "
		u"profile in one Info layer; only then does it set the case "
		u"with "
		u"UserData::setBotProfileWidget(), the setter the server's "
		u"updateBotProfileWidget handler calls, from the HTML packed "
		u"as the server packs a payload, with the flags of the "
		u"entry's profile kind (isCopy/canQuery/backgroundQuery: "
		u"profile-prestart F/F/F, profile F/T/T) and its first "
		u"spec's chat_data and public_data: no server call sets the "
		u"widget. The value the setter stored, with the revision it "
		u"stamped, must carry the case's payload, flags, chat_data "
		u"and public_data, and is the run's installed value "
		u"(page.case.revision). The page rebuilds in place without a "
		u"second full-user read; its host gets the page's own "
		u"context (surface profile, no chat type: message.derived), "
		u"viewport, content safe area and size request, never the "
		u"reference profile's numbers, and the device safe area of "
		u"the host defaults. The tap, the host watch and the played "
		u"bot are armed under the page's key: the bot's peer, "
		u"message id 0, in the session."_q);
	result.push_back(u"profile run readings: width is the page core's "
		u"CSS width, whatever it is (no width-mismatch: the page is "
		u"as wide as its Info layer), and page.snapshot keeps the "
		u"page's logical width, viewport and chrome bands at the "
		u"interface scale with the runtime's and the live core's "
		u"size request beside them; observed.height is the page "
		u"body's laid-out height in CSS px; no compose field is "
		u"focused, so no chatFocused is recorded and the focus total "
		u"judges chat runs only; safeArea is read as the profile "
		u"insets note says. Only manifest taps are performed, each "
		u"a QPA press and release on the page body at the target's "
		u"centre, "
		u"refused by name when the point is outside the visible "
		u"viewport, under the page's chrome (nothing is sent then: "
		u"the chrome's Start button would send /start) or under "
		u"anything else but the body; any other action is refused "
		u"page-action-unsupported. Stage crops and pictures are not "
		u"taken on a page."_q);
	result.push_back(ProfileInsetNote());
	result.push_back(u"profile ownership: from the set to its close the "
		u"run watches the bot's value inside the setter that changes "
		u"it, by the installed value's revision, as Info's page "
		u"matches its own; a new definition (another payload or "
		u"flags: a new revision), or none (a server update, a "
		u"full-user reply, a campaign control), interrupts the run "
		u"by name before Info's queued refresh can build a page of "
		u"it: the profile is closed at once, the new value left in "
		u"place, the tap and host watch disarmed and then the played "
		u"bot (page.replacement: the value found, preserved, and "
		u"what the tap, host watch and played bot had taken then and "
		u"have taken now). A data-only change (the same payload and "
		u"flags, other chat or public data) keeps the revision, the "
		u"page and its host, which carry it live: it is no "
		u"replacement, interrupts nothing and is counted "
		u"(page.case.dataChanges)."_q);
	result.push_back(u"profile cleanup: each profile run's end, and "
		u"Runner::onFinish, hide the window's layers (the profile's "
		u"with them), clear the bot's profile widget only while it "
		u"is still the revision the run installed, whatever "
		u"data-only changes it got (page.cleanup says what it "
		u"found), disarm the page key's tap and host watch, "
		u"and wait for the page's hosts as a message's removal does, "
		u"before the next run arms the same key; a run refused "
		u"before anything was armed closes its profile at once."_q);
	return result;
}

} // namespace Test::Conformance

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
