/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_updates.h"

#include "api/api_agent_providers.h"
#include "api/api_ai_compose_styles.h"
#include "api/api_authorizations.h"
#include "api/api_chat_participants.h"
#include "api/api_filter_updates.h"
#include "api/api_global_privacy.h"
#include "api/api_news_feed.h"
#include "api/api_news_settings.h"
#include "api/api_ringtones.h"
#include "api/api_text_entities.h"
#include "api/api_transcribes.h"
#include "api/api_unread_things.h"
#include "api/api_user_names.h"
#include "api/api_user_privacy.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "calls/calls_instance.h"
#include "chat_helpers/emoji_interactions.h"
#include "chat_helpers/stickers_dice_pack.h"
#include "core/application.h"
#include "data/business/data_business_chatbots.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/credits.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/gift_auctions.h"
#include "data/components/promo_suggestions.h"
#include "data/components/scheduled_messages.h"
#include "data/components/top_peers.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_stickers.h"
#include "data/data_ai_compose_tones.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_cloud_themes.h"
#include "data/data_drafts.h"
#include "data/data_emoji_statuses.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_group_call.h"
#include "data/data_histories.h"
#include "data/data_message_reactions.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_send_action.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "history/history_streamed_drafts.h"
#include "history/history_unread_things.h"
#include "inline_bots/bot_attach_web_view.h"
#include "iv/editor/iv_editor_session.h"
#include "lang/lang_cloud_manager.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"
#include "mtproto/mtproto_config.h"
#include "mtproto/mtproto_dc_options.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_jobs.h"
#include "storage/storage_account.h"
#include "storage/storage_facade.h"
#include "storage/storage_shared_media.h"
#include "storage/storage_user_photos.h"
#include "tgw/tgw_state.h"
#include "tgw/tgw_storage.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/format_values.h" // Ui::FormatPhone
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_transfer_messages.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

