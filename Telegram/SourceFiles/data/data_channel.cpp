/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_channel.h"

#include "api/api_chat_invite.h"
#include "api/api_credits.h"
#include "api/api_global_privacy.h"
#include "api/api_invite_links.h"
#include "api/api_share_themes.h"
#include "api/api_statistics.h"
#include "apiwrap.h"
#include "base/timer_rpl.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/components/credits.h"
#include "data/notify/data_notify_settings.h"
#include "data/data_changes.h"
#include "data/data_channel_admins.h"
#include "data/data_chat.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_icons.h"
#include "data/data_group_call.h"
#include "data/data_histories.h"
#include "data/data_message_reactions.h"
#include "data/data_saved_messages.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_user.h"
#include "data/data_wall_paper.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/session/send_as_peers.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "tgw/tgw_storage.h"
#include "ui/unread_badge.h"
#include "window/notifications_manager.h"

namespace {

using UpdateFlag = Data::PeerUpdate::Flag;

} // namespace

MegagroupInfo::MegagroupInfo() = default;

MegagroupInfo::~MegagroupInfo() = default;

ChatData *MegagroupInfo::getMigrateFromChat() const {
	return _migratedFrom;
}

void MegagroupInfo::setMigrateFromChat(ChatData *chat) {
	_migratedFrom = chat;
}

const ChannelLocation *MegagroupInfo::getLocation() const {
	return _location.address.isEmpty() ? nullptr : &_location;
}

void MegagroupInfo::setLocation(const ChannelLocation &location) {
	_location = location;
}

Data::ChatBotCommands::Changed MegagroupInfo::setBotCommands(
		const std::vector<Data::BotCommands> &list) {
	return _botCommands.update(list);
}

void MegagroupInfo::ensureForum(not_null<ChannelData*> that) {
	if (!_forum) {
		const auto history = that->owner().history(that);
		_forum = std::make_unique<Data::Forum>(history);
		history->forumChanged(nullptr);
	}
}

Data::Forum *MegagroupInfo::forum() const {
	return _forum.get();
}

std::unique_ptr<Data::Forum> MegagroupInfo::takeForumData() {
	if (auto result = base::take(_forum)) {
		result->history()->forumChanged(result.get());
		return result;
	}
	return nullptr;
}

void MegagroupInfo::ensureMonoforum(not_null<ChannelData*> that) {
	if (!_monoforum) {
		const auto history = that->owner().history(that);
		_monoforum = std::make_unique<Data::SavedMessages>(
			&that->owner(),
			that);
		history->monoforumChanged(nullptr);
	}
}

Data::SavedMessages *MegagroupInfo::monoforum() const {
	return _monoforum.get();
}

std::unique_ptr<Data::SavedMessages> MegagroupInfo::takeMonoforumData() {
	if (auto result = base::take(_monoforum)) {
		const auto history = result->owner().history(result->parentChat());
		history->monoforumChanged(result.get());
		return result;
	}
	return nullptr;
}

ChannelData::ChannelData(not_null<Data::Session*> owner, PeerId id)
: PeerData(owner, id)
, _ptsWaiter(&owner->session().updates()) {
}

void ChannelData::setPhoto(const MTPChatPhoto &photo) {
	photo.match([&](const MTPDchatPhoto & data) {
		updateUserpic(
			data.vphoto_id().v,
			data.vdc_id().v,
			data.is_has_video());
	}, [&](const MTPDchatPhotoEmpty &) {
		clearUserpic();
	});
}

void ChannelData::setName(
		const QString &newName,
		const QString &newUsername) {
	updateNameDelayed(newName.isEmpty() ? name() : newName, {}, newUsername);
}

void ChannelData::setUsername(const QString &username) {
	_username.setUsername(username);
}

void ChannelData::setUsernames(const Data::Usernames &newUsernames) {
	const auto wasUsername = username();
	const auto wasUsernames = usernames();
	_username.setUsernames(newUsernames);
	const auto nowUsername = username();
	const auto nowUsernames = usernames();
	session().changes().peerUpdated(
		this,
		UpdateFlag()
		| ((wasUsername != nowUsername)
			? UpdateFlag::Username
			: UpdateFlag())
		| (!ranges::equal(wasUsernames, nowUsernames)
			? UpdateFlag::Usernames
			: UpdateFlag()));
}

QString ChannelData::username() const {
	return _username.username();
}

QString ChannelData::editableUsername() const {
	return _username.editableUsername();
}

const std::vector<QString> &ChannelData::usernames() const {
	return _username.usernames();
}

bool ChannelData::isUsernameEditable(QString username) const {
	return _username.isEditable(username);
}

void ChannelData::setAccessHash(uint64 accessHash) {
	_accessHash = accessHash;
}

