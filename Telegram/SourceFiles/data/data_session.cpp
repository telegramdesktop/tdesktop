/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_session.h"

#include "api/api_bot.h"
#include "api/api_chat_participants.h"
#include "api/api_premium.h"
#include "api/api_text_entities.h"
#include "api/api_user_names.h"
#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/call_delayed.h"
#include "base/options.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "boxes/abstract_box.h"
#include "chat_helpers/stickers_lottie.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/mime_type.h" // Core::IsMimeSticker
#include "data/business/data_business_chatbots.h"
#include "data/business/data_business_info.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/scheduled_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/components/welcome_messages.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_stickers.h"
#include "data/data_ai_compose_tones.h"
#include "data/data_bot_app.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_cloud_themes.h"
#include "data/data_download_manager.h"
#include "data/data_emoji_statuses.h"
#include "data/data_file_origin.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_icons.h"
#include "data/data_forum_topic.h"
#include "data/data_game.h"
#include "data/data_group_call.h"
#include "data/data_histories.h"
#include "data/data_media_rotation.h"
#include "data/data_message_reactions.h"
#include "data/data_peer_values.h"
#include "data/data_poll.h"
#include "data/data_premium_limits.h"
#include "data/data_replies_list.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_music.h"
#include "data/data_saved_sublist.h"
#include "data/data_secret_chat.h"
#include "data/data_send_action.h"
#include "data/data_stories.h"
#include "data/data_streaming.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "dialogs/dialogs_entry.h"
#include "dialogs/dialogs_row.h"
#include "export/view/export_view_panel_controller.h"
#include "export/export_manager.h"
#include "history/view/media/history_view_media.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_streamed_drafts.h"
#include "inline_bots/inline_bot_layout_item.h"
#include "iv/iv_data.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h" // tr::lng_deleted(tr::now) in user name
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h" // instance()->play()
#include "mtproto/mtproto_config.h"
#include "passport/passport_form_controller.h"
#include "secret_chats/secret_chats_instance.h"
#include "spellcheck/spellcheck_highlight_syntax.h"
#include "storage/file_download.h"
#include "storage/storage_account.h"
#include "storage/storage_account_voice_drafts.h"
#include "storage/storage_encrypted_file.h"
#include "storage/storage_encryption.h"
#include "tgw/tgw_storage.h"
#include "ui/image/image_location_factory.h" // Images::FromPhotoSize
#include "ui/text/format_values.h" // Ui::FormatPhone
#include "ui/color_int_conversion.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_transfer_messages.h"
#include "window/notifications_manager.h"

#include <QtCore/QDir>
#include <QtCore/QMimeData>

namespace Test {

// Defined in test/test_premium_hold.cpp, so data includes no test/ header.
[[nodiscard]] bool IncomingUserPremium(not_null<UserData*> user, bool served);

} // namespace Test

