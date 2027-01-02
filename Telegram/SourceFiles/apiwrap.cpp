/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "apiwrap.h"

#include "api/api_agent_providers.h"
#include "api/api_ai_compose_styles.h"
#include "api/api_archive.h"
#include "api/api_attached_stickers.h"
#include "api/api_authorizations.h"
#include "api/api_blocked_peers.h"
#include "api/api_bot_info.h"
#include "api/api_chat_invite.h"
#include "api/api_chat_links.h"
#include "api/api_chat_participants.h"
#include "api/api_cloud_password.h"
#include "api/api_communities.h"
#include "api/api_compose_with_ai.h"
#include "api/api_confirm_phone.h"
#include "api/api_feed_events.h"
#include "api/api_global_privacy.h"
#include "api/api_hash.h"
#include "api/api_invite_links.h"
#include "api/api_media.h"
#include "api/api_news_feed.h"
#include "api/api_news_interests.h"
#include "api/api_news_settings.h"
#include "api/api_peer_colors.h"
#include "api/api_peer_photo.h"
#include "api/api_polls.h"
#include "api/api_premium.h"
#include "api/api_reactions_notify_settings.h"
#include "api/api_read_metrics.h"
#include "api/api_rich_tasks.h"
#include "api/api_ringtones.h"
#include "api/api_self_destruct.h"
#include "api/api_sending.h"
#include "api/api_sensitive_content.h"
#include "api/api_share_themes.h"
#include "api/api_stories.h"
#include "api/api_text_entities.h"
#include "api/api_todo_lists.h"
#include "api/api_transcribes.h"
#include "api/api_unread_things.h"
#include "api/api_updates.h"
#include "api/api_user_names.h"
#include "api/api_user_privacy.h"
#include "api/api_views.h"
#include "api/api_websites.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "boxes/add_contact_box.h"
#include "boxes/premium_limits_box.h"
#include "boxes/sticker_set_box.h"
#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "core/core_cloud_password.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/credits.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/scheduled_messages.h"
#include "data/components/welcome_messages.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_stickers_settings.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_chat_participant_status.h"
#include "data/data_drafts.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_history_messages.h"
#include "data/data_media_types.h"
#include "data/data_message_reaction_id.h"
#include "data/data_premium_limits.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_music.h"
#include "data/data_saved_sublist.h"
#include "data/data_search_controller.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "history/view/controls/history_view_forward_panel.h"
#include "history/history.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "inline_bots/inline_bot_result.h"
#include "iv/editor/iv_editor_session.h"
#include "iv/iv_rich_message_serializer.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "mtproto/mtproto_config.h"
#include "secret_chats/secret_chats_contact.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_sticker_sets.h"
#include "settings/sections/settings_premium.h"
#include "speech/speech_catalog.h"
#include "speech/speech_store.h"
#include "storage/download_manager_mtproto.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "support/support_helper.h"
#include "tgw/tgw_storage.h"
#include "ui/boxes/confirm_box.h"
#include "ui/boxes/emoji_stake_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/controls/ton_common.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/item_text_options.h"
#include "window/notifications_manager.h"
#include "window/window_controller.h"
#include "window/window_lock_widgets.h"
#include "window/window_session_controller.h"

namespace {

// Save draft to the cloud with 1 sec extra delay.
constexpr auto kSaveCloudDraftTimeout = 1000;

constexpr auto kSmallDelayMs = 5;
constexpr auto kDeleteHistoryRetryLimit = 8;
constexpr auto kReadFeaturedSetsTimeout = crl::time(1000);
constexpr auto kFileLoaderQueueStopTimeout = crl::time(5000);
constexpr auto kStickersByEmojiInvalidateTimeout = crl::time(6 * 1000);
constexpr auto kNotifySettingSaveTimeout = crl::time(1000);
constexpr auto kDialogsFirstLoad = 20;
constexpr auto kDialogsPerPage = 500;
constexpr auto kStatsSessionKillTimeout = 10 * crl::time(1000);

using PhotoFileLocationId = Data::PhotoFileLocationId;
using DocumentFileLocationId = Data::DocumentFileLocationId;
using UpdatedFileReferences = Data::UpdatedFileReferences;

[[nodiscard]] bool ShouldSkipPlainDraftCloudSave(
		not_null<Main::Session*> session,
		not_null<Data::Thread*> thread) {
	const auto history = thread->owningHistory();
	const auto topicRootId = thread->topicRootId();
	const auto monoforumPeerId = thread->monoforumPeerId();
	const auto cloudDraft = history->cloudDraft(topicRootId, monoforumPeerId);
	return (Iv::Editor::IsComposeBoxOpen(
			session,
			history->peer->id,
			topicRootId,
			monoforumPeerId)
		|| (cloudDraft && cloudDraft->hasRichMessage()));
}

[[nodiscard]] EntitiesInText PartEntities(
		const TextWithEntities &text,
		int start,
		int length) {
	auto result = Ui::Text::Mid(text, start, length).entities;
	const auto changedByCut = [&](EntityInText entity) {
		// A piece would open another link or show the replacement again.
		if (entity.type() != EntityType::Url && !EntityReplacesText(entity)) {
			return false;
		}
		entity.shiftRight(start);
		return !text.entities.contains(entity);
	};
	result.erase(ranges::remove_if(result, changedByCut), result.end());
	return result;
}

[[nodiscard]] std::shared_ptr<ChatHelpers::Show> ShowForPeer(
		not_null<PeerData*> peer) {
	if (const auto window = Core::App().windowFor(peer)) {
		if (const auto controller = window->sessionController()) {
			if (&controller->session() == &peer->session()) {
				return controller->uiShow();
			}
		}
	}
	return nullptr;
}

void ShowChannelsLimitBox(not_null<PeerData*> peer) {
	if (const auto window = Core::App().windowFor(peer)) {
		window->invokeForSessionController(
			&peer->session().account(),
			peer,
			[&](not_null<Window::SessionController*> controller) {
				controller->show(Box(ChannelsLimitBox, &peer->session()));
			});
	}
}

[[nodiscard]] FileLoadTo FileLoadTaskOptions(const Api::SendAction &action) {
	const auto peer = action.history->peer;
	auto options = action.options;
	options.groupEphemeralFileReply = (peer->isChat() || peer->isMegagroup())
		&& peer->session().ephemeralMessages().isEphemeralBotReply(
			action.replyTo.messageId);
	return FileLoadTo(
		peer->id,
		options,
		action.replyTo,
		action.replaceMediaOf);
}

[[nodiscard]] std::unique_ptr<FileLoadTask> PrepareVideoCoverTask(
		not_null<Main::Session*> session,
		Ui::PreparedFile &file,
		const FileLoadTo &to) {
	return file.videoCover
		? std::make_unique<FileLoadTask>(FileLoadTask::Args{
			.session = session,
			.filepath = file.videoCover->path,
			.content = file.videoCover->content,
			.information = std::move(file.videoCover->information),
			.videoCover = nullptr,
			.type = SendMediaType::Photo,
			.to = to,
			.caption = TextWithTags(),
			.spoiler = false,
			.album = nullptr,
			.forceFile = false,
			.sendLargePhotos = false,
			.idOverride = 0,
		})
		: nullptr;
}

[[nodiscard]] QString FormatVideoTimestamp(TimeId seconds) {
	const auto minutes = seconds / 60;
	const auto hours = minutes / 60;
	return hours
		? u"%1h%2m%3s"_q.arg(hours).arg(minutes % 60).arg(seconds % 60)
		: minutes
		? u"%1m%2s"_q.arg(minutes).arg(seconds % 60)
		: QString::number(seconds);
}

[[nodiscard]] MessageIdsList SentMessageIds(
		const MTPUpdates &updates,
		PeerId peerId) {
	auto result = MessageIdsList();
	updates.match([&](const MTPDupdates &data) {
		for (const auto &update : data.vupdates().v) {
			update.match([&](const MTPDupdateMessageID &id) {
				result.push_back(FullMsgId(peerId, id.vid().v));
			}, [](const auto &) {});
		}
	}, [](const auto &) {});
	return result;
}

[[nodiscard]] std::optional<MsgRange> HistorySearchedRange(
		const Api::HistoryRequestResult &result,
		MsgRange noSkipRange,
		MsgId messageId,
		Data::LoadDirection direction) {
	if (result.type() == mtpc_messages_messagesNotModified) {
		return std::nullopt;
	}
	auto searched = noSkipRange;
	if (direction == Data::LoadDirection::Before) {
		searched.till = std::min(searched.till, messageId - 1);
	} else if (direction == Data::LoadDirection::After) {
		searched.from = std::max(searched.from, messageId + 1);
	}
	if (searched.from > searched.till) {
		return std::nullopt;
	}
	return searched;
}

} // namespace

namespace Api {

TimeId UnixtimeFromMsgId(mtpMsgId msgId) {
	return TimeId(msgId >> 32);
}

} // namespace Api

ApiWrap::ApiWrap(not_null<Main::Session*> session)
: MTP::Sender(&session->account().mtp())
, _session(session)
, _messageDataResolveDelayed([=] { resolveMessageDatas(); })
, _webPagesTimer([=] { resolveWebPages(); })
, _draftsSaveTimer([=] { saveDraftsToCloud(); })
, _featuredSetsReadTimer([=] { readFeaturedSets(); })
, _dialogsLoadState(std::make_unique<DialogsLoadState>())
, _fileLoader(std::make_unique<TaskQueue>(kFileLoaderQueueStopTimeout))
, _updateNotifyTimer([=] { sendNotifySettingsUpdates(); })
, _statsSessionKillTimer([=] { checkStatsSessions(); })
, _authorizations(std::make_unique<Api::Authorizations>(this))
, _attachedStickers(std::make_unique<Api::AttachedStickers>(this))
, _blockedPeers(std::make_unique<Api::BlockedPeers>(this))
, _cloudPassword(std::make_unique<Api::CloudPassword>(this))
, _selfDestruct(std::make_unique<Api::SelfDestruct>(this))
, _sensitiveContent(std::make_unique<Api::SensitiveContent>(this))
, _globalPrivacy(std::make_unique<Api::GlobalPrivacy>(this))
, _reactionsNotifySettings(
	std::make_unique<Api::ReactionsNotifySettings>(this))
, _userPrivacy(std::make_unique<Api::UserPrivacy>(this))
, _inviteLinks(std::make_unique<Api::InviteLinks>(this))
, _chatLinks(std::make_unique<Api::ChatLinks>(this))
, _views(std::make_unique<Api::ViewsManager>(this))
, _readMetrics(std::make_unique<Api::ReadMetrics>(this))
, _feedEvents(std::make_unique<Api::FeedEvents>(this))
, _newsReadMark(std::make_unique<Api::NewsReadMark>(this))
, _newsInterests(std::make_unique<Api::NewsInterests>(this))
, _newsSettings(std::make_unique<Api::NewsSettings>(this))
, _newsVisit(std::make_unique<Api::NewsVisit>())
, _confirmPhone(std::make_unique<Api::ConfirmPhone>(this))
, _peerPhoto(std::make_unique<Api::PeerPhoto>(this))
, _stories(std::make_unique<Api::Stories>(this))
, _polls(std::make_unique<Api::Polls>(this))
, _todoLists(std::make_unique<Api::TodoLists>(this))
, _richTasks(std::make_unique<Api::RichTasks>(this))
, _chatParticipants(std::make_unique<Api::ChatParticipants>(this))
, _communities(std::make_unique<Api::Communities>(this))
, _unreadThings(std::make_unique<Api::UnreadThings>(this))
, _ringtones(std::make_unique<Api::Ringtones>(this))
, _composeWithAi(std::make_unique<Api::ComposeWithAi>(this))
, _aiComposeStyles(std::make_unique<Api::AiComposeStyles>(this))
, _transcribes(std::make_unique<Api::Transcribes>(this))
, _premium(std::make_unique<Api::Premium>(this))
, _usernames(std::make_unique<Api::Usernames>(this))
, _websites(std::make_unique<Api::Websites>(this))
, _peerColors(std::make_unique<Api::PeerColors>(this))
, _shareThemes(std::make_unique<Api::ShareThemes>(this))
, _botInfoLocalizations(
	std::make_unique<Api::BotInfoLocalizations>())
, _agentProviders(std::make_unique<Api::AgentProviders>(this)) {
	crl::on_main(session, [=] {
		// You can't use _session->lifetime() in the constructor,
		// only queued, because it is not constructed yet.
		_session->data().chatsFilters().changed(
		) | rpl::filter([=] {
			return _session->data().chatsFilters().archiveNeeded();
		}) | rpl::on_next([=] {
			requestMoreDialogsIfNeeded();
		}, _session->lifetime());

		_reactionsNotifySettings->reload();
		setupSupportMode();
	});
}

ApiWrap::~ApiWrap() = default;

void ApiWrap::ProcessRecentSelfForwards(
		not_null<Main::Session*> session,
		const MTPUpdates &updates,
		PeerId targetPeerId,
		PeerId fromPeerId) {
	const auto newIds = SentMessageIds(updates, targetPeerId);
	if (!newIds.empty()) {
		session->data().addRecentSelfForwards({
			.fromPeerId = fromPeerId,
			.ids = newIds,
		});
	}
}

Main::Session &ApiWrap::session() const {
	return *_session;
}

Storage::Account &ApiWrap::local() const {
	return _session->local();
}

Api::Updates &ApiWrap::updates() const {
	return _session->updates();
}

void ApiWrap::setupSupportMode() {
	if (!_session->supportMode()) {
		return;
	}

	_session->settings().supportChatsTimeSliceValue(
	) | rpl::on_next([=](int seconds) {
		_dialogsLoadTill = seconds ? std::max(base::unixtime::now() - seconds, 0) : 0;
		refreshDialogsLoadBlocked();
	}, _session->lifetime());
}

void ApiWrap::requestChangelog(
		const QString &sinceVersion,
		Fn<void(const MTPUpdates &result)> callback) {
	//request(MTPhelp_GetAppChangelog(
	//	MTP_string(sinceVersion)
	//)).done(
	//	callback
	//).send();
}

void ApiWrap::requestDeepLinkInfo(
		const QString &path,
		Fn<void(TextWithEntities message, bool updateRequired)> callback) {
	request(_deepLinkInfoRequestId).cancel();
	_deepLinkInfoRequestId = request(MTPhelp_GetDeepLinkInfo(
		MTP_string(path)
	)).done([=](const MTPhelp_DeepLinkInfo &result) {
		_deepLinkInfoRequestId = 0;
		if (result.type() == mtpc_help_deepLinkInfo) {
			const auto &data = result.c_help_deepLinkInfo();
			callback(TextWithEntities{
				qs(data.vmessage()),
				Api::EntitiesFromMTP(
					_session,
					data.ventities().value_or_empty())
			}, data.is_update_app());
		}
	}).fail([=] {
		_deepLinkInfoRequestId = 0;
	}).send();
}

void ApiWrap::requestTermsUpdate() {
	if (_termsUpdateRequestId) {
		return;
	}
	const auto now = crl::now();
	if (_termsUpdateSendAt && now < _termsUpdateSendAt) {
		base::call_delayed(_termsUpdateSendAt - now, _session, [=] {
			requestTermsUpdate();
		});
		return;
	}

	constexpr auto kTermsUpdateTimeoutMin = 10 * crl::time(1000);
	constexpr auto kTermsUpdateTimeoutMax = 86400 * crl::time(1000);

	_termsUpdateRequestId = request(MTPhelp_GetTermsOfServiceUpdate(
	)).done([=](const MTPhelp_TermsOfServiceUpdate &result) {
		_termsUpdateRequestId = 0;

		const auto requestNext = [&](auto &&data) {
			const auto timeout = (data.vexpires().v - base::unixtime::now());
			_termsUpdateSendAt = crl::now() + std::clamp(
				timeout * crl::time(1000),
				kTermsUpdateTimeoutMin,
				kTermsUpdateTimeoutMax);
			requestTermsUpdate();
		};
		switch (result.type()) {
		case mtpc_help_termsOfServiceUpdateEmpty: {
			const auto &data = result.c_help_termsOfServiceUpdateEmpty();
			requestNext(data);
		} break;
		case mtpc_help_termsOfServiceUpdate: {
			const auto &data = result.c_help_termsOfServiceUpdate();
			const auto &terms = data.vterms_of_service();
			const auto &fields = terms.c_help_termsOfService();
			session().lockByTerms(
				Window::TermsLock::FromMTP(_session, fields));
			requestNext(data);
		} break;
		default: Unexpected("Type in requestTermsUpdate().");
		}
	}).fail([=] {
		_termsUpdateRequestId = 0;
		_termsUpdateSendAt = crl::now() + kTermsUpdateTimeoutMin;
		requestTermsUpdate();
	}).send();
}

void ApiWrap::acceptTerms(bytes::const_span id) {
	request(MTPhelp_AcceptTermsOfService(
		MTP_dataJSON(MTP_bytes(id))
	)).done([=] {
		requestTermsUpdate();
	}).send();
}

void ApiWrap::checkChatInvite(
		const QString &hash,
		FnMut<void(const MTPChatInvite &)> done,
		Fn<void(const MTP::Error &)> fail) {
	request(base::take(_checkInviteRequestId)).cancel();
	_checkInviteRequestId = request(MTPmessages_CheckChatInvite(
		MTP_string(hash)
	)).done(std::move(done)).fail(std::move(fail)).handleFloodErrors().send();
}

void ApiWrap::checkFilterInvite(
		const QString &slug,
		FnMut<void(const MTPchatlists_ChatlistInvite &)> done,
		Fn<void(const MTP::Error &)> fail) {
	request(base::take(_checkFilterInviteRequestId)).cancel();
	_checkFilterInviteRequestId = request(
		MTPchatlists_CheckChatlistInvite(MTP_string(slug))
	).done(std::move(done)).fail(std::move(fail)).send();
}

void ApiWrap::savePinnedOrder(Data::Folder *folder) {
	const auto &order = _session->data().pinnedChatsOrder(folder);
	const auto input = [](Dialogs::Key key) {
		if (const auto history = key.history()) {
			if (const auto channel = history->peer->asChannel()
				; channel && channel->isCommunity()) {
				return MTP_inputDialogPeerCommunity(channel->inputChannel());
			}
			return MTP_inputDialogPeer(history->peer->input());
		} else if (const auto folder = key.folder()) {
			return MTP_inputDialogPeerFolder(MTP_int(folder->id()));
		}
		Unexpected("Key type in pinnedDialogsOrder().");
	};
	auto peers = QVector<MTPInputDialogPeer>();
	peers.reserve(order.size());
	for (const auto &key : order) {
		const auto history = key.history();
		if (!history || !history->peer->isSecretChat()) {
			peers.push_back(input(key));
		}
	}
	if (peers.empty() && !order.empty()) {
		return;
	}
	request(MTPmessages_ReorderPinnedDialogs(
		MTP_flags(MTPmessages_ReorderPinnedDialogs::Flag::f_force),
		MTP_int(folder ? folder->id() : 0),
		MTP_vector(peers)
	)).send();
}

void ApiWrap::savePinnedOrder(not_null<Data::Forum*> forum) {
	const auto &order = _session->data().pinnedChatsOrder(forum);
	const auto input = [](Dialogs::Key key) {
		if (const auto topic = key.topic()) {
			return MTP_int(topic->rootId().bare);
		}
		Unexpected("Key type in pinnedDialogsOrder().");
	};
	auto topics = QVector<MTPint>();
	topics.reserve(order.size());
	ranges::transform(
		order,
		ranges::back_inserter(topics),
		input);
	request(MTPmessages_ReorderPinnedForumTopics(
		MTP_flags(MTPmessages_ReorderPinnedForumTopics::Flag::f_force),
		forum->peer()->input(),
		MTP_vector(topics)
	)).done([=](const MTPUpdates &result) {
		applyUpdates(result);
	}).send();
}

void ApiWrap::savePinnedOrder(not_null<Data::SavedMessages*> saved) {
	if (saved->parentChat()) {
		return;
	}
	const auto &order = _session->data().pinnedChatsOrder(saved);
	const auto input = [](Dialogs::Key key) {
		if (const auto sublist = key.sublist()) {
			return MTP_inputDialogPeer(sublist->sublistPeer()->input());
		}
		Unexpected("Key type in pinnedDialogsOrder().");
	};
	auto peers = QVector<MTPInputDialogPeer>();
	peers.reserve(order.size());
	ranges::transform(
		order,
		ranges::back_inserter(peers),
		input);
	request(MTPmessages_ReorderPinnedSavedDialogs(
		MTP_flags(MTPmessages_ReorderPinnedSavedDialogs::Flag::f_force),
		MTP_vector(peers)
	)).send();
}

void ApiWrap::toggleHistoryArchived(
		not_null<History*> history,
		bool archived,
		Fn<void()> callback) {
	toggleHistoriesArchived({ history }, archived, std::move(callback));
}

void ApiWrap::toggleHistoriesArchived(
		const std::vector<not_null<History*>> &all,
		bool archived,
		Fn<void()> callback) {
	auto histories = std::vector<not_null<History*>>();
	histories.reserve(all.size());
	for (const auto &history : all) {
		if (!history->peer->isSecretChat()) {
			histories.push_back(history);
		} else if (archived) {
			history->setFolder(_session->data().folder(Data::Folder::kId));
		} else {
			history->clearFolder();
		}
	}
	if (histories.empty()) {
		if (!all.empty() && callback) {
			callback();
		}
		return;
	}
	const auto archiveId = Data::Folder::kId;
	auto peers = QVector<MTPInputFolderPeer>();
	peers.reserve(histories.size());
	auto pinned = false;
	auto &pending = _historyArchivedRequests;
	const auto after = pending.empty()
		? mtpRequestId()
		: ranges::max(pending | ranges::views::values);
	for (const auto &history : histories) {
		pinned |= history->isPinnedDialog(0);
		peers.push_back(
			MTP_inputFolderPeer(
				history->peer->input(),
				MTP_int(archived ? archiveId : 0)));
	}
	const auto move = [=](not_null<History*> history, bool toArchive) {
		if (toArchive) {
			history->setFolder(_session->data().folder(archiveId));
		} else {
			history->clearFolder();
		}
	};
	const auto finish = [=](mtpRequestId id, bool success) {
		auto applied = false;
		for (const auto &history : histories) {
			const auto i = _historyArchivedRequests.find(history);
			if (i == end(_historyArchivedRequests) || i->second != id) {
				continue;
			}
			_historyArchivedRequests.erase(i);
			applied = true;
			if (!success && bool(history->folder()) == archived) {
				move(history, !archived);
				_session->data().histories().requestDialogEntry(history);
			}
		}
		if (applied && !success && pinned) {
			reloadPinnedDialogs(archived
				? nullptr
				: _session->data().folder(archiveId).get());
		}
		if (applied && success && callback) {
			callback();
		}
	};
	const auto edit = MTP_vector<MTPInputFolderPeer>(std::move(peers));
	const auto id = request(MTPfolders_EditPeerFolders(edit)).done([=](
			const MTPUpdates &result,
			mtpRequestId id) {
		applyUpdates(Api::FilterArchiveUpdates(result, histories, archived));
		finish(id, true);
	}).fail([=](const MTP::Error &error, mtpRequestId id) {
		finish(id, false);
	}).afterRequest(after).send();
	for (const auto &history : histories) {
		pending[history] = id;
		move(history, archived);
	}
	if (pinned) {
		_session->data().notifyPinnedDialogsOrderUpdated();
	}
}

void ApiWrap::sendMessageFail(
		const MTP::Error &error,
		not_null<PeerData*> peer,
		uint64 randomId,
		FullMsgId itemId) {
	sendMessageFail(error.type(), peer, randomId, itemId);
}

void ApiWrap::sendMessageFail(
		const QString &error,
		not_null<PeerData*> peer,
		uint64 randomId,
		FullMsgId itemId,
		std::shared_ptr<Ui::Show> reportTo,
		bool keepScheduled) {
	const auto show = reportTo ? reportTo : ShowForPeer(peer);
	const auto paidStarsPrefix = u"ALLOW_PAYMENT_REQUIRED_"_q;
	if (show && error == u"PEER_FLOOD"_q) {
		show->showBox(
			Ui::MakeInformBox(
				PeerFloodErrorText(&session(), PeerFloodType::Send)),
			Ui::LayerOption::CloseOther);
	} else if (show && error == u"USER_BANNED_IN_CHANNEL"_q) {
		const auto link = tr::link(
			tr::lng_cant_more_info(tr::now),
			session().createInternalLinkFull(u"spambot"_q));
		show->showBox(
			Ui::MakeInformBox(
				tr::lng_error_public_groups_denied(
					tr::now,
					lt_more_info,
					link,
					tr::marked)),
			Ui::LayerOption::CloseOther);
	} else if (error.startsWith(u"SLOWMODE_WAIT_"_q)) {
		const auto chop = u"SLOWMODE_WAIT_"_q.size();
		const auto left = base::StringViewMid(error, chop).toInt();
		if (const auto channel = peer->asChannel()) {
			const auto seconds = channel->slowmodeSeconds();
			if (seconds >= left) {
				channel->growSlowmodeLastMessage(
					base::unixtime::now() - (left - seconds));
			} else {
				requestFullPeer(peer);
			}
		}
	} else if (error == u"SCHEDULE_STATUS_PRIVATE"_q) {
		auto &scheduled = _session->scheduledMessages();
		Assert(peer->isUser());
		if (const auto item = scheduled.lookupItem(peer->id, itemId.msg)) {
			if (!keepScheduled) {
				scheduled.removeSending(item);
			}
			if (show) {
				show->showBox(
					Ui::MakeInformBox(tr::lng_cant_do_this()),
					Ui::LayerOption::CloseOther);
			}
		}
	} else if (show && error == u"CHAT_FORWARDS_RESTRICTED"_q) {
		show->showToast(peer->isBroadcast()
			? tr::lng_error_noforwards_channel(tr::now)
			: peer->isUser()
			? tr::lng_error_noforwards_user(tr::now)
			: tr::lng_error_noforwards_group(tr::now), kJoinErrorDuration);
	} else if (error == u"PREMIUM_ACCOUNT_REQUIRED"_q) {
		Settings::ShowPremium(&session(), "premium_stickers");
	} else if (error == u"SCHEDULE_TOO_MUCH"_q) {
		auto &scheduled = _session->scheduledMessages();
		const auto item = scheduled.lookupItem(peer->id, itemId.msg);
		if (item && !keepScheduled) {
			scheduled.removeSending(item);
		}
		if (show) {
			show->showToast(tr::lng_error_schedule_limit(tr::now));
		}
	} else if (error.startsWith(paidStarsPrefix)) {
		if (show) {
			show->showToast(
				u"Payment requirements changed. Please, try again."_q);
		}
		if (const auto stars = error.mid(paidStarsPrefix.size()).toInt()) {
			if (const auto user = peer->asUser()) {
				user->setStarsPerMessage(stars);
			} else if (const auto channel = peer->asChannel()) {
				channel->setStarsPerMessage(stars);
			}
		}
		peer->updateFull();
	} else if (error == u"BALANCE_TOO_LOW"_q) {
		const auto item = _session->data().message(itemId);
		const auto stake = (item && item->media())
			? item->media()->diceGameOutcome().stakeNanoTon
			: int64(0);
		if (stake > 0) {
			const auto required = CreditsAmount(
				stake / Ui::kNanosInOne,
				stake % Ui::kNanosInOne,
				CreditsType::Ton);
			if (randomId) {
				_session->data().unregisterMessageRandomId(randomId);
			}
			item->destroy();
			if (show) {
				show->show(Box(
					Ui::InsufficientTonBox,
					_session,
					required));
			}
			return;
		} else if (show) {
			show->showToast(error);
		}
	} else if (show) {
		show->showToast(error);
	}
	if (const auto item = _session->data().message(itemId)) {
		Assert(randomId != 0);
		_session->data().unregisterMessageRandomId(randomId);
		item->sendFailed();

		if (error == u"TOPIC_CLOSED"_q) {
			if (const auto topic = item->topic()) {
				topic->setClosed(true);
			}
		}
	}
	if (itemId) {
		_session->data().histories().checkReplyTargetSent(itemId, MsgId());
	}
}