void ChannelData::setFlags(ChannelDataFlags which) {
	if (which & Flag::MonoforumAdmin) {
		which |= Flag::Monoforum;
	}
	if (which & (Flag::Forum | Flag::Monoforum)) {
		which |= Flag::Megagroup;
	}
	if (which & Flag::Monoforum) {
		which &= ~Flag::Forum;
	}
	const auto diff = flags() ^ which;
	if ((which & Flag::Megagroup) && !mgInfo) {
		mgInfo = std::make_unique<MegagroupInfo>();
	}
	if ((which & Flag::Community) && !_communityInfo) {
		_communityInfo = std::make_unique<Data::CommunityInfo>(this);
	}

	// Let Data::Forum live till the end of _flags.set.
	// That way the data can be used in changes handler.
	// Example: render frame for forum auto-closing animation.
	const auto takenForum = ((diff & Flag::Forum) && !(which & Flag::Forum))
		? mgInfo->takeForumData()
		: nullptr;
	const auto takenMonoforum = ((diff & Flag::MonoforumAdmin)
		&& !(which & Flag::MonoforumAdmin))
		? mgInfo->takeMonoforumData()
		: nullptr;
	const auto wasIn = amIn();
	const auto wasParticipant = amParticipant();
	if ((diff & Flag::MonoforumAdmin) && (which & Flag::MonoforumAdmin)) {
		mgInfo->ensureMonoforum(this);
	} else if ((diff & Flag::Forum) && (which & Flag::Forum)) {
		mgInfo->ensureForum(this);
	}
	_flags.set(which);
	if (diff & (Flag::Left | Flag::Forbidden)) {
		if (const auto chat = getMigrateFromChat()) {
			session().changes().peerUpdated(chat, UpdateFlag::Migration);
			session().changes().peerUpdated(this, UpdateFlag::Migration);
		}

		// A membership change in a community member chat moves its history
		// between the community's joined and other-linked lists.
		if (const auto communityId = linkedCommunityId()) {
			if (const auto community = owner().channelLoaded(communityId)) {
				if (const auto info = community->communityInfo()) {
					if (const auto history = owner().historyLoaded(this)) {
						info->refreshOneMembership(history);
					}
					community->session().api().reloadFullPeer(community);
				}
			}
		}
	}
	if ((diff & (Flag::Left | Flag::Forbidden | Flag::InNews))
		&& wasParticipant) {
		const auto lostAccess = [=] {
			return !amParticipant()
				&& (wasIn || isForbidden() || !isPublic());
		};
		if (lostAccess()) {
			crl::on_main(&session(), [=] {
				if (lostAccess()) {
					Core::App().closeChatFromWindows(this);
				}
			});
		}
	}
	if (diff & (Flag::Forum
		| Flag::MonoforumAdmin
		| Flag::CallNotEmpty
		| Flag::SimilarExpanded
		| Flag::Signatures
		| Flag::SignatureProfiles
		| Flag::ForumTabs)) {
		if (const auto history = this->owner().historyLoaded(this)) {
			if (diff & Flag::CallNotEmpty) {
				history->updateChatListEntry();
			}
			if (diff & (Flag::Forum | Flag::MonoforumAdmin)) {
				Core::App().notifications().clearFromHistory(history);
				history->updateChatListEntryHeight();
				if (history->inChatList()) {
					if (const auto forum = this->forum()) {
						forum->preloadTopics();
					} else if (const auto monoforum = this->monoforum()) {
						monoforum->preloadSublists();
					}
				}
			}
			if (diff & Flag::SimilarExpanded) {
				if (const auto item = history->joinedMessageInstance()) {
					history->owner().requestItemResize(item);
				}
			}
			if (diff & Flag::SignatureProfiles) {
				history->forceFullResize();
			}
			if (diff & (Flag::Signatures | Flag::SignatureProfiles)) {
				session().changes().peerUpdated(this, UpdateFlag::Rights);
			}
			if (diff & Flag::ForumTabs) {
				history->forumTabsChanged(which & Flag::ForumTabs);
			}
		}
	}
	if ((which & Flag::Community)
		&& (diff & (Flag::Community
			| Flag::CommunityCollapsed
			| Flag::Forbidden
			| Flag::Left))) {
		if (const auto info = communityInfo()) {
			info->collapsedChanged();
			if (const auto history = owner().historyLoaded(this)) {
				if (history->inChatList() && !wasFullUpdated()) {
					session().api().requestFullPeer(this);
				}
			}
		}
	}
	if (const auto raw = takenForum.get()) {
		owner().forumIcons().clearUserpicsReset(raw);
	}
}

void ChannelData::addFlags(ChannelDataFlags which) {
	setFlags(flags() | which);
}

void ChannelData::removeFlags(ChannelDataFlags which) {
	setFlags(flags() & ~which);
}

void ChannelData::setInviteLink(const QString &newInviteLink) {
	_inviteLink = newInviteLink;
}

bool ChannelData::canHaveInviteLink() const {
	return amCreator()
		|| (adminRights() & AdminRight::InviteByLinkOrAdd);
}

void ChannelData::setLocation(const MTPChannelLocation &data) {
	if (!mgInfo) {
		return;
	}
	const auto was = mgInfo->getLocation();
	const auto wasValue = was ? *was : ChannelLocation();
	data.match([&](const MTPDchannelLocation &data) {
		const auto point = Data::LocationPoint::FromMTP(data.vgeo_point());
		if (point) {
			mgInfo->setLocation({
				qs(data.vaddress()),
				*point
			});
		} else {
			mgInfo->setLocation(ChannelLocation());
		}
	}, [&](const MTPDchannelLocationEmpty &) {
		mgInfo->setLocation(ChannelLocation());
	});
	const auto now = mgInfo->getLocation();
	const auto nowValue = now ? *now : ChannelLocation();
	if (was != now || (was && wasValue != nowValue)) {
		session().changes().peerUpdated(
			this,
			UpdateFlag::ChannelLocation);
	}
}

const ChannelLocation *ChannelData::getLocation() const {
	return mgInfo ? mgInfo->getLocation() : nullptr;
}

void ChannelData::setDiscussionLink(ChannelData *linked) {
	if (_discussionLink != linked || !_discussionLinkKnown) {
		_discussionLink = linked;
		_discussionLinkKnown = true;
		if (const auto history = owner().historyLoaded(this)) {
			history->forceFullResize();
		}
		session().changes().peerUpdated(this, UpdateFlag::DiscussionLink);
	}
}

ChannelData *ChannelData::discussionLink() const {
	return _discussionLink;
}

bool ChannelData::discussionLinkKnown() const {
	return _discussionLinkKnown;
}

void ChannelData::setMonoforumLink(ChannelData *link) {
	if (_monoforumLink) {
		if (isBroadcast()) {
			_monoforumLink->setMonoforumLink(link ? this : nullptr);
		} else if (isMonoforum()) {
			if (!link && !monoforumDisabled()) {
				setFlags(flags() | Flag::MonoforumDisabled);
			} else if (link && monoforumDisabled()) {
				setFlags(flags() & ~Flag::MonoforumDisabled);
			}
		}
		return;
	} else if (!link) {
		return;
	}
	_monoforumLink = link;
	link->setMonoforumLink(this);
	session().changes().peerUpdated(this, UpdateFlag::MonoforumLink);
	if (isMegagroup() && link->canAccessMonoforum()) {
		setFlags(flags() | Flag::MonoforumAdmin);
	}
}

ChannelData *ChannelData::monoforumLink() const {
	return _monoforumLink;
}

bool ChannelData::monoforumDisabled() const {
	return flags() & Flag::MonoforumDisabled;
}

void ChannelData::setLinkedCommunityId(ChannelId id) {
	if (_linkedCommunityId == id) {
		return;
	}
	_linkedCommunityId = id;
	if (const auto history = owner().historyLoaded(this)) {
		history->updateCommunityRegistration();
		history->updateChatListSortPosition();
		history->updateChatListExistence();
	}
}

not_null<Data::CommunityInfo*> ChannelData::ensuredCommunityInfo() {
	if (!_communityInfo) {
		_communityInfo = std::make_unique<Data::CommunityInfo>(this);
	}
	return _communityInfo.get();
}

ChannelId ChannelData::linkedCommunityId() const {
	return _linkedCommunityId;
}

bool ChannelData::canManageLinkedPeers() const {
	return isCommunity()
		&& (amCreator()
			|| (adminRights() & AdminRight::ManageLinkedPeers));
}

bool ChannelData::communityAnyoneCanAddPeers() const {
	return isCommunity()
		&& !(defaultRestrictions() & Restriction::ManageLinkedPeers);
}

void ChannelData::setMembersCount(int newMembersCount) {
	if (_membersCount != newMembersCount) {
		if (isMegagroup()
			&& canViewMembers()
			&& !mgInfo->lastParticipants.empty()) {
			mgInfo->lastParticipantsStatus
				|= MegagroupInfo::LastParticipantsCountOutdated;
			mgInfo->lastParticipantsCount = membersCount();
		}
		_membersCount = newMembersCount;
		session().changes().peerUpdated(this, UpdateFlag::Members);
	}
}

