/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/peers/edit_participants_box.h"

#include "api/api_chat_participants.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "boxes/peers/add_participants_box.h"
#include "boxes/peers/edit_members_visible.h"
#include "boxes/peers/edit_participant_box.h"
#include "boxes/peers/edit_tag_control.h"
#include "boxes/peers/prepare_short_info_box.h" // PrepareShortInfoBox
#include "boxes/add_contact_box.h"
#include "boxes/max_invite_box.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_user.h"
#include "history/history.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_antispam_validator.h"
#include "mtproto/mtproto_config.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_style.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_multiline_action.h"
#include "ui/widgets/popup_menu.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_menu_icons.h"

namespace {

// How many messages from chat history server should forward to user,
// that was added to this chat.
constexpr auto kForwardMessagesOnAdd = 100;

constexpr auto kParticipantsFirstPageCount = 16;
constexpr auto kParticipantsPerPage = 200;
constexpr auto kSortByOnlineDelay = crl::time(1000);

[[nodiscard]] bool SupportsMemberTags(not_null<PeerData*> peer) {
	const auto channel = peer->asChannel();
	return !channel || (!channel->isBroadcast() && !channel->isCommunity());
}

void RemoveAdmin(
		std::shared_ptr<Ui::Show> show,
		not_null<ChannelData*> channel,
		not_null<UserData*> user,
		ChatAdminRightsInfo oldRights,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	const auto newRights = MTP_chatAdminRights(MTP_flags(0));
	using Flag = MTPchannels_editAdmin::Flag;
	channel->session().api().request(MTPchannels_EditAdmin(
		MTP_flags(Flag::f_rank),
		channel->inputChannel(),
		user->inputUser(),
		newRights,
		MTP_string(QString())
	)).done([=](const MTPUpdates &result) {
		channel->session().api().applyUpdates(result);
		channel->applyEditAdmin(user, oldRights, ChatAdminRightsInfo(), QString());
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		if (show) {
			show->showToast(error.type());
		}
		if (onFail) {
			onFail();
		}
	}).send();
}

void AddChatParticipant(
		std::shared_ptr<Ui::Show> show,
		not_null<ChatData*> chat,
		not_null<UserData*> user,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	chat->session().api().request(MTPmessages_AddChatUser(
		chat->inputChat(),
		user->inputUser(),
		MTP_int(kForwardMessagesOnAdd)
	)).done([=](const MTPmessages_InvitedUsers &result) {
		const auto &data = result.data();
		chat->session().api().applyUpdates(data.vupdates());
		if (onDone) {
			onDone();
		}
		ChatInviteForbidden(
			show,
			chat,
			CollectForbiddenUsers(&chat->session(), result));
	}).fail([=](const MTP::Error &error) {
		ShowAddParticipantsError(show, error.type(), chat, user);
		if (onFail) {
			onFail();
		}
	}).send();
}

void SaveChatAdmin(
		std::shared_ptr<Ui::Show> show,
		not_null<ChatData*> chat,
		not_null<UserData*> user,
		bool isAdmin,
		Fn<void()> onDone,
		Fn<void()> onFail,
		bool retryOnNotParticipant = true) {
	chat->session().api().request(MTPmessages_EditChatAdmin(
		chat->inputChat(),
		user->inputUser(),
		MTP_bool(isAdmin)
	)).done([=] {
		chat->applyEditAdmin(user, isAdmin);
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		const auto &type = error.type();
		if (retryOnNotParticipant
			&& isAdmin
			&& (type == u"USER_NOT_PARTICIPANT"_q)) {
			AddChatParticipant(show, chat, user, [=] {
				SaveChatAdmin(
					show,
					chat,
					user,
					isAdmin,
					onDone,
					onFail,
					false);
			}, onFail);
		} else {
			if (show) {
				show->showToast(error.type());
			}
			if (onFail) {
				onFail();
			}
		}
	}).send();
}

void SaveChannelAdmin(
		std::shared_ptr<Ui::Show> show,
		not_null<ChannelData*> channel,
		not_null<UserData*> user,
		ChatAdminRightsInfo oldRights,
		ChatAdminRightsInfo newRights,
		const std::optional<QString> &rank,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	using Flag = MTPchannels_editAdmin::Flag;
	const auto flags = Flag(0)
		| (rank.has_value() ? Flag::f_rank : Flag(0));
	channel->session().api().request(MTPchannels_EditAdmin(
		MTP_flags(flags),
		channel->inputChannel(),
		user->inputUser(),
		AdminRightsToMTP(newRights),
		rank ? MTP_string(*rank) : MTPstring()
	)).done([=](const MTPUpdates &result) {
		channel->session().api().applyUpdates(result);
		const auto effectiveRank = rank.value_or([&] {
			if (const auto info = channel->mgInfo.get()) {
				const auto i = info->memberRanks.find(
					peerToUser(user->id));
				if (i != end(info->memberRanks)) {
					return i->second;
				}
			}
			return QString();
		}());
		channel->applyEditAdmin(user, oldRights, newRights, effectiveRank);
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		ShowAddParticipantsError(show, error.type(), channel, user);
		if (onFail) {
			onFail();
		}
	}).send();
}

[[nodiscard]] ChatAdminRightsInfo StripLocalAdminRights(
		ChatAdminRightsInfo rights) {
	rights.flags &= ~ChatAdminRight::ProcessJoinRequests;
	return rights;
}

void SaveGuardBot(
		std::shared_ptr<Ui::Show> show,
		not_null<ChannelData*> channel,
		not_null<UserData*> user,
		bool processJoinRequests,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	const auto info = user->botInfo.get();
	const auto userId = peerToUser(user->id);
	const auto guardBotId = channel->guardBotId();
	if (!info || !info->supportsGuard) {
		if (onDone) {
			onDone();
		}
		return;
	} else if (processJoinRequests
		&& channel->requestToJoin()
		&& guardBotId == userId) {
		if (onDone) {
			onDone();
		}
		return;
	} else if (!processJoinRequests && guardBotId != userId) {
		if (onDone) {
			onDone();
		}
		return;
	}

	using Flag = MTPchannels_ToggleJoinRequest::Flag;
	const auto keepRequests = processJoinRequests || channel->requestToJoin();
	channel->session().api().request(MTPchannels_ToggleJoinRequest(
		MTP_flags(Flag::f_guard_bot),
		channel->inputChannel(),
		MTP_bool(keepRequests),
		processJoinRequests ? user->inputUser() : MTP_inputUserEmpty()
	)).done([=](const MTPUpdates &result) {
		channel->session().api().applyUpdates(result);
		if (processJoinRequests) {
			channel->addFlags(ChannelDataFlag::RequestToJoin);
			channel->setGuardBotId(userId);
		} else {
			if (!keepRequests) {
				channel->removeFlags(ChannelDataFlag::RequestToJoin);
			}
			channel->setGuardBotId(UserId());
		}
		channel->session().changes().peerUpdated(
			channel,
			Data::PeerUpdate::Flag::FullInfo);
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		if (show) {
			show->showToast(error.type());
		}
		if (onFail) {
			onFail();
		}
	}).send();
}

void SaveChatParticipantKick(
		std::shared_ptr<Ui::Show> show,
		not_null<ChatData*> chat,
		not_null<UserData*> user,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	chat->session().api().request(MTPmessages_DeleteChatUser(
		MTP_flags(0),
		chat->inputChat(),
		user->inputUser()
	)).done([=](const MTPUpdates &result) {
		chat->session().api().applyUpdates(result);
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		if (show) {
			show->showToast(error.type());
		}
		if (onFail) {
			onFail();
		}
	}).send();
}

void RemoveRowsNotIn(
		not_null<PeerListDelegate*> delegate,
		Api::ChatParticipants::Members list) {
	for (auto i = delegate->peerListFullRowsCount(); i != 0;) {
		const auto row = delegate->peerListRowAt(--i);
		const auto id = row->peer()->id;
		if (ranges::find(list, id, &Api::ChatParticipant::id) == end(list)) {
			delegate->peerListRemoveRow(row);
		}
	}
}

} // namespace

void SaveMemberRank(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		not_null<UserData*> user,
		const QString &rank,
		Fn<void()> onDone,
		Fn<void()> onFail) {
	peer->session().api().request(MTPmessages_EditChatParticipantRank(
		peer->input(),
		user->input(),
		MTP_string(rank)
	)).done([=](const MTPUpdates &result) {
		peer->session().api().applyUpdates(result);
		if (const auto channel = peer->asChannel()) {
			channel->applyEditMemberRank(user, rank);
		} else if (const auto chat = peer->asChat()) {
			const auto userId = peerToUser(user->id);
			if (rank.isEmpty()) {
				chat->memberRanks.remove(userId);
			} else {
				chat->memberRanks[userId] = rank;
			}
			if (userId != chat->session().userId()) {
				if (const auto history = chat->owner().historyLoaded(chat)) {
					auto changes = base::flat_set<UserId>();
					changes.emplace(userId);
					history->applyGroupAdminChanges(changes);
				}
			}
			chat->session().changes().peerUpdated(
				chat,
				Data::PeerUpdate::Flag::Members);
		}
		peer->session().changes().chatMemberRankChanged(
			peer,
			user,
			rank);
		if (onDone) {
			onDone();
		}
	}).fail([=](const MTP::Error &error) {
		if (show) {
			show->showToast(error.type());
		}
		if (onFail) {
			onFail();
		}
	}).send();
}

Fn<void(
	ChatAdminRightsInfo oldRights,
	ChatAdminRightsInfo newRights,
	const std::optional<QString> &rank)> SaveAdminCallback(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		not_null<UserData*> user,
		Fn<void(
			ChatAdminRightsInfo newRights,
			const std::optional<QString> &rank)> onDone,
		Fn<void()> onFail) {
	const auto save = [=](
			ChatAdminRightsInfo oldRights,
			ChatAdminRightsInfo newRights,
			const std::optional<QString> &rank) {
		const auto processJoinRequests = ((newRights.flags
			& ChatAdminRight::ProcessJoinRequests) != 0);
		const auto manageGuardBot = peer->isMegagroup()
			|| processJoinRequests;
		const auto strippedOldRights = StripLocalAdminRights(oldRights);
		const auto strippedNewRights = StripLocalAdminRights(newRights);
		const auto done = [=] {
			if (onDone) {
				onDone(strippedNewRights, rank);
			}
		};
		const auto saveForChannel = [=](not_null<ChannelData*> channel) {
			SaveChannelAdmin(
				show,
				channel,
				user,
				strippedOldRights,
				strippedNewRights,
				rank,
				[=] {
					if (manageGuardBot) {
						SaveGuardBot(
							show,
							channel,
							user,
							processJoinRequests,
							done,
							onFail);
					} else {
						done();
					}
				},
				onFail);
		};
		if (const auto chat = peer->asChatNotMigrated()) {
			const auto saveChatAdmin = [&](bool isAdmin) {
				// Sent together, the server can reject or undo either change.
				SaveChatAdmin(show, chat, user, isAdmin, [=] {
					if (rank) {
						SaveMemberRank(show, chat, user, *rank, done, done);
					} else {
						done();
					}
				}, onFail);
			};
			if (strippedNewRights.flags
				== chat->defaultAdminRights(user).flags) {
				saveChatAdmin(true);
			} else if (!strippedNewRights.flags) {
				saveChatAdmin(false);
			} else {
				peer->session().api().migrateChat(chat, saveForChannel);
			}
		} else if (const auto channel = peer->asChannelOrMigrated()) {
			saveForChannel(channel);
		} else {
			Unexpected("Peer in SaveAdminCallback.");
		}
	};
	return [=](
			ChatAdminRightsInfo oldRights,
			ChatAdminRightsInfo newRights,
			const std::optional<QString> &rank) {
		const auto channel = peer->asChannel();
		const auto promoting = channel
			&& channel->isCommunity()
			&& !oldRights.flags
			&& newRights.flags;
		if (!promoting) {
			save(oldRights, newRights, rank);
			return;
		}
		const auto sure = [
				save,
				oldRights,
				newRights,
				rank](Fn<void()> &&close) {
			close();
			save(oldRights, newRights, rank);
		};
		show->showBox(Ui::MakeConfirmBox({
			.text = tr::lng_community_admin_promote_sure(
				tr::now,
				lt_user,
				tr::bold(user->shortName()),
				tr::marked),
			.confirmed = sure,
			.confirmText = tr::lng_community_admin_promote(),
			.title = tr::lng_community_admin_promote_title(),
		}));
	};
}