namespace Data {
namespace {

[[nodiscard]] bool AllowsPhotoResize(const QByteArray &type) {
	static constexpr auto kExcluded = std::array<std::string_view, 10>{
		"telegram_background",
		"telegram_channel_boost",
		"telegram_chat",
		"telegram_group_boost",
		"telegram_livestream",
		"telegram_megagroup",
		"telegram_story",
		"telegram_user",
		"telegram_videochat",
		"telegram_voicechat",
	};
	static_assert(std::ranges::is_sorted(kExcluded));
	return !std::ranges::binary_search(kExcluded, std::string_view(type));
}


constexpr auto kNextForUpgradeGiftTimeout = 5 * crl::time(1000);
constexpr auto kMaxServiceNotificationMessageSize = 4096;
constexpr auto kUnloadHeavyPartsPages = 2;
constexpr auto kMaxSecretMediaCacheSize = int64(256) * 1024 * 1024;

using ViewElement = HistoryView::Element;

// s: box 100x100
// m: box 320x320
// x: box 800x800
// y: box 1280x1280
// w: box 2560x2560 // if loading this fix HistoryPhoto::updateFrom
// a: crop 160x160
// b: crop 320x320
// c: crop 640x640
// d: crop 1280x1280
const auto InlineLevels = "i"_q;
const auto SmallLevels = "sa"_q;
const auto ThumbnailLevels = "mbsa"_q;
const auto LargeLevels = "ydxcwmbsa"_q;

void CheckForSwitchInlineButton(not_null<HistoryItem*> item) {
	if (item->out() || !item->hasSwitchInlineButton()) {
		return;
	}
	if (const auto user = item->history()->peer->asUser()) {
		if (!user->isBot() || !user->botInfo->inlineReturnTo().key) {
			return;
		}
		if (const auto markup = item->Get<HistoryMessageReplyMarkup>()) {
			for (const auto &row : markup->data.rows) {
				for (const auto &button : row) {
					using ButtonType = HistoryMessageMarkupButton::Type;
					if (button.type == ButtonType::SwitchInline) {
						const auto session = &item->history()->session();
						const auto &windows = session->windows();
						if (!windows.empty()) {
							Api::SwitchInlineBotButtonReceived(
								windows.front(),
								button.data);
						}
						return;
					}
				}
			}
		}
	}
}

[[nodiscard]] InlineImageLocation FindInlineThumbnail(
		const QVector<MTPPhotoSize> &sizes) {
	const auto i = ranges::find(
		sizes,
		mtpc_photoStrippedSize,
		&MTPPhotoSize::type);
	const auto j = ranges::find(
		sizes,
		mtpc_photoPathSize,
		&MTPPhotoSize::type);
	return (i != sizes.end())
		? InlineImageLocation{ i->c_photoStrippedSize().vbytes().v, false }
		: (j != sizes.end())
		? InlineImageLocation{ j->c_photoPathSize().vbytes().v, true }
		: InlineImageLocation();
}

[[nodiscard]] InlineImageLocation FindDocumentInlineThumbnail(
		const MTPDdocument &data) {
	return FindInlineThumbnail(data.vthumbs().value_or_empty());
}

[[nodiscard]] MTPPhotoSize FindDocumentThumbnail(const MTPDdocument &data) {
	const auto area = [](const MTPPhotoSize &size) {
		static constexpr auto kInvalid = int64(0);
		return size.match([](const MTPDphotoSizeEmpty &) {
			return kInvalid;
		}, [](const MTPDphotoStrippedSize &) {
			return kInvalid;
		}, [](const MTPDphotoPathSize &) {
			return kInvalid;
		}, [](const auto &data) {
			return (int64(data.vw().v) * data.vh().v);
		});
	};
	const auto thumbs = data.vthumbs();
	if (!thumbs) {
		return MTP_photoSizeEmpty(MTP_string());
	}
	const auto &list = thumbs->v;
	const auto i = ranges::max_element(list, std::less<>(), area);
	return (i != list.end() && area(*i) > 0)
		? (*i)
		: MTPPhotoSize(MTP_photoSizeEmpty(MTP_string()));
}

[[nodiscard]] std::optional<MTPVideoSize> FindDocumentVideoThumbnail(
		const MTPDdocument &data) {
	const auto area = [](const MTPVideoSize &size) {
		return size.match([](const MTPDvideoSize &data) {
			return (int64(data.vw().v) * data.vh().v);
		}, [](const MTPDvideoSizeEmojiMarkup &) {
			return int64(0);
		}, [](const MTPDvideoSizeStickerMarkup &) { return int64(0); });
	};
	const auto thumbs = data.vvideo_thumbs();
	if (!thumbs) {
		return std::nullopt;
	}
	const auto &list = thumbs->v;
	const auto i = ranges::max_element(list, std::less<>(), area);
	return (i != list.end() && area(*i) > 0)
		? std::make_optional(*i)
		: std::nullopt;
}

[[nodiscard]] QByteArray FindPhotoInlineThumbnail(const MTPDphoto &data) {
	const auto thumbnail = FindInlineThumbnail(data.vsizes().v);
	return !thumbnail.isPath ? thumbnail.bytes : QByteArray();
}

[[nodiscard]] int VideoStartTime(const MTPDvideoSize &data) {
	return int(
		std::clamp(
			std::floor(data.vvideo_start_ts().value_or_empty() * 1000),
			0.,
			double(std::numeric_limits<int>::max())));
}

template <typename Callback>
void EnumerateWebPagePhotos(
		const WebPageData *page,
		const Callback &callback) {
	if (!page) {
		return;
	}
	if (page->photo) {
		callback(page->photo);
	}
	for (const auto &entry : page->collage.items) {
		if (const auto photo = std::get_if<PhotoData*>(&entry)) {
			if (*photo) {
				callback(*photo);
			}
		}
	}
}

[[nodiscard]] base::flat_set<PhotoData*> CollectWebPagePhotos(
		const WebPageData *page) {
	auto result = base::flat_set<PhotoData*>();
	EnumerateWebPagePhotos(page, [&](PhotoData *photo) {
		result.emplace(photo);
	});
	return result;
}

[[nodiscard]] bool WebPagePhotoBelongsToExternalOwner(
		const WebPageData *page) {
	switch (page->type) {
	case WebPageType::Group:
	case WebPageType::GroupWithRequest:
	case WebPageType::GroupBoost:
	case WebPageType::Channel:
	case WebPageType::ChannelWithRequest:
	case WebPageType::ChannelBoost:
	case WebPageType::User:
	case WebPageType::Bot:
	case WebPageType::Profile:
	case WebPageType::BotApp:
	case WebPageType::Story:
	case WebPageType::StoryAlbum:
	case WebPageType::NewBot:
	case WebPageType::BotInvite:
	case WebPageType::VoiceChat:
	case WebPageType::Livestream:
	case WebPageType::ConferenceCall: return true;
	default: return false;
	}
}

template <typename Callback>
void EnumerateStaticMediaPhotos(
		const Media *media,
		const Callback &callback) {
	if (!media) {
		return;
	}
	const auto page = media->webpage();
	if (page) {
		if (!WebPagePhotoBelongsToExternalOwner(page)) {
			EnumerateWebPagePhotos(page, [&](PhotoData *photo) {
				if (!photo->hasVideo()) {
					callback(photo);
				}
			});
		}
	} else {
		const auto photo = media->photo();
		if (photo && !photo->hasVideo()) {
			callback(photo);
		}
	}
	const auto invoice = media->invoice();
	if (invoice) {
		for (const auto &extended : invoice->extendedMedia) {
			EnumerateStaticMediaPhotos(extended.get(), callback);
		}
	}
}

[[nodiscard]] Dialogs::UnreadState VisibleBadgeState(
		not_null<const Session*> session,
		Dialogs::Key ignore = {}) {
	auto result = session->chatsList()->visibleUnreadState();
	if (ignore) {
		const auto entry = ignore.entry();
		if (entry->inChatList()
			&& !entry->pendingRemoval()
			&& !entry->pendingClear()) {
			auto state = entry->chatListUnreadState();
			if (entry->folder()) {
				state.messagesMuted = state.messages;
				state.chatsMuted = state.chats;
				state.marksMuted = state.marks;
			}
			result -= state;
		}
	}
	return result;
}

} // namespace

Session::Session(not_null<Main::Session*> session)
: _session(session)
, _cache(Core::App().databases().get(
	_session->local().cachePath(),
	_session->local().cacheSettings()))
, _bigFileCache(Core::App().databases().get(
	_session->local().cacheBigFilePath(),
	_session->local().cacheBigFileSettings()))
, _groupFreeTranscribeLevel(session->appConfig().value(
) | rpl::map([limits = Data::LevelLimits(session)] {
	return limits.groupTranscribeLevelMin();
}))
, _chatsList(
	session,
	FilterId(),
	maxPinnedChatsLimitValue(nullptr))
, _contactsList(Dialogs::SortMode::Name)
, _contactsNoChatsList(Dialogs::SortMode::Name)
, _ttlCheckTimer([=] { checkTTLs(); })
, _mediaDestroyCheckTimer([=] { checkMediaDestroys(); })
, _formattedDateTimer([=] { checkFormattedDateUpdates(); })
, _clearPhotoCacheDelayed([=] { clearScheduledPhotoCache(); })
, _pollsClosingTimer([=] { checkPollsClosings(); })
, _watchForOfflineTimer([=] { checkLocalUsersWentOffline(); })
, _groups(this)
, _aiComposeTones(std::make_unique<AiComposeTones>(session))
, _chatsFilters(std::make_unique<ChatFilters>(this))
, _cloudThemes(std::make_unique<CloudThemes>(session))
, _sendActionManager(std::make_unique<SendActionManager>())
, _streaming(std::make_unique<Streaming>(this))
, _mediaRotation(std::make_unique<MediaRotation>())
, _histories(std::make_unique<Histories>(this))
, _stickers(std::make_unique<Stickers>(this))
, _reactions(std::make_unique<Reactions>(this))
, _emojiStatuses(std::make_unique<EmojiStatuses>(this))
, _forumIcons(std::make_unique<ForumIcons>(this))
, _notifySettings(std::make_unique<NotifySettings>(this))
, _customEmojiManager(std::make_unique<CustomEmojiManager>(this))
, _stories(std::make_unique<Stories>(this))
, _savedMusic(std::make_unique<SavedMusic>(this))
, _savedMessages(std::make_unique<SavedMessages>(this))
, _chatbots(std::make_unique<Chatbots>(this))
, _businessInfo(std::make_unique<BusinessInfo>(this))
, _shortcutMessages(std::make_unique<ShortcutMessages>(this)) {
	_cache->open(_session->local().cacheKey());
	_bigFileCache->open(_session->local().cacheBigFileKey());

	if constexpr (Platform::IsLinux()) {
		const auto wasVersion = _session->local().oldMapVersion();
		if (wasVersion >= 1007011 && wasVersion < 1007015) {
			_bigFileCache->clear();
			_cache->clearByTag(Data::kImageCacheTag);
		}
	}

	setupMigrationViewer();
	setupChannelLeavingViewer();
	setupPeerNameViewer();
	setupUserIsContactViewer();

	session->changes().peerUpdates(
		PeerUpdate::Flag::VerifyInfo
	) | rpl::on_next([=](const PeerUpdate &update) {
		auto affected = std::vector<base::weak_ptr<ViewElement>>();
		for (const auto &[item, views] : _views) {
			for (const auto &view : views) {
				if (view->displayFrom() == update.peer
					&& (view->hasPlainNameLine()
						|| (view->displayFromName()
							&& view->hasBubble()))) {
					view->setPendingResize();
					affected.push_back(base::make_weak(view.get()));
				}
			}
		}
		for (const auto &weak : affected) {
			if (const auto view = weak.get()) {
				requestViewRepaint(view);
				if (view->pendingResize()) {
					requestViewResize(view);
				} else {
					notifyViewLayoutChange(view);
				}
			}
		}
	}, _lifetime);

	_chatsList.unreadStateChanges(
	) | rpl::on_next([=] {
		notifyUnreadBadgeChanged();
	}, _lifetime);

	const auto &unreadOnTop = base::options::lookup<bool>(
		Dialogs::kOptionDialogsUnreadOnTop);
	_dialogsUnreadOnTop = unreadOnTop.value();
	unreadOnTop.changes() | rpl::on_next([=, &unreadOnTop] {
		_dialogsUnreadOnTop = unreadOnTop.value();
		refreshChatListUnreadOnTop();
	}, _lifetime);

	_chatsFilters->changed(
	) | rpl::on_next([=] {
		const auto enabled = _chatsFilters->has();
		if (enabled != session->settings().dialogsFiltersEnabled()) {
			session->settings().setDialogsFiltersEnabled(enabled);
			session->saveSettingsDelayed();
		}
	}, _lifetime);

	_reactions->myTagRenamed(
	) | rpl::on_next([=](const ReactionId &id) {
		const auto i = _viewsByTag.find(id);
		if (i != end(_viewsByTag)) {
			for (const auto &view : i->second) {
				notifyItemDataChange(view->data());
			}
		}
	}, _lifetime);

	Spellchecker::HighlightReady(
	) | rpl::on_next([=](uint64 processId) {
		highlightProcessDone(processId);
	}, _lifetime);

	subscribeForTopicRepliesLists();

	crl::on_main(_session, [=] {
		AmPremiumValue(
			_session
		) | rpl::on_next([=] {
			requestVoiceMessagesResize();
		}, _lifetime);

		_stories->loadMore(Data::StorySourcesList::NotHidden);
	});

	session->appConfig().ignoredRestrictionReasonsChanges(
	) | rpl::on_next([=](std::vector<QString> &&changed) {
		auto refresh = std::vector<not_null<const HistoryItem*>>();
		for (const auto &[item, reasons] : _possiblyRestricted) {
			for (const auto &reason : changed) {
				if (reasons.contains(reason)) {
					refresh.push_back(item);
					break;
				}
			}
		}
		for (const auto &item : refresh) {
			requestItemViewRefresh(item);
			if (const auto group = groups().find(item)) {
				const auto leader = group->items.front();
				if (leader != item) {
					requestItemViewRefresh(leader);
				}
			}
			if (const auto found = message(item->fullId())) {
				const auto i = _dependentMessages.find(not_null(found));
				if (i != end(_dependentMessages)) {
					for (const auto &dependent : i->second) {
						if (dependent->Has<HistoryServicePinned>()) {
							dependent->updateDependentServiceText();
						}
					}
				}
			}
		}
	}, _lifetime);
}

void Session::subscribeForTopicRepliesLists() {
	repliesReadTillUpdates(
	) | rpl::on_next([=](const RepliesReadTillUpdate &update) {
		if (const auto peer = peerLoaded(update.id.peer)) {
			if (const auto topic = peer->forumTopicFor(update.id.msg)) {
				topic->replies()->apply(update);
			}
		}
	}, _lifetime);

	sublistReadTillUpdates(
	) | rpl::on_next([=](const SublistReadTillUpdate &update) {
		if (const auto parentChat = channelLoaded(update.parentChatId)) {
			if (const auto monoforum = parentChat->monoforum()) {
				const auto sublistPeerId = update.sublistPeerId;
				const auto peer = monoforum->owner().peer(sublistPeerId);
				if (const auto sublist = monoforum->sublistLoaded(peer)) {
					sublist->apply(update);
				}
			}
		}
	}, _lifetime);

	session().changes().messageUpdates(
		MessageUpdate::Flag::NewAdded
		| MessageUpdate::Flag::NewMaybeAdded
		| MessageUpdate::Flag::ReplyToTopAdded
		| MessageUpdate::Flag::Destroyed
	) | rpl::on_next([=](const MessageUpdate &update) {
		if (const auto topic = update.item->topic()) {
			topic->replies()->apply(update);
		} else if (update.flags == MessageUpdate::Flag::ReplyToTopAdded) {
			// Not interested in this one for sublist.
			return;
		} else if (const auto sublist = update.item->savedSublist()) {
			sublist->apply(update);
		}
	}, _lifetime);

	session().changes().topicUpdates(
		TopicUpdate::Flag::Creator
	) | rpl::on_next([=](const TopicUpdate &update) {
		update.topic->replies()->apply(update);
	}, _lifetime);

	channelDifferenceTooLong(
	) | rpl::on_next([=](not_null<ChannelData*> channel) {
		if (const auto forum = channel->forum()) {
			forum->enumerateTopics([](not_null<ForumTopic*> topic) {
				topic->replies()->applyDifferenceTooLong();
			});
		}
	}, _lifetime);
}

void Session::clear() {
	_sessionDataAboutToBeCleared.fire({});

	// Optimization: clear notifications before destroying items.
	Core::App().notifications().clearFromSession(_session);

	// We must clear all [mono]forums before clearing customEmojiManager.
	// Because in Data::ForumTopic an Ui::Text::CustomEmoji is cached.
	auto botForums = base::flat_set<not_null<UserData*>>();
	auto channelForums = base::flat_set<not_null<ChannelData*>>();
	for (const auto &[peerId, peer] : _peers) {
		if (const auto bot = peer->asBot()) {
			if (bot->isForum()) {
				botForums.emplace(bot);
			}
		}
		if (const auto channel = peer->asChannel()) {
			if (channel->isForum() || channel->amMonoforumAdmin()) {
				channelForums.emplace(channel);
			}
		}
	}
	for (const auto &bot : botForums) {
		bot->setFlags(bot->flags() & ~UserDataFlag::Forum);
	}
	for (const auto &channel : channelForums) {
		channel->setFlags(channel->flags()
			& ~(ChannelDataFlag::Forum | ChannelDataFlag::MonoforumAdmin));
	}
	_savedMusic->clear();
	_savedMessages->clear();

	_sendActionManager->clear();

	clearScheduledPhotoCache();
	_histories->unloadAll();
	_shortcutMessages = nullptr;
	_session->scheduledMessages().clear();
	_session->welcomeMessages().clear();
	_session->ephemeralMessages().clear();
	_session->sponsoredMessages().clear();

	// Items are gone now, so HistoryMessageReply::resolvedStory raw
	// pointers no longer linger. Tear stories down here so their
	// shared_ptr<GroupCall> drops while Main::Session::_data still
	// holds a live pointer to us; otherwise the GroupCall destructor
	// would run inside ~Data::Session and find data() returning a
	// null reference (the parent unique_ptr resets its stored pointer
	// before invoking the deleter).
	_stories->clear();

	_dependentMessages.clear();
	base::take(_messages);
	base::take(_nonChannelMessages);
	_messageByRandomId.clear();
	_sentMessagesData.clear();
	cSetRecentStickers(RecentStickerPack());
	HistoryView::Element::ClearGlobal();
	_contactsNoChatsList.clear();
	_pendingContactRemovals.clear();
	_contactsList.clear();
	for (const auto &[id, folder] : _folders) {
		folder->clearChatsList();

		// Folders outlive clear(), don't leave them with dangling rows.
		removeChatListEntry(folder.get());
	}
	_chatsList.clear();
	_chatsFilters->clear();
	_histories->clearAll();
	_webpages.clear();
	_locations.clear();
	_polls.clear();
	_games.clear();
	_documents.clear();
	_secretDocuments.clear();
	_releasedSecretDocuments.clear();
	_photos.clear();
	_secretPhotos.clear();
	_releasedSecretPhotos.clear();
}

void Session::keepAlive(std::shared_ptr<PhotoMedia> media) {
	// NB! This allows PhotoMedia to outlive Main::Session!
	// In case this is a problem this code should be rewritten.
	crl::on_main(&session(), [media = std::move(media)]{});
}

void Session::keepAlive(std::shared_ptr<DocumentMedia> media) {
	// NB! This allows DocumentMedia to outlive Main::Session!
	// In case this is a problem this code should be rewritten.
	crl::on_main(&session(), [media = std::move(media)] {});
}

not_null<PeerData*> Session::peer(PeerId id) {
	const auto i = _peers.find(id);
	if (i != _peers.cend()) {
		return i->second.get();
	}
	auto result = [&]() -> std::unique_ptr<PeerData> {
		if (peerIsUser(id)) {
			return std::make_unique<UserData>(this, id);
		} else if (peerIsChat(id)) {
			return std::make_unique<ChatData>(this, id);
		} else if (peerIsChannel(id)) {
			return std::make_unique<ChannelData>(this, id);
		} else if (peerIsSecretChat(id)) {
			return std::make_unique<SecretChatData>(this, id);
		}
		Unexpected("Peer id type.");
	}();
	return _peers.emplace(id, std::move(result)).first->second.get();
}

not_null<UserData*> Session::user(UserId id) {
	return peer(peerFromUser(id))->asUser();
}

not_null<ChatData*> Session::chat(ChatId id) {
	return peer(peerFromChat(id))->asChat();
}

not_null<ChannelData*> Session::channel(ChannelId id) {
	return peer(peerFromChannel(id))->asChannel();
}

not_null<SecretChatData*> Session::secretChat(SecretChatId id) {
	return peer(peerFromSecretChat(id))->asSecretChat();
}

PeerData *Session::peerLoaded(PeerId id) const {
	const auto i = _peers.find(id);
	if (i == end(_peers)) {
		return nullptr;
	} else if (!i->second->isLoaded()) {
		return nullptr;
	}
	return i->second.get();
}

UserData *Session::userLoaded(UserId id) const {
	if (const auto peer = peerLoaded(peerFromUser(id))) {
		return peer->asUser();
	}
	return nullptr;
}

ChatData *Session::chatLoaded(ChatId id) const {
	if (const auto peer = peerLoaded(peerFromChat(id))) {
		return peer->asChat();
	}
	return nullptr;
}

ChannelData *Session::channelLoaded(ChannelId id) const {
	if (const auto peer = peerLoaded(peerFromChannel(id))) {
		return peer->asChannel();
	}
	return nullptr;
}

not_null<UserData*> Session::processUser(const MTPUser &data) {
	const auto result = user(data.match([](const auto &data) {
		return data.vid().v;
	}));
	auto minimal = false;
	auto status = (const MTPUserStatus*)nullptr;
	const MTPUserStatus emptyStatus = MTP_userStatusEmpty();

	using UpdateFlag = PeerUpdate::Flag;
	auto flags = UpdateFlag::None | UpdateFlag::None;
	data.match([&](const MTPDuserEmpty &data) {
		const auto canShareThisContact = result->canShareThisContactFast();

		result->setName(tr::lng_deleted(tr::now), QString(), QString(), QString());
		result->setPhoto(MTP_userProfilePhotoEmpty());
		result->setFlags(UserDataFlag::Deleted);
		if (!result->phone().isEmpty()) {
			result->setPhone(QString());
			flags |= UpdateFlag::PhoneNumber;
		}
		result->setBotInfoVersion(-1);
		status = &emptyStatus;
		result->setIsContact(false);
		if (canShareThisContact != result->canShareThisContactFast()) {
			flags |= UpdateFlag::CanShareContact;
		}
	}, [&](const MTPDuser &data) {
		minimal = data.is_min();

		const auto canShareThisContact = result->canShareThisContactFast();

		const auto hasRequirePremiumToWrite
			= data.is_contact_require_premium();
		const auto hasStarsPerMessage
			= data.vsend_paid_messages_stars().has_value();
		if (!hasStarsPerMessage) {
			result->setStarsPerMessage(0);
		}
		result->setBotInfoVersion(data.vbot_info_version().value_or(-1));

		if (!minimal) {
			if (const auto info = result->botInfo.get()) {
				info->readsAllHistory = data.is_bot_chat_history();
				if (info->cantJoinGroups != data.is_bot_nochats()) {
					info->cantJoinGroups = data.is_bot_nochats();
					flags |= UpdateFlag::BotCanBeInvited;
				}
				if (const auto value = data.vbot_inline_placeholder()) {
					info->inlinePlaceholder = '_' + qs(*value);
				} else {
					info->inlinePlaceholder = QString();
				}
				info->supportsAttachMenu = data.is_bot_attach_menu();
				info->supportsBusiness = data.is_bot_business();
				const auto canEditInformation = data.is_bot_can_edit();
				if (info->canEditInformation != canEditInformation) {
					info->canEditInformation = canEditInformation;
					flags |= UpdateFlag::ManagedBot;
				}
				info->activeUsers = data.vbot_active_users().value_or_empty();
				const auto hasMainApp = data.is_bot_has_main_app();
				if (info->hasMainApp != hasMainApp) {
					info->hasMainApp = hasMainApp;
					flags |= UpdateFlag::BotProfileWidget;
				}
				info->userCreatesTopics = data.is_bot_forum_can_manage_topics();
				info->canManageBots = data.is_bot_can_manage_bots();
				info->supportsGuestChat = data.is_bot_guestchat();
				info->supportsGuard = data.is_bot_guard();
			}
		}

		using Flag = UserDataFlag;
		const auto flagsMask = Flag::Deleted
			| Flag::Verified
			| Flag::Scam
			| Flag::Fake
			| Flag::BotInlineGeo
			| Flag::Forum
			| Flag::Premium
			| Flag::Support
			| Flag::HasRequirePremiumToWrite
			| Flag::HasStarsPerMessage
			| Flag::MessageMoneyRestrictionsKnown
			| (!hasRequirePremiumToWrite
				? Flag::RequiresPremiumToWrite
				: Flag())
			| (!minimal
				? Flag::Contact
				| Flag::MutualContact
				| Flag::DiscardMinPhoto
				| Flag::StoriesHidden
				| Flag::CloseFriend
				: Flag());
		const auto storiesState = minimal
			? std::optional<Data::Stories::PeerSourceState>()
			: data.is_stories_unavailable()
			? Data::Stories::PeerSourceState()
			: !data.vstories_max_id()
			? std::optional<Data::Stories::PeerSourceState>()
			: stories().peerSourceState(result, *data.vstories_max_id());
		const auto flagsSet = (data.is_deleted() ? Flag::Deleted : Flag())
			| (data.is_verified() ? Flag::Verified : Flag())
			| (data.is_scam() ? Flag::Scam : Flag())
			| (data.is_fake() ? Flag::Fake : Flag())
			| (data.is_bot_inline_geo() ? Flag::BotInlineGeo : Flag())
			| (data.is_bot_forum_view() ? Flag::Forum : Flag())
			| (Test::IncomingUserPremium(result, data.is_premium())
				? Flag::Premium
				: Flag())
			| (data.is_support() ? Flag::Support : Flag())
			| (hasRequirePremiumToWrite
				? (Flag::HasRequirePremiumToWrite
					| (result->hasRequirePremiumToWrite()
						? (result->messageMoneyRestrictionsKnown()
							? Flag::MessageMoneyRestrictionsKnown
							: Flag())
						: Flag()))
				: Flag())
			| (hasStarsPerMessage
				? (Flag::HasStarsPerMessage
					| (result->hasStarsPerMessage()
						? (result->messageMoneyRestrictionsKnown()
							? Flag::MessageMoneyRestrictionsKnown
							: Flag())
						: Flag()))
				: Flag())
			| ((!hasRequirePremiumToWrite && !hasStarsPerMessage)
				? Flag::MessageMoneyRestrictionsKnown
				: Flag())
			| (!minimal
				? (data.is_contact() ? Flag::Contact : Flag())
				| (data.is_mutual_contact() ? Flag::MutualContact : Flag())
				| (data.is_apply_min_photo()
					? Flag()
					: Flag::DiscardMinPhoto)
				| (data.is_stories_hidden() ? Flag::StoriesHidden : Flag())
				| (data.is_close_friend() ? Flag::CloseFriend : Flag())
				: Flag());
		result->setFlags((result->flags() & ~flagsMask) | flagsSet);
		result->setBotVerifyDetailsIcon(
			data.vbot_verification_icon().value_or_empty());
		result->setLinkedCommunityId(
			data.vlinked_community_id().value_or_empty());
		if (!minimal) {
			if (storiesState) {
				result->setStoriesState(storiesState->hasVideoStream
					? PeerData::StoriesState::HasVideoStream
					: !storiesState->maxId
					? PeerData::StoriesState::None
					: (storiesState->maxId > storiesState->readTill)
					? PeerData::StoriesState::HasUnread
					: PeerData::StoriesState::HasRead);
			}
			result->setUnavailableReasons(Data::UnavailableReason::Extract(
				data.vrestriction_reason()));
		}

		if (const auto accessHash = data.vaccess_hash()) {
			if (!minimal || !result->accessHash()) {
				result->setAccessHash(accessHash->v);
			}
		}
		if (data.is_deleted()) {
			if (!result->phone().isEmpty()) {
				result->setPhone(QString());
				flags |= UpdateFlag::PhoneNumber;
			}
			result->setName(tr::lng_deleted(tr::now), QString(), QString(), QString());
			result->setPhoto(MTP_userProfilePhotoEmpty());
			status = &emptyStatus;
		} else {
			// apply first_name and last_name from minimal user only if we don't have
			// local values for first name and last name already, otherwise skip
			const auto noLocalName = result->firstName.isEmpty()
				&& result->lastName.isEmpty();
			const auto fname = (!minimal || noLocalName)
				? TextUtilities::SingleLine(
					qs(data.vfirst_name().value_or_empty()))
				: result->firstName;
			const auto lname = (!minimal || noLocalName)
				? TextUtilities::SingleLine(
					qs(data.vlast_name().value_or_empty()))
				: result->lastName;

			const auto phone = minimal
				? result->phone()
				: qs(data.vphone().value_or_empty());

			const auto phoneChanged = (result->phone() != phone);
			if (phoneChanged) {
				result->setPhone(phone);
				flags |= UpdateFlag::PhoneNumber;
			}
			const auto nameChanged = (result->firstName != fname)
				|| (result->lastName != lname);

			auto showPhone = !result->isServiceUser()
				&& !data.is_support()
				&& !data.is_self()
				&& !data.is_contact()
				&& !data.is_mutual_contact();
			auto showPhoneChanged = !result->isServiceUser()
				&& !data.is_self()
				&& ((showPhone && result->isContact())
					|| (!showPhone
						&& !result->isContact()
						&& !result->phone().isEmpty()));
			if (minimal) {
				showPhoneChanged = false;
				showPhone = !result->isServiceUser()
					&& !result->isContact()
					&& !result->phone().isEmpty()
					&& (result->id != _session->userPeerId());
			}

			// see also Serialize::readPeer

			const auto pname = (showPhoneChanged || phoneChanged || nameChanged)
				? ((showPhone && !phone.isEmpty())
					? Ui::FormatPhone(phone)
					: QString())
				: result->nameOrPhone;

			if (!minimal) {
				const auto newUsername = TextUtilities::SingleLine(
					qs(data.vusername().value_or_empty()));
				if (data.vusernames()) {
					result->setUsernames(
						Api::Usernames::FromTL(*data.vusernames()));
				} else if (!newUsername.isEmpty()) {
					result->setUsernames({{ newUsername, true, true }});
				} else {
					result->setUsernames({});
				}
			}
			result->setName(fname, lname, pname, result->editableUsername());
			if (!minimal || result->applyMinPhoto()) {
				if (const auto photo = data.vphoto()) {
					result->setPhoto(*photo);
				} else {
					result->setPhoto(MTP_userProfilePhotoEmpty());
				}
			}
			status = data.vstatus();
		}
		if (const auto &status = data.vemoji_status()) {
			result->setEmojiStatus(*status);
		} else {
			result->setEmojiStatus(EmojiStatusId());
		}
		if (!minimal) {
			result->setIsContact(data.is_contact()
				|| data.is_mutual_contact());
		}

		if (canShareThisContact != result->canShareThisContactFast()) {
			flags |= UpdateFlag::CanShareContact;
		}

		if (result->changeColor(data.vcolor())) {
			flags |= UpdateFlag::Color;
			if (result->isMinimalLoaded()) {
				_peerDecorationsUpdated.fire_copy(result);
			}
		}
		if (result->changeColorProfile(data.vprofile_color())) {
			flags |= UpdateFlag::ColorProfile;
		}
	});

	if (minimal) {
		if (!result->isMinimalLoaded()) {
			result->setLoadedStatus(PeerData::LoadedStatus::Minimal);
		}
	} else if (!result->isLoaded()
		&& (!result->isSelf() || !result->phone().isEmpty())) {
		result->setLoadedStatus(PeerData::LoadedStatus::Normal);
	}

	if (!minimal) {
		const auto lastseen = status
			? LastseenFromMTP(*status, result->lastseen())
			: Data::LastseenStatus::LongAgo(false);
		if (result->updateLastseen(lastseen)) {
			flags |= UpdateFlag::OnlineStatus;
		}
	}

	if (flags) {
		session().changes().peerUpdated(result, flags);
	}
	return result;
}

not_null<PeerData*> Session::processChat(const MTPChat &data) {
	const auto result = data.match([&](const MTPDchat &data) {
		return peer(peerFromChat(data.vid().v));
	}, [&](const MTPDchatForbidden &data) {
		return peer(peerFromChat(data.vid().v));
	}, [&](const MTPDchatEmpty &data) {
		return peer(peerFromChat(data.vid().v));
	}, [&](const MTPDchannel &data) {
		return peer(peerFromChannel(data.vid().v));
	}, [&](const MTPDchannelForbidden &data) {
		return peer(peerFromChannel(data.vid().v));
	}, [&](const MTPDcommunity &data) {
		return peer(peerFromChannel(data.vid().v));
	}, [&](const MTPDcommunityForbidden &data) {
		return peer(peerFromChannel(data.vid().v));
	});
	auto minimal = false;

	using UpdateFlag = Data::PeerUpdate::Flag;
	auto flags = UpdateFlag::None | UpdateFlag::None;
	data.match([&](const MTPDchat &data) {
		const auto chat = result->asChat();

		const auto canAddMembers = chat->canAddMembers();
		if (chat->version() < data.vversion().v) {
			chat->setVersion(data.vversion().v);
			chat->invalidateParticipants();
		}

		chat->setName(qs(data.vtitle()));
		chat->setPhoto(data.vphoto());
		chat->date = data.vdate().v;

		if (const auto rights = data.vadmin_rights()) {
			chat->setAdminRights(ChatAdminRightsInfo(*rights).flags);
		} else {
			chat->setAdminRights(ChatAdminRights());
		}
		if (const auto rights = data.vdefault_banned_rights()) {
			chat->setDefaultRestrictions(ChatRestrictionsInfo(*rights).flags);
		} else {
			chat->setDefaultRestrictions(ChatRestrictions());
		}

		if (const auto migratedTo = data.vmigrated_to()) {
			migratedTo->match([&](const MTPDinputChannel &input) {
				const auto channel = this->channel(input.vchannel_id().v);
				channel->addFlags(ChannelDataFlag::Megagroup);
				if (!channel->accessHash()) {
					channel->setAccessHash(input.vaccess_hash().v);
				}
				ApplyMigration(chat, channel);
			}, [](const MTPDinputChannelFromMessage &) {
				LOG(("API Error: "
					"migrated_to contains channel from message."));
			}, [](const MTPDinputChannelEmpty &) {
			});
		}

		using Flag = ChatDataFlag;
		const auto flagsMask = Flag::Left
			| Flag::Creator
			| Flag::Deactivated
			| Flag::Forbidden
			| Flag::CallActive
			| Flag::CallNotEmpty
			| Flag::NoForwards;
		const auto flagsSet = (data.is_left() ? Flag::Left : Flag())
			| (data.is_creator() ? Flag::Creator : Flag())
			| (data.is_deactivated() ? Flag::Deactivated : Flag())
			| (data.is_call_active() ? Flag::CallActive : Flag())
			| ((data.is_call_not_empty()
				|| (chat->groupCall()
					&& chat->groupCall()->fullCount() > 0))
				? Flag::CallNotEmpty
				: Flag())
			| (data.is_noforwards() ? Flag::NoForwards : Flag());
		chat->setFlags((chat->flags() & ~flagsMask) | flagsSet);
		chat->count = data.vparticipants_count().v;

		if (canAddMembers != chat->canAddMembers()) {
			flags |= UpdateFlag::Rights;
		}
	}, [&](const MTPDchatForbidden &data) {
		const auto chat = result->asChat();

		const auto canAddMembers = chat->canAddMembers();

		chat->setName(qs(data.vtitle()));
		chat->setPhoto(MTP_chatPhotoEmpty());
		chat->date = 0;
		chat->count = -1;
		chat->invalidateParticipants();
		chat->setFlags(ChatDataFlag::Forbidden);
		chat->setAdminRights(ChatAdminRights());
		chat->setDefaultRestrictions(ChatRestrictions());

		if (canAddMembers != chat->canAddMembers()) {
			flags |= UpdateFlag::Rights;
		}
	}, [&](const MTPDchannel &data) {
		const auto channel = result->asChannel();

		minimal = data.is_min();
		if (minimal && !result->isLoaded()) {
			LOG(("API Warning: not loaded minimal channel applied."));
		}

		if (const auto accessHash = data.vaccess_hash()) {
			if (!minimal || !channel->accessHash()) {
				channel->setAccessHash(accessHash->v);
			}
		}

		const auto wasInChannel = channel->amIn();
		const auto wasInNews = channel->inNews();
		const auto canViewAdmins = channel->canViewAdmins();
		const auto canViewMembers = channel->canViewMembers();
		const auto canAddMembers = channel->canAddMembers();

		const auto wasCallNotEmpty = Data::ChannelHasActiveCall(channel);

		channel->updateLevelHint(data.vlevel().value_or_empty());
		channel->updateSubscriptionUntilDate(
			data.vsubscription_until_date().value_or_empty());
		if (const auto pinned = data.vpinned_msg_id()) {
			channel->updatePinnedMsgIdHint(pinned->v);
		}
		if (const auto count = data.vparticipants_count()) {
			channel->setMembersCount(count->v);
		}
		if (const auto rights = data.vdefault_banned_rights()) {
			channel->setDefaultRestrictions(ChatRestrictionsInfo(*rights).flags);
		} else {
			channel->setDefaultRestrictions(ChatRestrictions());
		}

		if (const auto &status = data.vemoji_status()) {
			channel->setEmojiStatus(*status);
		} else {
			channel->setEmojiStatus(EmojiStatusId());
		}
		if (!minimal) {
			if (const auto rights = data.vadmin_rights()) {
				channel->setAdminRights(ChatAdminRightsInfo(*rights).flags);
			} else if (channel->hasAdminRights()) {
				channel->setAdminRights(ChatAdminRights());
			}
			if (const auto rights = data.vbanned_rights()) {
				channel->setRestrictions(ChatRestrictionsInfo(*rights));
			} else if (channel->hasRestrictions()) {
				channel->setRestrictions(ChatRestrictionsInfo());
			}
			channel->date = data.vdate().v;
			channel->setUnavailableReasons(Data::UnavailableReason::Extract(
				data.vrestriction_reason()));
		}

		{
			const auto newUsername = TextUtilities::SingleLine(
				qs(data.vusername().value_or_empty()));
			if (data.vusernames()) {
				channel->setUsernames(
					Api::Usernames::FromTL(*data.vusernames()));
			} else if (!newUsername.isEmpty()) {
				channel->setUsernames({ { newUsername, true, true } });
			} else {
				channel->setUsernames({});
			}
			channel->setName(qs(data.vtitle()), channel->editableUsername());
		}
		const auto hasUsername = !channel->username().isEmpty();
		const auto inNews = !minimal
			&& session().api().chatParticipants().resolveInNews(
				channel,
				(data.is_broadcast() && data.is_left())
					? std::make_optional(data.is_in_news())
					: std::nullopt);

		using Flag = ChannelDataFlag;
		const auto flagsMask = Flag::Broadcast
			| Flag::Verified
			| Flag::Scam
			| Flag::Fake
			| Flag::Megagroup
			| Flag::Gigagroup
			| Flag::Username
			| Flag::Signatures
			| Flag::SignatureProfiles
			| Flag::HasLink
			| Flag::SlowmodeEnabled
			| Flag::CallActive
			| Flag::CallNotEmpty
			| Flag::Forbidden
			| (!minimal
				? (Flag::Left | Flag::Creator | Flag::InNews)
				: Flag())
			| Flag::NoForwards
			| Flag::JoinToWrite
			| Flag::RequestToJoin
			| Flag::Forum
			| Flag::ForumTabs
			| ((!minimal && !data.is_stories_hidden_min())
				? Flag::StoriesHidden
				: Flag())
			| Flag::AutoTranslation
			| Flag::Monoforum
			| Flag::HasStarsPerMessage
			| Flag::StarsPerMessageKnown;
		const auto hasStarsPerMessage
			= data.vsend_paid_messages_stars().has_value();
		if (!hasStarsPerMessage) {
			channel->setStarsPerMessage(0);
			_commonStarsPerMessage.remove(channel);
		} else if (const auto count = data.vsend_paid_messages_stars()->v) {
			_commonStarsPerMessage[channel] = count;
		} else {
			_commonStarsPerMessage.remove(channel);
		}
		const auto storiesState = minimal
			? std::optional<Data::Stories::PeerSourceState>()
			: data.is_stories_unavailable()
			? Data::Stories::PeerSourceState()
			: !data.vstories_max_id()
			? std::optional<Data::Stories::PeerSourceState>()
			: stories().peerSourceState(channel, *data.vstories_max_id());
		const auto flagsSet = (data.is_broadcast() ? Flag::Broadcast : Flag())
			| (data.is_verified() ? Flag::Verified : Flag())
			| (data.is_scam() ? Flag::Scam : Flag())
			| (data.is_fake() ? Flag::Fake : Flag())
			| (data.is_megagroup() ? Flag::Megagroup : Flag())
			| (data.is_gigagroup() ? Flag::Gigagroup : Flag())
			| (hasUsername ? Flag::Username : Flag())
			| (data.is_signatures() ? Flag::Signatures : Flag())
			| (data.is_signature_profiles() ? Flag::SignatureProfiles : Flag())
			| (data.is_has_link() ? Flag::HasLink : Flag())
			| (data.is_slowmode_enabled() ? Flag::SlowmodeEnabled : Flag())
			| (data.is_call_active() ? Flag::CallActive : Flag())
			| ((data.is_call_not_empty()
				|| (channel->groupCall()
					&& channel->groupCall()->fullCount() > 0))
				? Flag::CallNotEmpty
				: Flag())
			| (!minimal
				? ((data.is_left() ? Flag::Left : Flag())
					| (data.is_creator() ? Flag::Creator : Flag())
					| (inNews ? Flag::InNews : Flag()))
				: Flag())
			| (data.is_noforwards() ? Flag::NoForwards : Flag())
			| (data.is_join_to_send() ? Flag::JoinToWrite : Flag())
			| (data.is_join_request() ? Flag::RequestToJoin : Flag())
			| ((data.is_forum() && data.is_megagroup())
				? Flag::Forum
				: Flag())
			| (data.is_forum_tabs() ? Flag::ForumTabs : Flag())
			| ((!minimal
				&& !data.is_stories_hidden_min()
				&& data.is_stories_hidden())
				? Flag::StoriesHidden
				: Flag())
			| (data.is_autotranslation() ? Flag::AutoTranslation : Flag())
			| (data.is_monoforum() ? Flag::Monoforum : Flag())
			| (hasStarsPerMessage
				? (Flag::HasStarsPerMessage
					| (channel->starsPerMessageKnown()
						? Flag::StarsPerMessageKnown
						: Flag()))
				: Flag::StarsPerMessageKnown);
		channel->setFlags((channel->flags() & ~flagsMask) | flagsSet);
		if (!minimal
			&& hasStarsPerMessage
			&& (channel->hasAdminRights() || channel->amCreator())) {
			session().local().clearPeerTrustedPayForMessage(channel->id);
		}
		channel->setBotVerifyDetailsIcon(
			data.vbot_verification_icon().value_or_empty());
		if (!minimal && storiesState) {
			result->setStoriesState(storiesState->hasVideoStream
				? PeerData::StoriesState::HasVideoStream
				: !storiesState->maxId
				? PeerData::StoriesState::None
				: (storiesState->maxId > storiesState->readTill)
				? PeerData::StoriesState::HasUnread
				: PeerData::StoriesState::HasRead);
		}

		channel->setPhoto(data.vphoto());
		applyMonoforumLinkedId(
			channel,
			data.vlinked_monoforum_id().value_or_empty());
		channel->setLinkedCommunityId(
			data.vlinked_community_id().value_or_empty());

		if (wasInChannel != channel->amIn()
			|| wasInNews != channel->inNews()) {
			flags |= UpdateFlag::ChannelAmIn;
		}
		if (canViewAdmins != channel->canViewAdmins()
			|| canViewMembers != channel->canViewMembers()
			|| canAddMembers != channel->canAddMembers()) {
			flags |= UpdateFlag::Rights;
		}
		if (wasCallNotEmpty != Data::ChannelHasActiveCall(channel)) {
			flags |= UpdateFlag::GroupCall;
		}
		if (result->changeColor(data.vcolor())) {
			flags |= UpdateFlag::Color;
			if (result->isMinimalLoaded()) {
				_peerDecorationsUpdated.fire_copy(result);
			}
		}
		if (result->changeColorProfile(data.vprofile_color())) {
			flags |= UpdateFlag::ColorProfile;
		}
	}, [&](const MTPDchannelForbidden &data) {
		const auto channel = result->asChannel();
		Tgw::ClearChatStorage(_session, channel->id);

		auto wasInChannel = channel->amIn();
		const auto wasInNews = channel->inNews();
		auto canViewAdmins = channel->canViewAdmins();
		auto canViewMembers = channel->canViewMembers();
		auto canAddMembers = channel->canAddMembers();

		using Flag = ChannelDataFlag;
		const auto flagsMask = Flag::Broadcast
			| Flag::Megagroup
			| Flag::Forbidden
			| Flag::Monoforum
			| Flag::InNews;
		const auto flagsSet = (data.is_broadcast() ? Flag::Broadcast : Flag())
			| (data.is_megagroup() ? Flag::Megagroup : Flag())
			| (data.is_monoforum() ? Flag::Monoforum : Flag())
			| Flag::Forbidden;
		session().api().chatParticipants().resolveInNews(
			channel,
			std::nullopt);
		channel->setFlags((channel->flags() & ~flagsMask) | flagsSet);

		if (channel->hasAdminRights()) {
			channel->setAdminRights(ChatAdminRights());
		}
		if (channel->hasRestrictions()) {
			channel->setRestrictions(ChatRestrictionsInfo());
		}

		channel->setName(qs(data.vtitle()), QString());

		channel->setAccessHash(data.vaccess_hash().v);
		channel->setPhoto(MTP_chatPhotoEmpty());
		channel->date = 0;
		channel->setMembersCount(0);

		if (wasInChannel != channel->amIn()
			|| wasInNews != channel->inNews()) {
			flags |= UpdateFlag::ChannelAmIn;
		}
		if (canViewAdmins != channel->canViewAdmins()
			|| canViewMembers != channel->canViewMembers()
			|| canAddMembers != channel->canAddMembers()) {
			flags |= UpdateFlag::Rights;
		}
	}, [&](const MTPDcommunity &data) {
		const auto channel = result->asChannel();

		minimal = data.is_min();
		if (minimal && !result->isLoaded()) {
			LOG(("API Warning: not loaded minimal community applied."));
		}

		if (const auto accessHash = data.vaccess_hash()) {
			if (!minimal || !channel->accessHash()) {
				channel->setAccessHash(accessHash->v);
			}
		}
		if (const auto rights = data.vdefault_banned_rights()) {
			channel->setDefaultRestrictions(
				ChatRestrictionsInfo(*rights).flags);
		} else {
			channel->setDefaultRestrictions(ChatRestrictions());
		}
		if (!minimal) {
			const auto wasLoaded = result->isLoaded();
			const auto hadRights = channel->hasAdminRights();
			if (const auto rights = data.vadmin_rights()) {
				channel->setAdminRights(ChatAdminRightsInfo(*rights).flags);
			} else if (channel->hasAdminRights()) {
				channel->setAdminRights(ChatAdminRights());
			}
			channel->date = data.vdate().v;
			if (wasLoaded
				&& !hadRights
				&& channel->hasAdminRights()
				&& !data.is_creator()) {
				_communityAdminPromotions.fire(
					not_null<ChannelData*>(channel));
			}
		}
		channel->setName(qs(data.vtitle()), QString());
		channel->setPhoto(data.vphoto());

		using Flag = ChannelDataFlag;
		const auto collapsed = data.is_collapsed_in_dialogs();
		const auto flagsMask = Flag::Community
			| Flag::Forbidden
			| (!minimal
				? (Flag::Left | Flag::Creator | Flag::CommunityCollapsed)
				: Flag());
		const auto flagsSet = Flag::Community
			| (!minimal
				? ((data.is_left() ? Flag::Left : Flag())
					| (data.is_creator() ? Flag::Creator : Flag())
					| (collapsed ? Flag::CommunityCollapsed : Flag()))
				: Flag());
		channel->setFlags((channel->flags() & ~flagsMask) | flagsSet);
	}, [&](const MTPDcommunityForbidden &data) {
		const auto channel = result->asChannel();

		using Flag = ChannelDataFlag;
		const auto flagsMask = Flag::Community
			| Flag::CommunityCollapsed
			| Flag::Forbidden;
		const auto flagsSet = Flag::Community | Flag::Forbidden;
		channel->setFlags((channel->flags() & ~flagsMask) | flagsSet);

		if (channel->hasAdminRights()) {
			channel->setAdminRights(ChatAdminRights());
		}
		if (channel->hasRestrictions()) {
			channel->setRestrictions(ChatRestrictionsInfo());
		}

		channel->setName(qs(data.vtitle()), QString());

		if (const auto accessHash = data.vaccess_hash()) {
			channel->setAccessHash(accessHash->v);
		}
		channel->setPhoto(MTP_chatPhotoEmpty());
		channel->date = 0;
		channel->setMembersCount(0);
	}, [](const MTPDchatEmpty &) {
	});

	if (minimal) {
		if (!result->isMinimalLoaded()) {
			result->setLoadedStatus(PeerData::LoadedStatus::Minimal);
		}
	} else if (!result->isLoaded()) {
		result->setLoadedStatus(PeerData::LoadedStatus::Normal);
	}
	if (!_pinnedCommunitiesNotLoaded.empty()) {
		if (const auto channel = result->asChannel()
			; channel && channel->isCommunity()) {
			checkPinnedCommunityLoaded(channel);
		}
	}
	if (flags) {
		session().changes().peerUpdated(result, flags);
	}
	return result;
}

UserData *Session::processUsers(const MTPVector<MTPUser> &data) {
	auto result = (UserData*)nullptr;
	for (const auto &user : data.v) {
		result = processUser(user);
	}
	return result;
}

PeerData *Session::processChats(const MTPVector<MTPChat> &data) {
	auto result = (PeerData*)nullptr;
	_postponedMonoforumLinkedIds.emplace();
	for (const auto &chat : data.v) {
		result = processChat(chat);
	}
	const auto ids = base::take(_postponedMonoforumLinkedIds);
	for (const auto &[channel, linkedId] : *ids) {
		applyMonoforumLinkedId(channel, linkedId);
	}
	return result;
}

void Session::applyMonoforumLinkedId(
		not_null<ChannelData*> channel,
		ChannelId linkedId) {
	if (!linkedId) {
		channel->setMonoforumLink(nullptr);
	} else if (_postponedMonoforumLinkedIds) {
		_postponedMonoforumLinkedIds->emplace(channel, linkedId);
	} else {
		const auto loaded = channel->isLoaded();
		const auto linked = this->channel(linkedId);
		const auto good = loaded
			? linked->isLoaded()
			: linked->isMinimalLoaded();
		if (good) {
			channel->setMonoforumLink(linked);
		} else {
			channel->updateFull();
		}
	}
}

void Session::applyMaximumChatVersions(const MTPVector<MTPChat> &data) {
	for (const auto &chat : data.v) {
		chat.match([&](const MTPDchat &data) {
			if (const auto chat = chatLoaded(data.vid().v)) {
				if (data.vversion().v < chat->version()) {
					chat->setVersion(data.vversion().v);
				}
			}
		}, [](const auto &) {
		});
	}
}

void Session::registerGroupCall(not_null<GroupCall*> call) {
	_groupCalls.emplace(call->id(), call);
}

void Session::unregisterGroupCall(not_null<GroupCall*> call) {
	_groupCalls.remove(call->id());
}

GroupCall *Session::groupCall(CallId callId) const {
	const auto i = _groupCalls.find(callId);
	return (i != end(_groupCalls)) ? i->second.get() : nullptr;
}

std::shared_ptr<GroupCall> Session::sharedConferenceCall(
		CallId id,
		uint64 accessHash) {
	const auto i = _conferenceCalls.find(id);
	if (i != end(_conferenceCalls)) {
		if (auto result = i->second.lock()) {
			return result;
		}
	}
	auto result = std::make_shared<GroupCall>(
		session().user(),
		id,
		accessHash,
		TimeId(), // scheduledDate
		false, // rtmp
		GroupCallOrigin::Conference);
	if (i != end(_conferenceCalls)) {
		i->second = result;
	} else {
		_conferenceCalls.emplace(id, result);
	}
	return result;
}

std::shared_ptr<GroupCall> Session::sharedConferenceCallFind(
		const MTPUpdates &response) {
	const auto list = response.match([&](const MTPDupdates &data) {
		return &data.vupdates().v;
	}, [&](const MTPDupdatesCombined &data) {
		return &data.vupdates().v;
	}, [](const auto &) {
		return (const QVector<MTPUpdate>*)nullptr;
	});
	const auto empty = std::shared_ptr<GroupCall>();
	if (!list) {
		return empty;
	}
	for (const auto &update : *list) {
		const auto call = update.match([&](const MTPDupdateGroupCall &data) {
			return data.vcall().match([&](const MTPDgroupCall &data) {
				return data.is_conference()
					? sharedConferenceCall(
						data.vid().v,
						data.vaccess_hash().v)
					: nullptr;
			}, [&](const auto &) { return empty; });
		}, [&](const auto &) { return empty; });
		if (call) {
			return call;
		}
	}
	return empty;
}

void Session::watchForOffline(not_null<UserData*> user, TimeId now) {
	if (!now) {
		now = base::unixtime::now();
	}
	if (!Data::IsUserOnline(user, now)) {
		return;
	}
	const auto lastseen = user->lastseen();
	const auto till = lastseen.onlineTill();
	const auto &[i, ok] = _watchingForOffline.emplace(user, till);
	if (!ok) {
		if (i->second == till) {
			return;
		}
		i->second = till;
	}
	const auto timeout = Data::OnlineChangeTimeout(lastseen, now);
	const auto fires = _watchForOfflineTimer.isActive()
		? _watchForOfflineTimer.remainingTime()
		: -1;
	if (fires >= 0 && fires <= timeout) {
		return;
	}
	_watchForOfflineTimer.callOnce(std::max(timeout, crl::time(1)));
}

void Session::maybeStopWatchForOffline(not_null<UserData*> user) {
	if (Data::IsUserOnline(user)) {
		return;
	} else if (_watchingForOffline.remove(user)
		&& _watchingForOffline.empty()) {
		_watchForOfflineTimer.cancel();
	}
}

void Session::recordSharingDisabledTime(not_null<UserData*> user) {
	_sharingDisabledTimes[user] = base::unixtime::now();
}

bool Session::sharingRecentlyDisabledByMe(
		not_null<UserData*> user) const {
	const auto i = _sharingDisabledTimes.find(user);
	return (i != end(_sharingDisabledTimes))
		&& (base::unixtime::now() - i->second < 86400);
}

void Session::clearSharingDisabledTime(not_null<UserData*> user) {
	_sharingDisabledTimes.remove(user);
}

void Session::checkLocalUsersWentOffline() {
	_watchForOfflineTimer.cancel();

	auto minimal = 86400 * crl::time(1000);
	const auto now = base::unixtime::now();
	for (auto i = begin(_watchingForOffline)
		; i != end(_watchingForOffline);) {
		const auto user = i->first;
		if (!Data::IsUserOnline(user, now)) {
			i = _watchingForOffline.erase(i);
			session().changes().peerUpdated(
				user,
				PeerUpdate::Flag::OnlineStatus);
		} else {
			const auto timeout = Data::OnlineChangeTimeout(user, now);
			accumulate_min(minimal, timeout);
			++i;
		}
	}
	if (!_watchingForOffline.empty()) {
		_watchForOfflineTimer.callOnce(std::max(minimal, crl::time(1)));
	}
}

auto Session::invitedToCallUsers(CallId callId) const
-> const base::flat_map<not_null<UserData*>, bool> & {
	static const base::flat_map<not_null<UserData*>, bool> kEmpty;
	const auto i = _invitedToCallUsers.find(callId);
	return (i != _invitedToCallUsers.end()) ? i->second : kEmpty;
}

void Session::registerInvitedToCallUser(
		CallId callId,
		not_null<PeerData*> peer,
		not_null<UserData*> user,
		bool calling) {
	registerInvitedToCallUser(callId, peer->groupCall(), user, calling);
}

void Session::registerInvitedToCallUser(
		CallId callId,
		GroupCall *call,
		not_null<UserData*> user,
		bool calling) {
	if (call && call->id() == callId) {
		const auto inCall = ranges::contains(
			call->participants(),
			user,
			&Data::GroupCallParticipant::peer);
		if (inCall) {
			return;
		}
	}
	_invitedToCallUsers[callId][user] = calling;
	_invitesToCalls.fire({ callId, user, calling });
}

void Session::unregisterInvitedToCallUser(
		CallId callId,
		not_null<UserData*> user,
		bool onlyStopCalling) {
	const auto i = _invitedToCallUsers.find(callId);
	if (i != _invitedToCallUsers.end()) {
		const auto j = i->second.find(user);
		if (j != end(i->second)) {
			if (onlyStopCalling) {
				if (!j->second) {
					return;
				}
				j->second = false;
			} else {
				i->second.erase(j);
				if (i->second.empty()) {
					_invitedToCallUsers.erase(i);
				}
			}
			const auto calling = false;
			const auto removed = !onlyStopCalling;
			_invitesToCalls.fire({ callId, user, calling, removed });
		}
	}
}

UserData *Session::userByPhone(const QString &phone) const {
	const auto pname = phone.trimmed();
	for (const auto &[peerId, peer] : _peers) {
		if (const auto user = peer->asUser()) {
			if (user->phone() == pname) {
				return user;
			}
		}
	}
	return nullptr;
}

PeerData *Session::peerByUsername(const QString &username) const {
	const auto uname = username.trimmed();
	if (uname.isEmpty()) {
		return nullptr;
	}
	for (const auto &[peerId, peer] : _peers) {
		if (peer->isLoaded()
			&& !peer->username().compare(uname, Qt::CaseInsensitive)) {
			return peer.get();
		}
	}
	return nullptr;
}

void Session::enumerateUsers(Fn<void(not_null<UserData*>)> action) const {
	for (const auto &[peerId, peer] : _peers) {
		if (const auto user = peer->asUser()) {
			action(user);
		}
	}
}

void Session::enumerateGroups(Fn<void(not_null<PeerData*>)> action) const {
	for (const auto &[peerId, peer] : _peers) {
		if (peer->isChat() || peer->isMegagroup()) {
			action(peer.get());
		}
	}
}

void Session::enumerateBroadcasts(
		Fn<void(not_null<ChannelData*>)> action) const {
	for (const auto &[peerId, peer] : _peers) {
		if (const auto channel = peer->asChannel()) {
			if (!channel->isMegagroup()) {
				action(channel);
			}
		}
	}
}

not_null<History*> Session::history(PeerId peerId) {
	return _histories->findOrCreate(peerId);
}

History *Session::historyLoaded(PeerId peerId) const {
	return _histories->find(peerId);
}

not_null<History*> Session::history(not_null<const PeerData*> peer) {
	return history(peer->id);
}

History *Session::historyLoaded(const PeerData *peer) {
	return peer ? historyLoaded(peer->id) : nullptr;
}

void Session::deleteConversationLocally(not_null<PeerData*> peer) {
	Tgw::DeleteChatStorage(_session, peer->id);
	_session->local().voiceDrafts().clearPeer(peer->id);
	const auto markLeft = [&] {
		if (const auto channel = peer->asMegagroup()) {
			channel->addFlags(ChannelDataFlag::Left);
			if (const auto from = channel->getMigrateFromChat()) {
				if (const auto migrated = historyLoaded(from)) {
					migrated->updateChatListExistence();
				}
			}
		}
	};
	if (const auto history = historyLoaded(peer)) {
		if (history->folderKnown()) {
			setChatPinned(history, FilterId(), false);
		}
		removeChatListEntry(history);
		history->clearFolder();

		// We want to mark the channel as left before unloading the history,
		// otherwise some parts of updating may return us to the chats list.
		markLeft();
		history->clear(peer->isChannel()
			? History::ClearType::Unload
			: History::ClearType::DeleteChat);
		history->setPendingRemoval(false);
	} else {
		markLeft();
	}
}

bool Session::chatsListLoaded(Data::Folder *folder) {
	return chatsList(folder)->loaded();
}

void Session::chatsListChanged(FolderId folderId) {
	chatsListChanged(folderId ? folder(folderId).get() : nullptr);
}

void Session::chatsListChanged(Data::Folder *folder) {
	_chatsListChanged.fire_copy(folder);
}

void Session::chatsListDone(Data::Folder *folder) {
	if (folder) {
		folder->chatsList()->setLoaded();
	} else {
		_chatsList.setLoaded();
	}
	_chatsListLoadedEvents.fire_copy(folder);
}

void Session::userIsBotChanged(not_null<UserData*> user) {
	if (const auto history = this->history(user)) {
		chatsFilters().refreshHistory(history);
	}
	_userIsBotChanges.fire_copy(user);
}

rpl::producer<not_null<UserData*>> Session::userIsBotChanges() const {
	return _userIsBotChanges.events();
}

void Session::botCommandsChanged(not_null<PeerData*> peer) {
	_botCommandsChanges.fire_copy(peer);
}

rpl::producer<not_null<PeerData*>> Session::botCommandsChanges() const {
	return _botCommandsChanges.events();
}

Storage::Cache::Database &Session::cache() {
	return *_cache;
}

Storage::Cache::Database &Session::cacheBigFile() {
	return *_bigFileCache;
}

Storage::Cache::Database *Session::secretChatCache(SecretChatId id) {
	const auto i = _secretChatCaches.find(id);
	if (i != _secretChatCaches.cend()) {
		return i->second.database.get();
	}
	auto &local = _session->local();
	auto key = local.secretChatMediaCacheKey(id);
	if (key.empty()) {
		return nullptr;
	}
	const auto path = local.secretChatMediaCachePath(id);
	if (path.isEmpty()) {
		return nullptr;
	}
	auto settings = Storage::Cache::Database::Settings();
	settings.clearOnWrongKey = true;
	settings.maxDataSize = Storage::kMaxFileInMemory;
	settings.totalSizeLimit = kMaxSecretMediaCacheSize;
	auto &entry = _secretChatCaches[id];
	entry.path = path;
	entry.generation = ++_nextSecretChatCacheGeneration;
	entry.database = std::make_shared<Storage::Cache::Database>(
		path,
		settings);
	const auto database = entry.database;
	const auto generation = entry.generation;
	const auto weakSession = base::make_weak(_session);
	database->open(std::move(key), [=](Storage::Cache::Error error) {
		if (error.type == Storage::Cache::Error::Type::None) {
			return;
		}
		crl::on_main(weakSession, [this, database, id, generation] {
			const auto current = _secretChatCaches.find(id);
			if (current == _secretChatCaches.cend()
				|| current->second.generation != generation) {
				return;
			}
			_secretChatCaches.erase(current);
			recomputeSecretChatCacheStats();
		});
	});
	const auto chatId = id;
	database->statsOnMain(
	) | rpl::on_next([=](Storage::Cache::details::Stats &&stats) {
		updateSecretChatCacheStats(chatId, std::move(stats));
	}, entry.lifetime);
	return entry.database.get();
}

void Session::updateSecretChatCacheStats(
		SecretChatId id,
		Storage::Cache::details::Stats &&stats) {
	const auto i = _secretChatCaches.find(id);
	if (i == _secretChatCaches.cend()) {
		return;
	}
	i->second.stats = std::move(stats);
	recomputeSecretChatCacheStats();
}

void Session::recomputeSecretChatCacheStats() {
	auto total = Storage::Cache::details::Stats();
	for (const auto &[id, cache] : _secretChatCaches) {
		total.full.count += cache.stats.full.count;
		total.full.totalSize += cache.stats.full.totalSize;
		total.clearing = total.clearing || cache.stats.clearing;
		for (const auto &[tag, summary] : cache.stats.tagged) {
			auto &to = total.tagged[tag];
			to.count += summary.count;
			to.totalSize += summary.totalSize;
		}
	}
	_secretChatCachesStats = std::move(total);
}

auto Session::secretChatMediaCacheStatsOnMain() const
-> rpl::producer<Storage::Cache::details::Stats> {
	return _secretChatCachesStats.value();
}

Storage::Cache::Database *Session::secretChatCacheForFile(uint64 fileId) {
	const auto chat = _session->secretChats().fileSecretChat(fileId);
	return chat ? secretChatCache(*chat) : nullptr;
}

Storage::Cache::Database *Session::cacheFor(
		not_null<const PhotoData*> photo) {
	return photo->isSecret()
		? photo->mediaAccessible() ? secretChatCache(
			photo->secretChatId())
			: nullptr
		: &cache();
}

Storage::Cache::Database *Session::cacheFor(
		not_null<const DocumentData*> document) {
	if (!document->isSecretFile()) {
		return &cache();
	}
	const auto chatId = document->secretChatId();
	return (chatId && document->mediaAccessible()) ? secretChatCache(
		chatId)
		: nullptr;
}

void Session::removeSecretChatMediaCache(
		SecretChatId id,
		const QString &path) {
	const auto i = _secretChatCaches.find(id);
	if (i == _secretChatCaches.cend()) {
		const auto resolved = !path.isEmpty()
			? path
			: _session->local().secretChatMediaCachePath(id);
		if (!resolved.isEmpty()) {
			QDir(resolved).removeRecursively();
		}
		return;
	}
	auto entry = base::take(i->second);
	_secretChatCaches.erase(i);
	recomputeSecretChatCacheStats();
	const auto database = entry.database;
	const auto cachePath = entry.path;
	const auto generation = entry.generation;
	const auto weakSession = base::make_weak(_session);
	database->close();
	database->waitForCleaner(
		[database, cachePath, weakSession, this, id, generation] {
			crl::on_main(
				weakSession,
				[this, database, cachePath, id, generation] {
					const auto current = _secretChatCaches.find(id);
					if (current != _secretChatCaches.cend()
						&& current->second.generation != generation) {
						return;
					}
					QDir(cachePath).removeRecursively();
				});
		});
}

void Session::clearSecretChatMediaCaches() {
	auto &local = _session->local();
	for (const auto id : local.secretChatsIds()) {
		const auto i = _secretChatCaches.find(id);
		if (i != _secretChatCaches.cend()) {
			const auto database = i->second.database;
			const auto cachePath = i->second.path;
			const auto generation = i->second.generation;
			const auto weakSession = base::make_weak(_session);
			database->clear([this, weakSession, id, generation, cachePath](
					Storage::Cache::Error error) {
				if (error.type == Storage::Cache::Error::Type::None) {
					return;
				}
				crl::on_main(weakSession, [this, id, generation, cachePath] {
					LOG(("App Error: secret chat media cache clear failed."));
					const auto current = _secretChatCaches.find(id);
					if (current != _secretChatCaches.cend()
						&& current->second.generation != generation) {
						return;
					}
					removeSecretChatMediaCache(id, cachePath);
				});
			});
			continue;
		}
		const auto path = local.secretChatMediaCachePath(id);
		if (!path.isEmpty() && QDir(path).exists()) {
			QDir(path).removeRecursively();
		}
	}
	auto except = std::vector<QString>();
	except.reserve(_secretChatCaches.size());
	for (const auto &[id, cache] : _secretChatCaches) {
		except.push_back(cache.path);
	}
	local.removeSecretChatMediaCacheDirsExcept(except);
}

void Session::clearSecretChatMediaCaches(uint8 tag) {
	auto clearByTag = [this, tag](
			SecretChatId id,
			Storage::Cache::Database *database) {
		const auto i = _secretChatCaches.find(id);
		if (i == _secretChatCaches.cend()) {
			database->clearByTag(tag);
			return;
		}
		const auto cachePath = i->second.path;
		const auto generation = i->second.generation;
		const auto weakSession = base::make_weak(_session);
		database->clearByTag(
			tag,
			[this, weakSession, id, generation, cachePath](
				Storage::Cache::Error error) {
			if (error.type == Storage::Cache::Error::Type::None) {
				return;
			}
			crl::on_main(weakSession, [this, id, generation, cachePath] {
				LOG(("App Error: secret chat media cache clear failed."));
				const auto current = _secretChatCaches.find(id);
				if (current != _secretChatCaches.cend()
					&& current->second.generation != generation) {
					return;
				}
				removeSecretChatMediaCache(id, cachePath);
			});
		});
	};
	for (const auto id : _session->local().secretChatsIds()) {
		const auto i = _secretChatCaches.find(id);
		if (i != _secretChatCaches.cend()) {
			clearByTag(id, i->second.database.get());
			continue;
		}
		const auto path = _session->local().secretChatMediaCachePath(id);
		if (path.isEmpty() || !QDir(path).exists()) {
			continue;
		}
		if (_session->local().secretChatMediaCacheKey(id).empty()) {
			QDir(path).removeRecursively();
		} else if (const auto database = secretChatCache(id)) {
			clearByTag(id, database);
		}
	}
}

void Session::suggestStartExport(TimeId availableAt) {
	_exportAvailableAt = availableAt;
	suggestStartExport();
}

void Session::clearExportSuggestion() {
	_exportAvailableAt = 0;
	_exportUnlockLifetime.destroy();
	if (_exportSuggestion) {
		_exportSuggestion->closeBox();
	}
}

void Session::suggestStartExport() {
	if (_exportAvailableAt <= 0) {
		return;
	}

	const auto now = base::unixtime::now();
	const auto left = (_exportAvailableAt <= now)
		? 0
		: (_exportAvailableAt - now);
	if (left) {
		base::call_delayed(
			std::min(left + 5, 3600) * crl::time(1000),
			_session,
			[=] { suggestStartExport(); });
	} else if (Core::App().passcodeLocked()) {
		using namespace rpl::mappers;
		_exportUnlockLifetime = Core::App().passcodeLockChanges(
		) | rpl::filter(!_1) | rpl::take(1) | rpl::on_next([=] {
			crl::on_main(_session, [=] { suggestStartExport(); });
		});
	} else if (Core::App().exportManager().inProgress()) {
		Export::View::ClearSuggestStart(&session());
	} else {
		_exportSuggestion = Export::View::SuggestStart(&session());
	}
}

const Passport::SavedCredentials *Session::passportCredentials() const {
	return _passportCredentials ? &_passportCredentials->first : nullptr;
}

void Session::rememberPassportCredentials(
		Passport::SavedCredentials data,
		crl::time rememberFor) {
	Expects(rememberFor > 0);

	static auto generation = 0;
	_passportCredentials = std::make_unique<CredentialsWithGeneration>(
		std::move(data),
		++generation);
	base::call_delayed(rememberFor, _session, [=, check = generation] {
		if (_passportCredentials && _passportCredentials->second == check) {
			forgetPassportCredentials();
		}
	});
}

void Session::forgetPassportCredentials() {
	_passportCredentials = nullptr;
}

void Session::setupMigrationViewer() {
	session().changes().peerUpdates(
		PeerUpdate::Flag::Migration
	) | rpl::map([](const PeerUpdate &update) {
		return update.peer->asChat();
	}) | rpl::filter([=](ChatData *chat) {
		return (chat != nullptr);
	}) | rpl::on_next([=](not_null<ChatData*> chat) {
		const auto channel = chat->migrateTo();
		if (!channel) {
			return;
		}

		chat->clearGroupCall();
		if (const auto from = historyLoaded(chat)) {
			if (const auto to = historyLoaded(channel)) {
				if (to->inChatList() && from->inChatList()) {
					removeChatListEntry(from);
				}
			}
		}
	}, _lifetime);
}

void Session::setupChannelLeavingViewer() {
	session().changes().peerUpdates(
		PeerUpdate::Flag::ChannelAmIn
	) | rpl::map([](const PeerUpdate &update) {
		return update.peer->asChannel();
	}) | rpl::on_next([=](not_null<ChannelData*> channel) {
		if (channel->amParticipant()) {
			channel->clearInvitePeek();
		}
		const auto history = historyLoaded(channel->id);
		if (!history) {
			return;
		} else if (channel->amIn()) {
			history->updateChatListSortPosition();
		} else {
			history->removeJoinedMessage();
			history->updateChatListExistence();
			history->updateChatListSortPosition();
			if (!history->inChatList()) {
				history->clearFolder();
			}
		}
	}, _lifetime);
}

void Session::setupPeerNameViewer() {
	session().changes().realtimeNameUpdates(
	) | rpl::on_next([=](const NameUpdate &update) {
		const auto peer = update.peer;
		if (const auto history = historyLoaded(peer)) {
			history->refreshChatListNameSortKey();
		}
		const auto &oldLetters = update.oldFirstLetters;
		_contactsNoChatsList.peerNameChanged(peer, oldLetters);
		_contactsList.peerNameChanged(peer, oldLetters);
	}, _lifetime);
}

void Session::setupUserIsContactViewer() {
	session().changes().peerUpdates(
		PeerUpdate::Flag::IsContact
	) | rpl::map([](const PeerUpdate &update) {
		return update.peer->asUser();
	}) | rpl::on_next([=](not_null<UserData*> user) {
		const auto i = _contactViews.find(peerToUser(user->id));
		if (i != _contactViews.end()) {
			for (const auto &view : i->second) {
				requestViewResize(view);
			}
		}
		if (!user->isLoaded()) {
			LOG(("API Error: "
				"userIsContactChanged() called for a not loaded user!"));
			return;
		}
		if (user->isContact()) {
			const auto history = this->history(user->id);
			_contactsList.addByName(history);
			if (!history->inChatList()) {
				_contactsNoChatsList.addByName(history);
			}
		} else if (const auto history = historyLoaded(user)) {
			_contactsNoChatsList.remove(history);
			_contactsList.remove(history);
		}
	}, _lifetime);
}

Session::~Session() = default;

template <typename Method>
void Session::enumerateItemViews(
		not_null<const HistoryItem*> item,
		Method method) {
	if (const auto i = _views.find(item); i != _views.end()) {
		for (const auto &view : i->second) {
			method(view);
		}
	}
}

void Session::photoLoadSettingsChanged() {
	for (const auto map : { &_photos, &_secretPhotos }) {
		for (const auto &[id, photo] : *map) {
			photo->automaticLoadSettingsChanged();
		}
	}
}

void Session::documentLoadSettingsChanged() {
	for (const auto map : { &_documents, &_secretDocuments }) {
		for (const auto &[id, document] : *map) {
			document->automaticLoadSettingsChanged();
		}
	}
}

void Session::notifyPhotoLayoutChanged(not_null<const PhotoData*> photo) {
	if (const auto i = _photoItems.find(photo); i != end(_photoItems)) {
		for (const auto &entry : i->second) {
			notifyItemLayoutChange(entry.first);
		}
	}
}

void Session::requestPhotoViewRepaint(not_null<const PhotoData*> photo) {
	const auto i = _photoItems.find(photo);
	if (i != end(_photoItems)) {
		for (const auto &entry : i->second) {
			requestItemRepaint(entry.first);
		}
	}
}

void Session::notifyDocumentLayoutChanged(
		not_null<const DocumentData*> document) {
	const auto i = _documentItems.find(document);
	if (i != end(_documentItems)) {
		for (const auto &item : i->second) {
			notifyItemLayoutChange(item);
		}
	}
	if (const auto items = InlineBots::Layout::documentItems()) {
		if (const auto i = items->find(document); i != items->end()) {
			for (const auto &item : i->second) {
				item->layoutChanged();
			}
		}
	}
}

void Session::requestDocumentViewRepaint(
		not_null<const DocumentData*> document) {
	const auto i = _documentItems.find(document);
	if (i != end(_documentItems)) {
		for (const auto &item : i->second) {
			requestItemRepaint(item);
		}
	}
}

void Session::documentLoadProgress(not_null<DocumentData*> document) {
	requestDocumentViewRepaint(document);
	_documentLoadProgress.fire_copy(document);
}

void Session::documentLoadDone(not_null<DocumentData*> document) {
	notifyDocumentLayoutChanged(document);
	_documentLoadProgress.fire_copy(document);
}

void Session::documentLoadFail(
		not_null<DocumentData*> document,
		bool started) {
	notifyDocumentLayoutChanged(document);
	_documentLoadProgress.fire_copy(document);
}

void Session::photoLoadProgress(not_null<PhotoData*> photo) {
	requestPhotoViewRepaint(photo);
	_photoLoadProgress.fire_copy(photo);
}

void Session::photoLoadDone(not_null<PhotoData*> photo) {
	notifyPhotoLayoutChanged(photo);
	_photoLoadProgress.fire_copy(photo);
}

void Session::photoLoadFail(
		not_null<PhotoData*> photo,
		bool started) {
	notifyPhotoLayoutChanged(photo);
	_photoLoadProgress.fire_copy(photo);
}

void Session::markMediaRead(not_null<const DocumentData*> document) {
	const auto i = _documentItems.find(document);
	if (i != end(_documentItems)) {
		auto items = base::flat_set<not_null<HistoryItem*>>();
		auto secret = std::vector<not_null<HistoryItem*>>();
		items.reserve(i->second.size());
		for (const auto &item : i->second) {
			if (item->history()->peer->isSecretChat()) {
				secret.push_back(item);
			} else if (item->isUnreadMention()
				|| item->isIncomingUnreadMedia()) {
				items.emplace(item);
			}
		}
		_session->api().markContentsRead(items);
		for (const auto &item : secret) {
			SecretChats::OpenTimedMedia(item);
		}
	}
}

void Session::notifyItemLayoutChange(not_null<const HistoryItem*> item) {
	_itemLayoutChanges.fire_copy(item);
	enumerateItemViews(item, [&](not_null<ViewElement*> view) {
		notifyViewLayoutChange(view);
	});
}

rpl::producer<not_null<const HistoryItem*>> Session::itemLayoutChanged() const {
	return _itemLayoutChanges.events();
}

void Session::notifyViewLayoutChange(not_null<const ViewElement*> view) {
	_viewLayoutChanges.fire_copy(view);
}

rpl::producer<not_null<const ViewElement*>> Session::viewLayoutChanged() const {
	return _viewLayoutChanges.events();
}

void Session::notifyNewItemAdded(not_null<HistoryItem*> item) {
	const auto dispatching = _itemNotificationDispatching;
	_itemNotificationDispatching = true;
	_newItemAdded.fire_copy(item);
	_itemNotificationDispatching = dispatching;
}

rpl::producer<not_null<HistoryItem*>> Session::newItemAdded() const {
	return _newItemAdded.events();
}

void Session::notifyGiftUpdate(GiftUpdate &&update) {
	_giftUpdates.fire(std::move(update));
}

rpl::producer<GiftUpdate> Session::giftUpdates() const {
	return _giftUpdates.events();
}

void Session::notifyGiftsUpdate(GiftsUpdate &&update) {
	_giftsUpdates.fire(std::move(update));
}

rpl::producer<GiftsUpdate> Session::giftsUpdates() const {
	return _giftsUpdates.events();
}

void Session::notifyGiftAuctionGot(GiftAuctionGot &&update) {
	_giftAuctionGots.fire(std::move(update));
}

rpl::producer<GiftAuctionGot> Session::giftAuctionGots() const {
	return _giftAuctionGots.events();
}

HistoryItem *Session::changeMessageId(PeerId peerId, MsgId wasId, MsgId nowId) {
	const auto list = messagesListForInsert(peerId);
	const auto i = list->find(wasId);
	if (i == list->end()) {
		return nullptr;
	}
	const auto item = i->second;
	list->erase(i);
	const auto &[j, ok] = list->emplace(nowId, item);

	if (!peerIsChannel(peerId)) {
		if (IsServerMsgId(wasId)) {
			const auto k = _nonChannelMessages.find(wasId);
			Assert(k != end(_nonChannelMessages));
			_nonChannelMessages.erase(k);
		}
		if (IsServerMsgId(nowId)) {
			_nonChannelMessages.emplace(nowId, item);
		}
	}

	Ensures(ok);
	return item;
}

bool Session::queryItemVisibility(
		not_null<HistoryItem*> item,
		const ViewElement *view) const {
	auto result = false;
	_itemVisibilityQueries.fire({ item, &result, view });
	return result;
}

bool Session::queryDocumentVisibility(
		not_null<DocumentData*> document) const {
	const auto i = _documentItems.find(document);
	if (i != end(_documentItems)) {
		for (const auto &item : i->second) {
			if (queryItemVisibility(item)) {
				return true;
			}
		}
	}
	return false;
}


auto Session::itemVisibilityQueries() const
-> rpl::producer<Session::ItemVisibilityQuery> {
	return _itemVisibilityQueries.events();
}

void Session::itemVisibilitiesUpdated() {
	Core::App().downloadManager().itemVisibilitiesUpdated(_session);
	_itemVisibilitiesUpdates.fire({});
}

rpl::producer<> Session::itemVisibilitiesUpdates() const {
	return _itemVisibilitiesUpdates.events();
}

void Session::notifyItemIdChange(IdChange event) {
	const auto item = changeMessageId(
		event.newId.peer,
		event.oldId,
		event.newId.msg);

	_itemIdChanges.fire_copy(event);

	if (item) {
		const auto refreshViewDataId = [](not_null<ViewElement*> view) {
			view->refreshDataId();
		};
		enumerateItemViews(item, refreshViewDataId);
		if (const auto group = groups().find(item)) {
			const auto leader = group->items.front();
			if (leader != item) {
				enumerateItemViews(leader, refreshViewDataId);
			}
		}
	}
}

rpl::producer<Session::IdChange> Session::itemIdChanged() const {
	return _itemIdChanges.events();
}

void Session::requestItemRepaint(not_null<const HistoryItem*> item, QRect r) {
	_itemRepaintRequest.fire_copy(item);
	auto repaintGroupLeader = false;
	auto repaintView = [&](not_null<const ViewElement*> view) {
		if (view->isHiddenByGroup()) {
			repaintGroupLeader = true;
		} else {
			requestViewRepaint(view, r);
		}
	};
	enumerateItemViews(item, repaintView);
	if (repaintGroupLeader) {
		if (const auto group = groups().find(item)) {
			const auto leader = group->items.front();
			if (leader != item) {
				enumerateItemViews(leader, repaintView);
			}
		}
	}
	const auto history = item->history();
	if (history->lastItemDialogsView().dependsOn(item)) {
		history->updateChatListEntry();
	}
	if (const auto topic = item->topic()) {
		if (topic->lastItemDialogsView().dependsOn(item)) {
			topic->updateChatListEntry();
		}
	}
	if (const auto sublist = item->savedSublist()) {
		if (sublist->lastItemDialogsView().dependsOn(item)) {
			sublist->updateChatListEntry();
		}
	}
}

rpl::producer<not_null<const HistoryItem*>> Session::itemRepaintRequest() const {
	return _itemRepaintRequest.events();
}

void Session::requestDrawToReply(DrawToReplyRequest request) {
	_drawToReplyRequests.fire_copy(std::move(request));
}

rpl::producer<DrawToReplyRequest> Session::drawToReplyRequests() const {
	return _drawToReplyRequests.events();
}

void Session::requestViewRepaint(not_null<const ViewElement*> view, QRect r) {
	_viewRepaintRequest.fire_copy({ view, r });
}

rpl::producer<RequestViewRepaint> Session::viewRepaintRequest() const {
	return _viewRepaintRequest.events();
}

void Session::requestItemResize(not_null<const HistoryItem*> item) {
	_itemResizeRequest.fire_copy(item);
	enumerateItemViews(item, [&](not_null<ViewElement*> view) {
		requestViewResize(view);
	});
}

void Session::requestVoiceMessagesResize() {
	for (const auto &[document, items] : _documentItems) {
		if (document->isVoiceMessage()) {
			for (const auto &item : items) {
				requestItemResize(item);
			}
		}
	}
}

rpl::producer<not_null<const HistoryItem*>> Session::itemResizeRequest() const {
	return _itemResizeRequest.events();
}

void Session::requestViewResize(not_null<ViewElement*> view) {
	view->setPendingResize();
	_viewResizeRequest.fire_copy(view);
	notifyViewLayoutChange(view);
}

rpl::producer<not_null<ViewElement*>> Session::viewResizeRequest() const {
	return _viewResizeRequest.events();
}

void Session::notifyViewHeightAdjusted(
		not_null<ViewElement*> view,
		int delta) {
	_viewHeightAdjusted.fire({ view, delta });
}

rpl::producer<Session::ViewHeightAdjusted> Session::viewHeightAdjusted() const {
	return _viewHeightAdjusted.events();
}

void Session::requestItemShowHighlight(not_null<HistoryItem*> item) {
	_itemShowHighlightRequest.fire_copy(item);
}

rpl::producer<not_null<HistoryItem*>> Session::itemShowHighlightRequest() const {
	return _itemShowHighlightRequest.events();
}

void Session::requestItemViewRefresh(not_null<const HistoryItem*> item) {
	if (const auto view = item->mainView()) {
		notifyHistoryChangeDelayed(item->history());
		view->refreshInBlock();
	}
	_itemViewRefreshRequest.fire_copy(item);
}

rpl::producer<not_null<const HistoryItem*>> Session::itemViewRefreshRequest() const {
	return _itemViewRefreshRequest.events();
}

void Session::notifyItemDataChange(not_null<HistoryItem*> item) {
	_itemDataChanges.fire_copy(item);
}

rpl::producer<not_null<HistoryItem*>> Session::itemDataChanges() const {
	return _itemDataChanges.events();
}

void Session::notifyReactionsRemoved(ReactionsRemoved update) {
	_reactionsRemoved.fire(std::move(update));
}

rpl::producer<ReactionsRemoved> Session::reactionsRemoved() const {
	return _reactionsRemoved.events();
}

void Session::requestItemTextRefresh(not_null<HistoryItem*> item) {
	const auto call = [&](not_null<HistoryItem*> item) {
		enumerateItemViews(item, [&](not_null<ViewElement*> view) {
			view->itemTextUpdated();
		});
		requestItemResize(item);
		if (item->textAppearing()) {
			enumerateItemViews(item, [&](not_null<ViewElement*> view) {
				view->skipInactiveTextAppearing();
			});
		}
	};
	if (const auto group = groups().find(item)) {
		call(group->items.front());
	} else {
		call(item);
	}
}

void Session::registerRestricted(
		not_null<const HistoryItem*> item,
		const QString &reason) {
	Expects(item->hasPossibleRestrictions());

	_possiblyRestricted[item].emplace(reason);
}

void Session::registerRestricted(
		not_null<const HistoryItem*> item,
		const std::vector<UnavailableReason> &reasons) {
	Expects(item->hasPossibleRestrictions());

	auto &list = _possiblyRestricted[item];
	if (list.empty()) {
		auto &&simple = reasons
			| ranges::views::transform(&UnavailableReason::reason);
		list = { begin(simple), end(simple) };
	} else {
		for (const auto &reason : reasons) {
			list.emplace(reason.reason);
		}
	}
}

void Session::registerHighlightProcess(
		uint64 processId,
		not_null<HistoryItem*> item) {
	Expects(item->inHighlightProcess());

	const auto &[i, ok] = _highlightings.emplace(processId, item);

	Ensures(ok);
}

void Session::highlightProcessDone(uint64 processId) {
	if (const auto done = _highlightings.take(processId)) {
		for (const auto &[id, item] : _highlightings) {
			if (item == *done) {
				return;
			}
		}
		(*done)->highlightProcessDone();
	}
}

void Session::requestUnreadReactionsAnimation(not_null<HistoryItem*> item) {
	enumerateItemViews(item, [&](not_null<ViewElement*> view) {
		view->animateUnreadReactions();
	});
}

rpl::producer<not_null<const HistoryItem*>> Session::itemRemoved() const {
	return _itemRemoved.events();
}

rpl::producer<not_null<const HistoryItem*>> Session::itemRemoved(
		FullMsgId itemId) const {
	return itemRemoved(
	) | rpl::filter([=](not_null<const HistoryItem*> item) {
		return (itemId == item->fullId());
	});
}

bool Session::itemNotificationDispatching() const {
	return _itemNotificationDispatching;
}

rpl::producer<> Session::sessionDataAboutToBeCleared() const {
	return _sessionDataAboutToBeCleared.events();
}

void Session::notifyItemsAboutToBeDestroyed(
		const std::vector<not_null<HistoryItem*>> &items) {
	schedulePhotoCacheClear(items);
	_itemsAboutToBeDestroyed.fire_copy(items);
}

void Session::schedulePhotoCacheClear(
		const std::vector<not_null<HistoryItem*>> &items) {
	const auto schedule = [&](PhotoData *photo) {
		if (photo) {
			_photosScheduledForCacheClear.emplace(photo);
		}
	};
	const auto scheduleMedia = [&](const Media *media) {
		if (media
			&& !media->sharedMediaTypes().test(
				Storage::SharedMediaType::ChatPhoto)) {
			EnumerateStaticMediaPhotos(media, schedule);
		}
	};
	for (const auto &item : items) {
		scheduleMedia(item->media());
		scheduleMedia(item->savedMedia());
		scheduleMedia(_session->ephemeralMessages().anchoredMedia(item));
	}
	if (!_photosScheduledForCacheClear.empty()) {
		_clearPhotoCacheDelayed.call();
	}
}

void Session::destroyMessagesWithCacheCleanup(
		const std::vector<not_null<HistoryItem*>> &items) {
	if (items.empty()) {
		return;
	}
	auto ids = std::vector<FullMsgId>();
	ids.reserve(items.size());
	for (const auto &item : items) {
		ids.push_back(item->fullId());
	}
	notifyItemsAboutToBeDestroyed(items);
	for (auto i = size_t(0); i != items.size(); ++i) {
		if (message(ids[i]) == items[i]) {
			items[i]->destroy();
		}
	}
}

void Session::destroyMessageWithCacheCleanup(
		not_null<HistoryItem*> item) {
	destroyMessagesWithCacheCleanup({ item });
}

void Session::scheduleItemPhotoCacheClear(
		not_null<HistoryItem*> item) {
	schedulePhotoCacheClear({ item });
}

bool Session::photoHasItemReferences(
		not_null<const PhotoData*> photo) const {
	return _photoItems.contains(photo);
}

void Session::clearPhotoCache(not_null<PhotoData*> photo) {
	if (!photo->hasVideo()) {
		photo->clearLocalCache();
	}
}

void Session::clearScheduledPhotoCache() {
	for (const auto photo : base::take(_photosScheduledForCacheClear)) {
		if (!photoHasItemReferences(photo)) {
			clearPhotoCache(photo);
		}
	}
}

auto Session::itemsAboutToBeDestroyed() const
-> rpl::producer<std::vector<not_null<HistoryItem*>>> {
	return _itemsAboutToBeDestroyed.events();
}

void Session::notifyViewAboutToBeRemoved(
		not_null<const ViewElement*> view,
		ViewRemovalReason reason) {
	_viewAboutToBeRemoved.fire({ view, reason });
}

rpl::producer<ViewRemoval> Session::viewAboutToBeRemoved() const {
	return _viewAboutToBeRemoved.events();
}

void Session::notifyViewRemoved(not_null<const ViewElement*> view) {
	_viewRemoved.fire_copy(view);
}

rpl::producer<not_null<const ViewElement*>> Session::viewRemoved() const {
	return _viewRemoved.events();
}

void Session::notifyViewPaidReactionSent(not_null<const ViewElement*> view) {
	_viewPaidReactionSent.fire_copy(view);
}

rpl::producer<not_null<const ViewElement*>> Session::viewPaidReactionSent() const {
	return _viewPaidReactionSent.events();
}

void Session::notifyCallPaidReactionSent(not_null<Calls::GroupCall*> call) {
	_callPaidReactionSent.fire_copy(call);
}

rpl::producer<not_null<Calls::GroupCall*>> Session::callPaidReactionSent() const {
	return _callPaidReactionSent.events();
}

void Session::notifyHistoryUnloaded(not_null<const History*> history) {
	_historyUnloaded.fire_copy(history);
}

rpl::producer<not_null<const History*>> Session::historyUnloaded() const {
	return _historyUnloaded.events();
}

void Session::notifyHistoryCleared(not_null<const History*> history) {
	_historyCleared.fire_copy(history);
}

rpl::producer<not_null<const History*>> Session::historyCleared() const {
	return _historyCleared.events();
}

void Session::notifyHistoryAccessLost(not_null<History*> history) {
	_historyAccessLost.fire_copy(history);
}

rpl::producer<not_null<History*>> Session::historyAccessLost() const {
	return _historyAccessLost.events();
}

void Session::notifyHistoryChangeDelayed(not_null<History*> history) {
	history->setHasPendingResizedItems();
	_historiesChanged.insert(history);
}

rpl::producer<not_null<History*>> Session::historyChanged() const {
	return _historyChanged.events();
}

void Session::sendHistoryChangeNotifications() {
	for (const auto &history : base::take(_historiesChanged)) {
		_historyChanged.fire_copy(history);
	}
}

void Session::notifyPinnedDialogsOrderUpdated() {
	_pinnedDialogsOrderUpdated.fire({});
}

rpl::producer<> Session::pinnedDialogsOrderUpdated() const {
	return _pinnedDialogsOrderUpdated.events();
}

void Session::nextForUpgradeGiftInvalidate(not_null<PeerData*> owner) {
	_nextForUpgradeGifts.remove(owner);
}

void Session::nextForUpgradeGiftRequest(
		not_null<PeerData*> owner,
		Fn<void(std::optional<Data::SavedStarGift>)> done) {
	auto &entry = _nextForUpgradeGifts[owner];
	if (entry.requestId) {
		entry.done = std::move(done);
		return;
	} else if (crl::now() - entry.received < kNextForUpgradeGiftTimeout) {
		done(entry.gift);
		return;
	}
	entry.done = std::move(done);

	const auto finishWith = [=](std::optional<Data::SavedStarGift> gift) {
		auto &entry = _nextForUpgradeGifts[owner];
		entry.requestId = 0;
		entry.gift = std::move(gift);
		entry.received = crl::now();
		base::take(entry.done)(entry.gift);
	};
	using Flag = MTPpayments_GetSavedStarGifts::Flag;
	entry.requestId = _session->api().request(
		MTPpayments_GetSavedStarGifts(
			MTP_flags(Flag::f_exclude_unique
				| Flag::f_exclude_unlimited
				| Flag::f_exclude_unupgradable),
			owner->input(),
			MTPint(), // collection_id
			MTP_string(), // offset
			MTP_int(1)) // limit
	).done([=](const MTPpayments_SavedStarGifts &result) {
		const auto &data = result.data();
		processUsers(data.vusers());
		processChats(data.vchats());
		const auto &list = data.vgifts().v;
		if (list.empty()) {
			finishWith(std::nullopt);
		} else if (auto parsed = Api::FromTL(owner, list[0])) {
			finishWith(std::move(*parsed));
		} else {
			finishWith(std::nullopt);
		}
	}).fail([=](const MTP::Error &error) {
		finishWith(std::nullopt);
	}).send();
}

Session::CreditsSubsRebuilderPtr Session::createCreditsSubsRebuilder() {
	if (auto result = activeCreditsSubsRebuilder()) {
		return result;
	}
	auto result = std::make_shared<CreditsSubsRebuilder>();
	_creditsSubsRebuilder = result;
	return result;
}

Session::CreditsSubsRebuilderPtr Session::activeCreditsSubsRebuilder() const {
	return _creditsSubsRebuilder.lock();
}

void Session::registerHeavyViewPart(not_null<ViewElement*> view) {
	_heavyViewParts.emplace(view);
}

void Session::unregisterHeavyViewPart(not_null<ViewElement*> view) {
	_heavyViewParts.remove(view);
}

void Session::unloadHeavyViewParts(
		not_null<HistoryView::ElementDelegate*> delegate) {
	if (_heavyViewParts.empty()) {
		return;
	}
	const auto remove = ranges::count(
		_heavyViewParts,
		delegate,
		[](not_null<ViewElement*> element) { return element->delegate(); });
	if (remove == _heavyViewParts.size()) {
		for (const auto &view : base::take(_heavyViewParts)) {
			view->unloadHeavyPart();
		}
	} else {
		auto remove = std::vector<not_null<ViewElement*>>();
		for (const auto &view : _heavyViewParts) {
			if (view->delegate() == delegate) {
				remove.push_back(view);
			}
		}
		for (const auto &view : remove) {
			view->unloadHeavyPart();
		}
	}
}

void Session::unloadHeavyViewParts(
		HistoryView::ElementDelegate *delegate,
		HistoryView::ElementDelegate *textLayoutsDelegate,
		int visibleTop,
		int visibleBottom) {
	if (_heavyViewParts.empty()) {
		return;
	}
	const auto height = visibleBottom - visibleTop;
	const auto from = visibleTop - kUnloadHeavyPartsPages * height;
	const auto till = visibleBottom + kUnloadHeavyPartsPages * height;
	auto remove = std::vector<not_null<ViewElement*>>();
	auto removeTextLayouts = std::vector<not_null<ViewElement*>>();
	for (const auto &view : _heavyViewParts) {
		const auto viewDelegate = view->delegate().get();
		if (viewDelegate == delegate) {
			if (!viewDelegate->elementIntersectsRange(view, from, till)) {
				remove.push_back(view);
			}
		} else if (viewDelegate == textLayoutsDelegate
			&& view->hasTextLayout()
			&& !viewDelegate->elementIntersectsRange(view, from, till)) {
			removeTextLayouts.push_back(view);
		}
	}
	for (const auto &view : removeTextLayouts) {
		view->unloadTextLayout();
	}
	for (const auto &view : remove) {
		view->unloadHeavyPart();
	}
}

void Session::registerShownSpoiler(not_null<ViewElement*> view) {
	_shownSpoilers.emplace(view);
}

void Session::hideShownSpoilers() {
	for (const auto &view : base::take(_shownSpoilers)) {
		view->hideSpoilers();
		requestViewRepaint(view);
	}
}

void Session::removeMegagroupParticipant(
		not_null<ChannelData*> channel,
		not_null<UserData*> user) {
	_megagroupParticipantRemoved.fire({ channel, user });
}

auto Session::megagroupParticipantRemoved() const
-> rpl::producer<MegagroupParticipant> {
	return _megagroupParticipantRemoved.events();
}

rpl::producer<not_null<UserData*>> Session::megagroupParticipantRemoved(
		not_null<ChannelData*> channel) const {
	return megagroupParticipantRemoved(
	) | rpl::filter([channel](auto updateChannel, auto user) {
		return (updateChannel == channel);
	}) | rpl::map([](auto updateChannel, auto user) {
		return user;
	});
}

void Session::addNewMegagroupParticipant(
		not_null<ChannelData*> channel,
		not_null<UserData*> user) {
	_megagroupParticipantAdded.fire({ channel, user });
}

auto Session::megagroupParticipantAdded() const
-> rpl::producer<MegagroupParticipant> {
	return _megagroupParticipantAdded.events();
}

rpl::producer<not_null<UserData*>> Session::megagroupParticipantAdded(
		not_null<ChannelData*> channel) const {
	return megagroupParticipantAdded(
	) | rpl::filter([channel](auto updateChannel, auto user) {
		return (updateChannel == channel);
	}) | rpl::map([](auto updateChannel, auto user) {
		return user;
	});
}

HistoryItemsList Session::idsToItems(
		const MessageIdsList &ids) const {
	return ranges::views::all(
		ids
	) | ranges::views::transform([&](const FullMsgId &fullId) {
		return message(fullId);
	}) | ranges::views::filter([](HistoryItem *item) {
		return item != nullptr;
	}) | ranges::views::transform([](HistoryItem *item) {
		return not_null<HistoryItem*>(item);
	}) | ranges::to_vector;
}

MessageIdsList Session::itemsToIds(
		const HistoryItemsList &items) const {
	return ranges::views::all(
		items
	) | ranges::views::transform([](not_null<HistoryItem*> item) {
		return item->fullId();
	}) | ranges::to_vector;
}

MessageIdsList Session::itemOrItsGroup(not_null<HistoryItem*> item) const {
	if (const auto group = groups().find(item)) {
		return itemsToIds(group->items);
	}
	return { 1, item->fullId() };
}

void Session::setChatPinned(
		Dialogs::Key key,
		FilterId filterId,
		bool pinned) {
	Expects(key.entry()->folderKnown());

	const auto list = (filterId
		? chatsFilters().chatsList(filterId)
		: chatsListFor(key.entry()))->pinned();
	list->setPinned(key, pinned);
	notifyPinnedDialogsOrderUpdated();
}

void Session::setPinnedFromEntryList(Dialogs::Key key, bool pinned) {
	Expects(key.entry()->folderKnown());

	const auto list = chatsListFor(key.entry())->pinned();
	if (pinned) {
		list->addPinned(key);
	} else {
		list->setPinned(key, false);
	}
}

void Session::applyPinnedChats(
		Data::Folder *folder,
		const QVector<MTPDialogPeer> &list) {
	for (const auto &peer : list) {
		peer.match([&](const MTPDdialogPeer &data) {
			const auto history = this->history(peerFromMTP(data.vpeer()));
			if (folder) {
				history->setFolder(folder);
			} else {
				history->clearFolder();
			}
		}, [&](const MTPDdialogPeerFolder &data) {
			if (folder) {
				LOG(("API Error: Nested folders detected."));
			}
		}, [&](const MTPDdialogPeerCommunity &data) {
			const auto channelId = ChannelId(data.vcommunity_id().v);
			if (const auto channel = channelLoaded(channelId)) {
				this->history(channel)->clearFolder();
			}
		});
	}
	chatsList(folder)->pinned()->applyList(this, list);
	notifyPinnedDialogsOrderUpdated();
}

void Session::applyPinnedTopics(
		not_null<Data::Forum*> forum,
		const QVector<MTPint> &list) {
	forum->topicsList()->pinned()->applyList(forum, list);
	notifyPinnedDialogsOrderUpdated();
}

void Session::applyDialogs(
		Data::Folder *requestFolder,
		const QVector<MTPMessage> &messages,
		const QVector<MTPDialog> &dialogs,
		std::optional<int> count) {
	processMessages(messages, NewMessageType::Last);
	for (const auto &dialog : dialogs) {
		dialog.match([&](const auto &data) {
			applyDialog(requestFolder, data);
		});
	}
	if (requestFolder && count) {
		requestFolder->chatsList()->setCloudListSize(*count);
	}
}

void Session::applyDialog(
		Data::Folder *requestFolder,
		const MTPDdialog &data) {
	const auto peerId = peerFromMTP(data.vpeer());
	if (!peerId) {
		return;
	}

	const auto history = this->history(peerId);
	history->applyDialog(requestFolder, data);
	setPinnedFromEntryList(history, data.is_pinned());

	if (const auto from = history->peer->migrateFrom()) {
		if (const auto historyFrom = historyLoaded(from)) {
			removeChatListEntry(historyFrom);
		}
	} else if (const auto to = history->peer->migrateTo()) {
		if (to->amIn()) {
			removeChatListEntry(history);
		}
	}
}

void Session::applyDialog(
		Data::Folder *requestFolder,
		const MTPDdialogFolder &data) {
	if (requestFolder) {
		LOG(("API Error: requestFolder != nullptr for dialogFolder."));
	}
	const auto folder = processFolder(data.vfolder());
	folder->applyDialog(data);
	setPinnedFromEntryList(folder, data.is_pinned());
}

void Session::applyDialog(
		Data::Folder *requestFolder,
		const MTPDdialogCommunity &data) {
	const auto channelId = ChannelId(data.vcommunity_id().v);
	const auto channel = channelLoaded(channelId);
	if (!channel || !channel->isCommunity()) {
		if (data.is_pinned()) {
			_pinnedCommunitiesNotLoaded.emplace(channelId);
		}
		return;
	}
	_pinnedCommunitiesNotLoaded.remove(channelId);
	const auto history = this->history(channel);
	notifySettings().apply(
		peerFromChannel(channelId),
		data.vnotify_settings());
	channel->ensuredCommunityInfo()->ensureRowInChatList();
	setPinnedFromEntryList(history, data.is_pinned());
}

void Session::checkPinnedCommunityLoaded(not_null<ChannelData*> channel) {
	if (!_pinnedCommunitiesNotLoaded.remove(peerToChannel(channel->id))) {
		return;
	}
	session().api().reloadPinnedDialogs();
}

bool Session::pinnedCanPin(not_null<Dialogs::Entry*> entry) const {
	if ([[maybe_unused]] const auto sublist = entry->asSublist()) {
		if (sublist->parentChat()) {
			return false;
		}
		const auto saved = &savedMessages();
		return pinnedChatsOrder(saved).size() < pinnedChatsLimit(saved);
	} else if (const auto topic = entry->asTopic()) {
		const auto forum = topic->forum();
		return pinnedChatsOrder(forum).size() < pinnedChatsLimit(forum);
	} else {
		const auto folder = entry->folder();
		return pinnedChatsOrder(folder).size() < pinnedChatsLimit(folder);
	}
}

bool Session::pinnedCanPin(
		FilterId filterId,
		not_null<History*> history) const {
	Expects(filterId != 0);

	const auto &list = chatsFilters().list();
	const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
	return (i == end(list))
		|| (i->always().contains(history))
		|| (i->always().size() < pinnedChatsLimit(filterId));
}

int Session::pinnedChatsLimit(Data::Folder *folder) const {
	const auto limits = Data::PremiumLimits(_session);
	return folder
		? limits.dialogsFolderPinnedCurrent()
		: limits.dialogsPinnedCurrent();
}

int Session::pinnedChatsLimit(FilterId filterId) const {
	const auto limits = Data::PremiumLimits(_session);
	return limits.dialogFiltersChatsCurrent();
}

int Session::pinnedChatsLimit(not_null<Data::Forum*> forum) const {
	const auto limits = Data::PremiumLimits(_session);
	return limits.topicsPinnedCurrent();
}

int Session::pinnedChatsLimit(not_null<Data::SavedMessages*> saved) const {
	if (saved->parentChat()) {
		return 0;
	}
	const auto limits = Data::PremiumLimits(_session);
	return limits.savedSublistsPinnedCurrent();
}

rpl::producer<int> Session::maxPinnedChatsLimitValue(
		Data::Folder *folder) const {
	// Premium limit from appconfig.
	// We always use premium limit in the MainList limit producer,
	// because it slices the list to that limit. We don't want to slice
	// premium-ly added chats from the pinned list because of sync issues.
	return _session->appConfig().value(
	) | rpl::map([folder, limits = Data::PremiumLimits(_session)] {
		return folder
			? limits.dialogsFolderPinnedPremium()
			: limits.dialogsPinnedPremium();
	});
}

rpl::producer<int> Session::maxPinnedChatsLimitValue(
		FilterId filterId) const {
	// Premium limit from appconfig.
	// We always use premium limit in the MainList limit producer,
	// because it slices the list to that limit. We don't want to slice
	// premium-ly added chats from the pinned list because of sync issues.
	return _session->appConfig().value(
	) | rpl::map([limits = Data::PremiumLimits(_session)] {
		return limits.dialogFiltersChatsPremium();
	});
}

rpl::producer<int> Session::maxPinnedChatsLimitValue(
		not_null<Data::Forum*> forum) const {
	return _session->appConfig().value(
	) | rpl::map([limits = Data::PremiumLimits(_session)] {
		return limits.topicsPinnedCurrent();
	});
}

rpl::producer<int> Session::maxPinnedChatsLimitValue(
		not_null<SavedMessages*> saved) const {
	if (saved->parentChat()) {
		return rpl::single(0);
	}
	// Premium limit from appconfig.
	// We always use premium limit in the MainList limit producer,
	// because it slices the list to that limit. We don't want to slice
	// premium-ly added chats from the pinned list because of sync issues.
	return _session->appConfig().value(
	) | rpl::map([limits = Data::PremiumLimits(_session)] {
		return limits.savedSublistsPinnedPremium();
	});
}

int Session::groupFreeTranscribeLevel() const {
	return _groupFreeTranscribeLevel.current();
}

const std::vector<Dialogs::Key> &Session::pinnedChatsOrder(
		Data::Folder *folder) const {
	return chatsList(folder)->pinned()->order();
}

const std::vector<Dialogs::Key> &Session::pinnedChatsOrder(
		FilterId filterId) const {
	return chatsFilters().chatsList(filterId)->pinned()->order();
}

const std::vector<Dialogs::Key> &Session::pinnedChatsOrder(
		not_null<Data::Forum*> forum) const {
	return forum->topicsList()->pinned()->order();
}

const std::vector<Dialogs::Key> &Session::pinnedChatsOrder(
		not_null<Data::SavedMessages*> saved) const {
	return saved->chatsList()->pinned()->order();
}

void Session::clearPinnedChats(Data::Folder *folder) {
	if (!folder) {
		_pinnedCommunitiesNotLoaded.clear();
	}
	chatsList(folder)->pinned()->clear();
}

void Session::reorderTwoPinnedChats(
		FilterId filterId,
		Dialogs::Key key1,
		Dialogs::Key key2) {
	Expects(key1.entry()->folderKnown() && key2.entry()->folderKnown());
	Expects(filterId || (key1.entry()->folder() == key2.entry()->folder()));

	const auto topic = key1.topic();
	const auto list = topic
		? topic->forum()->topicsList()
		: filterId
		? chatsFilters().chatsList(filterId)
		: chatsListFor(key1.entry());
	list->pinned()->reorder(key1, key2);
	notifyPinnedDialogsOrderUpdated();
}

bool Session::updateExistingMessage(const MTPDmessage &data) {
	const auto peer = peerFromMTP(data.vpeer_id());
	const auto existing = message(peer, data.vid().v);
	if (!existing) {
		return false;
	}
	existing->applySentMessage(data);
	const auto result = (existing->mainView() != nullptr);
	if (result) {
		stickers().checkSavedGif(existing);
	}
	session().changes().messageUpdated(
		existing,
		Data::MessageUpdate::Flag::NewMaybeAdded);
	return result;
}

void Session::updateEditedMessage(const MTPMessage &data) {
	const auto existing = data.match([](const MTPDmessageEmpty &)
			-> HistoryItem* {
		return nullptr;
	}, [&](const auto &data) {
		return message(peerFromMTP(data.vpeer_id()), data.vid().v);
	});
	if (!existing) {
		Reactions::CheckUnknownForUnread(this, data);
		return;
	}
	if (existing->isLocalUpdateMedia() && data.type() == mtpc_message) {
		updateExistingMessage(data.c_message());
	}
	data.match([](const MTPDmessageEmpty &) {
	}, [&](const MTPDmessageService &data) {
		existing->applyEdition(data);
	}, [&](const auto &data) {
		existing->applyEdition(HistoryMessageEdition(_session, data));
	});
}

void Session::processMessages(
		const QVector<MTPMessage> &data,
		NewMessageType type) {
	auto indices = base::flat_map<uint64, int>();
	for (int i = 0, l = data.size(); i != l; ++i) {
		const auto &message = data[i];
		if (message.type() == mtpc_message) {
			const auto &data = message.c_message();
			// new message, index my forwarded messages to links overview
			if ((type == NewMessageType::Unread)
				&& updateExistingMessage(data)) {
				continue;
			}
		}
		const auto id = IdFromMessage(message); // Only 32 bit values here.
		indices.emplace((uint64(uint32(id.bare)) << 32) | uint64(i), i);
	}
	for (const auto &[position, index] : indices) {
		addNewMessage(
			data[index],
			MessageFlags(),
			type);
	}
}

void Session::processMessages(
		const MTPVector<MTPMessage> &data,
		NewMessageType type) {
	processMessages(data.v, type);
}

void Session::processExistingMessages(
		ChannelData *channel,
		const MTPmessages_Messages &data) {
	data.match([&](const MTPDmessages_messagesNotModified&) {
		LOG(("API Error: received messages.messagesNotModified!"));
	}, [&](const auto &data) {
		processUsers(data.vusers());
		processChats(data.vchats());
		processMessages(data.vmessages(), NewMessageType::Existing);
	});
	data.match([&](const MTPDmessages_channelMessages &data) {
		if (channel) {
			channel->ptsReceived(data.vpts().v);
		} else {
			LOG(("App Error: received messages.channelMessages!"));
		}
	}, [](const auto &) {});
	data.match([&](const MTPDmessages_messagesNotModified&) {
	}, [&](const auto &data) {
		if (channel) {
			channel->processTopics(data.vtopics());
		}
	});
}

const Session::Messages *Session::messagesList(PeerId peerId) const {
	const auto i = _messages.find(peerId);
	return (i != end(_messages)) ? &i->second : nullptr;
}

auto Session::messagesListForInsert(PeerId peerId)
-> not_null<Messages*> {
	return &_messages[peerId];
}

void Session::registerMessage(not_null<HistoryItem*> item) {
	const auto peerId = item->history()->peer->id;
	const auto list = messagesListForInsert(peerId);
	const auto itemId = item->id;
	const auto i = list->find(itemId);
	if (i != list->end()) {
		LOG(("App Error: Trying to re-registerMessage()."));
		i->second->destroy();
	}
	list->emplace(itemId, item);

	if (!peerIsChannel(peerId) && IsServerMsgId(itemId)) {
		_nonChannelMessages.emplace(itemId, item);
	}
}

void Session::registerMessageTTL(TimeId when, not_null<HistoryItem*> item) {
	Expects(when > 0);

	auto &list = _ttlMessages[when];
	list.emplace(item);

	const auto nearest = _ttlMessages.begin()->first;
	if (nearest < when && _ttlCheckTimer.isActive()) {
		return;
	}
	scheduleNextTTLs();
}

void Session::scheduleNextTTLs() {
	if (_ttlMessages.empty()) {
		return;
	}
	const auto nearest = _ttlMessages.begin()->first;
	const auto now = base::unixtime::now();

	// Set timer not more than for 24 hours.
	//
	// In 64-bit and floored at zero: after the OS corrects a badly wrong
	// clock unixtime::now() can come back wrapped, and the int32 subtraction
	// then overflows into a negative interval, which base::Timer asserts on.
	const auto maxTimeout = crl::time(86400);
	const auto delay = crl::time(nearest) - crl::time(now);
	const auto timeout = std::min(std::max(delay, crl::time(0)), maxTimeout);
	_ttlCheckTimer.callOnce(timeout * crl::time(1000));
}

void Session::unregisterMessageTTL(
		TimeId when,
		not_null<HistoryItem*> item) {
	Expects(when > 0);

	const auto i = _ttlMessages.find(when);
	if (i == end(_ttlMessages)) {
		return;
	}
	auto &list = i->second;
	list.erase(item);
	if (list.empty()) {
		_ttlMessages.erase(i);
	}
}

void Session::checkTTLs() {
	_ttlCheckTimer.cancel();
	const auto now = base::unixtime::now();
	auto expired = std::vector<not_null<HistoryItem*>>();
	for (const auto &[when, items] : _ttlMessages) {
		if (when > now) {
			break;
		}
		expired.insert(expired.end(), items.begin(), items.end());
	}
	if (!expired.empty()) {
		notifyItemsAboutToBeDestroyed(expired);
		for (const auto &item : expired) {
			item->destroy();
		}
		sendHistoryChangeNotifications();
	}
	scheduleNextTTLs();
}

void Session::registerMediaDestroy(
		TimeId when,
		not_null<HistoryItem*> item) {
	Expects(when > 0);

	auto &list = _mediaDestroyMessages[when];
	list.emplace(item);

	const auto nearest = _mediaDestroyMessages.begin()->first;
	if (nearest < when && _mediaDestroyCheckTimer.isActive()) {
		return;
	}
	scheduleNextMediaDestroys();
}

void Session::scheduleNextMediaDestroys() {
	if (_mediaDestroyMessages.empty()) {
		return;
	}
	const auto nearest = _mediaDestroyMessages.begin()->first;
	const auto now = base::unixtime::now();

	// Set timer not more than for 24 hours.
	constexpr auto maxTimeout = crl::time(86400);
	const auto delay = crl::time(nearest) - crl::time(now);
	const auto timeout = std::min(
		std::max(
		delay,
		crl::time(
		0)),
		maxTimeout);
	_mediaDestroyCheckTimer.callOnce(timeout * crl::time(1000));
}

void Session::unregisterMediaDestroy(
		TimeId when,
		not_null<HistoryItem*> item) {
	Expects(when > 0);

	const auto i = _mediaDestroyMessages.find(when);
	if (i == end(_mediaDestroyMessages)) {
		return;
	}
	auto &list = i->second;
	list.erase(item);
	if (list.empty()) {
		_mediaDestroyMessages.erase(i);
	}
}

void Session::checkMediaDestroys() {
	_mediaDestroyCheckTimer.cancel();
	const auto now = base::unixtime::now();
	auto expired = std::vector<not_null<HistoryItem*>>();
	for (auto i = begin(_mediaDestroyMessages)
		; i != end(_mediaDestroyMessages);) {
		if (i->first > now) {
			break;
		}
		expired.insert(expired.end(), i->second.begin(), i->second.end());
		i = _mediaDestroyMessages.erase(i);
	}
	for (const auto &item : expired) {
		item->clearMediaAsExpired();
	}
	scheduleNextMediaDestroys();
}

void Session::registerFormattedDateUpdate(
		TimeId when,
		not_null<HistoryView::Element*> view) {
	auto &list = _formattedDateUpdates[when];
	const auto already = ranges::any_of(list, [&](const auto &weak) {
		return (weak.get() == view.get());
	});
	if (already) {
		return;
	}
	list.push_back(base::make_weak(view.get()));
	const auto nearest = _formattedDateUpdates.begin()->first;
	if (nearest < when && _formattedDateTimer.isActive()) {
		return;
	}
	scheduleNextFormattedDateUpdate();
}

void Session::scheduleNextFormattedDateUpdate() {
	if (_formattedDateUpdates.empty()) {
		return;
	}
	const auto nearest = _formattedDateUpdates.begin()->first;
	const auto now = base::unixtime::now();
	const auto maxTimeout = crl::time(86400);
	const auto delay = crl::time(nearest) - crl::time(now);
	const auto timeout = std::min(
		std::max(delay, crl::time(0)),
		maxTimeout);
	_formattedDateTimer.callOnce(timeout * crl::time(1000));
}

void Session::checkFormattedDateUpdates() {
	_formattedDateTimer.cancel();
	const auto now = base::unixtime::now();
	auto expired = std::vector<base::weak_ptr<HistoryView::Element>>();
	while (!_formattedDateUpdates.empty()
		&& _formattedDateUpdates.begin()->first <= now) {
		auto &list = _formattedDateUpdates.begin()->second;
		expired.insert(expired.end(), list.begin(), list.end());
		_formattedDateUpdates.erase(_formattedDateUpdates.begin());
	}
	for (const auto &weak : expired) {
		if (const auto strong = weak.get()) {
			requestItemTextRefresh(strong->data());
		}
	}
	scheduleNextFormattedDateUpdate();
}

void Session::processMessagesDeleted(
		PeerId peerId,
		const QVector<MTPint> &data) {
	Tgw::ClearMessagesStorage(_session, peerId, data);
	const auto list = messagesList(peerId);
	const auto affected = historyLoaded(peerId);
	if (!list && !affected) {
		return;
	}

	auto toDestroy = std::vector<not_null<HistoryItem*>>();
	auto historiesToCheck = base::flat_set<not_null<History*>>();
	for (const auto &messageId : data) {
		const auto i = list ? list->find(messageId.v) : Messages::iterator();
		if (list && i != list->end()) {
			const auto history = i->second->history();
			history->rememberDeletedMessage(messageId.v);
			toDestroy.push_back(i->second);
			historiesToCheck.emplace(history);
		} else if (affected) {
			affected->unknownMessageDeleted(messageId.v);
		}
	}
	if (!toDestroy.empty()) {
		notifyItemsAboutToBeDestroyed(toDestroy);
		for (const auto &item : toDestroy) {
			item->destroy();
		}
	}
	for (const auto &history : historiesToCheck) {
		if (!history->chatListMessageKnown()) {
			history->requestChatListMessage();
		}
	}
}

void Session::processNonChannelMessagesDeleted(const QVector<MTPint> &data) {
	Tgw::ClearNonChannelStorage(_session, data);
	auto toDestroy = std::vector<not_null<HistoryItem*>>();
	auto historiesToCheck = base::flat_set<not_null<History*>>();
	for (const auto &messageId : data) {
		if (const auto item = nonChannelMessage(messageId.v)) {
			const auto history = item->history();
			toDestroy.push_back(item);
			historiesToCheck.emplace(history);
		}
	}
	if (!toDestroy.empty()) {
		notifyItemsAboutToBeDestroyed(toDestroy);
		for (const auto &item : toDestroy) {
			item->destroy();
		}
	}
	for (const auto &history : historiesToCheck) {
		if (!history->chatListMessageKnown()) {
			history->requestChatListMessage();
		}
	}
}

void Session::removeDependencyMessage(not_null<HistoryItem*> item) {
	const auto i = _dependentMessages.find(item);
	if (i != end(_dependentMessages)) {
		const auto items = std::move(i->second);
		_dependentMessages.erase(i);

		for (const auto &dependent : items) {
			dependent->dependencyItemRemoved(item);
		}
	}
	if (item->groupId()) {
		if (const auto group = groups().find(item)) {
			for (const auto &groupedItem : group->items) {
				updateDependentMessages(groupedItem);
			}
		}
	}
}

void Session::unregisterMessage(not_null<HistoryItem*> item) {
	const auto peerId = item->history()->peer->id;
	const auto itemId = item->id;
	const auto dispatching = _itemNotificationDispatching;
	_itemNotificationDispatching = true;
	_itemRemoved.fire_copy(item);
	_itemNotificationDispatching = dispatching;
	session().changes().messageUpdated(
		item,
		Data::MessageUpdate::Flag::Destroyed);
	groups().unregisterMessage(item);
	removeDependencyMessage(item);
	for (auto i = begin(_highlightings); i != end(_highlightings);) {
		if (i->second == item) {
			i = _highlightings.erase(i);
		} else {
			++i;
		}
	}
	messagesListForInsert(peerId)->erase(itemId);

	if (!peerIsChannel(peerId) && IsServerMsgId(itemId)) {
		_nonChannelMessages.erase(itemId);
	}
	if (item->hasPossibleRestrictions()) {
		_possiblyRestricted.remove(item);
	}
}

MsgId Session::nextLocalMessageId() {
	Expects(_localMessageIdCounter < EndClientMsgId);

	return _localMessageIdCounter++;
}

void Session::setSuggestToGigagroup(
		not_null<ChannelData*> group,
		bool suggest) {
	if (suggest) {
		_suggestToGigagroup.emplace(group);
	} else {
		_suggestToGigagroup.remove(group);
	}
}

bool Session::suggestToGigagroup(not_null<ChannelData*> group) const {
	return _suggestToGigagroup.contains(group);
}

HistoryItem *Session::message(PeerId peerId, MsgId itemId) const {
	if (!itemId) {
		return nullptr;
	}

	const auto data = messagesList(peerId);
	if (!data) {
		return nullptr;
	}

	const auto i = data->find(itemId);
	return (i != data->end()) ? i->second.get() : nullptr;
}

HistoryItem *Session::message(
		not_null<const PeerData*> peer,
		MsgId itemId) const {
	return message(peer->id, itemId);
}

HistoryItem *Session::message(FullMsgId itemId) const {
	return message(itemId.peer, itemId.msg);
}

void Session::removeReactionsFromParticipant(
		not_null<PeerData*> peer,
		MsgId msgId,
		not_null<PeerData*> participant,
		const ReactionId &reaction,
		MsgId originMsgId) {
	if (msgId) {
		if (const auto item = message(peer, msgId)) {
			item->removeReactionsFromParticipant(participant, reaction);
		}
	} else if (const auto list = messagesList(peer->id)) {
		for (const auto &entry : *list) {
			const auto knownReaction = (originMsgId
				&& (entry.second->id == originMsgId))
				? reaction
				: ReactionId();
			entry.second->removeReactionsFromParticipant(
				participant,
				knownReaction);
		}
	}
	notifyReactionsRemoved({
		.peer = peer,
		.msgId = msgId,
		.participant = participant,
	});
}

HistoryItem *Session::nonChannelMessage(MsgId itemId) const {
	if (!IsServerMsgId(itemId)) {
		return nullptr;
	}
	const auto i = _nonChannelMessages.find(itemId);
	return (i != end(_nonChannelMessages)) ? i->second.get() : nullptr;
}

void Session::updateDependentMessages(not_null<HistoryItem*> item) {
	const auto i = _dependentMessages.find(item);
	if (i != end(_dependentMessages)) {
		for (const auto &dependent : i->second) {
			dependent->updateDependencyItem();
		}
	}
	session().changes().messageUpdated(
		item,
		Data::MessageUpdate::Flag::Edited);
}

void Session::registerDependentMessage(
		not_null<HistoryItem*> dependent,
		not_null<HistoryItem*> dependency) {
	_dependentMessages[dependency].emplace(dependent);
}

void Session::unregisterDependentMessage(
		not_null<HistoryItem*> dependent,
		not_null<HistoryItem*> dependency) {
	const auto i = _dependentMessages.find(dependency);
	if (i != end(_dependentMessages)) {
		if (i->second.remove(dependent) && i->second.empty()) {
			_dependentMessages.erase(i);
		}
	}
}

void Session::registerMessageRandomId(uint64 randomId, FullMsgId itemId) {
	_messageByRandomId.emplace(randomId, itemId);
	if (const auto batch = _histories->collectingPaidSend(itemId.peer)) {
		batch->track(randomId, itemId);
	}
}

void Session::unregisterMessageRandomId(uint64 randomId) {
	_messageByRandomId.remove(randomId);
}

FullMsgId Session::messageIdByRandomId(uint64 randomId) const {
	const auto i = _messageByRandomId.find(randomId);
	return (i != end(_messageByRandomId)) ? i->second : FullMsgId();
}

void Session::registerMessageSentData(
		uint64 randomId,
		PeerId peerId,
		const QString &text) {
	_sentMessagesData.emplace(randomId, SentData{ peerId, text });
}

void Session::unregisterMessageSentData(uint64 randomId) {
	_sentMessagesData.remove(randomId);
}

Session::SentData Session::messageSentData(uint64 randomId) const {
	const auto i = _sentMessagesData.find(randomId);
	return (i != end(_sentMessagesData)) ? i->second : SentData();
}

HistoryItem *Session::addNewMessage(
		const MTPMessage &data,
		MessageFlags localFlags,
		NewMessageType type) {
	return addNewMessage(IdFromMessage(data), data, localFlags, type);
}

HistoryItem *Session::addNewMessage(
		MsgId id,
		const MTPMessage &data,
		MessageFlags localFlags,
		NewMessageType type) {
	const auto peerId = PeerFromMessage(data);
	if (!peerId || data.type() == mtpc_messageEmpty) {
		return nullptr;
	}

	if (type == NewMessageType::Unread
		&& data.type() == mtpc_message) {
		if (const auto h = historyLoaded(peerId)) {
			if (const auto streamed = h->streamedDraftsIfExists()) {
				if (const auto adopted = streamed->adoptIncoming(
						data.c_message())) {
					fillMessagePeers(peerId, data);
					CheckForSwitchInlineButton(adopted);
					return adopted;
				}
			}
		}
	}

	if (type == NewMessageType::Unread
		&& data.type() == mtpc_messageService) {
		if (const auto h = historyLoaded(peerId)) {
			auto &drafts = _session->wallet().transferMessages();
			if (const auto adopted = drafts.adopt(
					h,
					id,
					data.c_messageService())) {
				return adopted;
			}
		}
	}

	const auto result = history(peerId)->addNewMessage(
		id,
		data,
		localFlags,
		type);
	if (type == NewMessageType::Unread) {
		CheckForSwitchInlineButton(result);
	}
	return result;
}

int Session::unreadBadge() const {
	return computeUnreadBadge(VisibleBadgeState(this));
}

int Session::unreadWithMentionsBadge() const {
	auto state = VisibleBadgeState(this);
	if (state.mentions) {
		state.messages -= state.mentions;
	}
	return computeUnreadBadge(state) + state.mentions;
}

bool Session::unreadBadgeMuted() const {
	return computeUnreadBadgeMuted(VisibleBadgeState(this));
}

bool Session::unreadWithMentionsBadgeMuted() const {
	const auto state = VisibleBadgeState(this);
	return !state.mentions && computeUnreadBadgeMuted(state);
}

int Session::unreadBadgeIgnoreOne(Dialogs::Key key) const {
	return computeUnreadBadge(VisibleBadgeState(this, key));
}

bool Session::unreadBadgeMutedIgnoreOne(Dialogs::Key key) const {
	if (!Core::App().settings().includeMutedCounter()) {
		return false;
	}
	return computeUnreadBadgeMuted(VisibleBadgeState(this, key));
}

rpl::producer<> Session::unreadBadgeChanges() const {
	return _unreadBadgeChanges.events();
}

void Session::notifyUnreadBadgeChanged() {
	_unreadBadgeChanges.fire({});
}

void Session::updateRepliesReadTill(RepliesReadTillUpdate update) {
	_repliesReadTillUpdates.fire(std::move(update));
}

auto Session::repliesReadTillUpdates() const
-> rpl::producer<RepliesReadTillUpdate> {
	return _repliesReadTillUpdates.events();
}

void Session::updateSublistReadTill(SublistReadTillUpdate update) {
	_sublistReadTillUpdates.fire(std::move(update));
}

auto Session::sublistReadTillUpdates() const
-> rpl::producer<SublistReadTillUpdate> {
	return _sublistReadTillUpdates.events();
}

int Session::computeUnreadBadge(const Dialogs::UnreadState &state) const {
	const auto all = Core::App().settings().includeMutedCounter();
	return std::max(state.marks - (all ? 0 : state.marksMuted), 0)
		+ (Core::App().settings().countUnreadMessages()
			? std::max(state.messages - (all ? 0 : state.messagesMuted), 0)
			: std::max(state.chats - (all ? 0 : state.chatsMuted), 0));
}

bool Session::computeUnreadBadgeMuted(
		const Dialogs::UnreadState &state) const {
	if (!Core::App().settings().includeMutedCounter()) {
		return false;
	}
	return (state.marksMuted >= state.marks)
		&& (Core::App().settings().countUnreadMessages()
			? (state.messagesMuted >= state.messages)
			: (state.chatsMuted >= state.chats));
}

not_null<PhotoData*> Session::photo(PhotoId id) {
	auto i = _photos.find(id);
	if (i == _photos.end()) {
		i = _photos.emplace(
			id,
			std::make_unique<PhotoData>(this, id)).first;
	}
	return i->second.get();
}

not_null<PhotoData*> Session::secretPhoto(PhotoId id) {
	_releasedSecretPhotos.erase(id);
	auto i = _secretPhotos.find(id);
	if (i == _secretPhotos.end()) {
		i = _secretPhotos.emplace(
			id,
			std::make_unique<PhotoData>(this, id)).first;
	}
	return i->second.get();
}

PhotoData *Session::secretPhotoIfExists(PhotoId id) const {
	const auto i = _secretPhotos.find(id);
	return (i != _secretPhotos.cend()) ? i->second.get() : nullptr;
}

void Session::removeSecretPhoto(PhotoId id) {
	const auto i = _secretPhotos.find(id);
	if (i == _secretPhotos.end()) {
		return;
	}
	if (_photoItems.contains(i->second.get())
		|| i->second->activeMediaView()) {
		_releasedSecretPhotos.insert(id);
		return;
	}
	_releasedSecretPhotos.erase(id);
	_photosScheduledForCacheClear.erase(i->second.get());
	_secretPhotos.erase(i);
}

void Session::removeReleasedSecretPhoto(not_null<const PhotoData*> photo) {
	if (_releasedSecretPhotos.contains(photo->id)
		&& secretPhotoIfExists(photo->id) == photo.get()) {
		removeSecretPhoto(photo->id);
	}
}

not_null<PhotoData*> Session::processPhoto(const MTPPhoto &data) {
	return data.match([&](const MTPDphoto &data) {
		return processPhoto(data);
	}, [&](const MTPDphotoEmpty &data) {
		return photo(data.vid().v);
	});
}

not_null<PhotoData*> Session::processPhoto(const MTPDphoto &data) {
	const auto result = photo(data.vid().v);
	photoApplyFields(result, data);
	return result;
}

not_null<PhotoData*> Session::processPhoto(
		const MTPPhoto &data,
		const PreparedPhotoThumbs &thumbs,
		SecretChatId secretChatId) {
	Expects(!thumbs.empty());

	const auto find = [&](const QByteArray &levels) {
		const auto kInvalidIndex = int(levels.size());
		const auto level = [&](const auto &pair) {
			const auto letter = pair.first;
			const auto index = levels.indexOf(letter);
			return (index >= 0) ? index : kInvalidIndex;
		};
		const auto result = ranges::max_element(
			thumbs,
			std::greater<>(),
			level);
		return (level(*result) == kInvalidIndex) ? thumbs.end() : result;
	};
	const auto image = [&](const QByteArray &levels) {
		const auto i = find(levels);
		return (i == thumbs.end())
			? ImageWithLocation()
			: Images::FromImageInMemory(
				i->second.image,
				"JPG",
				i->second.bytes);
	};
	const auto small = image(SmallLevels);
	const auto thumbnail = image(ThumbnailLevels);
	const auto large = image(LargeLevels);
	return data.match([&](const MTPDphoto &data) {
		return photo(
			data.vid().v,
			data.vaccess_hash().v,
			data.vfile_reference().v,
			data.vdate().v,
			data.vdc_id().v,
			data.is_has_stickers(),
			QByteArray(),
			small,
			thumbnail,
			large,
			ImageWithLocation{},
			ImageWithLocation{},
			crl::time(0),
			secretChatId);
	}, [&](const MTPDphotoEmpty &data) {
		return secretChatId ? secretPhoto(data.vid().v) : photo(data.vid().v);
	});
}

not_null<PhotoData*> Session::photo(
		PhotoId id,
		const uint64 &access,
		const QByteArray &fileReference,
		TimeId date,
		int32 dc,
		bool hasStickers,
		const QByteArray &inlineThumbnailBytes,
		const ImageWithLocation &small,
		const ImageWithLocation &thumbnail,
		const ImageWithLocation &large,
		const ImageWithLocation &videoSmall,
		const ImageWithLocation &videoLarge,
		crl::time videoStartTime,
		SecretChatId secretChatId) {
	const auto result = secretChatId ? secretPhoto(id) : photo(id);
	if (secretChatId) {
		result->setSecretChatId(secretChatId);
	}
	photoApplyFields(
		result,
		access,
		fileReference,
		date,
		dc,
		hasStickers,
		inlineThumbnailBytes,
		small,
		thumbnail,
		large,
		videoSmall,
		videoLarge,
		videoStartTime);
	return result;
}

void Session::photoConvert(
		not_null<PhotoData*> original,
		const MTPPhoto &data) {
	const auto id = data.match([](const auto &data) {
		return data.vid().v;
	});
	const auto idChanged = (original->id != id);
	if (idChanged) {
		auto i = _photos.find(id);
		if (i == _photos.end()) {
			const auto j = _photos.find(original->id);
			Assert(j != _photos.end());
			auto owned = std::move(j->second);
			_photos.erase(j);
			i = _photos.emplace(id, std::move(owned)).first;
		}

		original->id = id;
		original->uploadingData = nullptr;

		if (i->second.get() != original) {
			photoApplyFields(i->second.get(), data);
		}
	}
	photoApplyFields(original, data);
}

PhotoData *Session::photoFromWeb(
		const MTPWebDocument &data,
		const ImageLocation &thumbnailLocation) {
	const auto large = Images::FromWebDocument(data);
	if (!large.valid()) {
		return nullptr;
	}
	return photo(
		base::RandomValue<PhotoId>(),
		uint64(0),
		QByteArray(),
		base::unixtime::now(),
		0,
		false,
		QByteArray(),
		ImageWithLocation{},
		ImageWithLocation{ .location = thumbnailLocation },
		ImageWithLocation{ .location = large },
		ImageWithLocation{},
		ImageWithLocation{},
		crl::time(0));
}

void Session::photoApplyFields(
		not_null<PhotoData*> photo,
		const MTPPhoto &data) {
	if (data.type() == mtpc_photo) {
		photoApplyFields(photo, data.c_photo());
	}
}

void Session::photoApplyFields(
		not_null<PhotoData*> photo,
		const MTPDphoto &data) {
	const auto &sizes = data.vsizes().v;
	const auto progressive = [&] {
		const auto area = [&](const MTPPhotoSize &size) {
			return size.match([](const MTPDphotoSizeProgressive &data) {
				return int64(data.vw().v) * data.vh().v;
			}, [](const auto &) { return int64(0); });
		};
		const auto found = ranges::max_element(sizes, std::less<>(), area);
		return (found == sizes.end()
			|| found->type() != mtpc_photoSizeProgressive)
			? sizes.end()
			: found;
	}();
	const auto find = [&](const QByteArray &levels) {
		const auto kInvalidIndex = int(levels.size());
		const auto level = [&](const MTPPhotoSize &size) {
			const auto letter = size.match([](const MTPDphotoSizeEmpty &) {
				return char(0);
			}, [](const auto &size) {
				return size.vtype().v.isEmpty() ? char(0) : size.vtype().v[0];
			});
			const auto index = levels.indexOf(letter);
			return (index >= 0) ? index : kInvalidIndex;
		};
		const auto result = ranges::max_element(
			sizes,
			std::greater<>(),
			level);
		return (result == sizes.end() || level(*result) == kInvalidIndex)
			? sizes.end()
			: result;
	};
	const auto image = [&](const QByteArray &levels) {
		const auto i = find(levels);
		return (i == sizes.end())
			? ImageWithLocation()
			: Images::FromPhotoSize(_session, data, *i);
	};
	const auto findVideoSize = [&](PhotoSize size)
	-> std::optional<MTPVideoSize> {
		const auto sizes = data.vvideo_sizes();
		if (!sizes) {
			return std::nullopt;
		}
		const auto area = [](const MTPVideoSize &size) {
			return size.match([](const MTPDvideoSize &data) {
				return (data.vsize().v > 0)
					? (int64(data.vw().v) * data.vh().v)
					: int64(0);
			}, [](const MTPDvideoSizeEmojiMarkup &) {
				return int64(0);
			}, [](const MTPDvideoSizeStickerMarkup &) { return int64(0); });
		};
		const auto type = [](const MTPVideoSize &size) {
			return size.match([](const MTPDvideoSize &data) {
				return data.vtype().v.isEmpty()
					? char(0)
					: data.vtype().v.front();
			}, [](const auto &) {
				return char(0);
			});
		};
		const auto result = (size == PhotoSize::Small)
			? ranges::find(sizes->v, 'p', type)
			: ranges::max_element(sizes->v, std::less<>(), area);
		if (result == sizes->v.end() || area(*result) <= 0) {
			return std::nullopt;
		}
		return std::make_optional(*result);
	};
	const auto useProgressive = (progressive != sizes.end());
	const auto large = useProgressive
		? Images::FromPhotoSize(_session, data, *progressive)
		: image(LargeLevels);
	if (large.location.valid()) {
		const auto videoSmall = findVideoSize(PhotoSize::Small);
		const auto videoLarge = findVideoSize(PhotoSize::Large);
		photoApplyFields(
			photo,
			data.vaccess_hash().v,
			data.vfile_reference().v,
			data.vdate().v,
			data.vdc_id().v,
			data.is_has_stickers(),
			FindPhotoInlineThumbnail(data),
			(useProgressive
				? ImageWithLocation()
				: image(SmallLevels)),
			(useProgressive
				? Images::FromProgressiveSize(_session, *progressive, 1)
				: image(ThumbnailLevels)),
			large,
			(videoSmall
				? Images::FromVideoSize(_session, data, *videoSmall)
				: ImageWithLocation()),
			(videoLarge
				? Images::FromVideoSize(_session, data, *videoLarge)
				: ImageWithLocation()),
			(videoLarge
				? videoLarge->match([](const MTPDvideoSize &data) {
					return VideoStartTime(data);
				}, [](const MTPDvideoSizeEmojiMarkup &) { return 0;
				}, [](const MTPDvideoSizeStickerMarkup &) { return 0; })
				: 0));
	}
}

void Session::photoApplyFields(
		not_null<PhotoData*> photo,
		const uint64 &access,
		const QByteArray &fileReference,
		TimeId date,
		int32 dc,
		bool hasStickers,
		const QByteArray &inlineThumbnailBytes,
		const ImageWithLocation &small,
		const ImageWithLocation &thumbnail,
		const ImageWithLocation &large,
		const ImageWithLocation &videoSmall,
		const ImageWithLocation &videoLarge,
		crl::time videoStartTime) {
	if (!date) {
		return;
	}
	photo->setRemoteLocation(dc, access, fileReference);
	photo->setFields(date, hasStickers);
	photo->updateImages(
		inlineThumbnailBytes,
		small,
		thumbnail,
		large,
		videoSmall,
		videoLarge,
		videoStartTime);
}

DocumentData *Session::documentIfExists(DocumentId id) const {
	const auto i = _documents.find(id);
	return (i != _documents.cend()) ? i->second.get() : nullptr;
}

not_null<DocumentData*> Session::document(DocumentId id) {
	auto i = _documents.find(id);
	if (i == _documents.cend()) {
		i = _documents.emplace(
			id,
			std::make_unique<DocumentData>(this, id)).first;
	}
	return i->second.get();
}

not_null<DocumentData*> Session::secretDocument(DocumentId id) {
	_releasedSecretDocuments.erase(id);
	auto i = _secretDocuments.find(id);
	if (i == _secretDocuments.cend()) {
		i = _secretDocuments.emplace(
			id,
			std::make_unique<DocumentData>(this, id)).first;
	}
	return i->second.get();
}

DocumentData *Session::secretDocumentIfExists(DocumentId id) const {
	const auto i = _secretDocuments.find(id);
	return (i != _secretDocuments.cend()) ? i->second.get() : nullptr;
}

void Session::removeSecretDocument(DocumentId id) {
	const auto i = _secretDocuments.find(id);
	if (i == _secretDocuments.end()) {
		return;
	}
	const auto player = ::Media::Player::maybeInstance();
	if (_documentItems.contains(i->second.get())
		|| i->second->activeMediaView()
		|| _streaming->inUse(i->second.get())
		|| (player && player->usesDocument(i->second.get()))) {
		_releasedSecretDocuments.insert(id);
		return;
	}
	_releasedSecretDocuments.erase(id);
	_secretDocuments.erase(i);
}

void Session::removeReleasedSecretDocument(
		not_null<const DocumentData*> document) {
	if (_releasedSecretDocuments.contains(document->id)
		&& secretDocumentIfExists(document->id) == document.get()) {
		removeSecretDocument(document->id);
	}
}

bool Session::secretMediaInUse(uint64 id) const {
	if (const auto photo = secretPhotoIfExists(id)) {
		if (_photoItems.contains(photo)
			|| photo->activeMediaView()
			|| photo->loading()
			|| photo->uploading()) {
			return true;
		}
	}
	if (const auto document = secretDocumentIfExists(id)) {
		const auto player = ::Media::Player::maybeInstance();
		if (_documentItems.contains(document)
			|| document->activeMediaView()
			|| document->loading()
			|| document->uploading()
			|| document->goodThumbnailGenerating()
			|| _streaming->inUse(document)
			|| (player && player->usesDocument(document))) {
			return true;
		}
	}
	return false;
}

not_null<DocumentData*> Session::processDocument(
		const MTPDocument &data,
		const MTPVector<MTPDocument> *qualities,
		SecretChatId secretChatId) {
	return data.match([&](const MTPDdocument &data) {
		return processDocument(data, qualities, secretChatId);
	}, [&](const MTPDdocumentEmpty &data) {
		return secretChatId
			? secretDocument(data.vid().v)
			: document(data.vid().v);
	});
}

not_null<DocumentData*> Session::processDocument(
		const MTPDdocument &data,
		const MTPVector<MTPDocument> *qualities,
		SecretChatId secretChatId) {
	const auto result = secretChatId
		? secretDocument(data.vid().v)
		: document(data.vid().v);
	if (secretChatId) {
		result->setIsSecretFile();
		result->setSecretChatId(secretChatId);
	}
	documentApplyFields(result, data);
	if (qualities) {
		result->setVideoQualities(qualities->v);
	}
	return result;
}

not_null<DocumentData*> Session::processDocument(
		const MTPdocument &data,
		const ImageWithLocation &thumbnail,
		SecretChatId secretChatId) {
	return data.match([&](const MTPDdocument &data) {
		return document(
			data.vid().v,
			data.vaccess_hash().v,
			data.vfile_reference().v,
			data.vdate().v,
			data.vattributes().v,
			qs(data.vmime_type()),
			InlineImageLocation(),
			thumbnail,
			ImageWithLocation(), // videoThumbnail
			false, // isPremiumSticker
			data.vdc_id().v,
			data.vsize().v,
			secretChatId);
	}, [&](const MTPDdocumentEmpty &data) {
		return secretChatId
			? secretDocument(data.vid().v)
			: document(data.vid().v);
	});
}

not_null<DocumentData*> Session::document(
		DocumentId id,
		const uint64 &access,
		const QByteArray &fileReference,
		TimeId date,
		const QVector<MTPDocumentAttribute> &attributes,
		const QString &mime,
		const InlineImageLocation &inlineThumbnail,
		const ImageWithLocation &thumbnail,
		const ImageWithLocation &videoThumbnail,
		bool isPremiumSticker,
		int32 dc,
		int64 size,
		SecretChatId secretChatId) {
	const auto result = secretChatId ? secretDocument(id) : document(id);
	if (secretChatId) {
		result->setIsSecretFile();
		result->setSecretChatId(secretChatId);
	}
	documentApplyFields(
		result,
		access,
		fileReference,
		date,
		attributes,
		mime,
		inlineThumbnail,
		thumbnail,
		videoThumbnail,
		isPremiumSticker,
		dc,
		size);
	return result;
}

void Session::documentConvert(
		not_null<DocumentData*> original,
		const MTPDocument &data) {
	const auto id = data.match([](const auto &data) {
		return data.vid().v;
	});
	const auto oldCacheKey = original->cacheKey();
	const auto oldGoodKey = original->goodThumbnailCacheKey();
	const auto idChanged = (original->id != id);
	if (idChanged) {
		auto i = _documents.find(id);
		if (i == _documents.end()) {
			const auto j = _documents.find(original->id);
			Assert(j != _documents.end());
			auto owned = std::move(j->second);
			_documents.erase(j);
			i = _documents.emplace(id, std::move(owned)).first;
		}

		original->id = id;
		original->status = FileReady;
		original->uploadingData = nullptr;

		if (i->second.get() != original) {
			documentApplyFields(i->second.get(), data);
		}
	}
	if (original->isGifv() && data.type() == mtpc_document) {
		original->type = FileDocument;
	}
	documentApplyFields(original, data);
	if (idChanged) {
		cache().moveIfEmpty(oldCacheKey, original->cacheKey());
		cache().moveIfEmpty(oldGoodKey, original->goodThumbnailCacheKey());
		if (stickers().savedGifs().indexOf(original) >= 0) {
			_session->local().writeSavedGifs();
		}
	}
}

DocumentData *Session::documentFromWeb(
		const MTPWebDocument &data,
		const ImageLocation &thumbnailLocation,
		const ImageLocation &videoThumbnailLocation) {
	return data.match([&](const auto &data) {
		return documentFromWeb(
			data,
			thumbnailLocation,
			videoThumbnailLocation);
	});
}

DocumentData *Session::documentFromWeb(
		const MTPDwebDocument &data,
		const ImageLocation &thumbnailLocation,
		const ImageLocation &videoThumbnailLocation) {
	const auto result = document(
		base::RandomValue<DocumentId>(),
		uint64(0),
		QByteArray(),
		base::unixtime::now(),
		data.vattributes().v,
		data.vmime_type().v,
		InlineImageLocation(),
		ImageWithLocation{ .location = thumbnailLocation },
		ImageWithLocation{ .location = videoThumbnailLocation },
		false, // isPremiumSticker
		session().mainDcId(),
		int64(0)); // data.vsize().v
	result->setWebLocation(WebFileLocation(
		data.vurl().v,
		data.vaccess_hash().v));
	return result;
}

DocumentData *Session::documentFromWeb(
		const MTPDwebDocumentNoProxy &data,
		const ImageLocation &thumbnailLocation,
		const ImageLocation &videoThumbnailLocation) {
	const auto result = document(
		base::RandomValue<DocumentId>(),
		uint64(0),
		QByteArray(),
		base::unixtime::now(),
		data.vattributes().v,
		data.vmime_type().v,
		InlineImageLocation(),
		ImageWithLocation{ .location = thumbnailLocation },
		ImageWithLocation{ .location = videoThumbnailLocation },
		false, // isPremiumSticker
		session().mainDcId(),
		int64(0)); // data.vsize().v
	result->setContentUrl(qs(data.vurl()));
	return result;
}

void Session::documentApplyFields(
		not_null<DocumentData*> document,
		const MTPDocument &data) {
	if (data.type() == mtpc_document) {
		documentApplyFields(document, data.c_document());
	}
}

void Session::documentApplyFields(
		not_null<DocumentData*> document,
		const MTPDdocument &data) {
	const auto inlineThumbnail = FindDocumentInlineThumbnail(data);
	const auto thumbnailSize = FindDocumentThumbnail(data);
	const auto videoThumbnailSize = FindDocumentVideoThumbnail(data);
	const auto prepared = Images::FromPhotoSize(
		_session,
		data,
		thumbnailSize);
	const auto videoThumbnail = videoThumbnailSize
		? Images::FromVideoSize(_session, data, *videoThumbnailSize)
		: ImageWithLocation();
	const auto isPremiumSticker = videoThumbnailSize
		&& (videoThumbnailSize->c_videoSize().vtype().v == "f");
	documentApplyFields(
		document,
		data.vaccess_hash().v,
		data.vfile_reference().v,
		data.vdate().v,
		data.vattributes().v,
		qs(data.vmime_type()),
		inlineThumbnail,
		prepared,
		videoThumbnail,
		isPremiumSticker,
		data.vdc_id().v,
		data.vsize().v);
}

void Session::documentApplyFields(
		not_null<DocumentData*> document,
		const uint64 &access,
		const QByteArray &fileReference,
		TimeId date,
		const QVector<MTPDocumentAttribute> &attributes,
		const QString &mime,
		const InlineImageLocation &inlineThumbnail,
		const ImageWithLocation &thumbnail,
		const ImageWithLocation &videoThumbnail,
		bool isPremiumSticker,
		int32 dc,
		int64 size) {
	if (!date) {
		return;
	}
	document->date = date;
	document->setMimeString(mime);
	document->updateThumbnails(
		inlineThumbnail,
		thumbnail,
		videoThumbnail,
		isPremiumSticker);
	document->size = size;
	document->setattributes(attributes);

	// Uses 'type' that is computed from attributes.
	document->recountIsImage();
	if (dc != 0 && access != 0) {
		document->setRemoteLocation(dc, access, fileReference);
	}
}

not_null<WebPageData*> Session::webpage(WebPageId id) {
	auto i = _webpages.find(id);
	if (i == _webpages.cend()) {
		i = _webpages.emplace(
			id,
			std::make_unique<WebPageData>(this, id)).first;
	}
	return i->second.get();
}

not_null<WebPageData*> Session::processWebpage(const MTPWebPage &data) {
	switch (data.type()) {
	case mtpc_webPage:
		return processWebpage(data.c_webPage());
	case mtpc_webPageEmpty: {
		const auto result = webpage(data.c_webPageEmpty().vid().v);
		result->type = WebPageType::None;
		if (result->pendingTill > 0) {
			result->pendingTill = 0;
			result->failed = 1;
			notifyWebPageUpdateDelayed(result);
		}
		return result;
	} break;
	case mtpc_webPagePending:
		return processWebpage(data.c_webPagePending());
	case mtpc_webPageNotModified:
		LOG(("API Error: "
			"webPageNotModified is unexpected in Session::webpage()."));
		return webpage(0);
	}
	Unexpected("Type in Session::webpage().");
}

not_null<WebPageData*> Session::processWebpage(const MTPDwebPage &data) {
	const auto result = webpage(data.vid().v);
	webpageApplyFields(result, data);
	return result;
}

not_null<WebPageData*> Session::processWebpage(
		const MTPDwebPagePending &data) {
	constexpr auto kDefaultPendingTimeout = 60;
	const auto result = webpage(data.vid().v);
	webpageApplyFields(
		result,
		WebPageType::None,
		QString(),
		QString(),
		QString(),
		QString(),
		TextWithEntities(),
		FullStoryId(),
		nullptr,
		nullptr,
		WebPageCollage(),
		nullptr,
		nullptr,
		nullptr,
		nullptr,
		0,
		0,
		QString(),
		false,
		false,
		data.vdate().v
			? data.vdate().v
			: (base::unixtime::now() + kDefaultPendingTimeout));
	return result;
}

not_null<WebPageData*> Session::webpage(
		WebPageId id,
		const QString &siteName,
		const TextWithEntities &content,
		PhotoData *photo,
		DocumentData *document) {
	return webpage(
		id,
		WebPageType::Article,
		QString(),
		QString(),
		siteName,
		QString(),
		content,
		photo,
		document,
		WebPageCollage(),
		nullptr,
		nullptr,
		nullptr,
		0,
		QString(),
		false,
		false,
		TimeId(0));
}

not_null<WebPageData*> Session::webpage(
		WebPageId id,
		WebPageType type,
		const QString &url,
		const QString &displayUrl,
		const QString &siteName,
		const QString &title,
		const TextWithEntities &description,
		PhotoData *photo,
		DocumentData *document,
		WebPageCollage &&collage,
		std::unique_ptr<Iv::Data> iv,
		std::unique_ptr<WebPageStickerSet> stickerSet,
		std::shared_ptr<UniqueGift> uniqueGift,
		int duration,
		const QString &author,
		bool hasLargeMedia,
		bool photoIsVideoCover,
		TimeId pendingTill) {
	const auto result = webpage(id);
	webpageApplyFields(
		result,
		type,
		url,
		displayUrl,
		siteName,
		title,
		description,
		FullStoryId(),
		photo,
		document,
		std::move(collage),
		std::move(iv),
		std::move(stickerSet),
		std::move(uniqueGift),
		nullptr,
		0,
		duration,
		author,
		hasLargeMedia,
		photoIsVideoCover,
		pendingTill);
	return result;
}

void Session::webpageApplyFields(
		not_null<WebPageData*> page,
		const MTPDwebPage &data) {
	auto description = TextWithEntities{
		qs(data.vdescription().value_or_empty())
	};
	const auto siteName = qs(data.vsite_name().value_or_empty());
	auto parseFlags = TextParseLinks | TextParseMultiline;
	if (siteName == u"Twitter"_q || siteName == u"Instagram"_q) {
		parseFlags |= TextParseHashtags | TextParseMentions;
	}
	TextUtilities::ParseEntities(description, parseFlags);
	const auto pendingTill = TimeId(0);
	const auto photo = data.vphoto();
	const auto document = data.vdocument();
	const auto lookupInAttribute = [&](
			const MTPDwebPageAttributeTheme &data) -> DocumentData* {
		if (const auto documents = data.vdocuments()) {
			for (const auto &document : documents->v) {
				const auto processed = processDocument(document);
				if (processed->isTheme()) {
					return processed;
				}
			}
		}
		return nullptr;
	};

	const auto lookupThemeDocument = [&]() -> DocumentData* {
		if (const auto attributes = data.vattributes()) {
			for (const auto &attribute : attributes->v) {
				const auto result = attribute.match([&](
						const MTPDwebPageAttributeTheme &data) {
					return lookupInAttribute(data);
				}, [](const MTPDwebPageAttributeStory &) {
					return (DocumentData*)nullptr;
				}, [](const MTPDwebPageAttributeStickerSet &) {
					return (DocumentData*)nullptr;
				}, [](const MTPDwebPageAttributeUniqueStarGift &) {
					return (DocumentData*)nullptr;
				}, [](const MTPDwebPageAttributeStarGiftCollection &) {
					return (DocumentData*)nullptr;
				}, [](const MTPDwebPageAttributeStarGiftAuction &) {
					return (DocumentData*)nullptr;
				}, [](const MTPDwebPageAttributeAiComposeTone &) {
					return (DocumentData*)nullptr;
				});
				if (result) {
					return result;
				}
			}
		}
		return nullptr;
	};

	using WebPageStickerSetPtr = std::unique_ptr<WebPageStickerSet>;
	const auto lookupStickerSet = [&]() -> WebPageStickerSetPtr {
		if (const auto attributes = data.vattributes()) {
			for (const auto &attribute : attributes->v) {
				auto result = attribute.match([&](
						const MTPDwebPageAttributeStickerSet &data) {
					auto result = std::make_unique<WebPageStickerSet>();
					result->isEmoji = data.is_emojis();
					result->isTextColor = data.is_text_color();
					for (const auto &tl : data.vstickers().v) {
						result->items.push_back(processDocument(tl));
					}
					return result;
				}, [&](const MTPDwebPageAttributeStarGiftCollection &data) {
					auto result = std::make_unique<WebPageStickerSet>();
					result->isEmoji = false;
					result->isTextColor = false;
					for (const auto &tl : data.vicons().v) {
						result->items.push_back(processDocument(tl));
					}
					return result;
				}, [](const auto &) {
					return WebPageStickerSetPtr(nullptr);
				});
				if (result && !result->items.empty()) {
					return result;
				}
			}
		}
		return nullptr;
	};

	using UniqueGiftPtr = std::shared_ptr<UniqueGift>;
	const auto lookupUniqueGift = [&]() -> UniqueGiftPtr {
		if (const auto attributes = data.vattributes()) {
			for (const auto &attribute : attributes->v) {
				return attribute.match([&](
						const MTPDwebPageAttributeUniqueStarGift &data) {
					const auto gift = Api::FromTL(_session, data.vgift());
					return gift ? gift->unique : nullptr;
				}, [](const auto &) -> UniqueGiftPtr { return nullptr; });
			}
		}
		return nullptr;
	};

	using WebPageAuctionPtr = std::unique_ptr<WebPageAuction>;
	const auto lookupAuction = [&]() -> WebPageAuctionPtr {
		if (const auto attributes = data.vattributes()) {
			for (const auto &attribute : attributes->v) {
				return attribute.match([&](
						const MTPDwebPageAttributeStarGiftAuction &data) {
					const auto gift = Api::FromTL(_session, data.vgift());
					if (!gift) {
						return WebPageAuctionPtr(nullptr);
					}
					auto auction = std::make_unique<WebPageAuction>();
					auction->auctionGift = std::make_shared<StarGift>(*gift);
					auction->endDate = data.vend_date().v;
					return auction;
				}, [](const auto &) -> WebPageAuctionPtr { return nullptr; });
			}
		}
		return nullptr;
	};

	const auto lookupComposeToneEmojiId = [&]() -> DocumentId {
		if (const auto attributes = data.vattributes()) {
			for (const auto &attribute : attributes->v) {
				const auto result = attribute.match([&](
						const MTPDwebPageAttributeAiComposeTone &data) {
					return DocumentId(data.vemoji_id().v);
				}, [](const auto &) { return DocumentId(0); });
				if (result) {
					return result;
				}
			}
		}
		return 0;
	};

	auto story = (Data::Story*)nullptr;
	auto storyId = FullStoryId();
	if (const auto attributes = data.vattributes()) {
		for (const auto &attribute : attributes->v) {
			attribute.match([&](const MTPDwebPageAttributeStory &data) {
				storyId = FullStoryId{
					peerFromMTP(data.vpeer()),
					data.vid().v,
				};
				if (const auto embed = data.vstory()) {
					story = stories().applySingle(
						peerFromMTP(data.vpeer()),
						*embed);
				} else if (const auto maybe = stories().lookup(storyId)) {
					story = *maybe;
				} else if (maybe.error() == Data::NoStory::Unknown) {
					stories().resolve(storyId, [=] {
						if (const auto maybe = stories().lookup(storyId)) {
							const auto story = *maybe;
							const auto updatePhotoItems
								= _webpageItems.contains(page)
								&& (page->photo != story->photo());
							const auto previous = updatePhotoItems
								? CollectWebPagePhotos(page)
								: base::flat_set<PhotoData*>();
							page->document = story->document();
							page->photo = story->photo();
							page->description = story->caption();
							page->type = WebPageType::Story;
							if (updatePhotoItems) {
								updateWebPagePhotoItems(page, previous);
							}
							notifyWebPageUpdateDelayed(page);
						}
					});
				}
			}, [](const auto &) {});
		}
	}
	const auto type = story ? WebPageType::Story : ParseWebPageType(data);
	const auto cachedPage = data.vcached_page();
	const auto ivPhoto = photo ? processPhoto(*photo).get() : nullptr;
	const auto ivDocument = document ? processDocument(*document).get() : nullptr;
	const auto richPage = (cachedPage && !IgnoreIv(type))
		? Iv::ParseRichPage(_session, data)
		: nullptr;
	auto iv = richPage
		? std::make_unique<Iv::Data>(data, richPage)
		: nullptr;
	const auto resolvedPhoto = story
		? story->photo()
		: photo
		? ivPhoto
		: nullptr;
	const auto resolvedDocument = story
		? story->document()
		: document
		? ivDocument
		: lookupThemeDocument();
	const auto photoIsVideoCover = data.is_video_cover_photo()
		|| (resolvedDocument
			&& resolvedPhoto
			&& resolvedDocument->isVideoFile()
			&& !resolvedDocument->hasThumbnail());
	const auto allowPhotoResize = photo
		&& !storyId
		&& AllowsPhotoResize(data.vtype().value_or_empty());
	webpageApplyFields(
		page,
		type,
		qs(data.vurl()),
		qs(data.vdisplay_url()),
		siteName,
		qs(data.vtitle().value_or_empty()),
		(story ? story->caption() : description),
		storyId,
		resolvedPhoto,
		resolvedDocument,
		WebPageCollage(this, data),
		std::move(iv),
		lookupStickerSet(),
		lookupUniqueGift(),
		lookupAuction(),
		lookupComposeToneEmojiId(),
		data.vduration().value_or_empty(),
		qs(data.vauthor().value_or_empty()),
		data.is_has_large_media(),
		photoIsVideoCover,
		pendingTill,
		allowPhotoResize);
}

void Session::webpageApplyFields(
		not_null<WebPageData*> page,
		WebPageType type,
		const QString &url,
		const QString &displayUrl,
		const QString &siteName,
		const QString &title,
		const TextWithEntities &description,
		FullStoryId storyId,
		PhotoData *photo,
		DocumentData *document,
		WebPageCollage &&collage,
		std::unique_ptr<Iv::Data> iv,
		std::unique_ptr<WebPageStickerSet> stickerSet,
		std::shared_ptr<UniqueGift> uniqueGift,
		std::unique_ptr<WebPageAuction> auction,
		DocumentId composeToneEmojiId,
		int duration,
		const QString &author,
		bool hasLargeMedia,
		bool photoIsVideoCover,
		TimeId pendingTill,
		bool allowPhotoResize) {
	const auto requestPending = (!page->pendingTill && pendingTill > 0);
	const auto updatePhotoItems = _webpageItems.contains(page)
		&& (page->photo != photo || page->collage.items != collage.items);
	const auto previous = updatePhotoItems
		? CollectWebPagePhotos(page)
		: base::flat_set<PhotoData*>();
	const auto changed = page->applyChanges(
		type,
		url,
		displayUrl,
		siteName,
		title,
		description,
		storyId,
		photo,
		document,
		std::move(collage),
		std::move(iv),
		std::move(stickerSet),
		std::move(uniqueGift),
		std::move(auction),
		composeToneEmojiId,
		duration,
		author,
		hasLargeMedia,
		photoIsVideoCover,
		pendingTill,
		allowPhotoResize);
	if (changed && updatePhotoItems) {
		updateWebPagePhotoItems(page, previous);
	}
	if (requestPending) {
		_session->api().requestWebPageDelayed(page);
	}
	if (changed) {
		notifyWebPageUpdateDelayed(page);
	}
}

not_null<GameData*> Session::game(GameId id) {
	auto i = _games.find(id);
	if (i == _games.cend()) {
		i = _games.emplace(id, std::make_unique<GameData>(this, id)).first;
	}
	return i->second.get();
}

not_null<GameData*> Session::processGame(const MTPDgame &data) {
	const auto result = game(data.vid().v);
	gameApplyFields(result, data);
	return result;
}

not_null<GameData*> Session::game(
		GameId id,
		const uint64 &accessHash,
		const QString &shortName,
		const QString &title,
		const QString &description,
		PhotoData *photo,
		DocumentData *document) {
	const auto result = game(id);
	gameApplyFields(
		result,
		accessHash,
		shortName,
		title,
		description,
		photo,
		document);
	return result;
}

void Session::gameConvert(
		not_null<GameData*> original,
		const MTPGame &data) {
	Expects(data.type() == mtpc_game);

	const auto id = data.c_game().vid().v;
	if (original->id != id) {
		auto i = _games.find(id);
		if (i == _games.end()) {
			const auto j = _games.find(original->id);
			Assert(j != _games.end());
			auto owned = std::move(j->second);
			_games.erase(j);
			i = _games.emplace(id, std::move(owned)).first;
		}

		original->id = id;
		original->accessHash = 0;

		if (i->second.get() != original) {
			gameApplyFields(i->second.get(), data.c_game());
		}
	}
	gameApplyFields(original, data.c_game());
}

void Session::gameApplyFields(
		not_null<GameData*> game,
		const MTPDgame &data) {
	const auto document = data.vdocument();
	gameApplyFields(
		game,
		data.vaccess_hash().v,
		qs(data.vshort_name()),
		qs(data.vtitle()),
		qs(data.vdescription()),
		processPhoto(data.vphoto()),
		document ? processDocument(*document).get() : nullptr);
}

void Session::gameApplyFields(
		not_null<GameData*> game,
		const uint64 &accessHash,
		const QString &shortName,
		const QString &title,
		const QString &description,
		PhotoData *photo,
		DocumentData *document) {
	if (game->accessHash) {
		return;
	}
	game->accessHash = accessHash;
	game->shortName = shortName;
	game->title = TextUtilities::SingleLine(title);
	game->description = description;
	game->photo = photo;
	game->document = document;
	notifyGameUpdateDelayed(game);
}

not_null<BotAppData*> Session::botApp(BotAppId id) {
	const auto i = _botApps.find(id);
	return (i != end(_botApps))
		? i->second.get()
		: _botApps.emplace(
			id,
			std::make_unique<BotAppData>(this, id)).first->second.get();
}

BotAppData *Session::findBotApp(PeerId botId, const QString &appName) const {
	for (const auto &[id, app] : _botApps) {
		if (app->botId == botId && app->shortName == appName) {
			return app.get();
		}
	}
	return nullptr;
}

BotAppData *Session::processBotApp(
		PeerId botId,
		const MTPBotApp &data) {
	return data.match([&](const MTPDbotApp &data) {
		const auto result = botApp(data.vid().v);
		result->botId = botId;
		result->shortName = qs(data.vshort_name());
		result->title = qs(data.vtitle());
		result->description = qs(data.vdescription());
		result->photo = processPhoto(data.vphoto());
		result->document = data.vdocument()
			? processDocument(*data.vdocument()).get()
			: nullptr;
		result->accessHash = data.vaccess_hash().v;
		result->hash = data.vhash().v;
		return result.get();
	}, [](const MTPDbotAppNotModified &) {
		return (BotAppData*)nullptr;
	});
}

not_null<PollData*> Session::poll(PollId id) {
	auto i = _polls.find(id);
	if (i == _polls.cend()) {
		i = _polls.emplace(id, std::make_unique<PollData>(this, id)).first;
	}
	return i->second.get();
}

HistoryItem *Session::findItemForPoll(PollId id, FullMsgId namedId) const {
	const auto i = _polls.find(id);
	if (i == _polls.end()) {
		return nullptr;
	}
	const auto poll = i->second.get();
	if (const auto named = message(namedId)) {
		const auto media = named->media();
		if (named->isRegular() && media && media->poll() == poll) {
			return named;
		}
	}
	const auto j = _pollViews.find(poll);
	if (j == _pollViews.end()) {
		return nullptr;
	}
	auto result = (HistoryItem*)nullptr;
	for (const auto &view : j->second) {
		const auto item = view->data();
		if (item->isRegular()
			&& (!result || item->position() < result->position())) {
			result = item;
		}
	}
	return result;
}

std::vector<not_null<PeerData*>> Session::pollRecentVoters(PollId id) const {
	auto result = std::vector<not_null<PeerData*>>();
	const auto i = _polls.find(id);
	if (i == _polls.end()) {
		return result;
	}
	for (const auto &answer : i->second->answers) {
		for (const auto &voter : answer.recentVoters) {
			if (!ranges::contains(result, voter)) {
				result.push_back(voter);
			}
		}
	}
	return result;
}

not_null<PollData*> Session::processPoll(const MTPPoll &data) {
	return data.match([&](const MTPDpoll &data) {
		const auto id = data.vid().v;
		const auto result = poll(id);
		const auto changed = result->applyChanges(data);
		if (changed) {
			notifyPollUpdateDelayed(result);
		}
		if (result->closeDate > 0 && !result->closed()) {
			_pollsClosings.emplace(result->closeDate, result);
			checkPollsClosings();
		}
		return result;
	});
}

not_null<PollData*> Session::processPoll(const MTPDmessageMediaPoll &data) {
	const auto result = processPoll(data.vpoll());
	auto media = PollMedia();
	if (const auto attached = data.vattached_media()) {
		attached->match([&](const MTPDmessageMediaPhoto &data) {
			const auto photo = data.vphoto();
			if (photo && photo->type() == mtpc_photo) {
				media.photo = processPhoto(*photo);
			}
		}, [&](const MTPDmessageMediaDocument &data) {
			const auto document = data.vdocument();
			if (document && document->type() == mtpc_document) {
				media.document = processDocument(*document);
			}
		}, [&](const MTPDmessageMediaGeo &data) {
			media.geo = LocationPoint::FromMTP(data.vgeo());
		}, [&](const MTPDmessageMediaVenue &data) {
			media.geo = LocationPoint::FromMTP(data.vgeo());
		}, [](const auto &) {
		});
	}
	if (result->attachedMedia != media) {
		result->attachedMedia = media;
		++result->version;
		notifyPollUpdateDelayed(result);
	}
	const auto changed = result->applyResults(data.vresults());
	if (changed) {
		notifyPollUpdateDelayed(result);
	}
	return result;
}

not_null<TodoListData*> Session::todoList(TodoListId id) {
	auto i = _todoLists.find(id);
	if (i == _todoLists.cend()) {
		i = _todoLists.emplace(
			id,
			std::make_unique<TodoListData>(this, id)).first;
	}
	return i->second.get();
}

not_null<TodoListData*> Session::processTodoList(
		TodoListId id,
		const MTPTodoList &todolist) {
	const auto &data = todolist.data();
	const auto result = todoList(id);
	const auto changed = result->applyChanges(data);
	if (changed) {
		notifyTodoListUpdateDelayed(result);
	}
	return result;
}

not_null<TodoListData*> Session::processTodoList(
		TodoListId id,
		const MTPDmessageMediaToDo &data) {
	const auto result = processTodoList(id, data.vtodo());
	const auto changed = result->applyCompletions(data.vcompletions());
	if (changed) {
		notifyTodoListUpdateDelayed(result);
	}
	return result;
}

not_null<TodoListData*> Session::duplicateTodoList(
		TodoListId id,
		not_null<TodoListData*> existing) {
	const auto result = todoList(id);
	result->title = existing->title;
	result->items = existing->items;
	++result->version;
	return result;
}

void Session::checkPollsClosings() {
	const auto now = base::unixtime::now();
	auto closest = 0;
	for (auto i = _pollsClosings.begin(); i != _pollsClosings.end();) {
		if (i->first <= now) {
			if (i->second->closeByTimer()) {
				notifyPollUpdateDelayed(i->second);
			}
			i = _pollsClosings.erase(i);
		} else {
			if (!closest) {
				closest = i->first;
			}
			++i;
		}
	}
	if (closest) {
		constexpr auto kMaxTimeout = 24 * 3600 * crl::time(1000);
		const auto delay = crl::time(closest) - crl::time(now);
		const auto timeout = std::min(
			std::max(delay, crl::time(0)) * crl::time(1000),
			kMaxTimeout);
		_pollsClosingTimer.callOnce(timeout);
	} else {
		_pollsClosingTimer.cancel();
	}
}

void Session::applyUpdate(const MTPDupdateMessagePoll &update) {
	const auto updated = [&] {
		const auto poll = update.vpoll();
		const auto i = _polls.find(update.vpoll_id().v);
		return (i == end(_polls))
			? nullptr
			: poll
			? processPoll(*poll).get()
			: i->second.get();
	}();
	if (updated && updated->applyResults(update.vresults())) {
		notifyPollUpdateDelayed(updated);
	}
	if (const auto tlPeer = update.vpeer()) {
		const auto peer = peerFromMTP(*tlPeer);
		if (const auto history = historyLoaded(peer)) {
			histories().requestDialogEntry(history);
		}
	} else if (updated) {
		if (const auto i = _pollViews.find(updated)
			; i != _pollViews.end()) {
			for (const auto &view : i->second) {
				if (view->data()->hasUnreadPollVote()) {
					histories().requestDialogEntry(
						view->data()->history());
					break;
				}
			}
		}
	}
}

void Session::applyUpdate(const MTPDupdateChatParticipants &update) {
	const auto chatId = update.vparticipants().match([](const auto &update) {
		return update.vchat_id().v;
	});
	if (const auto chat = chatLoaded(chatId)) {
		ApplyChatUpdate(chat, update);
		for (const auto &user : chat->participants) {
			if (user->isBot() && !user->botInfo->inited) {
				_session->api().requestFullPeer(user);
			}
		}
	}
}

void Session::applyUpdate(const MTPDupdateChatParticipantAdd &update) {
	if (const auto chat = chatLoaded(update.vchat_id().v)) {
		ApplyChatUpdate(chat, update);
	}
}

void Session::applyUpdate(const MTPDupdateChatParticipantDelete &update) {
	if (const auto chat = chatLoaded(update.vchat_id().v)) {
		ApplyChatUpdate(chat, update);
	}
}

void Session::applyUpdate(const MTPDupdateChatParticipantAdmin &update) {
	if (const auto chat = chatLoaded(update.vchat_id().v)) {
		ApplyChatUpdate(chat, update);
	}
}

void Session::applyUpdate(const MTPDupdateChatParticipantRank &update) {
	if (const auto chat = chatLoaded(update.vchat_id().v)) {
		ApplyChatUpdate(chat, update);
	}
}

void Session::applyUpdate(const MTPDupdateChatDefaultBannedRights &update) {
	if (const auto peer = peerLoaded(peerFromMTP(update.vpeer()))) {
		if (const auto chat = peer->asChat()) {
			ApplyChatUpdate(chat, update);
		} else if (const auto channel = peer->asChannel()) {
			ApplyChannelUpdate(channel, update);
		} else {
			LOG(("API Error: "
				"User received in updateChatDefaultBannedRights."));
		}
	}
}

not_null<Data::CloudImage*> Session::location(const LocationPoint &point) {
	const auto i = _locations.find(point);
	if (i != _locations.cend()) {
		return i->second.get();
	}
	const auto location = Data::ComputeLocation(point);
	const auto prepared = ImageWithLocation{
		.location = ImageLocation(
			{ location },
			location.width,
			location.height)
	};
	return _locations.emplace(
		point,
		std::make_unique<Data::CloudImage>(
			_session,
			prepared)).first->second.get();
}

void Session::registerPhotoItem(
		not_null<const PhotoData*> photo,
		not_null<HistoryItem*> item) {
	++_photoItems[photo][item];
}

void Session::unregisterPhotoItem(
		not_null<const PhotoData*> photo,
		not_null<HistoryItem*> item) {
	const auto i = _photoItems.find(photo);
	if (i != _photoItems.end()) {
		auto &items = i->second;
		const auto j = items.find(item);
		if (j != items.end()) {
			if (!--j->second) {
				items.erase(j);
			}
			if (items.empty()) {
				_photoItems.erase(i);
				removeReleasedSecretPhoto(photo);
			}
		}
	}
}

void Session::registerDocumentItem(
		not_null<const DocumentData*> document,
		not_null<HistoryItem*> item) {
	if (document->isMusicForProfile()) {
		document->owner().savedMusic().loadIds();
	}
	_documentItems[document].insert(item);
}

void Session::unregisterDocumentItem(
		not_null<const DocumentData*> document,
		not_null<HistoryItem*> item) {
	const auto i = _documentItems.find(document);
	if (i != _documentItems.end()) {
		auto &items = i->second;
		if (items.remove(item) && items.empty()) {
			_documentItems.erase(i);
			removeReleasedSecretDocument(document);
		}
	}
}

void Session::registerWebPageView(
		not_null<const WebPageData*> page,
		not_null<ViewElement*> view) {
	_webpageViews[page].insert(view);
}

void Session::unregisterWebPageView(
		not_null<const WebPageData*> page,
		not_null<ViewElement*> view) {
	const auto i = _webpageViews.find(page);
	if (i != _webpageViews.end()) {
		auto &items = i->second;
		if (items.remove(view) && items.empty()) {
			_webpageViews.erase(i);
		}
	}
}

void Session::registerWebPageItem(
		not_null<const WebPageData*> page,
		not_null<HistoryItem*> item) {
	auto &count = _webpageItems[page][item];
	if (!count) {
		for (const auto photo : CollectWebPagePhotos(page)) {
			registerPhotoItem(photo, item);
		}
	}
	++count;
}

void Session::updateWebPagePhotoItems(
		not_null<const WebPageData*> page,
		const base::flat_set<PhotoData*> &previous) {
	const auto i = _webpageItems.find(page);
	if (i == end(_webpageItems)) {
		return;
	}
	const auto current = CollectWebPagePhotos(page);
	for (const auto photo : previous) {
		if (!current.contains(photo)) {
			for (const auto &entry : i->second) {
				unregisterPhotoItem(photo, entry.first);
			}
		}
	}
	for (const auto photo : current) {
		if (!previous.contains(photo)) {
			for (const auto &entry : i->second) {
				registerPhotoItem(photo, entry.first);
			}
		}
	}
}

void Session::unregisterWebPageItem(
		not_null<const WebPageData*> page,
		not_null<HistoryItem*> item) {
	const auto i = _webpageItems.find(page);
	if (i != _webpageItems.end()) {
		auto &items = i->second;
		const auto j = items.find(item);
		if (j != items.end() && !--j->second) {
			items.erase(j);
			for (const auto photo : CollectWebPagePhotos(page)) {
				unregisterPhotoItem(photo, item);
			}
			if (items.empty()) {
				_webpageItems.erase(i);
			}
		}
	}
}

void Session::registerGameView(
		not_null<const GameData*> game,
		not_null<ViewElement*> view) {
	_gameViews[game].insert(view);
}

void Session::unregisterGameView(
		not_null<const GameData*> game,
		not_null<ViewElement*> view) {
	const auto i = _gameViews.find(game);
	if (i != _gameViews.end()) {
		auto &items = i->second;
		if (items.remove(view) && items.empty()) {
			_gameViews.erase(i);
		}
	}
}

void Session::registerPollView(
		not_null<const PollData*> poll,
		not_null<ViewElement*> view) {
	_pollViews[poll].insert(view);
}

void Session::unregisterPollView(
		not_null<const PollData*> poll,
		not_null<ViewElement*> view) {
	const auto i = _pollViews.find(poll);
	if (i != _pollViews.end()) {
		auto &items = i->second;
		if (items.remove(view) && items.empty()) {
			_pollViews.erase(i);
		}
	}
}

void Session::registerTodoListView(
		not_null<const TodoListData*> todolist,
		not_null<ViewElement*> view) {
	_todoListViews[todolist].insert(view);
}

void Session::unregisterTodoListView(
		not_null<const TodoListData*> todolist,
		not_null<ViewElement*> view) {
	const auto i = _todoListViews.find(todolist);
	if (i != _todoListViews.end()) {
		auto &items = i->second;
		if (items.remove(view) && items.empty()) {
			_todoListViews.erase(i);
		}
	}
}

void Session::registerContactView(
		UserId contactId,
		not_null<ViewElement*> view) {
	if (!contactId) {
		return;
	}
	_contactViews[contactId].insert(view);
}

void Session::unregisterContactView(
		UserId contactId,
		not_null<ViewElement*> view) {
	if (!contactId) {
		return;
	}
	const auto i = _contactViews.find(contactId);
	if (i != _contactViews.end()) {
		auto &items = i->second;
		if (items.remove(view) && items.empty()) {
			_contactViews.erase(i);
		}
	}
}

void Session::registerContactItem(
		UserId contactId,
		not_null<HistoryItem*> item) {
	if (!contactId) {
		return;
	}
	const auto contact = userLoaded(contactId);
	const auto canShare = contact ? contact->canShareThisContact() : false;

	_contactItems[contactId].insert(item);

	if (contact && canShare != contact->canShareThisContact()) {
		session().changes().peerUpdated(
			contact,
			PeerUpdate::Flag::CanShareContact);
	}

	if (const auto i = _views.find(item); i != _views.end()) {
		for (const auto &view : i->second) {
			if (const auto media = view->media()) {
				media->updateSharedContactUserId(contactId);
			}
		}
	}
}

void Session::unregisterContactItem(
		UserId contactId,
		not_null<HistoryItem*> item) {
	if (!contactId) {
		return;
	}
	const auto contact = userLoaded(contactId);
	const auto canShare = contact ? contact->canShareThisContact() : false;

	const auto i = _contactItems.find(contactId);
	if (i != _contactItems.end()) {
		auto &items = i->second;
		if (items.remove(item) && items.empty()) {
			_contactItems.erase(i);
		}
	}

	if (contact && canShare != contact->canShareThisContact()) {
		session().changes().peerUpdated(
			contact,
			PeerUpdate::Flag::CanShareContact);
	}
}

void Session::registerCallItem(not_null<HistoryItem*> item) {
	_callItems.emplace(item);
}

void Session::unregisterCallItem(not_null<HistoryItem*> item) {
	_callItems.erase(item);
}

void Session::destroyAllCallItems() {
	while (!_callItems.empty()) {
		(*_callItems.begin())->destroy();
	}
}

void Session::registerStoryItem(
		FullStoryId id,
		not_null<HistoryItem*> item) {
	_storyItems[id].emplace(item);
}

void Session::unregisterStoryItem(
		FullStoryId id,
		not_null<HistoryItem*> item) {
	const auto i = _storyItems.find(id);
	if (i != _storyItems.end()) {
		auto &items = i->second;
		if (items.remove(item) && items.empty()) {
			_storyItems.erase(i);
		}
	}
}

void Session::refreshStoryItemViews(FullStoryId id) {
	const auto i = _storyItems.find(id);
	if (i != _storyItems.end()) {
		for (const auto &item : i->second) {
			if (const auto media = item->media()) {
				if (media->storyMention()) {
					item->updateStoryMentionText();
				}
			}
			requestItemViewRefresh(item);
		}
	}
}

void Session::documentMessageRemoved(not_null<DocumentData*> document) {
	if (_documentItems.find(document) != _documentItems.end()) {
		return;
	}
	if (document->loading()) {
		document->cancel();
	}
}

void Session::checkPlayingAnimations() {
	auto check = base::flat_set<not_null<ViewElement*>>();
	for (const auto &view : _heavyViewParts) {
		if (const auto media = view->media()) {
			if (const auto document = media->getDocument()) {
				if (document->isAnimation() || document->isVideoFile()) {
					check.emplace(view);
				}
			} else if (const auto photo = media->getPhoto()) {
				if (photo->hasVideo()) {
					check.emplace(view);
				}
			}
		}
	}
	for (const auto &view : check) {
		view->media()->checkAnimation();
	}
}

HistoryItem *Session::findWebPageItem(not_null<WebPageData*> page) const {
	const auto i = _webpageItems.find(page);
	if (i != _webpageItems.end()) {
		for (const auto &entry : i->second) {
			const auto item = entry.first;
			if (item->isRegular()) {
				return item;
			}
		}
	}
	return nullptr;
}

QString Session::findContactPhone(not_null<UserData*> contact) const {
	const auto result = contact->phone();
	return result.isEmpty()
		? findContactPhone(peerToUser(contact->id))
		: Ui::FormatPhone(result);
}

QString Session::findContactPhone(UserId contactId) const {
	const auto i = _contactItems.find(contactId);
	if (i != _contactItems.end()) {
		if (const auto media = (*begin(i->second))->media()) {
			if (const auto contact = media->sharedContact()) {
				return contact->phoneNumber;
			}
		}
	}
	return QString();
}

bool Session::hasPendingWebPageGamePollTodoListNotification() const {
	return !_webpagesUpdated.empty()
		|| !_gamesUpdated.empty()
		|| !_pollsUpdated.empty()
		|| !_todoListsUpdated.empty();
}

void Session::notifyWebPageUpdateDelayed(not_null<WebPageData*> page) {
	const auto invoke = !hasPendingWebPageGamePollTodoListNotification();
	_webpagesUpdated.insert(page);
	if (invoke) {
		crl::on_main(_session, [=] {
			sendWebPageGamePollTodoListNotifications();
		});
	}
}

void Session::notifyGameUpdateDelayed(not_null<GameData*> game) {
	const auto invoke = !hasPendingWebPageGamePollTodoListNotification();
	_gamesUpdated.insert(game);
	if (invoke) {
		crl::on_main(_session, [=] {
			sendWebPageGamePollTodoListNotifications();
		});
	}
}

void Session::notifyPollUpdateDelayed(not_null<PollData*> poll) {
	const auto invoke = !hasPendingWebPageGamePollTodoListNotification();
	_pollsUpdated.insert(poll);
	if (invoke) {
		crl::on_main(_session, [=] {
			sendWebPageGamePollTodoListNotifications();
		});
	}
}

void Session::notifyTodoListUpdateDelayed(not_null<TodoListData*> todolist) {
	const auto invoke = !hasPendingWebPageGamePollTodoListNotification();
	_todoListsUpdated.insert(todolist);
	if (invoke) {
		crl::on_main(_session, [=] {
			sendWebPageGamePollTodoListNotifications();
		});
	}
}

void Session::sendWebPageGamePollTodoListNotifications() {
	auto resize = std::vector<not_null<ViewElement*>>();
	for (const auto &page : base::take(_webpagesUpdated)) {
		_webpageUpdates.fire_copy(page);
		if (const auto i = _webpageViews.find(page)
			; i != _webpageViews.end()) {
			resize.insert(end(resize), begin(i->second), end(i->second));
		}
	}
	for (const auto &game : base::take(_gamesUpdated)) {
		if (const auto i = _gameViews.find(game); i != _gameViews.end()) {
			resize.insert(end(resize), begin(i->second), end(i->second));
		}
	}
	for (const auto &poll : base::take(_pollsUpdated)) {
		_pollUpdates.fire_copy(poll);
		if (const auto i = _pollViews.find(poll); i != _pollViews.end()) {
			resize.insert(end(resize), begin(i->second), end(i->second));
		}
	}
	for (const auto &todolist : base::take(_todoListsUpdated)) {
		if (const auto i = _todoListViews.find(todolist)
			; i != _todoListViews.end()) {
			resize.insert(end(resize), begin(i->second), end(i->second));
		}
	}
	for (const auto &view : resize) {
		requestViewResize(view);
	}
}

rpl::producer<not_null<WebPageData*>> Session::webPageUpdates() const {
	return _webpageUpdates.events();
}

rpl::producer<not_null<PollData*>> Session::pollUpdates() const {
	return _pollUpdates.events();
}

void Session::channelDifferenceTooLong(not_null<ChannelData*> channel) {
	_channelDifferenceTooLong.fire_copy(channel);
}

rpl::producer<not_null<ChannelData*>> Session::channelDifferenceTooLong() const {
	return _channelDifferenceTooLong.events();
}

auto Session::communityAdminPromotions() const
-> rpl::producer<not_null<ChannelData*>> {
	return _communityAdminPromotions.events();
}

void Session::registerItemView(not_null<ViewElement*> view) {
	_views[view->data()].push_back(view);
}

void Session::unregisterItemView(not_null<ViewElement*> view) {
	Expects(!_heavyViewParts.contains(view));

	_shownSpoilers.remove(view);

	const auto i = _views.find(view->data());
	if (i != end(_views)) {
		auto &list = i->second;
		list.erase(ranges::remove(list, view), end(list));
		if (list.empty()) {
			_views.erase(i);
		}
	}

	using namespace HistoryView;
	if (Element::Hovered() == view) {
		Element::Hovered(nullptr);
	}
	if (Element::Pressed() == view) {
		Element::Pressed(nullptr);
	}
	if (Element::HoveredLink() == view) {
		Element::HoveredLink(nullptr);
	}
	if (Element::PressedLink() == view) {
		Element::PressedLink(nullptr);
	}
	if (Element::Moused() == view) {
		Element::Moused(nullptr);
	}
}

not_null<Folder*> Session::folder(FolderId id) {
	if (const auto result = folderLoaded(id)) {
		return result;
	}
	const auto &[it, ok] = _folders.emplace(
		id,
		std::make_unique<Folder>(this, id));
	return it->second.get();
}

Folder *Session::folderLoaded(FolderId id) const {
	const auto it = _folders.find(id);
	return (it == end(_folders)) ? nullptr : it->second.get();
}

not_null<Folder*> Session::processFolder(const MTPFolder &data) {
	return data.match([&](const MTPDfolder &data) {
		return processFolder(data);
	});
}

not_null<Folder*> Session::processFolder(const MTPDfolder &data) {
	return folder(data.vid().v);
}

not_null<Dialogs::MainList*> Session::chatsListFor(
		not_null<Dialogs::Entry*> entry) {
	if (const auto topic = entry->asTopic()) {
		return topic->forum()->topicsList();
	} else if (const auto sublist = entry->asSublist()) {
		return sublist->parent()->chatsList();
	} else if (const auto history = entry->asHistory()) {
		if (const auto info = history->communityListInfo()
			; info
			&& info->collapsedInChatLists()
			&& info->channel() != history->peer) {
			return info->chatsList();
		}
	}
	return chatsList(entry->folder());
}

not_null<Dialogs::MainList*> Session::chatsList(Data::Folder *folder) {
	return folder ? folder->chatsList().get() : &_chatsList;
}

not_null<const Dialogs::MainList*> Session::chatsList(
		Data::Folder *folder) const {
	return folder ? folder->chatsList() : &_chatsList;
}

bool Session::contactRemovalPending(not_null<UserData*> user) const {
	return _pendingContactRemovals.contains(user);
}

void Session::setContactRemovalPending(
		const std::vector<not_null<UserData*>> &users,
		bool pending) {
	for (const auto &user : users) {
		if (pending) {
			_pendingContactRemovals.emplace(user);
		} else {
			_pendingContactRemovals.remove(user);
		}
	}
	_contactRemovalChanges.fire_copy(users);
}

auto Session::contactRemovalChanges() const
-> rpl::producer<std::vector<not_null<UserData*>>> {
	return _contactRemovalChanges.events();
}

not_null<Dialogs::IndexedList*> Session::contactsList() {
	return &_contactsList;
}

not_null<Dialogs::IndexedList*> Session::contactsNoChatsList() {
	return &_contactsNoChatsList;
}

void Session::refreshChatListEntry(Dialogs::Key key) {
	Expects(key.entry()->folderKnown());

	using namespace Dialogs;

	const auto entry = key.entry();
	const auto history = entry->asHistory();
	const auto topic = entry->asTopic();
	const auto mainList = chatsListFor(entry);
	auto event = ChatListEntryRefresh{ .key = key };
	const auto creating = event.existenceChanged = !entry->inChatList();
	if (creating && topic && topic->creating()) {
		return;
	} else if (event.existenceChanged) {
		const auto mainRow = entry->addToChatList(0, mainList);
		_contactsNoChatsList.remove(key, mainRow);
	} else {
		event.moved = entry->adjustByPosInChatList(0, mainList);
	}
	if (event) {
		_chatListEntryRefreshes.fire(std::move(event));
	}
	if (!history) {
		return;
	}
	for (const auto &filter : _chatsFilters->list()) {
		const auto id = filter.id();
		if (!id) {
			continue;
		}
		auto event = ChatListEntryRefresh{ .key = key, .filterId = id };
		if (filter.contains(history)) {
			const auto filterList = chatsFilters().chatsList(id);
			event.existenceChanged = !entry->inChatList(id);
			if (event.existenceChanged) {
				entry->addToChatList(id, filterList);
			} else {
				event.moved = entry->adjustByPosInChatList(id, filterList);
			}
		} else if (entry->inChatList(id)) {
			entry->removeFromChatList(id, chatsFilters().chatsList(id));
			event.existenceChanged = true;
		}
		if (event) {
			_chatListEntryRefreshes.fire(std::move(event));
		}
	}

	if (creating) {
		if (const auto from = history->peer->migrateFrom()) {
			if (const auto migrated = historyLoaded(from)) {
				removeChatListEntry(migrated);
			}
		}
		if (const auto forum = history->peer->forum()) {
			forum->preloadTopics();
		} else if (const auto monoforum = history->peer->monoforum()) {
			monoforum->preloadSublists();
		}
		//if (const auto broadcast = history->peer->monoforumBroadcast()) {
		//	if (!broadcast->isFullLoaded()) {
		//		broadcast->updateFull();
		//	}
		//}
	}
}

void Session::refreshChatListUnreadOnTop() {
	auto entries = std::vector<not_null<Dialogs::Entry*>>();
	const auto collect = [&](not_null<Dialogs::MainList*> list) {
		list->indexed()->all().forEachRow([&](not_null<Dialogs::Row*> row) {
			entries.push_back(row->entry());
		});
	};
	collect(&_chatsList);
	if (const auto folder = folderLoaded(Data::Folder::kId)) {
		collect(folder->chatsList());
	}
	for (const auto &entry : entries) {
		entry->updateChatListSortPosition();
	}
}

void Session::removeChatListEntry(Dialogs::Key key) {
	using namespace Dialogs;

	const auto entry = key.entry();
	if (!entry->inChatList()) {
		return;
	}
	Assert(entry->folderKnown());

	for (const auto &filter : _chatsFilters->list()) {
		const auto id = filter.id();
		if (id && entry->isPinnedDialog(id)) {
			setChatPinned(key, id, false);
		}
	}
	if (entry->isPinnedDialog(FilterId())) {
		setChatPinned(key, FilterId(), false);
	}
	for (const auto &filter : _chatsFilters->list()) {
		const auto id = filter.id();
		if (id && entry->inChatList(id)) {
			entry->removeFromChatList(id, chatsFilters().chatsList(id));
			_chatListEntryRefreshes.fire(ChatListEntryRefresh{
				.key = key,
				.filterId = id,
				.existenceChanged = true
			});
		}
	}
	const auto mainList = chatsListFor(entry);
	entry->removeFromChatList(0, mainList);
	_chatListEntryRefreshes.fire(ChatListEntryRefresh{
		.key = key,
		.existenceChanged = true
	});
	if (_contactsList.contains(key)) {
		if (!_contactsNoChatsList.contains(key)) {
			_contactsNoChatsList.addByName(key);
		}
	}
	if (const auto topic = key.topic()) {
		Core::App().notifications().clearFromTopic(topic);
	} else if (const auto history = key.history()) {
		Core::App().notifications().clearFromHistory(history);
	}
}

auto Session::chatListEntryRefreshes() const
-> rpl::producer<ChatListEntryRefresh> {
	return _chatListEntryRefreshes.events();
}

void Session::dialogsRowReplaced(DialogsRowReplacement replacement) {
	_dialogsRowReplacements.fire(std::move(replacement));
}

auto Session::dialogsRowReplacements() const
-> rpl::producer<DialogsRowReplacement> {
	return _dialogsRowReplacements.events();
}

void Session::serviceNotification(
		const TextWithEntities &message,
		const MTPMessageMedia &media,
		bool invertMedia) {
	const auto date = base::unixtime::now();
	if (!peerLoaded(PeerData::kServiceNotificationsId)) {
		processUser(MTP_user(
			MTP_flags(
				MTPDuser::Flag::f_first_name
				| MTPDuser::Flag::f_phone
				| MTPDuser::Flag::f_status
				| MTPDuser::Flag::f_verified),
			MTP_long(peerToUser(PeerData::kServiceNotificationsId).bare),
			MTPlong(), // access_hash
			MTP_string("Telegram"),
			MTPstring(), // last_name
			MTPstring(), // username
			MTP_string("42777"),
			MTP_userProfilePhotoEmpty(),
			MTP_userStatusRecently(MTP_flags(0)),
			MTPint(), // bot_info_version
			MTPVector<MTPRestrictionReason>(),
			MTPstring(), // bot_inline_placeholder
			MTPstring(), // lang_code
			MTPEmojiStatus(),
			MTPVector<MTPUsername>(),
			MTPRecentStory(),
			MTPPeerColor(), // color
			MTPPeerColor(), // profile_color
			MTPint(), // bot_active_users
			MTPlong(), // bot_verification_icon
			MTPlong(), // send_paid_messages_stars
			MTPlong())); // linked_community_id
	}
	const auto history = this->history(PeerData::kServiceNotificationsId);
	const auto insert = [=] {
		insertCheckedServiceNotification(message, media, date, invertMedia);
	};
	if (!history->folderKnown()) {
		histories().requestDialogEntry(history, insert);
	} else {
		insert();
	}
}

void Session::insertCheckedServiceNotification(
		const TextWithEntities &message,
		const MTPMessageMedia &media,
		TimeId date,
		bool invertMedia) {
	const auto flags = MTPDmessage::Flag::f_entities
		| MTPDmessage::Flag::f_from_id
		| MTPDmessage::Flag::f_media
		| (invertMedia
			? MTPDmessage::Flag::f_invert_media
			: MTPDmessage::Flag());
	const auto localFlags = MessageFlag::ClientSideUnread
		| MessageFlag::Local;
	auto sending = TextWithEntities(), left = message;
	while (TextUtilities::CutPart(
			sending,
			left,
			kMaxServiceNotificationMessageSize)) {
		const auto id = nextLocalMessageId();
		addNewMessage(
			id,
			MTP_message(
				MTP_flags(flags),
				MTP_int(0), // Not used (would've been trimmed to 32 bits).
				peerToMTP(PeerData::kServiceNotificationsId),
				MTPint(), // from_boosts_applied
				MTPstring(), // from_rank
				peerToMTP(PeerData::kServiceNotificationsId),
				MTPPeer(), // saved_peer_id
				MTPMessageFwdHeader(),
				MTPlong(), // via_bot_id
				MTPlong(), // via_business_bot_id
				MTPPeer(), // guestchat_via_from
				MTPMessageReplyHeader(),
				MTP_int(date),
				MTP_string(sending.text),
				MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
				media,
				MTPReplyMarkup(),
				Api::EntitiesToMTP(&session(), sending.entities),
				MTPint(), // views
				MTPint(), // forwards
				MTPMessageReplies(),
				MTPint(), // edit_date
				MTPstring(),
				MTPlong(),
				MTPMessageReactions(),
				MTPVector<MTPRestrictionReason>(),
				MTPint(), // ttl_period
				MTPint(), // quick_reply_shortcut_id
				MTPlong(), // effect
				MTPFactCheck(),
				MTPint(), // report_delivery_until_date
				MTPlong(), // paid_message_stars
				MTPSuggestedPost(),
				MTPint(), // schedule_repeat_period
				MTPstring(), // summary_from_language
				MTPRichMessage()),
			localFlags,
			NewMessageType::Unread);
	}
	sendHistoryChangeNotifications();
}

void Session::setMimeForwardIds(
		not_null<QMimeData*> data,
		MessageIdsList &&list) {
	_mimeForwardIds = std::move(list);
	_mimeForwardToken = QByteArray::number(base::RandomValue<uint64>());
	data->setData(u"application/x-td-forward"_q, _mimeForwardToken);
}

gsl::span<const FullMsgId> Session::mimeForwardIds(
		not_null<const QMimeData*> data) const {
	if (_mimeForwardToken.isEmpty()
		|| data->data(u"application/x-td-forward"_q) != _mimeForwardToken) {
		return {};
	}
	return _mimeForwardIds;
}

MessageIdsList Session::takeMimeForwardIds(not_null<const QMimeData*> data) {
	if (mimeForwardIds(data).empty()) {
		return {};
	}
	_mimeForwardToken.clear();
	return base::take(_mimeForwardIds);
}

bool Session::updateWallpapers(const MTPaccount_WallPapers &data) {
	return data.match([&](const MTPDaccount_wallPapers &data) {
		setWallpapers(data.vwallpapers().v, data.vhash().v);
		return true;
	}, [&](const MTPDaccount_wallPapersNotModified &) {
		return false;
	});
}

void Session::setWallpapers(const QVector<MTPWallPaper> &data, uint64 hash) {
	_wallpapersHash = hash;

	_wallpapers.clear();
	_wallpapers.reserve(data.size() + 2);

	_wallpapers.push_back(Data::Legacy1DefaultWallPaper());
	_wallpapers.back().setLocalImageAsThumbnail(std::make_shared<Image>(
		u":/gui/art/bg_initial.jpg"_q));
	for (const auto &paper : data) {
		if (const auto parsed = Data::WallPaper::Create(&session(), paper)) {
			_wallpapers.push_back(*parsed);
		}
	}

	// Put the legacy2 (flowers) wallpaper to the front of the list.
	const auto legacy2 = ranges::find_if(
		_wallpapers,
		Data::IsLegacy2DefaultWallPaper);
	if (legacy2 != end(_wallpapers)) {
		ranges::rotate(begin(_wallpapers), legacy2, legacy2 + 1);
	}

	// Put the legacy3 (static gradient) wallpaper to the front of the list.
	const auto legacy3 = ranges::find_if(
		_wallpapers,
		Data::IsLegacy3DefaultWallPaper);
	if (legacy3 != end(_wallpapers)) {
		ranges::rotate(begin(_wallpapers), legacy3, legacy3 + 1);
	}

	if (ranges::none_of(_wallpapers, Data::IsDefaultWallPaper)) {
		_wallpapers.push_back(Data::DefaultWallPaper());
		_wallpapers.back().setLocalImageAsThumbnail(std::make_shared<Image>(
			u":/gui/art/bg_thumbnail.png"_q));
	}
}

void Session::removeWallpaper(const WallPaper &paper) {
	const auto i = ranges::find(_wallpapers, paper.id(), &WallPaper::id);
	if (i != end(_wallpapers)) {
		_wallpapers.erase(i);
	}
}

const std::vector<WallPaper> &Session::wallpapers() const {
	return _wallpapers;
}

uint64 Session::wallpapersHash() const {
	return _wallpapersHash;
}

MTP::DcId Session::statsDcId(not_null<PeerData*> peer) {
	const auto it = _peerStatsDcIds.find(peer);
	return (it == end(_peerStatsDcIds)) ? MTP::DcId(0) : it->second;
}

void Session::applyStatsDcId(
		not_null<PeerData*> peer,
		MTP::DcId dcId) {
	if (dcId != peer->session().mainDcId()) {
		_peerStatsDcIds[peer] = dcId;
	}
}

void Session::saveViewAsMessages(
		not_null<Forum*> forum,
		bool viewAsMessages) {
	const auto channel = forum->channel();
	if (!channel) {
		return;
	}
	if (const auto requestId = _viewAsMessagesRequests.take(channel)) {
		_session->api().request(*requestId).cancel();
	}
	_viewAsMessagesRequests[channel] = _session->api().request(
		MTPchannels_ToggleViewForumAsMessages(
			channel->inputChannel(),
			MTP_bool(viewAsMessages))
	).done([=] {
		_viewAsMessagesRequests.remove(channel);
	}).fail([=] {
		_viewAsMessagesRequests.remove(channel);
	}).send();
	channel->setViewAsMessagesFlag(viewAsMessages);
}

void Session::webViewResultSent(WebViewResultSent &&sent) {
	return _webViewResultSent.fire(std::move(sent));
}

auto Session::webViewResultSent() const -> rpl::producer<WebViewResultSent> {
	return _webViewResultSent.events();
}

void Session::joinChatWebViewDecision(JoinChatWebViewDecision &&decision) {
	return _joinChatWebViewDecision.fire(std::move(decision));
}

auto Session::joinChatWebViewDecision() const
-> rpl::producer<JoinChatWebViewDecision> {
	return _joinChatWebViewDecision.events();
}

rpl::producer<not_null<PeerData*>> Session::peerDecorationsUpdated() const {
	return rpl::merge(
		_peerDecorationsUpdated.events(),
		session().changes().peerUpdates(
			PeerUpdate::Flag::BarSettings
		) | rpl::map([](const PeerUpdate &update) {
			return update.peer;
		}));
}

void Session::viewTagsChanged(
		not_null<ViewElement*> view,
		std::vector<Data::ReactionId> &&was,
		std::vector<Data::ReactionId> &&now) {
	for (const auto &id : now) {
		const auto i = ranges::remove(was, id);
		if (i != end(was)) {
			was.erase(i, end(was));
		} else {
			_viewsByTag[id].emplace(view);
		}
	}
	for (const auto &id : was) {
		const auto i = _viewsByTag.find(id);
		if (i != end(_viewsByTag)
			&& i->second.remove(view)
			&& i->second.empty()) {
			_viewsByTag.erase(i);
		}
	}
}

void Session::sentToScheduled(SentToScheduled value) {
	_sentToScheduled.fire(std::move(value));
}

rpl::producer<SentToScheduled> Session::sentToScheduled() const {
	return _sentToScheduled.events();
}

void Session::sentFromScheduled(SentFromScheduled value) {
	_sentFromScheduled.fire(std::move(value));
}

rpl::producer<SentFromScheduled> Session::sentFromScheduled() const {
	return _sentFromScheduled.events();
}

void Session::editStarsPerMessage(
		not_null<ChannelData*> channel,
		int count) {
	// For admin it's zero, we're admin if we can edit it.
	channel->setStarsPerMessage(0);
	if (count) {
		_commonStarsPerMessage[channel] = count;
	} else {
		_commonStarsPerMessage.remove(channel);
	}
}

int Session::commonStarsPerMessage(
		not_null<const ChannelData*> channel) const {
	const auto i = _commonStarsPerMessage.find(channel);
	return (i != end(_commonStarsPerMessage)) ? i->second : 0;
}

void Session::setPendingStarsRating(StarsRatingPending value) {
	_pendingStarsRating = value
		? std::make_unique<StarsRatingPending>(value)
		: nullptr;
}

StarsRatingPending Session::pendingStarsRating() const {
	return _pendingStarsRating ? *_pendingStarsRating : StarsRatingPending();
}

void Session::addRecentSelfForwards(const RecentSelfForwards &data) {
	_recentSelfForwards.fire_copy(data);
}

rpl::producer<RecentSelfForwards> Session::recentSelfForwards() const {
	return _recentSelfForwards.events();
}

void Session::addRecentJoinChat(const RecentJoinChat &data) {
	_recentJoinChat.fire_copy(data);
}

rpl::producer<RecentJoinChat> Session::recentJoinChat() const {
	return _recentJoinChat.events();
}

void Session::clearLocalStorage() {
	_cache->close();
	_cache->clear();
	_bigFileCache->close();
	_bigFileCache->clear();
}

void Session::fillMessagePeer(FullMsgId fullId, PeerId peerId) {
	if (!peerLoaded(peerId) && fullId.peer != peerId) {
		_messagesWithPeer[peerId].push_back(fullId);
	}
}

void Session::fillForwardedInfo(
		FullMsgId fullId,
		const MTPMessageFwdHeader &header) {
	return header.match([&](const MTPDmessageFwdHeader &data) {
		if (const auto fromId = data.vfrom_id()) {
			fillMessagePeer(fullId, peerFromMTP(*fromId));
		}
	});
}

void Session::fillMentionUsers(
		FullMsgId fullId,
		const MTPVector<MTPMessageEntity> &entities) {
	for (const auto &entity : entities.v) {
		entity.match([&](const MTPDmessageEntityMentionName &data) {
			fillMessagePeer(fullId, peerFromUser(data.vuser_id()));
		}, [&](const MTPDinputMessageEntityMentionName &data) {
			data.vuser_id().match([&](const MTPDinputUser &data) {
				fillMessagePeer(fullId, peerFromUser(data.vuser_id()));
			}, [](const auto &) {});
		}, [](const auto &) {});
	}
}

void Session::fillMessagePeers(PeerId peerId, const MTPMessage &message) {
	const auto id = IdFromMessage(message);
	if (!IsServerMsgId(id)) {
		return;
	}
	const auto fullId = FullMsgId(peerId, id);
	fillMessagePeer(fullId, peerId);
	return message.match([&](const MTPDmessage &data) {
		if (const auto fromId = data.vfrom_id()) {
			fillMessagePeer(fullId, peerFromMTP(*fromId));
		}
		if (const auto viaBotId = data.vvia_bot_id()) {
			fillMessagePeer(fullId, peerFromUser(*viaBotId));
		}
		if (const auto fwd = data.vfwd_from()) {
			fillForwardedInfo(fullId, *fwd);
		}
		if (const auto entities = data.ventities()) {
			fillMentionUsers(fullId, *entities);
		}
	}, [&](const MTPDmessageService &data) {
		if (const auto fromId = data.vfrom_id()) {
			fillMessagePeer(fullId, peerFromMTP(*fromId));
		}
		return data.vaction().match(
		[&](const MTPDmessageActionChatAddUser &data) {
			for (const auto &userId : data.vusers().v) {
				fillMessagePeer(fullId, peerFromUser(userId));
			}
		}, [&](const MTPDmessageActionChatJoinedByLink &data) {
			fillMessagePeer(fullId, peerFromUser(data.vinviter_id()));
		}, [&](const MTPDmessageActionChatJoinedViaCommunity &data) {
			fillMessagePeer(
				fullId,
				peerFromChannel(ChannelId(data.vcommunity_id().v)));
		}, [&](const MTPDmessageActionChatDeleteUser &data) {
			fillMessagePeer(fullId, peerFromUser(data.vuser_id()));
		}, [](const auto &) {
		});
	}, [](const MTPDmessageEmpty &) {
	});
}

void Session::fillMessagePeers(const MTPDupdateShortMessage &data) {
	const auto id = MsgId(data.vid().v);
	const auto peerId = peerFromUser(data.vuser_id());
	if (!id || !peerId) {
		return;
	}
	const auto fullId = FullMsgId(peerId, id);
	fillMessagePeer(fullId, peerId);
	if (const auto viaBotId = data.vvia_bot_id()) {
		fillMessagePeer(fullId, peerFromUser(*viaBotId));
	}
	if (const auto fwd = data.vfwd_from()) {
		fillForwardedInfo(fullId, *fwd);
	}
	if (const auto entities = data.ventities()) {
		fillMentionUsers(fullId, *entities);
	}
}

void Session::fillMessagePeers(const MTPDupdateShortChatMessage &data) {
	const auto id = MsgId(data.vid().v);
	const auto peerId = peerFromChat(data.vchat_id());
	if (!id || !peerId) {
		return;
	}
	const auto fullId = FullMsgId(peerId, id);
	fillMessagePeer(fullId, peerId);
	fillMessagePeer(fullId, peerFromUser(data.vfrom_id()));
	if (const auto viaBotId = data.vvia_bot_id()) {
		fillMessagePeer(fullId, peerFromUser(*viaBotId));
	}
	if (const auto fwd = data.vfwd_from()) {
		fillForwardedInfo(fullId, *fwd);
	}
	if (const auto entities = data.ventities()) {
		fillMentionUsers(fullId, *entities);
	}
}

void Session::fillMessagePeers(
		FullMsgId fullId,
		const MTPDupdateShortSentMessage &data) {
	if (const auto entities = data.ventities()) {
		fillMentionUsers(fullId, *entities);
	}
}

HistoryItem *Session::messageWithPeer(PeerId id) const {
	if (id == _session->userPeerId()) {
		return nullptr;
	}
	const auto i = _messagesWithPeer.find(id);
	if (i == end(_messagesWithPeer)) {
		return nullptr;
	}
	auto &list = i->second;
	for (auto j = begin(list); j != end(list);) {
		if (const auto item = message(*j)) {
			return item;
		}
		j = list.erase(j);
	}
	_messagesWithPeer.erase(i);
	return nullptr;
}

} // namespace Data