void ChannelData::setAdminsCount(int newAdminsCount) {
	if (_adminsCount != newAdminsCount) {
		_adminsCount = newAdminsCount;
		session().changes().peerUpdated(this, UpdateFlag::Admins);
	}
}

void ChannelData::setRestrictedCount(int newRestrictedCount) {
	if (_restrictedCount != newRestrictedCount) {
		_restrictedCount = newRestrictedCount;
		session().changes().peerUpdated(this, UpdateFlag::BannedUsers);
	}
}

void ChannelData::setKickedCount(int newKickedCount) {
	if (_kickedCount != newKickedCount) {
		_kickedCount = newKickedCount;
		session().changes().peerUpdated(this, UpdateFlag::BannedUsers);
	}
}

void ChannelData::setPendingRequestsCount(
		int count,
		const QVector<MTPlong> &recentRequesters) {
	setPendingRequestsCount(count, ranges::views::all(
		recentRequesters
	) | ranges::views::transform([&](const MTPlong &value) {
		return UserId(value);
	}) | ranges::to_vector);
}

void ChannelData::setPendingRequestsCount(
		int count,
		std::vector<UserId> recentRequesters) {
	if (_pendingRequestsCount != count
		|| _recentRequesters != recentRequesters) {
		_pendingRequestsCount = count;
		_recentRequesters = std::move(recentRequesters);
		session().changes().peerUpdated(this, UpdateFlag::PendingRequests);
	}
}

bool ChannelData::useSubsectionTabs() const {
	return amMonoforumAdmin()
		|| (isForum() && (flags() & ChannelDataFlag::ForumTabs));
}

ChatRestrictionsInfo ChannelData::KickedRestrictedRights(
		not_null<PeerData*> participant) {
	using Flag = ChatRestriction;
	const auto flags = Flag::ViewMessages
		| Flag::SendStickers
		| Flag::SendGifs
		| Flag::SendGames
		| Flag::SendInline
		| Flag::SendPhotos
		| Flag::SendVideos
		| Flag::SendVideoMessages
		| Flag::SendMusic
		| Flag::SendVoiceMessages
		| Flag::SendFiles
		| Flag::SendOther
		| Flag::EmbedLinks;
	return ChatRestrictionsInfo(
		(participant->isUser() ? flags : Flag::ViewMessages),
		std::numeric_limits<int32>::max());
}

void ChannelData::applyEditAdmin(
		not_null<UserData*> user,
		ChatAdminRightsInfo oldRights,
		ChatAdminRightsInfo newRights,
		const QString &rank) {
	if (mgInfo) {
		// If rights are empty - still add participant? TODO check
		if (!base::contains(mgInfo->lastParticipants, user)) {
			mgInfo->lastParticipants.push_front(user);
			setMembersCount(membersCount() + 1);
			if (user->isBot() && !mgInfo->bots.contains(user)) {
				mgInfo->bots.insert(user);
				if (mgInfo->botStatus == Data::BotStatus::NoBots) {
					mgInfo->botStatus = Data::BotStatus::HasBots;
				}
			}
		}
		// If rights are empty - still remove restrictions? TODO check
		if (mgInfo->lastRestricted.contains(user)) {
			mgInfo->lastRestricted.remove(user);
			if (restrictedCount() > 0) {
				setRestrictedCount(restrictedCount() - 1);
			}
		}

		auto userId = peerToUser(user->id);
		auto it = mgInfo->lastAdmins.find(user);
		if (newRights.flags) {
			auto lastAdmin = MegagroupInfo::Admin { newRights };
			lastAdmin.canEdit = true;
			if (it == mgInfo->lastAdmins.cend()) {
				mgInfo->lastAdmins.emplace(user, lastAdmin);
				setAdminsCount(adminsCount() + 1);
			} else {
				it->second = lastAdmin;
			}
			Data::ChannelAdminChanges(this).add(userId, rank);
		} else {
			if (it != mgInfo->lastAdmins.cend()) {
				mgInfo->lastAdmins.erase(it);
				if (adminsCount() > 0) {
					setAdminsCount(adminsCount() - 1);
				}
			}
			Data::ChannelAdminChanges(this).remove(userId);
		}
	}
	if (oldRights.flags && !newRights.flags) {
		// We removed an admin.
		if (adminsCount() > 1) {
			setAdminsCount(adminsCount() - 1);
		}
		if (!isMegagroup() && user->isBot() && membersCount() > 1) {
			// Removing bot admin removes it from channel.
			setMembersCount(membersCount() - 1);
		}
	} else if (!oldRights.flags && newRights.flags) {
		// We added an admin.
		setAdminsCount(adminsCount() + 1);
		updateFullForced();
	}
	session().changes().peerUpdated(this, UpdateFlag::Admins);
}

void ChannelData::applyEditMemberRank(
		not_null<UserData*> user,
		const QString &rank) {
	if (!mgInfo) {
		return;
	}
	const auto userId = peerToUser(user->id);
	Data::ChannelMemberRankChanges changes(this);
	changes.feed(userId, rank);
}

void ChannelData::applyEditBanned(
		not_null<PeerData*> participant,
		ChatRestrictionsInfo oldRights,
		ChatRestrictionsInfo newRights) {
	auto flags = UpdateFlag::BannedUsers | UpdateFlag::None;
	auto isKicked = newRights.flags & ChatRestriction::ViewMessages;
	auto isRestricted = !isKicked && newRights.flags;
	const auto user = participant->asUser();
	if (mgInfo && user) {
		// If rights are empty - still remove admin? TODO check
		if (mgInfo->lastAdmins.contains(user)) {
			mgInfo->lastAdmins.remove(user);
			if (adminsCount() > 1) {
				setAdminsCount(adminsCount() - 1);
			} else {
				flags |= UpdateFlag::Admins;
			}
		}
		auto it = mgInfo->lastRestricted.find(user);
		if (isRestricted) {
			if (it == mgInfo->lastRestricted.cend()) {
				mgInfo->lastRestricted.emplace(
					user,
					MegagroupInfo::Restricted { newRights });
				setRestrictedCount(restrictedCount() + 1);
			} else {
				it->second.rights = newRights;
			}
		} else {
			if (it != mgInfo->lastRestricted.cend()) {
				mgInfo->lastRestricted.erase(it);
				if (restrictedCount() > 0) {
					setRestrictedCount(restrictedCount() - 1);
				}
			}
			if (isKicked) {
				auto i = ranges::find(
					mgInfo->lastParticipants,
					not_null{ user });
				if (i != mgInfo->lastParticipants.end()) {
					mgInfo->lastParticipants.erase(i);
					if (membersCount() > 1) {
						setMembersCount(membersCount() - 1);
					} else {
						mgInfo->lastParticipantsStatus |= MegagroupInfo::LastParticipantsCountOutdated;
						mgInfo->lastParticipantsCount = 0;
					}
				} else {
					mgInfo->lastParticipantsStatus |= MegagroupInfo::LastParticipantsCountOutdated;
				}
				flags |= UpdateFlag::Members;
				owner().removeMegagroupParticipant(this, user);
				setKickedCount(kickedCount() + 1);
				if (mgInfo->bots.contains(user)) {
					mgInfo->bots.remove(user);
					if (mgInfo->bots.empty() && mgInfo->botStatus == Data::BotStatus::HasBots) {
						mgInfo->botStatus = Data::BotStatus::NoBots;
					}
				}
			}
		}
		Data::ChannelAdminChanges(this).remove(peerToUser(user->id));
	} else if (!mgInfo) {
		if (isKicked) {
			setKickedCount(kickedCount() + 1);
		}
	}
	session().changes().peerUpdated(this, flags);
}