Fn<void(
	ChatRestrictionsInfo oldRights,
	ChatRestrictionsInfo newRights)> SaveRestrictedCallback(
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		not_null<PeerData*> participant,
		Fn<void(ChatRestrictionsInfo newRights)> onDone,
		Fn<void()> onFail) {
	return [=](
			ChatRestrictionsInfo oldRights,
			ChatRestrictionsInfo newRights) {
		const auto done = [=] { if (onDone) onDone(newRights); };
		const auto saveForChannel = [=](not_null<ChannelData*> channel) {
			Api::ChatParticipants::Restrict(
				channel,
				participant,
				oldRights,
				newRights,
				done,
				[=](const MTP::Error &error) {
					if (show) {
						MTP::ShowErrorFallback(show, error);
					}
					if (onFail) {
						onFail();
					}
				});
		};
		if (const auto chat = peer->asChatNotMigrated()) {
			if (participant->isUser()
				&& (newRights.flags & ChatRestriction::ViewMessages)) {
				SaveChatParticipantKick(
					show,
					chat,
					participant->asUser(),
					done,
					onFail);
			} else if (!newRights.flags) {
				done();
			} else {
				peer->session().api().migrateChat(chat, saveForChannel);
			}
		} else if (const auto channel = peer->asChannelOrMigrated()) {
			saveForChannel(channel);
		} else {
			Unexpected("Peer in SaveAdminCallback.");
		}
	};
}

void SubscribeToMigration(
		not_null<PeerData*> peer,
		rpl::lifetime &lifetime,
		Fn<void(not_null<ChannelData*>)> migrate) {
	if (const auto chat = peer->asChat()) {
		if (const auto channel = peer->migrateTo()) {
			migrate(channel);
		} else if (!chat->isDeactivated()) {
			chat->session().changes().peerUpdates(
				peer,
				Data::PeerUpdate::Flag::Migration
			) | rpl::map([](const Data::PeerUpdate &update) {
				return update.peer->migrateTo();
			}) | rpl::filter([](ChannelData *channel) {
				return (channel != nullptr);
			}) | rpl::take(
				1
			) | rpl::on_next([=](not_null<ChannelData*> channel) {
				const auto onstack = base::duplicate(migrate);
				onstack(channel);
			}, lifetime);
		}
	}
}

ParticipantsAdditionalData::ParticipantsAdditionalData(
	not_null<PeerData*> peer,
	Role role)
: _peer(peer)
, _role(role) {
	fillFromPeer();
}

bool ParticipantsAdditionalData::infoLoaded(
		not_null<PeerData*> participant) const {
	return _peer->isChat()
		|| (_infoNotLoaded.find(participant) == end(_infoNotLoaded));
}

bool ParticipantsAdditionalData::canEditAdmin(
		not_null<UserData*> user) const {
	if (_creator && _creator->isSelf()) {
		return true;
	} else if (_creator == user || user->isSelf()) {
		return false;
	} else if (adminRights(user).has_value()) {
		return !_peer->isChat() && _adminCanEdit.contains(user);
	}
	return true;
}

bool ParticipantsAdditionalData::canAddOrEditAdmin(
		not_null<UserData*> user) const {
	if (!canEditAdmin(user)) {
		return false;
	} else if (const auto chat = _peer->asChat()) {
		return chat->canAddAdmins();
	} else if (const auto channel = _peer->asChannel()) {
		return channel->canAddAdmins();
	}
	Unexpected("Peer in ParticipantsAdditionalData::canAddOrEditAdmin.");
}

bool ParticipantsAdditionalData::canRestrictParticipant(
		not_null<PeerData*> participant) const {
	const auto user = participant->asUser();
	if (user && (!canEditAdmin(user) || user->isSelf())) {
		return false;
	} else if (const auto chat = _peer->asChat()) {
		return chat->canBanMembers();
	} else if (const auto channel = _peer->asChannel()) {
		return channel->canBanMembers();
	}
	Unexpected("Peer in ParticipantsAdditionalData::canRestrictParticipant.");
}

bool ParticipantsAdditionalData::canRemoveParticipant(
		not_null<PeerData*> participant) const {
	const auto user = participant->asUser();
	if (canRestrictParticipant(participant)) {
		return true;
	} else if (const auto chat = _peer->asChat()) {
		return user
			&& !user->isSelf()
			&& chat->invitedByMe.contains(user)
			&& (chat->amCreator() || !_admins.contains(user));
	}
	return false;
}

auto ParticipantsAdditionalData::adminRights(
	not_null<UserData*> user) const
-> std::optional<ChatAdminRightsInfo> {
	if (const auto chat = _peer->asChat()) {
		return _admins.contains(user)
			? std::make_optional(chat->defaultAdminRights(user))
			: std::nullopt;
	}
	const auto i = _adminRights.find(user);
	return (i != end(_adminRights))
		? std::make_optional(i->second)
		: std::nullopt;
}

QString ParticipantsAdditionalData::memberRank(
		not_null<UserData*> user) const {
	const auto i = _memberRanks.find(user);
	return (i != end(_memberRanks)) ? i->second : QString();
}

TimeId ParticipantsAdditionalData::adminPromotedSince(
		not_null<UserData*> user) const {
	const auto i = _adminPromotedSince.find(user);
	return (i != end(_adminPromotedSince)) ? i->second : TimeId(0);
}

TimeId ParticipantsAdditionalData::restrictedSince(
		not_null<PeerData*> peer) const {
	const auto i = _restrictedSince.find(peer);
	return (i != end(_restrictedSince)) ? i->second : TimeId(0);
}

TimeId ParticipantsAdditionalData::memberSince(
		not_null<UserData*> user) const {
	const auto i = _memberSince.find(user);
	return (i != end(_memberSince)) ? i->second : TimeId(0);
}

auto ParticipantsAdditionalData::restrictedRights(
	not_null<PeerData*> participant) const
-> std::optional<ChatRestrictionsInfo> {
	if (_peer->isChat()) {
		return std::nullopt;
	}
	const auto i = _restrictedRights.find(participant);
	return (i != end(_restrictedRights))
		? std::make_optional(i->second)
		: std::nullopt;
}

bool ParticipantsAdditionalData::isCreator(not_null<UserData*> user) const {
	return (_creator == user);
}

bool ParticipantsAdditionalData::isExternal(
		not_null<PeerData*> participant) const {
	return _peer->isChat()
		? (participant->isUser()
			&& !_members.contains(participant->asUser()))
		: _external.find(participant) != end(_external);
}

bool ParticipantsAdditionalData::isKicked(
		not_null<PeerData*> participant) const {
	return !_peer->isChat() && (_kicked.find(participant) != end(_kicked));
}

UserData *ParticipantsAdditionalData::adminPromotedBy(
		not_null<UserData*> user) const {
	if (_peer->isChat()) {
		return _admins.contains(user) ? _creator : nullptr;
	}
	const auto i = _adminPromotedBy.find(user);
	return (i != end(_adminPromotedBy)) ? i->second.get() : nullptr;
}

UserData *ParticipantsAdditionalData::restrictedBy(
		not_null<PeerData*> participant) const {
	if (_peer->isChat()) {
		return nullptr;
	}
	const auto i = _restrictedBy.find(participant);
	return (i != end(_restrictedBy)) ? i->second.get() : nullptr;
}

void ParticipantsAdditionalData::setExternal(
		not_null<PeerData*> participant) {
	if (const auto user = participant->asUser()) {
		_adminRights.erase(user);
		_adminCanEdit.erase(user);
		_adminPromotedBy.erase(user);
		_admins.erase(user);
	}
	_restrictedRights.erase(participant);
	_kicked.erase(participant);
	_restrictedBy.erase(participant);
	_infoNotLoaded.erase(participant);
	_external.emplace(participant);
}

void ParticipantsAdditionalData::checkForLoaded(
		not_null<PeerData*> participant) {
	const auto contains = [](const auto &map, const auto &value) {
		return map.find(value) != map.end();
	};
	const auto user = participant->asUser();
	if (!(user && _creator == user)
		&& !(user && contains(_adminRights, user))
		&& !contains(_restrictedRights, participant)
		&& !contains(_external, participant)
		&& !contains(_kicked, participant)) {
		_infoNotLoaded.emplace(participant);
	}
}

void ParticipantsAdditionalData::fillFromPeer() {
	if (const auto chat = _peer->asChat()) {
		fillFromChat(chat);
	} else if (const auto channel = _peer->asChannel()) {
		fillFromChannel(channel);
	} else {
		Unexpected("Peer in ParticipantsAdditionalData::fillFromPeer.");
	}
}

void ParticipantsAdditionalData::fillFromChat(not_null<ChatData*> chat) {
	if (const auto creator = chat->owner().userLoaded(chat->creator)) {
		_creator = creator;
	}
	if (chat->participants.empty()) {
		return;
	}
	_members = chat->participants;
	_admins = chat->admins;
	for (const auto &[uid, rank] : chat->memberRanks) {
		_memberRanks[chat->owner().user(uid)] = rank;
	}
}

void ParticipantsAdditionalData::fillFromChannel(
		not_null<ChannelData*> channel) {
	const auto information = channel->mgInfo.get();
	if (!information || !channel->canViewMembers()) {
		return;
	}
	if (information->creator) {
		_creator = information->creator;
	}
	for (const auto &user : information->lastParticipants) {
		const auto admin = information->lastAdmins.find(user);
		const auto rank = information->memberRanks.find(peerToUser(user->id));
		const auto restricted = information->lastRestricted.find(user);
		if (admin != information->lastAdmins.cend()) {
			_restrictedRights.erase(user);
			_kicked.erase(user);
			_restrictedBy.erase(user);
			if (admin->second.canEdit) {
				_adminCanEdit.emplace(user);
			} else {
				_adminCanEdit.erase(user);
			}
			_adminRights.emplace(user, admin->second.rights);
			if (rank != end(information->memberRanks)
				&& !rank->second.isEmpty()) {
				_memberRanks[user] = rank->second;
			}
		} else if (restricted != information->lastRestricted.cend()) {
			_adminRights.erase(user);
			_adminCanEdit.erase(user);
			_adminPromotedBy.erase(user);
			_restrictedRights.emplace(user, restricted->second.rights);
		}
	}
}

void ParticipantsAdditionalData::applyAdminLocally(
		UserData *user,
		ChatAdminRightsInfo rights,
		const QString &rank) {
	if (isCreator(user) && user->isSelf()) {
		applyParticipant(Api::ChatParticipant(
			Api::ChatParticipant::Type::Creator,
			user->id,
			UserId(),
			ChatRestrictionsInfo(),
			std::move(rights),
			true, // As the creator is self.
			rank));
	} else if (!rights.flags) {
		applyParticipant(Api::ChatParticipant(
			Api::ChatParticipant::Type::Member,
			user->id,
			UserId(),
			ChatRestrictionsInfo(),
			ChatAdminRightsInfo()));
	} else {
		const auto alreadyPromotedBy = adminPromotedBy(user);
		applyParticipant(Api::ChatParticipant(
			Api::ChatParticipant::Type::Admin,
			user->id,
			alreadyPromotedBy
				? peerToUser(alreadyPromotedBy->id)
				: user->session().userId(),
			ChatRestrictionsInfo(),
			std::move(rights),
			true,
			rank));
	}
}

