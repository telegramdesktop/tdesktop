/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/notify/data_notify_settings.h"

#include "api/api_ringtones.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_community.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "window/notifications_manager.h"

namespace Data {
namespace {

constexpr auto kMaxNotifyCheckDelay = 24 * 3600 * crl::time(1000);

[[nodiscard]] bool MutedFromUntil(TimeId until, crl::time *changesIn) {
	const auto now = base::unixtime::now();
	const auto result = (until > now) ? (until - now) : 0;
	if (changesIn) {
		*changesIn = (result > 0)
			? std::min(result * crl::time(1000), kMaxNotifyCheckDelay)
			: kMaxNotifyCheckDelay;
	}
	return (result > 0);
}

[[nodiscard]] bool SkipAddException(not_null<PeerData*> peer) {
	if (const auto user = peer->asUser()) {
		return user->isInaccessible() || user->isSelf();
	} else if (const auto chat = peer->asChat()) {
		return chat->isDeactivated() || chat->isForbidden();
	} else if (const auto channel = peer->asChannel()) {
		return channel->isForbidden() || channel->isCommunity();
	}
	return false;
}

[[nodiscard]] ChannelData *CommunityFallback(
		not_null<const PeerData*> peer) {
	if (const auto channel = peer->asChannel()) {
		if (!channel->isCommunity()) {
			if (const auto communityId = channel->linkedCommunityId()) {
				return channel->owner().channelLoaded(communityId);
			}
		}
	}
	return nullptr;
}

} // namespace

DefaultNotify DefaultNotifyType(not_null<const PeerData*> peer) {
	return (peer->isUser() || peer->isSecretChat())
		? DefaultNotify::User
		: (peer->isChat() || peer->isMegagroup())
		? DefaultNotify::Group
		: DefaultNotify::Broadcast;
}

MTPInputNotifyPeer DefaultNotifyToMTP(DefaultNotify type) {
	switch (type) {
	case DefaultNotify::User: return MTP_inputNotifyUsers();
	case DefaultNotify::Group: return MTP_inputNotifyChats();
	case DefaultNotify::Broadcast: return MTP_inputNotifyBroadcasts();
	}
	Unexpected("Default notify type in sendNotifySettingsUpdates");
}

NotifySettings::NotifySettings(not_null<Session*> owner)
: _owner(owner)
, _unmuteByFinishedTimer([=] { unmuteByFinished(); }) {
}

void NotifySettings::request(not_null<PeerData*> peer) {
	if (peer->notify().settingsUnknown() && !peer->isSecretChat()) {
		const auto channel = peer->asChannel();
		peer->session().api().requestNotifySettings(
			(channel && channel->isCommunity())
				? MTP_inputNotifyCommunity(channel->inputChannel())
				: MTP_inputNotifyPeer(peer->input()));
	}
	if (defaultSettings(peer).settingsUnknown()) {
		peer->session().api().requestNotifySettings(
			DefaultNotifyToMTP(DefaultNotifyType(peer)));
	}
}

void NotifySettings::request(not_null<Thread*> thread) {
	if (const auto topic = thread->asTopic()) {
		if (topic->notify().settingsUnknown()) {
			topic->session().api().requestNotifySettings(
				MTP_inputNotifyForumTopic(
					topic->peer()->input(),
					MTP_int(topic->rootId())));
		}
	}
	request(thread->peer());
}

void NotifySettings::apply(
		const MTPNotifyPeer &notifyPeer,
		const MTPPeerNotifySettings &settings) {
	notifyPeer.match([&](const MTPDnotifyUsers &) {
		apply(DefaultNotify::User, settings);
	}, [&](const MTPDnotifyChats &) {
		apply(DefaultNotify::Group, settings);
	}, [&](const MTPDnotifyBroadcasts &) {
		apply(DefaultNotify::Broadcast, settings);
	}, [&](const MTPDnotifyPeer &data) {
		apply(peerFromMTP(data.vpeer()), settings);
	}, [&](const MTPDnotifyForumTopic &data) {
		apply(peerFromMTP(data.vpeer()), data.vtop_msg_id().v, settings);
	}, [&](const MTPDnotifyCommunity &data) {
		apply(peerFromChannel(data.vcommunity_id().v), settings);
	});
}

void NotifySettings::apply(
		const MTPInputNotifyPeer &notifyPeer,
		const MTPPeerNotifySettings &settings) {
	const auto peerFromInput = [&](const MTPInputPeer &peer) {
		return peer.match([&](const MTPDinputPeerSelf &) {
			return _owner->session().userPeerId();
		}, [](const MTPDinputPeerUser &data) {
			return peerFromUser(data.vuser_id());
		}, [](const MTPDinputPeerChat &data) {
			return peerFromChat(data.vchat_id());
		}, [](const MTPDinputPeerChannel &data) {
			return peerFromChannel(data.vchannel_id());
		}, [](const MTPDinputPeerUserFromMessage &data) -> PeerId {
			return peerFromUser(data.vuser_id());
		}, [](const MTPDinputPeerChannelFromMessage &data) -> PeerId {
			return peerFromChannel(data.vchannel_id());
		}, [](const MTPDinputPeerEmpty &) -> PeerId {
			Unexpected("Empty peer in NotifySettings::apply.");
		});
	};
	notifyPeer.match([&](const MTPDinputNotifyUsers &) {
		apply(DefaultNotify::User, settings);
	}, [&](const MTPDinputNotifyChats &) {
		apply(DefaultNotify::Group, settings);
	}, [&](const MTPDinputNotifyBroadcasts &) {
		apply(DefaultNotify::Broadcast, settings);
	}, [&](const MTPDinputNotifyPeer &data) {
		apply(peerFromInput(data.vpeer()), settings);
	}, [&](const MTPDinputNotifyForumTopic &data) {
		apply(peerFromInput(data.vpeer()), data.vtop_msg_id().v, settings);
	}, [&](const MTPDinputNotifyCommunity &data) {
		apply(peerFromChannel(data.vcommunity().match(
			[](const MTPDinputChannel &d) {
				return d.vchannel_id().v;
			}, [](const MTPDinputChannelFromMessage &d) {
				return d.vchannel_id().v;
			}, [](const MTPDinputChannelEmpty &) {
				return uint64(0);
			})), settings);
	});
}

void NotifySettings::apply(
		DefaultNotify type,
		const MTPPeerNotifySettings &settings) {
	if (defaultValue(type).settings.change(settings)) {
		updateLocal(type);
		Core::App().notifications().checkDelayed();
	}
}

void NotifySettings::apply(
		PeerId peerId,
		const MTPPeerNotifySettings &settings) {
	if (const auto peer = _owner->peerLoaded(peerId)) {
		apply(peer, settings);
	}
}

void NotifySettings::apply(
		not_null<PeerData*> peer,
		const MTPPeerNotifySettings &settings) {
	if (peer->notify().change(settings)) {
		updateException(peer);
		updateLocal(peer);
		Core::App().notifications().checkDelayed();
	}
}

void NotifySettings::apply(
		PeerId peerId,
		MsgId topicRootId,
		const MTPPeerNotifySettings &settings) {
	if (const auto peer = _owner->peerLoaded(peerId)) {
		if (const auto topic = peer->forumTopicFor(topicRootId)) {
			apply(topic, settings);
		}
	}
}

void NotifySettings::apply(
		not_null<ForumTopic*> topic,
		const MTPPeerNotifySettings &settings) {
	if (topic->notify().change(settings)) {
		updateLocal(topic);
		Core::App().notifications().checkDelayed();
	}
}

void NotifySettings::update(
		not_null<Thread*> thread,
		MuteValue muteForSeconds,
		std::optional<bool> silentPosts,
		std::optional<NotifySound> sound,
		std::optional<bool> storiesMuted) {
	if (thread->notify().change(
			muteForSeconds,
			silentPosts,
			sound,
			storiesMuted)) {
		if (const auto history = thread->asHistory()) {
			updateException(history->peer);
		}
		updateLocal(thread);
		thread->session().api().updateNotifySettingsDelayed(thread);
	}
}

void NotifySettings::resetToDefault(not_null<Thread*> thread) {
	// Duplicated in clearExceptions(type) and resetToDefault(peer).
	if (thread->notify().resetToDefault()) {
		if (const auto history = thread->asHistory()) {
			updateException(history->peer);
		}
		updateLocal(thread);
		thread->session().api().updateNotifySettingsDelayed(thread);
		Core::App().notifications().checkDelayed();
	}
}

void NotifySettings::update(
		not_null<PeerData*> peer,
		MuteValue muteForSeconds,
		std::optional<bool> silentPosts,
		std::optional<NotifySound> sound,
		std::optional<bool> storiesMuted) {
	if (peer->notify().change(
			muteForSeconds,
			silentPosts,
			sound,
			storiesMuted)) {
		updateException(peer);
		updateLocal(peer);
		peer->session().api().updateNotifySettingsDelayed(peer);
	}
}

void NotifySettings::resetToDefault(not_null<PeerData*> peer) {
	// Duplicated in clearExceptions(type) and resetToDefault(thread).
	if (peer->notify().resetToDefault()) {
		updateException(peer);
		updateLocal(peer);
		peer->session().api().updateNotifySettingsDelayed(peer);
		Core::App().notifications().checkDelayed();
	}
}

void NotifySettings::forumParentMuteUpdated(not_null<Forum*> forum) {
	const auto muted = forum->history()->muted();
	forum->enumerateTopics([&](not_null<ForumTopic*> topic) {
		if (topic->muted() != muted && !topic->notify().muteUntil()) {
			updateLocal(topic);
		}
	});
}

void NotifySettings::communityParentMuteUpdated(
		not_null<ChannelData*> community) {
	if (const auto info = community->communityInfo()) {
		for (const auto &history : info->histories()) {
			updateLocal(history->peer);
		}
	}
}

auto NotifySettings::defaultValue(DefaultNotify type)
-> DefaultValue & {
	const auto index = static_cast<int>(type);
	Assert(index >= 0 && index < base::array_size(_defaultValues));
	return _defaultValues[index];
}

auto NotifySettings::defaultValue(DefaultNotify type) const
-> const DefaultValue & {
	const auto index = static_cast<int>(type);
	Assert(index >= 0 && index < base::array_size(_defaultValues));
	return _defaultValues[index];
}

const PeerNotifySettings &NotifySettings::defaultSettings(
		not_null<const PeerData*> peer) const {
	return defaultSettings(DefaultNotifyType(peer));
}

const PeerNotifySettings &NotifySettings::defaultSettings(
		DefaultNotify type) const {
	return defaultValue(type).settings;
}

bool NotifySettings::isMuted(DefaultNotify type) const {
	if (const auto until = defaultSettings(type).muteUntil()) {
		return MutedFromUntil(*until, nullptr);
	}
	return true;
}

void NotifySettings::defaultUpdate(
		DefaultNotify type,
		MuteValue muteForSeconds,
		std::optional<bool> silentPosts,
		std::optional<NotifySound> sound,
		std::optional<bool> storiesMuted) {
	auto &settings = defaultValue(type).settings;
	if (settings.change(muteForSeconds, silentPosts, sound, storiesMuted)) {
		updateLocal(type);
		_owner->session().api().updateNotifySettingsDelayed(type);
	}
}

void NotifySettings::updateLocal(not_null<Thread*> thread) {
	const auto topic = thread->asTopic();
	if (!topic) {
		return updateLocal(thread->peer());
	}
	auto changesIn = crl::time(0);
	const auto muted = isMuted(topic, &changesIn);
	topic->setMuted(muted);
	if (muted) {
		auto &lifetime = _mutedTopics.emplace(
			topic,
			rpl::lifetime()).first->second;
		topic->destroyed() | rpl::on_next([=] {
			_mutedTopics.erase(topic);
		}, lifetime);
		unmuteByFinishedDelayed(changesIn);
		Core::App().notifications().clearIncomingFromTopic(topic);
	} else {
		_mutedTopics.erase(topic);
	}
	cacheSound(topic->notify().sound());
}

void NotifySettings::updateLocal(not_null<PeerData*> peer) {
	const auto history = _owner->historyLoaded(peer->id);
	auto changesIn = crl::time(0);
	const auto muted = isMuted(peer, &changesIn);
	const auto changeInHistory = history && (history->muted() != muted);
	if (changeInHistory) {
		history->setMuted(muted);
		// Notification already sent.
	} else {
		if (const auto forum = peer->forum()) {
			forumParentMuteUpdated(forum);
		}
		peer->session().changes().peerUpdated(
			peer,
			PeerUpdate::Flag::Notifications);
	}

	if (muted) {
		_mutedPeers.emplace(peer);
		unmuteByFinishedDelayed(changesIn);
		if (history) {
			Core::App().notifications().clearIncomingFromHistory(history);
		}
	} else {
		_mutedPeers.erase(peer);
	}
	cacheSound(peer->notify().sound());
}

void NotifySettings::cacheSound(DocumentId id) {
	cacheSound(_owner->document(id));
}

void NotifySettings::cacheSound(not_null<DocumentData*> document) {
	if (document->isNull()) {
		return;
	}
	const auto view = document->createMediaView();
	_ringtones.views.emplace(document->id, view);
	document->forceToCache(true);
	document->save(FileOriginRingtones(), QString());
}

void NotifySettings::cacheSound(const std::optional<NotifySound> &sound) {
	if (!sound || !sound->id) {
		return;
	} else if (const auto doc = _owner->document(sound->id); !doc->isNull()) {
		cacheSound(doc);
		return;
	}
	_ringtones.pendingIds.push_back(sound->id);
	if (_ringtones.pendingLifetime) {
		return;
	}
	// Not requested yet.
	_owner->session().api().ringtones().listUpdates(
	) | rpl::on_next([=] {
		for (const auto id : base::take(_ringtones.pendingIds)) {
			cacheSound(id);
		}
		_ringtones.pendingLifetime.destroy();
	}, _ringtones.pendingLifetime);
	_owner->session().api().ringtones().requestList();
}

void NotifySettings::updateLocal(DefaultNotify type) {
	defaultValue(type).updates.fire({});

	const auto goodForUpdate = [&](
			not_null<const PeerData*> peer,
			const PeerNotifySettings &settings) {
		auto &peers = peer->notify();
		return !peers.settingsUnknown()
			&& ((!peers.muteUntil() && settings.muteUntil())
				|| (!peers.silentPosts() && settings.silentPosts())
				|| (!peers.sound() && settings.sound()));
	};

	const auto callback = [&](not_null<PeerData*> peer) {
		if (goodForUpdate(peer, defaultSettings(type))) {
			updateLocal(peer);
		}
	};
	switch (type) {
	case DefaultNotify::User:
		_owner->enumerateUsers(callback);
		for (const auto id : _owner->session().local().secretChatsIds()) {
			const auto peerId = peerFromSecretChat(id);
			if (const auto peer = _owner->peerLoaded(peerId)) {
				callback(peer);
			}
		}
		break;
	case DefaultNotify::Group: _owner->enumerateGroups(callback); break;
	case DefaultNotify::Broadcast:
		_owner->enumerateBroadcasts(callback);
		break;
	}
	cacheSound(defaultValue(type).settings.sound());
}

std::shared_ptr<DocumentMedia> NotifySettings::lookupRingtone(
		DocumentId id) const {
	if (!id) {
		return nullptr;
	}
	const auto it = _ringtones.views.find(id);
	return (it == end(_ringtones.views)) ? nullptr : it->second;
}

void NotifySettings::unmuteByFinishedDelayed(crl::time delay) {
	accumulate_min(delay, kMaxNotifyCheckDelay);
	if (!_unmuteByFinishedTimer.isActive()
		|| _unmuteByFinishedTimer.remainingTime() > delay) {
		_unmuteByFinishedTimer.callOnce(delay);
	}
}

void NotifySettings::unmuteByFinished() {
	auto changesInMin = crl::time(0);
	for (auto i = begin(_mutedPeers); i != end(_mutedPeers);) {
		const auto history = _owner->historyLoaded((*i)->id);
		auto changesIn = crl::time(0);
		const auto muted = isMuted(*i, &changesIn);
		if (history) {
			history->setMuted(muted);
		}
		if (muted) {
			if (!changesInMin || changesInMin > changesIn) {
				changesInMin = changesIn;
			}
			++i;
		} else {
			i = _mutedPeers.erase(i);
		}
	}
	for (auto i = begin(_mutedTopics); i != end(_mutedTopics);) {
		auto changesIn = crl::time(0);
		const auto topic = i->first;
		const auto muted = isMuted(topic, &changesIn);
		topic->setMuted(muted);
		if (muted) {
			if (!changesInMin || changesInMin > changesIn) {
				changesInMin = changesIn;
			}
			++i;
		} else {
			i = _mutedTopics.erase(i);
		}
	}
	if (changesInMin) {
		unmuteByFinishedDelayed(changesInMin);
	}
}

bool NotifySettings::isMuted(
		not_null<const Thread*> thread,
		crl::time *changesIn) const {
	const auto topic = thread->asTopic();
	const auto until = topic ? topic->notify().muteUntil() : std::nullopt;
	return until
		? MutedFromUntil(*until, changesIn)
		: isMuted(thread->peer(), changesIn);
}

bool NotifySettings::isMuted(not_null<const Thread*> thread) const {
	return isMuted(thread, nullptr);
}

NotifySound NotifySettings::sound(not_null<const Thread*> thread) const {
	const auto topic = thread->asTopic();
	const auto sound = topic ? topic->notify().sound() : std::nullopt;
	return sound ? *sound : this->sound(thread->peer());
}

bool NotifySettings::muteUnknown(not_null<const Thread*> thread) const {
	const auto topic = thread->asTopic();
	return (topic && topic->notify().settingsUnknown())
		|| ((!topic || !topic->notify().muteUntil().has_value())
			&& muteUnknown(thread->peer()));
}

bool NotifySettings::soundUnknown(not_null<const Thread*> thread) const {
	const auto topic = thread->asTopic();
	return (topic && topic->notify().settingsUnknown())
		|| ((!topic || !topic->notify().sound().has_value())
			&& soundUnknown(thread->peer()));
}

bool NotifySettings::isMuted(
		not_null<const PeerData*> peer,
		crl::time *changesIn) const {
	if (const auto until = peer->notify().muteUntil()) {
		return MutedFromUntil(*until, changesIn);
	} else if (const auto community = CommunityFallback(peer)) {
		if (const auto until = community->notify().muteUntil()) {
			return MutedFromUntil(*until, changesIn);
		}
	}
	if (const auto until = defaultSettings(peer).muteUntil()) {
		return MutedFromUntil(*until, changesIn);
	}
	return true;
}

bool NotifySettings::isMuted(not_null<const PeerData*> peer) const {
	return isMuted(peer, nullptr);
}

bool NotifySettings::silentPosts(not_null<const PeerData*> peer) const {
	if (const auto silent = peer->notify().silentPosts()) {
		return *silent;
	} else if (const auto community = CommunityFallback(peer)) {
		if (const auto silent = community->notify().silentPosts()) {
			return *silent;
		}
	}
	if (const auto silent = defaultSettings(peer).silentPosts()) {
		return *silent;
	}
	return false;
}

NotifySound NotifySettings::sound(not_null<const PeerData*> peer) const {
	// Explicitly ignore a notify sound for Saved Messages
	// to follow the global notify sound.
	if (const auto sound = peer->notify().sound(); !peer->isSelf() && sound) {
		return *sound;
	} else if (const auto community = CommunityFallback(peer)) {
		if (const auto sound = community->notify().sound()) {
			return *sound;
		}
	}
	if (const auto sound = defaultSettings(peer).sound()) {
		return *sound;
	}
	return {};
}

bool NotifySettings::muteUnknown(not_null<const PeerData*> peer) const {
	if (peer->notify().settingsUnknown()) {
		return true;
	} else if (peer->notify().muteUntil().has_value()) {
		return false;
	} else if (const auto community = CommunityFallback(peer)) {
		return community->notify().settingsUnknown()
			|| (!community->notify().muteUntil().has_value()
				&& defaultSettings(peer).settingsUnknown());
	}
	return defaultSettings(peer).settingsUnknown();
}

bool NotifySettings::silentPostsUnknown(
		not_null<const PeerData*> peer) const {
	if (peer->notify().settingsUnknown()) {
		return true;
	} else if (peer->notify().silentPosts().has_value()) {
		return false;
	} else if (const auto community = CommunityFallback(peer)) {
		return community->notify().settingsUnknown()
			|| (!community->notify().silentPosts().has_value()
				&& defaultSettings(peer).settingsUnknown());
	}
	return defaultSettings(peer).settingsUnknown();
}

bool NotifySettings::soundUnknown(not_null<const PeerData*> peer) const {
	if (peer->notify().settingsUnknown()) {
		return true;
	} else if (peer->notify().sound().has_value()) {
		return false;
	} else if (const auto community = CommunityFallback(peer)) {
		return community->notify().settingsUnknown()
			|| (!community->notify().sound().has_value()
				&& defaultSettings(peer).settingsUnknown());
	}
	return defaultSettings(peer).settingsUnknown();
}

bool NotifySettings::settingsUnknown(not_null<const PeerData*> peer) const {
	return muteUnknown(peer)
		|| silentPostsUnknown(peer)
		|| soundUnknown(peer);
}

bool NotifySettings::settingsUnknown(not_null<const Thread*> thread) const {
	const auto topic = thread->asTopic();
	return muteUnknown(thread)
		|| soundUnknown(thread)
		|| (!topic && silentPostsUnknown(thread->peer()));
}

rpl::producer<> NotifySettings::defaultUpdates(DefaultNotify type) const {
	return defaultValue(type).updates.events();
}

rpl::producer<> NotifySettings::defaultUpdates(
		not_null<const PeerData*> peer) const {
	return defaultUpdates(peer->isUser()
		? DefaultNotify::User
		: (peer->isChat() || peer->isMegagroup())
		? DefaultNotify::Group
		: DefaultNotify::Broadcast);
}

void NotifySettings::loadExceptions() {
	for (auto i = 0; i != kDefaultNotifyTypes; ++i) {
		if (_exceptionsRequestId[i]) {
			continue;
		}
		const auto type = static_cast<DefaultNotify>(i);
		const auto api = &_owner->session().api();
		const auto requestId = api->request(MTPaccount_GetNotifyExceptions(
			MTP_flags(MTPaccount_GetNotifyExceptions::Flag::f_peer),
			DefaultNotifyToMTP(type)
		)).done([=](const MTPUpdates &result) {
			api->applyUpdates(result);
		}).send();
		_exceptionsRequestId[i] = requestId;
	}
}

void NotifySettings::updateException(not_null<PeerData*> peer) {
	const auto type = DefaultNotifyType(peer);
	const auto index = static_cast<int>(type);
	const auto exception = peer->notify().muteUntil().has_value();
	if (!exception) {
		if (_exceptions[index].remove(peer)) {
			exceptionsUpdated(type);
		}
	} else if (SkipAddException(peer)) {
		return;
	} else if (_exceptions[index].emplace(peer).second) {
		exceptionsUpdated(type);
	}
}

void NotifySettings::exceptionsUpdated(DefaultNotify type) {
	if (!ranges::contains(_exceptionsUpdatesScheduled, true)) {
		crl::on_main(&_owner->session(), [=] {
			const auto scheduled = base::take(_exceptionsUpdatesScheduled);
			for (auto i = 0; i != kDefaultNotifyTypes; ++i) {
				if (scheduled[i]) {
					_exceptionsUpdates.fire(static_cast<DefaultNotify>(i));
				}
			}
		});
	}
	_exceptionsUpdatesScheduled[static_cast<int>(type)] = true;
}

rpl::producer<DefaultNotify> NotifySettings::exceptionsUpdates() const {
	return _exceptionsUpdates.events();
}

const base::flat_set<not_null<PeerData*>> &NotifySettings::exceptions(
		DefaultNotify type) const {
	const auto index = static_cast<int>(type);
	Assert(index >= 0 && index < kDefaultNotifyTypes);

	return _exceptions[index];
}

void NotifySettings::clearExceptions(DefaultNotify type) {
	const auto index = static_cast<int>(type);
	const auto list = base::take(_exceptions[index]);
	if (list.empty()) {
		return;
	}
	for (const auto &peer : list) {
		// Duplicated in resetToDefault(peer / thread).
		if (peer->notify().resetToDefault()) {
			updateLocal(peer);
			peer->session().api().updateNotifySettingsDelayed(peer);
		}
	}
	Core::App().notifications().checkDelayed();
	exceptionsUpdated(type);
}

} // namespace Data
