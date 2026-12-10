/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar_host_mac.h"

#include "apiwrap.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/sandbox.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "data/data_folder.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_key.h"
#include "history/history.h"
#include "main/main_session.h"
#include "media/audio/media_audio.h"
#include "media/audio/media_audio_capture.h"
#include "media/player/media_player_instance.h"
#include "media/view/media_view_playback_controls.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "platform/mac/touchbar_picker_host_mac.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/empty_userpic.h"
#include "ui/userpic_view.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <rpl/deferred.h>

#include "styles/style_dialogs.h"

#include <QtGui/QPainter>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace TouchBar::App {
namespace {

constexpr auto kCommandBold = 0x010;
constexpr auto kCommandItalic = 0x011;
constexpr auto kCommandUnderline = 0x012;
constexpr auto kCommandStrikeOut = 0x013;
constexpr auto kCommandBlockquote = 0x014;
constexpr auto kCommandMonospace = 0x015;
constexpr auto kCommandClear = 0x016;
constexpr auto kCommandLink = 0x017;

const auto kSongType = AudioMsgId::Type::Song;

EnterAppLoop MakeEnterAppLoop() {
	return [](Fn<void()> callback) {
		Core::Sandbox::Instance().customEnterFromEventLoop([callback] {
			callback();
		});
	};
}

void SendKeyEvent(int command) {
	auto *focused = qobject_cast<QTextEdit*>(QApplication::focusWidget());
	if (!focused) {
		return;
	}
	auto key = 0;
	auto modifier = Qt::KeyboardModifiers(0) | Qt::ControlModifier;
	switch (command) {
	case kCommandBold:
		key = Qt::Key_B;
		break;
	case kCommandItalic:
		key = Qt::Key_I;
		break;
	case kCommandBlockquote:
		key = Qt::Key_Period;
		modifier |= Qt::ShiftModifier;
		break;
	case kCommandMonospace:
		key = Qt::Key_M;
		modifier |= Qt::ShiftModifier;
		break;
	case kCommandClear:
		key = Qt::Key_N;
		modifier |= Qt::ShiftModifier;
		break;
	case kCommandLink:
		key = Qt::Key_K;
		break;
	case kCommandUnderline:
		key = Qt::Key_U;
		break;
	case kCommandStrikeOut:
		key = Qt::Key_X;
		modifier |= Qt::ShiftModifier;
		break;
	}
	QApplication::postEvent(
		focused,
		std::make_unique<QKeyEvent>(
			QEvent::KeyPress,
			key,
			modifier).release());
	QApplication::postEvent(
		focused,
		std::make_unique<QKeyEvent>(
			QEvent::KeyRelease,
			key,
			modifier).release());
}

int CommandForFormat(FormatKind kind) {
	switch (kind) {
	case FormatKind::Bold: return kCommandBold;
	case FormatKind::Italic: return kCommandItalic;
	case FormatKind::Underline: return kCommandUnderline;
	case FormatKind::StrikeOut: return kCommandStrikeOut;
	case FormatKind::Blockquote: return kCommandBlockquote;
	case FormatKind::Monospace: return kCommandMonospace;
	case FormatKind::Clear: return kCommandClear;
	case FormatKind::Link: return kCommandLink;
	}
	return kCommandBold;
}

struct PinCache {
	Ui::PeerUserpicView view;
	InMemoryKey userpicKey;
	QImage userpic;
	Data::LastseenStatus lastseen;
	QString name;
	int unreadCount = -1;
	bool unreadMuted = false;
	bool dirty = true;
	bool initialized = false;
};

struct State {
	base::weak_ptr<Window::Controller> controller;
	rpl::lifetime lifetime;
	rpl::lifetime sessionLifetime;
	rpl::lifetime peerLifetime;
	rpl::lifetime activeChatLifetime;
	rpl::variable<RootSnapshot> root;
	rpl::variable<PinnedSnapshot> pinned;
	rpl::variable<TrackSnapshot> track;
	std::shared_ptr<PickerHostState> picker;
	base::Timer onlineTimer;
	base::flat_map<uint64_t, PinCache> pinCaches;
	QImage savedUserpic;
	QImage repliesUserpic;
	QImage archiveUserpic;
	TimeId nextOnlineTill = 0;
	uint64_t generation = 0;
	bool hasSession = false;
	bool lock = false;
	bool audio = false;
	bool recording = false;
	bool markdownDisabled = false;
	bool pickerAvailable = false;
	bool suppressPinnedRebuilds = false;
};

void RebuildPinned(const std::shared_ptr<State> &state, bool resubscribe);

void RefreshRoot(const std::shared_ptr<State> &state) {
	auto snapshot = state->root.current();
	snapshot.mode = (state->lock || state->recording)
		? RootSnapshot::Mode::Hidden
		: state->audio
		? RootSnapshot::Mode::Audio
		: state->hasSession
		? RootSnapshot::Mode::Main
		: RootSnapshot::Mode::Hidden;
	snapshot.hasSession = state->hasSession;
	snapshot.markdownDisabled = state->markdownDisabled;
	snapshot.pickerAvailable = state->pickerAvailable;
	snapshot.generation = state->generation;
	state->root = snapshot;
}

QImage PrepareUserpicImage() {
	const auto s = int(TouchBar::kCircleDiameter * style::DevicePixelRatio());
	auto result = QImage(QSize(s, s), QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	return result;
}

[[nodiscard]] Data::LastseenStatus CalculateLastseenStatus(
	not_null<PeerData*> peer) {
	if (const auto user = peer->asUser()) {
		return user->lastseen();
	}
	return Data::LastseenStatus();
}

bool IsOnlineEligible(not_null<PeerData*> peer) {
	if (const auto user = peer->asUser()) {
		return !user->isServiceUser()
			&& !user->isBot()
			&& !peer->isSelf();
	}
	return false;
}

const QImage &SavedUserpic(State &state) {
	if (state.savedUserpic.isNull()) {
		auto result = PrepareUserpicImage();
		auto paint = QPainter(&result);
		const auto s = result.width();
		Ui::EmptyUserpic::PaintSavedMessages(paint, 0, 0, s, s);
		paint.end();
		result.setDevicePixelRatio(style::DevicePixelRatio());
		state.savedUserpic = result;
	}
	return state.savedUserpic;
}

const QImage &RepliesUserpic(State &state) {
	if (state.repliesUserpic.isNull()) {
		auto result = PrepareUserpicImage();
		auto paint = QPainter(&result);
		const auto s = result.width();
		Ui::EmptyUserpic::PaintRepliesMessages(paint, 0, 0, s, s);
		paint.end();
		result.setDevicePixelRatio(style::DevicePixelRatio());
		state.repliesUserpic = result;
	}
	return state.repliesUserpic;
}

PinnedSnapshot BuildPinnedSnapshot(State &state, Main::Session &session) {
	PinnedSnapshot snapshot;
	snapshot.generation = state.generation;
	snapshot.selfPeerId = session.user()->id.value;
	state.nextOnlineTill = 0;

	auto &data = session.data();
	if (const auto folder = data.folderLoaded(Data::Folder::kId)) {
		snapshot.hasArchive = !folder->chatsList()->empty();
		if (snapshot.hasArchive) {
			if (state.archiveUserpic.isNull()) {
				auto result = PrepareUserpicImage();
				auto paint = QPainter(&result);
				folder->paintUserpic(paint, 0, 0, result.width());
				paint.end();
				result.setDevicePixelRatio(style::DevicePixelRatio());
				state.archiveUserpic = result;
			}
			snapshot.archiveUserpic = state.archiveUserpic;
		}
	}

	const auto now = base::unixtime::now();
	const auto order = data.pinnedChatsOrder(nullptr);
	snapshot.items.reserve(order.size());
	auto seen = std::vector<uint64_t>();
	seen.reserve(order.size());
	for (const auto &key : order) {
		const auto history = key.history();
		if (!history) {
			continue;
		}
		const auto peer = history->peer;
		PinnedItem item;
		item.peerId = peer->id.value;
		item.isSelf = peer->isSelf();
		item.isReplies = peer->isRepliesChat();
		seen.push_back(item.peerId);

		auto &cache = state.pinCaches[item.peerId];
		if (!cache.initialized) {
			cache.view = peer->createUserpicView();
			cache.initialized = true;
			cache.dirty = true;
		}
		if (!cache.dirty
			&& !item.isSelf
			&& !item.isReplies
			&& (cache.userpic.isNull()
				|| cache.userpicKey != peer->userpicUniqueKey(cache.view))) {
			cache.dirty = true;
		}
		if (cache.dirty) {
			item.name = peer->name();
			cache.name = item.name;
			if (item.isSelf) {
				item.userpic = SavedUserpic(state);
			} else if (item.isReplies) {
				item.userpic = RepliesUserpic(state);
			} else {
				const auto userpicKey = peer->userpicUniqueKey(cache.view);
				if (cache.userpic.isNull()
					|| cache.userpicKey != userpicKey) {
					cache.userpicKey = userpicKey;
					auto image = PrepareUserpicImage();
					auto paint = QPainter(&image);
					peer->paintUserpic(
						paint,
						cache.view,
						0,
						0,
						image.width());
					paint.end();
					image.setDevicePixelRatio(style::DevicePixelRatio());
					cache.userpic = image;
				}
				item.userpic = cache.userpic;
			}
			if (!item.isSelf) {
				const auto peerHistory = peer->owner().history(peer);
				const auto badges = peerHistory->chatListBadgesState();
				item.unreadCount = badges.unread
					? std::max(0, badges.unreadCounter)
					: -1;
				item.unreadMuted = badges.unreadMuted;
			}
			cache.unreadCount = item.unreadCount;
			cache.unreadMuted = item.unreadMuted;
			cache.dirty = false;
		} else {
			item.name = cache.name;
			item.userpic = item.isSelf
				? SavedUserpic(state)
				: item.isReplies
				? RepliesUserpic(state)
				: cache.userpic;
			item.unreadCount = cache.unreadCount;
			item.unreadMuted = cache.unreadMuted;
		}

		cache.lastseen = CalculateLastseenStatus(peer);
		if (IsOnlineEligible(peer)) {
			item.online = cache.lastseen.isOnline(now);
			const auto till = cache.lastseen.onlineTill();
			if (till > now
				&& (state.nextOnlineTill == 0
					|| till < state.nextOnlineTill)) {
				state.nextOnlineTill = till;
			}
		}

		snapshot.items.push_back(std::move(item));
	}
	auto stale = std::vector<uint64_t>();
	for (const auto &entry : state.pinCaches) {
		if (std::find(seen.begin(), seen.end(), entry.first) == seen.end()) {
			stale.push_back(entry.first);
		}
	}
	for (const auto peerId : stale) {
		state.pinCaches.erase(peerId);
	}
	return snapshot;
}

void ScheduleOnlineTimer(State &state) {
	state.onlineTimer.cancel();
	if (state.nextOnlineTill) {
		const auto left = state.nextOnlineTill - base::unixtime::now();
		if (left > 0) {
			state.onlineTimer.callOnce(
				crl::time(std::min(86400, left) * 1000));
		}
	}
}

void SetupPeerSubscriptions(
		const std::shared_ptr<State> &state,
		Main::Session &session) {
	state->peerLifetime.destroy();
	state->suppressPinnedRebuilds = true;
	const std::weak_ptr<State> weakState = state;
	using UpdateFlag = Data::PeerUpdate::Flag;

	const auto order = session.data().pinnedChatsOrder(nullptr);
	for (const auto &key : order) {
		const auto history = key.history();
		if (!history) {
			continue;
		}
		const auto peer = history->peer;
		const auto peerId = peer->id.value;

		session.changes().peerUpdates(
			peer,
			UpdateFlag::Photo
		) | rpl::on_next([weakState, peerId](const Data::PeerUpdate &) {
			if (const auto locked = weakState.lock()) {
				locked->pinCaches.erase(peerId);
				RebuildPinned(locked, false);
			}
		}, state->peerLifetime);

		if (IsOnlineEligible(peer)) {
			session.changes().peerUpdates(
				peer,
				UpdateFlag::OnlineStatus
			) | rpl::on_next([weakState](const Data::PeerUpdate &) {
				if (const auto locked = weakState.lock()) {
					RebuildPinned(locked, false);
				}
			}, state->peerLifetime);
		}

		rpl::merge(
			session.changes().historyUpdates(
				session.data().history(peer),
				Data::HistoryUpdate::Flag::UnreadView
			) | rpl::to_empty,
			session.changes().peerFlagsValue(
				peer,
				UpdateFlag::Notifications
			) | rpl::to_empty
		) | rpl::on_next([weakState, peerId] {
			if (const auto locked = weakState.lock()) {
				locked->pinCaches[peerId].dirty = true;
				RebuildPinned(locked, false);
			}
		}, state->peerLifetime);
	}
	state->suppressPinnedRebuilds = false;
}

void SetupSessionSubscriptions(
		const std::shared_ptr<State> &state,
		Main::Session &session) {
	const std::weak_ptr<State> weakState = state;

	session.data().pinnedDialogsOrderUpdated(
	) | rpl::on_next([weakState] {
		if (const auto locked = weakState.lock()) {
			RebuildPinned(locked, true);
		}
	}, state->sessionLifetime);

	session.downloaderTaskFinished(
	) | rpl::on_next([weakState] {
		if (const auto locked = weakState.lock()) {
			RebuildPinned(locked, false);
		}
	}, state->sessionLifetime);

	session.data().chatsListChanges(
	) | rpl::filter([](Data::Folder *folder) {
		return folder && (folder->id() == Data::Folder::kId);
	}) | rpl::on_next([weakState](Data::Folder *) {
		if (const auto locked = weakState.lock()) {
			RebuildPinned(locked, false);
		}
	}, state->sessionLifetime);
}

void RebuildPinned(const std::shared_ptr<State> &state, bool resubscribe) {
	if (state->suppressPinnedRebuilds) {
		return;
	}
	const auto controller = state->controller.get();
	if (!controller) {
		return;
	}
	const auto sessionController = controller->sessionController();
	if (!sessionController) {
		return;
	}
	auto &session = sessionController->session();
	state->pinned = BuildPinnedSnapshot(*state, session);
	if (resubscribe) {
		SetupPeerSubscriptions(state, session);
	}
	ScheduleOnlineTimer(*state);
}

} // namespace

TrackSnapshot FromPlayerTrackState(const Media::Player::TrackState &state) {
	TrackSnapshot result;
	switch (state.state) {
	case Media::Player::State::Stopped:
		result.state = PlaybackState::Stopped;
		break;
	case Media::Player::State::StoppedAtEnd:
		result.state = PlaybackState::StoppedAtEnd;
		break;
	case Media::Player::State::StoppedAtError:
		result.state = PlaybackState::StoppedAtError;
		break;
	case Media::Player::State::StoppedAtStart:
		result.state = PlaybackState::StoppedAtStart;
		break;
	case Media::Player::State::Starting:
		result.state = PlaybackState::Starting;
		break;
	case Media::Player::State::Playing:
		result.state = PlaybackState::Playing;
		break;
	case Media::Player::State::Stopping:
		result.state = PlaybackState::Stopping;
		break;
	case Media::Player::State::Pausing:
		result.state = PlaybackState::Pausing;
		break;
	case Media::Player::State::Paused:
		result.state = PlaybackState::Paused;
		break;
	case Media::Player::State::PausedAtEnd:
		result.state = PlaybackState::PausedAtEnd;
		break;
	case Media::Player::State::Resuming:
		result.state = PlaybackState::Resuming;
		break;
	}
	result.positionMs = state.position;
	result.lengthMs = state.length;
	const auto type = state.id.type();
	if (type == AudioMsgId::Type::Song
		|| type == AudioMsgId::Type::Voice) {
		result.nextAvailable = Media::Player::instance()->nextAvailable(type);
		result.previousAvailable
			= Media::Player::instance()->previousAvailable(type);
	}
	return result;
}

RootHost MakeRootHost(
		not_null<Window::Controller*> controller,
		rpl::producer<Ui::MarkdownEnabledState> markdownState) {
	auto state = std::make_shared<State>();
	state->controller = base::make_weak(controller);
	state->picker = std::make_shared<PickerHostState>(
		base::make_weak(controller));
	const std::weak_ptr<State> weakState = state;

	state->onlineTimer.setCallback([weakState] {
		if (const auto locked = weakState.lock()) {
			RebuildPinned(locked, false);
		}
	});

	controller->sessionControllerValue(
	) | rpl::on_next([weakState](Window::SessionController *current) {
		const auto locked = weakState.lock();
		if (!locked) {
			return;
		}
		const auto session = current ? &current->session() : nullptr;
		if (session && session->data().stickers().setsRef().empty()) {
			session->api().updateStickers();
		}
		locked->sessionLifetime.destroy();
		locked->peerLifetime.destroy();
		locked->activeChatLifetime.destroy();
		locked->onlineTimer.cancel();
		locked->pinCaches.clear();
		locked->savedUserpic = QImage();
		locked->repliesUserpic = QImage();
		locked->archiveUserpic = QImage();
		locked->hasSession = session != nullptr;
		locked->pickerAvailable = false;
		++locked->generation;
		if (current) {
			current->activeChatValue(
			) | rpl::map([](Dialogs::Key k) {
				const auto topic = k.topic();
				const auto peer = k.peer();
				const auto rights = ChatRestriction::SendStickers
					| ChatRestriction::SendOther;
				return topic
					? Data::CanSendAnyOf(topic, rights)
					: (peer && Data::CanSendAnyOf(peer, rights));
			}) | rpl::distinct_until_changed(
			) | rpl::on_next([weakState](bool available) {
				if (const auto state = weakState.lock()) {
					state->pickerAvailable = available;
					RefreshRoot(state);
				}
			}, locked->activeChatLifetime);
		}
		RefreshRoot(locked);
		if (session) {
			SetupSessionSubscriptions(locked, *session);
			RebuildPinned(locked, true);
		} else {
			auto empty = PinnedSnapshot();
			empty.generation = locked->generation;
			locked->pinned = empty;
		}
	}, state->lifetime);

	rpl::single(Core::App().passcodeLocked(
	)) | rpl::then(Core::App().passcodeLockChanges(
	)) | rpl::on_next([weakState](bool lockedValue) {
		if (const auto state = weakState.lock()) {
			state->lock = lockedValue;
			RefreshRoot(state);
		}
	}, state->lifetime);

	rpl::single(
		false
	) | rpl::then(rpl::merge(
		Media::Player::instance()->stops(kSongType) | rpl::map_to(false),
		Media::Player::instance()->startsPlay(kSongType) | rpl::map_to(true)
	)) | rpl::on_next([weakState](bool value) {
		if (const auto state = weakState.lock()) {
			state->audio = value;
			RefreshRoot(state);
		}
	}, state->lifetime);

	rpl::single(
		false
	) | rpl::then(Media::Capture::instance()->startedChanges(
	)) | rpl::on_next([weakState](bool value) {
		if (const auto state = weakState.lock()) {
			state->recording = value;
			RefreshRoot(state);
		}
	}, state->lifetime);

	std::move(
		markdownState
	) | rpl::on_next([weakState](Ui::MarkdownEnabledState value) {
		if (const auto state = weakState.lock()) {
			state->markdownDisabled = value.disabled();
			RefreshRoot(state);
		}
	}, state->lifetime);

	style::PaletteChanged(
	) | rpl::on_next([weakState] {
		if (const auto state = weakState.lock()) {
			state->pinCaches.clear();
			state->savedUserpic = QImage();
			state->repliesUserpic = QImage();
			state->archiveUserpic = QImage();
			RebuildPinned(state, false);
		}
	}, state->lifetime);

	Media::Player::instance()->updatedNotifier(
	) | rpl::filter([](const Media::Player::TrackState &trackState) {
		return trackState.id.type() == kSongType;
	}) | rpl::on_next([weakState](
		const Media::Player::TrackState &trackState) {
		if (const auto state = weakState.lock()) {
			state->track = FromPlayerTrackState(trackState);
		}
	}, state->lifetime);

	HostCommands commands;
	commands.enterAppLoop = MakeEnterAppLoop();
	commands.openPeer = [state](uint64_t peerId) {
		if (!peerId) {
			return;
		}
		const auto windowController = state->controller.get();
		if (!windowController) {
			return;
		}
		const auto sessionController = windowController->sessionController();
		if (!sessionController) {
			return;
		}
		const auto peer = sessionController->session().data().peerLoaded(
			::PeerId(peerId));
		if (!peer) {
			return;
		}
		sessionController->showPeerHistory(peer);
	};
	commands.openArchive = [state] {
		const auto windowController = state->controller.get();
		if (!windowController) {
			return;
		}
		const auto sessionController = windowController->sessionController();
		if (!sessionController) {
			return;
		}
		const auto folder = sessionController->session().data().folderLoaded(
			Data::Folder::kId);
		if (folder) {
			sessionController->openFolder(folder);
		}
	};
	commands.reorderPinned = [state](const std::vector<uint64_t> &peerIds) {
		const auto windowController = state->controller.get();
		if (!windowController) {
			return;
		}
		const auto sessionController = windowController->sessionController();
		if (!sessionController) {
			return;
		}
		auto &session = sessionController->session();
		auto &data = session.data();
		auto working = data.pinnedChatsOrder(nullptr);
		for (size_t target = 0; target < peerIds.size(); ++target) {
			const auto peer = data.peerLoaded(::PeerId(peerIds[target]));
			if (!peer) {
				continue;
			}
			const auto wanted = peer->owner().history(peer);
			auto position = working.size();
			for (size_t i = 0; i < working.size(); ++i) {
				if (working[i].history() == wanted.get()) {
					position = i;
					break;
				}
			}
			if (position >= working.size()) {
				continue;
			}
			while (position > target) {
				data.chatsList()->pinned()->reorder(
					working[position - 1],
					working[position]);
				std::swap(working[position - 1], working[position]);
				--position;
			}
		}
		session.api().savePinnedOrder(nullptr);
		data.notifyPinnedDialogsOrderUpdated();
	};
	commands.playerPlayPause = [] {
		Media::Player::instance()->playPause(kSongType);
	};
	commands.playerNext = [] { Media::Player::instance()->next(kSongType); };
	commands.playerPrevious = [] {
		Media::Player::instance()->previous(kSongType);
	};
	commands.playerStopAndClose = [] {
		Media::Player::instance()->stopAndClose();
	};
	commands.playerSeek = [](bool finished, double fraction) {
		if (finished) {
			Media::Player::instance()->finishSeeking(kSongType, fraction);
		} else {
			Media::Player::instance()->startSeeking(kSongType);
		}
	};
	commands.applyFormat = [](FormatKind kind) {
		SendKeyEvent(CommandForFormat(kind));
	};

	auto pickerCommands = state->picker->pickerCommands();
	pickerCommands.enterAppLoop = MakeEnterAppLoop();
	commands.sendSticker = std::move(pickerCommands.sendSticker);
	commands.insertEmoji = std::move(pickerCommands.insertEmoji);
	commands.previewSticker = std::move(pickerCommands.previewSticker);
	commands.refreshStickers = std::move(pickerCommands.refreshStickers);
	commands.refreshEmoji = std::move(pickerCommands.refreshEmoji);
	commands.stickerThumbnail = std::move(pickerCommands.stickerThumbnail);
	commands.stickerFrames = std::move(pickerCommands.stickerFrames);
	commands.stopStickerFrames = std::move(pickerCommands.stopStickerFrames);

	RootHost host;
	host.root = rpl::deferred([state] { return state->root.value(); });
	host.audioTrack = rpl::deferred([state] { return state->track.value(); });
	host.pinned = rpl::deferred([state] { return state->pinned.value(); });
	host.stickers = rpl::deferred([state] {
		return state->picker->stickers();
	});
	host.emoji = rpl::deferred([state] { return state->picker->emoji(); });
	host.commands = std::move(commands);
	return host;
}

MediaCommands MakeMediaCommands(
		not_null<Media::View::PlaybackControls::Delegate*> delegate) {
	auto *delegatePtr = delegate.get();
	MediaCommands commands;
	commands.enterAppLoop = MakeEnterAppLoop();
	commands.play = [delegatePtr] { delegatePtr->playbackControlsPlay(); };
	commands.pause = [delegatePtr] { delegatePtr->playbackControlsPause(); };
	commands.seek = [delegatePtr](bool finished, int64_t positionMs) {
		if (finished) {
			delegatePtr->playbackControlsSeekFinished(crl::time(positionMs));
		} else {
			delegatePtr->playbackControlsSeekProgress(crl::time(positionMs));
		}
	};
	commands.rotate = [delegatePtr] {
		delegatePtr->playbackControlsRotate();
	};
	commands.toFullscreen = [delegatePtr] {
		delegatePtr->playbackControlsToFullScreen();
	};
	commands.fromFullscreen = [delegatePtr] {
		delegatePtr->playbackControlsFromFullScreen();
	};
	commands.toPictureInPicture = [delegatePtr] {
		delegatePtr->playbackControlsToPictureInPicture();
	};
	return commands;
}

} // namespace TouchBar::App
