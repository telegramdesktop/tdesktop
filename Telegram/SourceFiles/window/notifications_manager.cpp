/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/notifications_manager.h"

#include "api/api_reactions_notify_settings.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/options.h"
#include "base/unixtime.h"
#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/version.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_forum_topic.h"
#include "data/data_poll.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/history_view_chat_section.h"
#include "history/history.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwindow.h"
#include "media/audio/media_audio.h"
#include "media/audio/media_audio_track.h"
#include "mtproto/mtproto_config.h"
#include "platform/platform_notifications_manager.h"
#include "storage/storage_account.h"
#include "ui/emoji_config.h"
#include "window/notifications_manager_default.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QWindow>

#if __has_include(<gio/gio.hpp>)
#include <gio/gio.hpp>
#endif // __has_include(<gio/gio.hpp>)

namespace Window {
namespace Notifications {
namespace {

// not more than one sound in 500ms from one peer - grouping
constexpr auto kMinimalDelay = crl::time(100);
constexpr auto kMinimalForwardDelay = crl::time(500);
constexpr auto kMinimalAlertDelay = crl::time(500);
constexpr auto kWaitingForAllGroupedDelay = crl::time(1000);
constexpr auto kReactionNotificationEach = 60 * 60 * crl::time(1000);

#ifdef Q_OS_MACOS
constexpr auto kSystemAlertDuration = crl::time(1000);
#else // !Q_OS_MACOS
constexpr auto kSystemAlertDuration = crl::time(0);
#endif // Q_OS_MACOS

base::options::toggle OptionCustomNotification({
	.id = kOptionCustomNotification,
	.name = "Force non-native notifications availability",
	.description = "Allow to disable native notifications"
		" even if custom notifications are broken on this platform",
	.scope = [] {
		return Platform::Notifications::Enforced();
	},
});

base::options::toggle OptionGNotification({
	.id = kOptionGNotification,
	.name = "GNotification",
	.description = "Force enable GLib's GNotification."
		" When disabled, autodetect is used.",
	.scope = [] {
#if __has_include(<gio/gio.hpp>)
		using namespace gi::repository;
		return bool(Gio::Application::get_default());
#else // __has_include(<gio/gio.hpp>)
		return false;
#endif // __has_include(<gio/gio.hpp>)
	},
});

base::options::toggle OptionMacModernNotifications({
	.id = kOptionMacModernNotifications,
	.name = "Modern macOS notifications",
	.description = "Use UserNotifications framework"
		" for native notifications (macOS 10.14+)."
		" System asks for notifications permission on first launch."
		" Once used, it stays in use even if turned off,"
		" because macOS stops showing the older notifications.",
	.scope = base::options::macos,
	.restartRequired = true,
});

base::options::toggle HideReplyButtonOption({
	.id = kOptionHideReplyButton,
	.name = "Hide reply button",
	.description = "Hide reply button in notifications.",
});

[[nodiscard]] QString PlaceholderReactionText() {
	static const auto result = QString::fromUtf8("\xf0\x9f\x92\xad");
	return result;
}

struct EmojiCodeRange {
	char32_t first = 0;
	char32_t last = 0;
};

// Emoji_Presentation ranges from Unicode 18.0 emoji-data.txt.
constexpr auto kEmojiPresentationRanges = std::array<EmojiCodeRange, 80>{ {
	{ 0x231A, 0x231B }, { 0x23E9, 0x23EC },
	{ 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 },
	{ 0x25FD, 0x25FE }, { 0x2614, 0x2615 },
	{ 0x2648, 0x2653 }, { 0x267F, 0x267F },
	{ 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
	{ 0x26AA, 0x26AB }, { 0x26BD, 0x26BE },
	{ 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
	{ 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA },
	{ 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
	{ 0x26FA, 0x26FA }, { 0x26FD, 0x26FD },
	{ 0x2705, 0x2705 }, { 0x270A, 0x270B },
	{ 0x2728, 0x2728 }, { 0x274C, 0x274C },
	{ 0x274E, 0x274E }, { 0x2753, 0x2755 },
	{ 0x2757, 0x2757 }, { 0x2795, 0x2797 },
	{ 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
	{ 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 },
	{ 0x2B55, 0x2B55 }, { 0x1F004, 0x1F004 },
	{ 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E },
	{ 0x1F191, 0x1F19A }, { 0x1F1E6, 0x1F1FF },
	{ 0x1F201, 0x1F201 }, { 0x1F21A, 0x1F21A },
	{ 0x1F22F, 0x1F22F }, { 0x1F232, 0x1F236 },
	{ 0x1F238, 0x1F23A }, { 0x1F250, 0x1F251 },
	{ 0x1F300, 0x1F320 }, { 0x1F32D, 0x1F335 },
	{ 0x1F337, 0x1F37C }, { 0x1F37E, 0x1F393 },
	{ 0x1F3A0, 0x1F3CA }, { 0x1F3CF, 0x1F3D3 },
	{ 0x1F3E0, 0x1F3F0 }, { 0x1F3F4, 0x1F3F4 },
	{ 0x1F3F8, 0x1F43E }, { 0x1F440, 0x1F440 },
	{ 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D },
	{ 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F567 },
	{ 0x1F57A, 0x1F57A }, { 0x1F595, 0x1F596 },
	{ 0x1F5A4, 0x1F5A4 }, { 0x1F5FB, 0x1F64F },
	{ 0x1F680, 0x1F6C5 }, { 0x1F6CC, 0x1F6CC },
	{ 0x1F6D0, 0x1F6D2 }, { 0x1F6D5, 0x1F6D9 },
	{ 0x1F6DC, 0x1F6DF }, { 0x1F6EB, 0x1F6EC },
	{ 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB },
	{ 0x1F7F0, 0x1F7F0 }, { 0x1F90C, 0x1F93A },
	{ 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F9FF },
	{ 0x1FA70, 0x1FA7C }, { 0x1FA80, 0x1FAC6 },
	{ 0x1FAC8, 0x1FAC8 }, { 0x1FACC, 0x1FADD },
	{ 0x1FADF, 0x1FAEB }, { 0x1FAEF, 0x1FAFA },
} };

[[nodiscard]] bool IsEmojiPresentation(char32_t code) {
	const auto i = ranges::upper_bound(
		kEmojiPresentationRanges,
		code,
		ranges::less(),
		&EmojiCodeRange::first);
	return (i != begin(kEmojiPresentationRanges))
		&& (code <= (i - 1)->last);
}

[[nodiscard]] bool IsKnownSingleEmoji(QStringView text) {
	auto length = 0;
	if (Ui::Emoji::Find(text, &length) && (length == text.size())) {
		return true;
	}
	if (text.size() == 1) {
		// Handle PostfixRequired emoji (©, ®, ™) that Ui::Emoji::Find
		// rejects without U+FE0F.
		const QChar withPostfix[2] = { text[0], QChar(Ui::Emoji::kPostfix) };
		return Ui::Emoji::Find(withPostfix, withPostfix + 2, &length)
			&& (length == 2);
	}
	return false;
}

[[nodiscard]] bool NeedsEmojiPresentationSelector(char32_t code) {
	if (code == 0x200D
		|| code == 0x20E3
		|| code == 0xFE0E
		|| code == 0xFE0F
		|| (code >= 0x1F3FB && code <= 0x1F3FF)
		|| (code >= 0x1F1E6 && code <= 0x1F1FF)
		|| (code >= 0xE0020 && code <= 0xE007F)) {
		return false;
	}
	return !IsEmojiPresentation(code);
}

[[nodiscard]] QString WithEmojiPresentation(const QString &text) {
	if (text.isEmpty() || !IsKnownSingleEmoji(text)) {
		return text;
	}
	const auto size = int(text.size());
	auto result = QString();
	auto copied = 0;
	for (auto i = 0; i < size;) {
		const auto unit = text[i];
		auto step = 1;
		auto code = char32_t(unit.unicode());
		if (unit.isHighSurrogate()
			&& (i + 1 < size)
			&& text[i + 1].isLowSurrogate()) {
			code = QChar::surrogateToUcs4(unit, text[i + 1]);
			step = 2;
		}
		const auto next = i + step;
		const auto followedByBoundary = (next == size)
			|| (text[next] == QChar(0x200D))
			|| (text[next] == QChar(0x20E3));
		if (followedByBoundary && NeedsEmojiPresentationSelector(code)) {
			if (result.isEmpty()) {
				result.reserve(size + 2);
			}
			result.append(text.constData() + copied, next - copied);
			result.append(QChar(Ui::Emoji::kPostfix));
			copied = next;
		}
		i = next;
	}
	if (result.isEmpty()) {
		return text;
	}
	if (copied < size) {
		result.append(text.constData() + copied, size - copied);
	}
	return result;
}

[[nodiscard]] QString TextWithForwardedChar(
		const QString &text,
		bool forwarded) {
	static const auto result = QString::fromUtf8("\xE2\x9E\xA1\xEF\xB8\x8F");
	return forwarded ? result + text : text;
}

[[nodiscard]] QString TextWithPermanentSpoiler(
		const TextWithEntities &textWithEntities) {
	auto text = textWithEntities.text;
	for (const auto &e : textWithEntities.entities) {
		if (e.type() == EntityType::Spoiler) {
			auto replacement = QString().fill(QChar(0x259A), e.length());
			text = text.replace(
				e.offset(),
				e.length(),
				std::move(replacement));
		}
	}
	return text;
}

[[nodiscard]] QByteArray ReadRingtoneBytes(
		const std::shared_ptr<Data::DocumentMedia> &media) {
	const auto result = media->bytes();
	if (!result.isEmpty()) {
		return result;
	}
	const auto &location = media->owner()->location();
	if (!location.isEmpty() && location.accessEnable()) {
		const auto guard = gsl::finally([&] {
			location.accessDisable();
		});
		auto f = QFile(location.name());
		if (f.open(QIODevice::ReadOnly)) {
			return f.readAll();
		}
	}
	return {};
}

[[nodiscard]] std::optional<DocumentId> MaybeSoundFor(
		not_null<Data::Thread*> thread,
		PeerData *from) {
	const auto notifySettings = &thread->owner().notifySettings();
	const auto threadUnknown = notifySettings->muteUnknown(thread);
	const auto threadAlert = !threadUnknown
		&& !notifySettings->isMuted(thread);
	const auto fromUnknown = (!from
		|| notifySettings->muteUnknown(from));
	const auto fromAlert = !fromUnknown
		&& !notifySettings->isMuted(from);
	const auto &sound = notifySettings->sound(thread);
	return ((threadAlert || fromAlert) && !sound.none)
		? sound.id
		: std::optional<DocumentId>();
}

[[nodiscard]] bool AllowNotificationActions(not_null<PeerData*> peer) {
	return (Platform::IsMac() || Platform::IsLinux())
		&& peer->isNotificationsUser();
}

void AppendToLocalDraft(
		not_null<History*> history,
		const FullReplyTo &replyTo,
		const TextWithTags &added) {
	const auto existing = history->localDraft(
		replyTo.topicRootId,
		replyTo.monoforumPeerId);
	const auto fresh = Data::DraftIsNull(existing);
	const auto textWithTags = JoinDraftTexts(
		existing ? existing->textWithTags : TextWithTags(),
		added);
	const auto length = int(textWithTags.text.size());
	const auto cursor = MessageCursor{ length, length, Ui::kQFixedMax };
	if (fresh) {
		history->setLocalDraft(std::make_unique<Data::Draft>(
			textWithTags,
			replyTo,
			SuggestOptions(),
			cursor,
			Data::WebPageDraft()));
	} else {
		existing->textWithTags = textWithTags;
		existing->aiApplied = false;
		existing->cursor = cursor;
	}
}

} // namespace

const char kOptionCustomNotification[] = "custom-notification";
const char kOptionGNotification[] = "gnotification";
const char kOptionMacModernNotifications[] = "mac-modern-notifications";
const char kOptionHideReplyButton[] = "hide-reply-button";

struct System::Waiter {
	NotificationInHistoryKey key;
	UserData *reactionOrVoteSender = nullptr;
	Data::ItemNotificationType type = Data::ItemNotificationType::Message;
	crl::time when = 0;
};

struct System::Alert {
	NotificationInHistoryKey key;
	PeerData *notifyBy = nullptr;
};

System::NotificationInHistoryKey::NotificationInHistoryKey(
	Data::ItemNotification notification)
: NotificationInHistoryKey(notification.item->id, notification.type) {
}

System::NotificationInHistoryKey::NotificationInHistoryKey(
	MsgId messageId,
	Data::ItemNotificationType type)
: messageId(messageId)
, type(type) {
}

System::System()
: _waitTimer([=] { showNext(); })
, _waitForAllGroupedTimer([=] { showGrouped(); })
, _manager(std::make_unique<DummyManager>(this)) {
	settingsChanged(
	) | rpl::on_next([=](ChangeType type) {
		if (type == ChangeType::DesktopEnabled) {
			clearAll();
		} else if (type == ChangeType::ViewParams) {
			updateAll();
		} else if (type == ChangeType::IncludeMuted
			|| type == ChangeType::CountMessages) {
			Core::App().domain().notifyUnreadBadgeChanged();
		}
	}, lifetime());

	rpl::merge(
		OptionCustomNotification.changes(),
		OptionGNotification.changes()
	 ) | rpl::on_next([=] {
		createManager();
	}, lifetime());
}

void System::createManager() {
	Platform::Notifications::Create(this);
}

void System::setManager(Fn<std::unique_ptr<Manager>()> create) {
	Expects(_manager != nullptr);
	const auto oldManager = _manager.get();
	const auto guard = gsl::finally([&] {
		Ensures(_manager != nullptr);
		if (oldManager != _manager.get()) {
			_managerChanged.fire({});
		}
	});

	if ((Core::App().settings().nativeNotifications()
				|| nativeEnforced())
			&& Platform::Notifications::Supported()) {
		if (_manager->type() == ManagerType::Native) {
			return;
		}

		if (auto manager = create()) {
			_manager = std::move(manager);
			return;
		}
	}

	if (nativeEnforced()) {
		if (_manager->type() != ManagerType::Dummy) {
			_manager = std::make_unique<DummyManager>(this);
		}
	} else if (_manager->type() != ManagerType::Default) {
		_manager = std::make_unique<Default::Manager>(this);
	}
}

Manager &System::manager() const {
	Expects(_manager != nullptr);
	return *_manager;
}

rpl::producer<> System::managerChanged() const {
	return _managerChanged.events();
}

bool System::nativeEnforced() const {
	return !OptionCustomNotification.value() && Platform::Notifications::Enforced();
}

Main::Session *System::findSession(uint64 sessionId) const {
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			if (session->uniqueId() == sessionId) {
				return session->updates().simRestricted()
					? nullptr
					: session;
			}
		}
	}
	return nullptr;
}

bool System::skipSentNotification(
		not_null<HistoryItem*> item,
		base::flat_map<SentNotificationId, crl::time> &already) const {
	const auto id = SentNotificationId{
		.itemId = item->fullId(),
		.sessionId = item->history()->session().uniqueId(),
	};
	const auto now = crl::now();
	const auto clearBefore = now - kReactionNotificationEach;
	for (auto i = begin(already); i != end(already);) {
		if (i->second <= clearBefore) {
			i = already.erase(i);
		} else {
			++i;
		}
	}
	return !already.emplace(id, now).second;
}

System::SkipState System::skipNotification(
		Data::ItemNotification notification) const {
	const auto item = notification.item;
	const auto type = notification.type;
	const auto messageType = (type == Data::ItemNotificationType::Message);
	const auto thread = item->maybeNotificationThread();
	if (!thread
		|| !thread->currentNotification()
		|| (messageType && item->skipNotification())
		|| (type == Data::ItemNotificationType::Reaction
			&& skipSentNotification(item, _sentReactionNotifications))
		|| (type == Data::ItemNotificationType::PollVote
			&& skipSentNotification(item, _sentPollVoteNotifications))) {
		return { SkipState::Skip };
	}
	const auto &settings = Core::App().settings();
	if (!settings.desktopNotify()
		&& !settings.soundNotify()
		&& !settings.flashBounceNotify()) {
		return { SkipState::Skip };
	}
	return computeSkipState(notification);
}

System::SkipState System::computeSkipState(
		Data::ItemNotification notification) const {
	const auto type = notification.type;
	const auto item = notification.item;
	const auto thread = item->notificationThread();
	const auto notifySettings = &thread->owner().notifySettings();
	const auto messageType = (type == Data::ItemNotificationType::Message);
	const auto withSilent = [&](
			SkipState::Value value,
			bool forceSilent = false) {
		return SkipState{
			.value = value,
			.silent = (forceSilent
				|| !messageType
				|| item->isSilent()
				|| notifySettings->sound(thread).none),
		};
	};
	const auto showForMuted = messageType
		&& item->out()
		&& item->isFromScheduled();
	const auto notifyBy = messageType
		? item->specialNotificationPeer()
		: notification.reactionOrVoteSender;
	if (Core::Quitting() || !allowsNotifications(&thread->session())) {
		return { SkipState::Skip };
	}

	if (messageType) {
		notifySettings->request(thread);
	} else if (notifyBy->blockStatus() == PeerData::BlockStatus::Unknown) {
		notifyBy->updateFull();
	}
	if (notifyBy) {
		notifySettings->request(notifyBy);
	}

	if (messageType && notifySettings->muteUnknown(thread)) {
		return { SkipState::Unknown };
	} else if (messageType && !notifySettings->isMuted(thread)) {
		return withSilent(SkipState::DontSkip);
	} else if (!notifyBy) {
		return withSilent(
			showForMuted ? SkipState::DontSkip : SkipState::Skip,
			showForMuted);
	} else if (notifySettings->muteUnknown(notifyBy)
		|| (!messageType
			&& notifyBy->blockStatus() == PeerData::BlockStatus::Unknown)) {
		return withSilent(SkipState::Unknown);
	} else if (!notifySettings->isMuted(notifyBy)
		&& (messageType || !notifyBy->isBlocked())) {
		return withSilent(SkipState::DontSkip);
	} else {
		return withSilent(
			showForMuted ? SkipState::DontSkip : SkipState::Skip,
			showForMuted);
	}
}

System::Timing System::countTiming(
		not_null<Data::Thread*> thread,
		crl::time minimalDelay) const {
	auto delay = minimalDelay;
	const auto t = base::unixtime::now();
	const auto ms = crl::now();
	const auto &updates = thread->session().updates();
	const auto &config = thread->session().serverConfig();
	const bool isOnline = updates.lastWasOnline();
	const auto otherNotOld = ((cOtherOnline() * 1000LL) + config.onlineCloudTimeout > t * 1000LL);
	const bool otherLaterThanMe = (cOtherOnline() * 1000LL + (ms - updates.lastSetOnline()) > t * 1000LL);
	if (!isOnline && otherNotOld && otherLaterThanMe) {
		delay = config.notifyCloudDelay;
	} else if (cOtherOnline() >= t) {
		delay = config.notifyDefaultDelay;
	}
	return {
		.delay = delay,
		.when = ms + delay,
	};
}

void System::registerThread(not_null<Data::Thread*> thread) {
	if (const auto topic = thread->asTopic()) {
		const auto &[i, ok] = _watchedTopics.emplace(topic, rpl::lifetime());
		if (ok) {
			topic->destroyed() | rpl::on_next([=] {
				clearFromTopic(topic);
			}, i->second);
		}
	} else if (const auto sublist = thread->asSublist()) {
		const auto &[i, ok] = _watchedSublists.emplace(
			sublist,
			rpl::lifetime());
		if (ok) {
			sublist->destroyed() | rpl::on_next([=] {
				clearFromSublist(sublist);
			}, i->second);
		}
	}
}

void System::schedule(Data::ItemNotification notification) {
	Expects(_manager != nullptr);

	const auto item = notification.item;
	const auto type = notification.type;
	const auto thread = item->notificationThread();
	const auto skip = skipNotification(notification);
	if (skip.value == SkipState::Skip) {
		thread->popNotification(notification);
		return;
	}
	const auto ready = (skip.value != SkipState::Unknown)
		&& item->notificationReady();

	const auto minimalDelay = (type == Data::ItemNotificationType::Reaction
		|| type == Data::ItemNotificationType::PollVote)
		? kMinimalDelay
		: item->Has<HistoryMessageForwarded>()
		? kMinimalForwardDelay
		: kMinimalDelay;
	const auto timing = countTiming(thread, minimalDelay);
	const auto notifyBy = (type == Data::ItemNotificationType::Message)
		? item->specialNotificationPeer()
		: notification.reactionOrVoteSender;
	if (!skip.silent) {
		registerThread(thread);
		_whenAlerts[thread].emplace(timing.when, Alert{
			.key = NotificationInHistoryKey(notification),
			.notifyBy = notifyBy,
		});
	}
	if (const auto user = item->history()->peer->asUser()) {
		if (user->hasStarsPerMessage()
			&& !user->messageMoneyRestrictionsKnown()) {
			user->updateFull();
		}
	}
	if (Core::App().settings().desktopNotify()
		&& !_manager->skipToast()) {
		registerThread(thread);
		const auto key = NotificationInHistoryKey(notification);
		auto &whenMap = _whenMaps[thread];
		if (whenMap.find(key) == whenMap.end()) {
			whenMap.emplace(key, timing.when);
		}

		auto &addTo = ready ? _waiters : _settingWaiters;
		const auto it = addTo.find(thread);
		if (it == addTo.end() || it->second.when > timing.when) {
			addTo.emplace(thread, Waiter{
				.key = key,
				.reactionOrVoteSender = notification.reactionOrVoteSender,
				.type = notification.type,
				.when = timing.when,
			});
		}
	} else {
		thread->popNotification(notification);
		if (skip.silent) {
			return;
		}
	}
	if (ready) {
		if (!_waitTimer.isActive()
			|| _waitTimer.remainingTime() > timing.delay) {
			_waitTimer.callOnce(timing.delay);
		}
	}
}

void System::clearAll() {
	if (_manager) {
		_manager->clearAll();
	}

	for (const auto &[thread, _] : _whenMaps) {
		thread->clearNotifications();
	}
	clearPending();
}

void System::clearPending() {
	_waitTimer.cancel();
	clearGrouped();
	_whenMaps.clear();
	_whenAlerts.clear();
	_shownIncoming.clear();
	_waiters.clear();
	_settingWaiters.clear();
	_watchedTopics.clear();
	_watchedSublists.clear();
}

void System::clearFromTopic(not_null<Data::ForumTopic*> topic) {
	if (_manager) {
		_manager->clearFromTopic(topic);
	}

	topic->clearNotifications();
	_whenMaps.remove(topic);
	_whenAlerts.remove(topic);
	_shownIncoming.remove(topic);
	_waiters.remove(topic);
	_settingWaiters.remove(topic);

	_watchedTopics.remove(topic);

	_waitTimer.cancel();
	showNext();
}

void System::clearFromSublist(not_null<Data::SavedSublist*> sublist) {
	if (_manager) {
		_manager->clearFromSublist(sublist);
	}

	sublist->clearNotifications();
	_whenMaps.remove(sublist);
	_whenAlerts.remove(sublist);
	_waiters.remove(sublist);
	_settingWaiters.remove(sublist);

	_watchedSublists.remove(sublist);

	_waitTimer.cancel();
	showNext();
}

void System::clearForThreadIf(Fn<bool(not_null<Data::Thread*>)> predicate) {
	for (auto i = _whenMaps.begin(); i != _whenMaps.end();) {
		const auto thread = i->first;
		if (!predicate(thread)) {
			++i;
			continue;
		}
		i = _whenMaps.erase(i);

		thread->clearNotifications();
		_whenAlerts.remove(thread);
		_waiters.remove(thread);
		_settingWaiters.remove(thread);
		if (const auto topic = thread->asTopic()) {
			_watchedTopics.remove(topic);
		} else if (const auto sublist = thread->asSublist()) {
			_watchedSublists.remove(sublist);
		}
	}
	const auto clearFrom = [&](auto &map) {
		for (auto i = map.begin(); i != map.end();) {
			const auto thread = i->first;
			if (predicate(thread)) {
				if (const auto topic = thread->asTopic()) {
					_watchedTopics.remove(topic);
				} else if (const auto sublist = thread->asSublist()) {
					_watchedSublists.remove(sublist);
				}
				i = map.erase(i);
			} else {
				++i;
			}
		}
	};
	clearFrom(_whenAlerts);
	clearFrom(_shownIncoming);
	clearFrom(_waiters);
	clearFrom(_settingWaiters);

	_waitTimer.cancel();
	showNext();
}

void System::clearFromHistory(not_null<History*> history) {
	if (_manager) {
		_manager->clearFromHistory(history);
	}
	clearForThreadIf([&](not_null<Data::Thread*> thread) {
		return (thread->owningHistory() == history);
	});
}

bool System::accountSelected(not_null<Main::Session*> session) const {
	return Core::App().settings().notifyFromAll()
		&& !session->settings().accountNotificationsMuted();
}

bool System::otherAccountSelected(not_null<Main::Session*> session) const {
	return ranges::any_of(
		Core::App().domain().accounts(),
		[&](const auto &entry) {
		const auto other = entry.account->maybeSession();
		return other && other != session && accountSelected(other);
	});
}

bool System::allowsNotifications(not_null<Main::Session*> session) const {
	return !session->updates().simRestricted()
		&& (accountSelected(session)
			|| ((&session->account() == &Core::App().domain().active())
				&& !otherAccountSelected(session)));
}

void System::selectAccounts(
		not_null<Main::Session*> onlyChange,
		bool enabled) {
	selectAccounts([=](not_null<Main::Session*> session) {
		return (onlyChange == session) ? enabled : accountSelected(session);
	});
}

void System::selectAccounts(Fn<bool(not_null<Main::Session*>)> isSelected) {
	auto &app = Core::App();
	auto any = false;
	for (const auto &[index, account] : app.domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			const auto selected = isSelected(session);
			any |= selected;
			if (session->settings().accountNotificationsMuted() == selected) {
				session->settings().setAccountNotificationsMuted(!selected);
				session->saveSettingsDelayed();
			}
		}
	}
	app.settings().setNotifyFromAll(any);
	app.saveSettingsDelayed();
	for (const auto &[index, account] : app.domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			if (!allowsNotifications(session)) {
				clearFromSession(session);
			}
		}
	}
	app.domain().notifyUnreadBadgeChanged();
	notifySettingsChanged(ChangeType::AccountSelection);
}

void System::clearFromSession(not_null<Main::Session*> session) {
	if (_lastHistorySessionId == session->uniqueId()) {
		clearGrouped();
	}
	if (_manager) {
		_manager->clearFromSession(session);
	}
	clearForThreadIf([&](not_null<Data::Thread*> thread) {
		return (&thread->session() == session);
	});
}

void System::clearIncomingFromHistory(
		not_null<History*> history,
		MsgId till) {
	const auto last = history->lastServerMessage();
	if (till && (!last || last->id > till)) {
		clearReadIncoming(history, [=](not_null<HistoryItem*> item) {
			return item->id <= till;
		});
		return;
	}
	if (_manager) {
		_manager->clearFromHistory(history);
	}
	history->clearIncomingNotifications();
	_whenAlerts.remove(history);
	_shownIncoming.remove(history);
}

void System::clearIncomingFromTopic(not_null<Data::ForumTopic*> topic) {
	if (_manager) {
		_manager->clearFromTopic(topic);
	}
	topic->clearIncomingNotifications();
	_whenAlerts.remove(topic);
	_shownIncoming.remove(topic);
}

void System::clearIncomingFromSublist(
		not_null<Data::SavedSublist*> sublist) {
	if (_manager) {
		_manager->clearFromSublist(sublist);
	}
	sublist->clearIncomingNotifications();
	_whenAlerts.remove(sublist);
}

void System::clearReadFromTopic(
		not_null<Data::ForumTopic*> topic,
		MsgId readTillId) {
	clearReadIncoming(topic, [=](not_null<HistoryItem*> item) {
		return (item->id <= readTillId);
	});
}

void System::clearReadFromSublist(
		not_null<Data::SavedSublist*> sublist,
		MsgId readTillId) {
	const auto sublistPeerId = sublist->sublistPeer()->id;
	const auto read = [=](not_null<HistoryItem*> item) {
		return (item->id <= readTillId)
			&& (item->sublistPeerId() == sublistPeerId);
	};
	clearReadIncoming(sublist, read);
	clearReadIncoming(sublist->owningHistory(), read);
}

void System::clearReadIncoming(
		not_null<Data::Thread*> thread,
		Fn<bool(not_null<HistoryItem*>)> read) {
	thread->clearIncomingNotifications(read);
	const auto owner = &thread->owner();
	const auto peerId = thread->peer()->id;
	const auto covered = [&](HistoryItem *item) {
		return item && !item->out() && read(item);
	};
	const auto i = _whenAlerts.find(thread);
	if (i != end(_whenAlerts)) {
		for (auto j = begin(i->second); j != end(i->second);) {
			const auto &key = j->second.key;
			if (key.type == Data::ItemNotificationType::Message
				&& covered(owner->message(peerId, key.messageId))) {
				j = i->second.erase(j);
			} else {
				++j;
			}
		}
		if (i->second.empty()) {
			_whenAlerts.erase(i);
		}
	}
	const auto k = _shownIncoming.find(thread);
	if (k == end(_shownIncoming)) {
		return;
	}
	auto kept = base::flat_set<MsgId>();
	auto hide = std::vector<not_null<HistoryItem*>>();
	for (const auto id : k->second) {
		const auto item = owner->message(peerId, id);
		if (covered(item)) {
			hide.push_back(item);
		} else if (item) {
			kept.emplace(id);
		}
	}
	if (kept.empty()) {
		_shownIncoming.erase(k);
	} else {
		k->second = std::move(kept);
	}
	if (_manager) {
		// Newest first, so the custom popup queue never promotes a hidden one.
		for (const auto &item : ranges::views::reverse(hide)) {
			_manager->clearFromItem(item);
		}
	}
}

void System::rememberShownIncoming(
		not_null<Data::Thread*> thread,
		not_null<HistoryItem*> item) {
	if (!item->out()
		&& (thread->asHistory()
			|| thread->asTopic()
			|| thread->owningHistory()->amMonoforumAdmin())) {
		_shownIncoming[thread].emplace(item->id);
	}
}

void System::clearFromItem(not_null<HistoryItem*> item) {
	if (_manager) {
		_manager->clearFromItem(item);
	}
}

void System::clearAllFast() {
	if (_manager) {
		_manager->clearAllFast();
	}
	clearPending();
}

void System::checkDelayed() {
	for (auto i = _settingWaiters.begin(); i != _settingWaiters.end();) {
		const auto remove = [&] {
			const auto thread = i->first;
			const auto peer = thread->peer();
			const auto fullId = FullMsgId(peer->id, i->second.key.messageId);
			const auto item = thread->owner().message(fullId);
			if (!item) {
				return true;
			}
			const auto state = computeSkipState({
				.item = item,
				.reactionOrVoteSender = i->second.reactionOrVoteSender,
				.type = i->second.type,
			});
			if (state.value == SkipState::Skip) {
				return true;
			} else if (state.value == SkipState::Unknown
				|| !item->notificationReady()) {
				return false;
			}
			_waiters.emplace(i->first, i->second);
			return true;
		}();
		if (remove) {
			i = _settingWaiters.erase(i);
		} else {
			++i;
		}
	}
	_waitTimer.cancel();
	showNext();
}

void System::showGrouped() {
	Expects(_manager != nullptr);

	if (const auto session = findSession(_lastHistorySessionId)) {
		const auto lastItem = session->data().message(_lastHistoryItemId);
		if (lastItem && allowsNotifications(session)) {
			const auto thread = lastItem->maybeNotificationThread();
			// A summary of several forwards may span threads, so skip it.
			if (thread && _lastForwardedCount < 2) {
				rememberShownIncoming(thread, lastItem);
			}
			_manager->showNotification({
				.item = lastItem,
				.forwardedCount = _lastForwardedCount,
				.soundId = _lastSoundId,
			});
		}
	}
	clearGrouped();
}

void System::clearGrouped() {
	_waitForAllGroupedTimer.cancel();
	_lastForwardedCount = 0;
	_lastHistoryItemId = FullMsgId();
	_lastHistorySessionId = 0;
	_lastSoundId = {};
}

void System::showNext() {
	Expects(_manager != nullptr);

	if (Core::Quitting()) {
		return;
	}

	const auto isSameGroup = [=](HistoryItem *item) {
		if (!_lastHistorySessionId || !_lastHistoryItemId || !item) {
			return false;
		} else if (item->history()->session().uniqueId()
			!= _lastHistorySessionId) {
			return false;
		}
		const auto lastItem = item->history()->owner().message(
			_lastHistoryItemId);
		if (lastItem) {
			return (lastItem->groupId() == item->groupId())
				|| (lastItem->author() == item->author());
		}
		return false;
	};
	auto ms = crl::now(), nextAlert = crl::time(0);
	auto alertThread = (Data::Thread*)nullptr;
	auto alertSoundId = std::optional<DocumentId>();
	for (auto i = _whenAlerts.begin(); i != _whenAlerts.end();) {
		if (!allowsNotifications(&i->first->session())) {
			i = _whenAlerts.erase(i);
			continue;
		}
		while (!i->second.empty() && i->second.begin()->first <= ms) {
			const auto thread = i->first;
			const auto from = i->second.begin()->second.notifyBy;
			if (const auto soundId = MaybeSoundFor(thread, from)) {
				alertThread = thread;
				alertSoundId = soundId;
			}
			while (!i->second.empty()
				&& i->second.begin()->first <= ms + kMinimalAlertDelay) {
				i->second.erase(i->second.begin());
			}
		}
		if (i->second.empty()) {
			i = _whenAlerts.erase(i);
		} else {
			if (!nextAlert || nextAlert > i->second.begin()->first) {
				nextAlert = i->second.begin()->first;
			}
			++i;
		}
	}
	const auto &settings = Core::App().settings();
	if (alertThread) {
		if (settings.flashBounceNotify()) {
			const auto peer = alertThread->peer();
			if (const auto window = Core::App().windowFor(peer)) {
				if (const auto controller = window->sessionController()) {
					_manager->maybeFlashBounce(crl::guard(controller, [=] {
						if (const auto handle = window->widget()->windowHandle()) {
							handle->alert(kSystemAlertDuration);
							// (handle, SLOT(_q_clearAlert())); in the future.
						}
					}));
				}
			}
		}
		if (settings.soundNotify()) {
			const auto owner = &alertThread->owner();
			const auto id = owner->notifySettings().sound(alertThread).id;
			auto volume
				= owner->session().settings().ringtoneVolume(
					alertThread->peer()->id,
					alertThread->topicRootId(),
					alertThread->monoforumPeerId());
			if (!volume) {
				volume = owner->session().settings().ringtoneVolume(
					Data::DefaultNotifyType(alertThread->peer()));
			}
			_manager->maybePlaySound(crl::guard(&owner->session(), [=] {
				const auto track = lookupSound(owner, id);
				track->playOnce(volume ? volume * 0.01 : 0);
				Media::Player::mixer()->suppressAll(track->getLengthMs());
				Media::Player::mixer()->scheduleFaderCallback();
			}));
		}
	}

	if (_waiters.empty()
		|| !settings.desktopNotify()
		|| _manager->skipToast()) {
		if (nextAlert) {
			_waitTimer.callOnce(nextAlert - ms);
		}
		return;
	}

	while (true) {
		auto next = 0LL;
		auto notify = std::optional<Data::ItemNotification>();
		auto notifyThread = (Data::Thread*)nullptr;
		for (auto i = _waiters.begin(); i != _waiters.end();) {
			const auto thread = i->first;
			if (!allowsNotifications(&thread->session())) {
				thread->clearNotifications();
				_whenMaps.remove(thread);
				i = _waiters.erase(i);
				continue;
			}
			auto current = thread->currentNotification();
			if (current && current->item->id != i->second.key.messageId) {
				auto j = _whenMaps.find(thread);
				if (j == _whenMaps.end()) {
					thread->clearNotifications();
					i = _waiters.erase(i);
					continue;
				}
				do {
					auto k = j->second.find(*current);
					if (k != j->second.cend()) {
						i->second.key = k->first;
						i->second.when = k->second;
						break;
					}
					thread->skipNotification();
					current = thread->currentNotification();
				} while (current);
			}
			if (!current) {
				_whenMaps.remove(thread);
				i = _waiters.erase(i);
				continue;
			}
			auto when = i->second.when;
			if (!notify || next > when) {
				next = when;
				notify = current,
				notifyThread = thread;
			}
			++i;
		}
		if (!notify) {
			break;
		} else if (next > ms) {
			if (nextAlert && nextAlert < next) {
				next = nextAlert;
				nextAlert = 0;
			}
			_waitTimer.callOnce(next - ms);
			break;
		}
		const auto notifyItem = notify->item;
		const auto notifySilent = computeSkipState(*notify).silent;
		const auto messageType = (notify->type
			== Data::ItemNotificationType::Message);
		const auto isForwarded = messageType
			&& notifyItem->Has<HistoryMessageForwarded>();
		const auto isAlbum = messageType
			&& notifyItem->groupId();

		// Forwarded and album notify grouping.
		auto groupedItem = (isForwarded || isAlbum)
			? notifyItem.get()
			: nullptr;
		auto forwardedCount = isForwarded ? 1 : 0;

		const auto thread = not_null(notifyThread);
		const auto j = _whenMaps.find(thread);
		if (j == _whenMaps.cend()) {
			thread->clearNotifications();
		} else {
			while (true) {
				auto nextNotify = std::optional<Data::ItemNotification>();
				thread->skipNotification();
				if (!thread->hasNotification()) {
					break;
				}

				j->second.remove({
					(groupedItem ? groupedItem : notifyItem.get())->id,
					notify->type,
				});
				do {
					const auto k = j->second.find(
						thread->currentNotification());
					if (k != j->second.cend()) {
						nextNotify = thread->currentNotification();
						_waiters.emplace(notifyThread, Waiter{
							.key = k->first,
							.when = k->second
						});
						break;
					}
					thread->skipNotification();
				} while (thread->hasNotification());
				if (!nextNotify || !groupedItem) {
					break;
				}
				const auto nextMessageNotification
					= (nextNotify->type
						== Data::ItemNotificationType::Message);
				const auto canNextBeGrouped = nextMessageNotification
					&& ((isForwarded
						&& nextNotify->item->Has<HistoryMessageForwarded>())
						|| (isAlbum && nextNotify->item->groupId()));
				const auto nextItem = canNextBeGrouped
					? nextNotify->item.get()
					: nullptr;
				if (nextItem
					&& std::abs(int64(nextItem->date())
						- int64(groupedItem->date()))
						< 2) {
					if (isForwarded
						&& groupedItem->author() == nextItem->author()) {
						++forwardedCount;
						groupedItem = nextItem;
						continue;
					}
					if (isAlbum
						&& groupedItem->groupId() == nextItem->groupId()) {
						groupedItem = nextItem;
						continue;
					}
				}
				break;
			}
		}

		if (!_lastHistoryItemId && groupedItem) {
			_lastHistorySessionId = groupedItem->history()->session().uniqueId();
			_lastHistoryItemId = groupedItem->fullId();
			_lastSoundId = notifySilent ? std::nullopt : MaybeSoundFor(
				notifyThread,
				groupedItem->specialNotificationPeer());
		}

		// If the current notification is grouped.
		if (isAlbum || isForwarded) {
			// If the previous notification is grouped
			// then reset the timer.
			if (_waitForAllGroupedTimer.isActive()) {
				_waitForAllGroupedTimer.cancel();
				// If this is not the same group
				// then show the previous group immediately.
				if (!isSameGroup(groupedItem)) {
					showGrouped();
				}
			}
			// We have to wait until all the messages in this group are loaded.
			_lastForwardedCount += forwardedCount;
			_lastHistorySessionId = groupedItem->history()->session().uniqueId();
			_lastHistoryItemId = groupedItem->fullId();
			_lastSoundId = notifySilent ? std::nullopt : MaybeSoundFor(
				notifyThread,
				groupedItem->specialNotificationPeer());
			_waitForAllGroupedTimer.callOnce(kWaitingForAllGroupedDelay);
		} else {
			// If the current notification is not grouped
			// then there is no reason to wait for the timer
			// to show the previous notification.
			showGrouped();
			const auto reactionNotification
				= (notify->type == Data::ItemNotificationType::Reaction);
			const auto pollVoteNotification
				= (notify->type == Data::ItemNotificationType::PollVote);
			const auto reaction = reactionNotification
				? notify->item->lookupUnreadReaction(notify->reactionOrVoteSender)
				: Data::ReactionId();
			const auto pollVoteOption = pollVoteNotification
				? notify->item->lookupUnreadPollVote(
					notify->reactionOrVoteSender)
				: QByteArray();
			const auto soundFrom = (reactionNotification
				|| pollVoteNotification)
				? notify->reactionOrVoteSender
				: notify->item->specialNotificationPeer();
			if ((!reactionNotification || !reaction.empty())
				&& (!pollVoteNotification || !pollVoteOption.isEmpty())) {
				if (messageType) {
					rememberShownIncoming(thread, notify->item);
				}
				_manager->showNotification({
					.item = notify->item,
					.forwardedCount = forwardedCount,
					.reactionFrom = notify->reactionOrVoteSender,
					.reactionId = reaction,
					.pollVoteOption = pollVoteOption,
					.soundId = (notifySilent
						? std::nullopt
						: MaybeSoundFor(notifyThread, soundFrom)),
				});
			}
		}

		if (!thread->hasNotification()) {
			_waiters.remove(thread);
			_whenMaps.remove(thread);
		}
	}
	if (nextAlert) {
		_waitTimer.callOnce(nextAlert - ms);
	}
}

QByteArray System::lookupSoundBytes(
		not_null<Data::Session*> owner,
		DocumentId id) {
	if (id) {
		const auto &notifySettings = owner->notifySettings();
		const auto custom = notifySettings.lookupRingtone(id);
		return custom ? ReadRingtoneBytes(custom) : QByteArray();
	}
	auto f = QFile(Core::App().settings().getSoundPath(u"msg_incoming"_q));
	if (f.open(QIODevice::ReadOnly)) {
		return f.readAll();
	}
	auto fallback = QFile(u":/sounds/msg_incoming.mp3"_q);
	if (fallback.open(QIODevice::ReadOnly)) {
		return fallback.readAll();
	}
	Unexpected("Embedded sound not found!");
}

not_null<Media::Audio::Track*> System::lookupSound(
		not_null<Data::Session*> owner,
		DocumentId id) {
	if (!id) {
		ensureSoundCreated();
		return _soundTrack.get();
	}
	const auto i = _customSoundTracks.find(id);
	if (i != end(_customSoundTracks)) {
		return i->second.get();
	}
	const auto bytes = lookupSoundBytes(owner, id);
	if (!bytes.isEmpty()) {
		const auto j = _customSoundTracks.emplace(
			id,
			Media::Audio::Current().createTrack()
		).first;
		j->second->fillFromData(bytes::make_vector(bytes));
		return j->second.get();
	}
	ensureSoundCreated();
	return _soundTrack.get();
}

void System::ensureSoundCreated() {
	if (_soundTrack) {
		return;
	}

	_soundTrack = Media::Audio::Current().createTrack();
	_soundTrack->fillFromFile(
		Core::App().settings().getSoundPath(u"msg_incoming"_q));
}

void System::updateAll() {
	if (_manager) {
		_manager->updateAll();
	}
}

rpl::producer<ChangeType> System::settingsChanged() const {
	return _settingsChanged.events();
}

void System::notifySettingsChanged(ChangeType type) {
	return _settingsChanged.fire(std::move(type));
}

bool System::setEnabled(bool enabled) {
	auto &settings = Core::App().settings();
	const auto desktop = settings.desktopNotify();
	const auto sound = settings.soundNotify();
	const auto flash = settings.flashBounceNotify();
	if (desktop == enabled && (enabled || (!sound && !flash))) {
		return false;
	}
	settings.setDesktopNotify(enabled);
	if (enabled) {
		if (!sound && settings.rememberedSoundNotifyFromTray()) {
			settings.setSoundNotify(true);
			settings.setRememberedSoundNotifyFromTray(false);
		}
		if (!flash && settings.rememberedFlashBounceNotifyFromTray()) {
			settings.setFlashBounceNotify(true);
			settings.setRememberedFlashBounceNotifyFromTray(false);
		}
	} else {
		if (desktop || sound) {
			settings.setRememberedSoundNotifyFromTray(sound);
		}
		if (desktop || flash) {
			settings.setRememberedFlashBounceNotifyFromTray(flash);
		}
		settings.setSoundNotify(false);
		settings.setFlashBounceNotify(false);
	}
	Core::App().saveSettingsDelayed();
	if (desktop != enabled) {
		notifySettingsChanged(ChangeType::DesktopEnabled);
	} else if (!enabled) {
		clearPending();
	}
	if (sound != settings.soundNotify()) {
		notifySettingsChanged(ChangeType::SoundEnabled);
	}
	if (flash != settings.flashBounceNotify()) {
		notifySettingsChanged(ChangeType::FlashBounceEnabled);
	}
	return true;
}

bool System::volumeSupported() const {
	// Play through native notification system if toasts are enabled.
	return Core::App().settings().soundNotify()
		&& (!Core::App().settings().desktopNotify()
			|| _manager->type() != ManagerType::Native
			|| Platform::Notifications::VolumeSupported());
}

rpl::producer<bool> System::volumeSupportedValue() const {
	return rpl::single(
		rpl::empty_value()
	) | rpl::then(
		rpl::merge(settingsChanged() | rpl::to_empty, managerChanged())
	) | rpl::map([=] {
		return volumeSupported();
	}) | rpl::distinct_until_changed();
}

void System::playSound(
		not_null<Main::Session*> session,
		DocumentId id,
		float64 volumeOverride) {
	lookupSound(&session->data(), id)->playOnce(volumeOverride);
}

Manager::DisplayOptions Manager::getNotificationOptions(
		HistoryItem *item,
		Data::ItemNotificationType type) const {
	const auto hideEverything = Core::App().passcodeLocked()
		|| forceHideDetails();
	const auto view = Core::App().settings().notifyView();
	const auto peer = item ? item->history()->peer.get() : nullptr;
	const auto topic = item ? item->topic() : nullptr;

	auto result = DisplayOptions();
	result.hideNameAndPhoto = hideEverything
		|| (view > Core::Settings::NotifyView::ShowName);
	result.hideMessageText = hideEverything
		|| (view > Core::Settings::NotifyView::ShowPreview);
	result.hideMarkAsRead = result.hideMessageText
		|| (type != Data::ItemNotificationType::Message)
		|| !item
		|| ((item->out() || peer->isSelf()) && item->isFromScheduled());
	result.hideReplyButton = result.hideMarkAsRead
		|| (!Data::CanSendTexts(peer)
			&& (!topic || !Data::CanSendTexts(topic)))
		|| peer->isBroadcast()
		|| (peer->slowmodeSecondsLeft() > 0)
		|| (peer->starsPerMessageChecked() > 0)
		|| HideReplyButtonOption.value();
	result.spoilerLoginCode = item
		&& !item->out()
		&& (peer->isNotificationsUser()
			|| peer->isVerifyCodes());
	return result;
}

TextWithEntities Manager::ComposeReactionEmoji(
		not_null<Main::Session*> session,
		const Data::ReactionId &reaction) {
	if (const auto emoji = std::get_if<QString>(&reaction.data)) {
		return TextWithEntities{ WithEmojiPresentation(*emoji) };
	}
	const auto id = v::get<DocumentId>(reaction.data);
	const auto document = session->data().document(id);
	const auto sticker = document->sticker();
	const auto text = sticker
		? WithEmojiPresentation(sticker->alt)
		: PlaceholderReactionText();
	return TextWithEntities{
		text,
		{
			EntityInText(
				EntityType::CustomEmoji,
				0,
				text.size(),
				Data::SerializeCustomEmojiId(id))
		}
	};
}

TextWithEntities Manager::ComposeReactionNotification(
		not_null<HistoryItem*> item,
		const Data::ReactionId &reaction,
		bool hideContent) {
	const auto reactionWithEntities = ComposeReactionEmoji(
		&item->history()->session(),
		reaction);
	const auto simple = [&](const auto &phrase) {
		return phrase(
			tr::now,
			lt_reaction,
			reactionWithEntities,
			tr::marked);
	};
	if (hideContent) {
		return simple(tr::lng_reaction_notext);
	}
	const auto media = item->media();
	const auto text = [&] {
		return tr::lng_reaction_text(
			tr::now,
			lt_reaction,
			reactionWithEntities,
			lt_text,
			item->notificationText(),
			tr::marked);
	};
	if (!media || media->webpage()) {
		return text();
	} else if (media->photo()) {
		return simple(tr::lng_reaction_photo);
	} else if (const auto document = media->document()) {
		if (document->isVoiceMessage()) {
			return simple(tr::lng_reaction_voice_message);
		} else if (document->isVideoMessage()) {
			return simple(tr::lng_reaction_video_message);
		} else if (document->isAnimation()) {
			return simple(tr::lng_reaction_gif);
		} else if (document->isVideoFile()) {
			return simple(tr::lng_reaction_video);
		} else if (const auto sticker = document->sticker()) {
			return tr::lng_reaction_sticker(
				tr::now,
				lt_reaction,
				reactionWithEntities,
				lt_emoji,
				tr::marked(WithEmojiPresentation(sticker->alt)),
				tr::marked);
		}
		return simple(tr::lng_reaction_document);
	} else if (const auto contact = media->sharedContact()) {
		const auto name = langFullName(
			contact->firstName,
			contact->lastName);
		return tr::lng_reaction_contact(
			tr::now,
			lt_reaction,
			reactionWithEntities,
			lt_name,
			tr::marked(name),
			tr::marked);
	} else if (media->location()) {
		return simple(tr::lng_reaction_location);
		// lng_reaction_live_location not used right now :(
	} else if (const auto poll = media->poll()) {
		return (poll->quiz()
			? tr::lng_reaction_quiz
			: tr::lng_reaction_poll)(
				tr::now,
				lt_reaction,
				reactionWithEntities,
				lt_title,
				poll->question,
				tr::marked);
	} else if (media->game()) {
		return simple(tr::lng_reaction_game);
	} else if (media->invoice()) {
		return simple(tr::lng_reaction_invoice);
	}
	return text();
}

TextWithEntities Manager::ComposePollVoteNotification(
		not_null<HistoryItem*> item,
		const QByteArray &option,
		bool hideContent) {
	if (hideContent) {
		return tr::lng_poll_vote_notext(tr::now, tr::marked);
	}
	const auto poll = LookupNotificationPoll(item);
	if (!poll) {
		return tr::lng_poll_vote_notext(tr::now, tr::marked);
	}
	if (const auto answer = poll->answerByOption(option)) {
		return tr::lng_poll_vote_option(
			tr::now,
			lt_option,
			answer->text,
			tr::marked);
	}
	return tr::lng_poll_vote(
		tr::now,
		lt_title,
		poll->question,
		tr::marked);
}

Manager::ContextId Manager::ItemContextId(not_null<HistoryItem*> item) {
	const auto history = item->history();
	return {
		.sessionId = history->session().uniqueId(),
		.peerId = history->peer->id,
		.topicRootId = item->topicRootId(),
		.monoforumPeerId = (history->amMonoforumAdmin()
			? item->sublistPeerId()
			: PeerId()),
	};
}

Manager::ContextId Manager::SublistContextId(
		not_null<Data::SavedSublist*> sublist) {
	return {
		.sessionId = sublist->session().uniqueId(),
		.peerId = sublist->owningHistory()->peer->id,
		// Monoforum items are never in a topic, so topicRootId() is General.
		.topicRootId = Data::ForumTopic::kGeneralId,
		.monoforumPeerId = sublist->sublistPeer()->id,
	};
}

TextWithEntities Manager::addTargetAccountName(
		TextWithEntities title,
		not_null<Main::Session*> session) {
	const auto add = [&] {
		for (const auto &[index, account] : Core::App().domain().accounts()) {
			if (const auto other = account->maybeSession()) {
				if (other != session) {
					return true;
				}
			}
		}
		return false;
	}();
	if (!add) {
		return title;
	}
	return title.append(accountNameSeparator()).append(
		(session->user()->username().isEmpty()
			? session->user()->name()
			: session->user()->username()));
}

QString Manager::addTargetAccountName(
		const QString &title,
		not_null<Main::Session*> session) {
	return addTargetAccountName(TextWithEntities{ title }, session).text;
}

QString Manager::accountNameSeparator() {
	return QString::fromUtf8(" \xE2\x9E\x9C ");
}

void Manager::notificationActivated(
		NotificationId id,
		ActivateOptions &&options) {
	onBeforeNotificationActivated(id);
	if (const auto session = system()->findSession(id.contextId.sessionId)) {
		const auto history = session->data().history(
			id.contextId.peerId);
		const auto item = history->owner().message(
			history->peer,
			id.msgId);
		const auto topic = item ? item->topic() : nullptr;
		const auto sublist = item ? item->savedSublist() : nullptr;
		const auto topicRootId = topic
			? topic->rootId()
			: (history->peer->isForum() && !history->peer->isBot())
			? id.contextId.topicRootId
			: MsgId();
		const auto monoforumPeerId = (sublist && sublist->parentChat())
			? sublist->sublistPeer()->id
			: id.contextId.monoforumPeerId;
		const auto replyToId = (id.msgId > 0
			&& !history->peer->isUser()
			&& id.msgId != topicRootId)
			? FullMsgId(history->peer->id, id.msgId)
			: FullMsgId();
		const auto replyTo = FullReplyTo{
			.messageId = replyToId,
			.topicRootId = topicRootId,
			.monoforumPeerId = monoforumPeerId,
		};
		const auto typed = !options.draft.text.isEmpty();
		const auto thread = typed
			? history->threadFor(topicRootId, monoforumPeerId)
			: nullptr;
		const auto shown = thread
			&& ranges::any_of(session->windows(), [&](const auto &window) {
				return (window->activeChatCurrent().thread() == thread);
			});
		const auto append = [=, draft = std::move(options.draft)] {
			AppendToLocalDraft(history, replyTo, draft);
		};
		if (typed && !shown) {
			session->local().readDraftsWithCursors(history);
			append();
		}
		const auto openSeparated = options.allowNewWindow
			&& base::IsCtrlPressed();
		const auto window = openNotificationMessage(
			history,
			id.msgId,
			openSeparated);
		if (shown) {
			Core::App().materializeLocalDrafts();
			append();
			const auto current = history->threadFor(
				topicRootId,
				monoforumPeerId);
			if (current) {
				session->changes().localDraftAdded(current, append);
			}
		}
		onAfterNotificationActivated(id, window);
	}
}

Window::SessionController *Manager::openNotificationMessage(
		not_null<History*> history,
		MsgId messageId,
		bool openSeparated) {
	if (Core::App().passcodeLocked()) {
		const auto window = history->session().tryResolveWindow();
		if (window) {
			window->widget()->showFromTray();
			window->widget()->setInnerFocus();
			system()->clearAll();
		}
		return window;
	}
	const auto item = history->owner().message(history->peer, messageId);
	const auto openExactlyMessage = !history->peer->isBroadcast()
		&& item
		&& item->isRegular()
		&& (item->out() || (item->mentionsMe() && !history->peer->isUser()));
	const auto topic = item ? item->topic() : nullptr;
	const auto sublist = item ? item->savedSublist() : nullptr;

	const auto guard = gsl::finally([&] {
		if (topic) {
			system()->clearFromTopic(topic);
		} else if (sublist && sublist->parentChat()) {
			system()->clearFromSublist(sublist);
		} else {
			system()->clearFromHistory(history);
		}
	});

	const auto separateId = !topic
		? Window::SeparateId(history->peer)
		: history->peer->useSubsectionTabs()
		? Window::SeparateId(Window::SeparateType::Chat, topic)
		: Window::SeparateId(Window::SeparateType::Forum, history);
	const auto separate = Core::App().separateWindowFor(separateId);
	const auto itemId = openExactlyMessage ? messageId : ShowAtUnreadMsgId;
	if (openSeparated && !separate && !topic) {
		// In case we're opening a chat history we first try to open it like
		// it is done from the main window context menu (that checks if the
		// chat isn't restricted and also closes the chat we're opening
		// in the window itself). If this couldn't be done, we open normally.
		const auto tryInExisting = [&](bool primary) {
			for (const auto &window : history->session().windows()) {
				if (primary && !window->window().id().primary()) {
					continue;
				} else if (!primary && !window->window().id().folder()) {
					continue;
				}
				window->showInNewWindow(separateId, itemId);
				const auto shown = Core::App().separateWindowFor(
					separateId);
				return shown ? shown->sessionController() : window.get();
			}
			return (Window::SessionController*)nullptr;
		};
		const auto shownPrimary = tryInExisting(true);
		const auto shown = shownPrimary
			? shownPrimary
			: tryInExisting(false);
		if (shown) {
			return shown;
		}
	}
	const auto window = separate
		? separate->sessionController()
		: (openSeparated && CanShowSeparateWindow(separateId))
		? Core::App().ensureSeparateWindowFor(
			separateId,
			itemId)->sessionController()
		: history->session().tryResolveWindow();
	if (window) {
		window->widget()->showFromTray();
		if (topic) {
			window->showTopic(topic, itemId, SectionShow::Way::Forward);
		} else if (sublist) {
			window->showSublist(sublist, itemId, SectionShow::Way::Forward);
		} else {
			window->showPeerHistory(
				history->peer->id,
				SectionShow::Way::Forward,
				itemId);
		}
	}
	return window;
}

void Manager::notificationReplied(
		NotificationId id,
		const TextWithTags &reply) {
	if (!id.contextId.sessionId
		|| !id.contextId.peerId
		|| Core::App().passcodeLocked()) {
		return;
	}

	const auto session = system()->findSession(id.contextId.sessionId);
	if (!session) {
		return;
	}
	const auto history = session->data().history(id.contextId.peerId);
	const auto item = history->owner().message(history->peer, id.msgId);
	const auto topic = item ? item->topic() : nullptr;
	const auto topicRootId = topic
		? topic->rootId()
		: id.contextId.topicRootId;
	const auto sublist = item ? item->savedSublist() : nullptr;
	const auto monoforumPeerId = (sublist && sublist->parentChat())
		? sublist->sublistPeer()->id
		: id.contextId.monoforumPeerId;

	auto message = Api::MessageToSend(
		Api::SendAction::FromOutsideChat(history));
	message.textWithTags = reply;
	const auto replyToId = (id.msgId > 0 && !history->peer->isUser()
		&& id.msgId != topicRootId)
		? id.msgId
		: history->peer->isForum()
		? topicRootId
		: MsgId(0);
	message.action.replyTo = {
		.messageId = { replyToId ? history->peer->id : 0, replyToId },
		.topicRootId = topic ? topic->rootId() : 0,
		.monoforumPeerId = monoforumPeerId,
	};
	history->session().api().sendMessage(std::move(message));

	if (item && item->isUnreadMention() && !item->isIncomingUnreadMedia()) {
		history->session().api().markContentsRead(item);
	}
}

void Manager::notificationActionActivated(
		NotificationId id,
		const QString &actionId) {
	if (Core::App().passcodeLocked()) {
		return;
	} else if (actionId == u"markAsRead"_q) {
		notificationReplied(id, {});
		return;
	}
	if (!actionId.startsWith(u"callbackButton:"_q)) {
		return;
	}
	const auto payload = QStringView(actionId).mid(15);
	const auto sep = payload.indexOf(':');
	if (sep < 0) {
		return;
	}
	const auto row = payload.left(sep).toInt();
	const auto column = payload.mid(sep + 1).toInt();
	if (!id.contextId.sessionId || !id.contextId.peerId) {
		return;
	}
	const auto session = system()->findSession(id.contextId.sessionId);
	if (!session) {
		return;
	}
	const auto history = session->data().history(id.contextId.peerId);
	const auto item = history->owner().message(history->peer, id.msgId);
	if (!item || !item->isRegular()) {
		return;
	}
	const auto owner = &history->owner();
	const auto fullId = item->fullId();
	const auto button = HistoryMessageMarkupButton::Get(
		owner,
		fullId,
		row,
		column);
	if (!button || button->requestId) {
		return;
	}
	using ButtonType = HistoryMessageMarkupButton::Type;
	if (button->type != ButtonType::Callback) {
		return;
	}
	auto flags = MTPmessages_GetBotCallbackAnswer::Flags(0);
	flags |= MTPmessages_GetBotCallbackAnswer::Flag::f_data;
	const auto sendData = button->data;
	button->requestId = session->api().request(
		MTPmessages_GetBotCallbackAnswer(
			MTP_flags(flags),
			history->peer->input(),
			MTP_int(item->id),
			MTP_bytes(sendData),
			MTP_inputCheckPasswordEmpty())
	).done([=](const MTPmessages_BotCallbackAnswer &result) {
		const auto item = owner->message(fullId);
		if (!item) {
			return;
		}
		if (const auto button = HistoryMessageMarkupButton::Get(
				owner,
				fullId,
				row,
				column)) {
			button->requestId = 0;
			owner->requestItemRepaint(item);
		}
	}).fail([=](const MTP::Error &error) {
		const auto item = owner->message(fullId);
		if (!item) {
			return;
		}
		if (const auto button = HistoryMessageMarkupButton::Get(
				owner,
				fullId,
				row,
				column)) {
			button->requestId = 0;
		}
	}).send();
}

void Manager::maybePlaySound(Fn<void()> playSound) {
	if (_system->volumeSupported()) {
		doMaybePlaySound(std::move(playSound));
	}
}

void NativeManager::doShowNotification(NotificationFields &&fields) {
	const auto pollVote = !fields.pollVoteOption.isEmpty();
	const auto type = fields.reactionFrom
		? (pollVote
			? Data::ItemNotificationType::PollVote
			: Data::ItemNotificationType::Reaction)
		: Data::ItemNotificationType::Message;
	const auto options = getNotificationOptions(fields.item, type);
	const auto item = fields.item;
	const auto peer = item->history()->peer;
	const auto reactionFrom = fields.reactionFrom;
	if (reactionFrom && options.hideNameAndPhoto) {
		return;
	}
	const auto scheduled = !options.hideNameAndPhoto
		&& !reactionFrom
		&& (item->out() || peer->isSelf())
		&& item->isFromScheduled();
	const auto subWithChat = [&] {
		const auto name = peer->name();
		const auto topic = item->topic();
		const auto sublist = item->savedSublist();
		return topic
			? (topic->title() + u" ("_q + name + ')')
			: (sublist && sublist->parentChat())
			? (sublist->sublistPeer()->shortName() + u" ("_q + name + ')')
			: name;
	};
	const auto title = options.hideNameAndPhoto
		? AppName.utf16()
		: (scheduled && peer->isSelf())
		? tr::lng_notification_reminder(tr::now)
		: subWithChat();
	const auto fullTitle = addTargetAccountName(title, &peer->session());
	const auto hideReactionSender = reactionFrom
		&& !peer->session().api().reactionsNotifySettings()
			.showPreviewsCurrent();
	const auto subtitle = reactionFrom
		? ((!hideReactionSender && reactionFrom != peer)
			? reactionFrom->name()
			: QString())
		: options.hideNameAndPhoto
		? QString()
		: item->notificationHeader();
	const auto text = pollVote
		? TextWithPermanentSpoiler(ComposePollVoteNotification(
			item,
			fields.pollVoteOption,
			options.hideMessageText))
		: reactionFrom
		? TextWithPermanentSpoiler(ComposeReactionNotification(
			item,
			fields.reactionId,
			options.hideMessageText))
		: options.hideMessageText
		? tr::lng_notification_preview(tr::now)
		: (fields.forwardedCount > 1)
		? tr::lng_forward_messages(tr::now, lt_count, fields.forwardedCount)
		: item->groupId()
		? tr::lng_in_dlg_album(tr::now)
		: TextWithForwardedChar(
			TextWithPermanentSpoiler(item->notificationText({
				.spoilerLoginCode = options.spoilerLoginCode,
			})),
			(fields.forwardedCount == 1));

	// #TODO optimize
	auto userpicView = item->history()->peer->createUserpicView();
	const auto owner = &item->history()->owner();
	const auto withSound = fields.soundId
		&& Core::App().settings().soundNotify();
	const auto sound = withSound ? [=, id = *fields.soundId] {
		return _localSoundCache.sound(id, [=] {
			return Core::App().notifications().lookupSoundBytes(owner, id);
		}, [=] {
			return Core::App().notifications().lookupSoundBytes(owner, 0);
		});
	} : Fn<NotificationSound()>();
	auto actions = std::vector<NotificationAction>();
	if (AllowNotificationActions(peer) && !options.hideMarkAsRead) {
		if (const auto markup = item->inlineReplyMarkup()) {
			using ButtonType = HistoryMessageMarkupButton::Type;
			const auto &rows = markup->data.rows;
			const auto rowsCount = int(rows.size());
			for (auto row = 0; row != rowsCount; ++row) {
				const auto &buttons = rows[row];
				const auto colsCount = int(buttons.size());
				for (auto col = 0; col != colsCount; ++col) {
					const auto &button = buttons[col];
					if (button.type == ButtonType::Callback) {
						actions.push_back({
							.id = u"callbackButton:%1:%2"_q.arg(row).arg(col),
							.text = button.text,
						});
					}
				}
			}
		}
	}
	const auto contextId = ItemContextId(item);
	doShowNativeNotification({
		.peer = item->history()->peer,
		.topicRootId = contextId.topicRootId,
		.monoforumPeerId = contextId.monoforumPeerId,
		.itemId = item->id,
		.title = scheduled ? WrapFromScheduled(fullTitle) : fullTitle,
		.subtitle = subtitle,
		.message = text,
		.sound = sound,
		.options = options,
		.actions = std::move(actions),
	}, userpicView);
}

bool NativeManager::forceHideDetails() const {
	return Core::App().screenIsLocked();
}

System::~System() = default;

QString WrapFromScheduled(const QString &text) {
	return QString::fromUtf8("\xF0\x9F\x93\x85 ") + text;
}

QRect NotificationDisplayRect(Window::Controller *controller) {
	const auto displayChecksum
		= Core::App().settings().notificationsDisplayChecksum();

	auto screen = (QScreen*)(nullptr);
	if (displayChecksum) {
		using namespace Platform;
		for (const auto candidateScreen : QGuiApplication::screens()) {
			if (ScreenNameChecksum(candidateScreen) == displayChecksum) {
				screen = candidateScreen;
				break;
			}
		}
	}

	if (screen) {
		return screen->availableGeometry();
	} else if (controller) {
		return controller->widget()->desktopRect();
	}
	// When the last monitor is removed QGuiApplication has no screens at
	// all, so primaryScreen() is nullptr.
	const auto primary = QGuiApplication::primaryScreen();
	return primary ? primary->availableGeometry() : QRect();
}

} // namespace Notifications
} // namespace Window