void ParticipantsAdditionalData::applyBannedLocally(
		not_null<PeerData*> participant,
		ChatRestrictionsInfo rights) {
	const auto user = participant->asUser();
	if (!rights.flags) {
		if (user) {
			applyParticipant(Api::ChatParticipant(
				Api::ChatParticipant::Type::Member,
				user->id,
				UserId(),
				ChatRestrictionsInfo(),
				ChatAdminRightsInfo()));
		} else {
			setExternal(participant);
		}
	} else {
		const auto kicked = rights.flags & ChatRestriction::ViewMessages;
		const auto alreadyRestrictedBy = restrictedBy(participant);
		applyParticipant(
			Api::ChatParticipant(
				kicked
					? Api::ChatParticipant::Type::Banned
					: Api::ChatParticipant::Type::Restricted,
				participant->id,
				alreadyRestrictedBy
					? peerToUser(alreadyRestrictedBy->id)
					: participant->session().userId(),
				std::move(rights),
				ChatAdminRightsInfo()));
	}
}

void ParticipantsAdditionalData::applyMemberRankLocally(
		not_null<UserData*> user,
		const QString &rank) {
	if (rank.isEmpty()) {
		_memberRanks.remove(user);
	} else {
		_memberRanks[user] = rank;
	}
}

PeerData *ParticipantsAdditionalData::applyParticipant(
		const Api::ChatParticipant &data) {
	return applyParticipant(data, _role);
}

PeerData *ParticipantsAdditionalData::applyParticipant(
		const Api::ChatParticipant &data,
		Role overrideRole) {
	const auto logBad = [&]() -> PeerData* {
		LOG(("API Error: Bad participant type %1 got "
			"while requesting for participants, role: %2"
			).arg(static_cast<int>(data.type())
			).arg(static_cast<int>(overrideRole)));
		return nullptr;
	};

	const auto result = [&]() -> PeerData* {
		switch (data.type()) {
		case Api::ChatParticipant::Type::Creator: {
			if (overrideRole != Role::Profile
				&& overrideRole != Role::Members
				&& overrideRole != Role::Admins) {
				return logBad();
			}
			return applyCreator(data);
		}
		case Api::ChatParticipant::Type::Admin: {
			if (overrideRole != Role::Profile
				&& overrideRole != Role::Members
				&& overrideRole != Role::Admins) {
				return logBad();
			}
			return applyAdmin(data);
		}
		case Api::ChatParticipant::Type::Member: {
			if (overrideRole != Role::Profile
				&& overrideRole != Role::Members) {
				return logBad();
			}
			return applyRegular(data.userId());
		}
		case Api::ChatParticipant::Type::Restricted:
		case Api::ChatParticipant::Type::Banned:
			if (overrideRole != Role::Profile
				&& overrideRole != Role::Members
				&& overrideRole != Role::Restricted
				&& overrideRole != Role::Kicked) {
				return logBad();
			}
			return applyBanned(data);
		case Api::ChatParticipant::Type::Left:
			return logBad();
		};
		Unexpected("Api::ChatParticipant::type in applyParticipant.");
	}();
	if (const auto user = result ? result->asUser() : nullptr) {
		if (!data.rank().isEmpty()) {
			_memberRanks[user] = data.rank();
		} else {
			_memberRanks.remove(user);
		}
	}
	return result;
}

UserData *ParticipantsAdditionalData::applyCreator(
		const Api::ChatParticipant &data) {
	if (const auto user = applyRegular(data.userId())) {
		_creator = user;
		_adminRights[user] = data.rights();
		if (user->isSelf()) {
			_adminCanEdit.emplace(user);
		} else {
			_adminCanEdit.erase(user);
		}
		return user;
	}
	return nullptr;
}

UserData *ParticipantsAdditionalData::applyAdmin(
		const Api::ChatParticipant &data) {
	const auto user = _peer->owner().userLoaded(data.userId());
	if (!user) {
		return nullptr;
	} else if (_peer->isChat()) {
		// This can come from saveAdmin callback.
		_admins.emplace(user);
		return user;
	}

	_infoNotLoaded.erase(user);
	_restrictedRights.erase(user);
	_kicked.erase(user);
	_restrictedBy.erase(user);
	_adminRights[user] = data.rights();
	if (data.canBeEdited()) {
		_adminCanEdit.emplace(user);
	} else {
		_adminCanEdit.erase(user);
	}
	if (data.promotedSince()) {
		_adminPromotedSince[user] = data.promotedSince();
	} else {
		_adminPromotedSince.remove(user);
	}
	if (const auto by = _peer->owner().userLoaded(data.by())) {
		const auto i = _adminPromotedBy.find(user);
		if (i == _adminPromotedBy.end()) {
			_adminPromotedBy.emplace(user, by);
		} else {
			i->second = by;
		}
	} else {
		LOG(("API Error: No user %1 for admin promoted by."
			).arg(data.by().bare));
	}
	return user;
}

UserData *ParticipantsAdditionalData::applyRegular(UserId userId) {
	const auto user = _peer->owner().userLoaded(userId);
	if (!user) {
		return nullptr;
	} else if (_peer->isChat()) {
		// This can come from saveAdmin or saveRestricted callback.
		_admins.erase(user);
		return user;
	}

	_infoNotLoaded.erase(user);
	_adminRights.erase(user);
	_adminCanEdit.erase(user);
	_adminPromotedBy.erase(user);
	_restrictedRights.erase(user);
	_kicked.erase(user);
	_restrictedBy.erase(user);
	return user;
}

PeerData *ParticipantsAdditionalData::applyBanned(
		const Api::ChatParticipant &data) {
	const auto participant = _peer->owner().peerLoaded(data.id());
	if (!participant) {
		return nullptr;
	}

	_infoNotLoaded.erase(participant);
	if (const auto user = participant->asUser()) {
		_adminRights.erase(user);
		_adminCanEdit.erase(user);
		_adminPromotedBy.erase(user);
	}
	if (data.isKicked()) {
		_kicked.emplace(participant);
	} else {
		_kicked.erase(participant);
	}
	if (data.restrictedSince()) {
		_restrictedSince[participant] = data.restrictedSince();
	} else {
		_restrictedSince.remove(participant);
	}
	_restrictedRights[participant] = data.restrictions();
	if (const auto by = _peer->owner().userLoaded(data.by())) {
		const auto i = _restrictedBy.find(participant);
		if (i == _restrictedBy.end()) {
			_restrictedBy.emplace(participant, by);
		} else {
			i->second = by;
		}
	}
	return participant;
}

void ParticipantsAdditionalData::migrate(
		not_null<ChatData*> chat,
		not_null<ChannelData*> channel) {
	_peer = channel;
	fillFromChannel(channel);

	for (const auto &user : _admins) {
		_adminRights.emplace(user, chat->defaultAdminRights(user));
		if (channel->amCreator()) {
			_adminCanEdit.emplace(user);
		}
		if (_creator) {
			_adminPromotedBy.emplace(user, _creator);
		}
	}
}

ParticipantsOnlineSorter::ParticipantsOnlineSorter(
	not_null<PeerData*> peer,
	not_null<PeerListDelegate*> delegate)
: _peer(peer)
, _delegate(delegate)
, _sortByOnlineTimer([=] { sort(); }) {
	peer->session().changes().peerUpdates(
		Data::PeerUpdate::Flag::OnlineStatus
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		const auto peerId = update.peer->id;
		if (const auto row = _delegate->peerListFindRow(peerId.value)) {
			row->refreshStatus();
			sortDelayed();
		}
	}, _lifetime);
	sort();
}

void ParticipantsOnlineSorter::sortDelayed() {
	if (!_sortByOnlineTimer.isActive()) {
		_sortByOnlineTimer.callOnce(kSortByOnlineDelay);
	}
}

void ParticipantsOnlineSorter::sort() {
	const auto channel = _peer->asChannel();
	if (channel
		&& (!channel->isMegagroup()
			|| (channel->membersCount()
				> channel->session().serverConfig().chatSizeMax))) {
		_onlineCount = 0;
		return;
	}
	if (_sortingEnabled) {
		const auto now = base::unixtime::now();
		_delegate->peerListSortRows([&](
				const PeerListRow &a,
				const PeerListRow &b) {
			return Data::SortByOnlineValue(a.peer()->asUser(), now) >
				Data::SortByOnlineValue(b.peer()->asUser(), now);
		});
	}
	refreshOnlineCount();
}

void ParticipantsOnlineSorter::setSortingEnabled(bool enabled) {
	_sortingEnabled = enabled;
}

rpl::producer<int> ParticipantsOnlineSorter::onlineCountValue() const {
	return _onlineCount.value();
}

void ParticipantsOnlineSorter::refreshOnlineCount() {
	const auto now = base::unixtime::now();
	auto count = 0;
	const auto rows = _delegate->peerListFullRowsCount();
	for (auto i = 0; i != rows; ++i) {
		const auto user = _delegate->peerListRowAt(i)->peer()->asUser();
		if (user && Data::OnlineTextActive(user, now)) {
			++count;
		}
	}
	_onlineCount = count;
}

ParticipantsBoxController::SavedState::SavedState(
	const ParticipantsAdditionalData &additional)
: additional(additional) {
}

ParticipantsBoxController::ParticipantsBoxController(
	not_null<Window::SessionNavigation*> navigation,
	not_null<PeerData*> peer,
	Role role)
: ParticipantsBoxController(CreateTag(), navigation, peer, role) {
}

ParticipantsBoxController::~ParticipantsBoxController() = default;

ParticipantsBoxController::ParticipantsBoxController(
	CreateTag,
	Window::SessionNavigation *navigation,
	not_null<PeerData*> peer,
	Role role)
: PeerListController(CreateSearchController(peer, role, &_additional))
, _chatStyle(
	std::make_unique<Ui::ChatStyle>(peer->session().colorIndicesValue()))
, _navigation(navigation)
, _peer(peer)
, _api(&_peer->session().mtp())
, _role(role)
, _additional(peer, _role) {
	subscribeToMigration();
	if (_role == Role::Profile) {
		setupListChangeViewers();
	}
	if (const auto channel = _peer->asChannel()) {
		subscribeToCreatorChange(channel);
	}
}

Main::Session &ParticipantsBoxController::session() const {
	return _peer->session();
}

void ParticipantsBoxController::setupListChangeViewers() {
	const auto channel = _peer->asChannel();
	if (!channel || !channel->isMegagroup()) {
		return;
	}

	channel->owner().megagroupParticipantAdded(
		channel
	) | rpl::on_next([=](not_null<UserData*> user) {
		if (_groupByRole.current()) {
			if (!delegate()->peerListFindRow(user->id.value)) {
				if (auto row = createRow(user)) {
					const auto raw = row.get();
					delegate()->peerListPrependRow(std::move(row));
					if (_stories) {
						_stories->process(raw);
					}
					refreshRows();
					resort();
				}
			}
			return;
		}
		if (delegate()->peerListFullRowsCount() > 0) {
			if (delegate()->peerListRowAt(0)->peer() == user) {
				return;
			}
		}
		if (delegate()->peerListFindRow(user->id.value)) {
			delegate()->peerListPartitionRows([&](const PeerListRow &row) {
				return (row.peer() == user);
			});
		} else if (auto row = createRow(user)) {
			const auto raw = row.get();
			delegate()->peerListPrependRow(std::move(row));
			if (_stories) {
				_stories->process(raw);
			}
			refreshRows();
			resort();
		}
	}, lifetime());

	channel->owner().megagroupParticipantRemoved(
		channel
	) | rpl::on_next([=](not_null<UserData*> user) {
		if (const auto row = delegate()->peerListFindRow(user->id.value)) {
			delegate()->peerListRemoveRow(row);
		}
		refreshRows();
	}, lifetime());
}