void ChannelData::setViewAsMessagesFlag(bool enabled) {
	if (viewForumAsMessages() == enabled) {
		return;
	}
	setFlags((flags() & ~Flag::ViewAsMessages)
		| (enabled ? Flag::ViewAsMessages : Flag()));
}

void ChannelData::markForbidden() {
	owner().processChat(MTP_channelForbidden(
		MTP_flags(isMegagroup()
			? MTPDchannelForbidden::Flag::f_megagroup
			: MTPDchannelForbidden::Flag::f_broadcast),
		MTP_long(peerToChannel(id).bare),
		MTP_long(_accessHash),
		MTP_string(name()),
		MTPint()));
}

bool ChannelData::isGroupAdmin(not_null<UserData*> user) const {
	if (auto info = mgInfo.get()) {
		return info->admins.contains(peerToUser(user->id));
	}
	return false;
}

bool ChannelData::lastParticipantsRequestNeeded() const {
	if (!mgInfo || !canViewMembers()) {
		return false;
	} else if (mgInfo->lastParticipantsCount == membersCount()) {
		mgInfo->lastParticipantsStatus
			&= ~MegagroupInfo::LastParticipantsCountOutdated;
	}
	return mgInfo->lastParticipants.empty()
		|| !(mgInfo->lastParticipantsStatus
			& MegagroupInfo::LastParticipantsOnceReceived)
		|| (mgInfo->lastParticipantsStatus
			& MegagroupInfo::LastParticipantsCountOutdated);
}

auto ChannelData::unavailableReasons() const
-> const std::vector<Data::UnavailableReason> & {
	return _unavailableReasons;
}

void ChannelData::setUnavailableReasonsList(
		std::vector<Data::UnavailableReason> &&reasons) {
	_unavailableReasons = std::move(reasons);
}

void ChannelData::setAvailableMinId(MsgId availableMinId) {
	if (_availableMinId != availableMinId) {
		_availableMinId = availableMinId;
	}
}

bool ChannelData::canBanMembers() const {
	return amCreator() || (adminRights() & AdminRight::BanUsers);
}

bool ChannelData::canPostMessages() const {
	return amCreator() || (adminRights() & AdminRight::PostMessages);
}

bool ChannelData::canEditMessages() const {
	return amCreator() || (adminRights() & AdminRight::EditMessages);
}

bool ChannelData::canDeleteMessages() const {
	return amCreator() || (adminRights() & AdminRight::DeleteMessages);
}

bool ChannelData::canPostStories() const {
	return amCreator() || (adminRights() & AdminRight::PostStories);
}

bool ChannelData::canEditStories() const {
	if (isMonoforum()) {
		return false;
	}
	return amCreator() || (adminRights() & AdminRight::EditStories);
}

bool ChannelData::canDeleteStories() const {
	return amCreator() || (adminRights() & AdminRight::DeleteStories);
}

bool ChannelData::canAccessMonoforum() const {
	return amCreator() || (adminRights() & AdminRight::ManageDirect);
}

bool ChannelData::canPostPaidMedia() const {
	return canPostMessages() && (flags() & Flag::PaidMediaAllowed);
}

bool ChannelData::anyoneCanAddMembers() const {
	return !(defaultRestrictions() & Restriction::AddParticipants);
}

bool ChannelData::hiddenPreHistory() const {
	return (flags() & Flag::PreHistoryHidden);
}

bool ChannelData::canAddMembers() const {
	return isMonoforum()
		? false
		: isMegagroup()
		? !amRestricted(ChatRestriction::AddParticipants)
		: ((adminRights() & AdminRight::InviteByLinkOrAdd) || amCreator());
}

bool ChannelData::canAddAdmins() const {
	return amCreator() || (adminRights() & AdminRight::AddAdmins);
}

bool ChannelData::allowsForwarding() const {
	return !(flags() & Flag::NoForwards);
}

bool ChannelData::canViewMembers() const {
	return (flags() & Flag::CanViewParticipants)
		&& (!(flags() & Flag::ParticipantsHidden)
			|| amCreator()
			|| hasAdminRights());
}

bool ChannelData::canViewAdmins() const {
	return (isMegagroup() || hasAdminRights() || amCreator());
}

bool ChannelData::canViewBanned() const {
	return (hasAdminRights() || amCreator());
}

bool ChannelData::canEditInformation() const {
	return isMegagroup()
		? !amRestricted(Restriction::ChangeInfo)
		: ((adminRights() & AdminRight::ChangeInfo) || amCreator());
}

bool ChannelData::canEditPermissions() const {
	return isMegagroup()
		&& !isGigagroup()
		&& ((adminRights() & AdminRight::BanUsers) || amCreator());
}

bool ChannelData::canEditSignatures() const {
	return isBroadcast() && canEditInformation();
}

bool ChannelData::canEditAutoTranslate() const {
	return isBroadcast() && canEditInformation();
}

bool ChannelData::canEditPreHistoryHidden() const {
	return isMegagroup()
		&& ((adminRights() & AdminRight::BanUsers) || amCreator())
		&& (!isPublic() || canEditUsername());
}

bool ChannelData::canEditUsername() const {
	return amCreator()
		&& (flags() & Flag::CanSetUsername);
}

bool ChannelData::canEditStickers() const {
	return (flags() & Flag::CanSetStickers);
}

bool ChannelData::canEditEmoji() const {
	return amCreator() || (adminRights() & ChatAdminRight::ChangeInfo);
}

bool ChannelData::canDelete() const {
	return amCreator();
}

bool ChannelData::canEditLastAdmin(not_null<UserData*> user) const {
	// Duplicated in ParticipantsAdditionalData::canEditAdmin :(
	if (mgInfo) {
		auto i = mgInfo->lastAdmins.find(user);
		if (i != mgInfo->lastAdmins.cend()) {
			return i->second.canEdit;
		}
		return (user != mgInfo->creator);
	}
	return false;
}