void ApiWrap::requestMessageData(
		PeerData *peer,
		MsgId msgId,
		Fn<void()> done) {
	if (peer && peer->isSecretChat()) {
		if (done) {
			crl::on_main(_session, std::move(done));
		}
		return;
	}
	auto &requests = (peer && peer->isChannel())
		? _channelMessageDataRequests[peer->asChannel()][msgId]
		: _messageDataRequests[msgId];
	if (done) {
		requests.callbacks.push_back(std::move(done));
	}
	if (!requests.requestId) {
		_messageDataResolveDelayed.call();
	}
}

QVector<MTPInputMessage> ApiWrap::collectMessageIds(
		const MessageDataRequests &requests) {
	auto result = QVector<MTPInputMessage>();
	result.reserve(requests.size());
	for (const auto &[msgId, request] : requests) {
		if (request.requestId > 0) {
			continue;
		}
		result.push_back(MTP_inputMessageID(MTP_int(msgId)));
	}
	return result;
}

auto ApiWrap::messageDataRequests(ChannelData *channel, bool onlyExisting)
-> MessageDataRequests* {
	if (!channel) {
		return &_messageDataRequests;
	}
	const auto i = _channelMessageDataRequests.find(channel);
	if (i != end(_channelMessageDataRequests)) {
		return &i->second;
	} else if (onlyExisting) {
		return nullptr;
	}
	return &_channelMessageDataRequests.emplace(
		channel,
		MessageDataRequests()
	).first->second;
}

void ApiWrap::resolveMessageDatas() {
	if (_messageDataRequests.empty() && _channelMessageDataRequests.empty()) {
		return;
	}

	const auto ids = collectMessageIds(_messageDataRequests);
	if (!ids.isEmpty()) {
		const auto requestId = request(MTPmessages_GetMessages(
			MTP_vector<MTPInputMessage>(ids)
		)).done([=](
				const MTPmessages_Messages &result,
				mtpRequestId requestId) {
			_session->data().processExistingMessages(nullptr, result);
			finalizeMessageDataRequest(nullptr, requestId);
		}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
			finalizeMessageDataRequest(nullptr, requestId);
		}).afterDelay(kSmallDelayMs).send();

		for (auto &[msgId, request] : _messageDataRequests) {
			if (request.requestId > 0) {
				continue;
			}
			request.requestId = requestId;
		}
	}
	for (auto j = _channelMessageDataRequests.begin(); j != _channelMessageDataRequests.cend();) {
		if (j->second.empty()) {
			j = _channelMessageDataRequests.erase(j);
			continue;
		}
		const auto ids = collectMessageIds(j->second);
		if (!ids.isEmpty()) {
			const auto channel = j->first;
			const auto requestId = request(MTPchannels_GetMessages(
				channel->inputChannel(),
				MTP_vector<MTPInputMessage>(ids)
			)).done([=](
					const MTPmessages_Messages &result,
					mtpRequestId requestId) {
				_session->data().processExistingMessages(channel, result);
				finalizeMessageDataRequest(channel, requestId);
			}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
				finalizeMessageDataRequest(channel, requestId);
			}).afterDelay(kSmallDelayMs).send();

			for (auto &[msgId, request] : j->second) {
				if (request.requestId > 0) {
					continue;
				}
				request.requestId = requestId;
			}
		}
		++j;
	}
}

void ApiWrap::finalizeMessageDataRequest(
		ChannelData *channel,
		mtpRequestId requestId) {
	auto requests = messageDataRequests(channel, true);
	if (!requests) {
		return;
	}
	auto callbacks = std::vector<Fn<void()>>();
	for (auto i = requests->begin(); i != requests->cend();) {
		if (i->second.requestId == requestId) {
			auto &list = i->second.callbacks;
			if (callbacks.empty()) {
				callbacks = std::move(list);
			} else {
				callbacks.insert(
					end(callbacks),
					std::make_move_iterator(begin(list)),
					std::make_move_iterator(end(list)));
			}
			i = requests->erase(i);
		} else {
			++i;
		}
	}
	if (channel && requests->empty()) {
		_channelMessageDataRequests.remove(channel);
	}
	for (const auto &callback : callbacks) {
		callback();
	}
}

QString ApiWrap::exportDirectMessageLink(
		not_null<HistoryItem*> item,
		bool inRepliesContext,
		bool forceNonPublicLink,
		std::optional<TimeId> videoTimestamp) {
	Expects(item->history()->peer->isChannel());

	const auto itemId = item->fullId();
	const auto channel = item->history()->peer->asChannel();
	const auto fallback = [&] {
		auto linkChannel = channel;
		auto linkItemId = item->id;
		auto linkCommentId = MsgId();
		auto linkThreadId = MsgId();
		auto linkThreadIsTopic = false;
		if (inRepliesContext) {
			linkThreadIsTopic = item->history()->isForum();
			const auto rootId = linkThreadIsTopic
				? item->topicRootId()
				: item->replyToTop();
			if (rootId) {
				const auto root = item->history()->owner().message(
					channel->id,
					rootId);
				const auto sender = root
					? root->discussionPostOriginalSender()
					: nullptr;
				if (sender && sender->hasUsername() && !forceNonPublicLink) {
					// Comment to a public channel.
					const auto forwarded = root->Get<HistoryMessageForwarded>();
					linkItemId = forwarded->savedFromMsgId;
					if (linkItemId) {
						linkChannel = sender;
						linkCommentId = item->id;
					} else {
						linkItemId = item->id;
					}
				} else {
					// Reply in a thread, maybe comment in a private channel.
					linkThreadId = rootId;
				}
			}
		}
		const auto base = (linkChannel->hasUsername() && !forceNonPublicLink)
			? linkChannel->username()
			: "c/" + QString::number(peerToChannel(linkChannel->id).bare);
		const auto post = QString::number(linkItemId.bare);
		const auto query = base
			+ '/'
			+ (linkCommentId
				? (post + "?comment=" + QString::number(linkCommentId.bare))
				: (linkThreadId && !linkThreadIsTopic)
				? (post + "?thread=" + QString::number(linkThreadId.bare))
				: linkThreadId
				? (QString::number(linkThreadId.bare) + '/' + post)
				: post);
		return session().createInternalLinkFull(query);
	};
	if (forceNonPublicLink) {
		return fallback();
	}
	const auto i = _unlikelyMessageLinks.find(itemId);
	const auto current = (i != end(_unlikelyMessageLinks))
		? i->second
		: fallback();
	request(MTPchannels_ExportMessageLink(
		MTP_flags(inRepliesContext
			? MTPchannels_ExportMessageLink::Flag::f_thread
			: MTPchannels_ExportMessageLink::Flag(0)),
		channel->inputChannel(),
		MTP_int(item->id)
	)).done([=](const MTPExportedMessageLink &result) {
		const auto link = qs(result.data().vlink());
		if (current != link) {
			_unlikelyMessageLinks.emplace_or_assign(itemId, link);
		}
	}).send();
	const auto addTimestamp = channel->hasUsername()
		&& !inRepliesContext
		&& videoTimestamp.has_value();
	const auto addedSeparator = (current.indexOf('?') >= 0) ? '&' : '?';
	const auto addedTimestamp = addTimestamp
		? (addedSeparator + u"t="_q + FormatVideoTimestamp(*videoTimestamp))
		: QString();
	return current + addedTimestamp;
}

QString ApiWrap::directStoryLink(not_null<Data::Story*> story) const {
	const auto storyId = story->fullId();
	const auto fallback = [&] {
		const auto base = story->peer()->username();
		const auto id = story->call()
			? u"live"_q
			: QString::number(storyId.story);
		const auto query = base + "/s/" + id;
		return session().createInternalLinkFull(query);
	};
	const auto i = _unlikelyStoryLinks.find(storyId);
	return (i != end(_unlikelyStoryLinks)) ? i->second : fallback();
}

QString ApiWrap::exportDirectStoryLink(not_null<Data::Story*> story) {
	const auto storyId = story->fullId();
	const auto peer = story->peer();
	const auto current = directStoryLink(story);
	request(MTPstories_ExportStoryLink(
		peer->input(),
		MTP_int(story->id())
	)).done([=](const MTPExportedStoryLink &result) {
		const auto link = qs(result.data().vlink());
		if (current != link) {
			_unlikelyStoryLinks.emplace_or_assign(storyId, link);
		}
	}).send();
	return current;
}

void ApiWrap::requestContacts() {
	if (_session->data().contactsLoaded().current() || _contactsRequestId) {
		return;
	}
	_contactsRequestId = request(MTPcontacts_GetContacts(
		MTP_long(0) // hash
	)).done([=](const MTPcontacts_Contacts &result) {
		_contactsRequestId = 0;
		if (result.type() == mtpc_contacts_contactsNotModified) {
			return;
		}
		Assert(result.type() == mtpc_contacts_contacts);
		const auto &d = result.c_contacts_contacts();
		_session->data().processUsers(d.vusers());
		for (const auto &contact : d.vcontacts().v) {
			if (contact.type() != mtpc_contact) continue;

			const auto userId = UserId(contact.c_contact().vuser_id());
			if (userId == _session->userId()) {
				_session->user()->setIsContact(true);
			}
		}
		_session->data().contactsLoaded() = true;
	}).fail([=] {
		_contactsRequestId = 0;
	}).send();
}

void ApiWrap::requestDialogs(Data::Folder *folder) {
	if (folder && !_foldersLoadState.contains(folder)) {
		_foldersLoadState.emplace(folder, DialogsLoadState());
	}
	requestMoreDialogs(folder);
}

void ApiWrap::requestMoreDialogs(Data::Folder *folder) {
	const auto state = dialogsLoadState(folder);
	if (!state) {
		return;
	} else if (state->requestId) {
		return;
	} else if (_dialogsLoadBlockedByDate.current()) {
		return;
	}

	const auto firstLoad = !state->offsetDate;
	const auto loadCount = firstLoad ? kDialogsFirstLoad : kDialogsPerPage;
	const auto flags = MTPmessages_GetDialogs::Flag::f_exclude_pinned
		| MTPmessages_GetDialogs::Flag::f_folder_id;
	const auto hash = uint64(0);
	state->requestId = request(MTPmessages_GetDialogs(
		MTP_flags(flags),
		MTP_int(folder ? folder->id() : 0),
		MTP_int(state->offsetDate),
		MTP_int(state->offsetId),
		(state->offsetPeer
			? state->offsetPeer->input()
			: MTP_inputPeerEmpty()),
		MTP_int(loadCount),
		MTP_long(hash)
	)).done([=](const MTPmessages_Dialogs &result) {
		const auto state = dialogsLoadState(folder);
		const auto count = result.match([](
				const MTPDmessages_dialogsNotModified &) {
			LOG(("API Error: not-modified received for requested dialogs."));
			return 0;
		}, [&](const MTPDmessages_dialogs &data) {
			if (state) {
				state->listReceived = true;
				dialogsLoadFinish(folder); // may kill 'state'.
			}
			return int(data.vdialogs().v.size());
		}, [&](const MTPDmessages_dialogsSlice &data) {
			updateDialogsOffset(
				folder,
				data.vdialogs().v,
				data.vmessages().v);
			return data.vcount().v;
		});
		result.match([](const MTPDmessages_dialogsNotModified & data) {
			LOG(("API Error: not-modified received for requested dialogs."));
		}, [&](const auto &data) {
			_session->data().processUsers(data.vusers());
			_session->data().processChats(data.vchats());
			Data::ApplyResponseTopics(
				&_session->data(),
				data.vtopics(),
				data.vmessages().v);
			_session->data().applyDialogs(
				folder,
				data.vmessages().v,
				data.vdialogs().v,
				count);
		});

		if (!folder
			&& (!_dialogsLoadState || !_dialogsLoadState->listReceived)) {
			refreshDialogsLoadBlocked();
		}
		requestMoreDialogsIfNeeded();
		_session->data().chatsListChanged(folder);
		if (!folder && firstLoad) {
			_initialDialogs = InitialDialogs::FirstPage;
		}
	}).fail([=] {
		dialogsLoadState(folder)->requestId = 0;
	}).send();

	if (!state->pinnedReceived) {
		requestPinnedDialogs(folder);
	}
	if (!folder) {
		refreshDialogsLoadBlocked();
	}
}

void ApiWrap::refreshDialogsLoadBlocked() {
	_dialogsLoadMayBlockByDate = _dialogsLoadState
		&& !_dialogsLoadState->listReceived
		&& (_dialogsLoadTill > 0);
	_dialogsLoadBlockedByDate = _dialogsLoadState
		&& !_dialogsLoadState->listReceived
		&& !_dialogsLoadState->requestId
		&& (_dialogsLoadTill > 0)
		&& (_dialogsLoadState->offsetDate > 0)
		&& (_dialogsLoadState->offsetDate <= _dialogsLoadTill);
}

void ApiWrap::requestMoreDialogsIfNeeded() {
	const auto dialogsReady = !_dialogsLoadState
		|| _dialogsLoadState->listReceived;
	if (_session->data().chatsFilters().loadNextExceptions(dialogsReady)) {
		return;
	} else if (_dialogsLoadState && !_dialogsLoadState->listReceived) {
		if (_dialogsLoadState->requestId) {
			return;
		}
		requestDialogs(nullptr);
	} else if (const auto folder = _session->data().folderLoaded(
			Data::Folder::kId)) {
		if (_session->data().chatsFilters().archiveNeeded()) {
			requestMoreDialogs(folder);
		}
	}
	requestContacts();
	_session->data().shortcutMessages().preloadShortcuts();
}

void ApiWrap::updateDialogsOffset(
		Data::Folder *folder,
		const QVector<MTPDialog> &dialogs,
		const QVector<MTPMessage> &messages) {
	auto lastDate = TimeId(0);
	auto lastPeer = PeerId(0);
	auto lastMsgId = MsgId(0);
	for (const auto &dialog : ranges::views::reverse(dialogs)) {
		dialog.match([&](const MTPDdialog &dialog) {
			const auto peer = peerFromMTP(dialog.vpeer());
			const auto messageId = dialog.vtop_message().v;
			if (!peer || !messageId) {
				return;
			}
			if (!lastPeer) {
				lastPeer = peer;
			}
			if (!lastMsgId) {
				lastMsgId = messageId;
			}
			for (const auto &message : ranges::views::reverse(messages)) {
				if (IdFromMessage(message) == messageId
					&& PeerFromMessage(message) == peer) {
					if (const auto date = DateFromMessage(message)) {
						lastDate = date;
					}
					return;
				}
			}
		}, [&](const MTPDdialogFolder &) {
		}, [&](const MTPDdialogCommunity &) {
		});
		if (lastDate) {
			break;
		}
	}
	if (const auto state = dialogsLoadState(folder)) {
		if (lastDate) {
			state->offsetDate = lastDate;
			state->offsetId = lastMsgId;
			state->offsetPeer = _session->data().peer(lastPeer);
			state->requestId = 0;
		} else {
			state->listReceived = true;
			dialogsLoadFinish(folder);
		}
	}
}

auto ApiWrap::dialogsLoadState(Data::Folder *folder) -> DialogsLoadState* {
	if (!folder) {
		return _dialogsLoadState.get();
	}
	const auto i = _foldersLoadState.find(folder);
	return (i != end(_foldersLoadState)) ? &i->second : nullptr;
}

void ApiWrap::dialogsLoadFinish(Data::Folder *folder) {
	const auto notify = [&] {
		Core::App().postponeCall(crl::guard(_session, [=] {
			_session->data().chatsListDone(folder);
		}));
	};
	const auto state = dialogsLoadState(folder);
	if (!state || !state->listReceived || !state->pinnedReceived) {
		return;
	}
	if (folder) {
		_foldersLoadState.remove(folder);
		notify();
	} else {
		_dialogsLoadState = nullptr;
		notify();
	}
}

void ApiWrap::requestPinnedDialogs(Data::Folder *folder) {
	const auto state = dialogsLoadState(folder);
	if (!state || state->pinnedReceived || state->pinnedRequestId) {
		return;
	}

	state->pinnedRequestId = sendPinnedDialogsRequest(folder, [=] {
		if (const auto state = dialogsLoadState(folder)) {
			state->pinnedRequestId = 0;
			state->pinnedReceived = true;
			dialogsLoadFinish(folder);
		}
	});
}

void ApiWrap::reloadPinnedDialogs(Data::Folder *folder) {
	if (!_pinnedDialogsReloads.emplace(folder).second) {
		return;
	}
	sendPinnedDialogsRequest(folder, [=] {
		_pinnedDialogsReloads.remove(folder);
	});
}

void ApiWrap::retryPinnedDialogsIfRefused() {
	if (base::take(_pinnedDialogsRefused)) {
		reloadPinnedDialogs();
	}
}

mtpRequestId ApiWrap::sendPinnedDialogsRequest(
		Data::Folder *folder,
		Fn<void()> finish) {
	return request(MTPmessages_GetPinnedDialogs(
		MTP_int(folder ? folder->id() : 0)
	)).done([=](const MTPmessages_PeerDialogs &result) {
		finish();
		result.match([&](const MTPDmessages_peerDialogs &data) {
			_session->data().processUsers(data.vusers());
			_session->data().processChats(data.vchats());
			Data::ApplyResponseTopics(
				&_session->data(),
				data.vtopics(),
				data.vmessages().v);
			_session->data().clearPinnedChats(folder);
			_session->data().applyDialogs(
				folder,
				data.vmessages().v,
				data.vdialogs().v);
			_session->data().chatsListChanged(folder);
			_session->data().notifyPinnedDialogsOrderUpdated();
			if (!folder
				&& _initialDialogs.current() == InitialDialogs::Waiting
				&& !data.vdialogs().v.isEmpty()) {
				_initialDialogs = InitialDialogs::Pinned;
			}
		});
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if (!folder
			&& _dialogsLoadState
			&& _dialogsLoadState->pinnedRequestId == requestId) {
			_pinnedDialogsRefused = true;
		}
		finish();
	}).send();
}

void ApiWrap::requestMoreBlockedByDateDialogs() {
	if (!_dialogsLoadState) {
		return;
	}
	const auto max = _session->settings().supportChatsTimeSlice();
	_dialogsLoadTill = _dialogsLoadState->offsetDate
		? (_dialogsLoadState->offsetDate - max)
		: (base::unixtime::now() - max);
	refreshDialogsLoadBlocked();
	requestDialogs();
}

rpl::producer<bool> ApiWrap::dialogsLoadMayBlockByDate() const {
	return _dialogsLoadMayBlockByDate.value();
}

rpl::producer<bool> ApiWrap::dialogsLoadBlockedByDate() const {
	return _dialogsLoadBlockedByDate.value();
}

void ApiWrap::requestWallPaper(
		const QString &slug,
		Fn<void(const Data::WallPaper &)> done,
		Fn<void()> fail) {
	if (_wallPaperSlug != slug) {
		_wallPaperSlug = slug;
		if (_wallPaperRequestId) {
			request(base::take(_wallPaperRequestId)).cancel();
		}
	}
	_wallPaperDone = std::move(done);
	_wallPaperFail = std::move(fail);
	if (_wallPaperRequestId) {
		return;
	}
	_wallPaperRequestId = request(MTPaccount_GetWallPaper(
		MTP_inputWallPaperSlug(MTP_string(slug))
	)).done([=](const MTPWallPaper &result) {
		_wallPaperRequestId = 0;
		_wallPaperSlug = QString();
		if (const auto paper = Data::WallPaper::Create(_session, result)) {
			if (const auto done = base::take(_wallPaperDone)) {
				done(*paper);
			}
		} else if (const auto fail = base::take(_wallPaperFail)) {
			fail();
		}
	}).fail([=](const MTP::Error &error) {
		_wallPaperRequestId = 0;
		_wallPaperSlug = QString();
		if (const auto fail = base::take(_wallPaperFail)) {
			fail();
		}
	}).send();
}

void ApiWrap::requestFullPeer(not_null<PeerData*> peer) {
	if (const auto user = peer->secretChatUser()) {
		requestFullPeer(user);
		return;
	} else if (_fullPeerRequests.contains(peer)) {
		return;
	} else if (!peer->isUser() && !peer->barSettings().has_value()) {
		requestPeerSettings(peer);
	}

	const auto requestId = [&] {
		const auto failHandler = [=](const MTP::Error &error) {
			_fullPeerRequests.remove(peer);
			migrateFail(peer, error.type());
		};
		if (const auto user = peer->asUser()) {
			if (_session->supportMode()) {
				_session->supportHelper().refreshInfo(user);
			}
			return request(MTPusers_GetFullUser(
				user->inputUser()
			)).done([=](const MTPusers_UserFull &result) {
				result.match([&](const MTPDusers_userFull &data) {
					_session->data().processUsers(data.vusers());
					_session->data().processChats(data.vchats());
				});
				gotUserFull(user, result);
			}).fail(failHandler).send();
		} else if (const auto chat = peer->asChat()) {
			return request(MTPmessages_GetFullChat(
				chat->inputChat()
			)).done([=](const MTPmessages_ChatFull &result) {
				gotChatFull(peer, result);
			}).fail(failHandler).send();
		} else if (const auto channel = peer->asChannel()) {
			return request(MTPchannels_GetFullChannel(
				channel->inputChannel()
			)).done([=](const MTPmessages_ChatFull &result) {
				gotChatFull(peer, result);
				migrateDone(channel, channel);
			}).fail(failHandler).send();
		}
		Unexpected("Peer type in requestFullPeer.");
	}();
	_fullPeerRequests.emplace(peer, requestId);
}

void ApiWrap::reloadFullPeer(not_null<PeerData*> peer) {
	// Force a fresh full-peer fetch even if one is already in flight, so the
	// result reflects the latest server state instead of a possibly stale
	// in-flight response (used after a mutation like approving a join request).
	if (const auto i = _fullPeerRequests.find(peer)
		; i != end(_fullPeerRequests)) {
		request(i->second).cancel();
		_fullPeerRequests.erase(i);
	}
	requestFullPeer(peer);
}

void ApiWrap::processFullPeer(
		not_null<PeerData*> peer,
		const MTPmessages_ChatFull &result) {
	gotChatFull(peer, result);
}

void ApiWrap::gotChatFull(
		not_null<PeerData*> peer,
		const MTPmessages_ChatFull &result) {
	const auto &d = result.c_messages_chatFull();
	_session->data().applyMaximumChatVersions(d.vchats());

	_session->data().processUsers(d.vusers());
	_session->data().processChats(d.vchats());

	d.vfull_chat().match([&](const MTPDchatFull &data) {
		if (const auto chat = peer->asChat()) {
			Data::ApplyChatUpdate(chat, data);
		} else {
			LOG(("MTP Error: bad type in gotChatFull for channel: %1"
				).arg(d.vfull_chat().type()));
		}
	}, [&](const MTPDchannelFull &data) {
		if (const auto channel = peer->asChannel()) {
			Data::ApplyChannelUpdate(channel, data);
		} else {
			LOG(("MTP Error: bad type in gotChatFull for chat: %1"
				).arg(d.vfull_chat().type()));
		}
	}, [&](const MTPDcommunityFull &data) {
		if (const auto channel = peer->asChannel()) {
			Data::ApplyCommunityUpdate(channel, data);
		} else {
			LOG(("MTP Error: bad type in gotChatFull for chat: %1"
				).arg(d.vfull_chat().type()));
		}
	});

	_fullPeerRequests.remove(peer);
	_session->changes().peerUpdated(
		peer,
		Data::PeerUpdate::Flag::FullInfo);
}

void ApiWrap::gotUserFull(
		not_null<UserData*> user,
		const MTPusers_UserFull &result) {
	result.match([&](const MTPDusers_userFull &data) {
		data.vfull_user().match([&](const MTPDuserFull &fields) {
			if (user == _session->user() && !_session->validateSelf(fields.vid().v)) {
				constexpr auto kRequestUserAgainTimeout = crl::time(10000);
				base::call_delayed(kRequestUserAgainTimeout, _session, [=] {
					requestFullPeer(user);
				});
				return;
			}
			Data::ApplyUserUpdate(user, fields);
		});
	});
	_fullPeerRequests.remove(user);
	_session->changes().peerUpdated(
		user,
		Data::PeerUpdate::Flag::FullInfo);
}

void ApiWrap::requestPeerSettings(not_null<PeerData*> peer) {
	if (!_requestedPeerSettings.emplace(peer).second) {
		return;
	} else if (peer->isMonoforum() || peer->isSecretChat()) {
		peer->setBarSettings(PeerBarSettings());
		_requestedPeerSettings.erase(peer);
		return;
	}
	request(MTPmessages_GetPeerSettings(
		peer->input()
	)).done([=](const MTPmessages_PeerSettings &result) {
		result.match([&](const MTPDmessages_peerSettings &data) {
			_session->data().processUsers(data.vusers());
			_session->data().processChats(data.vchats());
			peer->setBarSettings(data.vsettings());
			_requestedPeerSettings.erase(peer);
		});
	}).fail([=] {
		peer->setBarSettings(PeerBarSettings());
		_requestedPeerSettings.erase(peer);
	}).send();
}

void ApiWrap::migrateChat(
		not_null<ChatData*> chat,
		FnMut<void(not_null<ChannelData*>)> done,
		Fn<void(const QString &)> fail) {
	const auto callback = [&] {
		return MigrateCallbacks{ std::move(done), std::move(fail) };
	};
	const auto i = _migrateCallbacks.find(chat);
	if (i != _migrateCallbacks.end()) {
		i->second.push_back(callback());
		return;
	}
	_migrateCallbacks.emplace(chat).first->second.push_back(callback());
	if (const auto channel = chat->migrateTo()) {
		session().changes().peerUpdated(
			chat,
			Data::PeerUpdate::Flag::Migration);
		crl::on_main([=] {
			migrateDone(chat, channel);
		});
	} else if (chat->isDeactivated()) {
		crl::on_main([=] {
			migrateFail(
				chat,
				MTP::Error::Local(
					"BAD_MIGRATION",
					"Chat is already deactivated").type());
		});
		return;
	} else if (!chat->amCreator()) {
		crl::on_main([=] {
			migrateFail(
				chat,
				MTP::Error::Local(
					"BAD_MIGRATION",
					"Current user is not the creator of that chat").type());
		});
		return;
	}

	request(MTPmessages_MigrateChat(
		chat->inputChat()
	)).done([=](const MTPUpdates &result) {
		applyUpdates(result);
		session().changes().sendNotifications();

		if (const auto channel = chat->migrateTo()) {
			if (auto handlers = _migrateCallbacks.take(chat)) {
				_migrateCallbacks.emplace(channel, std::move(*handlers));
			}
			requestFullPeer(channel);
		} else {
			migrateFail(
				chat,
				MTP::Error::Local("MIGRATION_FAIL", "No channel").type());
		}
	}).fail([=](const MTP::Error &error) {
		migrateFail(chat, error.type());
	}).send();
}