auto ParticipantsBoxController::CreateSearchController(
	not_null<PeerData*> peer,
	Role role,
	not_null<ParticipantsAdditionalData*> additional)
-> std::unique_ptr<PeerListSearchController> {
	const auto channel = peer->asChannel();

	// In admins box complex search is used for adding new admins.
	if (channel && (role != Role::Admins || channel->canAddAdmins())) {
		return std::make_unique<ParticipantsBoxSearchController>(
			channel,
			role,
			additional);
	}
	return nullptr;
}

void ParticipantsBoxController::Start(
		not_null<Window::SessionNavigation*> navigation,
		not_null<PeerData*> peer,
		Role role) {
	auto controller = std::make_unique<ParticipantsBoxController>(
		navigation,
		peer,
		role);
	auto initBox = [=, controller = controller.get()](
			not_null<PeerListBox*> box) {
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto chat = peer->asChat();
		const auto channel = peer->asChannel();
		const auto canAddNewItem = [&] {
			Assert(chat != nullptr || channel != nullptr);

			switch (role) {
			case Role::Members:
				return chat
					? chat->canAddMembers()
					: (channel->canAddMembers()
						&& (channel->isMegagroup()
							|| (channel->membersCount()
								< channel->session().serverConfig().chatSizeMax)));
			case Role::Admins:
				return chat
					? chat->canAddAdmins()
					: channel->canAddAdmins();
			case Role::Restricted:
			case Role::Kicked:
				return chat
					? chat->canBanMembers()
					: channel->canBanMembers();
			}

			Unexpected("Role value in ParticipantsBoxController::Start()");
		}();
		auto addNewItemText = [&] {
			switch (role) {
			case Role::Members:
				return (chat || channel->isMegagroup())
					? tr::lng_channel_add_members()
					: tr::lng_channel_add_users();
			case Role::Admins:
				return tr::lng_channel_add_admin();
			case Role::Restricted:
				return tr::lng_channel_add_exception();
			case Role::Kicked:
				return tr::lng_channel_add_removed();
			}
			Unexpected("Role value in ParticipantsBoxController::Start()");
		}();
		if (canAddNewItem) {
			box->addLeftButton(std::move(addNewItemText), [=] {
				controller->addNewItem();
			});
		}
	};
	navigation->parentController()->show(
		Box<PeerListBox>(std::move(controller), initBox));
}

void ParticipantsBoxController::addNewItem() {
	Expects(_role != Role::Profile);

	if (_role == Role::Members) {
		addNewParticipants();
		return;
	}
	const auto adminDone = crl::guard(this, [=](
			not_null<UserData*> user,
			ChatAdminRightsInfo rights,
			const std::optional<QString> &rank) {
		editAdminDone(user, rights, rank);
	});
	const auto restrictedDone = crl::guard(this, [=](
			not_null<PeerData*> participant,
			ChatRestrictionsInfo rights) {
		editRestrictedDone(participant, rights);
	});
	const auto initBox = [](not_null<PeerListBox*> box) {
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	};

	_addBox = showBox(
		Box<PeerListBox>(
			std::make_unique<AddSpecialBoxController>(
				_peer,
				_role,
				adminDone,
				restrictedDone),
			initBox));
}

void ParticipantsBoxController::addNewParticipants() {
	Expects(_navigation != nullptr);

	const auto chat = _peer->asChat();
	const auto channel = _peer->asChannel();
	if (chat) {
		AddParticipantsBoxController::Start(_navigation, chat);
	} else if (channel->isMegagroup()
		|| (channel->membersCount()
			< channel->session().serverConfig().chatSizeMax)) {
		const auto count = delegate()->peerListFullRowsCount();
		auto already = std::vector<not_null<UserData*>>();
		already.reserve(count);
		for (auto i = 0; i != count; ++i) {
			const auto participant = delegate()->peerListRowAt(i)->peer();
			if (const auto user = participant->asUser()) {
				already.emplace_back(user);
			}
		}
		AddParticipantsBoxController::Start(
			_navigation,
			channel,
			{ already.begin(), already.end() });
	} else {
		showBox(Box<MaxInviteBox>(channel));
	}
}

void ParticipantsBoxController::peerListSearchAddRow(
		not_null<PeerData*> peer) {
	PeerListController::peerListSearchAddRow(peer);
	if (_role == Role::Restricted
		&& delegate()->peerListFullRowsCount() > 0) {
		setDescriptionText(QString());
	}
}

std::unique_ptr<PeerListRow> ParticipantsBoxController::createSearchRow(
		not_null<PeerData*> peer) {
	if (_role == Role::Profile
		|| _role == Role::Members
		|| _role == Role::Admins) {
		if (const auto user = peer->asUser()) {
			return createRow(user);
		}
		return nullptr;
	}
	return createRow(peer);
}

std::unique_ptr<PeerListRow> ParticipantsBoxController::createRestoredRow(
		not_null<PeerData*> peer) {
	return createSearchRow(peer);
}

auto ParticipantsBoxController::saveState() const
-> std::unique_ptr<PeerListState> {
	Expects(_role == Role::Profile);

	auto result = PeerListController::saveState();

	auto my = std::make_unique<SavedState>(_additional);
	my->offset = _offset;
	my->allLoaded = _allLoaded;
	my->wasLoading = (_loadRequestId != 0);
	my->groupByRole = _groupByRole.current();
	my->adminsPreloaded = _adminsPreloaded;
	my->wasPreloadingAdmins = (_adminsRequestId != 0);
	if (const auto search = searchController()) {
		my->searchState = search->saveState();
	}

	const auto weak = result.get();
	if (const auto chat = _peer->asChat()) {
		chat->session().changes().peerUpdates(
			chat,
			Data::PeerUpdate::Flag::Members
		) | rpl::on_next([=] {
			weak->controllerState = nullptr;
		}, my->lifetime);
	} else if (const auto channel = _peer->asMegagroup()) {
		channel->owner().megagroupParticipantAdded(
			channel
		) | rpl::on_next([=](not_null<UserData*> user) {
			if (!weak->list.empty()) {
				if (weak->list[0] == user) {
					return;
				}
			}
			auto pos = ranges::find(weak->list, user);
			if (pos == weak->list.cend()) {
				weak->list.emplace_back(user);
			}
			ranges::stable_partition(
				weak->list,
				[user](auto peer) { return (peer == user); });
		}, my->lifetime);

		channel->owner().megagroupParticipantRemoved(
			channel
		) | rpl::on_next([=](not_null<UserData*> user) {
			weak->list.erase(std::remove(
				weak->list.begin(),
				weak->list.end(),
				user), weak->list.end());
			weak->filterResults.erase(std::remove(
				weak->filterResults.begin(),
				weak->filterResults.end(),
				user), weak->filterResults.end());
		}, my->lifetime);
	}
	result->controllerState = std::move(my);
	return result;
}

void ParticipantsBoxController::restoreState(
		std::unique_ptr<PeerListState> state) {
	auto typeErasedState = state
		? state->controllerState.get()
		: nullptr;
	if (const auto my = dynamic_cast<SavedState*>(typeErasedState)) {
		if (const auto requestId = base::take(_loadRequestId)) {
			_api.request(requestId).cancel();
		}

		_additional = std::move(my->additional);
		_offset = my->offset;
		_allLoaded = my->allLoaded;
		_adminsPreloaded = my->adminsPreloaded;
		_groupByRole = my->groupByRole;
		if (const auto search = searchController()) {
			search->restoreState(std::move(my->searchState));
		}
		if (my->wasLoading) {
			loadMoreRows();
		}
		if (my->wasPreloadingAdmins) {
			preloadAdmins();
		}
		const auto was = _fullCountValue.current();
		PeerListController::restoreState(std::move(state));
		const auto now = delegate()->peerListFullRowsCount();
		if (now > 0 || _allLoaded) {
			refreshDescription();
			if (_stories) {
				for (auto i = 0; i != now; ++i) {
					_stories->process(delegate()->peerListRowAt(i));
				}
			}
			if (now != was) {
				refreshRows();
			}
		}
		resort();
	}
}

rpl::producer<int> ParticipantsBoxController::onlineCountValue() const {
	return _onlineCountValue.value();
}

rpl::producer<int> ParticipantsBoxController::fullCountValue() const {
	return _fullCountValue.value();
}

void ParticipantsBoxController::setStoriesShown(bool shown) {
	_stories = std::make_unique<PeerListStories>(
		this,
		&_navigation->session());
}

void ParticipantsBoxController::prepare() {
	auto title = [&] {
		switch (_role) {
		case Role::Admins: return tr::lng_channel_admins();
		case Role::Profile:
		case Role::Members:
			return ((_peer->isChannel() && !_peer->isMegagroup())
				? tr::lng_profile_subscribers_section()
				: tr::lng_profile_participants_section());
		case Role::Restricted: return tr::lng_exceptions_list_title();
		case Role::Kicked: return tr::lng_removed_list_title();
		}
		Unexpected("Role in ParticipantsBoxController::prepare()");
	}();
	if (const auto megagroup = _peer->asMegagroup()) {
		if (_role == Role::Members) {
			delegate()->peerListSetAboveWidget(CreateMembersVisibleButton(
				megagroup));
		} else if ((_role == Role::Admins)
			&& (megagroup->amCreator() || megagroup->hasAdminRights())) {
			const auto validator = AntiSpamMenu::AntiSpamValidator(
				_navigation->parentController(),
				megagroup);
			delegate()->peerListSetAboveWidget(validator.createButton());
		}
	}
	delegate()->peerListSetSearchMode(PeerListSearchMode::Enabled);
	delegate()->peerListSetTitle(std::move(title));
	setDescriptionText(tr::lng_contacts_loading(tr::now));
	setSearchNoResultsText(tr::lng_blocked_list_not_found(tr::now));

	if (_stories) {
		_stories->prepare(delegate());
	}

	if (_role == Role::Profile) {
		auto visible = _peer->isMegagroup()
			? Info::Profile::CanViewParticipantsValue(_peer->asMegagroup())
			: rpl::single(true);
		std::move(visible) | rpl::on_next([=](bool visible) {
			if (!visible) {
				_onlineCountValue = 0;
				_onlineSorter = nullptr;
			} else if (!_onlineSorter) {
				_onlineSorter = std::make_unique<ParticipantsOnlineSorter>(
					_peer,
					delegate());
				_onlineCountValue = _onlineSorter->onlineCountValue();
			}
			unload();
			rebuild();
		}, lifetime());
	} else {
		rebuild();
	}

	_peer->session().changes().chatAdminChanges(
	) | rpl::on_next([=](const Data::ChatAdminChange &update) {
		if (update.peer != _peer) {
			return;
		}
		const auto user = update.user;
		const auto rights = ChatAdminRightsInfo(update.rights);
		const auto rank = update.rank;
		_additional.applyAdminLocally(user, rights, rank);
		if (!_additional.isCreator(user) || !user->isSelf()) {
			if (!rights.flags) {
				if (_role == Role::Admins) {
					removeRow(user);
				}
			} else {
				if (_role == Role::Admins) {
					prependRow(user);
				} else if (_role == Role::Kicked
					|| _role == Role::Restricted) {
					removeRow(user);
				}
			}
		}
		recomputeTypeFor(user);
		if (_groupByRole.current()) {
			resort();
		}
		refreshRows();
	}, lifetime());

	_peer->session().changes().chatMemberRankChanges(
	) | rpl::on_next([=](const Data::ChatMemberRankChange &update) {
		if (update.peer != _peer) {
			return;
		}
		_additional.applyMemberRankLocally(update.user, update.rank);
		recomputeTypeFor(update.user);
		refreshRows();
	}, lifetime());

	style::PaletteChanged() | rpl::on_next([=] {
		_pillCircleCache.clear();
	}, lifetime());
}