bool ChannelData::canEditAdmin(not_null<UserData*> user) const {
	// Duplicated in ParticipantsAdditionalData::canEditAdmin :(
	if (user->isSelf()) {
		return false;
	} else if (amCreator()) {
		return true;
	} else if (!canEditLastAdmin(user)) {
		return false;
	}
	return adminRights() & AdminRight::AddAdmins;
}

bool ChannelData::canRestrictParticipant(
		not_null<PeerData*> participant) const {
	// Duplicated in ParticipantsAdditionalData::canRestrictParticipant :(
	if (participant->isSelf()) {
		return false;
	} else if (amCreator()) {
		return true;
	} else if (const auto user = participant->asUser()) {
		if (!canEditLastAdmin(user)) {
			return false;
		}
	}
	return adminRights() & AdminRight::BanUsers;
}

void ChannelData::setBotVerifyDetails(Ui::BotVerifyDetails details) {
	if (!details) {
		if (_botVerifyDetails) {
			_botVerifyDetails = nullptr;
			session().changes().peerUpdated(this, UpdateFlag::VerifyInfo);
		}
	} else if (!_botVerifyDetails) {
		_botVerifyDetails = std::make_unique<Ui::BotVerifyDetails>(details);
		session().changes().peerUpdated(this, UpdateFlag::VerifyInfo);
	} else if (*_botVerifyDetails != details) {
		*_botVerifyDetails = details;
		session().changes().peerUpdated(this, UpdateFlag::VerifyInfo);
	}
}

void ChannelData::setBotVerifyDetailsIcon(DocumentId iconId) {
	if (!iconId) {
		setBotVerifyDetails({});
	} else {
		auto info = _botVerifyDetails
			? *_botVerifyDetails
			: Ui::BotVerifyDetails();
		info.iconId = iconId;
		setBotVerifyDetails(info);
	}
}

void ChannelData::setAdminRights(ChatAdminRights rights) {
	if (rights == adminRights()) {
		return;
	}
	_adminRights.set(rights);
	if (!canHaveInviteLink()) {
		setPendingRequestsCount(0, std::vector<UserId>{});
	}
	if (isMegagroup()) {
		const auto self = session().user();
		if (hasAdminRights()) {
			if (!amCreator()) {
				auto me = MegagroupInfo::Admin{
					ChatAdminRightsInfo{ rights } };
				me.canEdit = false;
				mgInfo->lastAdmins.emplace(self, me);
			}
			mgInfo->lastRestricted.remove(self);
		} else {
			mgInfo->lastAdmins.remove(self);
		}
	}
	session().changes().peerUpdated(
		this,
		UpdateFlag::Rights | UpdateFlag::Admins | UpdateFlag::BannedUsers);
	if (isBroadcast() && _monoforumLink) {
		if (canAccessMonoforum()) {
			_monoforumLink->addFlags(Flag::MonoforumAdmin);
		} else if (_monoforumLink->amMonoforumAdmin()) {
			// A reply may revoke these rights while still using the sublists.
			Core::App().postponeCall(crl::guard(&session(), [=] {
				if (_monoforumLink && !canAccessMonoforum()) {
					_monoforumLink->removeFlags(Flag::MonoforumAdmin);
				}
			}));
		}
	}
}

void ChannelData::setRestrictions(ChatRestrictionsInfo rights) {
	if (rights.flags == restrictions() && rights.until == _restrictedUntil) {
		return;
	}
	_restrictedUntil = rights.until;
	_restrictions.set(rights.flags);
	if (isMegagroup()) {
		const auto self = session().user();
		if (hasRestrictions()) {
			if (!amCreator()) {
				auto me = MegagroupInfo::Restricted { rights };
				mgInfo->lastRestricted.emplace(self, me);
			}
			mgInfo->lastAdmins.remove(self);
			Data::ChannelAdminChanges(this).remove(session().userId());
		} else {
			mgInfo->lastRestricted.remove(self);
		}
	}
	session().changes().peerUpdated(
		this,
		UpdateFlag::Rights | UpdateFlag::Admins | UpdateFlag::BannedUsers);
}

void ChannelData::setDefaultRestrictions(ChatRestrictions rights) {
	if (rights == defaultRestrictions()) {
		return;
	}
	_defaultRestrictions.set(rights);
	session().changes().peerUpdated(this, UpdateFlag::Rights);
}

ChatData *ChannelData::getMigrateFromChat() const {
	if (const auto info = mgInfo.get()) {
		return info->getMigrateFromChat();
	}
	return nullptr;
}

void ChannelData::setMigrateFromChat(ChatData *chat) {
	Expects(mgInfo != nullptr);

	const auto info = mgInfo.get();
	if (chat != info->getMigrateFromChat()) {
		info->setMigrateFromChat(chat);
		if (amIn()) {
			session().changes().peerUpdated(this, UpdateFlag::Migration);
		}
	}
}

int ChannelData::slowmodeSeconds() const {
	if (const auto info = mgInfo.get()) {
		return info->slowmodeSeconds;
	}
	return 0;
}

void ChannelData::setSlowmodeSeconds(int seconds) {
	if (!mgInfo || slowmodeSeconds() == seconds) {
		return;
	}
	mgInfo->slowmodeSeconds = seconds;
	session().changes().peerUpdated(this, UpdateFlag::Slowmode);
}

TimeId ChannelData::slowmodeLastMessage() const {
	return (hasAdminRights()
		|| amCreator()
		|| unrestrictedByBoosts()
		|| !mgInfo)
		? 0
		: mgInfo->slowmodeLastMessage;
}

void ChannelData::growSlowmodeLastMessage(TimeId when) {
	const auto info = mgInfo.get();
	const auto now = base::unixtime::now();
	accumulate_min(when, now);
	if (!info) {
		return;
	} else if (info->slowmodeLastMessage > now) {
		info->slowmodeLastMessage = when;
	} else if (info->slowmodeLastMessage >= when) {
		return;
	} else {
		info->slowmodeLastMessage = when;
	}
	session().changes().peerUpdated(this, UpdateFlag::Slowmode);
}

int ChannelData::starsPerMessage() const {
	return _starsPerMessage;
}

int ChannelData::commonStarsPerMessage() const {
	return owner().commonStarsPerMessage(this);
}

void ChannelData::setStarsPerMessage(int stars) {
	if (_starsPerMessage != stars) {
		_starsPerMessage = stars;
		session().changes().peerUpdated(this, UpdateFlag::StarsPerMessage);
	}
	checkTrustedPayForMessage();
}

int ChannelData::peerGiftsCount() const {
	return _peerGiftsCount;
}

void ChannelData::setPeerGiftsCount(int count) {
	if (_peerGiftsCount != count) {
		_peerGiftsCount = count;
		session().changes().peerUpdated(this, UpdateFlag::PeerGifts);
	}
}

int ChannelData::boostsApplied() const {
	if (const auto info = mgInfo.get()) {
		return info->boostsApplied;
	}
	return 0;
}

int ChannelData::boostsUnrestrict() const {
	if (const auto info = mgInfo.get()) {
		return info->boostsUnrestrict;
	}
	return 0;
}