void ApiWrap::migrateDone(
		not_null<PeerData*> peer,
		not_null<ChannelData*> channel) {
	session().changes().sendNotifications();
	if (auto handlers = _migrateCallbacks.take(peer)) {
		for (auto &handler : *handlers) {
			if (handler.done) {
				handler.done(channel);
			}
		}
	}
}

void ApiWrap::migrateFail(not_null<PeerData*> peer, const QString &error) {
	if (error == u"CHANNELS_TOO_MUCH"_q) {
		ShowChannelsLimitBox(peer);
	}
	if (auto handlers = _migrateCallbacks.take(peer)) {
		for (auto &handler : *handlers) {
			if (handler.fail) {
				handler.fail(error);
			}
		}
	}
}

void ApiWrap::markContentsRead(
		const base::flat_set<not_null<HistoryItem*>> &items) {
	auto markedIds = QVector<MTPint>();
	auto channelMarkedIds = base::flat_map<
		not_null<ChannelData*>,
		QVector<MTPint>>();
	markedIds.reserve(items.size());
	for (const auto &item : items) {
		if (!item->markContentsRead(true) || !item->isRegular()) {
			continue;
		}
		if (const auto channel = item->history()->peer->asChannel()) {
			channelMarkedIds[channel].push_back(MTP_int(item->id));
		} else {
			markedIds.push_back(MTP_int(item->id));
		}
	}
	if (!markedIds.isEmpty()) {
		request(MTPmessages_ReadMessageContents(
			MTP_vector<MTPint>(markedIds)
		)).done([=](const MTPmessages_AffectedMessages &result) {
			applyAffectedMessages(result);
		}).send();
	}
	for (const auto &channelIds : channelMarkedIds) {
		request(MTPchannels_ReadMessageContents(
			channelIds.first->inputChannel(),
			MTP_vector<MTPint>(channelIds.second)
		)).send();
	}
}

void ApiWrap::markContentsRead(not_null<HistoryItem*> item) {
	if (!item->markContentsRead(true) || !item->isRegular()) {
		return;
	}
	const auto ids = MTP_vector<MTPint>(1, MTP_int(item->id));
	if (const auto channel = item->history()->peer->asChannel()) {
		request(MTPchannels_ReadMessageContents(
			channel->inputChannel(),
			ids
		)).send();
	} else {
		request(MTPmessages_ReadMessageContents(
			ids
		)).done([=](const MTPmessages_AffectedMessages &result) {
			applyAffectedMessages(result);
		}).send();
	}
}

void ApiWrap::deleteAllFromParticipant(
		not_null<ChannelData*> channel,
		not_null<PeerData*> from) {
	Tgw::ClearParticipantStorage(_session, channel->id, from->id);
	const auto history = _session->data().historyLoaded(channel);
	const auto ids = history
		? history->collectMessagesFromParticipantToDelete(from)
		: std::vector<MsgId>();
	auto items = std::vector<not_null<HistoryItem*>>();
	items.reserve(ids.size());
	for (const auto &msgId : ids) {
		if (const auto item = _session->data().message(channel->id, msgId)) {
			items.push_back(item);
		}
	}
	_session->data().destroyMessagesWithCacheCleanup(items);

	_session->data().sendHistoryChangeNotifications();

	deleteAllFromParticipantSend(channel, from);
}

void ApiWrap::deleteAllFromParticipantSend(
		not_null<ChannelData*> channel,
		not_null<PeerData*> from) {
	request(MTPchannels_DeleteParticipantHistory(
		channel->inputChannel(),
		from->input()
	)).done([=](const MTPmessages_AffectedHistory &result) {
		const auto offset = applyAffectedHistory(channel, result);
		if (offset > 0) {
			deleteAllFromParticipantSend(channel, from);
		} else if (const auto history = _session->data().historyLoaded(channel)) {
			history->requestChatListMessage();
		}
	}).send();
}

void ApiWrap::deleteAllReactionsFromParticipant(
		not_null<PeerData*> peer,
		not_null<PeerData*> participant,
		MsgId originMsgId,
		const Data::ReactionId &originReaction) {
	_session->data().removeReactionsFromParticipant(
		peer,
		0,
		participant,
		originReaction,
		originMsgId);
	request(MTPmessages_DeleteParticipantReactions(
		peer->input(),
		participant->input()
	)).send();
}

void ApiWrap::deleteParticipantReaction(
		not_null<PeerData*> peer,
		MsgId msgId,
		not_null<PeerData*> participant,
		const Data::ReactionId &reaction) {
	_session->data().removeReactionsFromParticipant(
		peer,
		msgId,
		participant,
		reaction,
		0);
	request(MTPmessages_DeleteParticipantReaction(
		peer->input(),
		MTP_int(msgId.bare),
		participant->input()
	)).done([=](const MTPUpdates &result) {
		applyUpdates(result);
	}).send();
}

void ApiWrap::scheduleStickerSetRequest(uint64 setId, uint64 access) {
	if (!_stickerSetRequests.contains(setId)) {
		_stickerSetRequests.emplace(setId, StickerSetRequest{ access });
	}
}

void ApiWrap::requestStickerSets() {
	for (auto &[id, info] : _stickerSetRequests) {
		if (info.id) {
			continue;
		}
		info.id = request(MTPmessages_GetStickerSet(
			MTP_inputStickerSetID(
				MTP_long(id),
				MTP_long(info.accessHash)),
			MTP_int(0) // hash
		)).done([=, setId = id](const MTPmessages_StickerSet &result) {
			gotStickerSet(setId, result);
		}).fail([=, setId = id] {
			_stickerSetRequests.remove(setId);
		}).afterDelay(kSmallDelayMs).send();
	}
}

void ApiWrap::clearRecentStickers(bool attached, Fn<void()> failed) {
	const auto pending = attached
		? &_stickersClearRecentAttachedRequestId
		: &_stickersClearRecentRequestId;
	if (*pending) {
		return;
	}
	using Flag = MTPmessages_ClearRecentStickers::Flag;
	*pending = request(
		MTPmessages_ClearRecentStickers(
			MTP_flags(attached ? Flag::f_attached : Flag(0))
		)).done([=](const MTPBool &result) {
		*pending = 0;
		if (!mtpIsTrue(result)) {
			if (failed) {
				failed();
			}
			return;
		}
		auto &stickers = _session->data().stickers();
		auto &sets = stickers.setsRef();
		if (attached) {
			const auto old = base::take(_recentAttachedStickersUpdateRequest);
			request(old).cancel();
			sets.remove(Data::Stickers::CloudRecentAttachedSetId);
			local().writeRecentMasks();
		} else {
			request(base::take(_recentStickersUpdateRequest)).cancel();
			sets.remove(Data::Stickers::CloudRecentSetId);
			local().writeRecentStickers();
			if (sets.remove(Data::Stickers::CustomSetId)) {
				local().writeInstalledStickers();
			}
			if (!stickers.getRecentPack().empty()) {
				stickers.getRecentPack().clear();
				_session->saveSettings();
			}
		}
		const auto type = attached
			? Data::StickersType::Masks
			: Data::StickersType::Stickers;
		stickers.notifyRecentUpdated(type);
		stickers.notifyUpdated(type);
	}).fail([=] {
		*pending = 0;
		if (failed) {
			failed();
		}
	}).send();
}

void ApiWrap::saveStickerSets(
		const Data::StickersSetsOrder &localOrder,
		const Data::StickersSetsOrder &localRemoved,
		Data::StickersType type) {
	auto &setDisenableRequests = (type == Data::StickersType::Emoji)
		? _customEmojiSetDisenableRequests
		: (type == Data::StickersType::Masks)
		? _maskSetDisenableRequests
		: _stickerSetDisenableRequests;
	const auto reorderRequestId = [=]() -> mtpRequestId & {
		return (type == Data::StickersType::Emoji)
			? _customEmojiReorderRequestId
			: (type == Data::StickersType::Masks)
			? _masksReorderRequestId
			: _stickersReorderRequestId;
	};
	for (auto requestId : base::take(setDisenableRequests)) {
		request(requestId).cancel();
	}
	request(base::take(reorderRequestId())).cancel();

	const auto stickersSaveOrder = [=] {
		const auto &currentOrder = (type == Data::StickersType::Emoji)
			? _session->data().stickers().emojiSetsOrder()
			: (type == Data::StickersType::Masks)
			? _session->data().stickers().maskSetsOrder()
			: _session->data().stickers().setsOrder();
		if (currentOrder.size() < 2) {
			return;
		}
		QVector<MTPlong> mtpOrder;
		mtpOrder.reserve(currentOrder.size());
		for (const auto setId : std::as_const(currentOrder)) {
			mtpOrder.push_back(MTP_long(setId));
		}

		using Flag = MTPmessages_ReorderStickerSets::Flag;
		const auto flags = (type == Data::StickersType::Emoji)
			? Flag::f_emojis
			: (type == Data::StickersType::Masks)
			? Flag::f_masks
			: Flag(0);
		reorderRequestId() = request(MTPmessages_ReorderStickerSets(
			MTP_flags(flags),
			MTP_vector<MTPlong>(mtpOrder)
		)).done([=] {
			reorderRequestId() = 0;
		}).fail([=] {
			reorderRequestId() = 0;
			if (type == Data::StickersType::Emoji) {
				_session->data().stickers().setLastEmojiUpdate(0);
				updateCustomEmoji();
			} else if (type == Data::StickersType::Masks) {
				_session->data().stickers().setLastMasksUpdate(0);
				updateMasks();
			} else {
				_session->data().stickers().setLastUpdate(0);
				updateStickers();
			}
		}).send();
	};

	const auto stickerSetDisenabled = [=](mtpRequestId requestId) {
		auto &setDisenableRequests = (type == Data::StickersType::Emoji)
			? _customEmojiSetDisenableRequests
			: (type == Data::StickersType::Masks)
			? _maskSetDisenableRequests
			: _stickerSetDisenableRequests;
		setDisenableRequests.remove(requestId);
		if (setDisenableRequests.empty()) {
			stickersSaveOrder();
		}
	};

	auto writeRecent = false;
	auto writeArchived = false;
	auto &recent = _session->data().stickers().getRecentPack();
	auto &sets = _session->data().stickers().setsRef();

	const auto &order = (type == Data::StickersType::Emoji)
		? _session->data().stickers().emojiSetsOrder()
		: (type == Data::StickersType::Masks)
		? _session->data().stickers().maskSetsOrder()
		: _session->data().stickers().setsOrder();
	auto &orderRef = (type == Data::StickersType::Emoji)
		? _session->data().stickers().emojiSetsOrderRef()
		: (type == Data::StickersType::Masks)
		? _session->data().stickers().maskSetsOrderRef()
		: _session->data().stickers().setsOrderRef();

	using Flag = Data::StickersSetFlag;
	for (const auto removedSetId : localRemoved) {
		if ((removedSetId == Data::Stickers::CloudRecentSetId)
			|| (removedSetId == Data::Stickers::CloudRecentAttachedSetId)) {
			clearRecentStickers(
				removedSetId == Data::Stickers::CloudRecentAttachedSetId);
			continue;
		}

		auto it = sets.find(removedSetId);
		if (it != sets.cend()) {
			const auto set = it->second.get();
			for (auto i = recent.begin(); i != recent.cend();) {
				if (set->stickers.indexOf(i->first) >= 0) {
					i = recent.erase(i);
					writeRecent = true;
				} else {
					++i;
				}
			}
			const auto archived = !!(set->flags & Flag::Archived);
			if (!archived) {
				const auto featured = !!(set->flags & Flag::Featured);
				const auto special = !!(set->flags & Flag::Special);
				const auto emoji = !!(set->flags & Flag::Emoji);
				const auto locked = (set->locked > 0);
				const auto setId = set->mtpInput();

				auto requestId = request(MTPmessages_UninstallStickerSet(
					setId
				)).done([=](const MTPBool &result, mtpRequestId requestId) {
					stickerSetDisenabled(requestId);
				}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
					stickerSetDisenabled(requestId);
				}).afterDelay(kSmallDelayMs).send();

				setDisenableRequests.insert(requestId);

				const auto removeIndex = order.indexOf(set->id);
				if (removeIndex >= 0) {
					orderRef.removeAt(removeIndex);
				}
				if (!featured && !special && !emoji && !locked) {
					sets.erase(it);
				} else {
					if (archived) {
						writeArchived = true;
					}
					set->flags &= ~(Flag::Installed | Flag::Archived);
					set->installDate = TimeId(0);
				}
			}
		}
	}

	// Clear all installed flags, set only for sets from order.
	for (auto &[id, set] : sets) {
		const auto archived = !!(set->flags & Flag::Archived);
		const auto thatType = !!(set->flags & Flag::Emoji)
			? Data::StickersType::Emoji
			: !!(set->flags & Flag::Masks)
			? Data::StickersType::Masks
			: Data::StickersType::Stickers;
		if (!archived && (type == thatType)) {
			set->flags &= ~Flag::Installed;
		}
	}

	const auto previousOrder = base::take(orderRef);
	for (const auto setId : std::as_const(localOrder)) {
		auto it = sets.find(setId);
		if (it == sets.cend()) {
			continue;
		}
		const auto set = it->second.get();
		const auto archived = !!(set->flags & Flag::Archived);
		if (archived && !localRemoved.contains(set->id)) {
			const auto mtpSetId = set->mtpInput();

			const auto requestId = request(MTPmessages_InstallStickerSet(
				mtpSetId,
				MTP_boolFalse()
			)).done([=](
					const MTPmessages_StickerSetInstallResult &result,
					mtpRequestId requestId) {
				if (result.type()
					== mtpc_messages_stickerSetInstallResultArchive) {
					_session->data().stickers().applyArchivedResult(
						result.c_messages_stickerSetInstallResultArchive());
				}
				stickerSetDisenabled(requestId);
			}).fail([=](
					const MTP::Error &error,
					mtpRequestId requestId) {
				stickerSetDisenabled(requestId);
			}).afterDelay(kSmallDelayMs).send();

			setDisenableRequests.insert(requestId);

			set->flags &= ~Flag::Archived;
			writeArchived = true;
		}
		orderRef.push_back(setId);
		set->flags |= Flag::Installed;
		if (!set->installDate
			&& (archived || !previousOrder.contains(setId))) {
			set->installDate = base::unixtime::now();
		}
	}

	for (auto it = sets.begin(); it != sets.cend();) {
		const auto set = it->second.get();
		if ((set->flags & Flag::Featured)
			|| (set->flags & Flag::Installed)
			|| (set->flags & Flag::Archived)
			|| (set->flags & Flag::Special)
			|| (set->flags & Flag::Emoji)
			|| (set->locked > 0)) {
			++it;
		} else {
			it = sets.erase(it);
		}
	}

	auto &storage = local();
	if (type == Data::StickersType::Emoji) {
		storage.writeInstalledCustomEmoji();
	} else if (type == Data::StickersType::Masks) {
		storage.writeInstalledMasks();
	} else {
		storage.writeInstalledStickers();
	}
	if (writeRecent) {
		session().saveSettings();
	}
	if (writeArchived) {
		if (type == Data::StickersType::Emoji) {
		} else if (type == Data::StickersType::Masks) {
			storage.writeArchivedMasks();
		} else {
			storage.writeArchivedStickers();
		}
	}
	_session->data().stickers().notifyUpdated(type);

	if (setDisenableRequests.empty()) {
		stickersSaveOrder();
	} else {
		requestSendDelayed();
	}
}

void ApiWrap::joinChannel(
		not_null<ChannelData*> channel,
		JoinChannelMode mode,
		Fn<void()> done) {
	const auto news = (mode == JoinChannelMode::News)
		&& Api::UsesNewsSubscription(channel);
	if (news ? channel->amParticipant() : channel->amIn()) {
		session().changes().peerUpdated(
			channel,
			Data::PeerUpdate::Flag::ChannelAmIn);
	} else if (!_channelAmInRequests.contains(channel)) {
		using JoinFlag = MTPchannels_JoinChannel::Flag;
		const auto requestId = request(MTPchannels_JoinChannel(
			MTP_flags(news ? JoinFlag::f_for_news : JoinFlag(0)),
			channel->inputChannel()
		)).done([=](const MTPmessages_ChatInviteJoinResult &result) {
			_channelAmInRequests.remove(channel);

			Api::ProcessChatInviteJoinResult(
				_session,
				ShowForPeer(channel),
				result,
				[=](const MTPUpdates &updates) {
					applyUpdates(updates);
					if (news) {
						chatParticipants().requestSelf(channel);
					} else {
						session().data().addRecentJoinChat({
							.fromPeerId = channel->id,
							.joinedPeerId = channel->id,
						});
					}
					if (done) {
						done();
					}
				});
		}).fail([=](const MTP::Error &error) {
			const auto &type = error.type();

			const auto show = ShowForPeer(channel);
			if (type == u"CHANNEL_PRIVATE"_q
				&& channel->invitePeekExpires()) {
				channel->privateErrorReceived();
			} else if (type == u"CHANNELS_TOO_MUCH"_q) {
				ShowChannelsLimitBox(channel);
			} else if (news && type == u"USER_ALREADY_PARTICIPANT"_q) {
				chatParticipants().requestSelf(channel);
			} else {
				const auto text = [&] {
					if (type == u"INVITE_REQUEST_SENT"_q) {
						return channel->isMegagroup()
							? tr::lng_group_request_sent(tr::now)
							: tr::lng_group_request_sent_channel(tr::now);
					} else if (type == u"CHANNEL_PRIVATE"_q
						|| type == u"CHANNEL_PUBLIC_GROUP_NA"_q
						|| type == u"USER_BANNED_IN_CHANNEL"_q) {
						return channel->isMegagroup()
							? tr::lng_group_not_accessible(tr::now)
							: tr::lng_channel_not_accessible(tr::now);
					} else if (type == u"USERS_TOO_MUCH"_q) {
						return tr::lng_group_full(tr::now);
					}
					return QString();
				}();
				if (show && !text.isEmpty()) {
					show->showToast(text, kJoinErrorDuration);
				}
			}
			_channelAmInRequests.remove(channel);
		}).send();

		_channelAmInRequests.emplace(channel, requestId);

		if (!news) {
			using Flag = ChannelDataFlag;
			chatParticipants().loadSimilarPeers(channel);
			channel->setFlags(channel->flags() | Flag::SimilarExpanded);
		}
	}
}

void ApiWrap::leaveChannel(
		not_null<ChannelData*> channel,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail) {
	if (!channel->amParticipant()) {
		session().changes().peerUpdated(
			channel,
			Data::PeerUpdate::Flag::ChannelAmIn);
	} else if (!_channelAmInRequests.contains(channel)) {
		auto requestId = request(MTPchannels_LeaveChannel(
			channel->inputChannel()
		)).done([=](const MTPUpdates &result) {
			_channelAmInRequests.remove(channel);
			applyUpdates(result);
			if (channel->isBroadcast() && !channel->isForbidden()) {
				chatParticipants().requestSelf(channel);
			}
			if (done) {
				done();
			}
		}).fail([=](const MTP::Error &error) {
			_channelAmInRequests.remove(channel);
			if (channel->inNews()) {
				chatParticipants().requestSelf(channel);
			}
			if (fail) {
				fail(error);
			}
		}).send();

		_channelAmInRequests.emplace(channel, requestId);
	}
}

void ApiWrap::moveChannelToNews(
		not_null<ChannelData*> channel,
		Fn<void()> done) {
	if (!channel->isBroadcast()
		|| !channel->amIn()
		|| channel->amCreator()
		|| _channelAmInRequests.contains(channel)) {
		return;
	}
	const auto requestId = request(MTPchannels_EditChannelNews(
		channel->inputChannel(),
		MTP_bool(true)
	)).done([=](const MTPUpdates &result) {
		_channelAmInRequests.remove(channel);
		applyUpdates(result);
		if (done) {
			done();
		}
	}).fail([=](const MTP::Error &error) {
		_channelAmInRequests.remove(channel);
		if (const auto show = ShowForPeer(channel)) {
			MTP::ShowErrorFallback(show, error);
		}
	}).send();

	_channelAmInRequests.emplace(channel, requestId);
}

void ApiWrap::requestNotifySettings(const MTPInputNotifyPeer &peer) {
	const auto bad = peer.match([](const MTPDinputNotifyUsers &) {
		return false;
	}, [](const MTPDinputNotifyChats &) {
		return false;
	}, [](const MTPDinputNotifyBroadcasts &) {
		return false;
	}, [&](const MTPDinputNotifyPeer &data) {
		if (data.vpeer().type() == mtpc_inputPeerEmpty) {
			LOG(("Api Error: Requesting settings for empty peer."));
			return true;
		}
		return false;
	}, [&](const MTPDinputNotifyForumTopic &data) {
		if (data.vpeer().type() == mtpc_inputPeerEmpty) {
			LOG(("Api Error: Requesting settings for empty peer topic."));
			return true;
		}
		return false;
	}, [&](const MTPDinputNotifyCommunity &data) {
		if (data.vcommunity().type() == mtpc_inputChannelEmpty) {
			LOG(("Api Error: Requesting settings for empty community."));
			return true;
		}
		return false;
	});
	if (bad) {
		return;
	}

	const auto peerFromInput = [&](const MTPInputPeer &inputPeer) {
		return inputPeer.match([&](const MTPDinputPeerSelf &) {
			return _session->userPeerId();
		}, [](const MTPDinputPeerEmpty &) {
			return PeerId(0);
		}, [](const MTPDinputPeerChannel &data) {
			return peerFromChannel(data.vchannel_id());
		}, [](const MTPDinputPeerChannelFromMessage &data) {
			return peerFromChannel(data.vchannel_id());
		}, [](const MTPDinputPeerChat &data) {
			return peerFromChat(data.vchat_id());
		}, [](const MTPDinputPeerUser &data) {
			return peerFromUser(data.vuser_id());
		}, [](const MTPDinputPeerUserFromMessage &data) {
			return peerFromUser(data.vuser_id());
		});
	};
	const auto key = peer.match([](const MTPDinputNotifyUsers &) {
		return NotifySettingsKey{ peerFromUser(1) };
	}, [](const MTPDinputNotifyChats &) {
		return NotifySettingsKey{ peerFromChat(1) };
	}, [](const MTPDinputNotifyBroadcasts &) {
		return NotifySettingsKey{ peerFromChannel(1) };
	}, [&](const MTPDinputNotifyPeer &data) {
		return NotifySettingsKey{ peerFromInput(data.vpeer()) };
	}, [&](const MTPDinputNotifyForumTopic &data) {
		return NotifySettingsKey{
			peerFromInput(data.vpeer()),
			data.vtop_msg_id().v,
		};
	}, [&](const MTPDinputNotifyCommunity &data) {
		return NotifySettingsKey{ peerFromChannel(data.vcommunity().match(
			[](const MTPDinputChannel &d) {
				return d.vchannel_id().v;
			}, [](const MTPDinputChannelFromMessage &d) {
				return d.vchannel_id().v;
			}, [](const MTPDinputChannelEmpty &) {
				return uint64(0);
			})) };
	});
	if (_notifySettingRequests.contains(key)) {
		return;
	}
	const auto requestId = request(MTPaccount_GetNotifySettings(
		peer
	)).done([=](const MTPPeerNotifySettings &result) {
		_session->data().notifySettings().apply(peer, result);
		_notifySettingRequests.remove(key);
	}).fail([=] {
		_session->data().notifySettings().apply(
			peer,
			MTP_peerNotifySettings(
				MTP_flags(0),
				MTPBool(),
				MTPBool(),
				MTPint(),
				MTPNotificationSound(),
				MTPNotificationSound(),
				MTPNotificationSound(),
				MTPBool(),
				MTPBool(),
				MTPNotificationSound(),
				MTPNotificationSound(),
				MTPNotificationSound()));
		_notifySettingRequests.erase(key);
	}).send();
	_notifySettingRequests.emplace(key, requestId);
}

void ApiWrap::updateNotifySettingsDelayed(
		not_null<const Data::Thread*> thread) {
	const auto topic = thread->asTopic();
	if (!topic) {
		return updateNotifySettingsDelayed(thread->peer());
	}
	if (_updateNotifyTopics.emplace(topic).second) {
		topic->destroyed(
		) | rpl::on_next([=] {
			_updateNotifyTopics.remove(topic);
		}, _updateNotifyQueueLifetime);
		_updateNotifyTimer.callOnce(kNotifySettingSaveTimeout);
	}
}

void ApiWrap::updateNotifySettingsDelayed(not_null<const PeerData*> peer) {
	if (peer->isSecretChat()) {
		return;
	}
	if (_updateNotifyPeers.emplace(peer).second) {
		_updateNotifyTimer.callOnce(kNotifySettingSaveTimeout);
	}
}

void ApiWrap::updateNotifySettingsDelayed(Data::DefaultNotify type) {
	if (_updateNotifyDefaults.emplace(type).second) {
		_updateNotifyTimer.callOnce(kNotifySettingSaveTimeout);
	}
}

void ApiWrap::sendNotifySettingsUpdates() {
	_updateNotifyQueueLifetime.destroy();
	for (const auto &topic : base::take(_updateNotifyTopics)) {
		request(MTPaccount_UpdateNotifySettings(
			MTP_inputNotifyForumTopic(
				topic->peer()->input(),
				MTP_int(topic->rootId())),
			topic->notify().serialize()
		)).afterDelay(kSmallDelayMs).send();
	}
	for (const auto &peer : base::take(_updateNotifyPeers)) {
		const auto channel = peer->asChannel();
		request(MTPaccount_UpdateNotifySettings(
			(channel && channel->isCommunity())
				? MTP_inputNotifyCommunity(channel->inputChannel())
				: MTP_inputNotifyPeer(peer->input()),
			peer->notify().serialize()
		)).afterDelay(kSmallDelayMs).send();
	}
	const auto &settings = session().data().notifySettings();
	for (const auto type : base::take(_updateNotifyDefaults)) {
		request(MTPaccount_UpdateNotifySettings(
			Data::DefaultNotifyToMTP(type),
			settings.defaultSettings(type).serialize()
		)).afterDelay(kSmallDelayMs).send();
	}
	session().mtp().sendAnything();
}

void ApiWrap::saveDraftToCloudDelayed(not_null<Data::Thread*> thread) {
	if (thread->peer()->isSecretChat()
		|| ShouldSkipPlainDraftCloudSave(_session, thread)) {
		return;
	}
	const auto [i, inserted] = _draftSaves.emplace(
		base::make_weak(thread),
		DraftSaveState());
	if (!inserted && i->second.requestId) {
		i->second.changedWhileSaving = true;
	}
	if (!_draftsSaveTimer.isActive()) {
		_draftsSaveTimer.callOnce(kSaveCloudDraftTimeout);
	}
}