void ParticipantsBoxController::unload() {
	while (delegate()->peerListFullRowsCount() > 0) {
		delegate()->peerListRemoveRow(
			delegate()->peerListRowAt(
				delegate()->peerListFullRowsCount() - 1));
	}
	if (const auto requestId = base::take(_loadRequestId)) {
		_api.request(requestId).cancel();
	}
	if (const auto requestId = base::take(_adminsRequestId)) {
		_api.request(requestId).cancel();
	}
	_allLoaded = false;
	_adminsPreloaded = false;
	_offset = 0;
}

void ParticipantsBoxController::rebuild() {
	if (const auto chat = _peer->asChat()) {
		prepareChatRows(chat);
	} else {
		loadMoreRows();
		preloadAdmins();
	}
	refreshRows();
}

base::weak_qptr<Ui::BoxContent> ParticipantsBoxController::showBox(
		object_ptr<Ui::BoxContent> box) const {
	const auto weak = base::make_weak(box.data());
	delegate()->peerListUiShow()->showBox(std::move(box));
	return weak;
}

void ParticipantsBoxController::prepareChatRows(not_null<ChatData*> chat) {
	if (_role == Role::Profile || _role == Role::Members) {
		_onlineSorter = std::make_unique<ParticipantsOnlineSorter>(
			chat,
			delegate());
	}

	rebuildChatRows(chat);
	if (!delegate()->peerListFullRowsCount()) {
		chat->updateFullForced();
	}

	using UpdateFlag = Data::PeerUpdate::Flag;
	chat->session().changes().peerUpdates(
		chat,
		UpdateFlag::Members | UpdateFlag::Admins
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		_additional.fillFromPeer();
		if ((update.flags & UpdateFlag::Members)
			|| (_role == Role::Admins)) {
			rebuildChatRows(chat);
		}
		if (update.flags & UpdateFlag::Admins) {
			rebuildRowTypes();
		}
	}, lifetime());
}

void ParticipantsBoxController::rebuildChatRows(not_null<ChatData*> chat) {
	switch (_role) {
	case Role::Profile:
	case Role::Members: return rebuildChatParticipants(chat);
	case Role::Admins: return rebuildChatAdmins(chat);
	case Role::Restricted:
	case Role::Kicked: return chatListReady();
	}
	Unexpected("Role in ParticipantsBoxController::rebuildChatRows");
}

void ParticipantsBoxController::rebuildChatParticipants(
		not_null<ChatData*> chat) {
	if (chat->noParticipantInfo()) {
		chat->updateFullForced();
		return;
	}

	const auto &participants = chat->participants;
	auto count = delegate()->peerListFullRowsCount();
	for (auto i = 0; i != count;) {
		auto row = delegate()->peerListRowAt(i);
		Assert(row->peer()->isUser());
		auto user = row->peer()->asUser();
		if (participants.contains(user)) {
			++i;
		} else {
			delegate()->peerListRemoveRow(row);
			--count;
		}
	}
	for (const auto &user : participants) {
		if (!delegate()->peerListFindRow(user->id.value)) {
			if (auto row = createRow(user)) {
				const auto raw = row.get();
				delegate()->peerListAppendRow(std::move(row));
				if (_stories) {
					_stories->process(raw);
				}
			}
		}
	}
	resort();

	refreshRows();
	chatListReady();
}

void ParticipantsBoxController::rebuildChatAdmins(
		not_null<ChatData*> chat) {
	if (chat->participants.empty()) {
		// We get such updates often
		// (when participants list was invalidated).
		//while (delegate()->peerListFullRowsCount() > 0) {
		//	delegate()->peerListRemoveRow(
		//		delegate()->peerListRowAt(0));
		//}
		return;
	}

	auto list = ranges::views::all(chat->admins) | ranges::to_vector;
	if (const auto creator = chat->owner().userLoaded(chat->creator)) {
		list.emplace_back(creator);
	}
	ranges::sort(list, [](not_null<UserData*> a, not_null<UserData*> b) {
		return (a->name().compare(b->name(), Qt::CaseInsensitive) < 0);
	});

	const auto same = [&] {
		const auto count = delegate()->peerListFullRowsCount();
		if (count != list.size()) {
			return false;
		}
		for (auto i = 0; i != count; ++i) {
			if (list[i] != delegate()->peerListRowAt(i)->peer()) {
				return false;
			}
		}
		return true;
	}();
	if (same) {
		if (!_allLoaded && !delegate()->peerListFullRowsCount()) {
			chatListReady();
		}
		return;
	}

	while (delegate()->peerListFullRowsCount() > 0) {
		delegate()->peerListRemoveRow(
			delegate()->peerListRowAt(0));
	}
	for (const auto &user : list) {
		if (auto row = createRow(user)) {
			const auto raw = row.get();
			delegate()->peerListAppendRow(std::move(row));
			if (_stories) {
				_stories->process(raw);
			}
		}
	}

	refreshRows();
	chatListReady();
}

void ParticipantsBoxController::chatListReady() {
	if (_allLoaded) {
		return;
	}
	_allLoaded = true;
	refreshDescription();
}

void ParticipantsBoxController::rebuildRowTypes() {
	const auto count = delegate()->peerListFullRowsCount();
	for (auto i = 0; i != count; ++i) {
		const auto row = static_cast<Row*>(
			delegate()->peerListRowAt(i).get());
		row->setType(computeType(row->peer()));
	}
	refreshRows();
}

void ParticipantsBoxController::loadMoreRows() {
	if (searchController() && searchController()->loadMoreRows()) {
		return;
	} else if (!_peer->isChannel() || _loadRequestId || _allLoaded) {
		return;
	}

	const auto channel = _peer->asChannel();
	if (feedMegagroupLastParticipants()) {
		return;
	}

	const auto filter = [&] {
		if (_role == Role::Members || _role == Role::Profile) {
			return MTP_channelParticipantsRecent();
		} else if (_role == Role::Admins) {
			return MTP_channelParticipantsAdmins();
		} else if (_role == Role::Restricted) {
			return MTP_channelParticipantsBanned(MTP_string());
		}
		return MTP_channelParticipantsKicked(MTP_string());
	}();

	// First query is small and fast, next loads a lot of rows.
	const auto perPage = (_offset > 0)
		? kParticipantsPerPage
		: kParticipantsFirstPageCount;
	const auto participantsHash = uint64(0);

	_loadRequestId = _api.request(MTPchannels_GetParticipants(
		channel->inputChannel(),
		filter,
		MTP_int(_offset),
		MTP_int(perPage),
		MTP_long(participantsHash)
	)).done([=](const MTPchannels_ChannelParticipants &result) {
		auto added = false;
		const auto firstLoad = !_offset;
		_loadRequestId = 0;

		auto wasRecentRequest = firstLoad
			&& (_role == Role::Members || _role == Role::Profile)
			&& channel->canViewMembers();

		result.match([&](const MTPDchannels_channelParticipants &data) {
			const auto &[availableCount, list] = wasRecentRequest
				? Api::ChatParticipants::ParseRecent(channel, data)
				: Api::ChatParticipants::Parse(channel, data);
			if (wasRecentRequest
				&& (_role == Role::Profile)
				&& channel->isMegagroup()
				&& Api::ChatParticipants::ListsAllMembers(
					channel,
					availableCount,
					list)) {
				RemoveRowsNotIn(delegate(), list);
				if (availableCount > channel->membersCount()) {
					channel->session().api().reloadFullPeer(channel);
				}
			}
			for (const auto &data : list) {
				if (const auto participant = _additional.applyParticipant(
						data)) {
					if (appendRow(participant)) {
						added = true;
					}
				}
			}
			if (const auto size = list.size()) {
				_offset += size;
			} else {
				// To be sure - wait for a whole empty result list.
				_allLoaded = true;
			}
		}, [](const MTPDchannels_channelParticipantsNotModified &) {
			LOG(("API Error: "
				"channels.channelParticipantsNotModified received!"));
		});
		if (_offset > 0 && _role == Role::Admins && channel->isMegagroup()) {
			if (channel->mgInfo->admins.empty() && channel->mgInfo->adminsLoaded) {
				channel->mgInfo->adminsLoaded = false;
			}
		}
		if (!firstLoad && !added) {
			_allLoaded = true;
		}
		if (_allLoaded
			|| (firstLoad && delegate()->peerListFullRowsCount() > 0)) {
			refreshDescription();
		}
		resort();
		refreshRows();
	}).fail([this] {
		_loadRequestId = 0;
	}).send();
}

void ParticipantsBoxController::refreshDescription() {
	const auto channel = _peer->asChannel();
	setDescriptionText((_role == Role::Kicked)
		? ((channel && channel->isCommunity())
			? tr::lng_community_removed_list_about
			: (_peer->isChat() || _peer->isMegagroup())
			? tr::lng_group_removed_list_about
			: tr::lng_channel_removed_list_about)(tr::now)
		: (delegate()->peerListFullRowsCount() > 0)
		? QString()
		: tr::lng_blocked_list_not_found(tr::now));
}

bool ParticipantsBoxController::feedMegagroupLastParticipants() {
	if ((_role != Role::Members && _role != Role::Profile)
		|| delegate()->peerListFullRowsCount() > 0) {
		return false;
	}
	const auto megagroup = _peer->asMegagroup();
	if (!megagroup || !megagroup->canViewMembers()) {
		return false;
	}
	const auto info = megagroup->mgInfo.get();
	//
	// channelFull and channels_channelParticipants members count desynced
	// so we almost always have LastParticipantsCountOutdated that is set
	// inside setMembersCount() and so we almost never use lastParticipants.
	//
	// => disable this check temporarily.
	//
	//if (info->lastParticipantsStatus
	//	!= MegagroupInfo::LastParticipantsUpToDate) {
	//	_channel->updateFull();
	//	return false;
	//}
	if (info->lastParticipants.empty()) {
		return false;
	}

	auto added = false;
	_additional.fillFromPeer();
	for (const auto &user : info->lastParticipants) {
		if (appendRow(user)) {
			added = true;
		}

		//
		// Don't count lastParticipants in _offset, because we don't know
		// their exact information (admin / creator / restricted), they
		// could simply be added from the last messages authors.
		//
		//++_offset;
	}
	resort();
	return added;
}

void ParticipantsBoxController::rowClicked(not_null<PeerListRow*> row) {
	const auto participant = row->peer();
	const auto user = participant->asUser();

	if (_stories && _stories->handleClick(participant)) {
		return;
	}

	if (_role == Role::Admins) {
		Assert(user != nullptr);
		showAdmin(user);
	} else if (_role == Role::Restricted
		&& (_peer->isChat() || _peer->isMegagroup())
		&& user) {
		showRestricted(user);
	} else if (_role == Role::Members
		&& user
		&& (_additional.adminRights(user).has_value()
			|| _additional.isCreator(user))
		&& _additional.canAddOrEditAdmin(user)) {
		showAdmin(user);
	} else if (_role == Role::Members
		&& user
		&& _additional.canRestrictParticipant(participant)) {
		showRestricted(user);
	} else {
		Assert(_navigation != nullptr);
		if (_role != Role::Profile) {
			_navigation->parentController()->show(PrepareShortInfoBox(
				participant,
				_navigation));
		} else {
			_navigation->showPeerInfo(participant);
		}
	}
}

void ParticipantsBoxController::rowRightActionClicked(
		not_null<PeerListRow*> row) {
	rowElementClicked(row, Row::kRemoveElement);
}