bool ChannelData::unrestrictedByBoosts() const {
	if (const auto info = mgInfo.get()) {
		return (info->boostsUnrestrict > 0)
			&& (info->boostsApplied >= info->boostsUnrestrict);
	}
	return 0;
}

rpl::producer<bool> ChannelData::unrestrictedByBoostsValue() const {
	return mgInfo
		? mgInfo->unrestrictedByBoostsChanges.events_starting_with(
			unrestrictedByBoosts())
		: (rpl::single(false) | rpl::type_erased);
}

void ChannelData::setBoostsUnrestrict(int applied, int unrestrict) {
	if (const auto info = mgInfo.get()) {
		if (info->boostsApplied == applied
			&& info->boostsUnrestrict == unrestrict) {
			return;
		}
		const auto wasUnrestricted = unrestrictedByBoosts();
		info->boostsApplied = applied;
		info->boostsUnrestrict = unrestrict;
		const auto nowUnrestricted = unrestrictedByBoosts();
		if (wasUnrestricted != nowUnrestricted) {
			info->unrestrictedByBoostsChanges.fire_copy(nowUnrestricted);
			session().changes().peerUpdated(
				this,
				UpdateFlag::Rights | UpdateFlag::Slowmode);
		}
	}
}

void ChannelData::setInvitePeek(const QString &hash, TimeId expires) {
	if (!_invitePeek) {
		_invitePeek = std::make_unique<InvitePeek>();
	}
	_invitePeek->hash = hash;
	_invitePeek->expires = expires;
}

void ChannelData::clearInvitePeek() {
	_invitePeek = nullptr;
}

TimeId ChannelData::invitePeekExpires() const {
	return _invitePeek ? _invitePeek->expires : 0;
}

QString ChannelData::invitePeekHash() const {
	return _invitePeek ? _invitePeek->hash : QString();
}

void ChannelData::privateErrorReceived() {
	if (invitePeekExpires()) {
		const auto hash = invitePeekHash();
		for (const auto &window : session().windows()) {
			clearInvitePeek();
			Api::CheckChatInvite(window, hash, this);
			return;
		}
		_invitePeek->expires = base::unixtime::now();
	} else {
		markForbidden();
	}
}

void ChannelData::migrateCall(std::unique_ptr<Data::GroupCall> call) {
	Expects(_call == nullptr);
	Expects(call != nullptr);

	_call = std::move(call);
	_call->setPeer(this);
	session().changes().peerUpdated(this, UpdateFlag::GroupCall);
	addFlags(Flag::CallActive);
}

void ChannelData::setGroupCall(
		const MTPInputGroupCall &call,
		TimeId scheduleDate,
		bool rtmp) {
	call.match([&](const MTPDinputGroupCall &data) {
		if (_call && _call->id() == data.vid().v) {
			return;
		} else if (!_call && !data.vid().v) {
			return;
		} else if (!data.vid().v) {
			clearGroupCall();
			return;
		}
		const auto hasCall = (_call != nullptr);
		if (hasCall) {
			owner().unregisterGroupCall(_call.get());
		}
		_call = std::make_unique<Data::GroupCall>(
			this,
			data.vid().v,
			data.vaccess_hash().v,
			scheduleDate,
			rtmp,
			Data::GroupCallOrigin::Group);
		owner().registerGroupCall(_call.get());
		session().changes().peerUpdated(this, UpdateFlag::GroupCall);
		addFlags(Flag::CallActive);
	}, [&](const auto &) {
		clearGroupCall();
	});
}

void ChannelData::clearGroupCall() {
	if (!_call) {
		return;
	}
	owner().unregisterGroupCall(_call.get());
	_call = nullptr;
	session().changes().peerUpdated(this, UpdateFlag::GroupCall);
	removeFlags(Flag::CallActive | Flag::CallNotEmpty);
}

void ChannelData::setGroupCallDefaultJoinAs(PeerId peerId) {
	_callDefaultJoinAs = peerId;
}

PeerId ChannelData::groupCallDefaultJoinAs() const {
	return _callDefaultJoinAs;
}

void ChannelData::setAllowedReactions(Data::AllowedReactions value) {
	if (_allowedReactions != value) {
		if (value.paidEnabled) {
			session().api().globalPrivacy().loadPaidReactionShownPeer();
		}
		const auto enabled = [](const Data::AllowedReactions &allowed) {
			return (allowed.type != Data::AllowedReactionsType::Some)
				|| !allowed.some.empty()
				|| allowed.paidEnabled;
		};
		const auto was = enabled(_allowedReactions);
		_allowedReactions = std::move(value);
		const auto now = enabled(_allowedReactions);
		if (was != now) {
			owner().reactions().updateAllInHistory(this, now);
		}
		session().changes().peerUpdated(this, UpdateFlag::Reactions);
	}
}

const Data::AllowedReactions &ChannelData::allowedReactions() const {
	return _allowedReactions;
}

bool ChannelData::hasActiveStories() const {
	return flags() & Flag::HasActiveStories;
}

bool ChannelData::hasUnreadStories() const {
	return flags() & Flag::HasUnreadStories;
}

bool ChannelData::hasActiveVideoStream() const {
	return flags() & Flag::HasActiveVideoStream;
}

void ChannelData::setStoriesState(StoriesState state) {
	Expects(state != StoriesState::Unknown);

	const auto was = flags();
	switch (state) {
	case StoriesState::None:
		_flags.remove(Flag::HasActiveStories
			| Flag::HasUnreadStories
			| Flag::HasActiveVideoStream);
		break;
	case StoriesState::HasRead:
		_flags.set(Flag::HasActiveStories
			| (was
				& ~(Flag::HasUnreadStories | Flag::HasActiveVideoStream)));
		break;
	case StoriesState::HasUnread:
		_flags.set((was & ~Flag::HasActiveVideoStream)
			| Flag::HasActiveStories
			| Flag::HasUnreadStories);
		break;
	case StoriesState::HasVideoStream:
		_flags.set((was & ~Flag::HasUnreadStories)
			| Flag::HasActiveStories
			| Flag::HasActiveVideoStream);
		break;
	}
	if (flags() != was) {
		if (const auto history = owner().historyLoaded(this)) {
			history->updateChatListEntryPostponed();
		}
		session().changes().peerUpdated(this, UpdateFlag::StoriesState);
	}
}

int ChannelData::levelHint() const {
	return _levelHint;
}

void ChannelData::updateLevelHint(int levelHint) {
	_levelHint = levelHint;
}

TimeId ChannelData::subscriptionUntilDate() const {
	return _subscriptionUntilDate;
}

UserData *ChannelData::guardBot() const {
	return _guardBotId
		? owner().userLoaded(_guardBotId)
		: nullptr;
}

void ChannelData::setGuardBotId(UserId userId) {
	_guardBotId = userId;
}