void ApiWrap::updatePrivacyLastSeens() {
	const auto now = base::unixtime::now();
	if (!_session->premium()) {
		_session->data().enumerateUsers([&](not_null<UserData*> user) {
			if (user->isSelf()
				|| !user->isLoaded()
				|| user->lastseen().isHidden()) {
				return;
			}

			const auto till = user->lastseen().onlineTill();
			user->updateLastseen((till + 3 * 86400 >= now)
				? Data::LastseenStatus::Recently(true)
				: (till + 7 * 86400 >= now)
				? Data::LastseenStatus::WithinWeek(true)
				: (till + 30 * 86400 >= now)
				? Data::LastseenStatus::WithinMonth(true)
				: Data::LastseenStatus::LongAgo(true));
			session().changes().peerUpdated(
				user,
				Data::PeerUpdate::Flag::OnlineStatus);
			session().data().maybeStopWatchForOffline(user);
		});
	}

	if (_contactsStatusesRequestId) {
		request(_contactsStatusesRequestId).cancel();
	}
	_contactsStatusesRequestId = request(MTPcontacts_GetStatuses(
	)).done([=](const MTPVector<MTPContactStatus> &result) {
		_contactsStatusesRequestId = 0;
		for (const auto &status : result.v) {
			const auto &data = status.data();
			const auto userId = UserId(data.vuser_id());
			if (const auto user = _session->data().userLoaded(userId)) {
				const auto status = LastseenFromMTP(
					data.vstatus(),
					user->lastseen());
				if (user->updateLastseen(status)) {
					session().changes().peerUpdated(
						user,
						Data::PeerUpdate::Flag::OnlineStatus);
				}
			}
		}
	}).fail([this] {
		_contactsStatusesRequestId = 0;
	}).send();
}

void ApiWrap::clearHistory(not_null<PeerData*> peer, bool revoke) {
	deleteHistory(peer, true, revoke);
}

void ApiWrap::deleteConversation(not_null<PeerData*> peer, bool revoke) {
	const auto chat = peer->asChat();
	// Leaving first hands a legacy group to its successor at once.
	if (chat && !(revoke && chat->amCreator())) {
		request(MTPmessages_DeleteChatUser(
			MTP_flags(0),
			chat->inputChat(),
			_session->user()->inputUser()
		)).done([=](const MTPUpdates &result) {
			applyUpdates(result);
			deleteHistory(peer, false, revoke);
		}).fail([=] {
			deleteHistory(peer, false, revoke);
		}).send();
	} else {
		deleteHistory(peer, false, revoke);
	}
}

void ApiWrap::deleteHistory(
		not_null<PeerData*> peer,
		bool justClear,
		bool revoke) {
	deleteHistory(peer, justClear, revoke, 0);
}

void ApiWrap::deleteHistory(
		not_null<PeerData*> peer,
		bool justClear,
		bool revoke,
		int retries) {
	if (const auto secretChat = peer->asSecretChat()) {
		_session->secretChats().requestHistoryDeletion(
			secretChat,
			justClear,
			revoke,
			[](bool saved) {
				if (!saved) {
					Ui::Toast::Show(
						tr::lng_secret_history_deletion_failed(tr::now));
				}
			});
		return;
	}
	auto deleteTillId = MsgId(0);
	const auto history = _session->data().history(peer);
	if (justClear) {
		// In case of clear history we need to know the last server message.
		while (history->lastMessageKnown()) {
			const auto last = history->lastMessage();
			if (!last) {
				// History is empty.
				return;
			} else if (!last->isRegular()) {
				// Destroy client-side message locally.
				history->owner().destroyMessageWithCacheCleanup(last);
			} else {
				break;
			}
		}
		if (!history->lastMessageKnown()) {
			const auto channel = peer->asChannel();
			if (channel && channel->isCommunity()) {
				return;
			}
			if (retries >= kDeleteHistoryRetryLimit) {
				// The entry keeps coming back without a known last message
				// - offline, or a flood wait. Give up instead of spinning
				// requests forever.
				return;
			}
			auto &histories = history->owner().histories();
			const auto pending = &histories.pendingMessages();
			const auto hold = history->pendingClear()
				? pending->add({ { history } })
				: nullptr;
			const auto retry = [=] {
				// The last message may be not known here again: callbacks
				// of one dialog entry request are invoked back to back and
				// an earlier one could destroy a client-side last message,
				// which makes it unknown. deleteHistory() just requests
				// the entry once more in that case.
				deleteHistory(peer, justClear, revoke, retries + 1);
				if (hold) {
					pending->remove(hold);
					history->owner().sendHistoryChangeNotifications();
				}
			};
			histories.requestDialogEntry(history, retry);
			return;
		}
		deleteTillId = history->lastMessage()->id;
	} else if (const auto last = history->lastServerMessage()) {
		deleteTillId = last->id;
	}
	if (const auto channel = peer->asChannel()) {
		if (!justClear && !revoke) {
			channel->ptsSetWaitingForShortPoll(-1);
			leaveChannel(channel);
		} else {
			if (const auto migrated = peer->migrateFrom()) {
				deleteHistory(migrated, justClear, revoke);
			}
			if (deleteTillId || (!justClear && revoke)) {
				history->owner().histories().deleteAllMessages(
					history,
					deleteTillId,
					justClear,
					revoke);
			}
		}
	} else {
		history->owner().histories().deleteAllMessages(
			history,
			deleteTillId,
			justClear,
			revoke);
	}
	if (!justClear) {
		_session->data().deleteConversationLocally(peer);
	} else if (history) {
		history->clear(History::ClearType::ClearHistory);
	}
}

void ApiWrap::applyUpdates(
		const MTPUpdates &updates,
		uint64 sentMessageRandomId) const {
	this->updates().applyUpdates(updates, sentMessageRandomId);
}

int ApiWrap::applyAffectedHistory(
		PeerData *peer,
		const MTPmessages_AffectedHistory &result) const {
	const auto &data = result.c_messages_affectedHistory();
	if (const auto channel = peer ? peer->asChannel() : nullptr) {
		channel->ptsUpdateAndApply(data.vpts().v, data.vpts_count().v);
	} else {
		updates().updateAndApply(data.vpts().v, data.vpts_count().v);
	}
	return data.voffset().v;
}

void ApiWrap::applyAffectedMessages(
		not_null<PeerData*> peer,
		const MTPmessages_AffectedMessages &result) {
	const auto &data = result.c_messages_affectedMessages();
	if (const auto channel = peer->asChannel()) {
		channel->ptsUpdateAndApply(data.vpts().v, data.vpts_count().v);
	} else {
		applyAffectedMessages(result);
	}
}

void ApiWrap::applyAffectedMessages(
		const MTPmessages_AffectedMessages &result) const {
	const auto &data = result.c_messages_affectedMessages();
	updates().updateAndApply(data.vpts().v, data.vpts_count().v);
}

void ApiWrap::saveCurrentDraftToCloud() {
	Core::App().materializeLocalDrafts();
	for (const auto &controller : _session->windows()) {
		if (const auto thread = controller->activeChatCurrent().thread()) {
			const auto topic = thread->asTopic();
			if (topic && topic->creating()) {
				continue;
			}
			const auto history = thread->owningHistory();
			_session->local().writeDrafts(history);

			const auto topicRootId = thread->topicRootId();
			const auto monoforumPeerId = thread->monoforumPeerId();
			const auto localDraft = history->localDraft(
				topicRootId,
				monoforumPeerId);
			const auto cloudDraft = history->cloudDraft(
				topicRootId,
				monoforumPeerId);
			if (ShouldSkipPlainDraftCloudSave(_session, thread)) {
				continue;
			}
			if (!Data::DraftsAreEqual(localDraft, cloudDraft)
				&& !_session->supportMode()) {
				saveDraftToCloudDelayed(thread);
			}
		}
	}
}

mtpRequestId ApiWrap::saveDraftToCloud(
		not_null<Data::Thread*> thread,
		const Data::Draft &draft,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail) {
	const auto weak = base::make_weak(thread);
	const auto requestId = savePreparedDraftToCloud(
		thread,
		draft,
		false,
		std::move(done),
		std::move(fail));
	if (!requestId) {
		return 0;
	}
	_draftSaves.emplace_or_assign(weak, DraftSaveState{ requestId });
	return requestId;
}

mtpRequestId ApiWrap::savePreparedDraftToCloud(
		not_null<Data::Thread*> thread,
		const Data::Draft &draft,
		bool clearOnFail,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail) {
	const auto weak = base::make_weak(thread);
	const auto history = thread->owningHistory();
	const auto topicRootId = thread->topicRootId();
	const auto monoforumPeerId = thread->monoforumPeerId();
	struct Callbacks {
		Fn<void()> done;
		Fn<void(const MTP::Error &)> fail;
	};
	const auto callbacks = (done || fail)
		? std::make_shared<Callbacks>(Callbacks{
			.done = std::move(done),
			.fail = std::move(fail),
		})
		: std::shared_ptr<Callbacks>();

	auto reply = draft.reply;
	const auto replyItem = _session->data().message(reply.messageId);
	if (IsClientMsgId(reply.messageId.msg)
		|| (replyItem && replyItem->isEphemeral())) {
		reply = FullReplyTo{
			.topicRootId = reply.topicRootId,
			.monoforumPeerId = reply.monoforumPeerId,
		};
	}

	auto flags = MTPmessages_SaveDraft::Flags(0);
	const auto &textWithTags = draft.textWithTags;
	if (draft.webpage.removed) {
		flags |= MTPmessages_SaveDraft::Flag::f_no_webpage;
	} else if (!draft.webpage.url.isEmpty()) {
		flags |= MTPmessages_SaveDraft::Flag::f_media;
		if (draft.webpage.invert) {
			flags |= MTPmessages_SaveDraft::Flag::f_invert_media;
		}
	}
	if (reply.messageId
		|| reply.topicRootId
		|| reply.monoforumPeerId) {
		flags |= MTPmessages_SaveDraft::Flag::f_reply_to;
	}
	if (!textWithTags.tags.isEmpty()) {
		flags |= MTPmessages_SaveDraft::Flag::f_entities;
	}
	if (draft.suggest) {
		flags |= MTPmessages_SaveDraft::Flag::f_suggested_post;
	}
	auto richMessage = MTPInputRichMessage();
	if (draft.hasRichMessage()) {
		const auto serialized = Iv::SerializeInputRichMessage(
			_session,
			*draft.richMessage,
			Iv::SerializeInputRichMessageMode::Draft);
		if (serialized.status != Iv::SerializeInputRichMessageStatus::Success
			|| !serialized.value) {
			return 0;
		}
		flags |= MTPmessages_SaveDraft::Flag::f_rich_message;
		richMessage = std::move(*serialized.value);
	}
	auto entities = Api::EntitiesToMTP(
		_session,
		TextUtilities::ConvertTextTagsToEntities(textWithTags.tags),
		Api::ConvertOption::SkipLocal);
	const auto richDraftOrigin = Data::FileOrigin(Data::FileOriginCloudDraft{
		.peerId = history->peer->id,
		.topicRootId = topicRootId,
		.monoforumPeerId = monoforumPeerId,
	});
	const auto serializeCurrent = [=]() -> std::optional<MTPInputRichMessage> {
		if (!draft.hasRichMessage()) {
			return MTPInputRichMessage();
		}
		const auto serialized = Iv::SerializeInputRichMessage(
			_session,
			*draft.richMessage,
			Iv::SerializeInputRichMessageMode::Draft);
		return (serialized.status
				== Iv::SerializeInputRichMessageStatus::Success)
			&& serialized.value
			? std::make_optional(std::move(*serialized.value))
			: std::nullopt;
	};

	const auto currentCloudDraft = history->cloudDraft(
		topicRootId,
		monoforumPeerId);
	const auto previousId = currentCloudDraft
		? base::take(currentCloudDraft->saveRequestId)
		: mtpRequestId(0);
	if (pending(previousId)) {
		request(previousId).cancel();
	} else {
		history->startSavingCloudDraft(topicRootId, monoforumPeerId);
	}
	const auto trackRequestId = [=](mtpRequestId id) {
		const auto cloudDraft = history->cloudDraft(
			topicRootId,
			monoforumPeerId);
		if (cloudDraft) {
			cloudDraft->saveRequestId = id;
		}
		const auto i = _draftSaves.find(weak);
		if (i != _draftSaves.cend()) {
			i->second.requestId = id;
		}
	};
	const auto failCleanup = [=](
			const MTP::Error &error,
			const MTP::Response &response) {
		const auto requestId = response.requestId;
		history->finishSavingCloudDraft(
			topicRootId,
			monoforumPeerId,
			Api::UnixtimeFromMsgId(response.outerMsgId));
		const auto cloudDraft = history->cloudDraft(
			topicRootId,
			monoforumPeerId);
		if (cloudDraft) {
			if (cloudDraft->saveRequestId == requestId) {
				cloudDraft->saveRequestId = 0;
				if (clearOnFail) {
					history->clearCloudDraft(topicRootId, monoforumPeerId);
				}
			}
		}
		const auto i = _draftSaves.find(weak);
		if (i != _draftSaves.cend()
			&& i->second.requestId == requestId) {
			const auto changed = i->second.changedWhileSaving;
			_draftSaves.erase(i);
			checkQuitPreventFinished();
			if (changed) {
				if (const auto strong = weak.get()) {
					saveDraftToCloudDelayed(strong);
				}
			}
		}
		if (callbacks && callbacks->fail) {
			callbacks->fail(error);
		}
	};
	const auto performRequest = [=](
			const auto &repeatRequest,
			MTPInputRichMessage currentRichMessage,
			bool refreshed) -> mtpRequestId {
		const auto requestId = request(MTPmessages_SaveDraft(
			MTP_flags(flags),
			ReplyToForMTP(history, reply),
			history->peer->input(),
			MTP_string(textWithTags.text),
			entities,
			Data::WebPageForMTP(
				draft.webpage,
				textWithTags.text.isEmpty()),
			MTP_long(0), // effect
			Api::SuggestToMTP(draft.suggest),
			std::move(currentRichMessage)
		)).done([=](const MTPBool &, const MTP::Response &response) {
			const auto requestId = response.requestId;
			history->finishSavingCloudDraft(
				topicRootId,
				monoforumPeerId,
				Api::UnixtimeFromMsgId(response.outerMsgId));
			const auto cloudDraft = history->cloudDraft(
				topicRootId,
				monoforumPeerId);
			if (cloudDraft) {
				if (cloudDraft->saveRequestId == requestId) {
					cloudDraft->saveRequestId = 0;
					history->draftSavedToCloud(topicRootId, monoforumPeerId);
				}
			}
			const auto i = _draftSaves.find(weak);
			if (i != _draftSaves.cend()
				&& i->second.requestId == requestId) {
				const auto changed = i->second.changedWhileSaving;
				_draftSaves.erase(i);
				checkQuitPreventFinished();
				if (changed) {
					if (const auto strong = weak.get()) {
						saveDraftToCloudDelayed(strong);
					}
				}
			}
			if (callbacks && callbacks->done) {
				callbacks->done();
			}
		}).fail([=](const MTP::Error &error, const MTP::Response &response) {
			if (!refreshed
				&& (error.code() == 400)
				&& error.type().startsWith(u"FILE_REFERENCE_"_q)
				&& draft.hasRichMessage()) {
				refreshFileReference(richDraftOrigin, [=](const auto &) {
					const auto cloudDraft = history->cloudDraft(
						topicRootId,
						monoforumPeerId);
					auto refreshedRichMessage = (cloudDraft
						&& (cloudDraft->saveRequestId == response.requestId))
						? serializeCurrent()
						: std::nullopt;
					if (refreshedRichMessage) {
						const auto newId = repeatRequest(
							repeatRequest,
							std::move(*refreshedRichMessage),
							true);
						trackRequestId(newId);
					} else {
						failCleanup(error, response);
					}
				});
				return;
			}
			failCleanup(error, response);
		}).send();
		return requestId;
	};
	const auto requestId = performRequest(
		performRequest,
		std::move(richMessage),
		false);
	const auto cloudDraft = history->cloudDraft(
		topicRootId,
		monoforumPeerId);
	if (cloudDraft) {
		cloudDraft->saveRequestId = requestId;
	}
	return requestId;
}

void ApiWrap::saveDraftsToCloud() {
	for (auto i = begin(_draftSaves); i != end(_draftSaves);) {
		const auto weak = i->first;
		const auto thread = weak.get();
		if (!thread) {
			i = _draftSaves.erase(i);
			continue;
		} else if (i->second.requestId) {
			++i;
			continue; // sent already - keep in-flight saves tracked so
			          // quit prevention waits for their done/fail handler.
		} else if (ShouldSkipPlainDraftCloudSave(_session, thread)) {
			i = _draftSaves.erase(i);
			continue;
		}

		const auto history = thread->owningHistory();
		const auto topicRootId = thread->topicRootId();
		const auto monoforumPeerId = thread->monoforumPeerId();
		auto cloudDraft = history->cloudDraft(topicRootId, monoforumPeerId);
		auto localDraft = history->localDraft(topicRootId, monoforumPeerId);
		if (!_session->supportMode()) {
			cloudDraft = history->createCloudDraft(
				topicRootId,
				monoforumPeerId,
				localDraft);
		} else if (!cloudDraft) {
			cloudDraft = history->createCloudDraft(
				topicRootId,
				monoforumPeerId,
				nullptr);
		}
		const auto requestId = savePreparedDraftToCloud(
			thread,
			*cloudDraft,
			true);
		if (!requestId) {
			i = _draftSaves.erase(i);
			continue;
		}
		i->second = DraftSaveState{ requestId };
		++i;
	}
}

bool ApiWrap::isQuitPrevent() {
	if (_draftSaves.empty()) {
		return false;
	}
	LOG(("ApiWrap prevents quit, saving drafts..."));
	saveDraftsToCloud();
	return !_draftSaves.empty();
}

void ApiWrap::checkQuitPreventFinished() {
	if (_draftSaves.empty()) {
		if (Core::Quitting()) {
			LOG(("ApiWrap doesn't prevent quit any more."));
		}
		Core::App().quitPreventFinished();
	}
}

void ApiWrap::registerModifyRequest(
		const QString &key,
		mtpRequestId requestId) {
	const auto i = _modifyRequests.find(key);
	if (i != end(_modifyRequests)) {
		request(i->second).cancel();
		i->second = requestId;
	} else {
		_modifyRequests.emplace(key, requestId);
	}
}

void ApiWrap::clearModifyRequest(const QString &key) {
	_modifyRequests.remove(key);
}

void ApiWrap::gotStickerSet(
		uint64 setId,
		const MTPmessages_StickerSet &result) {
	_stickerSetRequests.remove(setId);
	result.match([&](const MTPDmessages_stickerSet &data) {
		_session->data().stickers().feedSetFull(data);
	}, [](const MTPDmessages_stickerSetNotModified &) {
		LOG(("API Error: Unexpected messages.stickerSetNotModified."));
	});
}

void ApiWrap::requestWebPageDelayed(not_null<WebPageData*> page) {
	if (page->failed || !page->pendingTill) {
		return;
	}
	_webPagesPending.emplace(page, 0);
	auto left = (page->pendingTill - base::unixtime::now()) * 1000;
	if (!_webPagesTimer.isActive() || left <= _webPagesTimer.remainingTime()) {
		_webPagesTimer.callOnce((left < 0 ? 0 : left) + 1);
	}
}

void ApiWrap::clearWebPageRequest(not_null<WebPageData*> page) {
	_webPagesPending.remove(page);
	if (_webPagesPending.empty() && _webPagesTimer.isActive()) {
		_webPagesTimer.cancel();
	}
}

void ApiWrap::resolveWebPages() {
	auto ids = QVector<MTPInputMessage>(); // temp_req_id = -1
	using IndexAndMessageIds = QPair<int32, QVector<MTPInputMessage>>;
	using MessageIdsByChannel = base::flat_map<ChannelData*, IndexAndMessageIds>;
	MessageIdsByChannel idsByChannel; // temp_req_id = -index - 2

	ids.reserve(_webPagesPending.size());
	auto t = int32(base::unixtime::now());
	auto m = int32(std::numeric_limits<int32>::max());
	for (auto &[page, requestId] : _webPagesPending) {
		if (requestId > 0) {
			continue;
		}
		if (page->pendingTill <= t) {
			if (const auto item = _session->data().findWebPageItem(page)) {
				if (const auto channel = item->history()->peer->asChannel()) {
					auto channelMap = idsByChannel.find(channel);
					if (channelMap == idsByChannel.cend()) {
						channelMap = idsByChannel.emplace(
							channel,
							IndexAndMessageIds(
								idsByChannel.size(),
								QVector<MTPInputMessage>(
									1,
									MTP_inputMessageID(MTP_int(item->id))))).first;
					} else {
						channelMap->second.second.push_back(
							MTP_inputMessageID(MTP_int(item->id)));
					}
					requestId = -channelMap->second.first - 2;
				} else {
					ids.push_back(MTP_inputMessageID(MTP_int(item->id)));
					requestId = -1;
				}
			}
		} else {
			m = std::min(m, page->pendingTill - t);
		}
	}

	auto requestId = mtpRequestId(0);
	if (!ids.isEmpty()) {
		requestId = request(MTPmessages_GetMessages(
			MTP_vector<MTPInputMessage>(ids)
		)).done([=](
				const MTPmessages_Messages &result,
				mtpRequestId requestId) {
			gotWebPages(nullptr, result, requestId);
		}).afterDelay(kSmallDelayMs).send();
	}
	QVector<mtpRequestId> reqsByIndex(idsByChannel.size(), 0);
	for (auto i = idsByChannel.cbegin(), e = idsByChannel.cend(); i != e; ++i) {
		reqsByIndex[i->second.first] = request(MTPchannels_GetMessages(
			i->first->inputChannel(),
			MTP_vector<MTPInputMessage>(i->second.second)
		)).done([=, channel = i->first](
				const MTPmessages_Messages &result,
				mtpRequestId requestId) {
			gotWebPages(channel, result, requestId);
		}).afterDelay(kSmallDelayMs).send();
	}
	if (requestId || !reqsByIndex.isEmpty()) {
		for (auto &[page, pendingRequestId] : _webPagesPending) {
			if (pendingRequestId > 0) {
				continue;
			} else if (pendingRequestId < 0) {
				if (pendingRequestId == -1) {
					pendingRequestId = requestId;
				} else {
					pendingRequestId = reqsByIndex[-pendingRequestId - 2];
				}
			}
		}
	}
	if (m < std::numeric_limits<int32>::max()) {
		_webPagesTimer.callOnce(std::min(m, 86400) * crl::time(1000));
	}
}

template <typename Request>
void ApiWrap::requestFileReference(
		Data::FileOrigin origin,
		FileReferencesHandler &&handler,
		Request &&data) {
	const auto i = _fileReferenceHandlers.find(origin);
	if (i != end(_fileReferenceHandlers)) {
		i->second.push_back(std::move(handler));
		return;
	}
	auto handlers = std::vector<FileReferencesHandler>();
	handlers.push_back(std::move(handler));
	_fileReferenceHandlers.emplace(origin, std::move(handlers));

	request(std::move(data)).done([=](const auto &result) {
		const auto parsed = Data::GetFileReferences(result);
		for (const auto &p : parsed.data) {
			// Unpack here the parsed pair by hand to workaround a GCC bug.
			// See https://gcc.gnu.org/bugzilla/show_bug.cgi?id=87122
			const auto &origin = p.first;
			const auto &reference = p.second;
			const auto documentId = std::get_if<DocumentFileLocationId>(
				&origin);
			if (documentId) {
				_session->data().document(
					documentId->id
				)->refreshFileReference(reference);
			}
			const auto photoId = std::get_if<PhotoFileLocationId>(&origin);
			if (photoId) {
				_session->data().photo(
					photoId->id
				)->refreshFileReference(reference);
			}
		}
		const auto i = _fileReferenceHandlers.find(origin);
		Assert(i != end(_fileReferenceHandlers));
		auto handlers = std::move(i->second);
		_fileReferenceHandlers.erase(i);
		for (auto &handler : handlers) {
			handler(parsed);
		}
	}).fail([=] {
		const auto i = _fileReferenceHandlers.find(origin);
		Assert(i != end(_fileReferenceHandlers));
		auto handlers = std::move(i->second);
		_fileReferenceHandlers.erase(i);
		for (auto &handler : handlers) {
			handler(UpdatedFileReferences());
		}
	}).send();
}

void ApiWrap::refreshFileReference(
		Data::FileOrigin origin,
		not_null<Storage::DownloadMtprotoTask*> task,
		int requestId,
		const QByteArray &current) {
	auto &sets = _session->secretChats().stickerSets();
	if (sets.refreshFileReference(task, requestId, current)) {
		return;
	}
	return refreshFileReference(origin, crl::guard(task, [=](
			const UpdatedFileReferences &data) {
		task->refreshFileReferenceFrom(data, requestId, current);
	}));
}