void ParticipantsBoxController::rowElementClicked(
		not_null<PeerListRow*> row,
		int element) {
	const auto participant = row->peer();
	const auto user = participant->asUser();
	const auto memberRow = static_cast<Row*>(row.get());
	if (element == Row::kTagElement) {
		if (!user) {
			return;
		}
		if (memberRow->type().canAddTag || memberRow->type().canEditTag) {
			const auto show = delegate()->peerListUiShow();
			const auto peer = _peer;
			const auto currentRank = _additional.memberRank(user);
			const auto isSelf = user->isSelf();
			show->show(Box(
				EditCustomRankBox,
				show,
				peer,
				user,
				currentRank,
				isSelf,
				crl::guard(this, [=](const QString &rank) {
					_additional.applyMemberRankLocally(user, rank);
					recomputeTypeFor(user);
					refreshRows();
				})));
		}
	} else if (element == Row::kRemoveElement) {
		if (_role == Role::Members || _role == Role::Profile) {
			kickParticipant(participant);
		} else if (_role == Role::Admins) {
			Assert(user != nullptr);
			removeAdmin(user);
		} else {
			removeKicked(row, participant);
		}
	}
}

base::unique_qptr<Ui::PopupMenu> ParticipantsBoxController::rowContextMenu(
		QWidget *parent,
		not_null<PeerListRow*> row) {
	const auto channel = _peer->asChannel();
	const auto participant = row->peer();
	const auto user = participant->asUser();
	auto result = base::make_unique_q<Ui::PopupMenu>(
		parent,
		st::popupMenuWithIcons);
	const auto addToEnd = gsl::finally([&] {
		const auto addInfoAction = [&](
				not_null<PeerData*> by,
				tr::phrase<lngtag_user, lngtag_date> phrase,
				TimeId since) {
			auto text = phrase(
				tr::now,
				lt_user,
				tr::bold(by->name()),
				lt_date,
				tr::bold(
					langDateTimeFull(base::unixtime::parse(since))),
				tr::marked);
			auto button = base::make_unique_q<Ui::Menu::MultilineAction>(
				result->menu(),
				result->st().menu,
				st::historyHasCustomEmoji,
				st::historyHasCustomEmojiPosition,
				std::move(text));
			if (const auto n = _navigation) {
				button->setActionTriggered([=] {
					n->parentController()->show(PrepareShortInfoBox(by, n));
				});
			}
			result->addSeparator();
			result->addAction(std::move(button));
		};

		if (const auto by = _additional.restrictedBy(participant)) {
			if (const auto since = _additional.restrictedSince(participant)) {
				addInfoAction(
					by,
					_additional.isKicked(participant)
						? tr::lng_rights_chat_banned_by
						: tr::lng_rights_chat_restricted_by,
					since);
			}
		} else if (user) {
			if (const auto by = _additional.adminPromotedBy(user)) {
				if (const auto since = _additional.adminPromotedSince(user)) {
					addInfoAction(by, tr::lng_rights_about_by, since);
				}
			}
		}
	});
	if (_navigation) {
		result->addAction(
			(participant->isUser()
				? tr::lng_context_view_profile
				: participant->isBroadcast()
				? tr::lng_context_view_channel
				: tr::lng_context_view_group)(tr::now),
			crl::guard(this, [=, this] {
				_navigation->parentController()->show(
					PrepareShortInfoBox(participant, _navigation));
			}),
			(participant->isUser()
				? &st::menuIconProfile
				: &st::menuIconInfo));
	}
	if (user && SupportsMemberTags(_peer)) {
		const auto isSelf = user->isSelf();
		const auto canEditSelf = isSelf
			&& !_peer->amRestricted(ChatRestriction::EditRank);
		const auto targetIsAdmin = _additional.adminRights(user).has_value()
			|| _additional.isCreator(user);
		const auto canEditTarget = !isSelf
			&& _peer->canManageRanks()
			&& (!targetIsAdmin || _additional.canEditAdmin(user));
		if (canEditSelf || canEditTarget) {
			const auto currentRank = _additional.memberRank(user);
			const auto show = delegate()->peerListUiShow();
			const auto peer = _peer;
			const auto actionText = canEditSelf
				? (currentRank.isEmpty()
					? tr::lng_context_add_my_tag(tr::now)
					: tr::lng_context_edit_my_tag(tr::now))
				: (currentRank.isEmpty()
					? tr::lng_context_add_member_tag(tr::now)
					: tr::lng_context_edit_member_tag(tr::now));
			const auto weak = base::make_weak(this);
			result->addAction(
				actionText,
				[=] {
					show->show(Box(
						EditCustomRankBox,
						show,
						peer,
						user,
						currentRank,
						canEditSelf,
						crl::guard(weak, [=](const QString &rank) {
							_additional.applyMemberRankLocally(user, rank);
							recomputeTypeFor(user);
							refreshRows();
						})));
				},
				(currentRank.isEmpty()
					? &st::menuIconTagAdd
					: &st::menuIconTagEdit));
		}
	}
	if (_role == Role::Kicked) {
		if (_peer->isMegagroup()
			&& _additional.canRestrictParticipant(participant)) {
			if (user && channel->canAddMembers()) {
				result->addAction(
					tr::lng_context_add_to_group(tr::now),
					crl::guard(this, [=] { unkickParticipant(user); }),
					&st::menuIconInvite);
			}
			result->addAction(
				tr::lng_profile_delete_removed(tr::now),
				crl::guard(this, [=] { removeKickedWithRow(participant); }),
				&st::menuIconDelete);
		}
		return result;
	}
	if (user && _additional.canAddOrEditAdmin(user)) {
		const auto isAdmin = _additional.isCreator(user)
			|| _additional.adminRights(user).has_value();
		result->addAction(
			(isAdmin
				? tr::lng_context_edit_permissions
				: tr::lng_context_promote_admin)(tr::now),
			crl::guard(this, [=] { showAdmin(user); }),
			(isAdmin
				? &st::menuIconAdmin
				: &st::menuIconPromote));
	}
	if (user && _additional.canRestrictParticipant(participant)) {
		const auto canRestrictWithoutKick = [&] {
			if (const auto chat = _peer->asChat()) {
				return chat->amCreator();
			}
			return _peer->isMegagroup() && !_peer->isGigagroup();
		}();
		if (canRestrictWithoutKick) {
			result->addAction(
				tr::lng_context_restrict_user(tr::now),
				crl::guard(this, [=] { showRestricted(user); }),
				&st::menuIconPermissions);
		}
	}
	if (user && _additional.canRemoveParticipant(participant)) {
		if (!_additional.isKicked(participant)) {
			const auto isGroup = _peer->isChat() || _peer->isMegagroup();
			result->addAction(
				(isGroup
					? tr::lng_context_remove_from_group
					: tr::lng_profile_kick)(tr::now),
				crl::guard(this, [=] { kickParticipant(user); }),
				&st::menuIconRemove);
		}
	}
	return result;
}

void ParticipantsBoxController::showAdmin(not_null<UserData*> user) {
	const auto adminRights = _additional.adminRights(user);
	const auto currentRights = adminRights.value_or(ChatAdminRightsInfo());
	auto box = Box<EditAdminBox>(
		_peer,
		user,
		currentRights,
		_additional.memberRank(user),
		_additional.adminPromotedSince(user),
		_additional.adminPromotedBy(user));
	if (_additional.canAddOrEditAdmin(user)) {
		const auto done = crl::guard(this, [=](
				ChatAdminRightsInfo newRights,
				const std::optional<QString> &rank) {
			editAdminDone(user, newRights, rank);
		});
		const auto fail = crl::guard(this, [=] {
			if (_editParticipantBox) {
				_editParticipantBox->closeBox();
			}
		});
		const auto show = delegate()->peerListUiShow();
		box->setSaveCallback(
			SaveAdminCallback(show, _peer, user, done, fail));
	}
	_editParticipantBox = showBox(std::move(box));
}

void ParticipantsBoxController::editAdminDone(
		not_null<UserData*> user,
		ChatAdminRightsInfo rights,
		const std::optional<QString> &rank) {
	_addBox = nullptr;
	if (_editParticipantBox) {
		_editParticipantBox->closeBox();
	}

	const auto effectiveRank = rank.value_or(
		_additional.memberRank(user));
	_additional.applyAdminLocally(user, rights, effectiveRank);
	recomputeTypeFor(user);
	refreshRows();

	const auto flags = rights.flags;
	user->session().changes().chatAdminChanged(_peer, user, flags, effectiveRank);
}

void ParticipantsBoxController::showRestricted(not_null<UserData*> user) {
	const auto restrictedRights = _additional.restrictedRights(user);
	const auto currentRights = restrictedRights
		? *restrictedRights
		: ChatRestrictionsInfo();
	const auto hasAdminRights = _additional.adminRights(user).has_value();
	auto box = Box<EditRestrictedBox>(
		_peer,
		user,
		hasAdminRights,
		currentRights,
		_additional.memberRank(user),
		_additional.restrictedBy(user),
		_additional.restrictedSince(user));
	if (_additional.canRestrictParticipant(user)) {
		const auto done = crl::guard(this, [=](
				ChatRestrictionsInfo newRights) {
			editRestrictedDone(user, newRights);
		});
		const auto fail = crl::guard(this, [=] {
			if (_editParticipantBox) {
				_editParticipantBox->closeBox();
			}
		});
		const auto show = delegate()->peerListUiShow();
		box->setSaveCallback(
			SaveRestrictedCallback(show, _peer, user, done, fail));
	}
	_editParticipantBox = showBox(std::move(box));
}

void ParticipantsBoxController::editRestrictedDone(
		not_null<PeerData*> participant,
		ChatRestrictionsInfo rights) {
	_addBox = nullptr;
	if (_editParticipantBox) {
		_editParticipantBox->closeBox();
	}

	_additional.applyBannedLocally(participant, rights);
	if (!rights.flags) {
		if (_role == Role::Kicked || _role == Role::Restricted) {
			removeRow(participant);
		}
	} else {
		const auto kicked = rights.flags & ChatRestriction::ViewMessages;
		if (kicked) {
			if (_role == Role::Kicked) {
				prependRow(participant);
			} else if (_role == Role::Admins
				|| _role == Role::Restricted
				|| _role == Role::Members) {
				removeRow(participant);
			}
		} else {
			if (_role == Role::Restricted) {
				prependRow(participant);
			} else if (_role == Role::Kicked
				|| _role == Role::Admins) {
				removeRow(participant);
			}
		}
	}
	recomputeTypeFor(participant);
	refreshRows();
}

void ParticipantsBoxController::kickParticipant(not_null<PeerData*> participant) {
	const auto user = participant->asUser();
	const auto kickFrom = _peer;
	const auto restrictedRights = _additional.restrictedRights(participant);
	const auto removeLocal = crl::guard(this, [=] {
		const auto id = participant->id;
		if (const auto row = delegate()->peerListFindRow(id.value)) {
			delegate()->peerListRemoveRow(row);
			refreshRows();
		}
	});
	const auto kick = [=] {
		const auto currentRights = restrictedRights
			? *restrictedRights
			: ChatRestrictionsInfo();
		removeLocal();
		auto &session = kickFrom->session();
		if (const auto chat = kickFrom->asChat()) {
			session.api().chatParticipants().kick(chat, participant);
		} else if (const auto channel = kickFrom->asChannel()) {
			session.api().chatParticipants().kick(
				channel,
				participant,
				currentRights);
		}
	};

	if (user && user->isInaccessible()) {
		return kick();
	}
	const auto text = ((_peer->isChat() || _peer->isMegagroup())
		? tr::lng_profile_sure_kick
		: tr::lng_profile_sure_kick_channel)(
			tr::now,
			lt_user,
			user ? user->firstName : participant->name());
	showBox(
		Ui::MakeConfirmBox({
			.text = text,
			.confirmed = [=](Fn<void()> close) { kick(); close(); },
			.confirmText = tr::lng_box_remove(),
		}));
}