void ChannelData::updateSubscriptionUntilDate(TimeId subscriptionUntilDate) {
	_subscriptionUntilDate = subscriptionUntilDate;
}

MTPInputChannel ChannelData::inputChannel() const {
	const auto item = isLoaded() ? nullptr : owner().messageWithPeer(id);
	if (item) {
		return MTP_inputChannelFromMessage(
			item->history()->peer->input(),
			MTP_int(item->id.bare),
			MTP_long(peerToChannel(id).bare));
	}
	return MTP_inputChannel(
		MTP_long(peerToChannel(id).bare),
		MTP_long(_accessHash));
}

namespace Data {

void ApplyMigration(
		not_null<ChatData*> chat,
		not_null<ChannelData*> channel) {
	Expects(channel->isMegagroup());

	chat->setMigrateToChannel(channel);
	channel->setMigrateFromChat(chat);
}

void ApplyChannelUpdate(
		not_null<ChannelData*> channel,
		const MTPDupdateChatDefaultBannedRights &update) {
	channel->setDefaultRestrictions(ChatRestrictionsInfo(
		update.vdefault_banned_rights()).flags);
}

void ApplyChannelUpdate(
		not_null<ChannelData*> channel,
		const MTPDchannelFull &update) {
	const auto session = &channel->session();

	if (channel->isMegagroup()) {
		const auto suggestions = update.vpending_suggestions().value_or_empty();
		channel->owner().setSuggestToGigagroup(
			channel,
			ranges::contains(
				suggestions,
				"convert_to_gigagroup"_q,
				&MTPstring::v));
	}

	channel->setAvailableMinId(update.vavailable_min_id().value_or_empty());
	Tgw::ClearHistoryStorage(session, channel->id, channel->availableMinId());
	auto canViewAdmins = channel->canViewAdmins();
	auto canViewMembers = channel->canViewMembers();
	auto canEditStickers = channel->canEditStickers();

	if (const auto call = update.vcall()) {
		channel->setGroupCall(*call);
	} else {
		channel->clearGroupCall();
	}
	if (const auto as = update.vgroupcall_default_join_as()) {
		channel->setGroupCallDefaultJoinAs(peerFromMTP(*as));
	} else {
		channel->setGroupCallDefaultJoinAs(0);
	}

	channel->setMessagesTTL(update.vttl_period().value_or_empty());
	channel->setStarsPerMessage(
		update.vsend_paid_messages_stars().value_or_empty());
	channel->setGuardBotId(UserId(update.vguard_bot_id().value_or_empty()));
	using Flag = ChannelDataFlag;
	const auto mask = Flag::CanSetUsername
		| Flag::CanViewParticipants
		| Flag::CanSetStickers
		| Flag::PreHistoryHidden
		| Flag::AntiSpam
		| Flag::Location
		| Flag::ParticipantsHidden
		| Flag::CanGetStatistics
		| Flag::ViewAsMessages
		| Flag::CanViewRevenue
		| Flag::PaidMediaAllowed
		| Flag::CanViewCreditsRevenue
		| Flag::StargiftsAvailable
		| Flag::PaidMessagesAvailable
		| (channel->starsPerMessage() ? Flag::HasStarsPerMessage : Flag())
		| Flag::StarsPerMessageKnown
		| Flag::HasWelcomeMessages;
	channel->setFlags((channel->flags() & ~mask)
		| (update.is_can_set_username() ? Flag::CanSetUsername : Flag())
		| (update.is_can_view_participants()
			? Flag::CanViewParticipants
			: Flag())
		| (update.is_can_set_stickers() ? Flag::CanSetStickers : Flag())
		| (update.is_hidden_prehistory() ? Flag::PreHistoryHidden : Flag())
		| (update.is_antispam() ? Flag::AntiSpam : Flag())
		| (update.vlocation() ? Flag::Location : Flag())
		| (update.is_participants_hidden()
			? Flag::ParticipantsHidden
			: Flag())
		| (update.is_can_view_stats() ? Flag::CanGetStatistics : Flag())
		| (update.is_view_forum_as_messages()
			? Flag::ViewAsMessages
			: Flag())
		| (update.is_paid_media_allowed() ? Flag::PaidMediaAllowed : Flag())
		| (update.is_can_view_revenue() ? Flag::CanViewRevenue : Flag())
		| (update.is_can_view_stars_revenue()
			? Flag::CanViewCreditsRevenue
			: Flag())
		| (update.is_stargifts_available()
			? Flag::StargiftsAvailable
			: Flag())
		| (update.is_paid_messages_available()
			? Flag::PaidMessagesAvailable
			: Flag())
		| (channel->starsPerMessage() ? Flag::HasStarsPerMessage : Flag())
		| Flag::StarsPerMessageKnown
		| (update.is_has_welcome_messages()
			? Flag::HasWelcomeMessages
			: Flag()));
	channel->setUserpicPhoto(update.vchat_photo());
	if (const auto migratedFrom = update.vmigrated_from_chat_id()) {
		channel->addFlags(Flag::Megagroup);
		const auto chat = channel->owner().chat(migratedFrom->v);
		Data::ApplyMigration(chat, channel);
	}
	channel->setAbout(qs(update.vabout()));
	channel->setMembersCount(update.vparticipants_count().value_or_empty());
	channel->setAdminsCount(update.vadmins_count().value_or_empty());
	channel->setRestrictedCount(update.vbanned_count().value_or_empty());
	channel->setKickedCount(update.vkicked_count().value_or_empty());
	channel->setSlowmodeSeconds(update.vslowmode_seconds().value_or_empty());
	channel->setPeerGiftsCount(update.vstargifts_count().value_or_empty());
	channel->setMainProfileTab(Data::ParseProfileTab(update.vmain_tab()));
	channel->session().api().shareThemes().apply(
		channel,
		update.vshare_theme());
	if (const auto next = update.vslowmode_next_send_date()) {
		channel->growSlowmodeLastMessage(
			next->v - channel->slowmodeSeconds());
	}
	if (const auto invite = update.vexported_invite()) {
		channel->session().api().inviteLinks().setMyPermanent(
			channel,
			*invite);
	} else {
		channel->session().api().inviteLinks().clearMyPermanent(channel);
	}
	if (const auto location = update.vlocation()) {
		channel->setLocation(*location);
	} else {
		channel->setLocation(MTP_channelLocationEmpty());
	}
	if (const auto chat = update.vlinked_chat_id()) {
		channel->setDiscussionLink(channel->owner().channelLoaded(chat->v));
	} else {
		channel->setDiscussionLink(nullptr);
	}
	if (const auto history = channel->owner().historyLoaded(channel)) {
		if (const auto available = update.vavailable_min_id()) {
			history->clearUpTill(available->v);
		}
		const auto folderId = update.vfolder_id().value_or_empty();
		const auto folder = folderId
			? channel->owner().folderLoaded(folderId)
			: nullptr;
		auto &histories = channel->owner().histories();
		if (folder && history->folder() != folder) {
			// If history folder is unknown or not synced, request both.
			histories.requestDialogEntry(history);
			histories.requestDialogEntry(folder);
		} else if (!history->folderKnown()
			|| channel->pts() != update.vpts().v) {
			histories.requestDialogEntry(history);
		} else {
			history->applyDialogFields(
				history->folder(),
				update.vunread_count().v,
				update.vread_inbox_max_id().v,
				update.vread_outbox_max_id().v);
		}
	}
	if (const auto pinned = update.vpinned_msg_id()) {
		SetTopPinnedMessageId(channel, pinned->v);
	}
	if (channel->isMegagroup()) {
		auto commands = ranges::views::all(
			update.vbot_info().v
		) | ranges::views::transform(
			Data::BotCommandsFromTL
		) | ranges::to_vector;

		if (channel->mgInfo->setBotCommands(std::move(commands))) {
			channel->owner().botCommandsChanged(channel);
		}
		const auto stickerSet = update.vstickerset();
		const auto sset = stickerSet ? &stickerSet->c_stickerSet() : nullptr;
		const auto newStickerSetId = (sset ? sset->vid().v : 0);
		const auto oldStickerSetId = channel->mgInfo->stickerSet.id;
		const auto stickersChanged = (canEditStickers != channel->canEditStickers())
			|| (oldStickerSetId != newStickerSetId);
		if (oldStickerSetId != newStickerSetId) {
			channel->mgInfo->stickerSet = StickerSetIdentifier{
				.id = sset ? sset->vid().v : 0,
				.accessHash = sset ? sset->vaccess_hash().v : 0,
			};
		}
		if (stickersChanged) {
			session->changes().peerUpdated(channel, UpdateFlag::StickersSet);
		}
		const auto emojiSet = update.vemojiset();
		const auto eset = emojiSet ? &emojiSet->c_stickerSet() : nullptr;
		const auto newEmojiSetId = (eset ? eset->vid().v : 0);
		const auto oldEmojiSetId = channel->mgInfo->emojiSet.id;
		const auto emojiChanged = (oldEmojiSetId != newEmojiSetId);
		if (oldEmojiSetId != newEmojiSetId) {
			channel->mgInfo->emojiSet = StickerSetIdentifier{
				.id = eset ? eset->vid().v : 0,
				.accessHash = eset ? eset->vaccess_hash().v : 0,
			};
		}
		if (emojiChanged) {
			session->changes().peerUpdated(channel, UpdateFlag::EmojiSet);
		}
		channel->setBoostsUnrestrict(
			update.vboosts_applied().value_or_empty(),
			update.vboosts_unrestrict().value_or_empty());
	}
	channel->setThemeToken(qs(update.vtheme_emoticon().value_or_empty()));
	channel->setTranslationDisabled(update.is_translations_disabled());

	const auto reactionsLimit = update.vreactions_limit().value_or_empty();
	if (const auto allowed = update.vavailable_reactions()) {
		auto parsed = Data::Parse(
			*allowed,
			reactionsLimit,
			update.is_paid_reactions_available());
		channel->setAllowedReactions(std::move(parsed));
	} else {
		channel->setAllowedReactions({
			.maxCount = reactionsLimit,
			.paidEnabled = update.is_paid_reactions_available(),
		});
	}
	channel->setBotVerifyDetails(
		ParseBotVerifyDetails(update.vbot_verification()));
	channel->owner().stories().apply(channel, update.vstories());
	channel->fullUpdated();
	channel->setPendingRequestsCount(
		update.vrequests_pending().value_or_empty(),
		update.vrecent_requesters().value_or_empty());

	if (canViewAdmins != channel->canViewAdmins()
		|| canViewMembers != channel->canViewMembers()) {
		session->changes().peerUpdated(channel, UpdateFlag::Rights);
	}

	channel->owner().notifySettings().apply(
		channel,
		update.vnotify_settings());

	if (update.vstats_dc()) {
		channel->owner().applyStatsDcId(channel, update.vstats_dc()->v);
	}

	if (const auto sendAs = update.vdefault_send_as()) {
		session->sendAsPeers().setChosen(channel, peerFromMTP(*sendAs));
	} else {
		session->sendAsPeers().setChosen(channel, PeerId());
	}

	if (const auto paper = update.vwallpaper()) {
		channel->setWallPaper(
			Data::WallPaper::Create(&channel->session(), *paper));
	} else {
		channel->setWallPaper({});
	}

	if ((channel->flags() & Flag::CanViewRevenue)
		|| (channel->flags() & Flag::CanViewCreditsRevenue)) {
		static constexpr auto kTimeout = crl::time(60000);
		const auto id = channel->id;
		const auto weak = base::make_weak(&channel->session());
		const auto creditsLoadLifetime = std::make_shared<rpl::lifetime>();
		const auto creditsLoad
			= creditsLoadLifetime->make_state<Api::CreditsStatus>(channel);
		creditsLoad->request({}, [=](Data::CreditsStatusSlice slice) {
			if (const auto strong = weak.get()) {
				strong->credits().apply(id, slice.balance);
			}
			creditsLoadLifetime->destroy();
		});
		base::timer_once(kTimeout) | rpl::on_next([=] {
			creditsLoadLifetime->destroy();
		}, *creditsLoadLifetime);
		const auto currencyLoadLifetime = std::make_shared<rpl::lifetime>();
		const auto currencyLoad
			= currencyLoadLifetime->make_state<Api::EarnStatistics>(channel);
		const auto apply = [=](const CreditsAmount &balance) {
			if (const auto strong = weak.get()) {
				strong->credits().applyCurrency(id, balance);
			}
			currencyLoadLifetime->destroy();
		};
		currencyLoad->request() | rpl::on_error_done(
			[=](const QString &error) {
				apply(CreditsAmount(0, CreditsType::Ton));
			},
			[=] { apply(currencyLoad->data().currentBalance); },
			*currencyLoadLifetime);
		base::timer_once(kTimeout) | rpl::on_next([=] {
			currencyLoadLifetime->destroy();
		}, *currencyLoadLifetime);
	}

	// For clearUpTill() call.
	channel->owner().sendHistoryChangeNotifications();
}

void ApplyCommunityUpdate(
		not_null<ChannelData*> channel,
		const MTPDcommunityFull &update) {
	channel->setUserpicPhoto(update.vchat_photo());
	channel->setAbout(qs(update.vabout()));
	channel->setAdminsCount(update.vadmins_count().value_or(1));
	channel->setPendingRequestsCount(
		update.vpeer_link_requests_pending().value_or_empty(),
		QVector<MTPlong>());
	if (const auto info = channel->communityInfo()) {
		info->applyLinkedPeers(update.vlinked_peers().v);
	}
	if (const auto settings = update.vnotify_settings()) {
		channel->owner().notifySettings().apply(channel, *settings);
	}
	channel->fullUpdated();
}

} // namespace Data