void ApiWrap::refreshFileReference(
		Data::FileOrigin origin,
		FileReferencesHandler &&handler) {
	const auto fail = [&] {
		handler(UpdatedFileReferences());
	};
	const auto request = [&](
			auto &&data,
			Fn<void()> &&additional = nullptr) {
		requestFileReference(
			origin,
			std::move(handler),
			std::move(data));
		if (additional) {
			const auto i = _fileReferenceHandlers.find(origin);
			Assert(i != end(_fileReferenceHandlers));
			if (i->second.size() == 1) {
				i->second.push_back([=](auto&&) {
					additional();
				});
			}
		}
	};
	v::match(origin.data, [&](Data::FileOriginMessage data) {
		if (peerIsSecretChat(data.peer)) {
			const auto item = _session->data().message(data);
			const auto media = item ? item->media() : nullptr;
			const auto doc = media ? media->document() : nullptr;
			const auto sticker = (doc && !doc->isSecretFile())
				? doc->sticker()
				: nullptr;
			const auto set = sticker
				? sticker->setOrigin()
				: Data::FileOrigin();
			if (set) {
				return refreshFileReference(set, std::move(handler));
			}
			return fail();
		}
		if (const auto item = _session->data().message(data)) {
			if (const auto iv = item->Get<HistoryMessageMediaForInstantView>()) {
				if (!iv->url.isEmpty()) {
					return refreshFileReference(
						Data::FileOriginWebPage{ iv->url },
						std::move(handler));
				}
			}
			if (const auto source
					= item->Get<HistoryMessageRichPageSource>()) {
				if (source->draftOrigin) {
					return refreshFileReference(
						Data::FileOrigin(*source->draftOrigin),
						std::move(handler));
				}
			}
			const auto media = item->media();
			const auto mediaStory = media ? media->storyId() : FullStoryId();
			const auto storyId = mediaStory
				? mediaStory
				: FullStoryId{
					(IsStoryMsgId(item->id)
						? item->history()->peer->id
						: PeerId()),
					(IsStoryMsgId(item->id)
						? StoryIdFromMsgId(item->id)
						: StoryId())
				};
			if (storyId) {
				request(MTPstories_GetStoriesByID(
					_session->data().peer(storyId.peer)->input(),
					MTP_vector<MTPint>(1, MTP_int(storyId.story))));
			} else if ((item->isScheduled() || item->isBusinessShortcut())
				&& (item->isSending() || item->hasFailed())) {
				// Not sent yet, there is no server id to request.
				fail();
			} else if (item->isScheduled()) {
				const auto realId = _session->scheduledMessages().lookupId(
					item);
				request(MTPmessages_GetScheduledMessages(
					item->history()->peer->input(),
					MTP_vector<MTPint>(1, MTP_int(realId))));
			} else if (item->isSavedMusicItem()) {
				const auto user = item->history()->peer->asUser();
				const auto media = item->media();
				const auto document = media ? media->document() : nullptr;
				if (user && document) {
					request(MTPusers_GetSavedMusicByID(
						user->inputUser(),
						MTP_vector<MTPInputDocument>(1, document->mtpInput())));
				} else {
					fail();
				}
			} else if (item->isBusinessShortcut()) {
				const auto &shortcuts = _session->data().shortcutMessages();
				const auto realId = shortcuts.lookupId(item);
				request(MTPmessages_GetQuickReplyMessages(
					MTP_flags(MTPmessages_GetQuickReplyMessages::Flag::f_id),
					MTP_int(item->shortcutId()),
					MTP_vector<MTPint>(1, MTP_int(realId)),
					MTP_long(0)));
			} else if (const auto channel = item->history()->peer->asChannel()) {
				request(MTPchannels_GetMessages(
					channel->inputChannel(),
					MTP_vector<MTPInputMessage>(
						1,
						MTP_inputMessageID(MTP_int(item->id)))));
			} else {
				request(MTPmessages_GetMessages(
					MTP_vector<MTPInputMessage>(
						1,
						MTP_inputMessageID(MTP_int(item->id)))));
			}
		} else {
			fail();
		}
	}, [&](Data::FileOriginUserPhoto data) {
		if (const auto user = _session->data().user(data.userId)) {
			request(MTPphotos_GetUserPhotos(
				user->inputUser(),
				MTP_int(-1),
				MTP_long(data.photoId),
				MTP_int(1)));
		} else {
			fail();
		}
	}, [&](Data::FileOriginFullUser data) {
		if (const auto user = _session->data().user(data.userId)) {
			request(MTPusers_GetFullUser(user->inputUser()));
		} else {
			fail();
		}
	}, [&](Data::FileOriginPeerPhoto data) {
		const auto peer = _session->data().peer(data.peerId);
		if (const auto channel = peer->asChannel()) {
			request(MTPchannels_GetFullChannel(
				channel->inputChannel()));
		} else if (const auto chat = peer->asChat()) {
			request(MTPmessages_GetFullChat(chat->inputChat()));
		} else {
			fail();
		}
	}, [&](Data::FileOriginCloudDraft data) {
		const auto peer = _session->data().peer(data.peerId);
		if (data.topicRootId) {
			request(MTPmessages_GetForumTopicsByID(
				peer->input(),
				MTP_vector<MTPint>(1, MTP_int(data.topicRootId.bare))));
		} else if (data.monoforumPeerId) {
			const auto sublistPeer = _session->data().peer(data.monoforumPeerId);
			using Flag = MTPmessages_GetSavedDialogsByID::Flag;
			const auto hasParent = !peer->isSelf();
			request(MTPmessages_GetSavedDialogsByID(
				MTP_flags(hasParent ? Flag::f_parent_peer : Flag(0)),
				hasParent ? peer->input() : MTPInputPeer(),
				MTP_vector<MTPInputPeer>(1, sublistPeer->input())));
		} else {
			request(MTPmessages_GetPeerDialogs(
				MTP_vector<MTPInputDialogPeer>(
					1,
					MTP_inputDialogPeer(peer->input()))));
		}
	}, [&](Data::FileOriginStickerSet data) {
		const auto isRecentAttached
			= (data.setId == Data::Stickers::CloudRecentAttachedSetId);
		if (data.setId == Data::Stickers::CloudRecentSetId
			|| data.setId == Data::Stickers::RecentSetId
			|| isRecentAttached) {
			auto done = [=] { crl::on_main(_session, [=] {
				if (isRecentAttached) {
					local().writeRecentMasks();
				} else {
					local().writeRecentStickers();
				}
			}); };
			request(MTPmessages_GetRecentStickers(
				MTP_flags(isRecentAttached
					? MTPmessages_GetRecentStickers::Flag::f_attached
					: MTPmessages_GetRecentStickers::Flags(0)),
				MTP_long(0)),
				std::move(done));
		} else if (data.setId == Data::Stickers::FavedSetId) {
			request(MTPmessages_GetFavedStickers(MTP_long(0)),
				[=] { crl::on_main(_session, [=] { local().writeFavedStickers(); }); });
		} else {
			request(MTPmessages_GetStickerSet(
				MTP_inputStickerSetID(
					MTP_long(data.setId),
					MTP_long(data.accessHash)),
				MTP_int(0)), // hash
				[=] { crl::on_main(_session, [=] {
					local().writeInstalledStickers();
					local().writeRecentStickers();
					local().writeFavedStickers();
				}); });
		}
	}, [&](Data::FileOriginSavedGifs data) {
		request(
			MTPmessages_GetSavedGifs(MTP_long(0)),
			[=] { crl::on_main(_session, [=] { local().writeSavedGifs(); }); });
	}, [&](Data::FileOriginWallpaper data) {
		const auto useSlug = data.ownerId
			&& (data.ownerId != session().userId())
			&& !data.slug.isEmpty();
		request(MTPaccount_GetWallPaper(useSlug
			? MTP_inputWallPaperSlug(MTP_string(data.slug))
			: MTP_inputWallPaper(
				MTP_long(data.paperId),
				MTP_long(data.accessHash))));
	}, [&](Data::FileOriginTheme data) {
		request(MTPaccount_GetTheme(
			MTP_string(Data::CloudThemes::Format()),
			MTP_inputTheme(
				MTP_long(data.themeId),
				MTP_long(data.accessHash))));
	}, [&](Data::FileOriginRingtones data) {
		request(MTPaccount_GetSavedRingtones(MTP_long(0)));
	}, [&](Data::FileOriginPremiumPreviews data) {
		request(MTPhelp_GetPremiumPromo());
	}, [&](Data::FileOriginTranscriptionModels data) {
		Core::App().speechCatalog().store().refreshReference(
			data.documentId,
			crl::guard(_session, std::move(handler)));
	}, [&](Data::FileOriginWebPage data) {
		request(MTPmessages_GetWebPage(
			MTP_string(data.url),
			MTP_int(0)));
	}, [&](Data::FileOriginStory data) {
		request(MTPstories_GetStoriesByID(
			_session->data().peer(data.peer)->input(),
			MTP_vector<MTPint>(1, MTP_int(data.story))));
	}, [&](const Data::FileOriginBotMediaPreview &data) {
		const auto bot = _session->data().user(data.botId);
		if (data.language) {
			request(
				MTPbots_GetPreviewInfo(
					bot->inputUser(),
					MTP_string(*data.language)));
		} else {
			request(MTPbots_GetPreviewMedias(bot->inputUser()));
		}
	}, [&](v::null_t) {
		fail();
	});
}

void ApiWrap::gotWebPages(
		ChannelData *channel,
		const MTPmessages_Messages &result,
		mtpRequestId req) {
	WebPageData::ApplyChanges(_session, channel, result);
	for (auto i = _webPagesPending.begin(); i != _webPagesPending.cend();) {
		if (i->second == req) {
			if (i->first->pendingTill > 0) {
				i->first->pendingTill = 0;
				i->first->failed = 1;
				_session->data().notifyWebPageUpdateDelayed(i->first);
			}
			i = _webPagesPending.erase(i);
		} else {
			++i;
		}
	}
	_session->data().sendWebPageGamePollTodoListNotifications();
}

void ApiWrap::updateStickers() {
	const auto now = crl::now();
	requestStickers(now);
	requestRecentStickers(now, false);
	requestFavedStickers(now);
	requestFeaturedStickers(now);
}

void ApiWrap::updateSavedGifs() {
	const auto now = crl::now();
	requestSavedGifs(now);
}

void ApiWrap::updateMasks() {
	const auto now = crl::now();
	requestMasks(now);
	requestRecentStickers(now, true);
}

void ApiWrap::updateCustomEmoji() {
	const auto now = crl::now();
	requestCustomEmoji(now);
	requestFeaturedEmoji(now);
}

void ApiWrap::requestSpecialStickersForce(
		bool faved,
		bool recent,
		bool attached) {
	if (faved) {
		requestFavedStickers(std::nullopt);
	} else if (recent || attached) {
		requestRecentStickers(std::nullopt, attached);
	}
}

void ApiWrap::setGroupStickerSet(
		not_null<ChannelData*> megagroup,
		const StickerSetIdentifier &set) {
	Expects(megagroup->mgInfo != nullptr);

	megagroup->mgInfo->stickerSet = set;
	request(MTPchannels_SetStickers(
		megagroup->inputChannel(),
		Data::InputStickerSet(set)
	)).send();
	_session->data().stickers().notifyUpdated(Data::StickersType::Stickers);
}

void ApiWrap::setGroupEmojiSet(
		not_null<ChannelData*> megagroup,
		const StickerSetIdentifier &set) {
	Expects(megagroup->mgInfo != nullptr);

	megagroup->mgInfo->emojiSet = set;
	request(MTPchannels_SetEmojiStickers(
		megagroup->inputChannel(),
		Data::InputStickerSet(set)
	)).send();
	_session->changes().peerUpdated(
		megagroup,
		Data::PeerUpdate::Flag::EmojiSet);
	_session->data().stickers().notifyUpdated(Data::StickersType::Emoji);
}

std::vector<not_null<DocumentData*>> *ApiWrap::stickersByEmoji(
		const QString &key) {
	const auto it = _stickersByEmoji.find(key);
	const auto sendRequest = [&] {
		if (it == _stickersByEmoji.end()) {
			return true;
		}
		const auto received = it->second.received;
		const auto now = crl::now();
		return (received > 0)
			&& (received + kStickersByEmojiInvalidateTimeout) <= now;
	}();
	if (sendRequest) {
		const auto hash = (it != _stickersByEmoji.end())
			? it->second.hash
			: uint64(0);
		request(MTPmessages_GetStickers(
			MTP_string(key),
			MTP_long(hash)
		)).done([=](const MTPmessages_Stickers &result) {
			if (result.type() == mtpc_messages_stickersNotModified) {
				return;
			}
			Assert(result.type() == mtpc_messages_stickers);
			const auto &data = result.c_messages_stickers();
			auto &entry = _stickersByEmoji[key];
			entry.list.clear();
			entry.list.reserve(data.vstickers().v.size());
			for (const auto &sticker : data.vstickers().v) {
				const auto document = _session->data().processDocument(
					sticker);
				if (document->sticker()) {
					entry.list.push_back(document);
				}
			}
			entry.hash = data.vhash().v;
			entry.received = crl::now();
			_session->data().stickers().notifyUpdated(
				Data::StickersType::Stickers);
		}).send();
	}
	if (it == _stickersByEmoji.end()) {
		_stickersByEmoji.emplace(key, StickersByEmoji());
	} else if (it->second.received > 0) {
		return &it->second.list;
	}
	return nullptr;
}

void ApiWrap::requestStickers(TimeId now) {
	if (!_session->data().stickers().updateNeeded(now)
		|| _stickersUpdateRequest) {
		return;
	}
	const auto done = [=](const MTPmessages_AllStickers &result) {
		_session->data().stickers().setLastUpdate(crl::now());
		_stickersUpdateRequest = 0;

		result.match([&](const MTPDmessages_allStickersNotModified&) {
		}, [&](const MTPDmessages_allStickers &data) {
			_session->data().stickers().setsReceived(
				data.vsets().v,
				data.vhash().v);
		});
	};
	_stickersUpdateRequest = request(MTPmessages_GetAllStickers(
		MTP_long(Api::CountStickersHash(_session, true))
	)).done(done).fail([=] {
		LOG(("App Fail: Failed to get stickers!"));
		done(MTP_messages_allStickersNotModified());
	}).send();
}

void ApiWrap::requestMasks(TimeId now) {
	if (!_session->data().stickers().masksUpdateNeeded(now)
		|| _masksUpdateRequest) {
		return;
	}
	const auto done = [=](const MTPmessages_AllStickers &result) {
		_session->data().stickers().setLastMasksUpdate(crl::now());
		_masksUpdateRequest = 0;

		result.match([&](const MTPDmessages_allStickersNotModified&) {
		}, [&](const MTPDmessages_allStickers &data) {
			_session->data().stickers().masksReceived(
				data.vsets().v,
				data.vhash().v);
		});
	};
	_masksUpdateRequest = request(MTPmessages_GetMaskStickers(
		MTP_long(Api::CountMasksHash(_session, true))
	)).done(done).fail([=] {
		LOG(("App Fail: Failed to get masks!"));
		done(MTP_messages_allStickersNotModified());
	}).send();
}

void ApiWrap::requestCustomEmoji(TimeId now) {
	if (!_session->data().stickers().emojiUpdateNeeded(now)
		|| _customEmojiUpdateRequest) {
		return;
	}
	const auto done = [=](const MTPmessages_AllStickers &result) {
		_session->data().stickers().setLastEmojiUpdate(crl::now());
		_customEmojiUpdateRequest = 0;

		result.match([&](const MTPDmessages_allStickersNotModified&) {
		}, [&](const MTPDmessages_allStickers &data) {
			_session->data().stickers().emojiReceived(
				data.vsets().v,
				data.vhash().v);
		});
	};
	_customEmojiUpdateRequest = request(MTPmessages_GetEmojiStickers(
		MTP_long(Api::CountCustomEmojiHash(_session, true))
	)).done(done).fail([=] {
		LOG(("App Fail: Failed to get custom emoji!"));
		done(MTP_messages_allStickersNotModified());
	}).send();
}

void ApiWrap::requestRecentStickers(
		std::optional<TimeId> now,
		bool attached) {
	const auto needed = !now
		? true
		: attached
		? _session->data().stickers().recentAttachedUpdateNeeded(*now)
		: _session->data().stickers().recentUpdateNeeded(*now);
	if (!needed) {
		return;
	}
	const auto requestId = [=]() -> mtpRequestId & {
		return attached
			? _recentAttachedStickersUpdateRequest
			: _recentStickersUpdateRequest;
	};
	if (requestId()) {
		return;
	}
	const auto finish = [=] {
		auto &stickers = _session->data().stickers();
		if (attached) {
			stickers.setLastRecentAttachedUpdate(crl::now());
		} else {
			stickers.setLastRecentUpdate(crl::now());
		}
		requestId() = 0;
	};
	const auto flags = attached
		? MTPmessages_getRecentStickers::Flag::f_attached
		: MTPmessages_getRecentStickers::Flags(0);
	requestId() = request(MTPmessages_GetRecentStickers(
		MTP_flags(flags),
		MTP_long(now ? Api::CountRecentStickersHash(_session, attached) : 0)
	)).done([=](const MTPmessages_RecentStickers &result) {
		finish();

		switch (result.type()) {
		case mtpc_messages_recentStickersNotModified: return;
		case mtpc_messages_recentStickers: {
			const auto &d = result.c_messages_recentStickers();
			_session->data().stickers().specialSetReceived(
				attached
					? Data::Stickers::CloudRecentAttachedSetId
					: Data::Stickers::CloudRecentSetId,
				tr::lng_recent_stickers(tr::now),
				d.vstickers().v,
				d.vhash().v,
				d.vpacks().v,
				d.vdates().v);
		} return;
		default: Unexpected("Type in ApiWrap::recentStickersDone()");
		}
	}).fail([=] {
		finish();

		LOG(("App Fail: Failed to get recent stickers!"));
	}).send();
}

void ApiWrap::refreshFavedStickers() {
	requestFavedStickers(std::nullopt);
}

void ApiWrap::requestFavedStickers(std::optional<TimeId> now) {
	if (now) {
		if (!_session->data().stickers().favedUpdateNeeded(*now)
			|| _favedStickersUpdateRequest) {
			return;
		}
	}
	_favedStickersUpdateRequest = request(MTPmessages_GetFavedStickers(
		MTP_long(now ? Api::CountFavedStickersHash(_session) : 0)
	)).done([=](const MTPmessages_FavedStickers &result) {
		_session->data().stickers().setLastFavedUpdate(crl::now());
		_favedStickersUpdateRequest = 0;

		switch (result.type()) {
		case mtpc_messages_favedStickersNotModified: return;
		case mtpc_messages_favedStickers: {
			const auto &d = result.c_messages_favedStickers();
			_session->data().stickers().specialSetReceived(
				Data::Stickers::FavedSetId,
				Lang::Hard::FavedSetTitle(),
				d.vstickers().v,
				d.vhash().v,
				d.vpacks().v);
		} return;
		default: Unexpected("Type in ApiWrap::favedStickersDone()");
		}
	}).fail([=] {
		_session->data().stickers().setLastFavedUpdate(crl::now());
		_favedStickersUpdateRequest = 0;

		LOG(("App Fail: Failed to get faved stickers!"));
	}).send();
}

void ApiWrap::requestFeaturedStickers(TimeId now) {
	if (!_session->data().stickers().featuredUpdateNeeded(now)
		|| _featuredStickersUpdateRequest) {
		return;
	}
	_featuredStickersUpdateRequest = request(MTPmessages_GetFeaturedStickers(
		MTP_long(Api::CountFeaturedStickersHash(_session))
	)).done([=](const MTPmessages_FeaturedStickers &result) {
		_featuredStickersUpdateRequest = 0;
		_session->data().stickers().featuredSetsReceived(result);
	}).fail([=] {
		_featuredStickersUpdateRequest = 0;
		_session->data().stickers().setLastFeaturedUpdate(crl::now());
		LOG(("App Fail: Failed to get featured stickers!"));
	}).send();
}

rpl::producer<bool> ApiWrap::featuredEmojiLoadingValue() const {
	return _featuredEmojiLoading.value();
}

void ApiWrap::requestFeaturedEmoji(TimeId now) {
	if (!_session->data().stickers().featuredEmojiUpdateNeeded(now)
		|| _featuredEmojiLoading.current()) {
		return;
	}
	_featuredEmojiLoading = true;
	request(
		MTPmessages_GetFeaturedEmojiStickers(
			MTP_long(Api::CountFeaturedStickersHash(_session)))
	).done([=](const MTPmessages_FeaturedStickers &result) {
		_session->data().stickers().featuredEmojiSetsReceived(result);
		_featuredEmojiLoading = false;
	}).fail([=] {
		_session->data().stickers().setLastFeaturedEmojiUpdate(crl::now());
		_featuredEmojiLoading = false;
		LOG(("App Fail: Failed to get featured emoji!"));
	}).send();
}

void ApiWrap::requestSavedGifs(TimeId now) {
	if (!_session->data().stickers().savedGifsUpdateNeeded(now)
		|| _savedGifsUpdateRequest) {
		return;
	}
	_savedGifsUpdateRequest = request(MTPmessages_GetSavedGifs(
		MTP_long(Api::CountSavedGifsHash(_session))
	)).done([=](const MTPmessages_SavedGifs &result) {
		_session->data().stickers().setLastSavedGifsUpdate(crl::now());
		_savedGifsUpdateRequest = 0;

		switch (result.type()) {
		case mtpc_messages_savedGifsNotModified: return;
		case mtpc_messages_savedGifs: {
			const auto &d = result.c_messages_savedGifs();
			_session->data().stickers().gifsReceived(
				d.vgifs().v,
				d.vhash().v);
		} return;
		default: Unexpected("Type in ApiWrap::savedGifsDone()");
		}
	}).fail([=] {
		_session->data().stickers().setLastSavedGifsUpdate(crl::now());
		_savedGifsUpdateRequest = 0;

		LOG(("App Fail: Failed to get saved gifs!"));
	}).send();
}

void ApiWrap::readFeaturedSetDelayed(uint64 setId) {
	if (!_featuredSetsRead.contains(setId)) {
		_featuredSetsRead.insert(setId);
		_featuredSetsReadTimer.callOnce(kReadFeaturedSetsTimeout);
	}
}

void ApiWrap::readFeaturedSets() {
	auto &stickers = _session->data().stickers();
	const auto &sets = stickers.sets();
	auto emoji = false;
	auto read = 0;
	auto ids = QVector<MTPlong>();
	for (const auto id : base::take(_featuredSetsRead)) {
		const auto i = sets.find(id);
		if (i == sets.end()
			|| !(i->second->flags & Data::StickersSetFlag::Unread)) {
			continue;
		}
		i->second->flags &= ~Data::StickersSetFlag::Unread;
		ids.push_back(MTP_long(id));
		if (i->second->type() == Data::StickersType::Emoji) {
			emoji = true;
		} else {
			++read;
		}
	}
	if (ids.empty()) {
		return;
	}
	if (read) {
		stickers.setFeaturedSetsUnreadCount(
			std::max(0, stickers.featuredSetsUnreadCount() - read));
	}
	request(
		MTPmessages_ReadFeaturedStickers(MTP_vector<MTPlong>(ids))).done([=] {
		auto &stickers = _session->data().stickers();
		if (read) {
			local().writeFeaturedStickers();
			stickers.notifyUpdated(Data::StickersType::Stickers);
		}
		if (emoji) {
			local().writeFeaturedCustomEmoji();
			stickers.notifyUpdated(Data::StickersType::Emoji);
		}
	}).send();
}

void ApiWrap::resolveJumpToDate(
		Dialogs::Key chat,
		const QDate &date,
		Fn<void(not_null<PeerData*>, MsgId)> callback) {
	resolveJumpToTime(
		chat,
		TimeId(date.startOfDay().toSecsSinceEpoch()),
		std::move(callback));
}

void ApiWrap::resolveJumpToTime(
		Dialogs::Key chat,
		TimeId when,
		Fn<void(not_null<PeerData*>, MsgId)> callback) {
	if (const auto peer = chat.peer()) {
		const auto topic = chat.topic();
		const auto sublist = chat.sublist();
		const auto rootId = topic ? topic->rootId() : MsgId();
		const auto monoforumPeerId = sublist
			? sublist->sublistPeer()->id
			: PeerId();
		resolveJumpToHistoryTime(
			peer,
			rootId,
			monoforumPeerId,
			when,
			std::move(callback));
	}
}

template <typename Callback>
void ApiWrap::requestMessageAfterTime(
	not_null<PeerData*> peer,
	MsgId topicRootId,
	PeerId monoforumPeerId,
	TimeId when,
	Callback &&callback) {
	// API returns a message with date <= offset_date.
	// So we request a message with offset_date = desired_date - 1 and add_offset = -1.
	// This should give us the first message with date >= desired_date.
	const auto offsetId = 0;
	const auto offsetDate = when - 1;
	const auto addOffset = -1;
	const auto limit = 1;
	const auto maxId = 0;
	const auto minId = 0;
	const auto historyHash = uint64(0);

	auto send = [&](auto &&serialized) {
		request(std::move(serialized)).done([
			=,
			callback = std::forward<Callback>(callback)
		](const MTPmessages_Messages &result) {
			const auto handleMessages = [&](auto &messages) {
				_session->data().processUsers(messages.vusers());
				_session->data().processChats(messages.vchats());
				return &messages.vmessages().v;
			};
			const auto list = result.match([&](
					const MTPDmessages_messages &data) {
				peer->processTopics(data.vtopics());
				return handleMessages(data);
			}, [&](const MTPDmessages_messagesSlice &data) {
				peer->processTopics(data.vtopics());
				return handleMessages(data);
			}, [&](const MTPDmessages_channelMessages &data) {
				if (const auto channel = peer->asChannel()) {
					channel->ptsReceived(data.vpts().v);
				} else {
					LOG(("API Error: received messages.channelMessages when "
						"no channel was passed! (ApiWrap::jumpToDate)"));
				}
				peer->processTopics(data.vtopics());
				return handleMessages(data);
			}, [&](const MTPDmessages_messagesNotModified &) {
				LOG(("API Error: received messages.messagesNotModified! "
					"(ApiWrap::jumpToDate)"));
				return (const QVector<MTPMessage>*)nullptr;
			});
			if (list) {
				_session->data().processMessages(
					*list,
					NewMessageType::Existing);
				for (const auto &message : *list) {
					if (DateFromMessage(message) >= offsetDate) {
						callback(IdFromMessage(message));
						return;
					}
				}
			}
			callback(ShowAtUnreadMsgId);
		}).send();
	};
	if (topicRootId) {
		send(MTPmessages_GetReplies(
			peer->input(),
			MTP_int(topicRootId),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(addOffset),
			MTP_int(limit),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)));
	} else if (monoforumPeerId) {
		send(MTPmessages_GetSavedHistory(
			MTP_flags(MTPmessages_GetSavedHistory::Flag::f_parent_peer),
			peer->input(),
			session().data().peer(monoforumPeerId)->input(),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(addOffset),
			MTP_int(limit),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)));
	} else {
		send(MTPmessages_GetHistory(
			peer->input(),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(addOffset),
			MTP_int(limit),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)));
	}
}

void ApiWrap::resolveJumpToHistoryTime(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		TimeId when,
		Fn<void(not_null<PeerData*>, MsgId)> callback) {
	if (const auto channel = peer->migrateTo()) {
		return resolveJumpToHistoryTime(
			channel,
			topicRootId,
			monoforumPeerId,
			when,
			std::move(callback));
	}
	const auto jumpToDateInPeer = [=] {
		requestMessageAfterTime(
			peer,
			topicRootId,
			monoforumPeerId,
			when,
			[=](MsgId itemId) { callback(peer, itemId); });
	};
	const auto migrated = (topicRootId || monoforumPeerId)
		? nullptr
		: peer->migrateFrom();
	if (migrated) {
		requestMessageAfterTime(
			migrated,
			MsgId(),
			PeerId(),
			when,
			[=](MsgId itemId) {
				if (itemId) {
					callback(migrated, itemId);
				} else {
					jumpToDateInPeer();
				}
			});
	} else {
		jumpToDateInPeer();
	}
}

void ApiWrap::requestHistory(
		not_null<History*> history,
		MsgId messageId,
		SliceType slice,
		Fn<void(const MTPmessages_Messages&)> received) {
	const auto peer = history->peer;
	const auto key = HistoryRequest{
		peer,
		messageId,
		slice,
	};
	const auto [i, inserted] = _historyRequests.emplace(key);
	if (received) {
		i->second.push_back(std::move(received));
	}
	if (!inserted) {
		return;
	}

	const auto prepared = Api::PrepareHistoryRequest(peer, messageId, slice);
	auto &histories = history->owner().histories();
	const auto requestType = Data::Histories::RequestType::History;
	histories.sendRequest(history, requestType, [=](Fn<void()> finish) {
		return request(
			std::move(prepared)
		).done([=](const Api::HistoryRequestResult &result) {
			const auto callbacks = _historyRequests.take(key);
			auto parsed = Api::ParseHistoryResult(
				peer,
				messageId,
				slice,
				result);
			const auto hasExactCount = result.match(
				[](const MTPDmessages_messages &) { return true; },
				[](const MTPDmessages_messagesNotModified &) { return false; },
				[](const auto &data) { return !data.is_inexact(); });
			const auto searchedRange = HistorySearchedRange(
				result,
				parsed.noSkipRange,
				messageId,
				slice);
			if (callbacks) {
				for (const auto &callback : *callbacks) {
					callback(result);
				}
			}
			history->messages().addReceivedSlice(
				std::move(parsed.messageIds),
				parsed.noSkipRange,
				hasExactCount
					? std::make_optional(parsed.fullCount)
					: std::nullopt,
				searchedRange);
			finish();
		}).fail([=](const MTP::Error &error) {
			_historyRequests.remove(key);
			if (error.type() == u"CHANNEL_PRIVATE"_q
				&& peer->isChannel()
				&& peer->asChannel()->invitePeekExpires()) {
				peer->asChannel()->privateErrorReceived();
			} else if (error.type() == u"CHANNEL_PRIVATE"_q
				|| error.type() == u"CHANNEL_PUBLIC_GROUP_NA"_q
				|| error.type() == u"USER_BANNED_IN_CHANNEL"_q) {
				history->owner().notifyHistoryAccessLost(history);
			}
			finish();
		}).send();
	});
}