void ParticipantsBoxController::unkickParticipant(not_null<UserData*> user) {
	_editBox = nullptr;
	if (const auto row = delegate()->peerListFindRow(user->id.value)) {
		delegate()->peerListRemoveRow(row);
		refreshRows();
	}
	const auto show = delegate()->peerListUiShow();
	_peer->session().api().chatParticipants().add(show, _peer, { 1, user });
}

void ParticipantsBoxController::removeAdmin(not_null<UserData*> user) {
	_editBox = showBox(
		Ui::MakeConfirmBox({
			.text = tr::lng_profile_sure_remove_admin(
				tr::now,
				lt_user,
				user->firstName),
			.confirmed = crl::guard(this, [=] { removeAdminSure(user); }),
			.confirmText = tr::lng_box_remove(),
		}));
}

void ParticipantsBoxController::removeAdminSure(not_null<UserData*> user) {
	_editBox = nullptr;

	if (const auto chat = _peer->asChat()) {
		const auto show = delegate()->peerListUiShow();
		SaveChatAdmin(show, chat, user, false, crl::guard(this, [=] {
			editAdminDone(user, {}, {});
		}), nullptr);
	} else if (const auto channel = _peer->asChannel()) {
		const auto adminRights = _additional.adminRights(user);
		if (!adminRights) {
			return;
		}
		const auto show = delegate()->peerListUiShow();
		RemoveAdmin(show, channel, user, *adminRights, crl::guard(this, [=] {
			editAdminDone(user, {}, {});
		}), nullptr);
	}
}

void ParticipantsBoxController::removeKickedWithRow(
		not_null<PeerData*> participant) {
	if (const auto row = delegate()->peerListFindRow(participant->id.value)) {
		removeKicked(row, participant);
	} else {
		removeKicked(participant);
	}
}
void ParticipantsBoxController::removeKicked(
		not_null<PeerData*> participant) {
	if (const auto channel = _peer->asChannel()) {
		channel->session().api().chatParticipants().unblock(
			channel,
			participant);
	}
}

void ParticipantsBoxController::removeKicked(
		not_null<PeerListRow*> row,
		not_null<PeerData*> participant) {
	delegate()->peerListRemoveRow(row);
	if (_role != Role::Kicked
		&& !delegate()->peerListFullRowsCount()) {
		setDescriptionText(tr::lng_blocked_list_not_found(tr::now));
	}
	refreshRows();
	removeKicked(participant);
}

bool ParticipantsBoxController::appendRow(not_null<PeerData*> participant) {
	if (delegate()->peerListFindRow(participant->id.value)) {
		recomputeTypeFor(participant);
		return false;
	} else if (auto row = createRow(participant)) {
		const auto raw = row.get();
		delegate()->peerListAppendRow(std::move(row));
		if (_stories) {
			_stories->process(raw);
		}
		if (_role != Role::Kicked) {
			setDescriptionText(QString());
		}
		return true;
	}
	return false;
}

bool ParticipantsBoxController::prependRow(not_null<PeerData*> participant) {
	if (const auto row = delegate()->peerListFindRow(participant->id.value)) {
		recomputeTypeFor(participant);
		refreshCustomStatus(row);
		if (_role == Role::Admins) {
			// Perhaps we've added a new admin from search.
			delegate()->peerListPrependRowFromSearchResult(row);
			if (_stories) {
				_stories->process(row);
			}
		}
		return false;
	} else if (auto row = createRow(participant)) {
		const auto raw = row.get();
		delegate()->peerListPrependRow(std::move(row));
		if (_stories) {
			_stories->process(raw);
		}
		if (_role != Role::Kicked) {
			setDescriptionText(QString());
		}
		return true;
	}
	return false;
}

bool ParticipantsBoxController::removeRow(not_null<PeerData*> participant) {
	if (auto row = delegate()->peerListFindRow(participant->id.value)) {
		if (_role == Role::Admins) {
			// Perhaps we are removing an admin from search results.
			row->setCustomStatus(tr::lng_channel_admin_status_not_admin(tr::now));
			delegate()->peerListConvertRowToSearchResult(row);
		} else {
			delegate()->peerListRemoveRow(row);
		}
		if (_role != Role::Kicked
			&& !delegate()->peerListFullRowsCount()) {
			setDescriptionText(tr::lng_blocked_list_not_found(tr::now));
		}
		return true;
	}
	return false;
}

std::unique_ptr<PeerListRow> ParticipantsBoxController::createRow(
		not_null<PeerData*> participant) const {
	if (_role == Role::Profile) {
		Assert(participant->asUser() != nullptr);
	}
	auto row = std::make_unique<Row>(participant, computeType(participant));
	refreshCustomStatus(row.get());
	if (const auto user = participant->asUser()) {
		if ((_role == Role::Members || _role == Role::Profile)
				&& user->isBot()) {
			const auto seesAllMessages =
				(user->botInfo->readsAllHistory
					|| _additional.adminRights(user).has_value());
			row->setCustomStatus(seesAllMessages
				? tr::lng_status_bot_reads_all(tr::now)
				: tr::lng_status_bot_not_reads_all(tr::now));
		}
	}
	const auto raw = row.get();
	row->setRefreshCallback(crl::guard(this, [=] {
		delegate()->peerListUpdateRow(raw);
	}));
	return row;
}

auto ParticipantsBoxController::computeType(
		not_null<PeerData*> participant) const -> Type {
	const auto user = participant->asUser();
	auto result = Type{
		.chatStyle = _chatStyle.get(),
		.circleCache = &_pillCircleCache,
	};
	result.rights = (user && _additional.isCreator(user))
		? Rights::Creator
		: (user && _additional.adminRights(user).has_value())
		? Rights::Admin
		: Rights::Normal;

	if (user) {
		result.rank = _additional.memberRank(user);
	}

	const auto chat = _peer->asChat();
	const auto channel = _peer->asChannel();

	switch (_role) {
	case Role::Profile: {
		if (user
			&& (chat
				? chat->canBanMembers()
				: (channel && channel->canBanMembers()))
			&& !_additional.isCreator(user)
			&& (!_additional.adminRights(user)
				|| _additional.canEditAdmin(user))) {
			result.canRemove = true;
			result.removeText = tr::lng_profile_kick(tr::now);
		} else if (_additional.canRemoveParticipant(participant)
			&& user
			&& user->isInaccessible()) {
			result.canRemove = true;
			result.rank = QString();
			result.removeText = tr::lng_profile_delete_removed(tr::now);
		}
	} break;
	case Role::Members: {
		if (user
			&& (chat
				? chat->canBanMembers()
				: channel->canBanMembers())
			&& !_additional.isCreator(user)
			&& (!_additional.adminRights(user)
				|| _additional.canEditAdmin(user))) {
			result.canRemove = true;
			result.removeText = tr::lng_profile_kick(tr::now);
		}
	} break;
	case Role::Admins: {
		if (user
			&& !_additional.isCreator(user)
			&& _additional.adminRights(user).has_value()
			&& _additional.canEditAdmin(user)) {
			result.canRemove = true;
			result.removeText = tr::lng_profile_kick(tr::now);
		}
	} break;
	case Role::Restricted:
	case Role::Kicked: {
		if (_additional.canRestrictParticipant(participant)) {
			result.canRemove = true;
			result.removeText = tr::lng_profile_delete_removed(tr::now);
		}
	} break;
	}

	if (user && SupportsMemberTags(_peer)) {
		const auto isSelf = user->isSelf();
		const auto canEditSelf = isSelf
			&& !_peer->amRestricted(ChatRestriction::EditRank);
		const auto targetIsAdmin =
			_additional.adminRights(user).has_value()
			|| _additional.isCreator(user);
		const auto canEditTarget = !isSelf
			&& _peer->canManageRanks()
			&& (!targetIsAdmin || _additional.canEditAdmin(user));
		if (canEditSelf || canEditTarget) {
			result.canEditTag = true;
		}
		if (isSelf
			&& result.rank.isEmpty()
			&& !result.canRemove
			&& result.rights == Rights::Normal
			&& canEditSelf) {
			result.canAddTag = true;
		}
	}

	return result;
}

void ParticipantsBoxController::recomputeTypeFor(
		not_null<PeerData*> participant) {
	const auto row = delegate()->peerListFindRow(participant->id.value);
	if (row) {
		static_cast<Row*>(row)->setType(computeType(participant));
		delegate()->peerListUpdateRow(row);
	}
}

QString ParticipantsBoxController::accessibilityName() const {
	switch (_role) {
	case Role::Profile:
	case Role::Members: {
		if (_role == Role::Profile) {
			if (const auto channel = _peer->asChannel()) {
				if (channel->isMegagroup() && !channel->canViewMembers()) {
					return tr::lng_channel_admins(tr::now);
				}
			}
		}
		return ((_peer->isChannel() && !_peer->isMegagroup())
			? tr::lng_profile_subscribers_section(tr::now)
			: tr::lng_profile_participants_section(tr::now));
	}
	case Role::Admins: return tr::lng_channel_admins(tr::now);
	case Role::Restricted: return tr::lng_exceptions_list_title(tr::now);
	case Role::Kicked: return tr::lng_removed_list_title(tr::now);
	}
	return PeerListController::accessibilityName();
}

void ParticipantsBoxController::refreshCustomStatus(
		not_null<PeerListRow*> row) const {
	const auto participant = row->peer();
	const auto user = participant->asUser();
	if (_role == Role::Admins) {
		Assert(user != nullptr);
		if (const auto by = _additional.adminPromotedBy(user)) {
			row->setCustomStatus(tr::lng_channel_admin_status_promoted_by(
				tr::now,
				lt_user,
				by->name()));
		} else {
			if (_additional.isCreator(user)) {
				row->setCustomStatus(
					tr::lng_channel_admin_status_creator(tr::now));
			} else {
				row->setCustomStatus(
					tr::lng_channel_admin_status_not_admin(tr::now));
			}
		}
	} else if (_role == Role::Kicked || _role == Role::Restricted) {
		const auto by = _additional.restrictedBy(participant);
		row->setCustomStatus((_role == Role::Kicked
			? tr::lng_channel_banned_status_removed_by
			: tr::lng_channel_banned_status_restricted_by)(
				tr::now,
				lt_user,
				by ? by->name() : "Unknown"));
	}
}

void ParticipantsBoxController::subscribeToMigration() {
	const auto chat = _peer->asChat();
	if (!chat) {
		return;
	}
	SubscribeToMigration(
		chat,
		lifetime(),
		[=](not_null<ChannelData*> channel) { migrate(chat, channel); });
}

void ParticipantsBoxController::migrate(
		not_null<ChatData*> chat,
		not_null<ChannelData*> channel) {
	_peer = channel;
	_additional.migrate(chat, channel);
	subscribeToCreatorChange(channel);
}

void ParticipantsBoxController::subscribeToCreatorChange(
		not_null<ChannelData*> channel) {
	const auto isCreator = channel->amCreator();
	channel->flagsValue(
	) | rpl::filter([](const ChannelData::Flags::Change &change) {
		return (change.diff & ChannelDataFlag::Creator);
	}) | rpl::filter([=] {
		return (isCreator != channel->amCreator());
	}) | rpl::on_next([=] {
		if (channel->isBroadcast()) {
			fullListRefresh();
			return;
		}
		const auto weak = base::make_weak(this);
		const auto api = &channel->session().api();
		api->request(MTPchannels_GetParticipants(
			channel->inputChannel(),
			MTP_channelParticipantsRecent(),
			MTP_int(0), // offset
			MTP_int(channel->session().serverConfig().chatSizeMax),
			MTP_long(0) // hash
		)).done([=](const MTPchannels_ChannelParticipants &result) {
			if (channel->amCreator()) {
				channel->mgInfo->creator = channel->session().user().get();
			}
			channel->mgInfo->lastAdmins.clear();
			channel->mgInfo->lastRestricted.clear();
			channel->mgInfo->lastParticipants.clear();

			result.match([&](const MTPDchannels_channelParticipants &data) {
				Api::ChatParticipants::ParseRecent(channel, data);
			}, [](const MTPDchannels_channelParticipantsNotModified &) {
			});

			if (weak) {
				fullListRefresh();
			}
		}).send();
	}, lifetime());
}