namespace Api {
namespace {

constexpr auto kChannelGetDifferenceLimit = 100;

// 1s wait after show channel history before sending getChannelDifference.
constexpr auto kWaitForChannelGetDifference = crl::time(1000);

// If nothing is received in 1 min we ping.
constexpr auto kNoUpdatesTimeout = 60 * 1000;

// If nothing is received in 1 min when was a sleepmode we ping.
constexpr auto kNoUpdatesAfterSleepTimeout = 60 * crl::time(1000);

[[nodiscard]] bool PeerDataIsLoaded(
		not_null<Data::Session*> owner,
		PeerId peerId) {
	return !peerId || owner->peerLoaded(peerId);
}

[[nodiscard]] bool MentionUsersDataIsLoaded(
		not_null<Data::Session*> owner,
		const MTPVector<MTPMessageEntity> &entities) {
	for (const auto &entity : entities.v) {
		auto loaded = true;
		entity.match([&](const MTPDmessageEntityMentionName &data) {
			loaded = owner->userLoaded(data.vuser_id());
		}, [&](const MTPDinputMessageEntityMentionName &data) {
			data.vuser_id().match([&](const MTPDinputUser &data) {
				loaded = owner->userLoaded(data.vuser_id());
			}, [](const auto &) {
			});
		}, [](const auto &) {
		});
		if (!loaded) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool ForwardedInfoDataIsLoaded(
		not_null<Data::Session*> owner,
		const MTPMessageFwdHeader &header) {
	return header.match([&](const MTPDmessageFwdHeader &data) {
		return (!data.vfrom_id()
				|| PeerDataIsLoaded(owner, peerFromMTP(*data.vfrom_id())))
			&& (!data.vsaved_from_peer()
				|| PeerDataIsLoaded(owner, peerFromMTP(*data.vsaved_from_peer())))
			&& (!data.vsaved_from_id()
				|| PeerDataIsLoaded(owner, peerFromMTP(*data.vsaved_from_id())));
	});
}

[[nodiscard]] bool ReplyDataIsLoaded(
		not_null<Data::Session*> owner,
		const MTPMessageReplyHeader &header) {
	return header.match([&](const MTPDmessageReplyHeader &data) {
		return (!data.vreply_to_peer_id()
				|| PeerDataIsLoaded(owner, peerFromMTP(*data.vreply_to_peer_id())))
			&& (!data.vreply_from()
				|| ForwardedInfoDataIsLoaded(owner, *data.vreply_from()))
			&& (!data.vquote_entities()
				|| MentionUsersDataIsLoaded(owner, *data.vquote_entities()));
	}, [&](const MTPDmessageReplyStoryHeader &data) {
		return PeerDataIsLoaded(owner, peerFromMTP(data.vpeer()));
	});
}

[[nodiscard]] bool DataIsLoaded(
		not_null<Data::Session*> owner,
		const MTPDupdateShortMessage &data) {
	return owner->userLoaded(data.vuser_id())
		&& (!data.vfwd_from()
			|| ForwardedInfoDataIsLoaded(owner, *data.vfwd_from()))
		&& (!data.vvia_bot_id()
			|| owner->userLoaded(*data.vvia_bot_id()))
		&& (!data.vreply_to()
			|| ReplyDataIsLoaded(owner, *data.vreply_to()))
		&& (!data.ventities()
			|| MentionUsersDataIsLoaded(owner, *data.ventities()));
}

[[nodiscard]] bool DataIsLoaded(
		not_null<Data::Session*> owner,
		const MTPDupdateShortChatMessage &data) {
	return owner->chatLoaded(data.vchat_id())
		&& owner->userLoaded(data.vfrom_id())
		&& (!data.vfwd_from()
			|| ForwardedInfoDataIsLoaded(owner, *data.vfwd_from()))
		&& (!data.vvia_bot_id()
			|| owner->userLoaded(*data.vvia_bot_id()))
		&& (!data.vreply_to()
			|| ReplyDataIsLoaded(owner, *data.vreply_to()))
		&& (!data.ventities()
			|| MentionUsersDataIsLoaded(owner, *data.ventities()));
}

void ProcessScheduledMessageWithElapsedTime(
		not_null<Main::Session*> session,
		bool needToAdd,
		const MTPDmessage &data) {
	if (needToAdd && !data.is_from_scheduled()) {
		// If we still need to add a new message,
		// we should first check if this message is in
		// the list of scheduled messages.
		// This is necessary to correctly update the file reference.
		// Note that when a message is scheduled until online
		// while the recipient is already online, the server sends
		// an ordinary new message with skipped "from_scheduled" flag.
		session->scheduledMessages().checkEntitiesAndUpdate(data);
	}
}

bool IsForceLogoutNotification(const MTPDupdateServiceNotification &data) {
	return qs(data.vtype()).startsWith(u"AUTH_KEY_DROP_"_q);
}

bool HasForceLogoutNotification(const MTPUpdates &updates) {
	const auto checkUpdate = [](const MTPUpdate &update) {
		if (update.type() != mtpc_updateServiceNotification) {
			return false;
		}
		return IsForceLogoutNotification(
			update.c_updateServiceNotification());
	};
	const auto checkVector = [&](const MTPVector<MTPUpdate> &list) {
		for (const auto &update : list.v) {
			if (checkUpdate(update)) {
				return true;
			}
		}
		return false;
	};
	switch (updates.type()) {
	case mtpc_updates:
		return checkVector(updates.c_updates().vupdates());
	case mtpc_updatesCombined:
		return checkVector(updates.c_updatesCombined().vupdates());
	case mtpc_updateShort:
		return checkUpdate(updates.c_updateShort().vupdate());
	}
	return false;
}

[[nodiscard]] const MTPMessage *ProcessTopMessageReply(
		not_null<Data::Session*> owner,
		const MTPmessages_Messages &result,
		PeerId peerId,
		MsgId id) {
	return result.match([](const MTPDmessages_messagesNotModified &)
	-> const MTPMessage* {
		return nullptr;
	}, [&](const auto &data) -> const MTPMessage* {
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		for (const auto &message : data.vmessages().v) {
			if ((message.type() != mtpc_messageEmpty)
				&& (IdFromMessage(message) == id)
				&& (PeerFromMessage(message) == peerId)) {
				return &message;
			}
		}
		return nullptr;
	});
}

} // namespace

Updates::Updates(not_null<Main::Session*> session)
: _session(session)
, _noUpdatesTimer([=] { sendPing(); })
, _onlineTimer([=] { updateOnline(); })
, _ptsWaiter(this)
, _byPtsTimer([=] { getDifferenceByPts(); })
, _bySeqTimer([=] { getDifference(); })
, _byMinChannelTimer([=] { getDifference(); })
, _failDifferenceTimer([=] { getDifferenceAfterFail(); })
, _idleFinishTimer([=] { checkIdleFinish(); }) {
	_ptsWaiter.setRequesting(true);

	session->account().mtpUpdates(
	) | rpl::on_next([=](const MTPUpdates &updates) {
		mtpUpdateReceived(updates);
	}, _lifetime);

	session->account().mtpNewSessionCreated(
	) | rpl::on_next([=] {
		mtpNewSessionCreated();
	}, _lifetime);

	requestState();

	requestSimBindState();

	using namespace rpl::mappers;
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::filter([](const Data::PeerUpdate &update) {
		return update.peer->isChat() || update.peer->isMegagroup();
	}) | rpl::on_next([=](const Data::PeerUpdate &update) {
		const auto peer = update.peer;
		if (const auto list = _pendingSpeakingCallParticipants.take(peer)) {
			if (const auto call = peer->groupCall()) {
				for (const auto &[participantPeerId, when] : *list) {
					call->applyActiveUpdate(
						participantPeerId,
						Data::LastSpokeTimes{
							.anything = when,
							.voice = when
						},
						peer->owner().peerLoaded(participantPeerId));
				}
			}
		}
	}, _lifetime);
}

Main::Session &Updates::session() const {
	return *_session;
}

ApiWrap &Updates::api() const {
	return _session->api();
}

void Updates::checkLastUpdate(bool afterSleep) {
	const auto now = crl::now();
	const auto skip = afterSleep
		? kNoUpdatesAfterSleepTimeout
		: kNoUpdatesTimeout;
	if (_lastUpdateTime && now > _lastUpdateTime + skip) {
		_lastUpdateTime = now;
		sendPing();
	}
}

void Updates::feedUpdateVector(
		const MTPVector<MTPUpdate> &updates,
		SkipUpdatePolicy policy) {
	auto list = updates.v;
	const auto hasGroupCallParticipantUpdates = ranges::contains(
		list,
		true,
		[](const MTPUpdate &update) {
			return update.type() == mtpc_updateGroupCallParticipants
				|| update.type() == mtpc_updateGroupCallChainBlocks;
		});
	if (hasGroupCallParticipantUpdates) {
		ranges::stable_sort(list, std::less<>(), [](const MTPUpdate &entry) {
			if (entry.type() == mtpc_updateGroupCallChainBlocks) {
				return 0;
			} else if (entry.type() == mtpc_updateGroupCallParticipants) {
				return 1;
			} else {
				return 2;
			}
		});
	} else if (policy == SkipUpdatePolicy::SkipExceptGroupCallParticipants) {
		return;
	}
	if (policy == SkipUpdatePolicy::SkipNone) {
		applyConvertToScheduledOnSend(updates);
	}
	for (const auto &entry : std::as_const(list)) {
		const auto type = entry.type();
		if ((policy == SkipUpdatePolicy::SkipMessageIds
			&& type == mtpc_updateMessageID)
			|| (policy == SkipUpdatePolicy::SkipExceptGroupCallParticipants
				&& type != mtpc_updateGroupCallParticipants
				&& type != mtpc_updateGroupCallChainBlocks)) {
			continue;
		}
		feedUpdate(entry);
	}
	session().data().sendHistoryChangeNotifications();
}

void Updates::checkForSentToScheduled(const MTPUpdates &updates) {
	updates.match([&](const MTPDupdates &data) {
		applyConvertToScheduledOnSend(data.vupdates(), true);
	}, [&](const MTPDupdatesCombined &data) {
		applyConvertToScheduledOnSend(data.vupdates(), true);
	}, [](const auto &) {
	});
}

void Updates::feedMessageIds(const MTPVector<MTPUpdate> &updates) {
	for (const auto &update : updates.v) {
		if (update.type() == mtpc_updateMessageID) {
			feedUpdate(update);
		}
	}
}

void Updates::setState(int32 pts, int32 date, int32 qts, int32 seq) {
	if (pts) {
		_ptsWaiter.init(pts);
	}
	if (_updatesDate < date && !_byMinChannelTimer.isActive()) {
		_updatesDate = date;
	}
	if (qts && _updatesQts < qts) {
		_updatesQts = qts;
	}
	if (seq && seq != _updatesSeq) {
		_updatesSeq = seq;
		if (_bySeqTimer.isActive()) {
			_bySeqTimer.cancel();
		}
		while (!_bySeqUpdates.empty()) {
			const auto s = _bySeqUpdates.front().first;
			if (s <= seq + 1) {
				const auto v = _bySeqUpdates.front().second;
				_bySeqUpdates.erase(_bySeqUpdates.begin());
				if (s == seq + 1) {
					return applyUpdates(v);
				}
			} else {
				if (!_bySeqTimer.isActive()) {
					_bySeqTimer.callOnce(PtsWaiter::kWaitForSkippedTimeout);
				}
				break;
			}
		}
	}
}

void Updates::channelDifferenceDone(
		not_null<ChannelData*> channel,
		const MTPupdates_ChannelDifference &difference) {
	_channelFailDifferenceTimeout.remove(channel);

	const auto timeout = difference.match([&](const auto &data) {
		return data.vtimeout().value_or_empty();
	});
	const auto isFinal = difference.match([&](const auto &data) {
		return data.is_final();
	});
	difference.match([&](const MTPDupdates_channelDifferenceEmpty &data) {
		channel->ptsInit(data.vpts().v);
	}, [&](const MTPDupdates_channelDifferenceTooLong &data) {
		session().data().processUsers(data.vusers());
		session().data().processChats(data.vchats());
		Data::ApplyResponseTopics(
			&session().data(),
			data.vtopics(),
			{},
			channel);
		const auto history = session().data().historyLoaded(channel->id);
		if (history) {
			history->setNotLoadedAtBottom();
			requestChannelRangeDifference(history);
		}
		data.vdialog().match([&](const MTPDdialog &data) {
			if (const auto pts = data.vpts()) {
				channel->ptsInit(pts->v);
			}
		}, [&](const MTPDdialogFolder &) {
		}, [&](const MTPDdialogCommunity &) {
		});
		session().data().applyDialogs(
			nullptr,
			data.vmessages().v,
			QVector<MTPDialog>(1, data.vdialog()));
		session().data().channelDifferenceTooLong(channel);
		if (const auto forum = channel->forum()) {
			forum->reloadTopics();
		}
	}, [&](const MTPDupdates_channelDifference &data) {
		feedChannelDifference(channel, data);
		channel->ptsInit(data.vpts().v);
	});
	if (isFinal) {
		if (const auto history = session().data().historyLoaded(channel->id)) {
			history->clearTopMessageHint();
		}
	}

	channel->ptsSetRequesting(false);

	if (!isFinal) {
		MTP_LOG(0, ("getChannelDifference "
			"{ good - after not final channelDifference was received }%1"
			).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
		getChannelDifference(channel);
	} else if (inActiveChats(channel)) {
		channel->ptsSetWaitingForShortPoll(timeout
			? (timeout * crl::time(1000))
			: kWaitForChannelGetDifference);
	} else {
		channel->ptsSetWaitingForShortPoll(-1);
	}
}

void Updates::feedChannelDifference(
		not_null<ChannelData*> channel,
		const MTPDupdates_channelDifference &data) {
	session().data().processUsers(data.vusers());
	session().data().processChats(data.vchats());
	Data::ApplyResponseTopics(&session().data(), data.vtopics(), {}, channel);

	_handlingChannelDifference = true;
	applyConvertToScheduledOnSend(data.vother_updates());
	feedMessageIds(data.vother_updates());
	session().data().processMessages(
		data.vnew_messages(),
		NewMessageType::Unread);
	feedUpdateVector(
		data.vother_updates(),
		SkipUpdatePolicy::SkipMessageIds);
	_handlingChannelDifference = false;
	Data::ApplyResponseTopics(&session().data(), data.vtopics(), {}, channel);
}

void Updates::channelDifferenceFail(
		not_null<ChannelData*> channel,
		const MTP::Error &error) {
	LOG(("RPC Error in getChannelDifference: %1 %2: %3").arg(
		QString::number(error.code()),
		error.type(),
		error.description()));
	failDifferenceStartTimerFor(channel);
}

void Updates::applyChannelTopMessageHint(
		not_null<ChannelData*> channel,
		const MTPDupdateChannelTooLong &data) {
	const auto id = MsgId(data.vlast_msg_id().value_or_empty());
	const auto date = TimeId(data.vlast_msg_date().value_or_empty());
	if (!IsServerMsgId(id) || (date <= 0) || !channel->amIn()) {
		return;
	}
	const auto history = session().data().historyLoaded(channel->id);
	if (!history || !history->applyTopMessageHint(id, date)) {
		return;
	}
	api().request(MTPchannels_GetMessages(
		channel->inputChannel(),
		MTP_vector<MTPInputMessage>(1, MTP_inputMessageID(MTP_int(id)))
	)).done([=](const MTPmessages_Messages &result) {
		const auto message = history->topMessageHintActive(id)
			? ProcessTopMessageReply(
				&history->owner(),
				result,
				history->peer->id,
				id)
			: nullptr;
		history->topMessageHintLoaded(id, message);
	}).fail([=] {
		history->topMessageHintLoaded(id, nullptr);
	}).send();
}

void Updates::stateReceived(const MTPupdates_State &state) {
	const auto qts = state.c_updates_state().vqts().v;
	if (!session().secretChats().postDifference(
			[=] { return finishState(qts); },
			sizeof(qts))) {
		failDifferenceStartTimerFor(nullptr);
		return;
	}
	_applyingSnapshot = true;
	applyCloudState(state);
}

void Updates::applyCloudState(const MTPupdates_State &state) {
	const auto &d = state.c_updates_state();
	setState(d.vpts().v, d.vdate().v, d.vqts().v, d.vseq().v);
	_lastUpdateTime = crl::now();
	_noUpdatesTimer.callOnce(kNoUpdatesTimeout);
	_ptsWaiter.setRequesting(false);
	if (_repeatStartPending && !simRestricted()) {
		repeatStart();
	} else {
		session().api().requestDialogs();
	}

	// A dropped message would wait for a later gap or never be fetched again.
	if (const auto dropped = base::take(_droppedBeforeState)) {
		const auto owner = &session().data();
		for (const auto &[peerId, pts] : *dropped) {
			const auto history = owner->historyLoaded(peerId);
			if (!history
				|| !history->inChatList()
				|| !history->peer->isLoaded()) {
				continue;
			} else if (const auto channel = history->peer->asChannel()) {
				if (channel->pts() < pts) {
					getChannelDifference(channel);
				}
			} else if (pts <= d.vpts().v) {
				owner->histories().requestDialogEntry(history);
			}
		}
	}
	updateOnline();
}

SecretChats::Task<> Updates::finishState(int32 qts) {
	auto &chats = session().secretChats();
	const auto wasQts = chats.qts();
	co_await chats.seedQts(qts);
	co_await chats.finishInitialDifference(qts);
	_applyingSnapshot = false;
	if (std::exchange(_updatesAfterSnapshot, false)
		|| (wasQts >= 0 && wasQts < qts && chats.updatesAllowed())) {
		if (chats.inboundStorageRefused()) {
			failDifferenceStartTimerFor(nullptr);
		} else {
			getDifference();
		}
	}
}

SecretChats::Task<> Updates::finishEmptyDifference(
		int32 qts,
		uint64 recovery) {
	auto &chats = session().secretChats();
	co_await chats.finishRecovery(recovery);
	co_await chats.finishInitialDifference(qts);
	_applyingSnapshot = false;
	if (std::exchange(_updatesAfterSnapshot, false)) {
		getDifference();
	}
}

void Updates::processDifference(
		const MTPupdates_Difference &result,
		TimeId observed,
		uint64 recovery) {
	if (result.type() == mtpc_updates_differenceTooLong) {
		failDifferenceStartTimerFor(nullptr);
		return;
	}
	auto &chats = session().secretChats();
	if (!chats.inboundStorageRefused()) {
		_failDifferenceTimeout = 1;
	}
	if (result.type() == mtpc_updates_differenceEmpty) {
		const auto &d = result.c_updates_differenceEmpty();
		const auto qts = _updatesQts;
		if (!chats.postDifference(
				[=] { return finishEmptyDifference(qts, recovery); },
				0)) {
			failDifferenceStartTimerFor(nullptr);
			return;
		}
		_applyingSnapshot = true;
		setState(_ptsWaiter.current(), d.vdate().v, qts, d.vseq().v);
		_lastUpdateTime = crl::now();
		_noUpdatesTimer.callOnce(kNoUpdatesTimeout);
		_ptsWaiter.setRequesting(false);
		if (_repeatStartPending && !simRestricted()) {
			repeatStart();
		}
		return;
	}
	const auto apply = [&](const auto &data,
			const MTPupdates_State &state,
			std::optional<int32> slicePts) {
		auto encrypted = QVector<MTPUpdate>();
		auto discards = base::flat_map<int32, bool>();
		auto updates = data.vother_updates();
		auto &list = updates.v;
		const auto discardUpdate = [&](const MTPUpdate &entry) {
			if (entry.type() == mtpc_updateNewEncryptedMessage
				|| entry.type() == mtpc_updateEncryptedChatTyping
				|| entry.type() == mtpc_updateEncryptedMessagesRead) {
				encrypted.push_back(entry);
				return true;
			} else if (entry.type() != mtpc_updateEncryption) {
				return false;
			}
			const auto &chat = entry.c_updateEncryption().vchat();
			if (chat.type() != mtpc_encryptedChatDiscarded) {
				encrypted.push_back(entry);
				return true;
			}
			const auto &discard = chat.c_encryptedChatDiscarded();
			discards[discard.vid().v] |= discard.is_history_deleted();
			return true;
		};
		list.erase(
			std::remove_if(list.begin(), list.end(), discardUpdate),
			list.end());
		const auto &messages = data.vnew_encrypted_messages().v;
		auto bytes = size_t(0);
		for (const auto &message : messages) {
			bytes += SecretChats::EncryptedMessageBytes(message);
		}
		for (const auto &update : encrypted) {
			if (update.type() == mtpc_updateNewEncryptedMessage) {
				bytes += SecretChats::EncryptedMessageBytes(
					update.c_updateNewEncryptedMessage().vmessage());
			}
		}
		const auto &s = state.c_updates_state();
		const auto cloudOnly = slicePts
			&& s.vpts().v > *slicePts
			&& s.vqts().v == chats.qts()
			&& messages.empty()
			&& encrypted.empty()
			&& discards.empty()
			&& !chats.inboundStorageRefused();
		if (!cloudOnly) {
			auto task = applySnapshot(
				std::move(encrypted),
				messages,
				std::move(discards),
				state,
				slicePts,
				observed,
				recovery,
				chats.receiptLimits(result));
			if (!chats.postDifference(
					[task = std::move(task)]() mutable {
						return std::move(task);
					},
					bytes)) {
				failDifferenceStartTimerFor(nullptr);
				return;
			}
			_applyingSnapshot = true;
		}
		feedDifference(
			data.vusers(),
			data.vchats(),
			data.vnew_messages(),
			updates,
			data.vtopics());
		if (slicePts) {
			setState(s.vpts().v, s.vdate().v, s.vqts().v, s.vseq().v);
			_ptsWaiter.setRequesting(false);
			if (cloudOnly) {
				getDifference();
			}
		} else {
			applyCloudState(state);
		}
	};
	if (result.type() == mtpc_updates_differenceSlice) {
		const auto &d = result.c_updates_differenceSlice();
		apply(d, d.vintermediate_state(), _ptsWaiter.current());
	} else {
		const auto &d = result.c_updates_difference();
		apply(d, d.vstate(), std::nullopt);
	}
}

SecretChats::Task<> Updates::applySnapshot(
		QVector<MTPUpdate> encrypted,
		QVector<MTPEncryptedMessage> messages,
		base::flat_map<int32, bool> discards,
		MTPupdates_State state,
		std::optional<int32> slicePts,
		TimeId observed,
		uint64 recovery,
		base::flat_map<int32, int64> receiptLimits) {
	auto &chats = session().secretChats();
	for (const auto &update : encrypted) {
		auto through = std::optional<int64>();
		if (update.type() == mtpc_updateEncryptedMessagesRead) {
			const auto &read = update.c_updateEncryptedMessagesRead();
			const auto i = receiptLimits.find(read.vchat_id().v);
			if (i != end(receiptLimits)) {
				through = i->second;
			}
		}
		co_await chats.processUpdate(update, observed, through);
	}
	const auto &s = state.c_updates_state();
	co_await chats.applyDifference(messages, s.vqts().v, discards);
	if (!slicePts) {
		co_await chats.finishRecovery(recovery);
		co_await finishState(s.vqts().v);
		co_return;
	}
	_applyingSnapshot = false;
	if (s.vpts().v <= *slicePts && chats.inboundStorageRefused()) {
		failDifferenceStartTimerFor(nullptr);
	} else if (s.vpts().v <= *slicePts && !chats.updatesAllowed()) {
		_lastUpdateTime = crl::now();
		_noUpdatesTimer.callOnce(kNoUpdatesTimeout);
	} else {
		getDifference();
	}
}

bool Updates::whenGetDiffChanged(
		ChannelData *channel,
		int32 ms,
		base::flat_map<not_null<ChannelData*>, crl::time> &whenMap,
		crl::time &curTime) {
	if (channel) {
		if (ms <= 0) {
			const auto i = whenMap.find(channel);
			if (i != whenMap.cend()) {
				whenMap.erase(i);
			} else {
				return false;
			}
		} else {
			auto when = crl::now() + ms;
			const auto i = whenMap.find(channel);
			if (i != whenMap.cend()) {
				if (i->second > when) {
					i->second = when;
				} else {
					return false;
				}
			} else {
				whenMap.emplace(channel, when);
			}
		}
	} else {
		if (ms <= 0) {
			if (curTime) {
				curTime = 0;
			} else {
				return false;
			}
		} else {
			auto when = crl::now() + ms;
			if (!curTime || curTime > when) {
				curTime = when;
			} else {
				return false;
			}
		}
	}
	return true;
}

void Updates::ptsWaiterStartTimerFor(ChannelData *channel, crl::time ms) {
	if (whenGetDiffChanged(channel, ms, _whenGetDiffByPts, _getDifferenceTimeByPts)) {
		getDifferenceByPts();
	}
}

void Updates::failDifferenceStartTimerFor(ChannelData *channel) {
	auto &timeout = [&]() -> crl::time & {
		if (!channel) {
			return _failDifferenceTimeout;
		}
		const auto i = _channelFailDifferenceTimeout.find(channel);
		return (i == _channelFailDifferenceTimeout.end())
			? _channelFailDifferenceTimeout.emplace(channel, 1).first->second
			: i->second;
	}();
	if (whenGetDiffChanged(channel, timeout * 1000, _whenGetDiffAfterFail, _getDifferenceTimeAfterFail)) {
		getDifferenceAfterFail();
	}
	if (timeout < 64) timeout *= 2;
}

bool Updates::updateAndApply(
		int32 pts,
		int32 ptsCount,
		const MTPUpdates &updates) {
	return _ptsWaiter.updateAndApply(nullptr, pts, ptsCount, updates);
}

bool Updates::updateAndApply(
		int32 pts,
		int32 ptsCount,
		const MTPUpdate &update) {
	return _ptsWaiter.updateAndApply(nullptr, pts, ptsCount, update);
}

bool Updates::updateAndApply(int32 pts, int32 ptsCount) {
	return _ptsWaiter.updateAndApply(nullptr, pts, ptsCount);
}

void Updates::feedDifference(
		const MTPVector<MTPUser> &users,
		const MTPVector<MTPChat> &chats,
		const MTPVector<MTPMessage> &msgs,
		const MTPVector<MTPUpdate> &other,
		const MTPVector<MTPForumTopic> *topics) {
	Core::App().checkAutoLock();
	session().data().processUsers(users);
	session().data().processChats(chats);
	Data::ApplyResponseTopics(&session().data(), topics, msgs.v);
	applyConvertToScheduledOnSend(other);
	feedMessageIds(other);
	session().data().processMessages(msgs, NewMessageType::Unread);
	feedUpdateVector(other, SkipUpdatePolicy::SkipMessageIds);
	// WHY: applying before the messages spares them a topic request, but
	// older service edits and other_updates then overwrite the entries,
	// which hold the current state, so they are applied again on top.
	Data::ApplyResponseTopics(&session().data(), topics, msgs.v);
}

void Updates::differenceFail(const MTP::Error &error) {
	LOG(("RPC Error in getDifference: %1 %2: %3").arg(
		QString::number(error.code()),
		error.type(),
		error.description()));
	failDifferenceStartTimerFor(nullptr);
}

void Updates::getDifferenceByPts() {
	auto now = crl::now(), wait = crl::time(0);
	if (_getDifferenceTimeByPts) {
		if (_getDifferenceTimeByPts > now) {
			wait = _getDifferenceTimeByPts - now;
		} else {
			getDifference();
		}
	}
	for (auto i = _whenGetDiffByPts.begin(); i != _whenGetDiffByPts.cend();) {
		if (i->second > now) {
			wait = wait ? std::min(wait, i->second - now) : (i->second - now);
			++i;
		} else {
			getChannelDifference(
				i->first,
				ChannelDifferenceRequest::PtsGapOrShortPoll);
			i = _whenGetDiffByPts.erase(i);
		}
	}
	if (wait) {
		_byPtsTimer.callOnce(wait);
	} else {
		_byPtsTimer.cancel();
	}
}

void Updates::getDifferenceAfterFail() {
	auto now = crl::now(), wait = crl::time(0);
	if (_getDifferenceTimeAfterFail) {
		if (_getDifferenceTimeAfterFail > now) {
			wait = _getDifferenceTimeAfterFail - now;
		} else {
			_ptsWaiter.setRequesting(false);
			MTP_LOG(0, ("getDifference "
				"{ force - after get difference failed }%1"
				).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
			getDifference();
		}
	}
	for (auto i = _whenGetDiffAfterFail.begin(); i != _whenGetDiffAfterFail.cend();) {
		if (i->second > now) {
			wait = wait ? std::min(wait, i->second - now) : (i->second - now);
			++i;
		} else {
			i->first->ptsSetRequesting(false);
			getChannelDifference(i->first, ChannelDifferenceRequest::AfterFail);
			i = _whenGetDiffAfterFail.erase(i);
		}
	}
	if (wait) {
		_failDifferenceTimer.callOnce(wait);
	} else {
		_failDifferenceTimer.cancel();
	}
}

void Updates::getDifference() {
	_getDifferenceTimeByPts = 0;

	if (requestingDifference()) {
		return;
	} else if (_applyingSnapshot) {
		_updatesAfterSnapshot = true;
		return;
	}

	_bySeqUpdates.clear();
	_bySeqTimer.cancel();

	_noUpdatesTimer.cancel();
	_getDifferenceTimeAfterFail = 0;

	_ptsWaiter.setRequesting(true);

	_updatesAfterSnapshot = false;
	session().secretChats().beginDifference();
	const auto recovery = session().secretChats().recoveryRevision();
	const auto secretChatsQts = session().secretChats().qts();
	api().request(MTPupdates_GetDifference(
		MTP_flags(0),
		MTP_int(_ptsWaiter.current()),
		MTPint(), // pts_limit
		MTPint(), // pts_total_limit
		MTP_int(_updatesDate),
		MTP_int((secretChatsQts >= 0) ? secretChatsQts : _updatesQts),
		MTPint() // qts_limit
	)).done([=](const MTPupdates_Difference &result) {
		processDifference(result, base::unixtime::now(), recovery);
	}).fail([=](const MTP::Error &error) {
		differenceFail(error);
	}).send();
}

void Updates::getChannelDifference(
		not_null<ChannelData*> channel,
		ChannelDifferenceRequest from) {
	if (from != ChannelDifferenceRequest::PtsGapOrShortPoll) {
		_whenGetDiffByPts.remove(channel);
	}

	if (!channel->ptsInited() || channel->ptsRequesting()) {
		return;
	}

	if (from != ChannelDifferenceRequest::AfterFail) {
		_whenGetDiffAfterFail.remove(channel);
	}

	channel->ptsSetRequesting(true);

	auto filter = MTP_channelMessagesFilterEmpty();
	auto flags = MTPupdates_GetChannelDifference::Flag::f_force | 0;
	if (from != ChannelDifferenceRequest::PtsGapOrShortPoll) {
		if (!channel->ptsWaitingForSkipped()) {
			flags = 0; // No force flag when requesting for short poll.
		}
	}
	api().request(MTPupdates_GetChannelDifference(
		MTP_flags(flags),
		channel->inputChannel(),
		filter,
		MTP_int(channel->pts()),
		MTP_int(kChannelGetDifferenceLimit)
	)).done([=](const MTPupdates_ChannelDifference &result) {
		channelDifferenceDone(channel, result);
	}).fail([=](const MTP::Error &error) {
		channelDifferenceFail(channel, error);
	}).send();
}

void Updates::sendPing() {
	_session->mtp().ping();
}

void Updates::addActiveChat(rpl::producer<PeerData*> chat) {
	const auto key = _activeChats.empty() ? 0 : _activeChats.back().first + 1;
	std::move(
		chat
	) | rpl::on_next_done([=](PeerData *peer) {
		auto &active = _activeChats[key];
		const auto was = active.peer;
		if (was != peer) {
			active.peer = peer;
			if (const auto channel = was ? was->asChannel() : nullptr) {
				if (!inActiveChats(channel)) {
					channel->ptsSetWaitingForShortPoll(-1);
				}
			}
			if (const auto channel = peer ? peer->asChannel() : nullptr) {
				channel->ptsSetWaitingForShortPoll(
					kWaitForChannelGetDifference);
			}
		}
	}, [=] {
		_activeChats.erase(key);
	}, _activeChats[key].lifetime);
}

bool Updates::inActiveChats(not_null<PeerData*> peer) const {
	return ranges::contains(
		_activeChats,
		peer.get(),
		[](const auto &pair) { return pair.second.peer; });
}

void Updates::requestChannelRangeDifference(not_null<History*> history) {
	Expects(history->peer->isChannel());

	const auto channel = history->peer->asChannel();
	if (const auto requestId = _rangeDifferenceRequests.take(channel)) {
		api().request(*requestId).cancel();
	}
	const auto range = history->rangeForDifferenceRequest();
	if (!(range.from < range.till) || !channel->pts()) {
		return;
	}

	MTP_LOG(0, ("getChannelDifference "
		"{ good - after channelDifferenceTooLong was received, "
		"validating history part }%1"
		).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
	channelRangeDifferenceSend(channel, range, channel->pts());
}

void Updates::channelRangeDifferenceSend(
		not_null<ChannelData*> channel,
		MsgRange range,
		int32 pts) {
	Expects(range.from < range.till);

	const auto limit = range.till - range.from;
	const auto filter = MTP_channelMessagesFilter(
		MTP_flags(0),
		MTP_vector<MTPMessageRange>(1, MTP_messageRange(
			MTP_int(range.from),
			MTP_int(range.till - 1))));
	const auto requestId = api().request(MTPupdates_GetChannelDifference(
		MTP_flags(MTPupdates_GetChannelDifference::Flag::f_force),
		channel->inputChannel(),
		filter,
		MTP_int(pts),
		MTP_int(limit)
	)).done([=](const MTPupdates_ChannelDifference &result) {
		_rangeDifferenceRequests.remove(channel);
		channelRangeDifferenceDone(channel, range, result);
	}).fail([=] {
		_rangeDifferenceRequests.remove(channel);
	}).send();
	_rangeDifferenceRequests.emplace(channel, requestId);
}

void Updates::channelRangeDifferenceDone(
		not_null<ChannelData*> channel,
		MsgRange range,
		const MTPupdates_ChannelDifference &result) {
	auto nextRequestPts = int32(0);
	auto isFinal = true;

	switch (result.type()) {
	case mtpc_updates_channelDifferenceEmpty: {
		const auto &d = result.c_updates_channelDifferenceEmpty();
		nextRequestPts = d.vpts().v;
		isFinal = d.is_final();
	} break;

	case mtpc_updates_channelDifferenceTooLong: {
		const auto &d = result.c_updates_channelDifferenceTooLong();

		_session->data().processUsers(d.vusers());
		_session->data().processChats(d.vchats());
		Data::ApplyResponseTopics(&_session->data(), d.vtopics(), {}, channel);

		nextRequestPts = d.vdialog().match([&](const MTPDdialog &data) {
			return data.vpts().value_or_empty();
		}, [&](const MTPDdialogFolder &data) {
			return 0;
		}, [&](const MTPDdialogCommunity &data) {
			return 0;
		});
		isFinal = d.is_final();
	} break;

	case mtpc_updates_channelDifference: {
		const auto &d = result.c_updates_channelDifference();

		feedChannelDifference(channel, d);

		nextRequestPts = d.vpts().v;
		isFinal = d.is_final();
	} break;
	}

	if (!isFinal && nextRequestPts) {
		MTP_LOG(0, ("getChannelDifference "
			"{ good - after not final channelDifference was received, "
			"validating history part }%1"
			).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
		channelRangeDifferenceSend(channel, range, nextRequestPts);
	}
}

void Updates::mtpNewSessionCreated() {
	Core::App().checkAutoLock();
	_updatesSeq = 0;
	MTP_LOG(0, ("getDifference { after new_session_created }%1"
		).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
	getDifference();
	requestSimBindState();
}

void Updates::requestState() {
	const auto repeated = base::take(_stateRefused);
	api().request(MTPupdates_GetState(
	)).done([=](const MTPupdates_State &result) {
		stateReceived(result);
	}).fail([=] {
		_stateRefused = true;
		if (!repeated && _repeatStartPending && !simRestricted()) {
			repeatStart();
		}
	}).send();
}

void Updates::repeatStart() {
	_repeatStartPending = requestingDifference();
	if (_repeatStartPending) {
		if (_stateRefused) {
			requestState();
		}
		return;
	}
	api().requestDialogs();
	api().retryPinnedDialogsIfRefused();
	if (!session().data().chatsFilters().loaded()) {
		session().data().chatsFilters().load();
	}
	const auto &settings = session().data().notifySettings();
	for (const auto type : {
		Data::DefaultNotify::User,
		Data::DefaultNotify::Group,
		Data::DefaultNotify::Broadcast,
	}) {
		if (!settings.defaultSettings(type).muteUntil().has_value()) {
			api().requestNotifySettings(Data::DefaultNotifyToMTP(type));
		}
	}
}

void Updates::requestSimBindState() {
	if (_simBindRequestId) {
		return;
	}
	_simBindRequestId = api().request(MTPaccount_GetSimBindState(
	)).done([=](const MTPUpdates &result) {
		_simBindRequestId = 0;
		feedSimBindState(result);
	}).fail([=] {
		_simBindRequestId = 0;
	}).send();
}

void Updates::feedSimBindState(const MTPUpdates &updates) {
	ForEachUpdate(updates, [&](const MTPUpdate &update) {
		if (update.type() == mtpc_updateSimBindState) {
			feedUpdate(update);
		}
	});
}

void Updates::mtpUpdateReceived(const MTPUpdates &updates) {
	Core::App().checkAutoLock();
	_lastUpdateTime = crl::now();
	_noUpdatesTimer.callOnce(kNoUpdatesTimeout);
	if (!requestingDifference()
		|| HasForceLogoutNotification(updates)) {
		applyUpdates(updates);
	} else {
		if (_applyingSnapshot) {
			_updatesAfterSnapshot = true;
			session().secretChats().observeReceipts(updates);
		}
		applyGroupCallParticipantUpdates(updates);
		if (_droppedBeforeState) {
			rememberDroppedMessages(updates);
		}
		feedSimBindState(updates);
	}
}

void Updates::applyConvertToScheduledOnSend(
		const MTPVector<MTPUpdate> &other,
		bool skipScheduledCheck) {
	for (const auto &update : other.v) {
		update.match([&](const MTPDupdateNewScheduledMessage &data) {
			const auto &message = data.vmessage();
			const auto id = IdFromMessage(message);
			const auto scheduledMessages = &_session->scheduledMessages();
			const auto scheduledId = scheduledMessages->localMessageId(id);
			for (const auto &updateId : other.v) {
				updateId.match([&](const MTPDupdateMessageID &dataId) {
					if (dataId.vid().v == id) {
						const auto &owner = session().data();
						if (skipScheduledCheck) {
							const auto peerId = PeerFromMessage(message);
							const auto history = owner.historyLoaded(peerId);
							if (history) {
								_session->data().sentToScheduled({
									.history = history,
									.scheduledId = scheduledId,
								});
							}
							return;
						}
						const auto rand = dataId.vrandom_id().v;
						const auto localId = owner.messageIdByRandomId(rand);
						if (const auto local = owner.message(localId)) {
							if (!local->isScheduled()) {
								_session->data().sentToScheduled({
									.history = local->history(),
									.scheduledId = scheduledId,
								});

								// We've sent a non-scheduled message,
								// but it was converted to a scheduled.
								local->destroy();
							}
						}
					}
				}, [](const auto &) {});
			}
		}, [](const auto &) {});
	}
}

void Updates::applyGroupCallParticipantUpdates(const MTPUpdates &updates) {
	updates.match([&](const MTPDupdates &data) {
		session().data().processUsers(data.vusers());
		session().data().processChats(data.vchats());
		feedUpdateVector(
			data.vupdates(),
			SkipUpdatePolicy::SkipExceptGroupCallParticipants);
	}, [&](const MTPDupdatesCombined &data) {
		session().data().processUsers(data.vusers());
		session().data().processChats(data.vchats());
		feedUpdateVector(
			data.vupdates(),
			SkipUpdatePolicy::SkipExceptGroupCallParticipants);
	}, [&](const MTPDupdateShort &data) {
		if (data.vupdate().type() == mtpc_updateGroupCallParticipants
			|| data.vupdate().type() == mtpc_updateGroupCallChainBlocks) {
			feedUpdate(data.vupdate());
		}
	}, [](const auto &) {
	});
}

void Updates::rememberDroppedMessages(const MTPUpdates &updates) {
	auto &dropped = *_droppedBeforeState;
	const auto remember = [&](PeerId peerId, const MTPint &pts) {
		accumulate_max(dropped[peerId], pts.v);
	};
	updates.match([&](const MTPDupdateShortMessage &data) {
		remember(peerFromUser(data.vuser_id()), data.vpts());
	}, [&](const MTPDupdateShortChatMessage &data) {
		remember(peerFromChat(data.vchat_id()), data.vpts());
	}, [](const auto &) {
	});
	ForEachUpdate(updates, [&](const MTPUpdate &update) {
		update.match([&](const auto &data) {
			using Data = decltype(data);
			if constexpr (MTPDupdateNewMessage::Is<Data>()
				|| MTPDupdateNewChannelMessage::Is<Data>()) {
				const auto &message = data.vmessage();
				if (message.type() != mtpc_messageEmpty) {
					remember(PeerFromMessage(message), data.vpts());
				}
			}
		});
	});
}

int32 Updates::pts() const {
	return _ptsWaiter.current();
}

void Updates::updateOnline(crl::time lastNonIdleTime) {
	updateOnline(lastNonIdleTime, false);
}

bool Updates::isIdle() const {
	return _isIdle.current();
}

rpl::producer<bool> Updates::isIdleValue() const {
	return _isIdle.value();
}

bool Updates::simRestricted() const {
	return _simRestricted.current();
}

rpl::producer<bool> Updates::simRestrictionChanges() const {
	return _simRestricted.changes();
}

void Updates::updateOnline(crl::time lastNonIdleTime, bool gotOtherOffline) {
	if (!lastNonIdleTime) {
		lastNonIdleTime = Core::App().lastNonIdleTime();
	}
	crl::on_main(&session(), [=] {
		Core::App().checkAutoLock(lastNonIdleTime);
	});

	const auto &config = _session->serverConfig();
	bool isOnline = Core::App().hasActiveWindow(&session());
	int updateIn = config.onlineUpdatePeriod;
	Assert(updateIn >= 0);
	if (isOnline) {
		const auto idle = crl::now() - lastNonIdleTime;
		if (idle >= config.offlineIdleTimeout) {
			isOnline = false;
			if (!isIdle()) {
				_isIdle = true;
				_idleFinishTimer.callOnce(900);
			}
		} else {
			updateIn = std::min(
				updateIn,
				int(config.offlineIdleTimeout - idle));
			Assert(updateIn >= 0);
		}
	}
	auto ms = crl::now();
	if (isOnline != _lastWasOnline
		|| (isOnline && _lastSetOnline + config.onlineUpdatePeriod <= ms)
		|| (isOnline && gotOtherOffline)) {
		api().request(base::take(_onlineRequest)).cancel();

		_lastWasOnline = isOnline;
		_lastSetOnline = ms;
		if (!Core::Quitting()) {
			_onlineRequest = api().request(MTPaccount_UpdateStatus(
				MTP_bool(!isOnline)
			)).send();
		} else {
			_onlineRequest = api().request(MTPaccount_UpdateStatus(
				MTP_bool(!isOnline)
			)).done([=] {
				Core::App().quitPreventFinished();
			}).fail([=] {
				Core::App().quitPreventFinished();
			}).send();
		}

		const auto self = session().user();
		const auto onlineFor = (config.onlineUpdatePeriod / 1000);
		self->updateLastseen(Data::LastseenStatus::OnlineTill(
			base::unixtime::now() + (isOnline ? onlineFor : -1)));
		session().changes().peerUpdated(
			self,
			Data::PeerUpdate::Flag::OnlineStatus);
		if (!isOnline) { // Went offline, so we need to save message draft to the cloud.
			api().saveCurrentDraftToCloud();
			session().data().maybeStopWatchForOffline(self);
		}

		_lastSetOnline = ms;
	} else if (isOnline) {
		updateIn = std::min(
			updateIn,
			int(_lastSetOnline + config.onlineUpdatePeriod - ms));
		Assert(updateIn >= 0);
	}
	_onlineTimer.callOnce(updateIn);
}

void Updates::checkIdleFinish(crl::time lastNonIdleTime) {
	if (!lastNonIdleTime) {
		lastNonIdleTime = Core::App().lastNonIdleTime();
	}
	if (crl::now() - lastNonIdleTime
		< _session->serverConfig().offlineIdleTimeout) {
		updateOnline(lastNonIdleTime);
		_idleFinishTimer.cancel();
		_isIdle = false;
	} else {
		_idleFinishTimer.callOnce(900);
	}
}

bool Updates::lastWasOnline() const {
	return _lastWasOnline;
}

crl::time Updates::lastSetOnline() const {
	return _lastSetOnline;
}

bool Updates::isQuitPrevent() {
	if (!_lastWasOnline) {
		return false;
	}
	LOG(("Api::Updates prevents quit, sending offline status..."));
	updateOnline(crl::now());
	return true;
}

void Updates::handleSendActionUpdate(
		PeerId peerId,
		MsgId rootId,
		PeerId fromId,
		const MTPSendMessageAction &action) {
	const auto history = session().data().historyLoaded(peerId);
	if (!history) {
		return;
	}
	const auto peer = history->peer;
	const auto from = (fromId == session().userPeerId())
		? session().user().get()
		: session().data().peerLoaded(fromId);
	const auto when = requestingDifference()
		? 0
		: base::unixtime::now();
	if (action.type() == mtpc_speakingInGroupCallAction) {
		handleSpeakingInCall(peer, fromId, from);
	}
	if (!from || !from->isUser() || from->isSelf()) {
		return;
	} else if (action.type() == mtpc_sendMessageEmojiInteraction) {
		handleEmojiInteraction(peer, action.c_sendMessageEmojiInteraction());
		return;
	} else if (action.type() == mtpc_sendMessageEmojiInteractionSeen) {
		const auto &data = action.c_sendMessageEmojiInteractionSeen();
		handleEmojiInteraction(peer, qs(data.vemoticon()));
		return;
	} else if (action.type() == mtpc_sendMessageTextDraftAction) {
		const auto &data = action.c_sendMessageTextDraftAction();
		history->streamedDrafts().apply(rootId, fromId, when, data);
		return;
	} else if (action.type() == mtpc_sendMessageRichMessageDraftAction) {
		const auto &data = action.c_sendMessageRichMessageDraftAction();
		history->streamedDrafts().apply(rootId, fromId, when, data);
		return;
	} else if (action.type() == mtpc_sendMessageStopDraftAction) {
		const auto &data = action.c_sendMessageStopDraftAction();
		if (const auto streamed = history->streamedDraftsIfExists()) {
			streamed->applyStop(data.vrandom_id().v);
		}
		return;
	}
	session().data().sendActionManager().registerFor(
		history,
		rootId,
		from->asUser(),
		action,
		when);
}

void Updates::handleEmojiInteraction(
		not_null<PeerData*> peer,
		const MTPDsendMessageEmojiInteraction &data) {
	const auto json = data.vinteraction().match([&](
			const MTPDdataJSON &data) {
		return data.vdata().v;
	});
	handleEmojiInteraction(
		peer,
		data.vmsg_id().v,
		qs(data.vemoticon()),
		ChatHelpers::EmojiInteractions::Parse(json));
}

void Updates::handleSpeakingInCall(
		not_null<PeerData*> peer,
		PeerId participantPeerId,
		PeerData *participantPeerLoaded) {
	if (!peer->isChat() && !peer->isChannel()) {
		return;
	}
	const auto call = peer->groupCall();
	const auto now = crl::now();
	if (call) {
		call->applyActiveUpdate(
			participantPeerId,
			Data::LastSpokeTimes{ .anything = now, .voice = now },
			participantPeerLoaded);
	} else {
		const auto chat = peer->asChat();
		const auto channel = peer->asChannel();
		const auto active = chat
			? (chat->flags() & ChatDataFlag::CallActive)
			: (channel->flags() & ChannelDataFlag::CallActive);
		if (active) {
			_pendingSpeakingCallParticipants.emplace(
				peer).first->second[participantPeerId] = now;
			if (peerIsUser(participantPeerId)) {
				session().api().requestFullPeer(peer);
			}
		}
	}
}

void Updates::handleEmojiInteraction(
		not_null<PeerData*> peer,
		MsgId messageId,
		const QString &emoticon,
		ChatHelpers::EmojiInteractionsBunch bunch) {
	if (session().windows().empty()) {
		return;
	}
	const auto window = session().windows().front();
	window->emojiInteractions().startIncoming(
		peer,
		messageId,
		emoticon,
		std::move(bunch));
}

void Updates::handleEmojiInteraction(
		not_null<PeerData*> peer,
		const QString &emoticon) {
	if (session().windows().empty()) {
		return;
	}
	const auto window = session().windows().front();
	window->emojiInteractions().seenOutgoing(peer, emoticon);
}

void Updates::applyUpdatesNoPtsCheck(const MTPUpdates &updates) {
	switch (updates.type()) {
	case mtpc_updateShortMessage: {
		const auto &d = updates.c_updateShortMessage();
		const auto flags = mtpCastFlags(d.vflags().v)
			| MTPDmessage::Flag::f_from_id;
		_session->data().addNewMessage(
			MTP_message(
				MTP_flags(flags),
				d.vid(),
				(d.is_out()
					? peerToMTP(_session->userPeerId())
					: MTP_peerUser(d.vuser_id())),
				MTPint(), // from_boosts_applied
				MTPstring(), // from_rank
				MTP_peerUser(d.vuser_id()),
				MTPPeer(), // saved_peer_id
				d.vfwd_from() ? *d.vfwd_from() : MTPMessageFwdHeader(),
				MTP_long(d.vvia_bot_id().value_or_empty()),
				MTPlong(), // via_business_bot_id
				MTPPeer(), // guestchat_via_from
				d.vreply_to() ? *d.vreply_to() : MTPMessageReplyHeader(),
				d.vdate(),
				d.vmessage(),
				MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
				MTP_messageMediaEmpty(),
				MTPReplyMarkup(),
				MTP_vector<MTPMessageEntity>(d.ventities().value_or_empty()),
				MTPint(), // views
				MTPint(), // forwards
				MTPMessageReplies(),
				MTPint(), // edit_date
				MTPstring(),
				MTPlong(),
				MTPMessageReactions(),
				MTPVector<MTPRestrictionReason>(),
				MTP_int(d.vttl_period().value_or_empty()),
				MTPint(), // quick_reply_shortcut_id
				MTPlong(), // effect
				MTPFactCheck(),
				MTPint(), // report_delivery_until_date
				MTPlong(), // paid_message_stars
				MTPSuggestedPost(),
				MTPint(), // schedule_repeat_period
				MTPstring(), // summary_from_language
				MTPRichMessage()),
			MessageFlags(),
			NewMessageType::Unread);
	} break;

	case mtpc_updateShortChatMessage: {
		const auto &d = updates.c_updateShortChatMessage();
		const auto flags = mtpCastFlags(d.vflags().v)
			| MTPDmessage::Flag::f_from_id;
		_session->data().addNewMessage(
			MTP_message(
				MTP_flags(flags),
				d.vid(),
				MTP_peerUser(d.vfrom_id()),
				MTPint(), // from_boosts_applied
				MTPstring(), // from_rank
				MTP_peerChat(d.vchat_id()),
				MTPPeer(), // saved_peer_id
				d.vfwd_from() ? *d.vfwd_from() : MTPMessageFwdHeader(),
				MTP_long(d.vvia_bot_id().value_or_empty()),
				MTPlong(), // via_business_bot_id
				MTPPeer(), // guestchat_via_from
				d.vreply_to() ? *d.vreply_to() : MTPMessageReplyHeader(),
				d.vdate(),
				d.vmessage(),
				MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
				MTP_messageMediaEmpty(),
				MTPReplyMarkup(),
				MTP_vector<MTPMessageEntity>(d.ventities().value_or_empty()),
				MTPint(), // views
				MTPint(), // forwards
				MTPMessageReplies(),
				MTPint(), // edit_date
				MTPstring(),
				MTPlong(),
				MTPMessageReactions(),
				MTPVector<MTPRestrictionReason>(),
				MTP_int(d.vttl_period().value_or_empty()),
				MTPint(), // quick_reply_shortcut_id
				MTPlong(), // effect
				MTPFactCheck(),
				MTPint(), // report_delivery_until_date
				MTPlong(), // paid_message_stars
				MTPSuggestedPost(),
				MTPint(), // schedule_repeat_period
				MTPstring(), // summary_from_language
				MTPRichMessage()),
			MessageFlags(),
			NewMessageType::Unread);
	} break;

	case mtpc_updateShortSentMessage: {
		const auto &d = updates.c_updateShortSentMessage();
		Q_UNUSED(d); // Sent message data was applied anyway.
	} break;

	default: Unexpected("Type in applyUpdatesNoPtsCheck()");
	}
}

void Updates::applyUpdateNoPtsCheck(const MTPUpdate &update) {
	switch (update.type()) {
	case mtpc_updateNewMessage: {
		const auto &d = update.c_updateNewMessage();
		auto needToAdd = true;
		if (d.vmessage().type() == mtpc_message) { // index forwarded messages to links _overview
			const auto &data = d.vmessage().c_message();
			if (_session->data().updateExistingMessage(data)) { // already in blocks
				LOG(("Skipping message, because it is already in blocks!"));
				needToAdd = false;
			}
			ProcessScheduledMessageWithElapsedTime(_session, needToAdd, data);
		}
		if (needToAdd) {
			_session->data().addNewMessage(
				d.vmessage(),
				MessageFlags(),
				NewMessageType::Unread);
		}
	} break;

	case mtpc_updateReadMessagesContents: {
		const auto &d = update.c_updateReadMessagesContents();
		const auto readDate = d.vdate().value_or_empty();
		auto unknownReadIds = base::flat_set<MsgId>();
		for (const auto &msgId : d.vmessages().v) {
			if (const auto item = _session->data().nonChannelMessage(msgId.v)) {
				if (item->isUnreadMedia() || item->isUnreadMention()) {
					item->markMediaAndMentionRead();
					_session->data().requestItemRepaint(item);

					if (item->out()) {
						const auto user = item->history()->peer->asUser();
						if (user && !requestingDifference()) {
							user->madeAction(base::unixtime::now());
						}
					}
					item->applyMediaContentsRead(readDate);
				}
			} else {
				// Perhaps it was an unread mention!
				unknownReadIds.insert(msgId.v);
			}
		}
		session().api().unreadThings().mediaAndMentionsRead(unknownReadIds);
	} break;

	case mtpc_updateReadHistoryInbox: {
		const auto &d = update.c_updateReadHistoryInbox();
		const auto peer = peerFromMTP(d.vpeer());
		if (const auto history = _session->data().historyLoaded(peer)) {
			const auto rootId = d.vtop_msg_id().value_or_empty();
			if (history->peer->forumTopicFor(rootId)) {
				session().data().updateRepliesReadTill({
					{ peer, rootId },
					d.vmax_id().v,
					false,
				});
			} else {
				const auto folderId = d.vfolder_id().value_or_empty();
				history->applyInboxReadUpdate(
					folderId,
					d.vmax_id().v,
					d.vstill_unread_count().v);
			}
		}
	} break;

	case mtpc_updateReadHistoryOutbox: {
		const auto &d = update.c_updateReadHistoryOutbox();
		const auto peer = peerFromMTP(d.vpeer());
		if (const auto history = _session->data().historyLoaded(peer)) {
			history->outboxRead(d.vmax_id().v);
			if (!requestingDifference()) {
				if (const auto user = history->peer->asUser()) {
					user->madeAction(base::unixtime::now());
				}
			}
		}
	} break;

	case mtpc_updateWebPage: {
		const auto &d = update.c_updateWebPage();
		Q_UNUSED(d); // Web page was updated anyway.
	} break;

	case mtpc_updateFolderPeers: {
		const auto &data = update.c_updateFolderPeers();
		auto &owner = _session->data();
		for (const auto &peer : data.vfolder_peers().v) {
			peer.match([&](const MTPDfolderPeer &data) {
				const auto peerId = peerFromMTP(data.vpeer());
				if (const auto history = owner.historyLoaded(peerId)) {
					if (const auto folderId = data.vfolder_id().v) {
						history->setFolder(owner.folder(folderId));
					} else {
						history->clearFolder();
					}
				}
			});
		}
	} break;

	case mtpc_updateDeleteMessages: {
		const auto &d = update.c_updateDeleteMessages();
		_session->data().processNonChannelMessagesDeleted(d.vmessages().v);
	} break;

	case mtpc_updateNewChannelMessage: {
		const auto &d = update.c_updateNewChannelMessage();
		auto needToAdd = true;
		if (d.vmessage().type() == mtpc_message) { // index forwarded messages to links _overview
			const auto &data = d.vmessage().c_message();
			if (_session->data().updateExistingMessage(data)) { // already in blocks
				LOG(("Skipping message, because it is already in blocks!"));
				needToAdd = false;
			}
			ProcessScheduledMessageWithElapsedTime(_session, needToAdd, data);
		}
		if (needToAdd) {
			_session->data().addNewMessage(
				d.vmessage(),
				MessageFlags(),
				NewMessageType::Unread);
		}
	} break;

	case mtpc_updateEditChannelMessage: {
		const auto &d = update.c_updateEditChannelMessage();
		_session->data().updateEditedMessage(d.vmessage());
	} break;

	case mtpc_updatePinnedChannelMessages: {
		const auto &d = update.c_updatePinnedChannelMessages();
		const auto peerId = peerFromChannel(d.vchannel_id());
		if (!d.is_pinned()) {
			auto channel = session().data().channelLoaded(d.vchannel_id());
			if (!channel) {
				const auto history = session().data().historyLoaded(peerId);
				channel = history ? history->peer->asChannel() : nullptr;
			}
			if (channel) {
				const auto hintId = channel->pinnedMsgIdHint();
				if (hintId
					&& ranges::contains(d.vmessages().v, hintId, &MTPint::v)) {
					channel->updatePinnedMsgIdHint(MsgId(0));
				}
			}
		}
		for (const auto &msgId : d.vmessages().v) {
			const auto item = session().data().message(peerId, msgId.v);
			if (item) {
				item->setIsPinned(d.is_pinned());
			} else if (d.is_pinned()) {
				if (const auto peer = session().data().channelLoaded(
						d.vchannel_id())) {
					session().api().requestPinnedMessagesIfNeeded(
						peer,
						msgId.v,
						MsgId(0), // topicRootId
						PeerId(0)); // monoforumPeerId
				}
			}
		}
	} break;

	case mtpc_updateEditMessage: {
		const auto &d = update.c_updateEditMessage();
		_session->data().updateEditedMessage(d.vmessage());
	} break;

	case mtpc_updateMessageWidgetData: {
		const auto &d = update.c_updateMessageWidgetData();
		Tgw::ApplyStateUpdate(_session, d);
	} break;

	case mtpc_updateChannelWebPage: {
		const auto &d = update.c_updateChannelWebPage();
		Q_UNUSED(d); // Web page was updated anyway.
	} break;

	case mtpc_updateDeleteChannelMessages: {
		const auto &d = update.c_updateDeleteChannelMessages();
		_session->data().processMessagesDeleted(
			peerFromChannel(d.vchannel_id().v),
			d.vmessages().v);
	} break;

	case mtpc_updatePinnedMessages: {
		const auto &d = update.c_updatePinnedMessages();
		const auto peerId = peerFromMTP(d.vpeer());
		for (const auto &msgId : d.vmessages().v) {
			const auto item = session().data().message(peerId, msgId.v);
			if (item) {
				item->setIsPinned(d.is_pinned());
			} else if (d.is_pinned()) {
				if (const auto peer = session().data().peerLoaded(peerId)) {
					session().api().requestPinnedMessagesIfNeeded(
						peer,
						msgId.v,
						MsgId(0), // topicRootId
						PeerId(0)); // monoforumPeerId
				}
			}
		}
	} break;

	default: Unexpected("Type in applyUpdateNoPtsCheck()");
	}
}

void Updates::applyUpdates(
		const MTPUpdates &updates,
		uint64 sentMessageRandomId) {
	const auto randomId = sentMessageRandomId;

	switch (updates.type()) {
	case mtpc_updates: {
		const auto &d = updates.c_updates();
		if (d.vseq().v) {
			if (d.vseq().v <= _updatesSeq) {
				return;
			}
			if (d.vseq().v > _updatesSeq + 1) {
				_bySeqUpdates.emplace(d.vseq().v, updates);
				_bySeqTimer.callOnce(PtsWaiter::kWaitForSkippedTimeout);
				return;
			}
		}

		session().data().processUsers(d.vusers());
		session().data().processChats(d.vchats());
		feedUpdateVector(d.vupdates());

		// Only updates with seq move the date getDifference continues from.
		if (const auto seq = d.vseq().v) {
			const auto date = requestingDifference()
				? _updatesDate
				: d.vdate().v;
			setState(0, date, _updatesQts, seq);
		}
	} break;

	case mtpc_updatesCombined: {
		const auto &d = updates.c_updatesCombined();
		if (d.vseq_start().v) {
			if (d.vseq_start().v <= _updatesSeq) {
				return;
			}
			if (d.vseq_start().v > _updatesSeq + 1) {
				_bySeqUpdates.emplace(d.vseq_start().v, updates);
				_bySeqTimer.callOnce(PtsWaiter::kWaitForSkippedTimeout);
				return;
			}
		}

		session().data().processUsers(d.vusers());
		session().data().processChats(d.vchats());
		feedUpdateVector(d.vupdates());

		if (const auto seq = d.vseq().v) {
			const auto date = requestingDifference()
				? _updatesDate
				: d.vdate().v;
			setState(0, date, _updatesQts, seq);
		}
	} break;

	case mtpc_updateShort: {
		const auto &d = updates.c_updateShort();
		feedUpdate(d.vupdate());
	} break;

	case mtpc_updateShortMessage: {
		const auto &d = updates.c_updateShortMessage();
		if (!DataIsLoaded(&_session->data(), d)) {
			MTP_LOG(0, ("getDifference "
				"{ good - after not all data loaded in updateShortMessage }%1"
			).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
			return getDifference();
		}
		_session->data().fillMessagePeers(d);
		updateAndApply(d.vpts().v, d.vpts_count().v, updates);
	} break;

	case mtpc_updateShortChatMessage: {
		const auto &d = updates.c_updateShortChatMessage();
		if (!DataIsLoaded(&_session->data(), d)) {
			MTP_LOG(0, ("getDifference "
				"{ good - after not all data loaded in updateShortChatMessage }%1"
			).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
			return getDifference();
		}
		_session->data().fillMessagePeers(d);
		updateAndApply(d.vpts().v, d.vpts_count().v, updates);
	} break;

	case mtpc_updateShortSentMessage: {
		const auto &d = updates.c_updateShortSentMessage();
		if (!IsServerMsgId(d.vid().v)) {
			LOG(("API Error: Bad msgId got from server: %1").arg(d.vid().v));
		} else if (randomId) {
			const auto &owner = session().data();
			const auto sent = owner.messageSentData(randomId);
			const auto lookupMessage = [&] {
				return sent.peerId
					? owner.message(sent.peerId, d.vid().v)
					: nullptr;
			};
			if (const auto id = owner.messageIdByRandomId(randomId)) {
				const auto local = owner.message(id);
				if (local && local->isScheduled()) {
					session().scheduledMessages().sendNowSimpleMessage(
						d,
						local);
				}
			}
			const auto wasAlready = (lookupMessage() != nullptr);
			feedUpdate(MTP_updateMessageID(d.vid(), MTP_long(randomId))); // ignore real date
			if (const auto item = lookupMessage()) {
				_session->data().fillMessagePeers(item->fullId(), d);
				item->applySentMessage(sent.text, d, wasAlready);
			}
		}

		updateAndApply(d.vpts().v, d.vpts_count().v, updates);
	} break;

	case mtpc_updatesTooLong: {
		MTP_LOG(0, ("getDifference "
			"{ good - updatesTooLong received }%1"
			).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
		return getDifference();
	} break;
	}
	session().data().sendHistoryChangeNotifications();
}

void Updates::feedUpdate(const MTPUpdate &update) {
	switch (update.type()) {

	// New messages.
	case mtpc_updateNewMessage: {
		const auto &d = update.c_updateNewMessage();
		if (!requestingDifference()) {
			const auto peerId = PeerFromMessage(d.vmessage());
			const auto peer = session().data().peerLoaded(peerId);
			if (peerId && !peer) {
				MTP_LOG(0, ("getDifference "
					"{ good - getting peer for updateNewMessage }%1"
				).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
				return getDifference();
			}
		}
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateNewChannelMessage: {
		const auto &d = update.c_updateNewChannelMessage();
		auto channel = session().data().channelLoaded(peerToChannel(PeerFromMessage(d.vmessage())));
		if (!requestingDifference() && !channel) {
			MTP_LOG(0, ("getDifference "
				"{ good - after not all data loaded in updateNewChannelMessage }%1"
				).arg(_session->mtp().isTestMode() ? " TESTMODE" : ""));
			if (!_byMinChannelTimer.isActive()) { // getDifference after timeout
				_byMinChannelTimer.callOnce(PtsWaiter::kWaitForSkippedTimeout);
			}
			return;
		}
		if (channel && !_handlingChannelDifference) {
			if (channel->ptsRequesting()) { // skip global updates while getting channel difference
				MTP_LOG(0, ("Skipping new channel message because getting the difference."));
				return;
			}
			channel->ptsUpdateAndApply(d.vpts().v, d.vpts_count().v, update);
		} else {
			applyUpdateNoPtsCheck(update);
		}
	} break;

	case mtpc_updateMessageID: {
		const auto &d = update.c_updateMessageID();
		const auto randomId = d.vrandom_id().v;
		if (const auto id = session().data().messageIdByRandomId(randomId)) {
			const auto newId = d.vid().v;
			const auto &owner = session().data();
			auto &drafts = session().wallet().transferMessages();
			if (const auto local = owner.message(id)) {
				if (local->isScheduled()) {
					session().scheduledMessages().apply(d, local);
				} else if (local->isBusinessShortcut()) {
					session().data().shortcutMessages().apply(d, local);
				} else if (drafts.refusePairing(local, newId)) {
					// A Gram transfer draft is refused only when some
					// item already sits at the served id, and the wallet
					// keeps the draft sending exactly when it settled
					// that id from one of its own drafts: an identical
					// draft took this one's message, so its own message
					// is still coming and settles it later, by content,
					// which is why its random id deliberately stays
					// registered until then. Otherwise the served id is
					// this draft's own message, arrived through a path
					// that never reaches the adoption hook, and the
					// registry retired the draft itself. The refusal is
					// returned in both cases, because promoting here
					// would destroy the server's settled card to make
					// room for a draft that carries none of its content.
					// The registry answers false for every item it does
					// not own, so no other message changes branch, and
					// the skipped unregisterMessageSentData is a no-op
					// here: nothing under wallet/ ever calls
					// registerMessageSentData.
					return;
				} else {
					const auto existing = session().data().message(
						id.peer,
						newId);
					if (existing && !local->mainView()) {
						const auto history = local->history();
						Tgw::MoveStorage(local, existing);
						local->destroy();
						history->requestChatListMessage();
					} else {
						if (existing) {
							existing->destroy();
						} else {
							// Not the server-side date, but close enough.
							session().topPeers().increment(
								local->history()->peer,
								local->date());
						}
						local->setRealId(newId);
						if (const auto topic = local->topic()) {
							topic->applyMaybeLast(local);
						}
						if (const auto sublist = local->savedSublist()) {
							sublist->applyMaybeLast(local);
						}
					}
				}
			} else {
				owner.histories().checkTopicCreated(id, newId);
			}
			owner.histories().checkReplyTargetSent(id, newId);
			session().data().unregisterMessageRandomId(randomId);
		} else {
			Core::App().calls().handleUpdate(&session(), update);
		}
		session().data().unregisterMessageSentData(randomId);
	} break;

	// Message contents being read.
	case mtpc_updateReadMessagesContents: {
		const auto &d = update.c_updateReadMessagesContents();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateChannelReadMessagesContents: {
		const auto &d = update.c_updateChannelReadMessagesContents();
		auto channel = session().data().channelLoaded(d.vchannel_id());
		if (!channel) {
			if (!_byMinChannelTimer.isActive()) {
				// getDifference after timeout.
				_byMinChannelTimer.callOnce(PtsWaiter::kWaitForSkippedTimeout);
			}
			return;
		}
		auto unknownReadIds = base::flat_set<MsgId>();
		for (const auto &msgId : d.vmessages().v) {
			if (auto item = session().data().message(channel->id, msgId.v)) {
				if (item->isUnreadMedia() || item->isUnreadMention()) {
					item->markMediaAndMentionRead();
					session().data().requestItemRepaint(item);
					item->applyMediaContentsRead(TimeId(0));
				}
			} else {
				// Perhaps it was an unread mention!
				unknownReadIds.insert(msgId.v);
			}
		}
		session().api().unreadThings().mediaAndMentionsRead(
			unknownReadIds,
			channel);
	} break;

	// Edited messages.
	case mtpc_updateEditMessage: {
		const auto &d = update.c_updateEditMessage();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateMessageWidgetData: {
		const auto &d = update.c_updateMessageWidgetData();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateEditChannelMessage: {
		const auto &d = update.c_updateEditChannelMessage();
		auto channel = session().data().channelLoaded(peerToChannel(PeerFromMessage(d.vmessage())));

		if (channel && !_handlingChannelDifference) {
			if (channel->ptsRequesting()) { // skip global updates while getting channel difference
				MTP_LOG(0, ("Skipping channel message edit because getting the difference."));
				return;
			} else {
				channel->ptsUpdateAndApply(d.vpts().v, d.vpts_count().v, update);
			}
		} else {
			applyUpdateNoPtsCheck(update);
		}
	} break;

	case mtpc_updatePinnedChannelMessages: {
		const auto &d = update.c_updatePinnedChannelMessages();
		auto channel = session().data().channelLoaded(d.vchannel_id());

		if (channel && !_handlingChannelDifference) {
			if (channel->ptsRequesting()) { // skip global updates while getting channel difference
				MTP_LOG(0, ("Skipping pinned channel messages because getting the difference."));
				return;
			} else {
				channel->ptsUpdateAndApply(d.vpts().v, d.vpts_count().v, update);
			}
		} else {
			applyUpdateNoPtsCheck(update);
		}
	} break;

	case mtpc_updateMessageReactions: {
		const auto &d = update.c_updateMessageReactions();
		const auto peer = peerFromMTP(d.vpeer());
		if (const auto history = session().data().historyLoaded(peer)) {
			const auto item = session().data().message(
				peer,
				d.vmsg_id().v);
			if (item) {
				item->updateReactions(&d.vreactions());
			} else {
				const auto hasUnreadReaction = Data::Reactions::HasUnread(
					d.vreactions());
				if (hasUnreadReaction || history->unreadReactions().has()) {
					// The unread reactions count could change.
					history->owner().histories().requestDialogEntry(history);
				}
				if (hasUnreadReaction) {
					history->unreadReactions().checkAdd(d.vmsg_id().v);
				}
			}
		}
	} break;

	case mtpc_updateMessageExtendedMedia: {
		const auto &d = update.c_updateMessageExtendedMedia();
		const auto peerId = peerFromMTP(d.vpeer());
		const auto msgId = d.vmsg_id().v;
		if (const auto item = session().data().message(peerId, msgId)) {
			item->applyEdition(d.vextended_media().v);
		}
	} break;

	// Messages being read.
	case mtpc_updateReadHistoryInbox: {
		const auto &d = update.c_updateReadHistoryInbox();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateReadHistoryOutbox: {
		const auto &d = update.c_updateReadHistoryOutbox();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateReadChannelInbox: {
		const auto &d = update.c_updateReadChannelInbox();
		const auto peer = peerFromChannel(d.vchannel_id().v);
		if (const auto history = session().data().historyLoaded(peer)) {
			history->applyInboxReadUpdate(
				d.vfolder_id().value_or_empty(),
				d.vmax_id().v,
				d.vstill_unread_count().v,
				d.vpts().v);
		}
	} break;

	case mtpc_updateReadChannelOutbox: {
		const auto &d = update.c_updateReadChannelOutbox();
		const auto peer = peerFromChannel(d.vchannel_id().v);
		if (const auto history = session().data().historyLoaded(peer)) {
			history->outboxRead(d.vmax_id().v);
			if (!requestingDifference()) {
				if (const auto user = history->peer->asUser()) {
					user->madeAction(base::unixtime::now());
				}
			}
		}
	} break;

	case mtpc_updateReadFeed: {
		session().api().newsReadMark().apply(update.c_updateReadFeed());
	} break;

	case mtpc_updateForYouSettings: {
		session().api().newsSettings().apply(
			update.c_updateForYouSettings().vsettings());
	} break;

	case mtpc_updateDialogUnreadMark: {
		const auto &data = update.c_updateDialogUnreadMark();
		data.vpeer().match(
		[&](const MTPDdialogPeer &dialog) {
			const auto id = peerFromMTP(dialog.vpeer());
			if (const auto history = session().data().historyLoaded(id)) {
				history->setUnreadMark(data.is_unread());
			}
		}, [](const MTPDdialogPeerFolder &dialog) {
		}, [](const MTPDdialogPeerCommunity &dialog) {
		});
	} break;

	case mtpc_updateFolderPeers: {
		const auto &data = update.c_updateFolderPeers();

		updateAndApply(data.vpts().v, data.vpts_count().v, update);
	} break;

	case mtpc_updateDialogFilter:
	case mtpc_updateDialogFilterOrder:
	case mtpc_updateDialogFilters: {
		session().data().chatsFilters().apply(update);
	} break;

	// Deleted messages.
	case mtpc_updateDeleteMessages: {
		const auto &d = update.c_updateDeleteMessages();

		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateDeleteChannelMessages: {
		const auto &d = update.c_updateDeleteChannelMessages();
		auto channel = session().data().channelLoaded(d.vchannel_id());

		if (channel && !_handlingChannelDifference) {
			if (channel->ptsRequesting()) { // skip global updates while getting channel difference
				MTP_LOG(0, ("Skipping delete channel messages because getting the difference."));
				return;
			}
			channel->ptsUpdateAndApply(d.vpts().v, d.vpts_count().v, update);
		} else {
			applyUpdateNoPtsCheck(update);
		}
	} break;

	case mtpc_updateNewScheduledMessage: {
		const auto &d = update.c_updateNewScheduledMessage();
		session().scheduledMessages().apply(d);
	} break;

	case mtpc_updateDeleteScheduledMessages: {
		const auto &d = update.c_updateDeleteScheduledMessages();
		session().scheduledMessages().apply(d);
	} break;

	case mtpc_updateNewEphemeralMessage: {
		const auto &d = update.c_updateNewEphemeralMessage();
		session().ephemeralMessages().apply(d);
	} break;

	case mtpc_updateEditEphemeralMessage: {
		const auto &d = update.c_updateEditEphemeralMessage();
		session().ephemeralMessages().apply(d);
	} break;

	case mtpc_updateDeleteEphemeralMessages: {
		const auto &d = update.c_updateDeleteEphemeralMessages();
		session().ephemeralMessages().apply(d);
	} break;

	case mtpc_updateQuickReplies: {
		const auto &d = update.c_updateQuickReplies();
		session().data().shortcutMessages().apply(d);
	} break;

	case mtpc_updateNewQuickReply: {
		const auto &d = update.c_updateNewQuickReply();
		session().data().shortcutMessages().apply(d);
	} break;

	case mtpc_updateDeleteQuickReply: {
		const auto &d = update.c_updateDeleteQuickReply();
		session().data().shortcutMessages().apply(d);
	} break;

	case mtpc_updateQuickReplyMessage: {
		const auto &d = update.c_updateQuickReplyMessage();
		session().data().shortcutMessages().apply(d);
	} break;

	case mtpc_updateDeleteQuickReplyMessages: {
		const auto &d = update.c_updateDeleteQuickReplyMessages();
		session().data().shortcutMessages().apply(d);
	} break;

	case mtpc_updateWebPage: {
		const auto &d = update.c_updateWebPage();

		// Update web page anyway.
		session().data().processWebpage(d.vwebpage());
		session().data().sendWebPageGamePollTodoListNotifications();

		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	case mtpc_updateChannelWebPage: {
		const auto &d = update.c_updateChannelWebPage();

		// Update web page anyway.
		session().data().processWebpage(d.vwebpage());
		session().data().sendWebPageGamePollTodoListNotifications();

		auto channel = session().data().channelLoaded(d.vchannel_id());
		if (channel && !_handlingChannelDifference) {
			if (channel->ptsRequesting()) { // skip global updates while getting channel difference
				MTP_LOG(0, ("Skipping channel web page update because getting the difference."));
				return;
			} else {
				channel->ptsUpdateAndApply(d.vpts().v, d.vpts_count().v, update);
			}
		} else {
			applyUpdateNoPtsCheck(update);
		}
	} break;

	case mtpc_updateMessagePoll: {
		const auto &d = update.c_updateMessagePoll();
		const auto tlPeer = d.vpeer();
		const auto peer = tlPeer ? peerFromMTP(*tlPeer) : PeerId();
		const auto msgId = MsgId(d.vmsg_id().value_or_empty());
		const auto wasRecentVoters = session().data().pollRecentVoters(
			d.vpoll_id().v);
		session().data().applyUpdate(d);
		const auto notifyItem = session().data().findItemForPoll(
			d.vpoll_id().v,
			FullMsgId(peer, msgId));
		if (notifyItem) {
			CheckPollVoteNotificationSchedule(
				notifyItem,
				wasRecentVoters);
		}
		if (tlPeer) {
			const auto &results = d.vresults();
			const auto hasUnread = results.match([](
					const MTPDpollResults &data) {
				return data.is_has_unread_votes();
			});
			const auto isMin = results.match([](
					const MTPDpollResults &data) {
				return data.is_min();
			});
			if (const auto history = session().data().historyLoaded(peer)) {
				if (const auto item = session().data().message(
						peer,
						msgId)) {
					if (hasUnread) {
						if (!item->hasUnreadPollVote()) {
							item->setHasUnreadPollVote();
							item->addToUnreadThings(
								HistoryUnreadThings::AddType::New);
						}
					} else if (!isMin && item->hasUnreadPollVote()) {
						item->markPollVotesRead();
					}
				} else {
					if (history->unreadPollVotes().has()) {
						if (hasUnread) {
							history->unreadPollVotes().checkAdd(msgId);
						}
					}
					history->owner().histories().requestDialogEntry(
						history);
				}
			}
		}
	} break;

	case mtpc_updateUserTyping: {
		const auto &d = update.c_updateUserTyping();
		handleSendActionUpdate(
			peerFromUser(d.vuser_id()),
			d.vtop_msg_id().value_or_empty(),
			peerFromUser(d.vuser_id()),
			d.vaction());
	} break;

	case mtpc_updateChatUserTyping: {
		const auto &d = update.c_updateChatUserTyping();
		handleSendActionUpdate(
			peerFromChat(d.vchat_id()),
			0,
			peerFromMTP(d.vfrom_id()),
			d.vaction());
	} break;

	case mtpc_updateChannelUserTyping: {
		const auto &d = update.c_updateChannelUserTyping();
		handleSendActionUpdate(
			peerFromChannel(d.vchannel_id()),
			d.vtop_msg_id().value_or_empty(),
			peerFromMTP(d.vfrom_id()),
			d.vaction());
	} break;

	case mtpc_updateChatParticipants: {
		session().data().applyUpdate(update.c_updateChatParticipants());
	} break;

	case mtpc_updateChatParticipantAdd: {
		session().data().applyUpdate(update.c_updateChatParticipantAdd());
	} break;

	case mtpc_updateChatParticipantDelete: {
		session().data().applyUpdate(update.c_updateChatParticipantDelete());
	} break;

	case mtpc_updateChatParticipantAdmin: {
		session().data().applyUpdate(update.c_updateChatParticipantAdmin());
	} break;

	case mtpc_updateChatParticipantRank: {
		session().data().applyUpdate(update.c_updateChatParticipantRank());
	} break;

	case mtpc_updateChatDefaultBannedRights: {
		session().data().applyUpdate(update.c_updateChatDefaultBannedRights());
	} break;

	case mtpc_updateUserStatus: {
		const auto &d = update.c_updateUserStatus();
		if (const auto user = session().data().userLoaded(d.vuser_id())) {
			const auto now = LastseenFromMTP(d.vstatus(), user->lastseen());
			if (user->updateLastseen(now)) {
				session().changes().peerUpdated(
					user,
					Data::PeerUpdate::Flag::OnlineStatus);
			}
		}
		if (UserId(d.vuser_id()) == session().userId()) {
			if (d.vstatus().type() == mtpc_userStatusOffline
				|| d.vstatus().type() == mtpc_userStatusEmpty) {
				updateOnline(Core::App().lastNonIdleTime(), true);
				if (d.vstatus().type() == mtpc_userStatusOffline) {
					cSetOtherOnline(
						d.vstatus().c_userStatusOffline().vwas_online().v);
				}
			} else if (d.vstatus().type() == mtpc_userStatusOnline) {
				cSetOtherOnline(
					d.vstatus().c_userStatusOnline().vexpires().v);
			}
		}
	} break;

	case mtpc_updateUserName: {
		const auto &d = update.c_updateUserName();
		if (const auto user = session().data().userLoaded(d.vuser_id())) {
			const auto contact = user->isContact();
			const auto first = contact
				? user->firstName
				: qs(d.vfirst_name());
			const auto last = contact ? user->lastName : qs(d.vlast_name());
			user->setUsernames(Api::Usernames::FromTL(d.vusernames()));
			user->setName(
				TextUtilities::SingleLine(first),
				TextUtilities::SingleLine(last),
				user->nameOrPhone,
				user->editableUsername());
		}
	} break;

	case mtpc_updateUser: {
		const auto &d = update.c_updateUser();
		if (const auto user = session().data().userLoaded(d.vuser_id())) {
			if (user->wasFullUpdated()) {
				user->updateFullForced();
			}
		}
	} break;

	case mtpc_updatePeerSettings: {
		const auto &d = update.c_updatePeerSettings();
		const auto peerId = peerFromMTP(d.vpeer());
		if (const auto peer = session().data().peerLoaded(peerId)) {
			const auto was = peer->businessBot();
			peer->setBarSettings(d.vsettings());
			if (was != peer->businessBot()) {
				session().data().chatbots().reload();
			}
		}
	} break;

	case mtpc_updateNotifySettings: {
		const auto &d = update.c_updateNotifySettings();
		session().data().notifySettings().apply(
			d.vpeer(),
			d.vnotify_settings());
	} break;

	case mtpc_updateDcOptions: {
		const auto &d = update.c_updateDcOptions();
		session().mtp().dcOptions().addFromList(d.vdc_options());
	} break;

	case mtpc_updateConfig: {
		session().mtp().requestConfig();
		session().appConfig().refresh(true);
		session().promoSuggestions().invalidate();
	} break;

	case mtpc_updateUserPhone: {
		const auto &d = update.c_updateUserPhone();
		if (const auto user = session().data().userLoaded(d.vuser_id())) {
			const auto newPhone = qs(d.vphone());
			if (newPhone != user->phone()) {
				user->setPhone(newPhone);
				user->setName(
					user->firstName,
					user->lastName,
					((user->isContact()
						|| user->isServiceUser()
						|| user->isSelf()
						|| user->phone().isEmpty())
						? QString()
						: Ui::FormatPhone(user->phone())),
					user->editableUsername());

				session().changes().peerUpdated(
					user,
					Data::PeerUpdate::Flag::PhoneNumber);
			}
		}
	} break;

	case mtpc_updatePeerHistoryTTL: {
		const auto &d = update.c_updatePeerHistoryTTL();
		const auto peerId = peerFromMTP(d.vpeer());
		if (const auto peer = session().data().peerLoaded(peerId)) {
			peer->setMessagesTTL(d.vttl_period().value_or_empty());
		}
	} break;

	case mtpc_updateNewEncryptedMessage:
	case mtpc_updateEncryptedChatTyping:
	case mtpc_updateEncryption:
	case mtpc_updateEncryptedMessagesRead: {
		session().secretChats().postUpdate(update);
	} break;

	case mtpc_updatePhoneCall:
	case mtpc_updatePhoneCallSignalingData:
	case mtpc_updateGroupCallParticipants:
	case mtpc_updateGroupCallChainBlocks:
	case mtpc_updateGroupCallConnection:
	case mtpc_updateGroupCall:
	case mtpc_updateGroupCallMessage:
	case mtpc_updateGroupCallEncryptedMessage:
	case mtpc_updateDeleteGroupCallMessages: {
		Core::App().calls().handleUpdate(&session(), update);
	} break;

	case mtpc_updatePeerBlocked: {
		const auto &d = update.c_updatePeerBlocked();
		if (const auto peer = session().data().peerLoaded(peerFromMTP(d.vpeer_id()))) {
			peer->setIsBlocked(d.is_blocked());
		}
	} break;

	case mtpc_updatePeerWallpaper: {
		const auto &d = update.c_updatePeerWallpaper();
		if (const auto peer = session().data().peerLoaded(peerFromMTP(d.vpeer()))) {
			if (const auto paper = d.vwallpaper()) {
				peer->setWallPaper(
					Data::WallPaper::Create(&session(), *paper),
					d.is_wallpaper_overridden());
			} else {
				peer->setWallPaper({});
			}
		}
	} break;

	case mtpc_updateBotCommands: {
		const auto &d = update.c_updateBotCommands();
		if (const auto peer = session().data().peerLoaded(peerFromMTP(d.vpeer()))) {
			const auto botId = UserId(d.vbot_id().v);
			const auto commands = Data::BotCommands{
				.userId = UserId(d.vbot_id().v),
				.commands = ranges::views::all(
					d.vcommands().v
				) | ranges::views::transform(
					Data::BotCommandFromTL
				) | ranges::to_vector,
			};

			if (const auto user = peer->asUser()) {
				if (user->isBot() && user->id == peerFromUser(botId)) {
					const auto equal = ranges::equal(
						user->botInfo->commands,
						commands.commands);
					user->botInfo->commands = commands.commands;
					if (!equal) {
						session().data().botCommandsChanged(user);
					}
				}
			} else if (const auto chat = peer->asChat()) {
				chat->setBotCommands({ commands });
			} else if (const auto megagroup = peer->asMegagroup()) {
				if (megagroup->mgInfo->setBotCommands({ commands })) {
					session().data().botCommandsChanged(megagroup);
				}
			}
		}
	} break;

	case mtpc_updateAttachMenuBots: {
		session().attachWebView().requestBots();
	} break;

	case mtpc_updateWebViewResultSent: {
		const auto &d = update.c_updateWebViewResultSent();
		session().data().webViewResultSent({ .queryId = d.vquery_id().v });
	} break;

	case mtpc_updateJoinChatWebViewDecision: {
		const auto &d = update.c_updateJoinChatWebViewDecision();
		session().data().joinChatWebViewDecision({
			.peerId = peerFromMTP(d.vpeer()),
			.queryId = uint64(d.vquery_id().v),
			.result = d.vresult(),
		});
	} break;

	case mtpc_updateBotMenuButton: {
		const auto &d = update.c_updateBotMenuButton();
		if (const auto bot = session().data().userLoaded(d.vbot_id())) {
			if (const auto info = bot->botInfo.get(); info && info->inited) {
				if (Data::ApplyBotMenuButton(info, &d.vbutton())) {
					session().data().botCommandsChanged(bot);
				}
			}
		}
	} break;

	case mtpc_updateBotProfileWidget: {
		const auto &d = update.c_updateBotProfileWidget();
		if (const auto bot = session().data().userLoaded(d.vbot_id())) {
			bot->setBotProfileWidget(
				Data::ParseBotProfileWidget(d.vwidget()));
		}
	} break;

	case mtpc_updateBotProfileWidgetData: {
		const auto &d = update.c_updateBotProfileWidgetData();
		Tgw::ApplyStateUpdate(_session, d);
	} break;

	case mtpc_updatePendingJoinRequests: {
		const auto &d = update.c_updatePendingJoinRequests();
		if (const auto peer = session().data().peerLoaded(peerFromMTP(d.vpeer()))) {
			const auto count = d.vrequests_pending().v;
			const auto &requesters = d.vrecent_requesters().v;
			if (const auto chat = peer->asChat()) {
				chat->setPendingRequestsCount(count, requesters);
			} else if (const auto channel = peer->asChannel()) {
				channel->setPendingRequestsCount(count, requesters);
			}
		}
	} break;

	case mtpc_updateNewBotConnection:
	case mtpc_updateNewAuthorization: {
		session().api().authorizations().apply(update);
	} break;

	case mtpc_updateServiceNotification: {
		const auto &d = update.c_updateServiceNotification();
		const auto text = TextWithEntities {
			qs(d.vmessage()),
			Api::EntitiesFromMTP(&session(), d.ventities().v)
		};
		if (IsForceLogoutNotification(d)) {
			Core::App().forceLogOut(&session().account(), text);
		} else if (IsWithdrawalNotification(d)) {
			return;
		} else if (d.is_popup()) {
			if (const auto show = Iv::Editor::ActiveWindowShow(&session())) {
				show->showBox(Ui::MakeInformBox(text));
			} else if (const auto show = Wallet::ActiveWindowShow(&session())) {
				show->showBox(Ui::MakeInformBox(text));
			} else {
				const auto &windows = session().windows();
				if (!windows.empty()) {
					windows.front()->window().show(Ui::MakeInformBox(text));
				}
			}
		} else {
			session().data().serviceNotification(
				text,
				d.vmedia(),
				d.is_invert_media());
			session().api().authorizations().reload();
		}
	} break;

	case mtpc_updatePrivacy: {
		const auto &d = update.c_updatePrivacy();
		const auto allChatsLoaded = [&](const MTPVector<MTPlong> &ids) {
			for (const auto &chatId : ids.v) {
				if (!session().data().chatLoaded(chatId)
					&& !session().data().channelLoaded(chatId)) {
					return false;
				}
			}
			return true;
		};
		const auto allLoaded = [&] {
			for (const auto &rule : d.vrules().v) {
				const auto loaded = rule.match([&](
					const MTPDprivacyValueAllowChatParticipants & data) {
					return allChatsLoaded(data.vchats());
				}, [&](const MTPDprivacyValueDisallowChatParticipants & data) {
					return allChatsLoaded(data.vchats());
				}, [](auto &&) { return true; });
				if (!loaded) {
					return false;
				}
			}
			return true;
		};
		session().api().userPrivacy().apply(
			d.vkey().type(),
			d.vrules(),
			allLoaded());
	} break;

	case mtpc_updatePinnedDialogs: {
		const auto &d = update.c_updatePinnedDialogs();
		const auto folderId = d.vfolder_id().value_or_empty();
		const auto loaded = !folderId
			|| (session().data().folderLoaded(folderId) != nullptr);
		const auto folder = folderId
			? session().data().folder(folderId).get()
			: nullptr;
		const auto done = [&] {
			const auto list = d.vorder();
			if (!list) {
				return false;
			}
			const auto &order = list->v;
			const auto notLoaded = [&](const MTPDialogPeer &peer) {
				return peer.match([&](const MTPDdialogPeer &data) {
					return !session().data().historyLoaded(
						peerFromMTP(data.vpeer()));
				}, [&](const MTPDdialogPeerFolder &data) {
					if (folderId) {
						LOG(("API Error: "
							"updatePinnedDialogs has nested folders."));
						return true;
					}
					return !session().data().folderLoaded(data.vfolder_id().v);
				}, [&](const MTPDdialogPeerCommunity &data) {
					const auto channelId = ChannelId(data.vcommunity_id().v);
					const auto channel
						= session().data().channelLoaded(channelId);
					return !channel
						|| !session().data().historyLoaded(channel);
				});
			};
			if (!ranges::none_of(order, notLoaded)) {
				return false;
			}
			session().data().applyPinnedChats(folder, order);
			return true;
		}();
		if (!done) {
			session().api().requestPinnedDialogs(folder);
		}
		if (!loaded) {
			session().data().histories().requestDialogEntry(folder);
		}
	} break;

	case mtpc_updateDialogPinned: {
		const auto &d = update.c_updateDialogPinned();
		const auto folderId = d.vfolder_id().value_or_empty();
		const auto folder = folderId
			? session().data().folder(folderId).get()
			: nullptr;
		const auto done = d.vpeer().match([&](const MTPDdialogPeer &data) {
			const auto id = peerFromMTP(data.vpeer());
			if (const auto history = session().data().historyLoaded(id)) {
				history->applyPinnedUpdate(d);
				return true;
			}
			DEBUG_LOG(("API Error: "
				"pinned chat not loaded for peer %1, folder: %2"
				).arg(id.value
				).arg(folderId
				));
			return false;
		}, [&](const MTPDdialogPeerFolder &data) {
			if (folderId != 0) {
				DEBUG_LOG(("API Error: Nested folders updateDialogPinned."));
				return false;
			}
			const auto id = data.vfolder_id().v;
			if (const auto folder = session().data().folderLoaded(id)) {
				folder->applyPinnedUpdate(d);
				return true;
			}
			DEBUG_LOG(("API Error: "
				"pinned folder not loaded for folderId %1, folder: %2"
				).arg(id
				).arg(folderId
				));
			return false;
		}, [&](const MTPDdialogPeerCommunity &data) {
			const auto channelId = ChannelId(data.vcommunity_id().v);
			const auto channel = session().data().channelLoaded(channelId);
			if (channel) {
				if (const auto history
						= session().data().historyLoaded(channel)) {
					history->applyPinnedUpdate(d);
					return true;
				}
			}
			return false;
		});
		if (!done) {
			session().api().requestPinnedDialogs(folder);
		}
	} break;

	case mtpc_updatePinnedSavedDialogs: {
		session().data().savedMessages().apply(
			update.c_updatePinnedSavedDialogs());
	} break;

	case mtpc_updateSavedDialogPinned: {
		session().data().savedMessages().apply(
			update.c_updateSavedDialogPinned());
	} break;

	case mtpc_updateChannel: {
		const auto &d = update.c_updateChannel();
		if (const auto channel = session().data().channelLoaded(d.vchannel_id())) {
			channel->inviter = UserId(0);
			channel->inviteViaRequest = false;
			if (channel->amIn()) {
				if (channel->isMegagroup()
					&& !channel->amCreator()
					&& !channel->hasAdminRights()) {
					channel->updateFullForced();
				}
				const auto history = channel->owner().history(channel);
				history->requestChatListMessage();
				if (!history->folderKnown()
					|| (!history->unreadCountKnown()
						&& !history->isForum())) {
					history->owner().histories().requestDialogEntry(history);
				}
				if (!channel->amCreator()) {
					session().api().chatParticipants().requestSelf(channel);
				}
			} else if (channel->isBroadcast() && !channel->isForbidden()) {
				session().api().chatParticipants().requestSelf(channel);
			}
		}
	} break;

	case mtpc_updateChannelTooLong: {
		const auto &d = update.c_updateChannelTooLong();
		if (const auto channel = session().data().channelLoaded(d.vchannel_id())) {
			const auto pts = d.vpts();
			if (!pts || channel->pts() < pts->v) {
				getChannelDifference(channel);
			}
			applyChannelTopMessageHint(channel, d);
		}
	} break;

	case mtpc_updateChannelMessageViews: {
		const auto &d = update.c_updateChannelMessageViews();
		const auto peerId = peerFromChannel(d.vchannel_id());
		if (const auto item = session().data().message(peerId, d.vid().v)) {
			if (item->changeViewsCount(d.vviews().v)) {
				session().data().notifyItemDataChange(item);
			}
		}
	} break;

	case mtpc_updateChannelMessageForwards: {
		const auto &d = update.c_updateChannelMessageForwards();
		const auto peerId = peerFromChannel(d.vchannel_id());
		if (const auto item = session().data().message(peerId, d.vid().v)) {
			item->setForwardsCount(d.vforwards().v);
		}
	} break;

	case mtpc_updateReadChannelDiscussionInbox: {
		const auto &d = update.c_updateReadChannelDiscussionInbox();
		const auto id = FullMsgId(
			peerFromChannel(d.vchannel_id()),
			d.vtop_msg_id().v);
		const auto readTillId = d.vread_max_id().v;
		session().data().updateRepliesReadTill({ id, readTillId, false });
		const auto item = session().data().message(id);
		if (item) {
			item->setCommentsInboxReadTill(readTillId);
			if (const auto post = item->lookupDiscussionPostOriginal()) {
				post->setCommentsInboxReadTill(readTillId);
			}
		}
		if (const auto broadcastId = d.vbroadcast_id()) {
			if (const auto post = session().data().message(
					peerFromChannel(*broadcastId),
					d.vbroadcast_post()->v)) {
				post->setCommentsInboxReadTill(readTillId);
			}
		}
	} break;

	case mtpc_updateReadChannelDiscussionOutbox: {
		const auto &d = update.c_updateReadChannelDiscussionOutbox();
		const auto id = FullMsgId(
			peerFromChannel(d.vchannel_id()),
			d.vtop_msg_id().v);
		const auto readTillId = d.vread_max_id().v;
		session().data().updateRepliesReadTill({ id, readTillId, true });
	} break;

	case mtpc_updateReadMonoForumInbox: {
		const auto &d = update.c_updateReadMonoForumInbox();
		const auto parentChatId = ChannelId(d.vchannel_id());
		const auto sublistPeerId = peerFromMTP(d.vsaved_peer_id());
		const auto readTillId = d.vread_max_id().v;
		session().data().updateSublistReadTill({
			parentChatId,
			sublistPeerId,
			readTillId,
			false,
		});
	} break;

	case mtpc_updateReadMonoForumOutbox: {
		const auto &d = update.c_updateReadMonoForumOutbox();
		const auto parentChatId = ChannelId(d.vchannel_id());
		const auto sublistPeerId = peerFromMTP(d.vsaved_peer_id());
		const auto readTillId = d.vread_max_id().v;
		session().data().updateSublistReadTill({
			parentChatId,
			sublistPeerId,
			readTillId,
			true,
		});
	} break;

	case mtpc_updateChannelAvailableMessages: {
		const auto &d = update.c_updateChannelAvailableMessages();
		Tgw::ClearHistoryStorage(
			&session(),
			peerFromChannel(d.vchannel_id()),
			d.vavailable_min_id().v);
		if (const auto channel = session().data().channelLoaded(d.vchannel_id())) {
			channel->setAvailableMinId(d.vavailable_min_id().v);
			if (const auto history = session().data().historyLoaded(channel)) {
				history->clearUpTill(d.vavailable_min_id().v);
			}
		}
	} break;

	case mtpc_updatePinnedForumTopic: {
		const auto &d = update.c_updatePinnedForumTopic();
		const auto peerId = peerFromMTP(d.vpeer());
		if (const auto peer = session().data().peerLoaded(peerId)) {
			const auto rootId = d.vtopic_id().v;
			if (const auto topic = peer->forumTopicFor(rootId)) {
				session().data().setChatPinned(topic, 0, d.is_pinned());
			} else if (const auto forum = peer->forum()) {
				forum->requestTopic(rootId);
			}
		}
	} break;

	case mtpc_updatePinnedForumTopics: {
		const auto &d = update.c_updatePinnedForumTopics();
		const auto peerId = peerFromMTP(d.vpeer());
		if (const auto peer = session().data().peerLoaded(peerId)) {
			if (const auto forum = peer->forum()) {
				const auto done = [&] {
					const auto list = d.vorder();
					if (!list) {
						return false;
					}
					const auto &order = list->v;
					const auto notLoaded = [&](const MTPint &topicId) {
						return !forum->topicFor(topicId.v);
					};
					if (!ranges::none_of(order, notLoaded)) {
						return false;
					}
					session().data().applyPinnedTopics(forum, order);
					return true;
				}();
				if (!done) {
					forum->reloadTopics();
				}
			}
		}
	} break;

	case mtpc_updateEditForumTopic: {
		const auto &d = update.c_updateEditForumTopic();
		const auto peerId = peerFromMTP(d.vpeer());
		if (const auto peer = session().data().peerLoaded(peerId)) {
			if (const auto topic = peer->forumTopicFor(d.vtopic_id().v)) {
				if (const auto &title = d.vtitle()) {
					topic->applyTitle(qs(*title));
				}
				if (const auto icon = d.vicon_emoji_id()) {
					topic->applyIconId(icon->v);
				}
				if (const auto closed = d.vclosed()) {
					topic->setClosed(mtpIsTrue(*closed));
				}
				if (const auto hidden = d.vhidden()) {
					topic->setHidden(mtpIsTrue(*hidden));
				}
			}
		}
	} break;

	case mtpc_updateChannelViewForumAsMessages: {
		const auto &d = update.c_updateChannelViewForumAsMessages();
		const auto id = ChannelId(d.vchannel_id());
		if (const auto channel = session().data().channelLoaded(id)) {
			channel->setViewAsMessagesFlag(mtpIsTrue(d.venabled()));
		}
	} break;

	// Pinned message.
	case mtpc_updatePinnedMessages: {
		const auto &d = update.c_updatePinnedMessages();
		updateAndApply(d.vpts().v, d.vpts_count().v, update);
	} break;

	////// Cloud sticker sets
	case mtpc_updateNewStickerSet: {
		const auto &d = update.c_updateNewStickerSet();
		d.vstickerset().match([&](const MTPDmessages_stickerSet &data) {
			session().data().stickers().newSetReceived(data);
		}, [](const MTPDmessages_stickerSetNotModified &) {
			LOG(("API Error: Unexpected messages.stickerSetNotModified."));
		});
	} break;

	case mtpc_updateStickerSetsOrder: {
		const auto &d = update.c_updateStickerSetsOrder();
		auto &stickers = session().data().stickers();
		const auto isEmoji = d.is_emojis();
		const auto isMasks = d.is_masks();
		const auto &order = d.vorder().v;
		const auto &sets = stickers.sets();
		Data::StickersSetsOrder result;
		for (const auto &item : order) {
			if (sets.find(item.v) == sets.cend()) {
				break;
			}
			result.push_back(item.v);
		}
		const auto localSize = isEmoji
			? stickers.emojiSetsOrder().size()
			: isMasks
			? stickers.maskSetsOrder().size()
			: stickers.setsOrder().size();
		if ((result.size() != localSize) || (result.size() != order.size())) {
			if (isEmoji) {
				stickers.setLastEmojiUpdate(0);
				session().api().updateCustomEmoji();
			} else if (isMasks) {
				stickers.setLastMasksUpdate(0);
				session().api().updateMasks();
			} else {
				stickers.setLastUpdate(0);
				session().api().updateStickers();
			}
		} else {
			if (isEmoji) {
				stickers.emojiSetsOrderRef() = std::move(result);
				session().local().writeInstalledCustomEmoji();
			} else if (isMasks) {
				stickers.maskSetsOrderRef() = std::move(result);
				session().local().writeInstalledMasks();
			} else {
				stickers.setsOrderRef() = std::move(result);
				session().local().writeInstalledStickers();
			}
			stickers.notifyUpdated(isEmoji
				? Data::StickersType::Emoji
				: isMasks
				? Data::StickersType::Masks
				: Data::StickersType::Stickers);
		}
	} break;

	case mtpc_updateMoveStickerSetToTop: {
		const auto &d = update.c_updateMoveStickerSetToTop();
		auto &stickers = session().data().stickers();
		const auto isEmoji = d.is_emojis();
		const auto setId = d.vstickerset().v;
		auto &order = isEmoji
			? stickers.emojiSetsOrderRef()
			: stickers.setsOrderRef();
		const auto i = ranges::find(order, setId);
		if (i == order.end()) {
			if (isEmoji) {
				stickers.setLastEmojiUpdate(0);
				session().api().updateCustomEmoji();
			} else {
				stickers.setLastUpdate(0);
				session().api().updateStickers();
			}
		} else if (i != order.begin()) {
			std::rotate(order.begin(), i, i + 1);
			if (isEmoji) {
				session().local().writeInstalledCustomEmoji();
			} else {
				session().local().writeInstalledStickers();
			}
			stickers.notifyUpdated(isEmoji
				? Data::StickersType::Emoji
				: Data::StickersType::Stickers);
		}
	} break;

	case mtpc_updateStickerSets: {
		const auto &d = update.c_updateStickerSets();
		if (d.is_emojis()) {
			session().data().stickers().setLastEmojiUpdate(0);
			session().api().updateCustomEmoji();
		} else if (d.is_masks()) {
			session().data().stickers().setLastMasksUpdate(0);
			session().api().updateMasks();
		} else {
			session().data().stickers().setLastUpdate(0);
			session().api().updateStickers();
		}
	} break;

	case mtpc_updateRecentStickers: {
		session().data().stickers().setLastRecentUpdate(0);
		session().api().updateStickers();
	} break;

	case mtpc_updateFavedStickers: {
		session().data().stickers().setLastFavedUpdate(0);
		session().api().updateStickers();
	} break;

	case mtpc_updateReadFeaturedStickers: {
		// We read some of the featured stickers, perhaps not all of them.
		// Here we don't know what featured sticker sets were read, so we
		// request all of them once again.
		session().data().stickers().setLastFeaturedUpdate(0);
		session().api().updateStickers();
	} break;

	case mtpc_updateReadFeaturedEmojiStickers: {
		session().data().stickers().setLastFeaturedEmojiUpdate(0);
		session().api().updateCustomEmoji();
	} break;

	case mtpc_updateUserEmojiStatus: {
		const auto &d = update.c_updateUserEmojiStatus();
		if (const auto user = session().data().userLoaded(d.vuser_id())) {
			user->setEmojiStatus(d.vemoji_status());
		}
	} break;

	case mtpc_updateRecentEmojiStatuses: {
		session().data().emojiStatuses().refreshRecentDelayed();
	} break;

	case mtpc_updateRecentReactions: {
		session().data().reactions().refreshRecentDelayed();
	} break;

	case mtpc_updateSavedReactionTags: {
		session().data().reactions().refreshMyTagsDelayed();
	} break;

	////// Cloud saved GIFs
	case mtpc_updateSavedGifs: {
		session().data().stickers().setLastSavedGifsUpdate(0);
		session().api().updateSavedGifs();
	} break;

	////// Cloud drafts
	case mtpc_updateDraftMessage: {
		const auto &data = update.c_updateDraftMessage();
		const auto peerId = peerFromMTP(data.vpeer());
		const auto topicRootId = data.vtop_msg_id().value_or_empty();
		const auto monoforumPeerId = data.vsaved_peer_id()
			? peerFromMTP(*data.vsaved_peer_id())
			: PeerId();
		if (!data.vtop_msg_id() && !data.vsaved_peer_id()) {
			session().api().aiComposeStyles().apply(
				session().data().peer(peerId),
				&data.vdraft());
		}
		data.vdraft().match([&](const MTPDdraftMessage &data) {
			Data::ApplyPeerCloudDraft(
				&session(),
				peerId,
				topicRootId,
				monoforumPeerId,
				data);
		}, [&](const MTPDdraftMessageEmpty &data) {
			Data::ClearPeerCloudDraft(
				&session(),
				peerId,
				topicRootId,
				monoforumPeerId,
				data.vdate().value_or_empty());
		});
	} break;

	////// Cloud langpacks
	case mtpc_updateLangPack: {
		const auto &data = update.c_updateLangPack();
		Lang::CurrentCloudManager().applyLangPackDifference(data.vdifference());
	} break;

	case mtpc_updateLangPackTooLong: {
		const auto &data = update.c_updateLangPackTooLong();
		const auto code = qs(data.vlang_code());
		if (!code.isEmpty()) {
			Lang::CurrentCloudManager().requestLangPackDifference(code);
		}
	} break;

	////// Cloud themes
	case mtpc_updateTheme: {
		const auto &data = update.c_updateTheme();
		session().data().cloudThemes().applyUpdate(data.vtheme());
	} break;

	case mtpc_updateSavedRingtones: {
		session().api().ringtones().applyUpdate();
	} break;

	case mtpc_updateAiComposeTones: {
		session().data().aiComposeTones().applyUpdate();
	} break;

	case mtpc_updateTranscribedAudio: {
		const auto &data = update.c_updateTranscribedAudio();
		_session->api().transcribes().apply(data);
	} break;

	case mtpc_updateStory: {
		_session->data().stories().apply(update.c_updateStory());
	} break;

	case mtpc_updateReadStories: {
		_session->data().stories().apply(update.c_updateReadStories());
	} break;

	case mtpc_updateStoriesStealthMode: {
		const auto &data = update.c_updateStoriesStealthMode();
		_session->data().stories().apply(data.vstealth_mode());
	} break;

	case mtpc_updateStarsBalance: {
		const auto &data = update.c_updateStarsBalance();
		_session->credits().apply(data);
	} break;

	case mtpc_updateWalletState: {
		const auto &data = update.c_updateWalletState();
		_session->wallet().applyUpdate(data);
	} break;

	case mtpc_updateSentWalletTransaction: {
		const auto &data = update.c_updateSentWalletTransaction();
		_session->wallet().applyUpdate(data);
	} break;

	case mtpc_updateWalletGaslessInfo: {
		const auto &data = update.c_updateWalletGaslessInfo();
		_session->wallet().applyUpdate(data);
	} break;

	case mtpc_updateWalletTonConnectSession: {
		const auto &data = update.c_updateWalletTonConnectSession();
		_session->wallet().applyUpdate(data);
	} break;

	case mtpc_updateWalletTonConnectPendingDisconnect: {
		const auto &data = update.c_updateWalletTonConnectPendingDisconnect();
		_session->wallet().applyUpdate(data);
	} break;

	case mtpc_updatePaidReactionPrivacy: {
		const auto &data = update.c_updatePaidReactionPrivacy();
		_session->api().globalPrivacy().updatePaidReactionShownPeer(
			Api::ParsePaidReactionShownPeer(_session, data.vprivate()));
	} break;

	case mtpc_updateStarGiftAuctionState: {
		const auto &data = update.c_updateStarGiftAuctionState();
		_session->giftAuctions().apply(data);
	} break;

	case mtpc_updateStarGiftAuctionUserState: {
		const auto &data = update.c_updateStarGiftAuctionUserState();
		_session->giftAuctions().apply(data);
	} break;

	case mtpc_updateEmojiGameInfo: {
		const auto &data = update.c_updateEmojiGameInfo();
		_session->diceStickersPacks().apply(data);
	} break;

	case mtpc_updateSimBindState: {
		const auto &data = update.c_updateSimBindState();
		const auto restricted = data.vstate().data().is_restricted();
		api().request(base::take(_simBindRequestId)).cancel();
		if (!restricted) {
			const auto startedPaused = base::take(_firstSimClear)
				&& _simRestricted.current();
			if (startedPaused || _stateRefused || _repeatStartPending) {
				repeatStart();
			}
		}
		_simRestricted = restricted;
	} break;

	case mtpc_updateAgentSettings: {
		_session->api().agentProviders().apply(
			update.c_updateAgentSettings());
	} break;

	}
}

bool IsWithdrawalNotification(const MTPDupdateServiceNotification &data) {
	return qs(data.vtype()).startsWith(u"API_WITHDRAWAL_FEATURE_DISABLED_"_q);
}

} // namespace Api