void ApiWrap::requestSharedMedia(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		SharedMediaType type,
		MsgId messageId,
		SliceType slice) {
	const auto key = SharedMediaRequest{
		peer,
		topicRootId,
		monoforumPeerId,
		type,
		messageId,
		slice,
	};
	if (_sharedMediaRequests.contains(key)) {
		return;
	}

	const auto prepared = Api::PrepareSearchRequest(
		peer,
		topicRootId,
		monoforumPeerId,
		type,
		QString(),
		messageId,
		slice);
	if (!prepared) {
		return;
	}

	const auto history = _session->data().history(peer);
	auto &histories = history->owner().histories();
	const auto requestType = Data::Histories::RequestType::History;
	histories.sendRequest(history, requestType, [=](Fn<void()> finish) {
		return request(
			std::move(*prepared)
		).done([=](const Api::SearchRequestResult &result) {
			_sharedMediaRequests.remove(key);
			auto parsed = Api::ParseSearchResult(
				peer,
				type,
				messageId,
				slice,
				result);
			sharedMediaDone(
				peer,
				topicRootId,
				monoforumPeerId,
				type,
				std::move(parsed));
			finish();
		}).fail([=] {
			_sharedMediaRequests.remove(key);
			finish();
		}).send();
	});
	_sharedMediaRequests.emplace(key);
}

void ApiWrap::requestPinnedMessagesIfNeeded(
		not_null<PeerData*> peer,
		MsgId messageId,
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	if (!IsServerMsgId(messageId)) {
		return;
	}
	const auto requestOne = [&](MsgId topic, PeerId mono) {
		const auto snapshot = _session->storage().snapshot(
			Storage::SharedMediaQuery(
				Storage::SharedMediaKey(
					peer->id,
					topic,
					mono,
					SharedMediaType::Pinned,
					messageId),
				0,
				0));
		if (!snapshot.count || snapshot.messageIds.contains(messageId)) {
			return;
		}
		requestSharedMedia(
			peer,
			topic,
			mono,
			SharedMediaType::Pinned,
			messageId,
			SliceType::Around);
	};
	requestOne(MsgId(0), PeerId(0));
	if (topicRootId && peer->forumTopicFor(topicRootId)) {
		requestOne(topicRootId, PeerId(0));
	}
	if (monoforumPeerId && peer->monoforumSublistFor(monoforumPeerId)) {
		requestOne(MsgId(0), monoforumPeerId);
	}
}

void ApiWrap::sharedMediaDone(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		SharedMediaType type,
		Api::SearchResult &&parsed) {
	const auto topic = peer->forumTopicFor(topicRootId);
	const auto sublist = peer->monoforumSublistFor(monoforumPeerId);
	if ((topicRootId && !topic) || (monoforumPeerId && !sublist)) {
		return;
	}
	const auto hasMessages = !parsed.messageIds.empty();
	_session->storage().add(Storage::SharedMediaAddSlice(
		peer->id,
		topicRootId,
		monoforumPeerId,
		type,
		std::move(parsed.messageIds),
		parsed.noSkipRange,
		parsed.fullCount
	));
	if (type == SharedMediaType::Pinned && hasMessages) {
		peer->owner().history(peer)->setHasPinnedMessages(true);
		if (topic) {
			topic->setHasPinnedMessages(true);
		}
		if (sublist) {
			sublist->setHasPinnedMessages(true);
		}
	}
}

mtpRequestId ApiWrap::requestGlobalMedia(
		Storage::SharedMediaType type,
		const QString &query,
		int32 offsetRate,
		Data::MessagePosition offsetPosition,
		bool onlyForwardable,
		Fn<void(Api::GlobalMediaResult)> done) {
	auto prepared = Api::PrepareGlobalMediaRequest(
		_session,
		offsetRate,
		offsetPosition,
		type,
		query);
	if (!prepared) {
		done({});
		return 0;
	}
	return request(
		std::move(*prepared)
	).done([=](const Api::SearchRequestResult &result) {
		done(Api::ParseGlobalMediaResult(_session, result, onlyForwardable));
	}).fail([=] {
		done({});
	}).send();
}

void ApiWrap::sendAction(const SendAction &action) {
	if (!action.options.scheduled
		&& !action.options.shortcutId
		&& !action.replaceMediaOf) {
		const auto topicRootId = action.replyTo.topicRootId;
		const auto topic = topicRootId
			? action.history->peer->forumTopicFor(topicRootId)
			: nullptr;
		const auto monoforumPeerId = action.replyTo.monoforumPeerId;
		const auto sublist = monoforumPeerId
			? action.history->peer->monoforumSublistFor(monoforumPeerId)
			: nullptr;
		if (topic) {
			topic->readTillEnd();
		} else if (sublist && sublist->parentChat()) {
			sublist->readTillEnd();
		} else {
			_session->data().histories().readInbox(action.history);
		}
		action.history->getReadyFor(ShowAtTheEndMsgId);
	}
	_sendActions.fire_copy(action);
}

void ApiWrap::finishForwarding(const SendAction &action, bool forward) {
	const auto history = action.history;
	const auto topicRootId = action.replyTo.topicRootId;
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	auto toForward = (forward
		&& !action.fromOutsideChat
		&& !action.replyTo.storyId)
		? history->resolveForwardDraft(topicRootId, monoforumPeerId)
		: Data::ResolvedForwardDraft();
	if (!toForward.items.empty()) {
		const auto error = GetErrorForSending(
			history->peer,
			{
				.topicRootId = topicRootId,
				.forward = &toForward.items,
			});
		if (error) {
			return;
		}

		history->setForwardDraft(topicRootId, monoforumPeerId, {});
		forwardMessages(std::move(toForward), action);
	}

	_session->data().sendHistoryChangeNotifications();
	if (!action.options.shortcutId) {
		_session->changes().historyUpdated(
			history,
			(action.options.scheduled
				? Data::HistoryUpdate::Flag::ScheduledSent
				: Data::HistoryUpdate::Flag::MessageSent));
	}
}

FullMsgId ApiWrap::forwardMessages(
		Data::ResolvedForwardDraft &&draft,
		SendAction action,
		FnMut<void()> &&successCallback,
		Fn<void(const MessageIdsList&)> sentCallback) {
	Expects(!draft.items.empty());

	if (action.history->peer->isSecretChat()) {
		LOG(("API Error: forwarding into a secret chat is not "
			"supported."));
		return {};
	}

	auto &histories = _session->data().histories();

	draft.options = HistoryView::Controls::NormalizeForwardOptions(
		_session,
		draft.items,
		draft.options);

	const auto collected = CollectForwardRanges(draft.items);
	if (collected.empty()) {
		if (sentCallback) {
			sentCallback({});
		}
		return {};
	}

	struct SharedCallback {
		int requestsLeft = 0;
		FnMut<void()> callback;
	};
	const auto shared = successCallback
		? std::make_shared<SharedCallback>()
		: std::shared_ptr<SharedCallback>();
	if (successCallback) {
		shared->callback = std::move(successCallback);
	}

	const auto count = int(draft.items.size());
	const auto genClientSideMessage = action.generateLocal
		&& (count == 1)
		&& !draft.items.front()->isEphemeral()
		&& (draft.options == Data::ForwardOptions::PreserveInfo);
	const auto history = action.history;
	const auto peer = history->peer;

	if (!action.options.scheduled && !action.options.shortcutId) {
		histories.readInbox(history);
	}
	const auto sendAs = action.options.sendAs;
	const auto silentPost = ShouldSendSilent(peer, action.options);

	using SendFlag = MTPmessages_ForwardMessages::Flag;
	auto flags = MessageFlags();
	auto sendFlags = SendFlag() | SendFlag();
	FillMessagePostFlags(action, peer, flags);
	if (silentPost) {
		sendFlags |= SendFlag::f_silent;
	}
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
		sendFlags |= SendFlag::f_schedule_date;
		if (action.options.scheduleRepeatPeriod) {
			sendFlags |= SendFlag::f_schedule_repeat_period;
		}
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
		sendFlags |= SendFlag::f_quick_reply_shortcut;
	}
	if (action.options.effectId) {
		sendFlags |= SendFlag::f_effect;
	}
	if (draft.options != Data::ForwardOptions::PreserveInfo) {
		sendFlags |= SendFlag::f_drop_author;
	}
	if (draft.options == Data::ForwardOptions::NoNamesAndCaptions) {
		sendFlags |= SendFlag::f_drop_media_captions;
	}
	if (sendAs) {
		sendFlags |= SendFlag::f_send_as;
	}
	if (action.options.suggest) {
		sendFlags |= SendFlag::f_suggested_post;
	}
	const auto kGeneralId = Data::ForumTopic::kGeneralId;
	const auto topicRootId = action.replyTo.topicRootId;
	const auto topMsgId = (topicRootId == kGeneralId)
		? MsgId(0)
		: topicRootId;
	if (topMsgId) {
		sendFlags |= SendFlag::f_top_msg_id;
	}
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	const auto monoforumPeer = monoforumPeerId
		? session().data().peer(monoforumPeerId).get()
		: nullptr;
	if (monoforumPeer || (action.options.suggest && action.replyTo)) {
		sendFlags |= SendFlag::f_reply_to;
	}

	auto forwardFrom = collected.front().items.front()->history()->peer;
	auto fromEphemeral = false;
	auto ids = QVector<MTPint>();
	auto randomIds = QVector<MTPlong>();
	auto localIds = std::shared_ptr<base::flat_map<uint64, FullMsgId>>();
	auto localId = FullMsgId();

	const auto sendAccumulated = [&] {
		if (ids.isEmpty()) {
			return;
		}
		if (shared) {
			++shared->requestsLeft;
		}
		const auto idsCopy = localIds;
		const auto scheduled = action.options.scheduled;
		const auto starsPaid = std::min(
			action.options.starsApproved,
			int(ids.size() * peer->starsPerMessageChecked()));
		auto oneFlags = sendFlags;
		if (fromEphemeral) {
			oneFlags |= SendFlag::f_from_ephemeral;
		} else {
			oneFlags &= ~SendFlag::f_from_ephemeral;
		}
		if (starsPaid) {
			action.options.starsApproved -= starsPaid;
			oneFlags |= SendFlag::f_allow_paid_stars;
		}
		auto buildMessage = [=](
				not_null<History*> history,
				FullReplyTo replyTo)
			-> Data::Histories::PreparedMessage {
			const auto kGeneralId = Data::ForumTopic::kGeneralId;
			const auto realTopMsgId = (replyTo.topicRootId == kGeneralId)
				? MsgId(0)
				: replyTo.topicRootId;
			auto flags = oneFlags;
			if (realTopMsgId) {
				flags |= SendFlag::f_top_msg_id;
			} else {
				flags &= ~SendFlag::f_top_msg_id;
			}
			return MTPmessages_ForwardMessages(
				MTP_flags(flags),
				forwardFrom->input(),
				MTP_vector<MTPint>(ids),
				MTP_vector<MTPlong>(randomIds),
				history->peer->input(),
				MTP_int(realTopMsgId),
				(action.options.suggest
					? ReplyToForMTP(history, replyTo)
					: monoforumPeer
					? MTP_inputReplyToMonoForum(
						monoforumPeer->input())
					: MTPInputReplyTo()),
				MTP_int(action.options.scheduled),
				MTP_int(action.options.scheduleRepeatPeriod),
				(sendAs
					? sendAs->input()
					: MTP_inputPeerEmpty()),
				Data::ShortcutIdToMTP(
					&history->session(),
					action.options.shortcutId),
				MTP_long(action.options.effectId),
				MTPint(),
				MTP_long(starsPaid),
				Api::SuggestToMTP(action.options.suggest));
		};
		histories.sendPreparedMessage(
			history,
			(action.options.suggest
				? action.replyTo
				: FullReplyTo{ .topicRootId = topicRootId }),
			uint64(0),
			std::move(buildMessage),
			[=](const MTPUpdates &result, const MTP::Response &) {
				if (!scheduled) {
					_session->api().updates().checkForSentToScheduled(
						result);
				}
				if (sentCallback) {
					sentCallback(SentMessageIds(result, peer->id));
				}
				if (shared && !--shared->requestsLeft) {
					shared->callback();
				}
				if (peer->isSelf() && _session->premium()) {
					ProcessRecentSelfForwards(
						_session,
						result,
						peer->id,
						forwardFrom->id);
				}
			},
			[=](const MTP::Error &error, const MTP::Response &) {
				if (sentCallback) {
					sentCallback({});
				}
				if (idsCopy) {
					for (const auto &[randomId, itemId] : *idsCopy) {
						_session->api().sendMessageFail(
							error,
							peer,
							randomId,
							itemId);
					}
				} else {
					_session->api().sendMessageFail(error, peer);
				}
			});

		ids.resize(0);
		randomIds.resize(0);
		localIds = nullptr;
	};

	ids.reserve(count);
	randomIds.reserve(count);
	for (const auto &range : collected) {
		if (const auto item = range.items.front(); item->isSavedMusicItem()) {
			if (shared) {
				++shared->requestsLeft;
			}
			Api::ForwardSavedMusic(
				action,
				item,
				[=](bool success) {
					if (success && shared && !--shared->requestsLeft) {
						shared->callback();
					}
				});
			action.options.starsApproved -= std::min(
				action.options.starsApproved,
				peer->starsPerMessageChecked());
			continue;
		}
		fromEphemeral = range.fromEphemeral;
		for (const auto &item : range.items) {
			const auto randomId = base::RandomValue<uint64>();
			if (genClientSideMessage) {
				const auto newId = FullMsgId(
					peer->id,
					_session->data().nextLocalMessageId());
				history->addNewLocalMessage({
					.id = newId.msg,
					.flags = flags,
					.from = NewMessageFromId(action),
					.replyTo = {
						.topicRootId = topMsgId,
						.monoforumPeerId = monoforumPeerId,
					},
					.date = NewMessageDate(action.options),
					.shortcutId = action.options.shortcutId,
					.starsPaid = action.options.starsApproved,
					.postAuthor = NewMessagePostAuthor(action),
					.suggest = HistoryMessageSuggestInfo(action.options),
					// forwarded messages don't have effects
					//.effectId = action.options.effectId,
				}, item);
				_session->data().registerMessageRandomId(randomId, newId);
				if (!localIds) {
					localIds = std::make_shared<base::flat_map<uint64, FullMsgId>>();
				}
				localIds->emplace(randomId, newId);
				localId = newId;
			}
			const auto newFrom = item->history()->peer;
			if (forwardFrom != newFrom) {
				sendAccumulated();
				forwardFrom = newFrom;
			}
			ids.push_back(range.fromEphemeral
				? MTP_int(_session->ephemeralMessages().lookupId(item))
				: MTP_int(item->id));
			randomIds.push_back(MTP_long(randomId));
		}
		sendAccumulated();
	}
	_session->data().sendHistoryChangeNotifications();
	return localId;
}

void ApiWrap::shareContact(
		const QString &phone,
		const QString &firstName,
		const QString &lastName,
		const SendAction &action,
		Fn<void(bool)> done) {
	const auto userId = UserId(0);
	sendSharedContact(
		phone,
		firstName,
		lastName,
		userId,
		QString(),
		{},
		action,
		std::move(done));
}

void ApiWrap::shareContact(
		not_null<UserData*> user,
		const SendAction &action,
		Fn<void(bool)> done,
		const TextWithTags &caption) {
	const auto userId = peerToUser(user->id);
	const auto phone = _session->data().findContactPhone(user);
	if (phone.isEmpty()) {
		if (done) {
			done(false);
		}
		return;
	}
	return sendSharedContact(
		phone,
		user->firstName,
		user->lastName,
		userId,
		QString(),
		caption,
		action,
		std::move(done));
}

void ApiWrap::shareContact(
		const Data::SharedContact &contact,
		const SendAction &action,
		const TextWithTags &caption) {
	sendSharedContact(
		contact.phoneNumber,
		contact.firstName,
		contact.lastName,
		contact.userId,
		contact.vcard,
		caption,
		action,
		nullptr);
}

void ApiWrap::sendSharedContact(
		const QString &phone,
		const QString &firstName,
		const QString &lastName,
		UserId userId,
		const QString &vcard,
		const TextWithTags &caption,
		const SendAction &action,
		Fn<void(bool)> done) {
	if (action.history->peer->isSecretChat()) {
		SecretChats::ShareContact(
			{
				.userId = userId,
				.firstName = firstName,
				.lastName = lastName,
				.phoneNumber = phone,
				.vcard = vcard,
			},
			action,
			caption,
			std::move(done));
		return;
	}
	sendAction(action);

	const auto history = action.history;
	const auto peer = history->peer;

	const auto newId = FullMsgId(
		peer->id,
		_session->data().nextLocalMessageId());
	auto flags = NewMessageFlags(peer);
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
	}
	FillMessagePostFlags(action, peer, flags);
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
	}
	auto text = TextWithEntities{
		caption.text,
		TextUtilities::ConvertTextTagsToEntities(caption.tags),
	};
	TextUtilities::PrepareForSending(
		text,
		Ui::ItemTextOptions(history, _session->user()).flags);
	const auto localMedia = MTP_messageMediaContact(
		MTP_string(phone),
		MTP_string(firstName),
		MTP_string(lastName),
		MTP_string(vcard),
		MTP_long(userId.bare));

	const auto item = history->addNewLocalMessage(
		{
			.id = newId.msg,
			.flags = flags,
			.from = NewMessageFromId(action),
			.replyTo = action.replyTo,
			.date = NewMessageDate(action.options),
			.shortcutId = action.options.shortcutId,
			.starsPaid = action.options.starsApproved,
			.postAuthor = NewMessagePostAuthor(action),
			.effectId = action.options.effectId,
			.suggest = HistoryMessageSuggestInfo(action.options),
		},
		text,
		localMedia);

	const auto media = MTP_inputMediaContact(
		MTP_string(phone),
		MTP_string(firstName),
		MTP_string(lastName),
		MTP_string(vcard));
	sendMedia(item, media, action.options, std::move(done));

	_session->data().sendHistoryChangeNotifications();
	_session->changes().historyUpdated(
		history,
		(action.options.scheduled
			? Data::HistoryUpdate::Flag::ScheduledSent
			: Data::HistoryUpdate::Flag::MessageSent));
}

void ApiWrap::sendVoiceMessage(
		QByteArray result,
		VoiceWaveform waveform,
		crl::time duration,
		bool video,
		Api::RoundVideoSource videoSource,
		rpl::producer<HistoryTranscription> transcription,
		const SendAction &action) {
	const auto peerId = action.history->peer->id;
	if (const auto batch = _session->data().histories().collectingPaidSend(
			peerId)) {
		batch->postpone([=] {
			sendVoiceMessage(
				result,
				waveform,
				duration,
				video,
				videoSource,
				rpl::duplicate(transcription),
				action);
		});
		return;
	}
	const auto to = FileLoadTaskOptions(action);
	_transcribes->whenSent(std::move(transcription), action, [=](
			HistoryTranscription transcription) {
		_fileLoader->addTask(
			std::make_unique<FileLoadTask>(FileLoadTask::VoiceArgs{
				.session = &session(),
				.voice = result,
				.duration = duration,
				.waveform = waveform,
				.video = video,
				.videoSource = videoSource,
				.to = to,
				.transcription = std::move(transcription),
			}));
	});
}

void ApiWrap::editMedia(
		Ui::PreparedList &&list,
		SendMediaType type,
		TextWithTags &&caption,
		const SendAction &action) {
	if (list.files.empty()) return;

	auto &file = list.files.front();
	auto to = FileLoadTaskOptions(action);
	const auto existing = to.replaceMediaOf
		? session().data().message(action.history->peer, to.replaceMediaOf)
		: nullptr;
	if (existing && existing->computeSuggestionActions()
		== SuggestionActions::AcceptAndDecline) {
		to.replyTo.messageId = {
			action.history->peer->id,
			to.replaceMediaOf
		};
		to.replyTo.monoforumPeerId = existing->sublistPeerId();
		to.replaceMediaOf = MsgId();
	}
	const auto forceFile = (type == SendMediaType::File)
		&& (file.type == Ui::PreparedFile::Type::Video);
	_fileLoader->addTask(std::make_unique<FileLoadTask>(FileLoadTask::Args{
		.session = &session(),
		.filepath = file.path,
		.content = file.content,
		.information = std::move(file.information),
		.videoCover = PrepareVideoCoverTask(&session(), file, to),
		.type = type,
		.to = to,
		.caption = caption,
		.spoiler = file.spoiler,
		.album = nullptr,
		.forceFile = forceFile,
		.sendLargePhotos = file.sendLargePhotos,
		.archive = file.archive,
		.idOverride = 0,
		.displayName = file.displayName,
		.temporaryPath = std::move(file.temporaryPath),
	}));
}

void ApiWrap::sendFiles(
		Ui::PreparedList &&list,
		SendMediaType type,
		std::shared_ptr<SendingAlbum> album,
		SendAction action) {
	const auto peerId = action.history->peer->id;
	if (const auto batch = _session->data().histories().collectingPaidSend(
			peerId)) {
		const auto files = std::make_shared<Ui::PreparedList>(
			std::move(list));
		batch->postpone([=] {
			sendFiles(std::move(*files), type, album, action);
		});
		return;
	}
	const auto &ephemeral = _session->ephemeralMessages();
	if (album && !ephemeral.isEphemeralBotReply(action.replyTo.messageId)) {
		const auto peer = action.history->peer;
		for (const auto &file : list.files) {
			if (ephemeral.hasEphemeralCommand(peer, file.caption.text)) {
				LOG(("API Error: "
					"Dropped album send with ephemeral command caption."));
				return;
			}
		}
	}
	if (album
		&& (ranges::any_of(list.files, &Ui::PreparedFile::ttlSeconds)
			|| ranges::any_of(
				list.files,
				&Ui::PreparedFile::sendAsVoice))) {
		album = nullptr;
	}
	const auto to = FileLoadTaskOptions(action);
	const auto animationAsGif = !Data::RestrictionError(
		action.history->peer,
		ChatRestriction::SendGifs);
	if (album) {
		album->options = to.options;
	}
	auto tasks = std::vector<std::unique_ptr<Task>>();
	tasks.reserve(list.files.size());
	for (auto &file : list.files) {
		const auto uploadWithType = !album
			? type
			: (file.type == Ui::PreparedFile::Type::Photo
				&& type != SendMediaType::File)
			? SendMediaType::Photo
			: SendMediaType::File;
		const auto forceFile = (type == SendMediaType::File)
			&& (file.type == Ui::PreparedFile::Type::Video);
		const auto uploadType = file.sendAsVoice
			? SendMediaType::Audio
			: uploadWithType;
		auto fileTo = to;
		if (file.ttlSeconds && !fileTo.options.scheduled) {
			fileTo.options.ttlSeconds = file.ttlSeconds;
		}
		tasks.push_back(std::make_unique<FileLoadTask>(FileLoadTask::Args{
			.session = &session(),
			.filepath = file.path,
			.content = file.content,
			.information = std::move(file.information),
			.videoCover = PrepareVideoCoverTask(&session(), file, to),
			.type = uploadType,
			.to = fileTo,
			.caption = std::move(file.caption),
			.spoiler = file.spoiler,
			.album = album,
			.forceFile = forceFile,
			.sendLargePhotos = file.sendLargePhotos,
			.animationJob = file.animationJob,
			.animationAsGif = animationAsGif,
			.archive = file.archive,
			.idOverride = 0,
			.displayName = file.displayName,
			.temporaryPath = std::move(file.temporaryPath),
		}));
	}
	if (album) {
		if (!action.history->peer->isSecretChat()) {
			_sendingAlbums.emplace(album->groupId, album);
		}
		album->items.reserve(tasks.size());
		for (const auto &task : tasks) {
			album->items.emplace_back(task->id());
		}
	}
	_fileLoader->addTasks(std::move(tasks));
}

void ApiWrap::sendFile(
		const QByteArray &fileContent,
		SendMediaType type,
		const SendAction &action) {
	const auto peerId = action.history->peer->id;
	if (const auto batch = _session->data().histories().collectingPaidSend(
			peerId)) {
		batch->postpone([=] { sendFile(fileContent, type, action); });
		return;
	}
	const auto to = FileLoadTaskOptions(action);
	auto caption = TextWithTags();
	const auto spoiler = false;
	_fileLoader->addTask(std::make_unique<FileLoadTask>(FileLoadTask::Args{
		.session = &session(),
		.filepath = QString(),
		.content = fileContent,
		.information = nullptr,
		.videoCover = nullptr,
		.type = type,
		.to = to,
		.caption = caption,
		.spoiler = spoiler,
		.album = nullptr,
		.forceFile = false,
		.idOverride = 0
	}));
}

void ApiWrap::sendUploadedPhoto(
		FullMsgId localId,
		Api::RemoteFileInfo info,
		Api::SendOptions options) {
	if (peerIsSecretChat(localId.peer)) {
		_session->secretChats().uploadFinished(localId, &info);
		return;
	}
	if (const auto item = _session->data().message(localId)) {
		const auto media = Api::PrepareUploadedPhoto(item, std::move(info));
		if (const auto groupId = item->groupId()) {
			uploadAlbumMedia(item, groupId, media);
		} else {
			sendMedia(item, media, options);
		}
	}
}

void ApiWrap::sendUploadedDocument(
		FullMsgId localId,
		Api::RemoteFileInfo info,
		Api::SendOptions options) {
	if (peerIsSecretChat(localId.peer)) {
		_session->secretChats().uploadFinished(localId, &info);
		return;
	}
	if (const auto item = _session->data().message(localId)) {
		if (!item->media() || !item->media()->document()) {
			return;
		}
		const auto media = Api::PrepareUploadedDocument(
			item,
			std::move(info));
		const auto groupId = item->groupId();
		if (groupId) {
			uploadAlbumMedia(item, groupId, media);
		} else {
			sendMedia(item, media, options);
		}
	}
}

void ApiWrap::sendUploadedFail(FullMsgId localId, const QString &error) {
	const auto item = _session->data().message(localId);
	if (!item || !item->isSending()) {
		return;
	}
	if (const auto groupId = item->groupId()) {
		if (const auto album = _sendingAlbums.take(groupId.raw())) {
			Api::FailAlbumUpload(_session, album->get(), error);
		}
	} else {
		sendMessageFail(
			error,
			item->history()->peer,
			base::RandomValue<uint64>(),
			localId);
	}
}