void ParticipantsBoxController::fullListRefresh() {
	_additional = ParticipantsAdditionalData(_peer, _role);

	while (const auto count = delegate()->peerListFullRowsCount()) {
		delegate()->peerListRemoveRow(
			delegate()->peerListRowAt(count - 1));
	}
	loadMoreRows();
	refreshRows();
}

void ParticipantsBoxController::refreshRows() {
	_fullCountValue = delegate()->peerListFullRowsCount();
	delegate()->peerListRefreshRows();
}

int ParticipantsBoxController::memberRoleTier(
		not_null<PeerData*> peer) const {
	const auto user = peer->asUser();
	if (user && _additional.isCreator(user)) {
		return 0;
	} else if (user && user->isBot()) {
		return 2;
	} else if (user && _additional.adminRights(user).has_value()) {
		return 1;
	}
	return 3;
}

void ParticipantsBoxController::sortByRoleAndName() {
	delegate()->peerListSortRows([&](
			const PeerListRow &a,
			const PeerListRow &b) {
		const auto tierA = memberRoleTier(a.peer());
		const auto tierB = memberRoleTier(b.peer());
		return (tierA != tierB)
			? (tierA < tierB)
			: (a.peer()->name().compare(
				b.peer()->name(),
				Qt::CaseInsensitive) < 0);
	});
}

void ParticipantsBoxController::applyRoleSectionHeaders() {
	const auto count = delegate()->peerListFullRowsCount();
	for (auto i = 0; i != count; ++i) {
		const auto row = delegate()->peerListRowAt(i);
		row->setSection([&] {
			switch (memberRoleTier(row->peer())) {
			case 0: return tr::lng_channel_admin_status_creator(tr::now);
			case 1: return tr::lng_channel_admins(tr::now);
			case 2: return tr::lng_filters_type_bots(tr::now);
			}
			return tr::lng_profile_participants_section(tr::now);
		}());
	}
}

void ParticipantsBoxController::preloadAdmins() {
	if (_adminsPreloaded
		|| _adminsRequestId
		|| !_groupByRole.current()
		|| (_role != Role::Profile && _role != Role::Members)) {
		return;
	}
	const auto channel = _peer->asChannel();
	if (!channel || !channel->canViewAdmins()) {
		return;
	}
	const auto offset = 0;
	const auto participantsHash = uint64(0);
	_adminsRequestId = _api.request(MTPchannels_GetParticipants(
		channel->inputChannel(),
		MTP_channelParticipantsAdmins(),
		MTP_int(offset),
		MTP_int(channel->session().serverConfig().chatSizeMax),
		MTP_long(participantsHash)
	)).done([=](const MTPchannels_ChannelParticipants &result) {
		_adminsRequestId = 0;
		_adminsPreloaded = true;
		result.match([&](const MTPDchannels_channelParticipants &data) {
			const auto &[availableCount, list]
				= Api::ChatParticipants::Parse(channel, data);
			for (const auto &data : list) {
				if (const auto participant = _additional.applyParticipant(
						data)) {
					appendRow(participant);
				}
			}
		}, [](const MTPDchannels_channelParticipantsNotModified &) {
			LOG(("API Error: "
				"channels.channelParticipantsNotModified received!"));
		});
		resort();
		refreshRows();
	}).fail([=] {
		_adminsRequestId = 0;
	}).send();
}

void ParticipantsBoxController::resort() {
	if (_groupByRole.current()) {
		if (_onlineSorter) {
			_onlineSorter->setSortingEnabled(false);
			_onlineSorter->sort();
		}
		sortByRoleAndName();
		applyRoleSectionHeaders();
		delegate()->peerListSetShowSectionHeaders(true);
		delegate()->peerListRefreshRows();
	} else {
		delegate()->peerListSetShowSectionHeaders(false);
		if (_onlineSorter) {
			_onlineSorter->setSortingEnabled(true);
			_onlineSorter->sort();
		}
	}
}

void ParticipantsBoxController::setGroupByRole(bool grouped) {
	if (_groupByRole.current() == grouped) {
		return;
	}
	_groupByRole = grouped;
	preloadAdmins();
	resort();
}

rpl::producer<bool> ParticipantsBoxController::groupByRoleValue() const {
	return _groupByRole.value();
}

auto ParticipantsBoxController::groupByRoleAvailableValue() const
-> rpl::producer<bool> {
	if (_peer->isMegagroup()) {
		return Info::Profile::CanViewParticipantsValue(_peer->asMegagroup());
	}
	return rpl::single(true);
}

ParticipantsBoxSearchController::ParticipantsBoxSearchController(
	not_null<ChannelData*> channel,
	Role role,
	not_null<ParticipantsAdditionalData*> additional)
: _channel(channel)
, _role(role)
, _additional(additional)
, _api(&_channel->session().mtp()) {
	_timer.setCallback([=] { searchOnServer(); });
}

void ParticipantsBoxSearchController::searchQuery(const QString &query) {
	if (_query != query) {
		_query = query;
		_offset = 0;
		_requestId = 0;
		_allLoaded = false;
		if (!_query.isEmpty() && !searchInCache()) {
			_timer.callOnce(AutoSearchTimeout);
		} else {
			_timer.cancel();
		}
	}
}

auto ParticipantsBoxSearchController::saveState() const
-> std::unique_ptr<SavedStateBase> {
	auto result = std::make_unique<SavedState>();
	result->query = _query;
	result->offset = _offset;
	result->allLoaded = _allLoaded;
	result->wasLoading = (_requestId != 0);
	return result;
}

void ParticipantsBoxSearchController::restoreState(
		std::unique_ptr<SavedStateBase> state) {
	if (auto my = dynamic_cast<SavedState*>(state.get())) {
		if (auto requestId = base::take(_requestId)) {
			_api.request(requestId).cancel();
		}
		_cache.clear();
		_queries.clear();

		_allLoaded = my->allLoaded;
		_offset = my->offset;
		_query = my->query;
		_timer.cancel();
		_requestId = 0;
		if (my->wasLoading) {
			searchOnServer();
		}
	}
}

void ParticipantsBoxSearchController::searchOnServer() {
	Expects(!_query.isEmpty());

	loadMoreRows();
}

bool ParticipantsBoxSearchController::isLoading() {
	return _timer.isActive() || _requestId;
}

bool ParticipantsBoxSearchController::searchInCache() {
	const auto i = _cache.find(_query);
	if (i != _cache.cend()) {
		_requestId = 0;
		searchDone(
			_requestId,
			i->second.result,
			i->second.requestedCount);
		return true;
	}
	return false;
}

bool ParticipantsBoxSearchController::loadMoreRows() {
	if (_query.isEmpty()) {
		return false;
	}
	if (_allLoaded || isLoading()) {
		return true;
	}
	auto filter = [&] {
		switch (_role) {
		case Role::Admins: // Search for members, appoint as admin on found.
		case Role::Profile:
		case Role::Members:
			return MTP_channelParticipantsSearch(MTP_string(_query));
		case Role::Restricted:
			return MTP_channelParticipantsBanned(MTP_string(_query));
		case Role::Kicked:
			return MTP_channelParticipantsKicked(MTP_string(_query));
		}
		Unexpected("Role in ParticipantsBoxSearchController.");
	}();

	// For search we request a lot of rows from the first query.
	// (because we've waited for search request by timer already,
	// so we don't expect it to be fast, but we want to fill cache).
	const auto perPage = kParticipantsPerPage;
	const auto participantsHash = uint64(0);

	_requestId = _api.request(MTPchannels_GetParticipants(
		_channel->inputChannel(),
		filter,
		MTP_int(_offset),
		MTP_int(perPage),
		MTP_long(participantsHash)
	)).done([=](
			const MTPchannels_ChannelParticipants &result,
			mtpRequestId requestId) {
		searchDone(requestId, result, perPage);
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if (_requestId == requestId) {
			_requestId = 0;
			_allLoaded = true;
			delegate()->peerListSearchRefreshRows();
		}
	}).send();

	auto entry = Query();
	entry.text = _query;
	entry.offset = _offset;
	_queries.emplace(_requestId, entry);
	return true;
}

void ParticipantsBoxSearchController::searchDone(
		mtpRequestId requestId,
		const MTPchannels_ChannelParticipants &result,
		int requestedCount) {
	auto query = _query;
	if (requestId) {
		const auto addToCache = [&](auto&&...) {
			auto it = _queries.find(requestId);
			if (it != _queries.cend()) {
				query = it->second.text;
				if (it->second.offset == 0) {
					auto &entry = _cache[query];
					entry.result = result;
					entry.requestedCount = requestedCount;
				}
				_queries.erase(it);
			}
		};
		result.match([&](const MTPDchannels_channelParticipants &data) {
			Api::ChatParticipants::Parse(_channel, data);
			addToCache();
		}, [&](const MTPDchannels_channelParticipantsNotModified &) {
			LOG(("API Error: "
				"channels.channelParticipantsNotModified received!"));
		});
	}
	if (_requestId != requestId) {
		return;
	}

	_requestId = 0;
	result.match([&](const MTPDchannels_channelParticipants &data) {
		const auto &list = data.vparticipants().v;
		if (list.size() < requestedCount) {
			// We want cache to have full information about a query with
			// small results count (that we don't need the second request).
			// So we don't wait for empty list unlike the non-search case.
			_allLoaded = true;
		}
		const auto overrideRole = (_role == Role::Admins)
			? Role::Members
			: _role;
		for (const auto &data : list) {
			const auto user = _additional->applyParticipant(
				Api::ChatParticipant(data, _channel),
				overrideRole);
			if (user) {
				delegate()->peerListSearchAddRow(user);
			}
		}
		_offset += list.size();
	}, [&](const MTPDchannels_channelParticipantsNotModified &) {
		_allLoaded = true;
	});

	delegate()->peerListSearchRefreshRows();
}

void EditCustomRankBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer,
		not_null<UserData*> user,
		const QString &currentRank,
		bool isSelf,
		Fn<void(QString rank)> onSaved) {
	struct State {
		bool saving = false;
	};
	const auto state = box->lifetime().make_state<State>();

	box->setTitle(tr::lng_rights_edit_tag_title());

	const auto role = LookupBadgeRole(peer, user);
	const auto control = box->addRow(
		object_ptr<EditTagControl>(
			box,
			&peer->session(),
			user,
			currentRank,
			role),
		style::margins());
	Ui::AddSkip(box->verticalLayout());
	Ui::AddDividerText(
		box->verticalLayout(),
		(isSelf
			? tr::lng_rights_tag_about_self()
			: tr::lng_rights_tag_about(
				lt_name,
				rpl::single(user->shortName()))));
	const auto field = control->field();

	box->setFocusCallback([=] { field->setFocusFast(); });

	const auto close = crl::guard(box, [=] { box->closeBox(); });
	const auto save = [=] {
		if (state->saving) {
			return;
		}
		state->saving = true;
		const auto rank = control->currentRank();
		SaveMemberRank(
			show,
			peer,
			user,
			rank,
			[=] {
				if (onSaved) {
					onSaved(rank);
				}
				close();
			},
			crl::guard(box, [=] { state->saving = false; }));
	};
	field->submits(
	) | rpl::on_next([=] { save(); }, field->lifetime());
	box->addButton(tr::lng_settings_save(), save);
	box->addButton(tr::lng_cancel(), close);
}