void ApiWrap::cancelLocalItem(not_null<HistoryItem*> item) {
	Expects(item->isSending());

	if (const auto groupId = item->groupId()) {
		sendAlbumWithCancelled(item, groupId);
	}
}

void ApiWrap::sendShortcutMessages(
		not_null<PeerData*> peer,
		BusinessShortcutId id) {
	auto ids = QVector<MTPint>();
	auto randomIds = QVector<MTPlong>();
	request(MTPmessages_SendQuickReplyMessages(
		peer->input(),
		MTP_int(id),
		MTP_vector<MTPint>(ids),
		MTP_vector<MTPlong>(randomIds)
	)).done([=](const MTPUpdates &result) {
		applyUpdates(result);
	}).fail([=](const MTP::Error &error) {
	}).send();
}

void ApiWrap::sendRichMessage(
		std::shared_ptr<const Iv::RichPage> page,
		const TextWithEntities &summary,
		const MTPInputRichMessage &richMessage,
		SendAction action) {
	Expects(page != nullptr);

	const auto history = action.history;
	const auto peer = history->peer;
	const auto ephemeral = !action.options.scheduled
		&& !action.options.shortcutId
		&& _session->ephemeralMessages().wouldSendMedia(
			peer,
			action.replyTo,
			summary.text);
	if (!ephemeral) {
		StripEphemeralReply(action);
	}
	const auto newId = FullMsgId(
		peer->id,
		_session->data().nextLocalMessageId());
	auto flags = NewMessageFlags(peer);
	if (ephemeral) {
		flags |= MessageFlag::Ephemeral;
	}
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
	}
	FillMessagePostFlags(action, peer, flags);
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
	}
	const auto item = history->addNewLocalMessage({
		.id = newId.msg,
		.flags = flags,
		.from = NewMessageFromId(action),
		.replyTo = action.replyTo,
		.date = NewMessageDate(action.options),
		.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
		.shortcutId = action.options.shortcutId,
		.starsPaid = std::min(
			peer->starsPerMessageChecked(),
			action.options.starsApproved),
		.postAuthor = NewMessagePostAuthor(action),
		.effectId = action.options.effectId,
		.suggest = HistoryMessageSuggestInfo(action.options),
	}, TextWithEntities(), MTP_messageMediaEmpty());
	item->applyLocalRichPage(std::move(page), summary);

	sendRichMessage(item, richMessage, action);

	_session->data().sendHistoryChangeNotifications();
	_session->changes().historyUpdated(
		history,
		(action.options.scheduled
			? Data::HistoryUpdate::Flag::ScheduledSent
			: Data::HistoryUpdate::Flag::MessageSent));
}

void ApiWrap::sendRichMessage(
		not_null<HistoryItem*> item,
		const MTPInputRichMessage &richMessage,
		SendAction action,
		ReopenRefused reopenRefused) {
	Expects(item->history() == action.history);

	action.generateLocal = true;
	sendAction(action);

	const auto fullPage = item->fullRichPage();
	const auto submittedPage = fullPage ? fullPage : item->richPage();
	const auto submittedSummary = item->originalText();
	const auto history = item->history();
	const auto peer = history->peer;
	const auto itemId = item->fullId();
	const auto clearCloudDraft = action.clearDraft;
	const auto draftTopicRootId = action.replyTo.topicRootId;
	const auto draftMonoforumPeerId = action.replyTo.monoforumPeerId;
	const auto randomId = base::RandomValue<uint64>();
	const auto botReply = _session->ephemeralMessages().isEphemeralBotReply(
		item->replyTo().messageId);
	const auto recoverRichFailure = [=](const QString &type, bool toBot) {
		const auto canReturn = clearCloudDraft
			? (Data::DraftKey::Cloud(draftTopicRootId, draftMonoforumPeerId)
				&& Data::DraftIsNull(history->cloudDraft(
					draftTopicRootId,
					draftMonoforumPeerId))
				&& !Iv::Editor::IsComposeBoxOpen(
					_session,
					peer->id,
					draftTopicRootId,
					draftMonoforumPeerId))
			: (reopenRefused != nullptr);
		const auto giveBack = !toBot
			|| (!botReply
				&& _session->ephemeralMessages().hasEphemeralCommand(
					peer,
					submittedSummary.text));
		const auto failed = _session->data().message(itemId);
		if (failed && canReturn && giveBack) {
			if (clearCloudDraft && submittedPage) {
				auto draft = Data::Draft();
				draft.reply.topicRootId = draftTopicRootId;
				draft.reply.monoforumPeerId = draftMonoforumPeerId;
				draft.richMessage = submittedPage;
				draft.richMessageSummary = submittedSummary;
				history->createCloudDraft(
					draftTopicRootId,
					draftMonoforumPeerId,
					&draft);
				history->applyCloudDraft(
					draftTopicRootId,
					draftMonoforumPeerId);
			}
			_session->data().unregisterMessageRandomId(randomId);
			failed->destroy();
			if (reopenRefused) {
				Core::App().passcodeLockValue(
				) | rpl::filter([](bool locked) {
					return !locked;
				}) | rpl::take(1) | rpl::after_next([=] {
					const auto show = reopenRefused(submittedPage);
					sendMessageFail(type, peer, randomId, itemId, show);
				}) | rpl::start(_session->lifetime());
				return;
			}
		}
		if (type.isEmpty()) {
			if (const auto show = ShowForPeer(peer)) {
				show->showToast(tr::lng_edit_error(tr::now));
			}
		} else {
			sendMessageFail(type, peer, randomId, itemId, nullptr, true);
		}
	};
	if (_session->ephemeralMessages().sendRich(item, richMessage, action, [=](
			const QString &type) {
		recoverRichFailure(type, true);
	})) {
		if (clearCloudDraft) {
			history->clearCloudDraft(draftTopicRootId, draftMonoforumPeerId);
		}
		return;
	}

	StripEphemeralReply(action);

	auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		action.options.starsApproved);
	if (starsPaid) {
		action.options.starsApproved -= starsPaid;
	}
	_session->data().registerMessageRandomId(randomId, item->fullId());
	_session->data().registerMessageSentData(
		randomId,
		peer->id,
		item->originalText().text);

	using Flag = MTPmessages_SendMessage::Flag;
	auto sendFlags = MTPmessages_SendMessage::Flags(0)
		| Flag::f_rich_message;
	if (action.replyTo) {
		sendFlags |= Flag::f_reply_to;
	}
	if (ShouldSendSilent(peer, action.options)) {
		sendFlags |= Flag::f_silent;
	}
	if (clearCloudDraft) {
		sendFlags |= Flag::f_clear_draft;
		history->clearCloudDraft(draftTopicRootId, draftMonoforumPeerId);
		history->startSavingCloudDraft(
			draftTopicRootId,
			draftMonoforumPeerId);
	}
	if (action.options.sendAs) {
		sendFlags |= Flag::f_send_as;
	}
	if (action.options.scheduled) {
		sendFlags |= Flag::f_schedule_date;
		if (action.options.scheduleRepeatPeriod) {
			sendFlags |= Flag::f_schedule_repeat_period;
		}
	}
	if (action.options.shortcutId) {
		sendFlags |= Flag::f_quick_reply_shortcut;
	}
	if (action.options.effectId) {
		sendFlags |= Flag::f_effect;
	}
	if (action.options.suggest) {
		sendFlags |= Flag::f_suggested_post;
	}
	if (starsPaid) {
		sendFlags |= Flag::f_allow_paid_stars;
	}
	const auto mtpShortcut = Data::ShortcutIdToMTP(
		_session,
		action.options.shortcutId);
	const auto finishCloudDraft = [=](const MTP::Response &response) {
		if (clearCloudDraft) {
			history->finishSavingCloudDraft(
				draftTopicRootId,
				draftMonoforumPeerId,
				Api::UnixtimeFromMsgId(response.outerMsgId));
		}
	};
	const auto richDraftOrigin = clearCloudDraft
		? Data::FileOrigin(Data::FileOriginCloudDraft{
			.peerId = peer->id,
			.topicRootId = draftTopicRootId,
			.monoforumPeerId = draftMonoforumPeerId,
		})
		: Data::FileOrigin();
	const auto serializeCurrent = [=]() -> std::optional<MTPInputRichMessage> {
		if (!submittedPage) {
			return std::nullopt;
		}
		const auto serialized = Iv::SerializeInputRichMessage(
			_session,
			*submittedPage,
			Iv::SerializeInputRichMessageMode::FinalSubmit);
		return (serialized.status == Iv::SerializeInputRichMessageStatus::Success)
			&& serialized.value
			? std::make_optional(std::move(*serialized.value))
			: std::nullopt;
	};
	const auto performRequest = [=](
			const auto &repeatRequest,
			MTPInputRichMessage currentRichMessage,
			bool refreshed) -> void {
		history->owner().histories().sendPreparedMessage(
			history,
			action.replyTo,
			randomId,
			Data::Histories::PrepareMessage<MTPmessages_SendMessage>(
				MTP_flags(sendFlags),
				peer->input(),
				Data::Histories::ReplyToPlaceholder(),
				MTP_string(QString()),
				MTP_long(randomId),
				MTPReplyMarkup(),
				MTPVector<MTPMessageEntity>(),
				MTP_int(action.options.scheduled),
				MTP_int(action.options.scheduleRepeatPeriod),
				(action.options.sendAs
					? action.options.sendAs->input()
					: MTP_inputPeerEmpty()),
				mtpShortcut,
				MTP_long(action.options.effectId),
				MTP_long(starsPaid),
				Api::SuggestToMTP(action.options.suggest),
				std::move(currentRichMessage)),
			[=](const MTPUpdates &result, const MTP::Response &response) {
				finishCloudDraft(response);
			},
			[=](const MTP::Error &error, const MTP::Response &response) {
				if (!refreshed
					&& (error.code() == 400)
					&& error.type().startsWith(u"FILE_REFERENCE_"_q)) {
					refreshFileReference(richDraftOrigin, [=](const auto &) {
						if (const auto refreshedRichMessage = serializeCurrent()) {
							repeatRequest(
								repeatRequest,
								*refreshedRichMessage,
								true);
						} else {
							recoverRichFailure(error.type(), false);
							finishCloudDraft(response);
						}
					});
					return;
				}
				recoverRichFailure(error.type(), false);
				finishCloudDraft(response);
			});
	};
	performRequest(performRequest, richMessage, false);
	finishForwarding(action);
}

void ApiWrap::sendMessage(
		MessageToSend &&message,
		std::optional<MsgId> localMessageId,
		Fn<void(bool)> finished,
		bool commandOnly) {
	const auto history = message.action.history;
	const auto peer = history->peer;
	if (peer->isSecretChat()) {
		Api::SendSecretText(message, std::move(finished));
		return;
	}
	const auto &textWithTags = message.textWithTags;
	const auto finish = std::make_shared<Fn<void(bool)>>(std::move(finished));
	const auto report = [=](bool sent) {
		if (const auto callback = base::take(*finish)) {
			callback(sent);
		}
	};

	if (const auto batch = history->owner().histories().collectingPaidSend(
			peer->id)) {
		batch->onCancel([=] { report(false); });
	}

	auto action = message.action;
	action.generateLocal = true;
	if (!commandOnly) {
		sendAction(action);
	}
	const auto clearCloudDraft = action.clearDraft && !commandOnly;
	const auto draftTopicRootId = action.replyTo.topicRootId;
	const auto draftMonoforumPeerId = action.replyTo.monoforumPeerId;
	const auto replyTo = action.replyTo.messageId
		? peer->owner().message(action.replyTo.messageId)
		: nullptr;
	const auto topicRootId = draftTopicRootId
		? draftTopicRootId
		: replyTo
		? replyTo->topicRootId()
		: Data::ForumTopic::kGeneralId;
	const auto topic = peer->forumTopicFor(topicRootId);
	const auto ephemeral = _session->ephemeralMessages().wouldSend(message);
	if (!ephemeral
		&& !(topic ? Data::CanSendTexts(topic) : Data::CanSendTexts(peer))) {
		report(false);
		return;
	} else if (_session->ephemeralMessages().trySend(message, report)) {
		if (clearCloudDraft) {
			history->clearCloudDraft(draftTopicRootId, draftMonoforumPeerId);
		}
		return;
	}
	StripEphemeralReply(message.action);
	action.replyTo = message.action.replyTo;
	if (Api::SendDice(message)) {
		report(true);
		return;
	}
	local().saveRecentSentHashtags(textWithTags.text);

	auto sending = TextWithEntities();
	auto left = TextWithEntities {
		textWithTags.text,
		TextUtilities::ConvertTextTagsToEntities(textWithTags.tags)
	};
	auto prepareFlags = (action.fromOutsideChat
		&& action.options.starsApproved > 0)
		? Ui::ItemTextBotDefaultOptions().flags
		: Ui::ItemTextOptions(history, _session->user()).flags;
	TextUtilities::PrepareForSending(left, prepareFlags);

	auto &histories = history->owner().histories();
	const auto messageLengthLimit = Data::PremiumLimits(
		&history->session()
	).messageLengthCurrent();
	const auto original = (left.text.size() > messageLengthLimit
		&& !left.entities.empty())
		? left
		: tr::marked();
	auto position = 0;

	using CloudLink = Data::WebPageDraft::CloudLink;
	const auto exactWebPage = !message.webPage.url.isEmpty()
		&& (message.webPage.cloudLink != CloudLink::Pending);
	const auto webPageDraft = message.webPage;
	auto isFirst = true;
	while (TextUtilities::CutPart(sending, left, messageLengthLimit)
		|| (isFirst && exactWebPage)) {
		TextUtilities::Trim(left);
		const auto isLast = left.empty();

		auto newId = FullMsgId(
			peer->id,
			localMessageId
				? std::exchange(localMessageId, std::nullopt).value()
				: _session->data().nextLocalMessageId());
		auto randomId = base::RandomValue<uint64>();

		TextUtilities::Trim(sending);

		const auto length = int(sending.text.size());
		if (length > 0 && length < original.text.size()) {
			// Only characters dropped by Trim() lie before this part.
			const auto start = int(original.text.indexOf(
				sending.text,
				position));
			sending.entities = PartEntities(original, start, length);
			position = start + length;
		}

		_session->data().registerMessageRandomId(randomId, newId);
		_session->data().registerMessageSentData(
			randomId,
			peer->id,
			sending.text);

		MTPstring msgText(MTP_string(sending.text));
		auto flags = NewMessageFlags(peer);
		auto sendFlags = MTPmessages_SendMessage::Flags(0);
		auto mediaFlags = MTPmessages_SendMedia::Flags(0);
		if (action.replyTo) {
			flags |= MessageFlag::HasReplyInfo;
			sendFlags |= MTPmessages_SendMessage::Flag::f_reply_to;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_reply_to;
		}
		const auto ignoreWebPage = message.webPage.removed
			|| (exactWebPage && !isLast);
		const auto manualWebPage = exactWebPage
			&& !ignoreWebPage
			&& (message.webPage.manual
				|| (message.webPage.cloudLink == CloudLink::Selected)
				|| (isLast && !isFirst));
		MTPMessageMedia media = MTP_messageMediaEmpty();
		if (ignoreWebPage) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_no_webpage;
		} else if (exactWebPage) {
			using PageFlag = MTPDmessageMediaWebPage::Flag;
			using PendingFlag = MTPDwebPagePending::Flag;
			const auto &fields = message.webPage;
			const auto page = _session->data().webpage(fields.id);
			media = MTP_messageMediaWebPage(
				MTP_flags(PageFlag()
					| (manualWebPage ? PageFlag::f_manual : PageFlag())
					| (fields.forceLargeMedia
						? PageFlag::f_force_large_media
						: PageFlag())
					| (fields.forceSmallMedia
						? PageFlag::f_force_small_media
						: PageFlag())),
				MTP_webPagePending(
					MTP_flags(PendingFlag::f_url),
					MTP_long(fields.id),
					MTP_string(fields.url),
					MTP_int(page->pendingTill)));
		}
		const auto silentPost = ShouldSendSilent(peer, action.options);
		FillMessagePostFlags(action, peer, flags);
		if ((exactWebPage && !ignoreWebPage && message.webPage.invert)
			|| action.options.invertCaption) {
			flags |= MessageFlag::InvertMedia;
			sendFlags |= MTPmessages_SendMessage::Flag::f_invert_media;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_invert_media;
		}
		if (silentPost) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_silent;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_silent;
		}
		const auto sentEntities = Api::EntitiesToMTP(
			_session,
			sending.entities,
			Api::ConvertOption::SkipLocal);
		if (action.options.fromStickerSet && Data::DynamicPackOrder()) {
			sendFlags
				|= MTPmessages_SendMessage::Flag::f_update_stickersets_order;
			mediaFlags
				|= MTPmessages_SendMedia::Flag::f_update_stickersets_order;
		}
		if (!sentEntities.v.isEmpty()) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_entities;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_entities;
		}
		if (clearCloudDraft) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_clear_draft;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_clear_draft;
			history->clearCloudDraft(draftTopicRootId, draftMonoforumPeerId);
			history->startSavingCloudDraft(
				draftTopicRootId,
				draftMonoforumPeerId);
		}
		const auto sendAs = action.options.sendAs;
		if (sendAs) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_send_as;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_send_as;
		}
		if (action.options.scheduled) {
			flags |= MessageFlag::IsOrWasScheduled;
			sendFlags |= MTPmessages_SendMessage::Flag::f_schedule_date;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_schedule_date;
			if (action.options.scheduleRepeatPeriod) {
				sendFlags |= MTPmessages_SendMessage::Flag::f_schedule_repeat_period;
				mediaFlags |= MTPmessages_SendMedia::Flag::f_schedule_repeat_period;
			}
		}
		if (action.options.shortcutId) {
			flags |= MessageFlag::ShortcutMessage;
			sendFlags |= MTPmessages_SendMessage::Flag::f_quick_reply_shortcut;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_quick_reply_shortcut;
		}
		if (action.options.effectId) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_effect;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_effect;
		}
		if (action.options.suggest) {
			sendFlags |= MTPmessages_SendMessage::Flag::f_suggested_post;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_suggested_post;
		}
		const auto starsPaid = std::min(
			peer->starsPerMessageChecked(),
			action.options.starsApproved);
		if (starsPaid) {
			action.options.starsApproved -= starsPaid;
			sendFlags |= MTPmessages_SendMessage::Flag::f_allow_paid_stars;
			mediaFlags |= MTPmessages_SendMedia::Flag::f_allow_paid_stars;
		}
		auto fields = HistoryItemCommonFields{
			.id = newId.msg,
			.flags = flags,
			.from = NewMessageFromId(action),
			.replyTo = action.replyTo,
			.date = NewMessageDate(action.options),
			.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
			.shortcutId = action.options.shortcutId,
			.starsPaid = starsPaid,
			.postAuthor = NewMessagePostAuthor(action),
			.effectId = action.options.effectId,
			.suggest = HistoryMessageSuggestInfo(action.options),
		};
		history->addNewLocalMessage(std::move(fields), sending, media);
		const auto done = [=](
				const MTPUpdates &result,
				const MTP::Response &response) {
			if (clearCloudDraft) {
				history->finishSavingCloudDraft(
					draftTopicRootId,
					draftMonoforumPeerId,
					Api::UnixtimeFromMsgId(response.outerMsgId));
			}
			if (isLast) {
				report(true);
			}
		};
		const auto fail = [=](
				const MTP::Error &error,
				const MTP::Response &response) {
			if (error.type() == u"MESSAGE_EMPTY"_q) {
				if (const auto item = _session->data().message(newId)) {
					item->destroy();
				}
			} else {
				sendMessageFail(error, peer, randomId, newId);
				if (!commandOnly && !action.options.scheduled
					&& !action.options.shortcutId
					&& !action.replyTo.storyId) {
					Core::App().materializeLocalDrafts();
					const auto failed = _session->data().message(newId);
					const auto key = Data::DraftKey::Local(
						draftTopicRootId,
						draftMonoforumPeerId);
					const auto cloud = history->cloudDraft(
						draftTopicRootId,
						draftMonoforumPeerId);
					if (failed
						&& key
						&& (!draftTopicRootId || history->isForum())
						&& Data::DraftIsNull(history->draft(key))
						&& Data::DraftIsNull(cloud)) {
						const auto text = PreventInlineBotQuery(
							failed->originalText());
						auto draft = Data::Draft();
						draft.textWithTags = {
							text.text,
							TextUtilities::ConvertEntitiesToTextTags(
								text.entities),
						};
						draft.reply = action.replyTo;
						const auto root = FullMsgId(peer->id, draftTopicRootId);
						if (root
							&& draft.reply.messageId == root
							&& draft.reply.highlight().empty()) {
							draft.reply.messageId = FullMsgId();
						}
						if (history->suggestDraftAllowed()) {
							draft.suggest = action.options.suggest;
						}
						draft.cursor = MessageCursor(
							int(text.text.size()),
							int(text.text.size()),
							Ui::kQFixedMax);
						draft.webpage = webPageDraft;
						if (!Data::DraftIsNull(&draft)) {
							const auto recover = [=] {
								history->setDraft(
									key,
									std::make_unique<Data::Draft>(draft));
							};
							recover();
							const auto thread = history->threadFor(
								draftTopicRootId,
								draftMonoforumPeerId);
							if (thread) {
								_session->changes().localDraftAdded(
									thread,
									recover);
							}
							failed->destroy();
						}
					}
				}
			}
			if (clearCloudDraft) {
				history->finishSavingCloudDraft(
					draftTopicRootId,
					draftMonoforumPeerId,
					Api::UnixtimeFromMsgId(response.outerMsgId));
			}
			report(false);
		};
		const auto mtpShortcut = Data::ShortcutIdToMTP(
			_session,
			action.options.shortcutId);
		if (exactWebPage
			&& !ignoreWebPage
			&& (manualWebPage || sending.empty())) {
			histories.sendPreparedMessage(
				history,
				action.replyTo,
				randomId,
				Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
					MTP_flags(mediaFlags),
					peer->input(),
					Data::Histories::ReplyToPlaceholder(),
					Data::WebPageForMTP(message.webPage, true),
					msgText,
					MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
					MTP_long(randomId),
					MTPReplyMarkup(),
					sentEntities,
					MTP_int(action.options.scheduled),
					MTP_int(action.options.scheduleRepeatPeriod),
					(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
					mtpShortcut,
					MTP_long(action.options.effectId),
					MTP_long(starsPaid),
					Api::SuggestToMTP(action.options.suggest)
				), done, fail);
		} else {
			histories.sendPreparedMessage(
				history,
				action.replyTo,
				randomId,
				Data::Histories::PrepareMessage<MTPmessages_SendMessage>(
					MTP_flags(sendFlags),
					peer->input(),
					Data::Histories::ReplyToPlaceholder(),
					msgText,
					MTP_long(randomId),
					MTPReplyMarkup(),
					sentEntities,
					MTP_int(action.options.scheduled),
					MTP_int(action.options.scheduleRepeatPeriod),
					(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
					mtpShortcut,
					MTP_long(action.options.effectId),
					MTP_long(starsPaid),
					Api::SuggestToMTP(action.options.suggest),
					MTPInputRichMessage()
				), done, fail);
		}
		isFirst = false;
	}

	finishForwarding(action, !commandOnly);
}

void ApiWrap::sendBotStart(
		std::shared_ptr<Ui::Show> show,
		not_null<UserData*> bot,
		PeerData *chat,
		const QString &startTokenForChat,
		Fn<void(bool)> finished,
		bool commandOnly) {
	Expects(bot->isBot());

	const auto report = finished ? finished : Fn<void(bool)>([](bool) {});
	if (chat && chat->isChannel() && !chat->isMegagroup()) {
		ShowAddParticipantsError(show, "USER_BOT", chat, bot);
		report(false);
		return;
	}

	const auto &info = bot->botInfo;
	const auto token = chat ? startTokenForChat : info->startToken;
	if (token.isEmpty()) {
		auto message = MessageToSend(
			Api::SendAction(_session->data().history(chat
				? chat
				: bot.get())));
		message.textWithTags = { u"/start"_q, TextWithTags::Tags() };
		if (chat) {
			message.textWithTags.text += '@' + bot->username();
		}
		sendMessage(std::move(message), std::nullopt, report, commandOnly);
		return;
	}
	const auto randomId = base::RandomValue<uint64>();
	if (!chat) {
		info->startToken = QString();
	}
	request(MTPmessages_StartBot(
		bot->inputUser(),
		chat ? chat->input() : MTP_inputPeerEmpty(),
		MTP_long(randomId),
		MTP_string(token)
	)).done([=](const MTPUpdates &result) {
		applyUpdates(result);
		report(true);
	}).fail([=](const MTP::Error &error) {
		if (chat) {
			const auto type = error.type();
			ShowAddParticipantsError(show, type, chat, bot);
		}
		report(false);
	}).send();
}

void ApiWrap::sendInlineResult(
		not_null<UserData*> bot,
		not_null<InlineBots::Result*> data,
		SendAction action,
		std::optional<MsgId> localMessageId,
		Fn<void(bool)> done) {
	StripEphemeralReply(action);
	sendAction(action);

	const auto history = action.history;
	const auto peer = history->peer;
	const auto newId = FullMsgId(
		peer->id,
		localMessageId
			? (*localMessageId)
			: _session->data().nextLocalMessageId());
	const auto randomId = base::RandomValue<uint64>();
	const auto topicRootId = action.replyTo.messageId
		? action.replyTo.topicRootId
		: 0;
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	const auto clearCloudDraft = !action.fromOutsideChat
		&& !action.replyTo.storyId;

	using SendFlag = MTPmessages_SendInlineBotResult::Flag;
	auto flags = NewMessageFlags(peer);
	auto sendFlags = MTPmessages_SendInlineBotResult::Flags(0);
	if (clearCloudDraft) {
		sendFlags |= SendFlag::f_clear_draft;
	}
	if (action.replyTo) {
		flags |= MessageFlag::HasReplyInfo;
		sendFlags |= SendFlag::f_reply_to;
	}
	const auto silentPost = ShouldSendSilent(peer, action.options);
	FillMessagePostFlags(action, peer, flags);
	if (silentPost) {
		sendFlags |= SendFlag::f_silent;
	}
	if (action.options.scheduled) {
		flags |= MessageFlag::IsOrWasScheduled;
		sendFlags |= SendFlag::f_schedule_date;
	}
	if (action.options.shortcutId) {
		flags |= MessageFlag::ShortcutMessage;
		sendFlags |= SendFlag::f_quick_reply_shortcut;
	}
	if (action.options.hideViaBot) {
		sendFlags |= SendFlag::f_hide_via;
	}
	const auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		action.options.starsApproved);
	if (starsPaid) {
		action.options.starsApproved -= starsPaid;
		sendFlags |= SendFlag::f_allow_paid_stars;
	}

	const auto sendAs = action.options.sendAs;
	if (sendAs) {
		sendFlags |= MTPmessages_SendInlineBotResult::Flag::f_send_as;
	}
	_session->data().registerMessageRandomId(randomId, newId);

	data->addToHistory(history, {
		.id = newId.msg,
		.flags = flags,
		.from = NewMessageFromId(action),
		.replyTo = action.replyTo,
		.date = NewMessageDate(action.options),
		.shortcutId = action.options.shortcutId,
		.starsPaid = starsPaid,
		.viaBotId = ((bot && !action.options.hideViaBot)
			? peerToUser(bot->id)
			: UserId()),
		.postAuthor = NewMessagePostAuthor(action),
	});

	if (clearCloudDraft) {
		history->clearCloudDraft(topicRootId, monoforumPeerId);
		history->startSavingCloudDraft(topicRootId, monoforumPeerId);
	}

	auto &histories = history->owner().histories();
	histories.sendPreparedMessage(
		history,
		action.replyTo,
		randomId,
		Data::Histories::PrepareMessage<MTPmessages_SendInlineBotResult>(
			MTP_flags(sendFlags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			MTP_long(randomId),
			MTP_long(data->getQueryId()),
			MTP_string(data->getId()),
			MTP_int(action.options.scheduled),
			(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(_session, action.options.shortcutId),
			MTP_long(starsPaid)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
		if (clearCloudDraft) {
			history->finishSavingCloudDraft(
				topicRootId,
				monoforumPeerId,
				Api::UnixtimeFromMsgId(response.outerMsgId));
		}
		if (done) {
			done(true);
		}
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		sendMessageFail(error, peer, randomId, newId);
		if (clearCloudDraft) {
			history->finishSavingCloudDraft(
				topicRootId,
				monoforumPeerId,
				Api::UnixtimeFromMsgId(response.outerMsgId));
		}
		if (done) {
			done(false);
		}
	});
	finishForwarding(action);
}

void ApiWrap::uploadAlbumMedia(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId,
		const MTPInputMedia &media) {
	if (!_sendingAlbums.contains(groupId.raw())) {
		return;
	}
	const auto localId = item->fullId();
	request(MTPmessages_UploadMedia(
		MTP_flags(0),
		MTPstring(), // business_connection_id
		item->history()->peer->input(),
		media
	)).done([=](const MTPMessageMedia &result) {
		const auto item = _session->data().message(localId);
		if (!item || !item->isSending()) {
			return;
		}
		auto spoiler = false;
		if (const auto media = item->media()) {
			spoiler = media->hasSpoiler();
			if (const auto photo = media->photo()) {
				photo->setWaitingForAlbum();
			} else if (const auto document = media->document()) {
				document->setWaitingForAlbum();
			}
		}

		switch (result.type()) {
		case mtpc_messageMediaPhoto: {
			const auto &data = result.c_messageMediaPhoto();
			const auto photo = data.vphoto();
			if (!photo || photo->type() != mtpc_photo) {
				sendUploadedFail(localId, u"MEDIA_EMPTY"_q);
				return;
			}
			const auto &fields = photo->c_photo();
			using Flag = MTPDinputMediaPhoto::Flag;
			const auto flags = Flag()
				| (data.vttl_seconds() ? Flag::f_ttl_seconds : Flag())
				| (spoiler ? Flag::f_spoiler : Flag());
			const auto media = MTP_inputMediaPhoto(
				MTP_flags(flags),
				MTP_inputPhoto(
					fields.vid(),
					fields.vaccess_hash(),
					fields.vfile_reference()),
				MTP_int(data.vttl_seconds().value_or_empty()),
				MTPInputDocument()); // video
			sendAlbumWithUploaded(item, groupId, media);
		} break;

		case mtpc_messageMediaDocument: {
			const auto &data = result.c_messageMediaDocument();
			const auto document = data.vdocument();
			if (!document || document->type() != mtpc_document) {
				sendUploadedFail(localId, u"MEDIA_EMPTY"_q);
				return;
			}
			const auto &fields = document->c_document();
			const auto mtpCover = data.vvideo_cover();
			const auto cover = (mtpCover && mtpCover->type() == mtpc_photo)
				? &(mtpCover->c_photo())
				: (const MTPDphoto*)nullptr;
			using Flag = MTPDinputMediaDocument::Flag;
			const auto flags = Flag()
				| (data.vttl_seconds() ? Flag::f_ttl_seconds : Flag())
				| (spoiler ? Flag::f_spoiler : Flag())
				| (data.vvideo_timestamp() ? Flag::f_video_timestamp : Flag())
				| (cover ? Flag::f_video_cover : Flag());
			const auto media = MTP_inputMediaDocument(
				MTP_flags(flags),
				MTP_inputDocument(
					fields.vid(),
					fields.vaccess_hash(),
					fields.vfile_reference()),
				(cover
					? MTP_inputPhoto(
						cover->vid(),
						cover->vaccess_hash(),
						cover->vfile_reference())
					: MTPInputPhoto()),
				MTP_int(data.vvideo_timestamp().value_or_empty()),
				MTP_int(data.vttl_seconds().value_or_empty()),
				MTPstring()); // query
			sendAlbumWithUploaded(item, groupId, media);
		} break;
		}
	}).fail([=](const MTP::Error &error) {
		sendUploadedFail(localId, error.type());
	}).send();
}

void ApiWrap::sendMedia(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		Api::SendOptions options,
		Fn<void(bool)> done) {
	if (item->history()->peer->isSecretChat()) {
		if (done) {
			done(false);
		}
		return;
	}
	if (options.welcomeTemplate) {
		const auto owned = _session->welcomeMessages().owns(item);
		if (owned) {
			_session->welcomeMessages().sendMedia(item, media);
		}
		if (done) {
			done(owned);
		}
		return;
	}
	const auto &ephemeral = _session->ephemeralMessages();
	const auto dropped = options.groupEphemeralFileReply
		? !ephemeral.isEphemeralBotReply(item->replyTo().messageId)
		: (options.groupEphemeralFileCommand.has_value()
			&& !options.scheduled
			&& (options.groupEphemeralFileCommand.value_or(false)
				|| item->isEphemeral())
			&& !ephemeral.hasEphemeralCommand(
				item->history()->peer,
				item->originalText().text));
	if (dropped) {
		_session->data().destroyMessageWithCacheCleanup(item);
		if (done) {
			done(true);
		}
		return;
	}

	const auto randomId = base::RandomValue<uint64>();
	_session->data().registerMessageRandomId(randomId, item->fullId());

	sendMediaWithRandomId(item, media, options, randomId, std::move(done));
}

void ApiWrap::sendMediaWithRandomId(
		not_null<HistoryItem*> item,
		const MTPInputMedia &media,
		Api::SendOptions options,
		uint64 randomId,
		Fn<void(bool)> done) {
	if (item->history()->peer->isSecretChat()) {
		if (done) {
			done(false);
		}
		return;
	}
	if (options.welcomeTemplate) {
		const auto owned = _session->welcomeMessages().owns(item);
		if (owned) {
			_session->welcomeMessages().sendMedia(item, media);
		}
		if (done) {
			done(owned);
		}
		return;
	}

	const auto history = item->history();
	const auto replyTo = item->replyTo();
	const auto peer = history->peer;

	const auto scheduledCommand = options.scheduled
		&& options.groupEphemeralFileCommand.value_or(false)
		&& !options.groupEphemeralFileReply;
	if (!scheduledCommand
		&& _session->ephemeralMessages().sendMedia(item, media)) {
		if (done) {
			done(true);
		}
		return;
	}

	auto caption = item->originalText();
	TextUtilities::Trim(caption);
	auto sentEntities = Api::EntitiesToMTP(
		_session,
		caption.entities,
		Api::ConvertOption::SkipLocal);
	const auto saved = item->Get<HistoryMessageTranscription>();
	const auto transcribed = (saved != nullptr);
	if (saved) {
		caption = tr::marked(saved->text);
	}

	const auto updateRecentStickers = Api::HasAttachedStickers(media);
	const auto original = options;
	const auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		options.starsApproved);
	if (starsPaid) {
		options.starsApproved -= starsPaid;
	}

	using Flag = MTPmessages_SendMedia::Flag;
	const auto flags = Flag(0)
		| (replyTo ? Flag::f_reply_to : Flag(0))
		| (ShouldSendSilent(history->peer, options)
			? Flag::f_silent
			: Flag(0))
		| (!sentEntities.v.isEmpty() ? Flag::f_entities : Flag(0))
		| (transcribed
			? (Flag::f_transcribed | Flag::f_transcription_timestamps)
			: Flag(0))
		| ((options.fromStickerSet && Data::DynamicPackOrder())
			? Flag::f_update_stickersets_order
			: Flag(0))
		| (options.scheduled ? Flag::f_schedule_date : Flag(0))
		| ((options.scheduled && options.scheduleRepeatPeriod)
			? Flag::f_schedule_repeat_period
			: Flag(0))
		| (options.sendAs ? Flag::f_send_as : Flag(0))
		| (options.shortcutId ? Flag::f_quick_reply_shortcut : Flag(0))
		| (options.effectId ? Flag::f_effect : Flag(0))
		| (options.suggest ? Flag::f_suggested_post : Flag(0))
		| (options.invertCaption ? Flag::f_invert_media : Flag(0))
		| (starsPaid ? Flag::f_allow_paid_stars : Flag(0));

	auto &histories = history->owner().histories();
	const auto itemId = item->fullId();
	histories.sendPreparedMessage(
		history,
		replyTo,
		randomId,
		Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
			MTP_flags(flags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			(options.price
				? MTPInputMedia(MTP_inputMediaPaidMedia(
					MTP_flags(0),
					MTP_long(options.price),
					MTP_vector<MTPInputMedia>(1, media),
					MTPstring()))
				: media),
			MTP_string(caption.text),
			Api::TranscriptionTimestamps(saved),
			MTP_long(randomId),
			MTPReplyMarkup(),
			sentEntities,
			MTP_int(options.scheduled),
			MTP_int(options.scheduleRepeatPeriod),
			(options.sendAs ? options.sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(_session, options.shortcutId),
			MTP_long(options.effectId),
			MTP_long(starsPaid),
			Api::SuggestToMTP(options.suggest)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
		if (done) done(true);
		if (updateRecentStickers) {
			requestRecentStickers(std::nullopt, true);
		}
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		if (transcribed && Api::IsTranscriptionError(error.type())) {
			if (const auto local = _session->data().message(itemId)) {
				Api::ClearSentTranscription(local);
				sendMediaWithRandomId(local, media, original, randomId, done);
				return;
			}
		}
		if (done) done(false);
		sendMessageFail(error, peer, randomId, itemId);
	});
}

void ApiWrap::sendMultiPaidMedia(
		not_null<HistoryItem*> item,
		not_null<SendingAlbum*> album,
		Fn<void(bool)> done) {
	Expects(album->options.price > 0);

	const auto groupId = album->groupId;
	auto &options = album->options;
	const auto randomId = album->items.front().randomId;
	auto medias = album->items | ranges::views::transform([](
			const SendingAlbum::Item &part) {
		Assert(part.media.has_value());
		return MTPInputMedia(part.media->data().vmedia());
	}) | ranges::to<QVector<MTPInputMedia>>();

	const auto history = item->history();
	const auto replyTo = item->replyTo();
	const auto peer = history->peer;

	auto caption = item->originalText();
	TextUtilities::Trim(caption);
	auto sentEntities = Api::EntitiesToMTP(
		_session,
		caption.entities,
		Api::ConvertOption::SkipLocal);
	const auto starsPaid = std::min(
		peer->starsPerMessageChecked(),
		options.starsApproved);
	if (starsPaid) {
		options.starsApproved -= starsPaid;
	}

	using Flag = MTPmessages_SendMedia::Flag;
	const auto flags = Flag(0)
		| (replyTo ? Flag::f_reply_to : Flag(0))
		| (ShouldSendSilent(history->peer, options)
			? Flag::f_silent
			: Flag(0))
		| (!sentEntities.v.isEmpty() ? Flag::f_entities : Flag(0))
		| ((options.fromStickerSet && Data::DynamicPackOrder())
			? Flag::f_update_stickersets_order
			: Flag(0))
		| (options.scheduled ? Flag::f_schedule_date : Flag(0))
		| (options.scheduleRepeatPeriod
			? Flag::f_schedule_repeat_period
			: Flag(0))
		| (options.sendAs ? Flag::f_send_as : Flag(0))
		| (options.shortcutId ? Flag::f_quick_reply_shortcut : Flag(0))
		| (options.effectId ? Flag::f_effect : Flag(0))
		| (options.suggest ? Flag::f_suggested_post : Flag(0))
		| (options.invertCaption ? Flag::f_invert_media : Flag(0))
		| (starsPaid ? Flag::f_allow_paid_stars : Flag(0));

	auto &histories = history->owner().histories();
	album->sent = true;
	histories.sendPreparedMessage(
		history,
		replyTo,
		randomId,
		Data::Histories::PrepareMessage<MTPmessages_SendMedia>(
			MTP_flags(flags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			MTP_inputMediaPaidMedia(
				MTP_flags(0),
				MTP_long(options.price),
				MTP_vector<MTPInputMedia>(std::move(medias)),
				MTPstring()),
			MTP_string(caption.text),
			MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
			MTP_long(randomId),
			MTPReplyMarkup(),
			sentEntities,
			MTP_int(options.scheduled),
			MTP_int(options.scheduleRepeatPeriod),
			(options.sendAs ? options.sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(_session, options.shortcutId),
			MTP_long(options.effectId),
			MTP_long(starsPaid),
			Api::SuggestToMTP(options.suggest)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
		if (const auto album = _sendingAlbums.take(groupId)) {
			const auto copy = (*album)->items;
			auto items = std::vector<not_null<HistoryItem*>>();
			items.reserve(copy.size());
			for (const auto &part : copy) {
				if (const auto item = history->owner().message(part.msgId)) {
					items.push_back(item);
				}
			}
			history->owner().destroyMessagesWithCacheCleanup(items);
		}
		if (done) done(true);
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		const auto album = _sendingAlbums.take(groupId);
		if (done) done(false);
		if (album) {
			Api::FailAlbumUpload(_session, album->get(), error.type());
		}
	});
}

void ApiWrap::sendAlbumWithUploaded(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId,
		const MTPInputMedia &media) {
	const auto localId = item->fullId();
	const auto randomId = base::RandomValue<uint64>();
	_session->data().registerMessageRandomId(randomId, localId);

	const auto albumIt = _sendingAlbums.find(groupId.raw());
	Assert(albumIt != _sendingAlbums.end());
	const auto &album = albumIt->second;
	album->fillMedia(item, media, randomId);
	sendAlbumIfReady(album.get());
}

void ApiWrap::sendAlbumWithCancelled(
		not_null<HistoryItem*> item,
		const MessageGroupId &groupId) {
	const auto albumIt = _sendingAlbums.find(groupId.raw());
	if (albumIt == _sendingAlbums.end()) {
		// Sometimes we destroy item being sent already after the album
		// was sent successfully. For example the message could be loaded
		// from server (by messages.getHistory or updateNewMessage) and
		// added to history and after that updateMessageID was received with
		// the same message id, in this case we destroy a detached local
		// item and sendAlbumWithCancelled is called for already sent album.
		return;
	}
	const auto &album = albumIt->second;
	album->removeItem(item);
	sendAlbumIfReady(album.get());
}

void ApiWrap::sendAlbumIfReady(not_null<SendingAlbum*> album) {
	if (album->sent || _session->account().destroyingSession()) {
		return;
	}
	const auto groupId = album->groupId;
	if (album->items.empty()) {
		_sendingAlbums.remove(groupId);
		return;
	}
	auto sample = (HistoryItem*)nullptr;
	auto medias = QVector<MTPInputSingleMedia>();
	medias.reserve(album->items.size());
	for (const auto &item : album->items) {
		if (!item.media) {
			return;
		} else if (!sample) {
			sample = _session->data().message(item.msgId);
		}
		medias.push_back(*item.media);
	}
	if (!sample) {
		_sendingAlbums.remove(groupId);
		return;
	}
	const auto replyTo = sample->replyTo();
	if (const auto target = _session->data().message(replyTo.messageId)
		; target && target->isEphemeral()) {
		album->sent = true;
		auto parts = std::vector<
			std::pair<not_null<HistoryItem*>, MTPInputMedia>>();
		parts.reserve(album->items.size());
		for (const auto &part : album->items) {
			const auto partItem = part.media
				? _session->data().message(part.msgId)
				: nullptr;
			if (partItem) {
				parts.emplace_back(partItem, part.media->data().vmedia());
			}
		}
		_sendingAlbums.remove(groupId);
		for (const auto &[partItem, media] : parts) {
			_session->ephemeralMessages().sendMedia(partItem, media);
		}
		return;
	}
	if (album->options.price > 0) {
		sendMultiPaidMedia(sample, album);
		return;
	} else if (medias.size() < 2) {
		const auto &single = medias.front().data();
		album->sent = true;
		sendMediaWithRandomId(
			sample,
			single.vmedia(),
			album->options,
			single.vrandom_id().v);
		_sendingAlbums.remove(groupId);
		return;
	}
	const auto history = sample->history();
	const auto sendAs = album->options.sendAs;
	const auto starsPaid = std::min(
		history->peer->starsPerMessageChecked() * int(medias.size()),
		album->options.starsApproved);
	if (starsPaid) {
		album->options.starsApproved -= starsPaid;
	}
	using Flag = MTPmessages_SendMultiMedia::Flag;
	const auto flags = Flag(0)
		| ((album->options.fromStickerSet && Data::DynamicPackOrder())
			? Flag::f_update_stickersets_order
			: Flag(0))
		| (replyTo ? Flag::f_reply_to : Flag(0))
		| (ShouldSendSilent(history->peer, album->options)
			? Flag::f_silent
			: Flag(0))
		| (album->options.scheduled ? Flag::f_schedule_date : Flag(0))
		//| (album->options.scheduleRepeatPeriod
		//	? Flag::f_schedule_repeat_period
		//	: Flag(0))
		| (sendAs ? Flag::f_send_as : Flag(0))
		| (album->options.shortcutId
			? Flag::f_quick_reply_shortcut
			: Flag(0))
		| (album->options.effectId ? Flag::f_effect : Flag(0))
		| (album->options.invertCaption ? Flag::f_invert_media : Flag(0))
		| (starsPaid ? Flag::f_allow_paid_stars : Flag(0));
	auto &histories = history->owner().histories();
	const auto peer = history->peer;
	album->sent = true;
	histories.sendPreparedMessage(
		history,
		replyTo,
		uint64(0), // randomId
		Data::Histories::PrepareMessage<MTPmessages_SendMultiMedia>(
			MTP_flags(flags),
			peer->input(),
			Data::Histories::ReplyToPlaceholder(),
			MTP_vector<MTPInputSingleMedia>(medias),
			MTP_int(album->options.scheduled),
			//MTP_int(album->options.scheduleRepeatPeriod),
			(sendAs ? sendAs->input() : MTP_inputPeerEmpty()),
			Data::ShortcutIdToMTP(_session, album->options.shortcutId),
			MTP_long(album->options.effectId),
			MTP_long(starsPaid)
		), [=](const MTPUpdates &result, const MTP::Response &response) {
		_sendingAlbums.remove(groupId);
	}, [=](const MTP::Error &error, const MTP::Response &response) {
		if (const auto album = _sendingAlbums.take(groupId)) {
			for (const auto &item : (*album)->items) {
				sendMessageFail(error, peer, item.randomId, item.msgId);
			}
		} else {
			sendMessageFail(error, peer);
		}
	});
}

void ApiWrap::reloadContactSignupSilent() {
	if (_contactSignupSilentRequestId) {
		return;
	}
	const auto requestId = request(MTPaccount_GetContactSignUpNotification(
	)).done([=](const MTPBool &result) {
		_contactSignupSilentRequestId = 0;
		const auto silent = mtpIsTrue(result);
		_contactSignupSilent = silent;
		_contactSignupSilentChanges.fire_copy(silent);
	}).fail([=] {
		_contactSignupSilentRequestId = 0;
	}).send();
	_contactSignupSilentRequestId = requestId;
}

rpl::producer<bool> ApiWrap::contactSignupSilent() const {
	return _contactSignupSilent
		? _contactSignupSilentChanges.events_starting_with_copy(
			*_contactSignupSilent)
		: (_contactSignupSilentChanges.events() | rpl::type_erased);
}

std::optional<bool> ApiWrap::contactSignupSilentCurrent() const {
	return _contactSignupSilent;
}

void ApiWrap::saveContactSignupSilent(bool silent) {
	request(base::take(_contactSignupSilentRequestId)).cancel();

	const auto requestId = request(MTPaccount_SetContactSignUpNotification(
		MTP_bool(silent)
	)).done([=] {
		_contactSignupSilentRequestId = 0;
		_contactSignupSilent = silent;
		_contactSignupSilentChanges.fire_copy(silent);
	}).fail([=] {
		_contactSignupSilentRequestId = 0;
	}).send();
	_contactSignupSilentRequestId = requestId;
}

auto ApiWrap::botCommonGroups(not_null<UserData*> bot) const
-> std::optional<std::vector<not_null<PeerData*>>> {
	const auto i = _botCommonGroups.find(bot);
	return (i != end(_botCommonGroups))
		? i->second
		: std::optional<std::vector<not_null<PeerData*>>>();
}

void ApiWrap::requestBotCommonGroups(
		not_null<UserData*> bot,
		Fn<void()> done) {
	if (_botCommonGroupsRequests.contains(bot)) {
		return;
	}
	_botCommonGroupsRequests.emplace(bot, done);
	const auto finish = [=](std::vector<not_null<PeerData*>> list) {
		_botCommonGroups.emplace(bot, std::move(list));
		if (const auto callback = _botCommonGroupsRequests.take(bot)) {
			(*callback)();
		}
	};
	const auto limit = 100;
	request(MTPmessages_GetCommonChats(
		bot->inputUser(),
		MTP_long(0), // max_id
		MTP_int(limit)
	)).done([=](const MTPmessages_Chats &result) {
		const auto chats = result.match([](const auto &data) {
			return &data.vchats().v;
		});
		auto &owner = session().data();
		auto list = std::vector<not_null<PeerData*>>();
		list.reserve(chats->size());
		for (const auto &chat : *chats) {
			if (const auto peer = owner.processChat(chat)) {
				list.push_back(peer);
			}
		}
		finish(std::move(list));
	}).fail([=] {
		finish({});
	}).send();
}

void ApiWrap::saveSelfBio(const QString &text) {
	if (_bio.requestId) {
		if (text != _bio.requestedText) {
			request(_bio.requestId).cancel();
		} else {
			return;
		}
	}
	_bio.requestedText = text;
	_bio.requestId = request(MTPaccount_UpdateProfile(
		MTP_flags(MTPaccount_UpdateProfile::Flag::f_about),
		MTPstring(),
		MTPstring(),
		MTP_string(text)
	)).done([=](const MTPUser &result) {
		_bio.requestId = 0;

		_session->data().processUser(result);
		_session->user()->setAbout(_bio.requestedText);
	}).fail([=] {
		_bio.requestId = 0;
	}).send();
}

void ApiWrap::registerStatsRequest(MTP::DcId dcId, mtpRequestId id) {
	_statsRequests[dcId].emplace(id);
}

void ApiWrap::unregisterStatsRequest(MTP::DcId dcId, mtpRequestId id) {
	const auto i = _statsRequests.find(dcId);
	Assert(i != end(_statsRequests));
	const auto removed = i->second.remove(id);
	Assert(removed);
	if (i->second.empty()) {
		_statsSessionKillTimer.callOnce(kStatsSessionKillTimeout);
	}
}

void ApiWrap::checkStatsSessions() {
	for (auto i = begin(_statsRequests); i != end(_statsRequests);) {
		if (i->second.empty()) {
			instance().killSession(
				MTP::ShiftDcId(i->first, MTP::kStatsDcShift));
			i = _statsRequests.erase(i);
		} else {
			++i;
		}
	}
}

Api::Authorizations &ApiWrap::authorizations() {
	return *_authorizations;
}

Api::AttachedStickers &ApiWrap::attachedStickers() {
	return *_attachedStickers;
}

Api::BlockedPeers &ApiWrap::blockedPeers() {
	return *_blockedPeers;
}

Api::CloudPassword &ApiWrap::cloudPassword() {
	return *_cloudPassword;
}

Api::SelfDestruct &ApiWrap::selfDestruct() {
	return *_selfDestruct;
}

Api::SensitiveContent &ApiWrap::sensitiveContent() {
	return *_sensitiveContent;
}

Api::GlobalPrivacy &ApiWrap::globalPrivacy() {
	return *_globalPrivacy;
}

Api::ReactionsNotifySettings &ApiWrap::reactionsNotifySettings() {
	return *_reactionsNotifySettings;
}

Api::UserPrivacy &ApiWrap::userPrivacy() {
	return *_userPrivacy;
}

Api::InviteLinks &ApiWrap::inviteLinks() {
	return *_inviteLinks;
}

Api::ChatLinks &ApiWrap::chatLinks() {
	return *_chatLinks;
}

Api::ViewsManager &ApiWrap::views() {
	return *_views;
}

Api::ReadMetrics &ApiWrap::readMetrics() {
	return *_readMetrics;
}

Api::FeedEvents &ApiWrap::feedEvents() {
	return *_feedEvents;
}

Api::NewsReadMark &ApiWrap::newsReadMark() {
	return *_newsReadMark;
}

Api::NewsInterests &ApiWrap::newsInterests() {
	return *_newsInterests;
}

Api::NewsSettings &ApiWrap::newsSettings() {
	return *_newsSettings;
}

Api::NewsVisit &ApiWrap::newsVisit() {
	return *_newsVisit;
}

Api::ConfirmPhone &ApiWrap::confirmPhone() {
	return *_confirmPhone;
}

Api::PeerPhoto &ApiWrap::peerPhoto() {
	return *_peerPhoto;
}

Api::Stories &ApiWrap::stories() {
	return *_stories;
}

Api::Polls &ApiWrap::polls() {
	return *_polls;
}

Api::TodoLists &ApiWrap::todoLists() {
	return *_todoLists;
}

Api::RichTasks &ApiWrap::richTasks() {
	return *_richTasks;
}

Api::ChatParticipants &ApiWrap::chatParticipants() {
	return *_chatParticipants;
}

Api::Communities &ApiWrap::communities() {
	return *_communities;
}

Api::UnreadThings &ApiWrap::unreadThings() {
	return *_unreadThings;
}

Api::Ringtones &ApiWrap::ringtones() {
	return *_ringtones;
}

Api::ComposeWithAi &ApiWrap::composeWithAi() {
	return *_composeWithAi;
}

Api::AiComposeStyles &ApiWrap::aiComposeStyles() {
	return *_aiComposeStyles;
}

Api::Transcribes &ApiWrap::transcribes() {
	return *_transcribes;
}

Api::Premium &ApiWrap::premium() {
	return *_premium;
}

Api::Usernames &ApiWrap::usernames() {
	return *_usernames;
}

Api::Websites &ApiWrap::websites() {
	return *_websites;
}

Api::PeerColors &ApiWrap::peerColors() {
	return *_peerColors;
}

Api::ShareThemes &ApiWrap::shareThemes() {
	return *_shareThemes;
}

Api::BotInfoLocalizations &ApiWrap::botInfoLocalizations() {
	return *_botInfoLocalizations;
}

Api::AgentProviders &ApiWrap::agentProviders() {
	return *_agentProviders;
}
