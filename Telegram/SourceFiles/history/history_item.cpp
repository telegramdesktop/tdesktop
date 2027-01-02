/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_item.h"

#include "api/api_premium.h"
#include "api/api_sensitive_content.h"
#include "api/api_text_entities.h"
#include "api/api_transcribes.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/timer_rpl.h"
#include "base/unixtime.h"
#include "boxes/send_credits_box.h"
#include "calls/calls_instance.h" // Core::App().calls().joinGroupCall.
#include "chat_helpers/stickers_gift_box_pack.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/scheduled_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/components/welcome_messages.h"
#include "data/notify/data_notify_settings.h"
#include "data/data_bot_app.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_game.h"
#include "data/data_group_call.h" // Data::GroupCall::id().
#include "data/data_histories.h"
#include "data/data_history_messages.h"
#include "data/data_message_reactions.h"
#include "data/data_photo.h"
#include "data/data_poll.h" // PollData::publicVotes.
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "history/view/media/history_view_media_grouped.h"
#include "history/view/history_view_item_preview.h"
#include "history/view/history_view_message.h"
#include "history/view/history_view_service_message.h"
#include "history/history.h"
#include "history/history_gift_onchain_offer.h"
#include "history/history_item_bot_invite.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "history/history_item_transcription.h"
#include "history/history_unread_things.h"
#include "iv/editor/iv_editor_page_blocks.h"
#include "iv/editor/iv_editor_session.h"
#include "iv/iv_data.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "media/audio/media_audio.h"
#include "menu/menu_ttl_validator.h"
#include "mtproto/mtproto_config.h"
#include "payments/payments_checkout_process.h" // CheckoutProcess::Start.
#include "payments/payments_non_panel_process.h" // ProcessNonPanelPaymentFormFactory.
#include "platform/platform_notifications_manager.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_file_access.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/settings_credits_graphics.h" // ShowRefundInfoBox.
#include "spellcheck/spellcheck_highlight_syntax.h"
#include "storage/file_upload.h"
#include "storage/storage_shared_media.h"
#include "tgw/tgw_media.h"
#include "ui/text/format_values.h"
#include "ui/text/text_isolated_emoji.h"
#include "ui/text/text_utilities.h"
#include "wallet/wallet_address.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_ton_connect.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_credits.h"
#include "styles/style_dialogs.h"

namespace {

constexpr auto kNotificationTextLimit = 255;
constexpr auto kPinnedMessageTextLimit = 16;
constexpr auto kMinLoginCode = 5;
constexpr auto kTonConnectRequestMaxDelay = 24 * 3600 * crl::time(1000);

using ItemPreview = HistoryView::ItemPreview;

template <typename T>
[[nodiscard]] PreparedServiceText PrepareEmptyText(const T &) {
	return PreparedServiceText();
};

[[nodiscard]] bool ShowTtlMediaAsExpired(
		not_null<HistoryItem*> item,
		const MTPMessageMedia &media) {
	if (item->out() || item->hasUnreadMediaFlag()) {
		return false;
	}
	return media.match([](const MTPDmessageMediaPhoto &data) {
		return data.vttl_seconds().has_value();
	}, [](const MTPDmessageMediaDocument &data) {
		return data.vttl_seconds().has_value();
	}, [](const auto &) {
		return false;
	});
}

template <typename T>
[[nodiscard]] PreparedServiceText PrepareErrorText(const T &data) {
	if constexpr (!std::is_same_v<T, MTPDmessageActionEmpty>) {
		const auto name = QString::fromUtf8(typeid(data).name());
		LOG(("API Error: %1 received.").arg(name));
	}
	return PreparedServiceText{ { tr::lng_message_empty(tr::now) } };
}

[[nodiscard]] bool TonConnectRequestPending(
		not_null<const HistoryServiceTonConnectRequest*> request) {
	return !request->accepted
		&& !request->declined
		&& (request->expires > base::unixtime::now());
}

[[nodiscard]] QString TonConnectAppName(
		not_null<Main::Session*> session,
		not_null<const HistoryServiceTonConnectRequest*> request) {
	const auto info = session->wallet().tonConnect().session(
		request->sessionId);
	return (info && info->manifest)
		? Wallet::TonConnectManifestName(*info->manifest)
		: Wallet::TonConnectDappName(request->dappName);
}

[[nodiscard]] bool TonConnectTopicReviewable(const QString &topic) {
	return (topic != u"signData"_q)
		&& (topic != u"signMessage"_q)
		&& (topic != u"disconnect"_q);
}

[[nodiscard]] ClickHandlerPtr TonConnectRequestLink(FullMsgId itemId) {
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto window = my.sessionWindow.get()) {
			Wallet::OpenTonConnectRequest(window, itemId);
		}
	});
}

[[nodiscard]] TextWithEntities SpoilerLoginCode(
		TextWithEntities text,
		int minLength = 4) {
	const auto innerMin = QString::number(std::max(minLength - 2, 0));
	const auto r = QRegularExpression(
		u"(?<![\\w\\-#])(\\d[\\d\\-]{"_q
			+ innerMin
			+ u",6}\\d)(?!\\w\\-)"_q);
	const auto m = r.match(text.text);
	if (!m.hasMatch()) {
		return text;
	}
	const auto codeStart = int(m.capturedStart(1));
	const auto codeLength = int(m.capturedLength(1));
	auto i = text.entities.begin();
	const auto e = text.entities.end();
	while (i != e && i->offset() < codeStart) {
		if (i->offset() + i->length() > codeStart) {
			return text; // Entities should not intersect code.
		}
		++i;
	}
	text.entities.insert(i, { EntityType::Spoiler, codeStart, codeLength });
	return text;
}

[[nodiscard]] bool HasNotEmojiAndSpaces(const QString &text) {
	if (text.isEmpty()) {
		return false;
	}
	auto emoji = 0;
	auto start = text.data();
	const auto end = start + text.size();
	while (start < end) {
		if (start->isSpace()) {
			++start;
		} else if (Ui::Emoji::Find(start, end, &emoji)) {
			start += emoji;
		} else {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::shared_ptr<const Iv::RichPage> ParsedRichPage(
		not_null<Main::Session*> session,
		const MTPRichMessage *richMessage) {
	if (!richMessage) {
		return nullptr;
	}
	return Iv::ParseRichPage(
		session,
		*richMessage,
		Iv::RichParseMode::Quotable);
}

[[nodiscard]] std::shared_ptr<const Iv::RichPage> BestRichPage(
		const HistoryMessageRichPageSource *source) {
	return source
		? (source->fullPage ? source->fullPage : source->page)
		: nullptr;
}

[[nodiscard]] HistoryItemCommonFields ForwardedFields(
		HistoryItemCommonFields fields,
		not_null<History*> history,
		not_null<HistoryItem*> original) {
	if (fields.flags & MessageFlag::FakeHistoryItem) {
		return fields;
	}
	fields.flags |= NewForwardedFlags(history->peer, fields.from, original);
	return fields;
}

[[nodiscard]] TextWithEntities AmountAndStarCurrency(
		int64 amount,
		const QString &currency) {
	if (currency == Ui::kCreditsCurrency) {
		return Ui::CreditsEmojiSmall().append(
			Lang::FormatCountDecimal(std::abs(amount)));
	}
	return { Ui::FillAmountAndCurrency(amount, currency) };
}

[[nodiscard]] PreparedServiceText PrepareGiftCostText(
		not_null<PeerData*> from,
		not_null<PeerData*> peer,
		bool isSelf,
		int64 amount,
		const QString &currency) {
	auto result = PreparedServiceText();
	const auto cost = AmountAndStarCurrency(amount, currency);
	const auto anonymous = from->isServiceUser();
	if (anonymous) {
		result.text = tr::lng_action_gift_received_anonymous(
			tr::now,
			lt_cost,
			cost,
			tr::marked);
	} else {
		result.links.push_back(peer->createOpenLink());
		result.text = isSelf
			? tr::lng_action_gift_sent(tr::now,
				lt_cost,
				cost,
				tr::marked)
			: tr::lng_action_gift_received(
				tr::now,
				lt_user,
				tr::link(peer->shortName(), 1), // Link 1.
				lt_cost,
				cost,
				tr::marked);
	}
	return result;
}

[[nodiscard]] bool IsNavigableForInstantViewMedia(
		DocumentData *document) {
	Expects(document != nullptr);
	return !document->isVideoMessage()
		&& (document->isVideoFile() || document->isAnimation());
}

void UpdateInstantViewMediaCaption(
		HistoryMessageMediaForInstantView *data,
		const HistoryMessageMediaForInstantView::Item &item,
		TextWithEntities caption) {
	const auto i = ranges::find(data->items, item);
	if (i == end(data->items)) {
		return;
	}
	const auto index = size_t(i - begin(data->items));
	if (index >= data->captions.size()) {
		data->captions.resize(index + 1);
	}
	if (!caption.text.isEmpty() && data->captions[index].text.isEmpty()) {
		data->captions[index] = std::move(caption);
	}
}

[[nodiscard]] bool CanEditPeerInfo(not_null<PeerData*> peer) {
	return peer->canManageWelcomeMessages();
}

} // namespace

void HistoryItem::HistoryItem::Destroyer::operator()(HistoryItem *value) {
	if (value) {
		value->destroy();
	}
}

struct HistoryItem::CreateConfig {
	ReplyFields reply;

	UserId viaBotId = 0;
	QString viaBotName;
	UserId viaBusinessBotId = 0;
	PeerId guestChatViaFrom = 0;
	int viewsCount = -1;
	int forwardsCount = -1;
	int boostsApplied = 0;
	QString postAuthor;

	MsgId originalId = 0;
	TimeId originalDate = 0;
	PeerId originalSenderId = 0;
	QString originalSenderName;
	QString originalPostAuthor;

	PeerId savedSublistPeer = 0;

	QString forwardPsaType;
	PeerId savedFromPeer = 0;
	MsgId savedFromMsgId = 0;

	PeerId savedFromSenderId = 0;
	QString savedFromSenderName;
	TimeId savedFromDate = 0;
	bool savedFromOutgoing = false;

	TimeId editDate = 0;
	TimeId scheduleRepeatPeriod = 0;
	HistoryMessageMarkupData markup;
	HistoryMessageRepliesData replies;
	HistoryMessageSuggestInfo suggest;
	bool imported = false;

	// For messages created from existing messages (forwarded).
	const HistoryMessageReplyMarkup *inlineMarkup = nullptr;

	std::vector<Data::UnavailableReason> restrictions;
};

void HistoryItem::FillForwardedInfo(
		CreateConfig &config,
		const MTPDmessageFwdHeader &data) {
	config.originalId = data.vchannel_post().value_or_empty();
	config.originalDate = data.vdate().v;
	if (const auto fromId = data.vfrom_id()) {
		config.originalSenderId = peerFromMTP(*fromId);
	}
	config.originalSenderName = qs(data.vfrom_name().value_or_empty());
	config.originalPostAuthor = qs(data.vpost_author().value_or_empty());
	config.forwardPsaType = qs(data.vpsa_type().value_or_empty());
	const auto savedFromPeer = data.vsaved_from_peer();
	const auto savedFromMsgId = data.vsaved_from_msg_id();
	if (savedFromPeer && savedFromMsgId) {
		config.savedFromPeer = peerFromMTP(*savedFromPeer);
		config.savedFromMsgId = savedFromMsgId->v;
	}
	config.savedFromSenderId = data.vsaved_from_id()
		? peerFromMTP(*data.vsaved_from_id())
		: PeerId();
	config.savedFromSenderName = qs(
		data.vsaved_from_name().value_or_empty());
	config.savedFromOutgoing = data.is_saved_out();
	config.savedFromDate = data.vsaved_date().value_or_empty();

	config.imported = data.is_imported();
}

std::unique_ptr<Data::Media> HistoryItem::CreateMedia(
		not_null<HistoryItem*> item,
		const MTPMessageMedia &media) {
	using Result = std::unique_ptr<Data::Media>;
	return media.match([&](const MTPDmessageMediaContact &media) -> Result {
		return std::make_unique<Data::MediaContact>(
			item,
			media.vuser_id().v,
			qs(media.vfirst_name()),
			qs(media.vlast_name()),
			qs(media.vphone_number()),
			qs(media.vvcard()));
	}, [&](const MTPDmessageMediaGeo &media) -> Result {
		const auto point = Data::LocationPoint::FromMTP(media.vgeo());
		if (!point) {
			return nullptr;
		}
		return std::make_unique<Data::MediaLocation>(item, *point);
	}, [&](const MTPDmessageMediaGeoLive &media) -> Result {
		const auto point = Data::LocationPoint::FromMTP(media.vgeo());
		if (!point) {
			return nullptr;
		}
		return std::make_unique<Data::MediaLocation>(
			item,
			*point,
			media.vperiod().v);
	}, [&](const MTPDmessageMediaVenue &media) -> Result {
		const auto point = Data::LocationPoint::FromMTP(media.vgeo());
		if (!point) {
			return nullptr;
		}
		return std::make_unique<Data::MediaLocation>(
			item,
			*point,
			qs(media.vtitle()),
			qs(media.vaddress()),
			qs(media.vprovider()),
			qs(media.vvenue_id()));
	}, [&](const MTPDmessageMediaPhoto &media) -> Result {
		const auto photo = media.vphoto();
		if (!photo) {
			LOG(("API Error: "
				"Got MTPMessageMediaPhoto "
				"without photo and without ttl_seconds."));
			return nullptr;
		}
		return photo->match([&](const MTPDphoto &photo) -> Result {
			using Args = Data::MediaPhoto::Args;
			return std::make_unique<Data::MediaPhoto>(
				item,
				item->history()->owner().processPhoto(photo),
				Args{
					.ttlSeconds = media.vttl_seconds().value_or_empty(),
					.spoiler = (media.is_spoiler()
						|| media.vttl_seconds().has_value()),
				});
		}, [](const MTPDphotoEmpty &) -> Result {
			return nullptr;
		});
	}, [&](const MTPDmessageMediaDocument &media) -> Result {
		const auto document = media.vdocument();
		if (!document) {
			LOG(("API Error: "
				"Got MTPMessageMediaDocument "
				"without document and without ttl_seconds."));
			return nullptr;
		}
		return document->match([&](const MTPDdocument &document) -> Result {
			const auto list = media.valt_documents();
			const auto owner = &item->history()->owner();
			const auto data = owner->processDocument(document, list);
			using Args = Data::MediaFile::Args;
			return std::make_unique<Data::MediaFile>(item, data, Args{
				.ttlSeconds = media.vttl_seconds().value_or_empty(),
				.videoCover = (media.vvideo_cover()
					? owner->processPhoto(*media.vvideo_cover()).get()
					: nullptr),
				.videoTimestamp = media.vvideo_timestamp().value_or_empty(),
				.hasQualitiesList = list && !list->v.isEmpty(),
				.skipPremiumEffect = media.is_nopremium(),
				.spoiler = (media.is_spoiler()
					|| (media.vttl_seconds().has_value()
						&& media.is_video())),
			});
		}, [](const MTPDdocumentEmpty &) -> Result {
			return nullptr;
		});
	}, [&](const MTPDmessageMediaWebPage &media) {
		using Flag = MediaWebPageFlag;
		const auto flags = Flag()
			| (media.is_force_large_media()
				? Flag::ForceLargeMedia
				: Flag())
			| (media.is_force_small_media()
				? Flag::ForceSmallMedia
				: Flag())
			| (media.is_manual() ? Flag::Manual : Flag())
			| (media.is_safe() ? Flag::Safe : Flag());
		return media.vwebpage().match([](const MTPDwebPageEmpty &) -> Result {
			return nullptr;
		}, [&](const MTPDwebPagePending &webpage) -> Result {
			return std::make_unique<Data::MediaWebPage>(
				item,
				item->history()->owner().processWebpage(webpage),
				flags);
		}, [&](const MTPDwebPage &webpage) -> Result {
			return std::make_unique<Data::MediaWebPage>(
				item,
				item->history()->owner().processWebpage(webpage),
				flags);
		}, [](const MTPDwebPageNotModified &) -> Result {
			LOG(("API Error: "
				"webPageNotModified is unexpected in message media."));
			return nullptr;
		});
	}, [&](const MTPDmessageMediaGame &media) -> Result {
		return media.vgame().match([&](const MTPDgame &game) {
			return std::make_unique<Data::MediaGame>(
				item,
				item->history()->owner().processGame(game));
		});
	}, [&](const MTPDmessageMediaInvoice &media) -> Result {
		return std::make_unique<Data::MediaInvoice>(
			item,
			Data::ComputeInvoiceData(item, media));
	}, [&](const MTPDmessageMediaPoll &media) -> Result {
		return std::make_unique<Data::MediaPoll>(
			item,
			item->history()->owner().processPoll(media));
	}, [&](const MTPDmessageMediaToDo &media) -> Result {
		return std::make_unique<Data::MediaTodoList>(
			item,
			item->history()->owner().processTodoList(item->fullId(), media));
	}, [&](const MTPDmessageMediaDice &media) -> Result {
		auto outcome = Data::DiceGameOutcome();
		if (const auto game = media.vgame_outcome()) {
			const auto &data = game->data();
			outcome.seed = data.vseed().v;
			outcome.nanoTon = data.vton_amount().v;
			outcome.stakeNanoTon = data.vstake_ton_amount().v;
		}
		return std::make_unique<Data::MediaDice>(
			item,
			outcome,
			qs(media.vemoticon()),
			media.vvalue().v);
	}, [&](const MTPDmessageMediaStory &media) -> Result {
		const auto storyId = FullStoryId{
			peerFromMTP(media.vpeer()),
			media.vid().v,
		};
		if (const auto embed = media.vstory()) {
			item->history()->owner().stories().applySingle(
				storyId.peer,
				*embed);
		}
		return std::make_unique<Data::MediaStory>(
			item,
			storyId,
			media.is_via_mention());
	}, [&](const MTPDmessageMediaGiveaway &media) -> Result {
		return std::make_unique<Data::MediaGiveawayStart>(
			item,
			Data::ComputeGiveawayStartData(item, media));
	}, [&](const MTPDmessageMediaGiveawayResults &media) -> Result {
		return std::make_unique<Data::MediaGiveawayResults>(
			item,
			Data::ComputeGiveawayResultsData(item, media));
	}, [&](const MTPDmessageMediaPaidMedia &media) -> Result {
		return std::make_unique<Data::MediaInvoice>(
			item,
			Data::ComputeInvoiceData(item, media));
	}, [](const MTPDmessageMediaVideoStream &) -> Result {
		// Live stories.
		return nullptr;
	}, [&](const MTPDmessageMediaWidget &media) -> Result {
		return std::make_unique<Tgw::WidgetMedia>(
			item,
			Tgw::ParseWidgetFields(media));
	}, [](const MTPDmessageMediaEmpty &) -> Result {
		return nullptr;
	}, [](const MTPDmessageMediaUnsupported &) -> Result {
		return nullptr;
	});
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	MsgId id,
	const MTPDmessage &data,
	MessageFlags localFlags)
: HistoryItem(history, {
	.id = id,
	.flags = FlagsFromMTP(id, data.vflags().v, localFlags),
	.from = data.vfrom_id() ? peerFromMTP(*data.vfrom_id()) : PeerId(0),
	.date = data.vdate().v,
	.scheduleRepeatPeriod = data.vschedule_repeat_period().value_or_empty(),
	.shortcutId = data.vquick_reply_shortcut_id().value_or_empty(),
	.starsPaid = int(data.vpaid_message_stars().value_or_empty()),
	.effectId = data.veffect().value_or_empty(),
}) {
	_boostsApplied = data.vfrom_boosts_applied().value_or_empty();

	// Called only for server-received messages, not locally created ones.
	applyInitialEffectWatched();

	const auto media = data.vmedia();
	const auto checked = media
		? CheckMessageMedia(*media)
		: MediaCheckResult::Good;
	if (checked == MediaCheckResult::Unsupported) {
		_flags &= ~MessageFlag::HasPostAuthor;
		_flags |= MessageFlag::Legacy;
		createComponents(data);
		if (const auto richMessage = data.vrich_message()) {
			const auto richPage = ParsedRichPage(
				&history->session(),
				richMessage);
			setRichPage(richPage);
			setText(Iv::FlattenRichPageSummary(richPage));
		} else {
			setText(UnsupportedMessageText());
		}
	} else if (checked == MediaCheckResult::Empty) {
		AddComponents(HistoryServiceData::Bit());
		setServiceText({
			tr::lng_message_empty(tr::now, tr::marked)
		});
	} else if ((checked == MediaCheckResult::HasExpiredMediaTimeToLive)
			|| (checked == MediaCheckResult::Good
				&& media
				&& ShowTtlMediaAsExpired(this, *media))) {
		createServiceFromMtp(data);
		setReactions(data.vreactions());
		applyTTL(data);
	} else if (checked == MediaCheckResult::HasStoryMention) {
		setMedia(*data.vmedia());
		createServiceFromMtp(data);
		setReactions(data.vreactions());
		applyTTL(data);
	} else {
		createComponents(data);
		if (const auto media = data.vmedia()) {
			setMedia(*media);
		}
		if (const auto media = _media.get()) {
			if (media->ttlSeconds()
				&& hasUnreadMediaFlag()
				&& isTtlCoveredMedia()) {
				setSelfDestruct(
					(media->photo()
						? HistoryServiceSelfDestruct::Type::Photo
						: HistoryServiceSelfDestruct::Type::Video),
					TimeId(media->ttlSeconds()));
			}
		}
		if (const auto richMessage = data.vrich_message()) {
			const auto richPage = ParsedRichPage(
				&history->session(),
				richMessage);
			setRichPage(richPage);
			setText(Iv::FlattenRichPageSummary(richPage));
		} else {
			auto textWithEntities = TextWithEntities{
				qs(data.vmessage()),
				Api::EntitiesFromMTP(
					&history->session(),
					data.ventities().value_or_empty())
			};
			setTextOrTranscription(
				(_media
					? textWithEntities
					: EnsureNonEmpty(textWithEntities)),
				ParseSavedTranscription(
					data.is_transcribed(),
					textWithEntities.text,
					data.vtranscription_timestamps(),
					data.vmedia()));
		}
		if (const auto groupedId = data.vgrouped_id()) {
			setGroupId(
				MessageGroupId::FromRaw(
					history->peer->id,
					groupedId->v,
					_flags & MessageFlag::IsOrWasScheduled));
		}
		setReactions(data.vreactions());
		applyTTL(data);

		if (const auto check = FromMTP(this, data.vfactcheck())) {
			AddComponents(HistoryMessageFactcheck::Bit());
			Get<HistoryMessageFactcheck>()->data = check;
		}
	}

	if (const auto rank = data.vfrom_rank()) {
		if (!rank->v.isEmpty()) {
			AddComponents(HistoryMessageFromRank::Bit());
			Get<HistoryMessageFromRank>()->rank = qs(*rank);
		}
	}

	if (const auto until = data.vreport_delivery_until_date()) {
		if (base::unixtime::now() < TimeId(until->v)) {
			history->owner().histories().reportDelivery(this);
		}
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	MsgId id,
	const MTPDmessageService &data,
	MessageFlags localFlags)
: HistoryItem(history, {
	.id = id,
	.flags = FlagsFromMTP(id, data.vflags().v, localFlags),
	.from = data.vfrom_id() ? peerFromMTP(*data.vfrom_id()) : PeerId(0),
	.date = data.vdate().v,
}) {
	_isServiceMessage = true;
	data.vaction().match([&](const MTPDmessageActionPhoneCall &data) {
		createComponents(CreateConfig());
		_media = std::make_unique<Data::MediaCall>(
			this,
			Data::ComputeCallData(&history->owner(), data));
		setTextValue({});
	}, [&](const MTPDmessageActionConferenceCall &data) {
		createComponents(CreateConfig());
		_media = std::make_unique<Data::MediaCall>(
			this,
			Data::ComputeCallData(&history->owner(), data));
		setTextValue({});
	}, [&](const auto &) {
		createServiceFromMtp(data);
	});
	setReactions(data.vreactions());
	applyTTL(data);
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	MsgId id,
	const MTPDmessageEmpty &data,
	MessageFlags localFlags)
: HistoryItem(
	history,
	{ .id = id, .flags = localFlags },
	PreparedServiceText{ tr::lng_message_empty(
		tr::now,
		tr::marked) }) {
	_isServiceMessage = false;
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	PreparedServiceText &&message,
	PhotoData *photo)
: HistoryItem(history, fields) {
	_isServiceMessage = true;
	setServiceText(std::move(message));
	if (photo) {
		_media = std::make_unique<Data::MediaPhoto>(
			this,
			history->peer,
			photo);
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	not_null<HistoryItem*> original)
: HistoryItem(history, ForwardedFields(fields, history, original)) {
	const auto peer = history->peer;

	auto config = CreateConfig();

	const auto originalMedia = original->media();
	// drop_author never applies to widgets: the server keeps their header.
	const auto ignoreForwardFrom = fields.ignoreForwardFrom
		&& !dynamic_cast<const Tgw::WidgetMedia*>(originalMedia);
	const auto dropForwardInfo = ignoreForwardFrom
		|| original->computeDropForwardedInfo();
	const auto topicRootId = fields.replyTo.topicRootId;
	config.reply.messageId = config.reply.topMessageId = topicRootId;
	config.reply.topicPost = (topicRootId != 0) ? 1 : 0;
	config.reply.monoforumPeerId = fields.replyTo.monoforumPeerId;
	if (const auto originalReply = original->Get<HistoryMessageReply>()) {
		if (originalReply->external()) {
			config.reply = originalReply->fields().clone(this);
			if (!config.reply.externalPeerId) {
				config.reply.messageId = 0;
			}
		}
	}
	config.suggest = fields.suggest;
	if (!dropForwardInfo) {
		config.originalDate = original->originalDate();
		if (const auto info = original->originalHiddenSenderInfo()) {
			config.originalSenderName = info->name;
		} else if (const auto originalSender = original->originalSender()) {
			config.originalSenderId = originalSender->id;
			if (originalSender->isChannel()) {
				config.originalId = original->originalId();
			}
		} else {
			Unexpected("Corrupt forwarded information in message.");
		}
		config.originalPostAuthor = original->originalPostAuthor();
	}
	if (peer->isSelf()) {
		//
		// iOS app sends you to the original post if we forward a forward from channel.
		// But server returns not the original post but the forward in saved_from_...
		//
		//if (config.originalId) {
		//	config.savedFromPeer = config.senderOriginal;
		//	config.savedFromMsgId = config.originalId;
		//} else {
			config.savedFromPeer = original->history()->peer->id;
			config.savedFromMsgId = original->id;
		//}

		config.savedFromOutgoing = original->out();
		config.savedFromSenderId = original->Get<HistoryMessageForwarded>()
			? original->author()->id
			: PeerId();
	}
	if (_flags & MessageFlag::HasPostAuthor) {
		config.postAuthor = fields.postAuthor;
	}
	if (const auto fwdViaBot = original->viaBot()) {
		config.viaBotId = peerToUser(fwdViaBot->id);
	} else if (originalMedia && originalMedia->game()) {
		if (const auto sender = original->originalSender()) {
			if (const auto user = sender->asUser()) {
				if (user->isBot()) {
					config.viaBotId = peerToUser(user->id);
				}
			}
		}
	}
	const auto fwdViewsCount = original->viewsCount();
	if (fwdViewsCount > 0) {
		config.viewsCount = fwdViewsCount;
	} else if ((isPost() && !isScheduled())
		|| (original->originalSender()
			&& original->originalSender()->isChannel())) {
		config.viewsCount = 1;
	}

	const auto mediaOriginal = original->media();
	if (CopyMarkupToForward(original)) {
		config.inlineMarkup = original->inlineReplyMarkup();
	}
	createComponents(std::move(config));

	const auto ignoreMedia = [&] {
		if (mediaOriginal && mediaOriginal->webpage()) {
			if (peer->amRestricted(ChatRestriction::EmbedLinks)) {
				return true;
			}
		}
		return false;
	};
	if (mediaOriginal && !ignoreMedia()) {
		_media = mediaOriginal->clone(this);
		if (original->invertMedia()) {
			_flags |= MessageFlag::InvertMedia;
		}
	}

	const auto dropText = fields.ignoreForwardCaptions
		&& _media
		&& (_media->allowsEditCaption() || _media->poll());
	const auto forwardRichPage = dropText
		? std::shared_ptr<const Iv::RichPage>()
		: original->richPage();
	const auto forwardText = [&] {
		if (dropText) {
			return TextWithEntities();
		}
		if (forwardRichPage) {
			return Iv::FlattenRichPageSummary(forwardRichPage);
		}
		const auto &text = original->originalText();
		if (!text.text.isEmpty()) {
			return dropForwardInfo
				? DropDisallowedCustomEmoji(history->peer, text)
				: TextWithEntities(text);
		}
		if (const auto media = original->media()) {
			return media->consumedMessageText();
		}
		return TextWithEntities();
	}();
	if (forwardRichPage) {
		setRichPage(forwardRichPage);
	}
	setTextOrTranscription(
		forwardText,
		(dropText
			? HistoryTranscription()
			: HistoryItemTranscription(original)));

	if (fields.groupedId) {
		setGroupId(MessageGroupId::FromRaw(
			history->peer->id,
			fields.groupedId,
			_flags & MessageFlag::IsOrWasScheduled));
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	const TextWithEntities &textWithEntities,
	const MTPMessageMedia &media)
: HistoryItem(history, fields) {
	createComponentsHelper(std::move(fields));
	setMedia(media);
	setTextOrTranscription(
		textWithEntities,
		std::move(fields.transcription));
	if (fields.groupedId) {
		setGroupId(MessageGroupId::FromRaw(
			history->peer->id,
			fields.groupedId,
			_flags & MessageFlag::IsOrWasScheduled));
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	not_null<DocumentData*> document,
	const TextWithEntities &caption)
: HistoryItem(history, fields) {
	const auto mediaSpoiler = fields.mediaSpoiler;
	const auto groupedId = fields.groupedId;
	const auto scheduled = (fields.flags & MessageFlag::IsOrWasScheduled);
	createComponentsHelper(std::move(fields));

	const auto video = document->video();
	using Args = Data::MediaFile::Args;
	_media = std::make_unique<Data::MediaFile>(this, document, Args{
		.hasQualitiesList = video && !video->qualities.empty(),
		.skipPremiumEffect = !history->session().premium(),
		.spoiler = mediaSpoiler,
	});
	setText(caption);
	if (groupedId) {
		setGroupId(MessageGroupId::FromRaw(
			history->peer->id,
			groupedId,
			scheduled));
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	not_null<PhotoData*> photo,
	const TextWithEntities &caption)
: HistoryItem(history, fields) {
	const auto mediaSpoiler = fields.mediaSpoiler;
	const auto groupedId = fields.groupedId;
	const auto scheduled = (fields.flags & MessageFlag::IsOrWasScheduled);
	createComponentsHelper(std::move(fields));

	_media = std::make_unique<Data::MediaPhoto>(
		this,
		photo,
		Data::MediaPhoto::Args{ .spoiler = mediaSpoiler });
	setText(caption);
	if (groupedId) {
		setGroupId(MessageGroupId::FromRaw(
			history->peer->id,
			groupedId,
			scheduled));
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	HistoryItemCommonFields &&fields,
	not_null<GameData*> game)
: HistoryItem(history, fields) {
	createComponentsHelper(std::move(fields));

	_media = std::make_unique<Data::MediaGame>(this, game);
	setTextValue({});
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	MsgId id,
	Data::SponsoredFrom from,
	const TextWithEntities &textWithEntities,
	HistoryItem *injectedAfter)
: HistoryItem(history, {
	.id = id,
	.flags = (MessageFlag::Local
		| MessageFlag::Sponsored
		| (history->peer->isChannel() ? MessageFlag::Post : MessageFlag(0))),
	.date = NewMessageDate(injectedAfter ? injectedAfter->date() : 0),
}) {
	const auto webpage = history->peer->owner().webpage(
		history->peer->owner().nextLocalMessageId().bare,
		WebPageType::None,
		from.link,
		from.link,
		from.isRecommended
			? tr::lng_recommended_message_title(tr::now)
			: tr::lng_sponsored_message_title(tr::now),
		from.title,
		textWithEntities,
		(from.photoId
			? history->owner().photo(from.photoId).get()
			: nullptr),
		nullptr,
		WebPageCollage(),
		nullptr,
		nullptr,
		nullptr,
		0,
		QString(),
		false,
		false,
		0);
	auto webpageMedia = std::make_unique<Data::MediaWebPage>(
		this,
		webpage,
		MediaWebPageFlag::Sponsored);
	_media = std::move(webpageMedia);
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	const HistoryItemCommonFields &fields)
: id(fields.id)
, _history(history)
, _from((fields.flags & MessageFlag::HasFromId && fields.from)
	? history->owner().peer(fields.from)
	: history->peer)
, _flags(FinalizeMessageFlags(history, fields.flags))
, _date(fields.date)
, _starsPaid(fields.starsPaid)
, _shortcutId(fields.shortcutId)
, _effectId(fields.effectId) {
	Expects(!_shortcutId
		|| isSending()
		|| _history->owner().shortcutMessages().lookupId(this));

	if (isHistoryEntry() && IsClientMsgId(id)) {
		_history->registerClientSideMessage(this);
	}
	if (_effectId) {
		_history->owner().reactions().preloadEffectImageFor(_effectId);
	}
	if (isGuestChatBotMessage()) {
		_history->setHasGuestChatBotMessages();
	}
}

HistoryItem::HistoryItem(
	not_null<History*> history,
	MsgId id,
	not_null<Data::Story*> story)
: HistoryItem(history, {
	.id = id,
	.flags = (MessageFlag::Local
		| MessageFlag::Outgoing
		| MessageFlag::HasFromId
		| MessageFlag::FakeHistoryItem
		| MessageFlag::StoryItem),
	.from = history->peer->id,
	.date = story->date(),
}) {
	setStoryFields(story);
}

HistoryItem::~HistoryItem() {
	_media = nullptr;
	clearSavedMedia();
	if (const auto reply = Get<HistoryMessageReply>()) {
		reply->clearData(this);
	}
	clearDependencyMessage();
	applyTTL(0);
	unarmMediaDestroy();
}

TimeId HistoryItem::date() const {
	return _date;
}

int HistoryItem::starsPaid() const {
	return _starsPaid;
}

bool HistoryItem::awaitingVideoProcessing() const {
	return (_flags & MessageFlag::EstimatedDate);
}

HistoryServiceDependentData *HistoryItem::GetServiceDependentData() {
	if (const auto pinned = Get<HistoryServicePinned>()) {
		return pinned;
	} else if (const auto clear = Get<HistoryServiceClearHistory>()) {
		return clear;
	} else if (const auto gamescore = Get<HistoryServiceGameScore>()) {
		return gamescore;
	} else if (const auto payment = Get<HistoryServicePayment>()) {
		return payment;
	} else if (const auto info = Get<HistoryServiceTopicInfo>()) {
		return info;
	} else if (const auto same = Get<HistoryServiceSameBackground>()) {
		return same;
	} else if (const auto results = Get<HistoryServiceGiveawayResults>()) {
		return results;
	} else if (const auto done = Get<HistoryServiceTodoCompletions>()) {
		return done;
	} else if (const auto append = Get<HistoryServiceTodoAppendTasks>()) {
		return append;
	} else if (const auto poll = Get<HistoryServicePollAppendAnswer>()) {
		return poll;
	} else if (const auto pollDelete = Get<HistoryServicePollDeleteAnswer>()) {
		return pollDelete;
	} else if (const auto decision = Get<HistoryServiceSuggestDecision>()) {
		return decision;
	} else if (const auto finish = Get<HistoryServiceSuggestFinish>()) {
		return finish;
	}
	return nullptr;
}

auto HistoryItem::GetServiceDependentData() const
-> const HistoryServiceDependentData * {
	return const_cast<HistoryItem*>(this)->GetServiceDependentData();
}

void HistoryItem::dependencyItemRemoved(not_null<HistoryItem*> dependency) {
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto documentId = reply->replyToDocumentId;
		reply->itemRemoved(this, dependency);
		if (documentId != reply->replyToDocumentId
			&& generateLocalEntitiesByReply()) {
			_history->owner().requestItemTextRefresh(this);
		}
	} else {
		clearDependencyMessage();
		updateDependentServiceText();
	}
}

void HistoryItem::dependencyStoryRemoved(
		not_null<Data::Story*> dependency) {
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto documentId = reply->replyToDocumentId;
		reply->storyRemoved(this, dependency);
		if (documentId != reply->replyToDocumentId
			&& generateLocalEntitiesByReply()) {
			_history->owner().requestItemTextRefresh(this);
		}
	}
}

void HistoryItem::updateDependencyItem() {
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto documentId = reply->replyToDocumentId;
		const auto webpageId = reply->replyToWebPageId;
		reply->updateData(this, true);
		const auto mediaIdChanged = (documentId != reply->replyToDocumentId)
			|| (webpageId != reply->replyToWebPageId);
		if (mediaIdChanged && generateLocalEntitiesByReply()) {
			_history->owner().requestItemTextRefresh(this);
		}
	} else if (GetServiceDependentData()) {
		updateServiceDependent(true);
	}
}

void HistoryItem::updateDependentServiceText() {
	if (Has<HistoryServicePinned>()) {
		updateServiceText(preparePinnedText());
	} else if (Has<HistoryServiceGameScore>()) {
		updateServiceText(prepareGameScoreText());
	} else if (Has<HistoryServicePayment>()) {
		updateServiceText(preparePaymentSentText());
	} else if (Has<HistoryServiceTodoCompletions>()) {
		updateServiceText(prepareTodoCompletionsText());
	} else if (Has<HistoryServiceTodoAppendTasks>()) {
		updateServiceText(prepareTodoAppendTasksText());
	} else if (Has<HistoryServicePollAppendAnswer>()) {
		updateServiceText(preparePollAppendAnswerText());
	}
}

void HistoryItem::updateServiceDependent(bool force) {
	auto dependent = GetServiceDependentData();
	Assert(dependent != nullptr);

	if (!force) {
		if (!dependent->msgId || dependent->msg) {
			dependent->pendingResolve = false;
			return;
		}
	}

	if (!dependent->lnk) {
		auto todoItemId = 0;
		auto pollOption = QByteArray();
		if (const auto done = Get<HistoryServiceTodoCompletions>()) {
			const auto &items = !done->completed.empty()
				? done->completed
				: done->incompleted;
			if (items.size() == 1) {
				todoItemId = items.front();
			}
		} else if (const auto append = Get<HistoryServiceTodoAppendTasks>()) {
			if (append->list.size() == 1) {
				todoItemId = append->list.front().id;
			}
		} else if (const auto pa = Get<HistoryServicePollAppendAnswer>()) {
			pollOption = pa->answer.option;
		} else if (const auto pd = Get<HistoryServicePollDeleteAnswer>()) {
			pollOption = pd->answer.option;
		}
		dependent->lnk = JumpToMessageClickHandler(
			(dependent->peerId
				? _history->owner().peer(dependent->peerId)
				: _history->peer),
			dependent->msgId,
			fullId(),
			{ .todoItemId = todoItemId, .pollOption = pollOption });
	}
	auto gotDependencyItem = false;
	if (!dependent->msg) {
		dependent->msg = _history->owner().message(
			(dependent->peerId
				? dependent->peerId
				: _history->peer->id),
			dependent->msgId);
		if (dependent->msg) {
			if (dependent->msg->isEmpty()) {
				// Really it is deleted.
				dependent->msg = nullptr;
				force = true;
			} else {
				_history->owner().registerDependentMessage(
					this,
					dependent->msg);
				gotDependencyItem = true;
			}
		}
	}

	// Record resolve state for upcoming on-demand resolving.
	if (dependent->msg || !dependent->msgId || force) {
		dependent->pendingResolve = false;
	} else {
		dependent->pendingResolve = true;
		dependent->requestedResolve = false;
	}

	// updateDependentServiceText may call UpdateComponents!
	// So the `dependent` pointer becomes invalid.
	if (dependent->msg) {
		updateDependentServiceText();
	} else if (force) {
		if (dependent->msgId > 0) {
			dependent->msgId = 0;
			gotDependencyItem = true;
		}
		updateDependentServiceText();
	}
	if (force && gotDependencyItem) {
		Core::App().notifications().checkDelayed();
	}
}

void HistoryItem::checkBuyButton() {
	if (const auto invoice = _media ? _media->invoice() : nullptr) {
		if (invoice->receiptMsgId) {
			replaceBuyWithReceiptInMarkup();
		}
	}
}

void HistoryItem::resolveDependent(
		not_null<HistoryServiceDependentData*> dependent) {
	if (!dependent->pendingResolve || dependent->requestedResolve) {
		return;
	}
	dependent->requestedResolve = true;
	RequestDependentMessageItem(
		this,
		(dependent->peerId ? dependent->peerId : _history->peer->id),
		dependent->msgId);
}

void HistoryItem::resolveDependent(not_null<HistoryMessageReply*> reply) {
	if (!reply->acquireResolve()) {
		return;
	} else if (const auto messageId = reply->messageId()) {
		if (Data::IsScheduledMsgId(messageId)) {
			reply->updateData(this);
			if (!reply->acquireResolve()) {
				return;
			}
		}
		RequestDependentMessageItem(
			this,
			reply->externalPeerId(),
			messageId);
	} else if (reply->storyId()) {
		RequestDependentMessageStory(
			this,
			reply->externalPeerId(),
			reply->storyId());
	}
}

void HistoryItem::resolveDependent() {
	if (const auto dependent = GetServiceDependentData()) {
		resolveDependent(dependent);
	} else if (const auto reply = Get<HistoryMessageReply>()) {
		resolveDependent(reply);
	}
}

bool HistoryItem::notificationReady() const {
	if (const auto dependent = GetServiceDependentData()) {
		if (dependent->msg || !dependent->msgId) {
			return true;
		}
		const_cast<HistoryItem*>(this)->resolveDependent(
			const_cast<HistoryServiceDependentData*>(dependent));
	}
	return true;
}

void HistoryItem::finishEdition(int oldKeyboardTop) {
	if (const auto group = _history->owner().groups().find(this)) {
		for (const auto &item : group->items) {
			_history->owner().requestItemViewRefresh(item);
			item->invalidateChatListEntry();
		}
	} else {
		_history->owner().requestItemViewRefresh(this);
		invalidateChatListEntry();
	}

	// Should be completely redesigned as the oldTop no longer exists.
	//if (oldKeyboardTop >= 0) { // #TODO edit bot message
	//	if (auto keyboard = Get<HistoryMessageReplyMarkup>()) {
	//		keyboard->oldTop = oldKeyboardTop;
	//	}
	//}

	_history->owner().updateDependentMessages(this);
}

void HistoryItem::setGroupId(MessageGroupId groupId) {
	Expects(!_groupId);

	if (history()->peer->isSecretChat() && out()) {
		constexpr auto kOutgoingSecretAlbum = uint64(1) << 56;
		groupId.peerAndScheduledFlag |= kOutgoingSecretAlbum;
	}
	_groupId = groupId;
	_history->owner().groups().registerMessage(this);
}

bool HistoryItem::checkDiscussionLink(ChannelId id) const {
	if (!id) {
		return true;
	} else if (const auto channel = _history->peer->asChannel()) {
		if (channel->discussionLinkKnown()
			|| !(channel->flags() & ChannelDataFlag::HasLink)) {
			const auto link = channel->discussionLink();
			if (!link || peerToChannel(link->id) != id) {
				return false;
			}
		}
		return true;
	}
	return false;
}

SuggestionActions HistoryItem::computeSuggestionActions() const {
	return computeSuggestionActions(Get<HistoryMessageSuggestion>());
}

SuggestionActions HistoryItem::computeSuggestionActions(
		const HistoryMessageSuggestion *suggest) const {
	return suggest
		? computeSuggestionActions(
			suggest->accepted,
			suggest->rejected,
			suggest->gift ? suggest->date: 0)
		: SuggestionActions::None;
}

SuggestionActions HistoryItem::computeSuggestionActions(
		bool accepted,
		bool rejected,
		TimeId giftOfferExpiresAt) const {
	if (giftOfferExpiresAt) {
		const auto can = isRegular()
			&& !(accepted || rejected)
			&& !out()
			&& (giftOfferExpiresAt > base::unixtime::now());
		return can
			? SuggestionActions::GiftOfferActions
			: SuggestionActions::None;
	}
	const auto channelIsAuthor = from()->isChannel();
	const auto amMonoforumAdmin = history()->peer->amMonoforumAdmin();
	const auto broadcast = history()->peer->monoforumBroadcast();
	const auto canDecline = isRegular()
		&& !(accepted || rejected)
		&& (channelIsAuthor ? !amMonoforumAdmin : amMonoforumAdmin);
	const auto canAccept = canDecline
		&& (channelIsAuthor
			? !amMonoforumAdmin
			: (amMonoforumAdmin
				&& broadcast
				&& broadcast->canPostMessages()));
	return canAccept
		? SuggestionActions::AcceptAndDecline
		: canDecline
		? SuggestionActions::Decline
		: SuggestionActions::None;
}

void HistoryItem::updateSuggestControls(
		const HistoryMessageSuggestion *suggest) {
	if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
		markup->updateSuggestControls(computeSuggestionActions(suggest));
	}
}

void HistoryItem::setReplyMarkup(
		HistoryMessageMarkupData &&markup,
		bool ignoreSuggestButtons) {
	const auto requestUpdate = [&] {
		const auto actions = computeSuggestionActions();
		if (actions != SuggestionActions::None
			&& !Has<HistoryMessageReplyMarkup>()) {
			AddComponents(HistoryMessageReplyMarkup::Bit());
		}
		if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
			markup->updateSuggestControls(actions);
		}
		history()->owner().requestItemResize(this);
		history()->session().changes().messageUpdated(
			this,
			Data::MessageUpdate::Flag::ReplyMarkup);
	};
	_flags &= ~MessageFlag::HasSwitchInlineButton;
	if (markup.isNull()) {
		if (_flags & MessageFlag::HasReplyMarkup) {
			_flags &= ~MessageFlag::HasReplyMarkup;
			if (Has<HistoryMessageReplyMarkup>()) {
				RemoveComponents(HistoryMessageReplyMarkup::Bit());
			}
			requestUpdate();
		}
		return;
	}

	// optimization: don't create markup component for the case
	// MTPDreplyKeyboardHide with flags = 0, assume it has f_zero flag
	if (markup.isTrivial()) {
		bool changed = false;
		if (Has<HistoryMessageReplyMarkup>()) {
			RemoveComponents(HistoryMessageReplyMarkup::Bit());
			changed = true;
		}
		if (!(_flags & MessageFlag::HasReplyMarkup)) {
			_flags |= MessageFlag::HasReplyMarkup;
			changed = true;
		}
		if (changed) {
			requestUpdate();
		}
	} else {
		if (!(_flags & MessageFlag::HasReplyMarkup)) {
			_flags |= MessageFlag::HasReplyMarkup;
		}
		if (!Has<HistoryMessageReplyMarkup>()) {
			AddComponents(HistoryMessageReplyMarkup::Bit());
		}
		const auto component = Get<HistoryMessageReplyMarkup>();
		component->updateData(std::move(markup));
		if (component->data.flags & ReplyMarkupFlag::HasSwitchInlineButton) {
			_flags |= MessageFlag::HasSwitchInlineButton;
		}
		requestUpdate();
	}
}

void HistoryItem::setCommentsInboxReadTill(MsgId readTillId) {
	const auto views = Get<HistoryMessageViews>();
	if (!views) {
		return;
	}
	const auto newReadTillId = std::max(readTillId.bare, int64(1));
	const auto ignore = (newReadTillId < views->commentsInboxReadTillId);
	if (ignore) {
		return;
	}
	const auto changed = (newReadTillId > views->commentsInboxReadTillId);
	if (!changed) {
		return;
	}
	const auto wasUnread = areCommentsUnread();
	views->commentsInboxReadTillId = newReadTillId;
	if (wasUnread && !areCommentsUnread()) {
		_history->owner().requestItemRepaint(this);
	}
}

void HistoryItem::setCommentsMaxId(MsgId maxId) {
	if (const auto views = Get<HistoryMessageViews>()) {
		if (views->commentsMaxId != maxId) {
			const auto wasUnread = areCommentsUnread();
			views->commentsMaxId = maxId;
			if (wasUnread != areCommentsUnread()) {
				_history->owner().requestItemRepaint(this);
			}
		}
	}
}

void HistoryItem::setCommentsPossibleMaxId(MsgId possibleMaxId) {
	if (const auto views = Get<HistoryMessageViews>()) {
		if (views->commentsMaxId < possibleMaxId) {
			const auto wasUnread = areCommentsUnread();
			views->commentsMaxId = possibleMaxId;
			if (!wasUnread && areCommentsUnread()) {
				_history->owner().requestItemRepaint(this);
			}
		}
	}
}

bool HistoryItem::areCommentsUnread() const {
	const auto views = Get<HistoryMessageViews>();
	if (!views
		|| !views->commentsMegagroupId
		|| !checkDiscussionLink(views->commentsMegagroupId)) {
		return false;
	}
	const auto till = views->commentsInboxReadTillId;
	if (views->commentsInboxReadTillId < 2 || views->commentsMaxId <= till) {
		return false;
	}
	const auto group = views->commentsMegagroupId
		? _history->owner().historyLoaded(
			peerFromChannel(views->commentsMegagroupId))
		: _history.get();
	return !group || (views->commentsMaxId > group->inboxReadTillId());
}

void HistoryItem::setCommentsItemId(FullMsgId id) {
	if (id.peer == _history->peer->id) {
		if (id.msg != this->id) {
			if (const auto reply = Get<HistoryMessageReply>()) {
				reply->setTopMessageId(id.msg);
			}
		}
	} else if (const auto views = Get<HistoryMessageViews>()) {
		if (const auto channelId = peerToChannel(id.peer)) {
			views->commentsRootId = id.msg;
			if (views->commentsMegagroupId != channelId) {
				views->commentsMegagroupId = channelId;
				refreshRepliesText(views, true);
			}
		}
	}
}

void HistoryItem::setServiceText(PreparedServiceText &&prepared) {
	AddComponents(HistoryServiceData::Bit());
	_flags &= ~MessageFlag::HasTextLinks;
	const auto data = Get<HistoryServiceData>();
	const auto had = !_text.empty();
	_text = std::move(prepared.text);
	data->textLinks = std::move(prepared.links);
	if (had) {
		_history->owner().requestItemTextRefresh(this);
	}
}

void HistoryItem::updateServiceText(PreparedServiceText &&text) {
	setServiceText(std::move(text));
	_history->owner().requestItemResize(this);
	invalidateChatListEntry();
	_history->owner().updateDependentMessages(this);
}

void HistoryItem::updateStoryMentionText() {
	setServiceText(prepareStoryMentionText());
}

HistoryMessageReplyMarkup *HistoryItem::inlineReplyMarkup() {
	if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
		if (markup->data.flags & ReplyMarkupFlag::Inline) {
			return markup;
		}
	}
	return nullptr;
}

ReplyKeyboard *HistoryItem::inlineReplyKeyboard() {
	if (const auto markup = inlineReplyMarkup()) {
		return markup->inlineKeyboard.get();
	}
	return nullptr;
}

ChannelData *HistoryItem::discussionPostOriginalSender() const {
	if (!_history->peer->isMegagroup()) {
		return nullptr;
	}
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		const auto from = forwarded->savedFromPeer;
		if (const auto result = from ? from->asChannel() : nullptr) {
			return result;
		}
	}
	return nullptr;
}

bool HistoryItem::isDiscussionPost() const {
	return (discussionPostOriginalSender() != nullptr);
}

HistoryItem *HistoryItem::lookupDiscussionPostOriginal() const {
	if (!_history->peer->isMegagroup()) {
		return nullptr;
	}
	const auto forwarded = Get<HistoryMessageForwarded>();
	if (!forwarded
		|| !forwarded->savedFromPeer
		|| !forwarded->savedFromMsgId) {
		return nullptr;
	}
	return _history->owner().message(
		forwarded->savedFromPeer->id,
		forwarded->savedFromMsgId);
}

PeerData *HistoryItem::computeDisplayFrom() const {
	if (const auto sender = discussionPostOriginalSender()) {
		return sender;
	} else if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (showForwardsFromSender(forwarded)) {
			return forwarded->forwardOfForward()
				? forwarded->savedFromSender
				: forwarded->originalSender;
		}
	}
	return author().get();
}

PeerData *HistoryItem::displayFrom() const {
	if (_flags & MessageFlag::DisplayFromChecked) {
		const auto showing = isPostShowingAuthor();
		const auto flag = (_flags & MessageFlag::DisplayFromProfiles);
		if (showing && !flag) {
			_flags |= MessageFlag::DisplayFromProfiles;
		} else if (!showing && flag) {
			_flags &= ~MessageFlag::DisplayFromProfiles;
		} else {
			return _displayFrom;
		}
	}
	_flags |= MessageFlag::DisplayFromChecked;
	_displayFrom = computeDisplayFrom();
	return _displayFrom;
}

uint8 HistoryItem::colorIndex() const {
	if (const auto from = displayFrom()) {
		return from->colorIndex();
	} else if (const auto info = displayHiddenSenderInfo()) {
		return info->colorIndex;
	}
	Unexpected("No displayFrom and no displayHiddenSenderInfo.");
}

DocumentId HistoryItem::backgroundEmojiId() const {
	if (const auto from = displayFrom()) {
		return from->backgroundEmojiId();
	}
	return DocumentId();
}

auto HistoryItem::colorCollectible() const
-> const std::shared_ptr<Ui::ColorCollectible> & {
	if (const auto from = displayFrom()) {
		return from->colorCollectible();
	}
	static const auto dummy = std::shared_ptr<Ui::ColorCollectible>();
	return dummy;
}

PeerData *HistoryItem::contentColorsFrom() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalSender;
	}
	return displayFrom();
}

uint8 HistoryItem::contentColorIndex() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalSender
			? forwarded->originalSender->colorIndex()
			: forwarded->originalHiddenSenderInfo->colorIndex;
	}
	return colorIndex();
}

DocumentId HistoryItem::contentBackgroundEmojiId() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalSender
			? forwarded->originalSender->backgroundEmojiId()
			: DocumentId();
	}
	return backgroundEmojiId();
}

auto HistoryItem::contentColorCollectible() const
-> const std::shared_ptr<Ui::ColorCollectible> & {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (forwarded->originalSender) {
			return forwarded->originalSender->colorCollectible();
		}
		static const auto dummy = std::shared_ptr<Ui::ColorCollectible>();
		return dummy;
	}
	return colorCollectible();
}

std::unique_ptr<HistoryView::Element> HistoryItem::createView(
		not_null<HistoryView::ElementDelegate*> delegate,
		HistoryView::Element *replacing) {
	if (isService()) {
		return std::make_unique<HistoryView::Service>(
			delegate,
			this,
			replacing);
	}
	return std::make_unique<HistoryView::Message>(delegate, this, replacing);
}

void HistoryItem::invalidateChatListEntry() {
	_history->session().changes().messageUpdated(
		this,
		Data::MessageUpdate::Flag::DialogRowRefresh);
	_history->lastItemDialogsView().itemInvalidated(this);
	if (const auto topic = this->topic()) {
		topic->lastItemDialogsView().itemInvalidated(this);
	}
	if (const auto sublist = savedSublist()) {
		sublist->lastItemDialogsView().itemInvalidated(this);
	}
}

void HistoryItem::customEmojiRepaint() {
	if (!(_flags & MessageFlag::CustomEmojiRepainting)) {
		_flags |= MessageFlag::CustomEmojiRepainting;
		_history->owner().requestItemRepaint(this);
	}
}

void HistoryItem::setMediaForInstantView(
		QString url,
		DocumentData *document,
		PhotoData *photo) {
	AddComponents(HistoryMessageMediaForInstantView::Bit());
	const auto data = Get<HistoryMessageMediaForInstantView>();
	data->url = std::move(url);
	data->documents.clear();
	data->photos.clear();
	data->items.clear();
	data->captions.clear();
	if (document) {
		data->documents.emplace(document);
		if (IsNavigableForInstantViewMedia(document)) {
			data->items.emplace_back(document);
			data->captions.emplace_back();
		}
	}
	if (photo) {
		data->photos.emplace(photo);
		data->items.emplace_back(photo);
		data->captions.emplace_back();
	}
}

void HistoryItem::addDocumentForInstantView(
		not_null<DocumentData*> document,
		TextWithEntities caption) {
	AddComponents(HistoryMessageMediaForInstantView::Bit());
	const auto data = Get<HistoryMessageMediaForInstantView>();
	if (data->documents.emplace(document).second
		&& IsNavigableForInstantViewMedia(document)) {
		data->items.emplace_back(document.get());
		data->captions.push_back(std::move(caption));
	} else {
		UpdateInstantViewMediaCaption(
			data,
			HistoryMessageMediaForInstantView::Item(document.get()),
			std::move(caption));
	}
}

void HistoryItem::addPhotoForInstantView(
		not_null<PhotoData*> photo,
		TextWithEntities caption) {
	AddComponents(HistoryMessageMediaForInstantView::Bit());
	const auto data = Get<HistoryMessageMediaForInstantView>();
	if (data->photos.emplace(photo).second) {
		data->items.emplace_back(photo.get());
		data->captions.push_back(std::move(caption));
	} else {
		UpdateInstantViewMediaCaption(
			data,
			HistoryMessageMediaForInstantView::Item(photo.get()),
			std::move(caption));
	}
}

bool HistoryItem::needsUpdateForVideoQualities(const MTPMessage &data) {
	// When video gets the converted alt-videos lists, we need to update
	// the message data even without edit-message update.
	return data.match([&](const MTPDmessage &data) {
		const auto media = data.vmedia();
		if (!media) {
			return false;
		}
		return media->match([&](const MTPDmessageMediaDocument &data) {
			const auto document = data.vdocument();
			const auto alts = data.valt_documents();
			if (!document || !alts || alts->v.isEmpty()) {
				return false;
			}
			const auto id = document->match([](const auto &data) {
				return DocumentId(data.vid().v);
			});
			const auto existingMedia = this->media();
			const auto existingDocument = existingMedia
				? existingMedia->document()
				: nullptr;
			return !existingDocument
				|| (existingDocument->id != id)
				|| existingDocument->resolveQualities(this).empty();
		}, [](const auto &) {
			return false;
		});
	}, [](const auto &) {
		return false;
	});
}

void HistoryItem::finishEditionToEmpty() {
	finishEdition(-1);
	_history->itemVanished(this);
}

bool HistoryItem::hasUnreadMediaFlag() const {
	if (_history->peer->isChannel()) {
		const auto passed = base::unixtime::now() - date();
		const auto &config = _history->session().serverConfig();
		if (passed >= config.channelsReadMediaPeriod) {
			return false;
		}
	}
	return _flags & MessageFlag::MediaIsUnread;
}

bool HistoryItem::isUnreadMention() const {
	return !out() && mentionsMe() && (_flags & MessageFlag::MediaIsUnread);
}

bool HistoryItem::hasUnreadReaction() const {
	return (_flags & MessageFlag::HasUnreadReaction);
}

bool HistoryItem::hasUnreadPollVote() const {
	return (_flags & MessageFlag::HasUnreadPollVote);
}

void HistoryItem::setHasUnreadPollVote() {
	_flags |= MessageFlag::HasUnreadPollVote;
}

bool HistoryItem::hasUnwatchedEffect() const {
	return effectId() && !(_flags & MessageFlag::EffectWatched);
}

bool HistoryItem::markEffectWatched() {
	if (!hasUnwatchedEffect()) {
		return false;
	}
	_flags |= MessageFlag::EffectWatched;
	return true;
}

bool HistoryItem::markEmojiInteractionWatched() {
	if (_flags & MessageFlag::EmojiInteractionWatched) {
		return false;
	}
	_flags |= MessageFlag::EmojiInteractionWatched;
	return true;
}

bool HistoryItem::mentionsMe() const {
	if (Has<HistoryServicePinned>()
		&& !Core::App().settings().notifyAboutPinned()) {
		return false;
	}
	return _flags & MessageFlag::MentionsMe;
}

bool HistoryItem::isUnreadMedia() const {
	if (!hasUnreadMediaFlag()) {
		return false;
	} else if (const auto media = this->media()) {
		if (media->ttlSeconds()) {
			return true;
		} else if (const auto document = media->document()) {
			if (document->isVoiceMessage() || document->isVideoMessage()) {
				return (media->webpage() == nullptr);
			}
		}
	}
	return false;
}

bool HistoryItem::isIncomingUnreadMedia() const {
	return !out() && isUnreadMedia();
}

bool HistoryItem::isTtlCoveredMedia() const {
	const auto media = _media.get();
	if (!media || !media->ttlSeconds()) {
		return false;
	} else if (media->photo()) {
		return true;
	} else if (const auto document = media->document()) {
		return document->isVideoFile();
	}
	return false;
}

TimeId HistoryItem::mediaDestroyAt() const {
	if (const auto selfdestruct = Get<HistoryServiceSelfDestruct>()) {
		if (const auto at = std::get_if<TimeId>(&selfdestruct->destructAt)) {
			return *at;
		}
	}
	return 0;
}

void HistoryItem::markMediaAndMentionRead() {
	const auto wasUnreadMedia = isUnreadMedia();
	_flags &= ~MessageFlag::MediaIsUnread;

	if (wasUnreadMedia) {
		invalidateChatListEntry();
	}

	if (mentionsMe()) {
		_history->updateChatListEntry();
		_history->unreadMentions().erase(id);
		if (const auto topic = this->topic()) {
			topic->updateChatListEntry();
			topic->unreadMentions().erase(id);
		}
	}

	if (const auto selfdestruct = Get<HistoryServiceSelfDestruct>()) {
		const auto at = std::get_if<TimeId>(&selfdestruct->destructAt);
		if (at && !*at) {
			const auto ttl = selfdestruct->timeToLive;
			if (const auto seconds = std::get_if<TimeId>(&ttl)) {
				armMediaDestroy(base::unixtime::now() + *seconds);
			} else {
				selfdestruct->destructAt = TimeToLiveSingleView();
			}
		}
	}
}

void HistoryItem::markReactionsRead() {
	if (_reactions) {
		_reactions->markRead();
	}
	_flags &= ~MessageFlag::HasUnreadReaction;
	_history->updateChatListEntry();
	_history->unreadReactions().erase(id);
	if (const auto topic = this->topic()) {
		topic->updateChatListEntry();
		topic->unreadReactions().erase(id);
	} else if (const auto sublist = this->savedSublist()) {
		sublist->updateChatListEntry();
		sublist->unreadReactions().erase(id);
	}
}

void HistoryItem::markPollVotesRead() {
	_flags &= ~MessageFlag::HasUnreadPollVote;
	_history->updateChatListEntry();
	_history->unreadPollVotes().erase(id);
	if (const auto topic = this->topic()) {
		topic->updateChatListEntry();
		topic->unreadPollVotes().erase(id);
	}
}

bool HistoryItem::markContentsRead(bool fromThisClient) {
	auto result = false;
	if (hasUnreadReaction()) {
		if (fromThisClient) {
			_history->owner().requestUnreadReactionsAnimation(this);
		}
		markReactionsRead();
		result = true;
	}
	if (isUnreadMention() || isIncomingUnreadMedia()) {
		markMediaAndMentionRead();
		result = true;
	}
	if (hasUnreadPollVote()) {
		markPollVotesRead();
		result = true;
	}
	return result;
}

void HistoryItem::setIsPinned(bool pinned) {
	_history->owner().histories().pendingMessages().forgetUnpin(fullId());
	const auto changed = (isPinned() != pinned);
	const auto guard = gsl::finally([&] {
		if (changed) {
			_history->owner().notifyItemDataChange(this);
		}
	});
	if (pinned) {
		_flags |= MessageFlag::Pinned;
		if (_flags & MessageFlag::StoryItem) {
			return;
		}

		auto &storage = _history->session().storage();
		const auto add = [&](MsgId topicRootId, PeerId monoforumPeerId) {
			storage.add(Storage::SharedMediaAddExisting(
				_history->peer->id,
				topicRootId,
				monoforumPeerId,
				Storage::SharedMediaType::Pinned,
				id,
				{ id, id },
				changed)); // incrementCount
		};
		add(MsgId(0), PeerId(0));
		if (_history->asForum()) {
			add(topicRootId(), PeerId(0));
		}
		if (const auto sublistPeer = sublistPeerId()) {
			add(MsgId(0), sublistPeer);
		}
		_history->setHasPinnedMessages(true);
		if (const auto topic = this->topic()) {
			topic->setHasPinnedMessages(true);
		}
		if (const auto sublist = this->savedSublist()) {
			sublist->setHasPinnedMessages(true);
		}
	} else {
		_flags &= ~MessageFlag::Pinned;
		if (!changed || (_flags & MessageFlag::StoryItem)) {
			return;
		}

		_history->session().storage().remove(Storage::SharedMediaRemoveOne(
			_history->peer->id,
			topicRootId(),
			sublistPeerId(),
			Storage::SharedMediaType::Pinned,
			id));
	}
}

void HistoryItem::setStoryInProfile(bool inProfile) {
	if (storyInProfile() == inProfile) {
		return;
	} else if (inProfile) {
		_flags |= MessageFlag::StoryInProfile;
	} else {
		_flags &= ~MessageFlag::StoryInProfile;
	}
	_history->owner().notifyItemDataChange(this);
}

void HistoryItem::returnSavedMedia() {
	if (!isEditingMedia()) {
		return;
	}
	const auto wasGrouped = history()->owner().groups().isGrouped(this);
	const auto data = Get<HistoryMessageSavedMediaData>();
	_media = std::move(data->media);
	setTextOrTranscription(data->text, data->transcription);
	clearSavedMedia();
	if (wasGrouped) {
		history()->owner().groups().refreshMessage(this, true);
	} else {
		history()->owner().requestItemViewRefresh(this);
		history()->owner().updateDependentMessages(this);
	}
}

void HistoryItem::savePreviousMedia() {
	AddComponents(HistoryMessageSavedMediaData::Bit());
	const auto data = Get<HistoryMessageSavedMediaData>();
	data->text = originalText();
	data->transcription = HistoryItemTranscription(this);
	data->media = _media ? _media->clone(this) : nullptr;
}

HistoryMessageContent HistoryItem::backupContent() {
	const auto component = Get<HistoryMessageReplyMarkup>();
	auto markup = component ? component->data : HistoryMessageMarkupData();
	for (auto &row : markup.rows) {
		for (auto &button : row) {
			button.requestId = 0;
		}
	}
	return {
		.text = originalText(),
		.transcription = HistoryItemTranscription(this),
		.media = (_media ? _media->clone(this) : nullptr),
		.markup = std::move(markup),
		.richPage = richPage(),
		.invertMedia = invertMedia(),
		.hideEdited = hideEditedBadge(),
	};
}

void HistoryItem::applyContent(HistoryMessageContent &&content) {
	const auto hasRichPage = (content.richPage != nullptr);

	removeFromSharedMediaIndex();

	if (content.invertMedia) {
		_flags |= MessageFlag::InvertMedia;
	} else {
		_flags &= ~MessageFlag::InvertMedia;
	}
	if (content.hideEdited) {
		_flags |= MessageFlag::HideEdited;
	} else {
		_flags &= ~MessageFlag::HideEdited;
	}

	_media = std::move(content.media);
	setReplyMarkup(std::move(content.markup));

	clearFullRichPage();
	if (hasRichPage) {
		setRichPage(content.richPage);
	} else {
		clearRichPage();
	}
	auto text = hasRichPage
		? Iv::FlattenRichPageSummary(content.richPage)
		: _media
		? std::move(content.text)
		: EnsureNonEmpty(content.text);
	setTextOrTranscription(std::move(text), std::move(content.transcription));
	addToSharedMediaIndex();

	finishEdition(-1);
}

bool HistoryItem::isEditingMedia() const {
	return Has<HistoryMessageSavedMediaData>();
}

const Data::Media *HistoryItem::savedMedia() const {
	const auto data = Get<HistoryMessageSavedMediaData>();
	return data ? data->media.get() : nullptr;
}

PaidPostType HistoryItem::paidType() const {
	return (_flags & MessageFlag::StarsPaidSuggested)
		? PaidPostType::Stars
		: (_flags & MessageFlag::TonPaidSuggested)
		? PaidPostType::Ton
		: PaidPostType::None;
}

void HistoryItem::clearSavedMedia() {
	RemoveComponents(HistoryMessageSavedMediaData::Bit());
}

bool HistoryItem::definesReplyKeyboard() const {
	if (IsAnchoredEphemeral(this)) {
		return false;
	} else if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
		if (markup->data.flags & ReplyMarkupFlag::Inline) {
			return (markup->data.flags & ReplyMarkupFlag::ForceReply);
		}
		return true;
	}

	// optimization: don't create markup component for the case
	// MTPDreplyKeyboardHide with flags = 0, assume it has f_zero flag
	return (_flags & MessageFlag::HasReplyMarkup);
}

ReplyMarkupFlags HistoryItem::replyKeyboardFlags() const {
	Expects(definesReplyKeyboard());

	if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
		return markup->data.flags;
	}

	// optimization: don't create markup component for the case
	// MTPDreplyKeyboardHide with flags = 0, assume it has f_zero flag
	return ReplyMarkupFlag::None;
}

void HistoryItem::addLogEntryOriginal(
		WebPageId localId,
		const QString &label,
		const TextWithEntities &content,
		PhotoData *photo,
		DocumentData *document) {
	Expects(isAdminLogEntry());

	AddComponents(HistoryMessageLogEntryOriginal::Bit());
	Get<HistoryMessageLogEntryOriginal>()->page = _history->owner().webpage(
		localId,
		label,
		content,
		photo,
		document);
}

void HistoryItem::setFactcheck(MessageFactcheck info) {
	if (!info) {
		if (Has<HistoryMessageFactcheck>()) {
			RemoveComponents(HistoryMessageFactcheck::Bit());
			history()->owner().requestItemResize(this);
		}
	} else {
		AddComponents(HistoryMessageFactcheck::Bit());
		const auto factcheck = Get<HistoryMessageFactcheck>();
		const auto textChanged = (factcheck->data.text != info.text);
		if (factcheck->data.hash == info.hash
			&& (info.needCheck || !factcheck->data.needCheck)) {
			return;
		} else if (textChanged
			|| factcheck->data.country != info.country
			|| factcheck->data.hash != info.hash) {
			factcheck->data = std::move(info);
			factcheck->requested = false;
			if (textChanged) {
				factcheck->page = nullptr;
			}
			history()->owner().requestItemResize(this);
		}
	}
}

bool HistoryItem::hasUnrequestedFactcheck() const {
	const auto factcheck = Get<HistoryMessageFactcheck>();
	return factcheck && factcheck->data.needCheck && !factcheck->requested;
}

TextWithEntities HistoryItem::factcheckText() const {
	if (const auto factcheck = Get<HistoryMessageFactcheck>()) {
		return factcheck->data.text;
	}
	return {};
}

const Api::SummaryEntry &HistoryItem::summaryEntry() const {
	if (!(_flags & MessageFlag::HasSummaryEntry)) {
		static const auto empty = Api::SummaryEntry();
		return empty;
	}
	return history()->session().api().transcribes().summary(this);
}

void HistoryItem::setHasSummaryEntry() {
	_flags |= MessageFlag::HasSummaryEntry;
}

PeerData *HistoryItem::specialNotificationPeer() const {
	return (mentionsMe() && !_history->peer->isUser())
		? from().get()
		: nullptr;
}

UserData *HistoryItem::viaBot() const {
	if (const auto via = Get<HistoryMessageVia>()) {
		return via->bot;
	}
	return nullptr;
}

bool HistoryItem::isGuestChatBotMessage() const {
	return (_flags & MessageFlag::GuestChatViaFrom);
}

UserData *HistoryItem::getMessageBot() const {
	if (const auto bot = viaBot()) {
		return bot;
	}
	auto bot = from()->asUser();
	if (!bot) {
		bot = _history->peer->asUser();
	}
	return (bot && bot->isBot()) ? bot : nullptr;
}

bool HistoryItem::hideLinks() const {
	return !out() && history()->peer->hideLinks();
}

bool HistoryItem::hideInlineKeyboard() const {
	using Flag = ReplyMarkupFlag;
	const auto markup = inlineReplyMarkup();
	// Only the client sets these flags, for its own Accept / Decline rows.
	const auto clientControls = Flag::SuggestionAccept
		| Flag::SuggestionDecline;
	if (!markup || (markup->data.flags & clientControls) || !hideLinks()) {
		return false;
	}
	if (const auto user = history()->peer->asUser()) {
		return !user->isBot() && !user->isContact();
	}
	return true;
}

bool HistoryItem::isHistoryEntry() const {
	return (_flags & MessageFlag::HistoryEntry);
}

bool HistoryItem::isAdminLogEntry() const {
	return (_flags & MessageFlag::AdminLogEntry);
}

bool HistoryItem::isFromScheduled() const {
	return isHistoryEntry()
		&& (_flags & MessageFlag::IsOrWasScheduled);
}

bool HistoryItem::isScheduled() const {
	return !isHistoryEntry()
		&& !isAdminLogEntry()
		&& (_flags & MessageFlag::IsOrWasScheduled);
}

TimeId HistoryItem::scheduleRepeatPeriod() const {
	const auto period = Get<HistoryMessageSchedulePeriod>();
	return period ? period->schedulePeriod : TimeId();
}

bool HistoryItem::isSponsored() const {
	return _flags & MessageFlag::Sponsored;
}

bool HistoryItem::canLookupMessageAuthor() const {
	return isRegular()
		&& !isService()
		&& _history->amMonoforumAdmin()
		&& _from->isChannel();
}

bool HistoryItem::skipNotification() const {
	if (isSilent() && (_flags & MessageFlag::IsContactSignUp)) {
		return true;
	} else if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (forwarded->imported) {
			return true;
		}
	} else if (canLookupMessageAuthor()) {
		return true;
	}
	return false;
}

bool HistoryItem::isUserpicSuggestion() const {
	return (_flags & MessageFlag::IsUserpicSuggestion);
}

bool HistoryItem::isSavedMusicItem() const {
	return (_flags & MessageFlag::SavedMusicItem);
}

BusinessShortcutId HistoryItem::shortcutId() const {
	return _shortcutId;
}

bool HistoryItem::isBusinessShortcut() const {
	return _shortcutId != 0;
}

bool HistoryItem::isWelcomeTemplate() const {
	return !isHistoryEntry()
		&& !isAdminLogEntry()
		&& (Data::IsWelcomeMsgId(id)
			|| history()->session().welcomeMessages().owns(this));
}

void HistoryItem::setRealShortcutId(BusinessShortcutId id) {
	_shortcutId = id;
}

void HistoryItem::setCustomServiceLink(ClickHandlerPtr link) {
	AddComponents(HistoryServiceCustomLink::Bit());
	Get<HistoryServiceCustomLink>()->link = std::move(link);
}

void HistoryItem::destroy() {
	_history->destroyMessage(this);
}

void HistoryItem::wipeText() {
	(void)_text.text.data();
	SecretChats::WipeAndClear(_text.text);
	_text.entities.clear();
	if (const auto translation = this->translation()) {
		auto &text = (TextWithEntities&)translation->text;
		(void)text.text.data();
		SecretChats::WipeAndClear(text.text);
		text.entities.clear();
	}
}

MsgId HistoryItem::notificationTopicRootId() const {
	const auto rootId = topicRootId();
	// A bot has no General topic, enforcing one would list it empty.
	const auto botGeneral = (rootId == Data::ForumTopic::kGeneralId)
		&& _history->peer->isBot();
	return (_history->asForum() && !botGeneral) ? rootId : MsgId();
}

not_null<Data::Thread*> HistoryItem::notificationThread() const {
	if (const auto rootId = notificationTopicRootId()) {
		return _history->asForum()->enforceTopicFor(rootId);
	}
	return _history;
}

Data::Thread *HistoryItem::maybeNotificationThread() const {
	if (const auto rootId = notificationTopicRootId()) {
		return _history->asForum()->topicFor(rootId);
	}
	return _history;
}

Data::ForumTopic *HistoryItem::topic() const {
	if (const auto rootId = topicRootId()) {
		if (const auto forum = _history->asForum()) {
			return forum->topicFor(rootId);
		}
	}
	return nullptr;
}

void HistoryItem::removeMainView(Data::ViewRemovalReason reason) {
	if (const auto view = mainView()) {
		_history->owner().notifyHistoryChangeDelayed(_history);
		view->removeFromBlock(reason);
	}
}

void HistoryItem::clearMainView() {
	_mainView = nullptr;
}

void HistoryItem::applyEdition(HistoryMessageEdition &&edition) {
	if (_isServiceMessage) {
		return;
	} else if (isTtlCoveredMedia()
		&& edition.mtpReactions
		&& !edition.useSameReactions) {
		return;
	}
	history()->session().ephemeralMessages().revertAnchored(this);

	int keyboardTop = -1;
	//if (!pendingResize()) {// #TODO edit bot message
	//	if (auto keyboard = inlineReplyKeyboard()) {
	//		int h = st::msgBotKbButton.margin + keyboard->naturalHeight();
	//		keyboardTop = _height - h + st::msgBotKbButton.margin - marginBottom();
	//	}
	//}

	const auto editingMedia = isEditingMedia();
	const auto updatingSavedLocalEdit = !edition.savePreviousMedia
		&& editingMedia;
	if (!editingMedia && edition.savePreviousMedia) {
		savePreviousMedia();
	}
	Assert(!updatingSavedLocalEdit || !isLocalUpdateMedia());

	const auto wasGrouped = !updatingSavedLocalEdit
		&& history()->owner().groups().isGrouped(this);

	if (edition.isEditHide) {
		_flags |= MessageFlag::HideEdited;
	} else {
		_flags &= ~MessageFlag::HideEdited;
	}
	if (edition.invertMedia) {
		_flags |= MessageFlag::InvertMedia;
	} else {
		_flags &= ~MessageFlag::InvertMedia;
	}

	if (edition.editDate != -1) {
		//_flags |= MTPDmessage::Flag::f_edit_date;
		if (!Has<HistoryMessageEdited>()) {
			AddComponents(HistoryMessageEdited::Bit());
		}
		auto edited = Get<HistoryMessageEdited>();
		edited->date = edition.editDate;
	}

	if (!edition.useSameMarkup) {
		setReplyMarkup(base::take(edition.replyMarkup));
	}
	if (!edition.useSameReactions) {
		updateReactions(edition.mtpReactions);
	}
	if (!edition.useSameViews) {
		changeViewsCount(edition.views);
	}
	if (!edition.useSameForwards) {
		setForwardsCount(edition.forwards);
	}
	const auto mediaCheck = edition.mtpMedia
		? CheckMessageMedia(*edition.mtpMedia)
		: MediaCheckResult::Good;
	if (updatingSavedLocalEdit) {
		Get<HistoryMessageSavedMediaData>()->media
			= (mediaCheck != MediaCheckResult::Unsupported
				&& edition.mtpMedia)
			? CreateMedia(this, *edition.mtpMedia)
			: nullptr;
	} else {
		removeFromSharedMediaIndex();
		if (mediaCheck == MediaCheckResult::Unsupported) {
			_media = nullptr;
			_flags &= ~MessageFlag::HasPostAuthor;
			_flags |= MessageFlag::Legacy;
		} else {
			refreshMedia(edition.mtpMedia);
			if (_flags & MessageFlag::Legacy) {
				_flags &= ~MessageFlag::Legacy;
			}
			if (_media && _media->location()) {
				RemoveComponents(HistoryServiceData::Bit());
			}
		}
	}
	const auto checkedMedia = updatingSavedLocalEdit
		? Get<HistoryMessageSavedMediaData>()->media.get()
		: _media.get();
	clearFullRichPage();
	if (edition.richPage) {
		setRichPage(edition.richPage);
	} else {
		clearRichPage();
	}
	auto updatedText = edition.richPage
		? Iv::FlattenRichPageSummary(edition.richPage)
		: (mediaCheck == MediaCheckResult::Unsupported)
		? UnsupportedMessageText()
		: checkedMedia
		? edition.textWithEntities
		: EnsureNonEmpty(edition.textWithEntities);
	auto serviceText = (!edition.richPage
		&& !checkedMedia
		&& edition.textWithEntities.empty()
		&& edition.mtpMedia)
		? prepareServiceTextForMessage(
			*edition.mtpMedia,
			edition.isMediaUnread)
		: PreparedServiceText();
	auto transcription = ParseSavedTranscription(
		edition.transcribed && !edition.richPage,
		updatedText.text,
		edition.transcriptionTimestamps,
		edition.mtpMedia);
	if (updatingSavedLocalEdit) {
		const auto saved = Get<HistoryMessageSavedMediaData>();
		saved->text = std::move(updatedText);
		saved->transcription = std::move(transcription);
	} else if (!serviceText.text.empty()) {
		setServiceText(std::move(serviceText));
		addToSharedMediaIndex();
	} else {
		setTextOrTranscription(
			std::move(updatedText),
			std::move(transcription));
		addToSharedMediaIndex();
	}
	if (!edition.useSameReplies) {
		if (!edition.replies.isNull) {
			if (checkRepliesPts(edition.replies)) {
				setReplies(base::take(edition.replies));
			}
		} else {
			clearReplies();
		}
	}

	if (!edition.useSameSuggest) {
		if (edition.suggest.exists) {
			if (!Has<HistoryMessageSuggestion>()) {
				AddComponents(HistoryMessageSuggestion::Bit());
			}
			auto suggest = Get<HistoryMessageSuggestion>();
			suggest->price = edition.suggest.price;
			suggest->date = edition.suggest.date;
			suggest->accepted = edition.suggest.accepted;
			suggest->rejected = edition.suggest.rejected;
			updateSuggestControls(suggest);
		} else {
			RemoveComponents(HistoryMessageSuggestion::Bit());
			updateSuggestControls(nullptr);
		}
	}

	if (edition.repeatPeriod) {
		if (!Has<HistoryMessageSchedulePeriod>()) {
			AddComponents(HistoryMessageSchedulePeriod::Bit());
		}
		const auto period = Get<HistoryMessageSchedulePeriod>();
		period->schedulePeriod = edition.repeatPeriod;
	} else {
		RemoveComponents(HistoryMessageSchedulePeriod::Bit());
	}

	applyTTL(edition.ttl);
	setFactcheck(FromMTP(this, edition.mtpFactcheck));

	if (!edition.fromRank.isEmpty()) {
		if (!Has<HistoryMessageFromRank>()) {
			AddComponents(HistoryMessageFromRank::Bit());
		}
		Get<HistoryMessageFromRank>()->rank = edition.fromRank;
	} else {
		RemoveComponents(HistoryMessageFromRank::Bit());
	}

	if (wasGrouped && !history()->owner().groups().isGrouped(this)) {
		history()->owner().groups().unregisterMessage(this);
	}

	finishEdition(keyboardTop);
}

void HistoryItem::applyChanges(not_null<Data::Story*> story) {
	Expects(_flags & MessageFlag::StoryItem);
	Expects(StoryIdFromMsgId(id) == story->id());

	_media = nullptr;
	setStoryFields(story);

	finishEdition(-1);
}

void HistoryItem::setStoryFields(not_null<Data::Story*> story) {
	if (const auto photo = story->photo()) {
		_media = std::make_unique<Data::MediaPhoto>(
			this,
			photo,
			Data::MediaPhoto::Args());
	} else if (const auto document = story->document()) {
		using Args = Data::MediaFile::Args;
		_media = std::make_unique<Data::MediaFile>(this, document, Args{});
	}
	setText(story->caption());
	if (story->pinnedToTop()) {
		_flags |= MessageFlag::Pinned;
	} else {
		_flags &= ~MessageFlag::Pinned;
	}
	if (story->inProfile()) {
		_flags |= MessageFlag::StoryInProfile;
	} else {
		_flags &= ~MessageFlag::StoryInProfile;
	}
}

void HistoryItem::applyEdition(const MTPDmessageService &message) {
	if (message.vaction().type() == mtpc_messageActionPhoneCall) {
		return;
	}
	const auto wasNfr = Get<HistoryServiceNoForwardsRequest>();
	const auto wasActionTaken = wasNfr && wasNfr->actionTaken;
	const auto wasSublist = savedSublist();
	const auto wasTopic = topic();
	const auto wasNotificationThread = maybeNotificationThread();
	if (message.vaction().type() == mtpc_messageActionHistoryClear) {
		const auto wasGrouped = history()->owner().groups().isGrouped(this);
		setReplyMarkup({}, true);
		removeFromSharedMediaIndex();
		const auto hadMedia = (_media != nullptr);
		_media = nullptr;
		if (hadMedia) {
			if (const auto views = Get<HistoryMessageViews>()) {
				refreshRepliesText(views);
			}
		}
		setTextValue({});
		changeViewsCount(-1);
		setForwardsCount(-1);
		if (wasGrouped) {
			history()->owner().groups().unregisterMessage(this);
		}
		if (const auto reply = Get<HistoryMessageReply>()) {
			reply->clearData(this);
		}
		clearDependencyMessage();
		unarmMediaDestroy();
		UpdateComponents(0);
		_flags &= ~MessageFlag::DisplayFromChecked;
		createServiceFromMtp(message);
		applyServiceDateEdition(message);
		finishEditionToEmpty();
	} else if (message.vaction().type() == mtpc_messageActionConferenceCall) {
		_isServiceMessage = true;
		removeFromSharedMediaIndex();
		const auto owner = &history()->owner();
		const auto &data = message.vaction().c_messageActionConferenceCall();
		const auto info = Data::ComputeCallData(owner, data);
		if (const auto user = history()->peer->asUser()) {
			if (const auto conferenceId = out() ? info.conferenceId : 0) {
				Core::App().calls().unregisterConferenceInvite(
					conferenceId,
					user,
					id,
					!out(),
					true);
			}
		}
		_media = nullptr;
		_media = std::make_unique<Data::MediaCall>(this, info);
		addToSharedMediaIndex();
		finishEdition(-1);
		_flags &= ~MessageFlag::DisplayFromChecked;

		updateReactions(message.vreactions());
	} else if (isService()) {
		removeFromSharedMediaIndex();
		if (const auto reply = Get<HistoryMessageReply>()) {
			reply->clearData(this);
		}
		clearDependencyMessage();
		unarmMediaDestroy();
		UpdateComponents(0);
		createServiceFromMtp(message);
		applyServiceDateEdition(message);
		addToSharedMediaIndex();
		finishEdition(-1);
		_flags &= ~MessageFlag::DisplayFromChecked;

		updateReactions(message.vreactions());
	}
	if (const auto nowNfr = Get<HistoryServiceNoForwardsRequest>()) {
		nowNfr->actionTaken = wasActionTaken;
	}
	const auto nowSublist = savedSublist();
	if (wasSublist && nowSublist != wasSublist) {
		wasSublist->removeOne(this);

		// removeOne() only drops the id from the message list, it does not
		// clear _lastMessage / _lastServerMessage / _chatListMessage. After
		// the switch History::itemRemoved() notifies only savedSublist(),
		// so the old sublist would keep a raw pointer to an item it never
		// hears about again.
		wasSublist->applyItemRemoved(id);
		if (nowSublist) {
			nowSublist->applyMaybeLast(this);
		}
	}
	const auto nowTopic = topic();
	if (wasTopic && nowTopic != wasTopic) {
		// createServiceFromMtp() above rebuilds the service data that
		// topicRootId() reads, so the item may have just left wasTopic -
		// which History::itemRemoved() would then never tell about it.
		wasTopic->applyItemRemoved(id);
		if (nowTopic) {
			nowTopic->applyMaybeLast(this);
		}
	}
	if (wasNotificationThread
		&& maybeNotificationThread() != wasNotificationThread) {
		wasNotificationThread->removeNotification(this);
	}
}

void HistoryItem::applyEdition(
		const QVector<MTPMessageExtendedMedia> &media) {
	if (const auto existing = this->media()) {
		if (existing->updateExtendedMedia(this, media)) {
			checkBuyButton();
			finishEdition(-1);
		}
	}
}

void HistoryItem::applyStreamedDraftFinish(const MTPDmessage &data) {
	using Flag = MessageFlag;
	const auto synced = Flag::MentionsMe
		| Flag::MediaIsUnread
		| Flag::Silent
		| Flag::HideEdited
		| Flag::IsOrWasScheduled
		| Flag::HasViews
		| Flag::EstimatedDate
		| Flag::TonPaidSuggested
		| Flag::StarsPaidSuggested
		| Flag::CanBeSummarized
		| Flag::GuestChatViaFrom;
	_flags = (_flags & ~synced)
		| (FlagsFromMTP(id, data.vflags().v, MessageFlags()) & synced);
	_date = data.vdate().v;
	_starsPaid = int(data.vpaid_message_stars().value_or_empty());
	_boostsApplied = data.vfrom_boosts_applied().value_or_empty();
	_effectId = data.veffect().value_or_empty();
	if (_effectId) {
		_history->owner().reactions().preloadEffectImageFor(_effectId);
	}
	if (isGuestChatBotMessage()) {
		_history->setHasGuestChatBotMessages();
	}
	applyInitialEffectWatched();

	if (const auto header = data.vreply_to()) {
		auto fields = ReplyFieldsFromMTP(this, *header);
		const auto was = Get<HistoryMessageReply>();
		// applySentMessage() moves the thread, see setReplyFields().
		fields.topMessageId = was ? was->topMessageId() : MsgId();
		fields.topicPost = (was && was->topicPost()) ? 1 : 0;
		if (was) {
			was->clearData(this);
			RemoveComponents(HistoryMessageReply::Bit());
		}
		AddComponents(HistoryMessageReply::Bit());
		const auto reply = Get<HistoryMessageReply>();
		reply->set(std::move(fields));
		reply->updateData(this);
	}
	if (const auto viaBotId = data.vvia_bot_id().value_or_empty()) {
		AddComponents(HistoryMessageVia::Bit());
		Get<HistoryMessageVia>()->create(&_history->owner(), viaBotId);
	}
	if (const auto visitor = data.vguestchat_via_from()) {
		AddComponents(HistoryMessageGuestChat::Bit());
		Get<HistoryMessageGuestChat>()->create(
			&_history->owner(),
			peerFromMTP(*visitor));
	}
	if (const auto botId = data.vvia_business_bot_id().value_or_empty()) {
		AddComponents(HistoryMessageSigned::Bit());
		const auto msgsigned = Get<HistoryMessageSigned>();
		msgsigned->viaBusinessBot = _history->owner().user(botId);
		msgsigned->author = msgsigned->viaBusinessBot->name();
	}
	if (const auto editDate = data.vedit_date().value_or_empty()) {
		AddComponents(HistoryMessageEdited::Bit());
		Get<HistoryMessageEdited>()->date = editDate;
	}
	if (const auto rank = data.vfrom_rank(); rank && !rank->v.isEmpty()) {
		AddComponents(HistoryMessageFromRank::Bit());
		Get<HistoryMessageFromRank>()->rank = qs(*rank);
	}
	auto reasons = Data::UnavailableReason::Extract(
		data.vrestriction_reason());
	const auto sensitive = ranges::find(
		reasons,
		true,
		&Data::UnavailableReason::sensitive);
	if (sensitive != end(reasons)) {
		reasons.erase(sensitive);
		flagSensitiveContent();
	}
	if (!reasons.empty()) {
		AddComponents(HistoryMessageRestrictions::Bit());
		Get<HistoryMessageRestrictions>()->reasons = std::move(reasons);
	}
	setReactions(data.vreactions());
	setFactcheck(FromMTP(this, data.vfactcheck()));
	if (const auto until = data.vreport_delivery_until_date()) {
		if (base::unixtime::now() < TimeId(until->v)) {
			_history->owner().histories().reportDelivery(this);
		}
	}
}

void HistoryItem::applySentMessage(const MTPDmessage &data) {
	if (_isServiceMessage) {
		return;
	}
	history()->session().ephemeralMessages().revertAnchored(this);

	if (data.is_invert_media()) {
		_flags |= MessageFlag::InvertMedia;
	} else {
		_flags &= ~MessageFlag::InvertMedia;
	}
	if (data.is_noforwards()) {
		_flags |= MessageFlag::NoForwards;
	} else {
		_flags &= ~MessageFlag::NoForwards;
	}

	const auto wasTypes = sharedMediaTypes();
	const auto wasTopicRootId = topicRootId();
	const auto wasSublistPeerId = sublistPeerId();
	updateSentContent(data);
	updateReplyMarkup(HistoryMessageMarkupData(data.vreply_markup()));
	updateForwardedInfo(data.vfwd_from());
	changeViewsCount(data.vviews().value_or(-1));
	if (const auto replies = data.vreplies()) {
		setReplies(HistoryMessageRepliesData(replies));
	} else {
		clearReplies();
	}
	setForwardsCount(data.vforwards().value_or(-1));
	if (const auto reply = data.vreply_to()) {
		reply->match([&](const MTPDmessageReplyHeader &data) {
			const auto replyToPeer = data.vreply_to_peer_id()
				? peerFromMTP(*data.vreply_to_peer_id())
				: PeerId();
			if (!replyToPeer || replyToPeer == history()->peer->id) {
				if (const auto replyToId = data.vreply_to_msg_id()) {
					if (!isService() && !Has<HistoryMessageReply>()) {
						AddComponents(HistoryMessageReply::Bit());
					}
					setReplyFields(
						replyToId->v,
						data.vreply_to_top_id().value_or(replyToId->v),
						data.is_forum_topic());
				}
			}
		}, [](const MTPDmessageReplyStoryHeader &data) {
		});
	}
	setPostAuthor(data.vpost_author().value_or_empty());
	contributeToSlowmode(data.vdate().v);
	if (isRegular() && wasTypes) {
		// addToSharedMediaIndex() below writes the message's current
		// (key, mask); this is its inverse. A type the message keeps at
		// an unchanged key must not be removed and re-added: onlyMatched
		// makes the removal skip an id no fetched slice holds while the
		// re-add still raises the count, and SharedMedia::remove fires a
		// removal event that every open shared-media viewer of that type
		// applies, so such a pair is at best count-neutral, never free.
		// A key move is different: SharedMedia keys the peer-wide list
		// by peerId alone, so the old and the new key meet there and the
		// removal must keep lowering its count to offset that re-add.
		const auto keyMoved = (topicRootId() != wasTopicRootId)
			|| (sublistPeerId() != wasSublistPeerId);
		const auto nowTypes = sharedMediaTypes();
		auto goneTypes = Storage::SharedMediaTypesMask();
		for (auto index = 0; index != Storage::kSharedMediaTypeCount; ++index) {
			const auto type = static_cast<Storage::SharedMediaType>(index);
			if (wasTypes.test(type) && (keyMoved || !nowTypes.test(type))) {
				goneTypes.set(type);
			}
		}
		if (goneTypes) {
			const auto onlyMatched = !keyMoved;
			_history->session().storage().remove(Storage::SharedMediaRemoveOne(
				_history->peer->id,
				wasTopicRootId,
				wasSublistPeerId,
				goneTypes,
				id,
				onlyMatched));
		}
	}
	addToSharedMediaIndex();
	setIsPinned(data.is_pinned());
	// Replacing media on an existing item does not extend loaded history.
	if (!isLocalUpdateMedia()) {
		addToMessagesIndex();
	}
	invalidateChatListEntry();
	if (const auto period = data.vttl_period(); period && period->v > 0) {
		applyTTL(data.vdate().v + period->v);
	} else {
		applyTTL(0);
	}
	_history->owner().notifyItemDataChange(this);
	_history->owner().requestItemTextRefresh(this);
	_history->owner().updateDependentMessages(this);
}

void HistoryItem::updateSentContent(const MTPDmessage &data) {
	if (_isServiceMessage) {
		return;
	}
	const auto text = TextWithEntities{
		qs(data.vmessage()),
		Api::EntitiesFromMTP(
			&_history->session(),
			data.ventities().value_or_empty())
	};
	updateSentContent(
		text,
		data.vmedia(),
		ParsedRichPage(&_history->session(), data.vrich_message()),
		nullptr,
		ParseSavedTranscription(
			data.is_transcribed(),
			text.text,
			data.vtranscription_timestamps(),
			data.vmedia()));
}

void HistoryItem::applySentMessage(
		const QString &text,
		const MTPDupdateShortSentMessage &data,
		bool wasAlready) {
	if (_isServiceMessage) {
		return;
	}
	const auto existingRichPage = Get<HistoryMessageRichPageSource>();
	updateSentContent({
		text,
		Api::EntitiesFromMTP(
			&_history->session(),
			data.ventities().value_or_empty())
		},
		data.vmedia(),
		existingRichPage ? existingRichPage->page : nullptr,
		(existingRichPage && existingRichPage->page)
			? existingRichPage->fullPage
			: nullptr);
	contributeToSlowmode(data.vdate().v);
	if (!wasAlready) {
		addToSharedMediaIndex();
		addToMessagesIndex();
	}
	invalidateChatListEntry();
	if (const auto period = data.vttl_period(); period && period->v > 0) {
		applyTTL(data.vdate().v + period->v);
	} else {
		applyTTL(0);
	}
}

void HistoryItem::updateSentContent(
		const TextWithEntities &textWithEntities,
		const MTPMessageMedia *media,
		const MTPRichMessage *richMessage) {
	if (_isServiceMessage) {
		return;
	}
	updateSentContent(
		textWithEntities,
		media,
		ParsedRichPage(&_history->session(), richMessage));
}

void HistoryItem::updateSentContent(
		const TextWithEntities &textWithEntities,
		const MTPMessageMedia *media,
		std::shared_ptr<const Iv::RichPage> richPage,
		std::shared_ptr<const Iv::RichPage> preservedFullPage,
		HistoryTranscription transcription) {
	if (_isServiceMessage || isEditingMedia()) {
		return;
	}
	const auto wasTranscription = Has<HistoryMessageTranscription>();
	const auto mediaCheck = media
		? CheckMessageMedia(*media)
		: MediaCheckResult::Good;
	if (mediaCheck == MediaCheckResult::Unsupported) {
		_flags &= ~MessageFlag::HasPostAuthor;
		_flags |= MessageFlag::Legacy;
		if (richPage) {
			setRichPage(richPage);
			if (preservedFullPage) {
				setFullRichPage(std::move(preservedFullPage));
			}
			setText(Iv::FlattenRichPageSummary(richPage));
		} else {
			clearRichPage();
			setText(UnsupportedMessageText());
		}
	} else {
		if (_flags & MessageFlag::Legacy) {
			_flags &= ~MessageFlag::Legacy;
		}
		if (richPage) {
			setRichPage(richPage);
			if (preservedFullPage) {
				setFullRichPage(std::move(preservedFullPage));
			}
			setText(Iv::FlattenRichPageSummary(richPage));
		} else {
			clearRichPage();
			setTextOrTranscription(
				textWithEntities,
				std::move(transcription));
		}
	}
	if (mediaCheck == MediaCheckResult::Unsupported) {
		_media = nullptr;
	} else if (_flags & MessageFlag::FromInlineBot) {
		if (!media || !_media || !_media->updateInlineResultMedia(*media)) {
			refreshSentMedia(media);
		}
		_flags &= ~MessageFlag::FromInlineBot;
	} else if (media || _media) {
		if (!media || !_media || !_media->updateSentMedia(*media)) {
			refreshSentMedia(media);
		}
	}
	const auto document = _media ? _media->document() : nullptr;
	if (document
		&& document->isVideoMessage()
		&& (Has<HistoryMessageTranscription>() != wasTranscription)) {
		history()->owner().requestItemViewRefresh(this);
	}
	history()->owner().requestItemResize(this);
}

void HistoryItem::updateForwardedInfo(const MTPMessageFwdHeader *fwd) {
	const auto forwarded = Get<HistoryMessageForwarded>();
	if (!fwd) {
		if (forwarded) {
			LOG(("API Error: Server removed forwarded information."));
		}
		return;
	} else if (!forwarded) {
		LOG(("API Error: Server added forwarded information."));
		return;
	}
	fwd->match([&](const MTPDmessageFwdHeader &data) {
		auto config = CreateConfig();
		FillForwardedInfo(config, data);
		setupForwardedComponent(config);
		history()->owner().requestItemResize(this);
	});
}

void HistoryItem::applyEditionToHistoryCleared() {
	const auto rootId = topicRootId();
	const auto topicPost = (rootId != Data::ForumTopic::kGeneralId);
	auto action = Api::SendAction(history());
	action.replyTo = FullReplyTo{
		.messageId = FullMsgId(_history->peer->id, topicPost ? rootId : 0),
		.topicRootId = rootId,
	};
	using Flag = MTPDmessageService::Flag;
	applyEdition(
		MTP_messageService(
			MTP_flags(Flag()
				| (topicPost ? Flag::f_reply_to : Flag())),
			MTP_int(id),
			peerToMTP(PeerId(0)), // from_id
			peerToMTP(_history->peer->id),
			MTPPeer(), // saved_peer_id
			NewMessageReplyHeader(action),
			MTP_int(date()),
			MTP_messageActionHistoryClear(),
			MTPMessageReactions(),
			MTPint() // ttl_period
		).c_messageService());
}

void HistoryItem::updateReplyMarkup(
		HistoryMessageMarkupData &&markup,
		bool ignoreSuggestButtons) {
	setReplyMarkup(std::move(markup), ignoreSuggestButtons);
}

void HistoryItem::contributeToSlowmode(TimeId realDate) {
	if (const auto channel = history()->peer->asChannel()) {
		if (out() && isRegular() && !isService()) {
			channel->growSlowmodeLastMessage(realDate ? realDate : date());
		}
	}
}

void HistoryItem::clearMediaAsExpired() {
	const auto media = this->media();
	if (!media || !media->ttlSeconds()) {
		return;
	}
	unarmMediaDestroy();
	const auto wasServiceMessage = _isServiceMessage;
	if (const auto document = media->document()) {
		document->clearLocalCache();

		applyEditionToHistoryCleared();
		_isServiceMessage = wasServiceMessage;
		auto text = (document->isVideoFile()
			? tr::lng_ttl_video_expired
			: document->isVoiceMessage()
			? tr::lng_ttl_voice_expired
			: document->isVideoMessage()
			? tr::lng_ttl_round_expired
			: tr::lng_message_empty)(tr::now, tr::marked);
		updateServiceText({ std::move(text) });
		_flags |= MessageFlag::ReactionsAllowed;
	} else if (const auto photo = media->photo()) {
		applyEditionToHistoryCleared();
		_isServiceMessage = wasServiceMessage;
		photo->clearLocalCache();
		updateServiceText({
			tr::lng_ttl_photo_expired(tr::now, tr::marked)
		});
		_flags |= MessageFlag::ReactionsAllowed;
	}
}

void HistoryItem::addToUnreadThings(HistoryUnreadThings::AddType type) {
	if (!isRegular()) {
		return;
	}
	const auto mention = isUnreadMention();
	const auto reaction = hasUnreadReaction();
	const auto pollVote = hasUnreadPollVote();
	if (!mention && !reaction && !pollVote) {
		return;
	}
	const auto topic = this->topic();
	const auto history = this->history();
	const auto changes = &history->session().changes();
	if (mention) {
		if (history->unreadMentions().add(id, type)) {
			changes->historyUpdated(
				history,
				Data::HistoryUpdate::Flag::UnreadMentions);
		}
		if (topic && topic->unreadMentions().add(id, type)) {
			changes->topicUpdated(
				topic,
				Data::TopicUpdate::Flag::UnreadMentions);
		}
	}
	if (reaction) {
		const auto sublist = this->savedSublist();
		const auto toHistory = history->unreadReactions().add(id, type);
		const auto toTopic = topic && topic->unreadReactions().add(id, type);
		const auto toSublist = sublist
			&& sublist->parentChat()
			&& sublist->unreadReactions().add(id, type);
		if (toHistory || toTopic || toSublist) {
			if (type == HistoryUnreadThings::AddType::New) {
				changes->messageUpdated(
					this,
					Data::MessageUpdate::Flag::NewUnreadReaction);
			}
			if (hasUnreadReaction()) {
				if (toHistory) {
					changes->historyUpdated(
						history,
						Data::HistoryUpdate::Flag::UnreadReactions);
				}
				if (toTopic) {
					changes->topicUpdated(
						topic,
						Data::TopicUpdate::Flag::UnreadReactions);
				}
				if (toSublist) {
					changes->sublistUpdated(
						sublist,
						Data::SublistUpdate::Flag::UnreadReactions);
				}
			}
		}
	}
	if (pollVote) {
		const auto toHistory = history->unreadPollVotes().add(id, type);
		const auto toTopic = topic
			&& topic->unreadPollVotes().add(id, type);
		if (toHistory || toTopic) {
			if (toHistory) {
				changes->historyUpdated(
					history,
					Data::HistoryUpdate::Flag::UnreadPollVotes);
			}
			if (toTopic) {
				changes->topicUpdated(
					topic,
					Data::TopicUpdate::Flag::UnreadPollVotes);
			}
		}
	}
}

void HistoryItem::destroyHistoryEntry() {
	if (isUnreadMention()) {
		history()->unreadMentions().erase(id);
		if (const auto topic = this->topic()) {
			topic->unreadMentions().erase(id);
		}
	}
	if (hasUnreadReaction()) {
		history()->unreadReactions().erase(id);
		if (const auto topic = this->topic()) {
			topic->unreadReactions().erase(id);
		} else if (const auto sublist = this->savedSublist()) {
			sublist->unreadReactions().erase(id);
		}
	}
	if (hasUnreadPollVote()) {
		history()->unreadPollVotes().erase(id);
		if (const auto topic = this->topic()) {
			topic->unreadPollVotes().erase(id);
		}
	}
	if (isRegular() && _history->peer->isMegagroup()) {
		if (const auto reply = Get<HistoryMessageReply>()) {
			changeReplyToTopCounter(reply, -1);
		}
	}
}

Storage::SharedMediaTypesMask HistoryItem::sharedMediaTypes() const {
	auto result = Storage::SharedMediaTypesMask{};
	const auto saved = Get<HistoryMessageSavedMediaData>();
	const auto media = saved ? saved->media.get() : _media.get();
	if (media) {
		result.set(media->sharedMediaTypes());
	}
	if (hasTextLinks()) {
		result.set(Storage::SharedMediaType::Link);
	}
	if (isPinned()) {
		result.set(Storage::SharedMediaType::Pinned);
	}
	return result;
}

void HistoryItem::indexAsNewItem() {
	if (isRegular()) {
		addToUnreadThings(HistoryUnreadThings::AddType::New);
	}
	addToSharedMediaIndex();
}

void HistoryItem::addToSharedMediaIndex() {
	if (isRegular()) {
		if (const auto types = sharedMediaTypes()) {
			_history->session().storage().add(Storage::SharedMediaAddNew(
				_history->peer->id,
				topicRootId(),
				sublistPeerId(),
				types,
				id,
				isNewestKnown()));
			if (types.test(Storage::SharedMediaType::Pinned)) {
				_history->setHasPinnedMessages(true);
				if (const auto topic = this->topic()) {
					topic->setHasPinnedMessages(true);
				}
				if (const auto sublist = this->savedSublist()) {
					sublist->setHasPinnedMessages(true);
				}
			}
		}
	}
}

void HistoryItem::removeFromSharedMediaIndex() {
	if (isRegular()) {
		if (const auto types = sharedMediaTypes()) {
			_history->session().storage().remove(
				Storage::SharedMediaRemoveOne(
					_history->peer->id,
					topicRootId(),
					sublistPeerId(),
					types,
					id));
		}
	}
}

void HistoryItem::addToMessagesIndex() {
	if (isRegular()) {
		if (const auto messages = _history->maybeMessages()) {
			if (isNewestKnown()) {
				messages->addNew(id);
			} else {
				messages->addExisting(id, { id, id }, true); // incrementCount
			}
		}
	}
}

bool HistoryItem::isNewestKnown() const {
	const auto last = _history->lastServerMessage();
	return last ? (last->id <= id) : _history->lastServerMessageKnown();
}

void HistoryItem::incrementReplyToTopCounter() {
	if (isRegular()
		&& (_history->peer->isMegagroup() || _history->peer->forum())) {
		_history->session().changes().messageUpdated(
			this,
			Data::MessageUpdate::Flag::ReplyToTopAdded);
		if (const auto reply = Get<HistoryMessageReply>()) {
			changeReplyToTopCounter(reply, 1);
		}
	}
}

void HistoryItem::changeReplyToTopCounter(
		not_null<HistoryMessageReply*> reply,
		int delta) {
	const auto topId = reply->topMessageId();
	if (!topId) {
		return;
	}
	const auto top = _history->owner().message(_history->peer->id, topId);
	if (!top) {
		return;
	}
	const auto from = displayFrom();
	const auto replier = from ? from->id : PeerId();
	top->changeRepliesCount(delta, replier);
	if (const auto original = top->lookupDiscussionPostOriginal()) {
		original->changeRepliesCount(delta, replier);
	}
}

QString HistoryItem::notificationHeader() const {
	if (isService()) {
		return QString();
	} else if (out() && isFromScheduled() && !_history->peer->isSelf()) {
		return tr::lng_from_you(tr::now);
	} else if (!_history->peer->isUser() && !isPostHidingAuthor()) {
		return from()->name();
	}
	return QString();
}

void HistoryItem::markEphemeralSent() {
	if (!(_flags & MessageFlag::BeingSent)) {
		return;
	}
	_flags &= ~MessageFlag::BeingSent;
	_history->owner().notifyItemDataChange(this);
	_history->owner().requestItemResize(this);
	_history->owner().requestItemRepaint(this);
}

void HistoryItem::markTextAppearingStarted() {
	_flags |= MessageFlag::TextAppearingStarted;
}

void HistoryItem::setRealId(MsgId newId) {
	Expects(isSending() || textAppearing());
	Expects(IsClientMsgId(id));

	const auto oldId = std::exchange(id, newId);
	_flags &= ~(MessageFlag::BeingSent | MessageFlag::Local);
	if (textAppearing()) {
		markTextAppearingStarted();
	}
	if (isBusinessShortcut()) {
		_date = 0;
	}
	if (isRegular()) {
		_history->unregisterClientSideMessage(this);
	}
	_history->owner().notifyItemIdChange({ fullId(), oldId });

	// We don't fire MessageUpdate::Flag::ReplyMarkup and update keyboard
	// in history widget, because it can't exist for an outgoing message.
	// Only inline keyboards can be in outgoing messages.
	if (const auto markup = inlineReplyMarkup()) {
		if (markup->inlineKeyboard) {
			markup->inlineKeyboard->updateMessageId();
		}
	}

	_history->owner().notifyItemDataChange(this);
	_history->owner().groups().refreshMessage(this);
	_history->owner().requestItemResize(this);
	_history->owner().requestItemRepaint(this);

	incrementReplyToTopCounter();
	_history->session().changes().messageUpdated(
		this,
		Data::MessageUpdate::Flag::NewMaybeAdded);

	if (out() && starsPaid()) {
		_history->session().credits().load(true);
	}
}

bool HistoryItem::canPin() const {
	if (!isRegular() || isService()) {
		return false;
	} else if (const auto m = media(); m && m->call()) {
		return false;
	}
	return _history->peer->canPinMessages();
}

bool HistoryItem::allowsSendNow() const {
	return !isService()
		&& isScheduled()
		&& !isSending()
		&& !hasFailed()
		&& !isEditingMedia()
		&& (paidType() == PaidPostType::None);
}

bool HistoryItem::allowsReschedule() const {
	return allowsSendNow() && !awaitingVideoProcessing();
}

bool HistoryItem::allowsForward() const {
	return !isService()
		&& (isRegular() || isEphemeral())
		&& !forbidsForward()
		&& history()->peer->allowsForwarding()
		&& (!_media || _media->allowsForward());
}

bool HistoryItem::isTooOldForEdit(TimeId now) const {
	return !_history->peer->canEditMessagesIndefinitely()
		&& !isScheduled()
		&& !isWelcomeTemplate()
		&& (now - date() >= _history->session().serverConfig().editTimeLimit);
}

bool HistoryItem::allowsEdit(TimeId now) const {
	const auto richPageSource = Get<HistoryMessageRichPageSource>();
	const auto richPage = BestRichPage(richPageSource);
	return !isService()
		&& canBeEdited()
		&& !isTooOldForEdit(now)
		&& (!richPage || richPageSource->canEdit)
		&& (!_media || _media->allowsEdit())
		&& !isLegacyMessage()
		&& !isEditingMedia()
		&& !IsAnchoredEphemeral(this)
		&& (paidType() == PaidPostType::None);
}

bool HistoryItem::allowsEditMedia() const {
	return !awaitingVideoProcessing()
		&& !richPage()
		&& (!_media || _media->allowsEditMedia() || _media->webpage())
		&& !isWelcomeTemplate();
}

bool HistoryItem::canBeEdited() const {
	if ((!isRegular()
			&& !isScheduled()
			&& !isBusinessShortcut()
			&& !isWelcomeTemplate())
		|| Has<HistoryMessageVia>()
		|| Has<HistoryMessageForwarded>()) {
		return false;
	}

	if (isWelcomeTemplate()) {
		return CanEditPeerInfo(_history->peer);
	}
	const auto peer = _history->peer;
	if (peer->isSelf()) {
		return true;
	} else if (const auto channel = peer->asChannel()) {
		if (isPost() && channel->canEditMessages()) {
			return true;
		} else if (out()) {
			if (isPost()) {
				return channel->canPostMessages();
			} else if (const auto topic = this->topic()) {
				return Data::CanSendAnything(topic);
			} else {
				return Data::CanSendAnything(channel);
			}
		} else {
			return false;
		}
	}
	return out();
}

bool HistoryItem::canStopPoll() const {
	return canBeEdited() && isRegular();
}

bool HistoryItem::forbidsForward() const {
	return (_flags & MessageFlag::NoForwards);
}

bool HistoryItem::forbidsSaving() const {
	if (forbidsForward()) {
		return true;
	} else if (_media && _media->ttlSeconds()) {
		return true;
	} else if (const auto invoice = _media ? _media->invoice() : nullptr) {
		return HasExtendedMedia(*invoice);
	}
	return isSecretCoveredMedia();
}

bool HistoryItem::isSecretCoveredMedia() const {
	const auto secret = _history->peer->asSecretChat();
	if (!secret || !_media) {
		return false;
	}
	const auto chat = _history->session().secretChats().chatByRawId(
		secret->rawId());
	return chat && chat->mediaCovered(id);
}

bool HistoryItem::allowsMediaDownloadControls() const {
	return !forbidsSaving()
		&& _history->peer->allowsForwarding()
		&& (!_media || _media->allowsForward());
}

bool HistoryItem::canDelete() const {
	if (isSponsored()) {
		return false;
	} else if (isSending()
		&& _history->owner().histories().inPaidSendBatch(fullId())) {
		return false;
	} else if (isEphemeral()) {
		return false;
	} else if (IsStoryMsgId(id)) {
		return false;
	} else if (isService() && !isRegular()) {
		return false;
	} else if (!_history->peer->isSecretChat() && topicRootId() == id) {
		return false;
	} else if (!isHistoryEntry()
		&& !isScheduled()
		&& !isBusinessShortcut()
		&& !isWelcomeTemplate()) {
		return false;
	}
	if (isWelcomeTemplate()) {
		return CanEditPeerInfo(_history->peer);
	}
	auto channel = _history->peer->asChannel();
	if (!channel) {
		return !isGroupMigrate();
	}

	if (id == 1) {
		return false;
	}
	if (channel->canDeleteMessages()) {
		return true;
	} else if (out() && !isService()) {
		return isPost() ? channel->canPostMessages() : true;
	}
	return false;
}

bool HistoryItem::canDeleteForEveryone(TimeId now) const {
	const auto peer = _history->peer;
	const auto &config = _history->session().serverConfig();
	const auto messageToMyself = peer->isSelf();
	const auto messageTooOld = messageToMyself
		? false
		: peer->isUser()
		? (now - date() >= config.revokePrivateTimeLimit)
		: (now - date() >= config.revokeTimeLimit);
	if (!isRegular() || messageToMyself || messageTooOld || isPost()) {
		return false;
	}
	if (peer->isChannel()) {
		return false;
	} else if (const auto user = peer->asUser()) {
		// Bots receive all messages and there is no sense in revoking them.
		// See https://github.com/telegramdesktop/tdesktop/issues/3818
		if ((user->isBot() && !user->isSupport())
			|| user->isInaccessible()) {
			return false;
		}
	}
	if (const auto media = this->media()) {
		if (!media->allowsRevoke(now)) {
			return false;
		}
	}
	if (!out()) {
		if (const auto chat = peer->asChat()) {
			if (!chat->canDeleteMessages()) {
				return false;
			}
		} else if (peer->isUser()) {
			return config.revokePrivateInbox;
		} else {
			return false;
		}
	}
	return true;
}

bool HistoryItem::canBeSelected() const {
	return (isRegular() || isEphemeral())
		&& !isService()
		&& !IsAnchoredEphemeral(this);
}

bool HistoryItem::suggestReport() const {
	if (out() || isService() || !isRegular() || IsAnchoredEphemeral(this)) {
		return false;
	} else if (_history->peer->isChannel()) {
		return true;
	} else if (const auto user = _history->peer->asUser()) {
		return user->isBot();
	}
	return false;
}

bool HistoryItem::suggestBanReport() const {
	const auto channel = _history->peer->asChannel();
	if (!channel || !channel->canRestrictParticipant(from())) {
		return false;
	}
	return !isPost() && !out();
}

bool HistoryItem::suggestDeleteAllReport() const {
	auto channel = _history->peer->asChannel();
	if (!channel || !channel->canDeleteMessages()) {
		return false;
	}
	return !isPost() && !out();
}

ChatRestriction HistoryItem::requiredSendRight() const {
	const auto media = this->media();
	if (media && media->game()) {
		return ChatRestriction::SendGames;
	}
	const auto photo = (media && !media->webpage())
		? media->photo()
		: nullptr;
	const auto document = (media && !media->webpage())
		? media->document()
		: nullptr;
	if (photo) {
		return ChatRestriction::SendPhotos;
	} else if (document) {
		return document->requiredSendRight();
	} else if (media && media->poll()) {
		return ChatRestriction::SendPolls;
	}
	return ChatRestriction::SendOther;
}

bool HistoryItem::requiresSendInlineRight() const {
	return Has<HistoryMessageVia>();
}

Data::SendError HistoryItem::errorTextForForward(
		not_null<Data::Thread*> to) const {
	const auto requiredRight = requiredSendRight();
	const auto requiresInline = requiresSendInlineRight();
	const auto peer = to->peer();
	constexpr auto kInline = ChatRestriction::SendInline;
	if (const auto error = Data::RestrictionError(peer, requiredRight)) {
		return error;
	} else if (requiresInline && !Data::CanSend(to, kInline)) {
		const auto forInline = Data::RestrictionError(peer, kInline);
		return forInline ? forInline : tr::lng_forward_cant(tr::now);
	} else if (const auto specific = errorTextForForwardIgnoreRights(to)) {
		return specific;
	} else if (!Data::CanSend(to, requiredRight, false)) {
		return tr::lng_forward_cant(tr::now);
	}
	return {};
}

Data::SendError HistoryItem::errorTextForForwardIgnoreRights(
		not_null<Data::Thread*> to) const {
	const auto peer = to->peer();
	if (_media
		&& _media->poll()
		&& _media->poll()->publicVotes()
		&& peer->isBroadcast()) {
		return tr::lng_restricted_send_public_polls(tr::now);
	} else if (_media
		&& _media->todolist()
		&& (peer->isBroadcast() || peer->isMonoforum())) {
		return tr::lng_restricted_send_todo_lists(tr::now);
	} else if (_media
		&& _media->invoice()
		&& _media->invoice()->isPaidMedia
		&& peer->isBroadcast()
		&& peer->isFullLoaded()
		&& !peer->asBroadcast()->canPostPaidMedia()) {
		return tr::lng_restricted_send_paid_media(tr::now);
	}
	return {};
}

const HistoryMessageTranslation *HistoryItem::translation() const {
	return Get<HistoryMessageTranslation>();
}

bool HistoryItem::translationShowRequiresCheck(LanguageId to) const {
	// Check if a call to translationShowRequiresRequest(to) is not a no-op.
	if (!to) {
		if (const auto translation = Get<HistoryMessageTranslation>()) {
			return (!translation->failed && translation->text.empty())
				|| translation->used;
		}
		return false;
	} else if (const auto translation = Get<HistoryMessageTranslation>()) {
		if (translation->to == to) {
			return !translation->used && !translation->text.empty();
		}
		return true;
	} else {
		return true;
	}
}

bool HistoryItem::translationShowRequiresRequest(LanguageId to) {
	// When changing be sure to reflect in translationShowRequiresCheck(to).
	if (!to) {
		if (const auto translation = Get<HistoryMessageTranslation>()) {
			if (!translation->failed && translation->text.empty()) {
				Assert(!translation->used);
				RemoveComponents(HistoryMessageTranslation::Bit());
			} else {
				translationToggle(translation, false);
			}
		}
		return false;
	} else if (const auto translation = Get<HistoryMessageTranslation>()) {
		if (translation->to == to) {
			translationToggle(translation, true);
			return false;
		}
		translationToggle(translation, false);
		translation->to = to;
		translation->requested = true;
		translation->failed = false;
		translation->text = {};
		translation->richPage = nullptr;
		return true;
	} else {
		AddComponents(HistoryMessageTranslation::Bit());
		const auto added = Get<HistoryMessageTranslation>();
		added->to = to;
		added->requested = true;
		return true;
	}
}

void HistoryItem::translationToggle(
		not_null<HistoryMessageTranslation*> translation,
		bool used) {
	if (translation->used != used && !translation->text.empty()) {
		translation->used = used;
		_history->owner().requestItemTextRefresh(this);
		_history->owner().updateDependentMessages(this);
	}
}

void HistoryItem::translationDone(LanguageId to, TextWithEntities result) {
	translationDone(to, std::move(result), nullptr);
}

void HistoryItem::translationDone(
		LanguageId to,
		std::shared_ptr<const Iv::RichPage> result) {
	auto summary = result
		? Iv::FlattenRichPageSummary(result)
		: TextWithEntities();
	translationDone(to, std::move(summary), std::move(result));
}

void HistoryItem::translationDone(
		LanguageId to,
		TextWithEntities result,
		std::shared_ptr<const Iv::RichPage> page) {
	const auto set = [&](not_null<HistoryMessageTranslation*> translation) {
		if (result.empty()) {
			translation->failed = true;
		} else {
			translation->text = std::move(result);
			translation->richPage = std::move(page);
			if (_history->translatedTo() == to) {
				translationToggle(translation, true);
			}
		}
	};
	if (const auto translation = Get<HistoryMessageTranslation>()) {
		if (translation->to == to && translation->text.empty()) {
			translation->requested = false;
			set(translation);
		}
	} else {
		AddComponents(HistoryMessageTranslation::Bit());
		const auto added = Get<HistoryMessageTranslation>();
		added->to = to;
		set(added);
	}
}

bool HistoryItem::canReact() const {
	if (!isRegular()) {
		return false;
	} else if (isService()) {
		return (_flags & MessageFlag::ReactionsAllowed);
	} else if (const auto media = this->media()) {
		if (media->call()) {
			return (_flags & MessageFlag::ReactionsAllowed);
		}
	}
	const auto peer = history()->peer;
	return (peer->isChat() || peer->isMegagroup())
		? !peer->amRestricted(ChatRestriction::SendReactions)
		: true;
}

void HistoryItem::addPaidReaction(
		int count,
		std::optional<PeerId> shownPeer) {
	Expects(count >= 0);
	Expects(_history->peer->isBroadcast() || isDiscussionPost());

	if (!_reactions) {
		_reactions = std::make_unique<Data::MessageReactions>(this);
	}
	_reactions->scheduleSendPaid(count, shownPeer);
	if (count > 0) {
		_history->owner().notifyItemDataChange(this);
	}
}

void HistoryItem::cancelScheduledPaidReaction() {
	if (_reactions) {
		_reactions->cancelScheduledPaid();
		_history->owner().notifyItemDataChange(this);
	}
}

Data::PaidReactionSend HistoryItem::startPaidReactionSending() {
	return _reactions
		? _reactions->startPaidSending()
		: Data::PaidReactionSend();
}

void HistoryItem::finishPaidReactionSending(
		Data::PaidReactionSend send,
		bool success) {
	Expects(_reactions != nullptr);

	_reactions->finishPaidSending(send, success);
	_history->owner().notifyItemDataChange(this);
}

void HistoryItem::toggleReaction(
		const Data::ReactionId &reaction,
		HistoryReactionSource source) {
	Expects(!reaction.paid());

	const auto addToRecent = (source == HistoryReactionSource::Selector);
	if (_reactions
		&& ranges::contains(_reactions->chosen(), reaction)) {
		_reactions->remove(reaction);
		if (_reactions->empty() && !_reactions->localPaidData()) {
			_reactions = nullptr;
			_flags &= ~MessageFlag::CanViewReactions;
		}
	} else if (!reactionsAreTags() && !canReact()) {
		return;
	} else if (!_reactions) {
		_reactions = std::make_unique<Data::MessageReactions>(this);
		const auto canViewReactions = !isDiscussionPost()
			&& (_history->peer->isChat() || _history->peer->isMegagroup());
		if (canViewReactions) {
			_flags |= MessageFlag::CanViewReactions;
		}
		_reactions->add(reaction, addToRecent);
	} else {
		_reactions->add(reaction, addToRecent);
	}
	_history->owner().notifyItemDataChange(this);
}

bool HistoryItem::removeReactionsFromParticipant(
		not_null<PeerData*> participant,
		const Data::ReactionId &reaction) {
	if (!_reactions) {
		return false;
	}
	const auto hadUnread = hasUnreadReaction();
	if (!_reactions->removeFromParticipant(participant, reaction)) {
		return false;
	}
	if (_reactions->empty() && !_reactions->localPaidData()) {
		_reactions = nullptr;
		_flags &= ~MessageFlag::CanViewReactions;
	}
	if (hadUnread && (!_reactions || !_reactions->hasUnread())) {
		markReactionsRead();
	}
	_history->owner().notifyItemDataChange(this);
	return true;
}

auto HistoryItem::reactionParticipantsHandler(const Data::ReactionId &filter)
-> Fn<void(const MTPDmessages_messageReactionsList&)> {
	if (!canViewReactions()
		|| reactionsAreTags()
		|| _history->peer->isUser()) {
		return {};
	}
	return _reactions->reactionParticipantsHandler(filter);
}

auto HistoryItem::reactionParticipants(const Data::ReactionId &id) const
-> const std::vector<not_null<PeerData*>> & {
	static const auto kEmpty = std::vector<not_null<PeerData*>>();
	return _reactions ? _reactions->reactionParticipants(id) : kEmpty;
}

void HistoryItem::updateReactionsUnknown() {
	_reactionsLastRefreshed = 1;
}

const std::vector<Data::MessageReaction> &HistoryItem::reactions() const {
	static const auto kEmpty = std::vector<Data::MessageReaction>();
	return _reactions ? _reactions->list() : kEmpty;
}

std::vector<Data::MessageReaction> HistoryItem::reactionsWithLocal() const {
	if (!_reactions) {
		return {};
	}
	auto result = _reactions->list();
	const auto i = ranges::find(
		result,
		Data::ReactionId::Paid(),
		&Data::MessageReaction::id);
	if (const auto local = _reactions->localPaidCount()) {
		if (i != end(result)) {
			i->my = true;
			i->count += local;
			if (i != begin(result)) {
				std::rotate(begin(result), i, i + 1);
			}
		} else {
			result.insert(begin(result), Data::MessageReaction{
				.id = Data::ReactionId::Paid(),
				.count = local,
				.my = true,
			});
		}
	} else if (i != end(result) && i != begin(result)) {
		std::rotate(begin(result), i, i + 1);
	}
	return result;
}

int HistoryItem::reactionsPaidScheduled() const {
	return _reactions ? _reactions->scheduledPaid() : 0;
}

PeerId HistoryItem::reactionsLocalShownPeer() const {
	return _reactions
		? _reactions->localPaidShownPeer()
		: _history->session().userPeerId();
}

bool HistoryItem::reactionsAreTags() const {
	return _flags & MessageFlag::ReactionsAreTags;
}

auto HistoryItem::recentReactions() const
-> const base::flat_map<
		Data::ReactionId,
		std::vector<Data::RecentReaction>> & {
	static const auto kEmpty = base::flat_map<
		Data::ReactionId,
		std::vector<Data::RecentReaction>>();
	return _reactions ? _reactions->recent() : kEmpty;
}

auto HistoryItem::topPaidReactionsWithLocal() const
-> std::vector<Data::MessageReactionsTopPaid> {
	if (!_reactions) {
		return {};
	}
	using TopPaid = Data::MessageReactionsTopPaid;
	auto result = _reactions->topPaid();
	const auto i = ranges::find_if(
		result,
		[](const TopPaid &entry) { return entry.my != 0; });
	const auto peerForMine = [&] {
		const auto peerId = _reactions->localPaidShownPeer();
		return peerId ? history()->owner().peer(peerId).get() : nullptr;
	};
	if (const auto local = _reactions->localPaidCount()) {
		const auto top = [&](int mine) {
			return ranges::count_if(result, [&](const TopPaid &entry) {
				return !entry.my && entry.count >= mine;
			}) < 3;
		};
		if (i != end(result)) {
			i->count += local;
			i->peer = peerForMine();
			i->top = top(i->count) ? 1 : 0;
		} else {
			result.push_back({
				.peer = peerForMine(),
				.count = uint32(local),
				.top = uint32(top(local) ? 1 : 0),
				.my = uint32(1),
			});
		}
	} else if (i != end(result)) {
		i->peer = peerForMine();
	}
	return result;
}

bool HistoryItem::canViewReactions() const {
	return (_flags & MessageFlag::CanViewReactions)
		&& _reactions
		&& !_reactions->list().empty();
}

std::vector<Data::ReactionId> HistoryItem::chosenReactions() const {
	return _reactions
		? _reactions->chosen()
		: std::vector<Data::ReactionId>();
}

Data::ReactionId HistoryItem::lookupUnreadReaction(
		not_null<UserData*> from) const {
	if (!_reactions) {
		return {};
	}
	for (const auto &[id, list] : _reactions->recent()) {
		const auto i = ranges::find(
			list,
			from,
			&Data::RecentReaction::peer);
		if (i != end(list) && i->unread) {
			return id;
		}
	}
	return {};
}

QByteArray HistoryItem::lookupUnreadPollVote(
		not_null<PeerData*> from) const {
	const auto poll = LookupNotificationPoll(this);
	if (!poll) {
		return {};
	}
	for (const auto &answer : poll->answers) {
		if (ranges::contains(answer.recentVoters, from)) {
			return answer.option;
		}
	}
	return {};
}

crl::time HistoryItem::lastReactionsRefreshTime() const {
	return _reactionsLastRefreshed;
}

bool HistoryItem::hasDirectLink() const {
	return isRegular() && _history->peer->isChannel();
}

bool HistoryItem::changesWallPaper() const {
	if (const auto media = _media.get()) {
		return media->paper() != nullptr;
	}
	return Has<HistoryServiceSameBackground>();
}

FullMsgId HistoryItem::fullId() const {
	return FullMsgId(_history->peer->id, id);
}

GlobalMsgId HistoryItem::globalId() const {
	return { fullId(), _history->session().uniqueId() };
}

Data::MessagePosition HistoryItem::position() const {
	return { .fullId = fullId(), .date = date() };
}

bool HistoryItem::computeDropForwardedInfo() const {
	const auto media = this->media();
	return (media && media->dropForwardedInfo())
		|| (_history->peer->isSelf()
			&& !Has<HistoryMessageForwarded>()
			&& (!media || !media->forceForwardedInfo()));
}

bool HistoryItem::inThread(MsgId rootId) const {
	return (replyToTop() == rootId)
		|| (topicRootId() == rootId);
}

not_null<PeerData*> HistoryItem::author() const {
	return (isPostHidingAuthor() && !isSponsored())
		? _history->peer
		: from();
}

TimeId HistoryItem::originalDate() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalDate;
	}
	return date();
}

PeerData *HistoryItem::originalSender() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalSender;
	}
	const auto peer = _history->peer;
	return peer->isBroadcast() ? peer : from();
}

const HiddenSenderInfo *HistoryItem::originalHiddenSenderInfo() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalHiddenSenderInfo.get();
	}
	return nullptr;
}

const HiddenSenderInfo *HistoryItem::displayHiddenSenderInfo() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->savedFromHiddenSenderInfo
			? forwarded->savedFromHiddenSenderInfo.get()
			: forwarded->originalHiddenSenderInfo.get();
	}
	return nullptr;
}

bool HistoryItem::showForwardsFromSender(
		not_null<const HistoryMessageForwarded*> forwarded) const {
	const auto peer = history()->peer;
	return !forwarded->story
		&& (peer->isSelf()
			|| peer->isRepliesChat()
			|| peer->isVerifyCodes()
			|| forwarded->imported);
}

bool HistoryItem::displayForwardedFrom() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (forwarded->story) {
			return true;
		} else if (showForwardsFromSender(forwarded)) {
			return forwarded->savedFromHiddenSenderInfo
				|| (forwarded->savedFromSender
					&& (forwarded->savedFromSender
						!= forwarded->originalSender));
		}
		if (const auto sender = discussionPostOriginalSender()) {
			if (sender == forwarded->originalSender) {
				return false;
			}
		}
		const auto media = this->media();
		return !media || !media->dropForwardedInfo();
	}
	return false;
}

not_null<PeerData*> HistoryItem::fromOriginal() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (forwarded->originalSender) {
			if (const auto user = forwarded->originalSender->asUser()) {
				return user;
			}
		}
	}
	return from();
}

QString HistoryItem::originalPostAuthor() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalPostAuthor;
	} else if (const auto msgsigned = Get<HistoryMessageSigned>()) {
		if (!msgsigned->isAnonymousRank && !msgsigned->viaBusinessBot) {
			return msgsigned->author;
		}
	}
	return QString();
}

QString HistoryItem::fromRank() const {
	if (const auto component = Get<HistoryMessageFromRank>()) {
		return component->rank;
	}
	return QString();
}

MsgId HistoryItem::originalId() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->originalId;
	}
	return id;
}

const TextWithEntities &HistoryItem::originalText() const {
	static const auto kEmpty = TextWithEntities();
	return (isService()
		|| SecretChats::ExpiredItem(
		this)) ? kEmpty : _text;
}

const TextWithEntities &HistoryItem::translatedText() const {
	if (isService() || SecretChats::ExpiredItem(this)) {
		static const auto kEmpty = TextWithEntities();
		return kEmpty;
	} else if (const auto translation = this->translation()
		; translation
		&& translation->used
		&& (translation->to == history()->translatedTo())) {
		return translation->text;
	} else {
		return originalText();
	}
}

TextWithEntities HistoryItem::translatedTextWithLocalEntities() const {
	if (isService()) {
		return {};
	}
	auto result = withLocalEntities(translatedText());

	if (hideLinks()) {
		const auto isUrl = [](const EntityInText &entity) {
			const auto type = entity.type();
			return (type == EntityType::Mention)
				|| (type == EntityType::Hashtag)
				|| (type == EntityType::Cashtag)
				|| (type == EntityType::Url)
				|| (type == EntityType::CustomUrl);
		};
		const auto from = ranges::remove_if(result.entities, isUrl);
		if (from != result.entities.end()) {
			result.entities.erase(from, result.entities.end());
			setHasHiddenLinks(true);
		}
	}

	return result;
}

auto HistoryItem::translatedRichPage() const
-> std::shared_ptr<const Iv::RichPage> {
	const auto original = richPage();
	if (!original) {
		return nullptr;
	} else if (const auto translation = this->translation()
		; translation
		&& translation->used
		&& translation->richPage
		&& (translation->to == history()->translatedTo())) {
		return translation->richPage;
	}
	return original;
}

void HistoryItem::setHasHiddenLinks(bool has) const {
	if (has) {
		_flags |= MessageFlag::HasHiddenLinks;
	} else {
		_flags &= ~MessageFlag::HasHiddenLinks;
	}
}

bool HistoryItem::hasHiddenLinks() const {
	return _flags & MessageFlag::HasHiddenLinks;
}

TextForMimeData HistoryItem::clipboardText() const {
	return isService()
		? TextForMimeData()
		: TextForMimeData::WithExpandedLinks(translatedText());
}

bool HistoryItem::changeViewsCount(int count) {
	const auto views = Get<HistoryMessageViews>();
	if (!views
		|| views->views.count == count
		|| (count >= 0 && views->views.count > count)) {
		return false;
	}

	views->views.count = count;
	return true;
}

bool HistoryItem::changeForwardsCount(int count) {
	const auto views = Get<HistoryMessageViews>();
	if (!views
		|| views->forwardsCount == count
		|| (count >= 0 && views->forwardsCount > count)) {
		return false;
	}

	views->forwardsCount = count;
	return true;
}

void HistoryItem::setForwardsCount(int count) {
	if (changeForwardsCount(count)) {
		history()->owner().notifyItemDataChange(this);
	}
}

void HistoryItem::setPostAuthor(const QString &postAuthor) {
	auto msgsigned = Get<HistoryMessageSigned>();
	if (msgsigned && msgsigned->viaBusinessBot) {
		return;
	} else if (postAuthor.isEmpty()) {
		if (!msgsigned) {
			return;
		}
		RemoveComponents(HistoryMessageSigned::Bit());
		history()->owner().requestItemResize(this);
		return;
	}
	if (!msgsigned) {
		AddComponents(HistoryMessageSigned::Bit());
		msgsigned = Get<HistoryMessageSigned>();
	} else if (msgsigned->author == postAuthor) {
		return;
	}
	msgsigned->author = postAuthor;
	msgsigned->isAnonymousRank = !isDiscussionPost()
		&& this->author()->isMegagroup();
	history()->owner().requestItemResize(this);
}

void HistoryItem::setReplies(HistoryMessageRepliesData &&data, bool notify) {
	if (data.isNull) {
		return;
	}
	auto views = Get<HistoryMessageViews>();
	if (!views) {
		AddComponents(HistoryMessageViews::Bit());
		views = Get<HistoryMessageViews>();
	}
	const auto &repliers = data.recentRepliers;
	const auto count = data.repliesCount;
	const auto channelId = data.channelId;
	const auto readTillId = data.readMaxId
		? std::max({
			views->commentsInboxReadTillId.bare,
			data.readMaxId.bare,
			int64(1),
		})
		: views->commentsInboxReadTillId;
	const auto maxId = data.maxId ? data.maxId : views->commentsMaxId;
	const auto countChanged = (views->replies.count != count);
	const auto megagroupChanged = (views->commentsMegagroupId != channelId);
	const auto recentChanged = (views->recentRepliers != repliers);
	if (!countChanged
		&& !megagroupChanged
		&& !recentChanged
		&& views->commentsInboxReadTillId == readTillId
		&& views->commentsMaxId == maxId) {
		return;
	}
	views->replies.count = count;
	if (recentChanged) {
		views->recentRepliers = repliers;
	}
	views->commentsMegagroupId = channelId;
	views->commentsInboxReadTillId = readTillId;
	views->commentsMaxId = maxId;
	if (!notify) {
		// Called while the item is still being constructed: fill the cached
		// text, but publish nothing about an item that does not exist yet.
		updateRepliesText(views);
	} else if (countChanged || megagroupChanged) {
		refreshRepliesText(views, megagroupChanged);
	} else {
		history()->owner().requestItemRepaint(this);
	}
}

void HistoryItem::clearReplies() {
	auto views = Get<HistoryMessageViews>();
	if (!views) {
		return;
	}
	const auto viewsPart = views->views;
	if (viewsPart.count < 0) {
		RemoveComponents(HistoryMessageViews::Bit());
	} else {
		*views = HistoryMessageViews();
		views->views = viewsPart;
	}
	history()->owner().requestItemResize(this);
}

bool HistoryItem::updateRepliesText(not_null<HistoryMessageViews*> views) {
	if (!views->commentsMegagroupId) {
		return false;
	}
	views->replies.text = (views->replies.count > 0)
		? tr::lng_comments_open_count(
			tr::now,
			lt_count_short,
			views->replies.count)
		: tr::lng_comments_open_none(tr::now);
	views->replies.textWidth = st::semiboldFont->width(
		views->replies.text);
	views->repliesSmall.text = (views->replies.count > 0)
		? Lang::FormatCountToShort(views->replies.count).string
		: QString();
	const auto hadText = (views->repliesSmall.textWidth > 0);
	views->repliesSmall.textWidth = (views->replies.count > 0)
		? st::semiboldFont->width(views->repliesSmall.text)
		: 0;
	const auto hasText = (views->repliesSmall.textWidth > 0);
	return (hasText != hadText);
}

void HistoryItem::refreshRepliesText(
		not_null<HistoryMessageViews*> views,
		bool forceResize) {
	if (updateRepliesText(views)) {
		forceResize = true;
	}
	if (forceResize) {
		history()->owner().requestItemResize(this);
	} else {
		history()->owner().requestItemRepaint(this);
	}
}

void HistoryItem::changeRepliesCount(int delta, PeerId replier) {
	const auto views = Get<HistoryMessageViews>();
	const auto limit = HistoryMessageViews::kMaxRecentRepliers;
	if (!views) {
		return;
	}

	// Update full count.
	if (views->replies.count < 0) {
		return;
	}
	views->replies.count = std::max(views->replies.count + delta, 0);
	if (replier && views->commentsMegagroupId) {
		if (delta < 0) {
			views->recentRepliers.erase(
				ranges::remove(views->recentRepliers, replier),
				end(views->recentRepliers));
		} else if (!ranges::contains(views->recentRepliers, replier)) {
			views->recentRepliers.insert(views->recentRepliers.begin(), replier);
			while (views->recentRepliers.size() > limit) {
				views->recentRepliers.pop_back();
			}
		}
	}
	refreshRepliesText(views);
	history()->owner().notifyItemDataChange(this);
}

void HistoryItem::setReplyFields(
		MsgId replyTo,
		MsgId replyToTop,
		bool isForumPost) {
	if (isScheduled()) {
		return;
	}
	const auto wasTopic = topic();
	if (const auto data = GetServiceDependentData()) {
		if ((data->topId != replyToTop) && !IsServerMsgId(data->topId)) {
			data->topId = replyToTop;
			if (isForumPost) {
				data->topicPost = true;
			}
		}
	} else if (const auto reply = Get<HistoryMessageReply>()) {
		const auto increment = (reply->topMessageId() != replyToTop)
			&& !IsServerMsgId(reply->topMessageId());
		reply->updateFields(this, replyTo, replyToTop, isForumPost);
		if (increment) {
			incrementReplyToTopCounter();
		}
	}
	if (const auto topic = this->topic()) {
		topic->maybeSetLastMessage(this);
	}
	if (wasTopic && wasTopic != this->topic()) {
		// The reply fields decide topicRootId(), so the item may have just
		// left wasTopic. History::itemRemoved() later notifies only the
		// current topic(), so without this the old one keeps a raw pointer
		// to an item it will never hear about again.
		wasTopic->applyItemRemoved(id);
	}
}

void HistoryItem::applyReplyTo(MsgId replyTo) {
	if (Has<HistoryMessageReply>()) {
		setReplyFields(replyTo, MsgId(), false);
		return;
	}
	_flags |= MessageFlag::HasReplyInfo;
	AddComponents(HistoryMessageReply::Bit());
	const auto reply = Get<HistoryMessageReply>();
	reply->set(
		ReplyFields{
			.messageId = replyTo,
		});
	reply->updateData(this);
	_history->owner().requestItemViewRefresh(this);
}

void HistoryItem::updateDate(TimeId newDate) {
	if (canUpdateDate() && _date != newDate) {
		_date = newDate;
		_history->owner().requestItemViewRefresh(this);
	}
}

bool HistoryItem::canUpdateDate() const {
	return isScheduled() || (isSending() && _history->peer->isSecretChat());
}

void HistoryItem::applyTTL(TimeId destroyAt) {
	if (destroyAt && isTtlCoveredMedia()) {
		const auto selfdestruct = Get<HistoryServiceSelfDestruct>();
		const auto armed = selfdestruct
			? std::get_if<TimeId>(&selfdestruct->destructAt)
			: nullptr;
		if (armed && *armed > 0) {
			return;
		}
	}
	const auto previousDestroyAt = std::exchange(_ttlDestroyAt, destroyAt);
	if (previousDestroyAt) {
		_history->owner().unregisterMessageTTL(previousDestroyAt, this);
	}
	if (!_ttlDestroyAt) {
		return;
	} else if (base::unixtime::now() >= _ttlDestroyAt) {
		const auto session = &_history->session();
		crl::on_main(
			session,
			[session, id = fullId()]{
			if (const auto item = session->data().message(id)) {
				session->data().destroyMessageWithCacheCleanup(item);
				session->data()
					.sendHistoryChangeNotifications();
			}
		});
	} else {
		_history->owner().registerMessageTTL(_ttlDestroyAt, this);
	}
}

void HistoryItem::replaceBuyWithReceiptInMarkup() {
	if (const auto markup = inlineReplyMarkup()) {
		for (auto &row : markup->data.rows) {
			for (auto &button : row) {
				if (button.type == HistoryMessageMarkupButton::Type::Buy) {
					const auto receipt = tr::lng_payments_receipt_button(tr::now);
					if (button.text != receipt) {
						button.text = receipt;
						if (markup->inlineKeyboard) {
							markup->inlineKeyboard = nullptr;
							_history->owner().requestItemResize(this);
						}
					}
				}
			}
		}
	}
}

bool HistoryItem::isUploading() const {
	return _media && _media->uploading();
}

bool HistoryItem::hasRealFromId() const {
	return !isPost() || (_flags & MessageFlag::HasFromId);
}

bool HistoryItem::isPostHidingAuthor() const {
	if (!isPost()) {
		return false;
	} else if (const auto channel = _history->peer->asBroadcast()) {
		return !channel->signatureProfiles();
	}
	return false; // Should not happen, I guess.
}

bool HistoryItem::isPostShowingAuthor() const {
	return isPost() && !isPostHidingAuthor();
}

bool HistoryItem::isRegular() const {
	return isHistoryEntry() && !isLocal();
}

int HistoryItem::viewsCount() const {
	if (const auto views = Get<HistoryMessageViews>()) {
		return std::max(views->views.count, 0);
	}
	return hasViews() ? 1 : -1;
}

int HistoryItem::repliesCount() const {
	if (const auto views = Get<HistoryMessageViews>()) {
		if (!checkDiscussionLink(views->commentsMegagroupId)) {
			return 0;
		}
		return std::max(views->replies.count, 0);
	}
	return 0;
}

bool HistoryItem::repliesAreComments() const {
	if (const auto views = Get<HistoryMessageViews>()) {
		return (views->commentsMegagroupId != 0)
			&& checkDiscussionLink(views->commentsMegagroupId);
	}
	return false;
}

bool HistoryItem::externalReply() const {
	if (!_history->peer->isRepliesChat()) {
		return false;
	} else if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->savedFromPeer && forwarded->savedFromMsgId;
	}
	return false;
}

bool HistoryItem::hasUnpaidContent() const {
	if (const auto media = _media.get()) {
		if (const auto invoice = media->invoice()) {
			return HasUnpaidMedia(*invoice);
		}
	}
	return false;
}

void HistoryItem::sendFailed() {
	Expects(_flags & MessageFlag::BeingSent);
	Expects(!(_flags & MessageFlag::SendingFailed));

	_flags = (_flags | MessageFlag::SendingFailed) & ~MessageFlag::BeingSent;
	_history->owner().notifyItemDataChange(this);
	_history->session().changes().historyUpdated(
		_history,
		Data::HistoryUpdate::Flag::ClientSideMessages);
}

void HistoryItem::markSent() {
	const auto all = MessageFlag::BeingSent | MessageFlag::SendingFailed;
	const auto was = (_flags & all);
	if (!was) {
		return;
	}
	_flags &= ~all;
	_history->owner().notifyItemDataChange(this);
	_history->updateChatListEntry();
	if (was & MessageFlag::SendingFailed) {
		_history->session().changes().historyUpdated(
			_history,
			Data::HistoryUpdate::Flag::ClientSideMessages);
	}
}

bool HistoryItem::needCheck() const {
	return (out() && !isEmpty())
		|| (!isRegular() && _history->peer->isSelf());
}

bool HistoryItem::isService() const {
	return Has<HistoryServiceData>();
}

bool HistoryItem::unread(not_null<Data::Thread*> thread) const {
	// Messages from myself are always read, unless scheduled.
	if (_history->peer->isSelf() && !isFromScheduled()) {
		return false;
	}

	// All messages in converted chats are always read.
	if (_history->peer->migrateTo()) {
		return false;
	}

	if (isRegular()) {
		if (!thread->isServerSideUnread(this)) {
			return false;
		}
		if (out()) {
			if (const auto user = _history->peer->asUser()) {
				if (user->isBot() && !user->isSupport()) {
					return false;
				}
			} else if (const auto channel = _history->peer->asChannel()) {
				if (!channel->isMegagroup()) {
					return false;
				} else if (channel->isForum()) {
					if (const auto topic = this->topic()) {
						return topic->isServerSideUnread(this);
					}
				}
			}
		}
		return true;
	}

	if (_history->peer->isSecretChat() && out()) {
		return (id > _history->outboxReadTillId());
	}
	return out() || (_flags & MessageFlag::ClientSideUnread);
}

MsgId HistoryItem::replyToId() const {
	if (const auto reply = Get<HistoryMessageReply>()) {
		return reply->messageId();
	}
	return 0;
}

FullMsgId HistoryItem::replyToFullId() const {
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto peer = reply->externalPeerId();
		return { peer ? peer : history()->peer->id, reply->messageId() };
	}
	return {};
}

MsgId HistoryItem::replyToTop() const {
	if (const auto reply = Get<HistoryMessageReply>()) {
		return reply->topMessageId();
	} else if (const auto data = GetServiceDependentData()) {
		return data->topId;
	}
	return 0;
}

MsgId HistoryItem::topicRootId() const {
	if (const auto reply = Get<HistoryMessageReply>()
		; reply && reply->topicPost()) {
		return reply->topMessageId();
	} else if (const auto data = GetServiceDependentData()
		; data && data->topicPost && data->topId) {
		return data->topId;
	} else if (const auto info = Get<HistoryServiceTopicInfo>()) {
		if (info->created()) {
			return id;
		}
	}
	return Data::ForumTopic::kGeneralId;
}

FullStoryId HistoryItem::replyToStory() const {
	if (const auto reply = Get<HistoryMessageReply>()) {
		if (reply->storyId()) {
			const auto peerId = reply->externalPeerId()
				? reply->externalPeerId()
				: _history->peer->id;
			return { .peer = peerId, .story = reply->storyId() };
		}
	}
	return {};
}

void HistoryItem::resolveAdminLogReplyTo(not_null<HistoryItem*> replyTo) {
	if (const auto reply = Get<HistoryMessageReply>()) {
		reply->setInLogReplyTo(this, replyTo);
	}
}

FullReplyTo HistoryItem::replyTo() const {
	const auto monoforumPeerId = _history->peer->amMonoforumAdmin()
		? sublistPeerId()
		: PeerId();
	auto result = FullReplyTo{
		.topicRootId = topicRootId(),
		.monoforumPeerId = monoforumPeerId,
	};
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto &fields = reply->fields();
		const auto peer = fields.externalPeerId;
		const auto replyToPeer = peer ? peer : _history->peer->id;
		if (const auto id = fields.messageId) {
			result.messageId = { replyToPeer, id };
			result.quote = fields.quote;
			result.quoteOffset = fields.quoteOffset;
			result.todoItemId = fields.todoItemId;
			result.pollOption = fields.pollOption;
			result.richQuote = fields.richQuote;
		}
		if (const auto id = fields.storyId) {
			result.storyId = { replyToPeer, id };
		}
	}
	return result;
}

void HistoryItem::detectTextLinks(
		const TextWithEntities &textWithEntities) {
	for (const auto &entity : textWithEntities.entities) {
		auto type = entity.type();
		if (type == EntityType::Url
			|| type == EntityType::CustomUrl
			|| type == EntityType::Phone
			|| type == EntityType::BankCard
			|| type == EntityType::TonAddress
			|| type == EntityType::Email) {
			_flags |= MessageFlag::HasTextLinks;
			break;
		}
	}
}

void HistoryItem::setText(TextWithEntities textWithEntities) {
	RemoveComponents(HistoryMessageTranscription::Bit());
	detectTextLinks(textWithEntities);
	setTextValue((_media && _media->consumeMessageText(textWithEntities))
		? TextWithEntities()
		: std::move(textWithEntities));
}

void HistoryItem::setTextOrTranscription(
		TextWithEntities text,
		HistoryTranscription transcription) {
	if (transcription.text.isEmpty()) {
		setText(std::move(text));
		return;
	}
	AddComponents(HistoryMessageTranscription::Bit());
	const auto saved = Get<HistoryMessageTranscription>();
	saved->text = std::move(transcription.text);
	saved->units = std::move(transcription.units);
	setTextValue({});
}

std::shared_ptr<const Iv::RichPage> HistoryItem::richPage() const {
	const auto source = Get<HistoryMessageRichPageSource>();
	return source ? source->page : nullptr;
}

std::shared_ptr<const Iv::RichPage> HistoryItem::fullRichPage() const {
	const auto source = Get<HistoryMessageRichPageSource>();
	return source ? source->fullPage : nullptr;
}

uint64 HistoryItem::fullRichPageVersion() const {
	const auto source = Get<HistoryMessageRichPageSource>();
	return source ? source->fullPageVersion : 0;
}

void HistoryItem::applyLocalRichPage(std::shared_ptr<const Iv::RichPage> page) {
	const auto summary = page
		? Iv::FlattenRichPageSummary(page)
		: TextWithEntities();
	applyLocalRichPage(std::move(page), summary);
}

void HistoryItem::applyLocalRichPage(
		std::shared_ptr<const Iv::RichPage> page,
		const TextWithEntities &summary) {
	if (page) {
		setRichPage(std::move(page));
	} else {
		clearRichPage();
	}
	setText(summary);
	_history->owner().requestItemTextRefresh(this);
	invalidateChatListEntry();
}

void HistoryItem::setRichPage(std::shared_ptr<const Iv::RichPage> page) {
	if (page) {
		AddComponents(HistoryMessageRichPageSource::Bit()
			| HistoryMessageMediaForInstantView::Bit());
		const auto source = Get<HistoryMessageRichPageSource>();
		const auto media = Get<HistoryMessageMediaForInstantView>();
		source->page = std::move(page);
		if (source->fullPage) {
			++source->fullPageVersion;
		}
		source->fullPage = nullptr;
		source->canEdit = Iv::Editor::CanAuthorRichMessages(&history()->session())
			&& Iv::Editor::CanEditRichPage(source->page);
		media->url = QString();
		media->documents.clear();
		media->photos.clear();
		media->items.clear();
		media->captions.clear();
	} else {
		clearRichPage();
	}
}

void HistoryItem::setRichDraftOrigin(Data::FileOriginCloudDraft origin) {
	AddComponents(HistoryMessageRichPageSource::Bit());
	const auto source = Get<HistoryMessageRichPageSource>();
	source->draftOrigin = origin;
}

void HistoryItem::setFullRichPage(std::shared_ptr<const Iv::RichPage> page) {
	if (page) {
		AddComponents(HistoryMessageRichPageSource::Bit());
		const auto source = Get<HistoryMessageRichPageSource>();
		source->fullPage = std::move(page);
		source->canEdit = Iv::Editor::CanAuthorRichMessages(&history()->session())
			&& Iv::Editor::CanEditRichPage(BestRichPage(source));
	} else {
		clearFullRichPage();
	}
}

void HistoryItem::clearFullRichPage() {
	const auto source = Get<HistoryMessageRichPageSource>();
	if (!source) {
		return;
	}
	++source->fullPageVersion;
	source->fullPage = nullptr;
	if (source->page) {
		source->canEdit = Iv::Editor::CanAuthorRichMessages(&history()->session())
			&& Iv::Editor::CanEditRichPage(source->page);
	} else {
		RemoveComponents(HistoryMessageRichPageSource::Bit());
	}
}

void HistoryItem::clearRichPage() {
	RemoveComponents(HistoryMessageRichPageSource::Bit()
		| HistoryMessageMediaForInstantView::Bit());
}

void HistoryItem::setTextValue(TextWithEntities text, bool force) {
	if (const auto processId = Spellchecker::TryHighlightSyntax(text)) {
		_flags |= MessageFlag::InHighlightProcess;
		history()->owner().registerHighlightProcess(processId, this);
	}
	const auto had = !_text.empty();
	_text = std::move(text);
	_flags &= ~MessageFlag::OnlyEmojiAndSpacesSet;
	RemoveComponents(HistoryMessageTranslation::Bit());
	if (had || force) {
		history()->owner().requestItemTextRefresh(this);
	}
}

bool HistoryItem::inHighlightProcess() const {
	return _flags & MessageFlag::InHighlightProcess;
}

void HistoryItem::highlightProcessDone() {
	Expects(inHighlightProcess());

	_flags &= ~MessageFlag::InHighlightProcess;
	if (!_text.empty()) {
		setTextValue(base::take(_text), true);
	}
}

bool HistoryItem::showNotification() const {
	const auto channel = _history->peer->asChannel();
	if (channel && !channel->amIn()) {
		return false;
	}
	return (out() || _history->peer->isSelf())
		? isFromScheduled()
		: unread(notificationThread());
}

void HistoryItem::markClientSideAsRead() {
	_flags &= ~MessageFlag::ClientSideUnread;
}

MessageGroupId HistoryItem::groupId() const {
	return _groupId;
}

EffectId HistoryItem::effectId() const {
	return _effectId;
}

QString HistoryItem::computeUnavailableReason() const {
	if (const auto restrictions = Get<HistoryMessageRestrictions>()) {
		_flags |= MessageFlag::HasRestrictions;
		_history->owner().registerRestricted(this, restrictions->reasons);
		return Data::UnavailableReason::Compute(
			&history()->session(),
			restrictions->reasons);
	}
	return QString();
}

bool HistoryItem::isMediaSensitive() const {
	if (!(_flags & MessageFlag::SensitiveContent)
		&& !_history->peer->hasSensitiveContent()) {
		return false;
	}
	_flags |= MessageFlag::HasRestrictions;
	_history->owner().registerRestricted(this, u"sensitive"_q);
	return !Data::UnavailableReason::IgnoreSensitiveMark(
		&_history->session());
}

bool HistoryItem::hasPossibleRestrictions() const {
	return _flags & MessageFlag::HasRestrictions;
}

bool HistoryItem::isEmpty() const {
	return _text.empty()
		&& !_media
		&& !Has<HistoryMessageRichPageSource>()
		&& (!Has<HistoryMessageFactcheck>()
			|| Get<HistoryMessageFactcheck>()->data.text.empty())
		&& !Has<HistoryMessageLogEntryOriginal>();
}

Data::SavedSublist *HistoryItem::savedSublist() const {
	if (isBusinessShortcut() || isScheduled()) {
		return nullptr;
	} else if (const auto saved = Get<HistoryMessageSaved>()) {
		if (saved->savedMessagesSublist) {
			return saved->savedMessagesSublist;
		} else if (const auto monoforum = _history->peer->monoforum()) {
			const auto peer = _history->owner().peer(saved->sublistPeerId);
			return monoforum->sublist(peer).get();
		}
	} else if (_history->peer->isSelf()) {
		const auto sublist = _history->owner().savedMessages().sublist(
			_history->peer);
		const auto that = const_cast<HistoryItem*>(this);
		that->AddComponents(HistoryMessageSaved::Bit());
		const auto saved = that->Get<HistoryMessageSaved>();
		saved->sublistPeerId = _history->peer->id;
		saved->savedMessagesSublist = sublist;
		return sublist;
	} else if (const auto monoforum = _history->peer->monoforum()) {
		const auto sublist = monoforum->sublist(_from);
		const auto that = const_cast<HistoryItem*>(this);
		that->AddComponents(HistoryMessageSaved::Bit());
		that->Get<HistoryMessageSaved>()->sublistPeerId = _from->id;
		return sublist;
	}
	return nullptr;
}

PeerId HistoryItem::sublistPeerId() const {
	if (const auto saved = Get<HistoryMessageSaved>()) {
		return saved->sublistPeerId;
	} else if (_history->peer->isSelf()) {
		return _history->peer->id;
	} else if (_history->peer->monoforum()) {
		return _from->id;
	}
	return PeerId();
}

PeerData *HistoryItem::savedFromSender() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->savedFromSender;
	}
	return nullptr;
}

const HiddenSenderInfo *HistoryItem::savedFromHiddenSenderInfo() const {
	if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		return forwarded->savedFromHiddenSenderInfo.get();
	}
	return nullptr;
}

TextWithEntities HistoryItem::notificationText(
		NotificationTextOptions options) const {
	if (SecretChats::ExpiredItem(this)) {
		return {};
	}
	auto result = [&] {
		const auto unavailable = computeUnavailableReason();
		if (!unavailable.isEmpty()) {
			return tr::italic(unavailable);
		} else if (_media && !isService()) {
			return _media->notificationText();
		}
		const auto request = Get<HistoryServiceTonConnectRequest>();
		if (request && !request->notificationText.empty()) {
			return request->notificationText;
		} else if (!emptyText()) {
			return _text;
		}
		return TextWithEntities();
	}();
	// Gram transfers and on-chain gift offers never carry a login code.
	if (options.spoilerLoginCode
		&& !out()
		&& !Has<HistoryServiceGramTransfer>()
		&& !Has<HistoryServiceGiftOnchainOffer>()) {
		const auto peer = history()->peer;
		if (peer->isNotificationsUser()) {
			result = SpoilerLoginCode(std::move(result), kMinLoginCode);
		} else if (peer->isVerifyCodes()) {
			result = SpoilerLoginCode(std::move(result));
		}
	}
	if (result.text.size() <= kNotificationTextLimit) {
		return result;
	}
	return Ui::Text::Mid(result, 0, kNotificationTextLimit).append(
		Ui::kQEllipsis);
}

ItemPreview HistoryItem::toPreview(ToPreviewOptions options) const {
	if (SecretChats::ExpiredItem(this)) {
		return {};
	}
	if (isService()) {
		const_cast<HistoryItem*>(this)->resolveDependent();

		// Don't show small media for service messages (chat photo changed).
		// Because larger version is shown exactly to the left of the small.
		//auto media = _media ? _media->toPreview(options) : ItemPreview();
		auto text = Ui::Text::Colorized(notificationText());
		if (_media && _media->gift()) {
			text = Ui::Text::Colorized(
				Ui::Text::IconEmoji(&st::dialogsMiniGiftIcon)
			).append(std::move(text));
		}
		return {
			.text = std::move(text),
		};
	}

	auto result = [&]() -> ItemPreview {
		const auto unavailable = computeUnavailableReason();
		if (!unavailable.isEmpty()) {
			return { .text = tr::italic(unavailable) };
		} else if (_media) {
			return _media->toPreview(options);
		} else if (!emptyText()) {
			return {
				// wrap_rtl "adds" a newline in case text starts with quote.
				// So we remove those by DialogsPreviewText call.
				.text = st::wrap_rtl(Dialogs::Ui::DialogsPreviewText(
					options.translated ? translatedText() : _text))
			};
		}
		return {};
	}();
	if (options.spoilerLoginCode && !out()) {
		const auto peer = history()->peer;
		if (peer->isNotificationsUser()) {
			result.text = SpoilerLoginCode(
			    std::move(result.text),
				kMinLoginCode);
		} else if (peer->isVerifyCodes()) {
			result.text = SpoilerLoginCode(std::move(result.text));
		}
	}
	const auto fromSender = [](not_null<PeerData*> sender) {
		return sender->isSelf()
			? tr::lng_from_you(tr::now)
			: sender->shortName();
	};
	const auto forwarded = Get<HistoryMessageForwarded>();
	const auto forwardFromSender = forwarded
		&& showForwardsFromSender(forwarded);
	result.icon = (forwarded
		&& (!forwardFromSender || forwarded->forwardOfForward()))
		? ItemPreview::Icon::ForwardedMessage
		: replyToStory().valid()
		? ItemPreview::Icon::ReplyToStory
		: ItemPreview::Icon::None;
	const auto fromForwarded = [&]() -> std::optional<QString> {
		if (forwarded) {
			const auto sender = forwarded->forwardOfForward()
				? forwarded->savedFromSender
				: forwarded->originalSender;
			return sender
				? fromSender(sender)
				: forwarded->savedFromHiddenSenderInfo
				? forwarded->savedFromHiddenSenderInfo->name
				: forwarded->originalHiddenSenderInfo->name;
		}
		return {};
	};
	const auto sender
		= [&]() -> std::optional<QString> {
		if (options.hideSender || isPostHidingAuthor() || isEmpty()) {
			return {};
		} else if (!_history->peer->asOneOnOne()
			|| isGuestChatBotMessage()) {
			if (const auto from = displayFrom()) {
				return fromSender(from);
			}
			return fromForwarded();
		} else if (_history->peer->isSelf()
			|| _history->peer->isVerifyCodes()) {
			return fromForwarded();
		}
		return {};
	}();
	if (!sender) {
		return result;
	}
	const auto topic = options.ignoreTopic ? nullptr : this->topic();
	return Dialogs::Ui::PreviewWithSender(
		std::move(result),
		*sender,
		topic ? topic->titleWithIcon() : TextWithEntities());
}

TextWithEntities HistoryItem::inReplyText() const {
	if (!isService()) {
		return toPreview({
			.hideSender = true,
			.generateImages = false,
			.ignoreGroup = true,
			.translated = true,
		}).text;
	}
	auto result = notificationText();
	const auto &name = author()->name();
	TextUtilities::Trim(result);
	if (result.text.startsWith(name)) {
		result = Ui::Text::Mid(result, name.size());
		TextUtilities::Trim(result);
	}
	return Ui::Text::Colorized(result);
}

const std::vector<ClickHandlerPtr> &HistoryItem::customTextLinks() const {
	static const auto kEmpty = std::vector<ClickHandlerPtr>();
	const auto service = Get<HistoryServiceData>();
	return service ? service->textLinks : kEmpty;
}

void HistoryItem::createComponents(CreateConfig &&config) {
	uint64 mask = 0;
	if (config.reply.messageId
		|| config.reply.externalSenderId
		|| !config.reply.externalSenderName.isEmpty()
		|| config.reply.storyId
		|| config.reply.richQuote) {
		mask |= HistoryMessageReply::Bit();
	}
	if (config.viaBotId || !config.viaBotName.isEmpty()) {
		mask |= HistoryMessageVia::Bit();
	}
	if (config.guestChatViaFrom) {
		mask |= HistoryMessageGuestChat::Bit();
	}
	if (config.viewsCount >= 0 || !config.replies.isNull) {
		mask |= HistoryMessageViews::Bit();
	}
	if (!config.postAuthor.isEmpty() || config.viaBusinessBotId) {
		mask |= HistoryMessageSigned::Bit();
	} else if (_history->peer->isMegagroup() // Discussion posts signatures.
		&& config.savedFromPeer
		&& !config.originalPostAuthor.isEmpty()) {
		const auto savedFrom = _history->owner().peerLoaded(
			config.savedFromPeer);
		if (savedFrom && savedFrom->isChannel()) {
			mask |= HistoryMessageSigned::Bit();
		}
	} else if (!config.originalPostAuthor.isEmpty()
		&& (_history->peer->isSelf()
			|| _history->peer->isRepliesChat()
			|| _history->peer->isVerifyCodes())) {
		mask |= HistoryMessageSigned::Bit();
	}
	if (config.editDate != TimeId(0)) {
		mask |= HistoryMessageEdited::Bit();
	}
	if (config.originalDate != 0) {
		mask |= HistoryMessageForwarded::Bit();
	}
	if (!config.markup.isTrivial()) {
		mask |= HistoryMessageReplyMarkup::Bit();
	} else if (config.inlineMarkup) {
		mask |= HistoryMessageReplyMarkup::Bit();
	}
	if (config.scheduleRepeatPeriod) {
		mask |= HistoryMessageSchedulePeriod::Bit();
	}
	const auto requiresMonoforumPeer = _history->peer->amMonoforumAdmin();
	if (!isBusinessShortcut()
		&& (!isScheduled() || requiresMonoforumPeer)
		&& (_history->peer->isSelf()
			|| config.savedSublistPeer
			|| requiresMonoforumPeer)) {
		mask |= HistoryMessageSaved::Bit();
	}
	if (!config.restrictions.empty()) {
		if (config.restrictions.size() > 1
			|| !config.restrictions.front().sensitive()) {
			mask |= HistoryMessageRestrictions::Bit();
		}
	}
	if (config.suggest.exists) {
		mask |= HistoryMessageSuggestion::Bit();
		if (computeSuggestionActions(
			config.suggest.accepted,
			config.suggest.rejected,
			TimeId()
		) != SuggestionActions::None) {
			mask |= HistoryMessageReplyMarkup::Bit();
		}
	}

	UpdateComponents(mask);

	if (const auto saved = Get<HistoryMessageSaved>()) {
		if (!config.savedSublistPeer) {
			if (config.reply.monoforumPeerId) {
				config.savedSublistPeer = config.reply.monoforumPeerId;
			} else if (!_history->peer->isSelf()) {
				config.savedSublistPeer = _from->id;
			} else if (config.savedFromPeer) {
				config.savedSublistPeer = config.savedFromPeer;
			} else if (config.originalSenderId) {
				config.savedSublistPeer = config.originalSenderId;
			} else if (!config.originalSenderName.isEmpty()) {
				config.savedSublistPeer = PeerData::kSavedHiddenAuthorId;
			} else {
				config.savedSublistPeer = _history->session().userPeerId();
			}
		}
		saved->sublistPeerId = config.savedSublistPeer;
		if (_history->peer->isSelf()) {
			saved->savedMessagesSublist
				= _history->owner().savedMessages().sublist(
					_history->owner().peer(saved->sublistPeerId));
		}
	}

	if (const auto period = Get<HistoryMessageSchedulePeriod>()) {
		period->schedulePeriod = config.scheduleRepeatPeriod;
	}
	if (const auto reply = Get<HistoryMessageReply>()) {
		reply->set(std::move(config.reply));
		reply->updateData(this);
	}
	if (const auto via = Get<HistoryMessageVia>()) {
		if (config.viaBotId) {
			via->create(&_history->owner(), config.viaBotId);
		} else {
			via->create(config.viaBotName);
		}
	}
	if (const auto guestChat = Get<HistoryMessageGuestChat>()) {
		guestChat->create(&_history->owner(), config.guestChatViaFrom);
	}
	if (Has<HistoryMessageViews>()) {
		changeViewsCount(config.viewsCount);
		if (config.replies.isNull
			&& isSending()
			&& config.markup.isNull()) {
			if (const auto broadcast = _history->peer->asBroadcast()) {
				if (const auto link = broadcast->discussionLink()) {
					config.replies.isNull = false;
					config.replies.channelId = peerToChannel(link->id);
				}
			}
		}
		// Not the notifying variants: publishing item data changes from
		// inside new HistoryItem() lets a listener re-enter and reach a
		// half-constructed item, or a widget that is being torn down.
		changeForwardsCount(config.forwardsCount);
		setReplies(std::move(config.replies), false);
	}
	if (const auto edited = Get<HistoryMessageEdited>()) {
		edited->date = config.editDate;
	}
	if (const auto msgsigned = Get<HistoryMessageSigned>()) {
		if (config.viaBusinessBotId) {
			msgsigned->viaBusinessBot = _history->owner().user(
				config.viaBusinessBotId);
			msgsigned->author = msgsigned->viaBusinessBot->name();
		} else {
			msgsigned->author = config.postAuthor.isEmpty()
				? config.originalPostAuthor
				: config.postAuthor;
			msgsigned->isAnonymousRank = !isDiscussionPost()
				&& author()->isMegagroup();
		}
	}
	setupForwardedComponent(config);
	if (const auto markup = Get<HistoryMessageReplyMarkup>()) {
		if (!config.markup.isTrivial()) {
			markup->updateData(std::move(config.markup));
		} else if (config.inlineMarkup) {
			markup->createForwarded(*config.inlineMarkup);
		}
		if (markup->data.flags & ReplyMarkupFlag::HasSwitchInlineButton) {
			_flags |= MessageFlag::HasSwitchInlineButton;
		}
	} else if (!config.markup.isNull()) {
		_flags |= MessageFlag::HasReplyMarkup;
	} else {
		_flags &= ~MessageFlag::HasReplyMarkup;
	}
	if (const auto restrictions = Get<HistoryMessageRestrictions>()) {
		restrictions->reasons = std::move(config.restrictions);
		const auto i = ranges::find(
			restrictions->reasons,
			true,
			&Data::UnavailableReason::sensitive);
		if (i != end(restrictions->reasons)) {
			restrictions->reasons.erase(i);
			flagSensitiveContent();
		}
	} else if (!config.restrictions.empty()) {
		flagSensitiveContent();
	}

	if (const auto suggest = Get<HistoryMessageSuggestion>()) {
		suggest->price = config.suggest.price;
		suggest->date = config.suggest.date;
		suggest->accepted = config.suggest.accepted;
		suggest->rejected = config.suggest.rejected;
		updateSuggestControls(suggest);
	}

	if (out() && isSending()) {
		if (const auto channel = _history->peer->asMegagroup()) {
			_boostsApplied = channel->mgInfo->boostsApplied;
		}
	}
}

void HistoryItem::flagSensitiveContent() {
	_flags |= MessageFlag::SensitiveContent;
	_history->session().api().sensitiveContent().preload();
}

bool HistoryItem::checkRepliesPts(
		const HistoryMessageRepliesData &data) const {
	const auto channel = _history->peer->asChannel();
	const auto pts = channel
		? channel->pts()
		: _history->session().updates().pts();
	return (data.pts >= pts);
}

void HistoryItem::setupForwardedComponent(const CreateConfig &config) {
	const auto forwarded = Get<HistoryMessageForwarded>();
	if (!forwarded) {
		return;
	}
	forwarded->originalDate = config.originalDate;
	const auto originalSender = config.originalSenderId
		? config.originalSenderId
		: !config.originalSenderName.isEmpty()
		? PeerId()
		: from()->id;
	forwarded->originalSender = originalSender
		? _history->owner().peer(originalSender).get()
		: nullptr;
	if (!forwarded->originalSender) {
		forwarded->originalHiddenSenderInfo
			= std::make_unique<HiddenSenderInfo>(
				config.originalSenderName,
				config.imported);
	}
	forwarded->originalId = config.originalId;
	forwarded->originalPostAuthor = config.originalPostAuthor;
	forwarded->psaType = config.forwardPsaType;
	forwarded->savedFromPeer = _history->owner().peerLoaded(
		config.savedFromPeer);
	forwarded->savedFromMsgId = config.savedFromMsgId;
	forwarded->savedFromSender = _history->owner().peerLoaded(
		config.savedFromSenderId);
	forwarded->savedFromOutgoing = config.savedFromOutgoing;
	forwarded->savedFromDate = config.savedFromDate;
	if (!forwarded->savedFromSender
		&& !config.savedFromSenderName.isEmpty()) {
		forwarded->savedFromHiddenSenderInfo
			= std::make_unique<HiddenSenderInfo>(config.savedFromSenderName, false);
	}
	forwarded->imported = config.imported;
}

void HistoryItem::applyInitialEffectWatched() {
	if (out() || (_history->inboxReadTillId() && !unread(_history))) {
		_flags |= MessageFlag::EmojiInteractionWatched;
	}
	if (!effectId()) {
		return;
	} else if (out()) {
		// If this message came from the server, not generated on send.
		_flags |= MessageFlag::EffectWatched;
	} else if (_history->inboxReadTillId() && !unread(_history)) {
		_flags |= MessageFlag::EffectWatched;
	}
}

void HistoryItem::applyEffectWatchedOnUnreadKnown() {
	if (!out() && !unread(_history)) {
		_flags |= MessageFlag::EmojiInteractionWatched;
		if (effectId()) {
			_flags |= MessageFlag::EffectWatched;
		}
	}
}

bool HistoryItem::generateLocalEntitiesByReply() const {
	using namespace HistoryView;
	if (!_media) {
		return true;
	} else if (const auto document = _media->document()) {
		return !DurationForTimestampLinks(document);
	} else if (const auto webpage = _media->webpage()) {
		return (webpage->type != WebPageType::Video)
			&& !DurationForTimestampLinks(webpage);
	}
	return true;
}

TextWithEntities HistoryItem::withLocalEntities(
		const TextWithEntities &textWithEntities) const {
	using namespace HistoryView;
	if (!generateLocalEntitiesByReply()) {
		if (!_media) {
		} else if (const auto document = _media->document()) {
			if (const auto duration = DurationForTimestampLinks(document)) {
				return AddTimestampLinks(
					textWithEntities,
					duration,
					TimestampLinkBase(document, fullId()));
			}
		} else if (const auto webpage = _media->webpage()) {
			if (const auto duration = DurationForTimestampLinks(webpage)) {
				return AddTimestampLinks(
					textWithEntities,
					duration,
					TimestampLinkBase(webpage, fullId()));
			}
		}
		return textWithEntities;
	}
	if (const auto reply = Get<HistoryMessageReply>()) {
		const auto document = reply->replyToDocumentId
			? _history->owner().document(reply->replyToDocumentId).get()
			: nullptr;
		const auto webpage = reply->replyToWebPageId
			? _history->owner().webpage(reply->replyToWebPageId).get()
			: nullptr;
		if (document) {
			if (const auto duration = DurationForTimestampLinks(document)) {
				const auto context = reply->resolvedMessage->fullId();
				return AddTimestampLinks(
					textWithEntities,
					duration,
					TimestampLinkBase(document, context));
			}
		} else if (webpage) {
			if (const auto duration = DurationForTimestampLinks(webpage)) {
				const auto context = reply->resolvedMessage->fullId();
				return AddTimestampLinks(
					textWithEntities,
					duration,
					TimestampLinkBase(webpage, context));
			}
		}
	}
	return textWithEntities;
}

void HistoryItem::createComponentsHelper(HistoryItemCommonFields &&fields) {
	const auto &replyTo = fields.replyTo;
	auto config = CreateConfig();
	config.viaBotId = fields.viaBotId;
	config.viaBotName = fields.viaBotName;
	config.scheduleRepeatPeriod = fields.scheduleRepeatPeriod;
	if (fields.flags & MessageFlag::HasReplyInfo) {
		config.reply.messageId = replyTo.messageId.msg;
		config.reply.storyId = replyTo.storyId.story;
		config.reply.externalPeerId = replyTo.storyId
			? replyTo.storyId.peer
			: (replyTo.messageId && replyTo.messageId.peer
				!= history()->peer->id)
			? replyTo.messageId.peer
			: PeerId();
		const auto to = LookupReplyTo(_history, replyTo.messageId);
		config.reply.monoforumPeerId = (to && to->sublistPeerId())
			? to->sublistPeerId()
			: replyTo.monoforumPeerId
			? replyTo.monoforumPeerId
			: PeerId();
		config.reply.todoItemId = replyTo.todoItemId;
		config.reply.pollOption = replyTo.pollOption;
		const auto replyToTop = replyTo.topicRootId
			? replyTo.topicRootId
			: LookupReplyToTop(_history, to);
		config.reply.topMessageId = replyToTop
			? replyToTop
			: (replyTo.messageId.peer == history()->peer->id)
			? replyTo.messageId.msg
			: MsgId();
		const auto forum = _history->asForum();
		const auto topic = forum
			? forum->topicFor(replyTo.topicRootId)
			: nullptr;
		if (!config.reply.externalPeerId
			&& topic
			&& to
			&& topic->rootId() != to->topicRootId()) {
			config.reply.externalPeerId = replyTo.messageId.peer;
		}
		const auto topicPost = config.reply.externalPeerId
			? (replyTo.topicRootId
				&& (replyTo.topicRootId != Data::ForumTopic::kGeneralId))
			: (topic
				|| LookupReplyIsTopicPost(to)
				|| (to && to->Has<HistoryServiceTopicInfo>())
				|| (forum && forum->creating(config.reply.topMessageId)));
		config.reply.topicPost = topicPost ? 1 : 0;
		config.reply.richQuote = replyTo.messageId
			? replyTo.richQuote
			: nullptr;
		config.reply.manualQuote = (config.reply.richQuote
			|| !replyTo.quote.empty()) ? 1 : 0;
		config.reply.quoteOffset = replyTo.quoteOffset;
		config.reply.quote = std::move(replyTo.quote);
	}
	config.markup = std::move(fields.markup);
	if (fields.flags & MessageFlag::HasPostAuthor) {
		config.postAuthor = fields.postAuthor;
	}
	if (fields.flags & MessageFlag::HasViews) {
		config.viewsCount = 1;
	}
	if (fields.suggest.exists) {
		config.suggest = fields.suggest;
	}

	createComponents(std::move(config));
}

void HistoryItem::setReactions(const MTPMessageReactions *reactions) {
	Expects(!_reactions);

	if (changeReactions(reactions) && _reactions->hasUnread()) {
		_flags |= MessageFlag::HasUnreadReaction;
	}
}

void HistoryItem::updateReactions(const MTPMessageReactions *reactions) {
	const auto wasRecentUsers = LookupRecentUnreadReactedUsers(this);
	const auto hadUnread = hasUnreadReaction();
	const auto changed = changeReactions(reactions);
	if (!changed) {
		return;
	}
	const auto hasUnread = _reactions && _reactions->hasUnread();
	if (hasUnread && !hadUnread) {
		_flags |= MessageFlag::HasUnreadReaction;

		addToUnreadThings(HistoryUnreadThings::AddType::New);
	} else if (!hasUnread && hadUnread) {
		markReactionsRead();
	}
	CheckReactionNotificationSchedule(this, wasRecentUsers);
	_history->owner().notifyItemDataChange(this);
}

bool HistoryItem::changeReactions(const MTPMessageReactions *reactions) {
	if (reactions || _reactionsLastRefreshed) {
		_reactionsLastRefreshed = crl::now();
	}
	const auto changeToEmpty = [&] {
		if (!_reactions) {
			return false;
		} else if (!_reactions->localPaidData()) {
			_reactions = nullptr;
			return true;
		}
		return _reactions->clearCloudData();
	};
	if (!reactions) {
		_flags &= ~MessageFlag::CanViewReactions;
		if (_history->peer->isSelf()) {
			_flags |= MessageFlag::ReactionsAreTags;
		}
		return changeToEmpty();
	}
	const auto &data = reactions->data();
	const auto empty = data.vresults().v.isEmpty();
	if (data.is_reactions_as_tags()
		|| (empty && _history->peer->isSelf())) {
		_flags |= MessageFlag::ReactionsAreTags;
	} else {
		_flags &= ~MessageFlag::ReactionsAreTags;
	}
	if (data.is_can_see_list()) {
		_flags |= MessageFlag::CanViewReactions;
	} else {
		_flags &= ~MessageFlag::CanViewReactions;
	}
	if (empty) {
		return changeToEmpty();
	} else if (!_reactions) {
		_reactions = std::make_unique<Data::MessageReactions>(this);
	}
	const auto min = data.is_min();
	const auto &list = data.vresults().v;
	const auto &recent = data.vrecent_reactions().value_or_empty();
	const auto &top = data.vtop_reactors().value_or_empty();
	return _reactions->change(list, recent, top, min);
}

void HistoryItem::applyTTL(const MTPDmessage &data) {
	if (const auto period = data.vttl_period()) {
		if (period->v > 0) {
			applyTTL(data.vdate().v + period->v);
		}
	}
}

void HistoryItem::applyTTL(const MTPDmessageService &data) {
	if (const auto period = data.vttl_period()) {
		if (period->v > 0) {
			applyTTL(data.vdate().v + period->v);
		}
	}
}

void HistoryItem::createComponents(const MTPDmessage &data) {
	auto config = CreateConfig();
	config.savedSublistPeer = data.vsaved_peer_id()
		? peerFromMTP(*data.vsaved_peer_id())
		: PeerId();
	if (const auto forwarded = data.vfwd_from()) {
		forwarded->match([&](const MTPDmessageFwdHeader &data) {
			FillForwardedInfo(config, data);
		});
	}
	if (const auto reply = data.vreply_to()) {
		config.reply = ReplyFieldsFromMTP(this, *reply);
	}
	config.viaBotId = data.vvia_bot_id().value_or_empty();
	config.viaBusinessBotId = data.vvia_business_bot_id().value_or_empty();
	config.guestChatViaFrom = data.vguestchat_via_from()
		? peerFromMTP(*data.vguestchat_via_from())
		: PeerId();
	config.viewsCount = data.vviews().value_or(-1);
	config.forwardsCount = data.vforwards().value_or(-1);
	config.replies = isScheduled()
		? HistoryMessageRepliesData()
		: HistoryMessageRepliesData(data.vreplies());
	config.markup = HistoryMessageMarkupData(data.vreply_markup());
	config.editDate = data.vedit_date().value_or_empty();
	config.scheduleRepeatPeriod
		= data.vschedule_repeat_period().value_or_empty();
	config.postAuthor = qs(data.vpost_author().value_or_empty());
	config.restrictions = Data::UnavailableReason::Extract(
		data.vrestriction_reason());
	config.suggest = HistoryMessageSuggestInfo(data.vsuggested_post());
	createComponents(std::move(config));
}

void HistoryItem::refreshMedia(const MTPMessageMedia *media) {
	const auto was = (_media != nullptr);
	if (const auto invoice = was ? _media->invoice() : nullptr) {
		if (HasExtendedMedia(*invoice)) {
			return;
		}
	}
	_media = nullptr;
	if (media) {
		setMedia(*media);
	}
	if (was || _media) {
		if (const auto views = Get<HistoryMessageViews>()) {
			refreshRepliesText(views);
		}
	}
}

void HistoryItem::refreshSentMedia(const MTPMessageMedia *media) {
	const auto wasGrouped = history()->owner().groups().isGrouped(this);
	refreshMedia(media);
	if (wasGrouped) {
		history()->owner().groups().refreshMessage(this);
	} else {
		history()->owner().requestItemViewRefresh(this);
	}
}

PreparedServiceText HistoryItem::prepareServiceTextForMessage(
		const MTPMessageMedia &media,
		bool unread) {
	return media.match([&](const MTPDmessageMediaStory &data) {
		return prepareStoryMentionText();
	}, [&](const MTPDmessageMediaPhoto &data) -> PreparedServiceText {
		if (unread) {
			const auto ttl = data.vttl_seconds();
			Assert(ttl != nullptr);

			if (out()) {
				return {
					tr::lng_ttl_photo_sent(tr::now, tr::marked)
				};
			} else {
				auto result = PreparedServiceText();
				result.links.push_back(fromLink());
				result.text = tr::lng_ttl_photo_received(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked);
				return result;
			}
		} else {
			return {
				tr::lng_ttl_photo_expired(tr::now, tr::marked)
			};
		}
	}, [&](const MTPDmessageMediaDocument &data) -> PreparedServiceText {
		if (unread) {
			const auto ttl = data.vttl_seconds();
			Assert(ttl != nullptr);

			if (data.is_video()) {
				if (out()) {
					return {
						tr::lng_ttl_video_sent(
							tr::now,
							tr::marked)
					};
				} else {
					auto result = PreparedServiceText();
					result.links.push_back(fromLink());
					result.text = tr::lng_ttl_video_received(
						tr::now,
						lt_from,
						fromLinkText(), // Link 1.
						tr::marked);
					return result;
				}
			} else if (out()) {
				auto text = (data.is_voice()
					? tr::lng_ttl_voice_sent
					: data.is_round()
					? tr::lng_ttl_round_sent
					: tr::lng_message_empty)(tr::now, tr::marked);
				return { std::move(text) };
			}
			return {};
		} else {
			auto text = (data.is_video()
				? tr::lng_ttl_video_expired
				: data.is_voice()
				? tr::lng_ttl_voice_expired
				: data.is_round()
				? tr::lng_ttl_round_expired
				: tr::lng_message_empty)(tr::now, tr::marked);
			return { std::move(text) };
		}
	}, [](const auto &) {
		return PreparedServiceText();
	});
}

void HistoryItem::createServiceFromMtp(const MTPDmessage &message) {
	AddComponents(HistoryServiceData::Bit());

	_flags |= MessageFlag::ReactionsAllowed;

	const auto unread = message.is_media_unread();
	const auto media = message.vmedia();
	Assert(media != nullptr);

	media->match([&](const MTPDmessageMediaPhoto &data) {
		if (unread) {
			const auto ttl = data.vttl_seconds();
			Assert(ttl != nullptr);

			setSelfDestruct(HistoryServiceSelfDestruct::Type::Photo, ttl->v);
		}
	}, [&](const MTPDmessageMediaDocument &data) {
		if (unread) {
			const auto ttl = data.vttl_seconds();
			Assert(ttl != nullptr);

			if (data.is_video()) {
				setSelfDestruct(
					HistoryServiceSelfDestruct::Type::Video,
					ttl->v);
			}
		}
	}, [](const auto &) {});

	setServiceText(prepareServiceTextForMessage(*media, unread));
}

void HistoryItem::createServiceFromMtp(const MTPDmessageService &message) {
	_isServiceMessage = true;
	AddComponents(HistoryServiceData::Bit());

	const auto &action = message.vaction();
	const auto type = action.type();
	if (type == mtpc_messageActionPinMessage) {
		UpdateComponents(HistoryServicePinned::Bit());
	} else if (type == mtpc_messageActionHistoryClear) {
		UpdateComponents(HistoryServiceClearHistory::Bit());
	} else if (type == mtpc_messageActionTopicCreate
		|| type == mtpc_messageActionTopicEdit) {
		UpdateComponents(HistoryServiceTopicInfo::Bit());
		const auto info = Get<HistoryServiceTopicInfo>();
		info->topicPost = true;
		if (type == mtpc_messageActionTopicEdit) {
			const auto &data = action.c_messageActionTopicEdit();
			if (const auto title = data.vtitle()) {
				info->title = qs(*title);
				info->renamed = true;
			}
			if (const auto icon = data.vicon_emoji_id()) {
				info->iconId = icon->v;
				info->reiconed = true;
			}
			if (const auto closed = data.vclosed()) {
				info->closed = mtpIsTrue(*closed);
				info->reopened = !info->closed;
			}
			if (const auto hidden = data.vhidden()) {
				info->hidden = mtpIsTrue(*hidden);
				info->unhidden = !info->hidden;
			}
		} else {
			const auto &data = action.c_messageActionTopicCreate();
			info->title = qs(data.vtitle());
			info->iconId = data.vicon_emoji_id().value_or_empty();
		}
	} else if (type == mtpc_messageActionSetChatTheme) {
		setupChatThemeChange();
	} else if (type == mtpc_messageActionSetMessagesTTL) {
		setupTTLChange();
	} else if (type == mtpc_messageActionGameScore) {
		const auto &data = action.c_messageActionGameScore();
		UpdateComponents(HistoryServiceGameScore::Bit());
		Get<HistoryServiceGameScore>()->score = data.vscore().v;
	} else if (type == mtpc_messageActionPaymentSent) {
		const auto &data = action.c_messageActionPaymentSent();
		UpdateComponents(HistoryServicePayment::Bit());
		const auto amount = data.vtotal_amount().v;
		const auto currency = qs(data.vcurrency());
		const auto payment = Get<HistoryServicePayment>();
		const auto id = fullId();
		const auto owner = &_history->owner();
		payment->slug = data.vinvoice_slug().value_or_empty();
		payment->recurringInit = data.is_recurring_init();
		payment->recurringUsed = data.is_recurring_used();
		payment->isCreditsCurrency = (currency == Ui::kCreditsCurrency);
		payment->amount = AmountAndStarCurrency(amount, currency);
		payment->invoiceLink = std::make_shared<LambdaClickHandler>([=](
				ClickContext context) {
			using namespace Payments;
			const auto my = context.other.value<ClickHandlerContext>();
			const auto weak = my.sessionWindow;
			if (const auto item = owner->message(id)) {
				CheckoutProcess::Start(
					item,
					Mode::Receipt,
					crl::guard(weak, [=](auto) { weak->window().activate(); }),
					Payments::ProcessNonPanelPaymentFormFactory(
						weak,
						item));
			}
		});
	} else if (type == mtpc_messageActionGramTransfer) {
		const auto &data = action.c_messageActionGramTransfer();
		UpdateComponents(HistoryServiceGramTransfer::Bit());
		const auto transfer = Get<HistoryServiceGramTransfer>();
		transfer->amount = data.vamount().v;
		transfer->peerAddress = qs(data.vpeer_address());
		transfer->transactionId = qs(data.vtransaction_id());
		transfer->comment = qs(data.vcomment().value_or_empty());
		transfer->onrampProvider = qs(
			data.vonramp_provider_name().value_or_empty()).trimmed();
		transfer->commentEncrypted = data.is_comment_encrypted();
	} else if (type == mtpc_messageActionWalletTonConnectRequest) {
		const auto &data = action.c_messageActionWalletTonConnectRequest();
		UpdateComponents(HistoryServiceTonConnectRequest::Bit());
		const auto request = Get<HistoryServiceTonConnectRequest>();
		request->sessionId = uint64(data.vsession_id().v);
		request->topic = qs(data.vtopic().value_or_empty());
		request->dappName = qs(data.vdapp_name().value_or_empty());
		request->expires = data.vexpires().v;
		request->accepted = data.is_accepted();
		request->declined = data.is_declined();
		setupTonConnectRequest();
	} else if (type == mtpc_messageActionGroupCall
		|| type == mtpc_messageActionGroupCallScheduled) {
		const auto started = (type == mtpc_messageActionGroupCall);
		const auto &callData = started
			? action.c_messageActionGroupCall().vcall()
			: action.c_messageActionGroupCallScheduled().vcall();
		const auto duration = started
			? action.c_messageActionGroupCall().vduration()
			: tl::conditional<MTPint>();
		if (duration) {
			RemoveComponents(HistoryServiceOngoingCall::Bit());
		} else {
			UpdateComponents(HistoryServiceOngoingCall::Bit());
			const auto call = Get<HistoryServiceOngoingCall>();
			call->id = CallIdFromInput(callData);
			call->link = GroupCallClickHandler(_history->peer, call->id);
		}
	} else if (type == mtpc_messageActionInviteToGroupCall) {
		const auto &data = action.c_messageActionInviteToGroupCall();
		const auto id = CallIdFromInput(data.vcall());
		const auto peer = _history->peer;
		const auto has = PeerHasThisCall(peer, id);
		auto hasLink = !has.has_value()
			? PeerHasThisCallValue(peer, id)
			: (*has)
			? PeerHasThisCallValue(
				peer,
				id) | rpl::skip(1) | rpl::type_erased
			: rpl::producer<bool>();
		if (!hasLink) {
			RemoveComponents(HistoryServiceOngoingCall::Bit());
		} else {
			UpdateComponents(HistoryServiceOngoingCall::Bit());
			const auto call = Get<HistoryServiceOngoingCall>();
			call->id = id;
			call->lifetime.destroy();

			const auto users = data.vusers().v;
			std::move(hasLink) | rpl::on_next([=](bool has) {
				updateServiceText(
					prepareInvitedToCallText(
						ParseInvitedToCallUsers(this, users),
						has ? id : 0));
				if (!has) {
					RemoveComponents(HistoryServiceOngoingCall::Bit());
				}
			}, call->lifetime);
		}
	} else if (type == mtpc_messageActionSetChatWallPaper) {
		if (action.c_messageActionSetChatWallPaper().is_same()) {
			UpdateComponents(HistoryServiceSameBackground::Bit());
		} else {
			RemoveComponents(HistoryServiceSameBackground::Bit());
		}
	} else if (type == mtpc_messageActionGiveawayResults) {
		UpdateComponents(HistoryServiceGiveawayResults::Bit());
	} else if (type == mtpc_messageActionPaymentRefunded) {
		const auto &data = action.c_messageActionPaymentRefunded();
		UpdateComponents(HistoryServicePaymentRefund::Bit());
		const auto refund = Get<HistoryServicePaymentRefund>();
		refund->peer = _history->owner().peer(peerFromMTP(data.vpeer()));
		refund->amount = data.vtotal_amount().v;
		refund->currency = qs(data.vcurrency());
		refund->transactionId = qs(data.vcharge().data().vid());
		const auto id = fullId();
		refund->link = std::make_shared<LambdaClickHandler>([=](
			ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			if (const auto window = my.sessionWindow.get()) {
				Settings::ShowRefundInfoBox(window, id);
			}
		});
	} else if (type == mtpc_messageActionTodoCompletions) {
		const auto &data = action.c_messageActionTodoCompletions();
		UpdateComponents(HistoryServiceTodoCompletions::Bit());
		const auto done = Get<HistoryServiceTodoCompletions>();
		done->completed = data.vcompleted().v
			| ranges::views::transform(&MTPint::v)
			| ranges::to_vector;
		done->incompleted = data.vincompleted().v
			| ranges::views::transform(&MTPint::v)
			| ranges::to_vector;
	} else if (type == mtpc_messageActionTodoAppendTasks) {
		const auto session = &_history->session();
		const auto &data = action.c_messageActionTodoAppendTasks();
		UpdateComponents(HistoryServiceTodoAppendTasks::Bit());
		const auto append = Get<HistoryServiceTodoAppendTasks>();
		append->list = ranges::views::all(
			data.vlist().v
		) | ranges::views::transform([&](const MTPTodoItem &item) {
			return TodoListItemFromMTP(session, item);
		}) | ranges::to_vector;
	} else if (type == mtpc_messageActionPollAppendAnswer) {
		const auto &data = action.c_messageActionPollAppendAnswer();
		UpdateComponents(HistoryServicePollAppendAnswer::Bit());
		const auto append = Get<HistoryServicePollAppendAnswer>();
		data.vanswer().match([&](const MTPDpollAnswer &answer) {
			append->answer.option = answer.voption().v;
			append->answer.text = Api::ParseTextWithEntities(
				&_history->session(),
				answer.vtext());
		}, [](const auto &) {
		});
	} else if (type == mtpc_messageActionPollDeleteAnswer) {
		const auto &data = action.c_messageActionPollDeleteAnswer();
		UpdateComponents(HistoryServicePollDeleteAnswer::Bit());
		const auto del = Get<HistoryServicePollDeleteAnswer>();
		data.vanswer().match([&](const MTPDpollAnswer &answer) {
			del->answer.option = answer.voption().v;
			del->answer.text = Api::ParseTextWithEntities(
				&_history->session(),
				answer.vtext());
		}, [](const auto &) {
		});
	} else if (type == mtpc_messageActionSuggestedPostApproval) {
		const auto &data = action.c_messageActionSuggestedPostApproval();
		UpdateComponents(HistoryServiceSuggestDecision::Bit());
		const auto decision = Get<HistoryServiceSuggestDecision>();
		decision->price = CreditsAmountFromTL(data.vprice());
		decision->balanceTooLow = data.is_balance_too_low();
		decision->rejected = data.is_rejected();
		decision->rejectComment = qs(data.vreject_comment().value_or_empty());
		decision->date = data.vschedule_date().value_or_empty();
	} else if (type == mtpc_messageActionSuggestedPostSuccess) {
		const auto &data = action.c_messageActionSuggestedPostSuccess();
		UpdateComponents(HistoryServiceSuggestFinish::Bit());
		const auto finish = Get<HistoryServiceSuggestFinish>();
		finish->price = CreditsAmountFromTL(data.vprice());
	} else if (type == mtpc_messageActionSuggestedPostRefund) {
		const auto &data = action.c_messageActionSuggestedPostRefund();
		UpdateComponents(HistoryServiceSuggestFinish::Bit());
		const auto finish = Get<HistoryServiceSuggestFinish>();
		finish->refundType = data.is_payer_initiated()
			? SuggestRefundType::User
			: SuggestRefundType::Admin;
	} else if (type == mtpc_messageActionStarGiftPurchaseOffer) {
		const auto &data = action.c_messageActionStarGiftPurchaseOffer();
		const auto accepted = data.is_accepted();
		const auto rejected = data.is_declined();
		const auto expiresAt = data.vexpires_at().v;
		const auto gift = Api::FromTL(&history()->session(), data.vgift());
		if (const auto unique = gift ? gift->unique : nullptr) {
			auto mask = HistoryMessageSuggestion::Bit();
			const auto actions = computeSuggestionActions(
				accepted,
				rejected,
				expiresAt);
			if (actions != SuggestionActions::None) {
				mask |= HistoryMessageReplyMarkup::Bit();
			}
			UpdateComponents(mask);

			const auto suggestion = Get<HistoryMessageSuggestion>();
			suggestion->price = CreditsAmountFromTL(data.vprice());
			suggestion->date = expiresAt;
			suggestion->accepted = accepted;
			suggestion->rejected = rejected;
			suggestion->gift = unique;

			if (actions != SuggestionActions::None) {
				const auto markup = Get<HistoryMessageReplyMarkup>();
				markup->updateSuggestControls(actions);
			}
		}
	} else if (type == mtpc_messageActionStarGiftPurchaseOfferDeclined) {
		const auto &data = action.c_messageActionStarGiftPurchaseOfferDeclined();
		UpdateComponents(HistoryServiceSuggestFinish::Bit());
		const auto finish = Get<HistoryServiceSuggestFinish>();
		finish->refundType = data.is_expired()
			? SuggestRefundType::Expired
			: SuggestRefundType::User;
		finish->price = CreditsAmountFromTL(data.vprice());
	} else if (type == mtpc_messageActionStarGiftOnchainOffer) {
		UpdateComponents(HistoryServiceGiftOnchainOffer::Bit());
		FillGiftOnchainOffer(
			this,
			action.c_messageActionStarGiftOnchainOffer());
	} else if (type == mtpc_messageActionNoForwardsToggle) {
		AddComponents(HistoryServiceNoForwardsToggle::Bit());
	} else if (type == mtpc_messageActionNoForwardsRequest) {
		const auto &data = action.c_messageActionNoForwardsRequest();
		const auto expired = data.is_expired();
		const auto period = _history->session().appConfig()
			.noForwardsRequestExpirePeriod();
		const auto expiresAt = TimeId(_date + period);
		const auto isExpired = expired
			|| (expiresAt <= base::unixtime::now());
		auto mask = HistoryServiceNoForwardsRequest::Bit();
		const auto actions = (!isExpired && !out())
			? SuggestionActions::NoForwardsRequest
			: SuggestionActions::None;
		if (actions != SuggestionActions::None) {
			mask |= HistoryMessageReplyMarkup::Bit();
		}
		UpdateComponents(mask);
		const auto request = Get<HistoryServiceNoForwardsRequest>();
		request->expired = isExpired;
		request->expiresAt = expiresAt;
		if (actions != SuggestionActions::None) {
			const auto markup = Get<HistoryMessageReplyMarkup>();
			markup->updateSuggestControls(actions);
		}
	} else if (type == mtpc_messageActionChangeCommunity) {
		const auto &data = action.c_messageActionChangeCommunity();
		if (data.vcommunity_id().has_value()) {
			const auto communityId = ChannelId(data.vcommunity_id()->v);
			const auto owner = &_history->owner();
			UpdateComponents(HistoryServiceCommunityAdded::Bit());
			const auto added = Get<HistoryServiceCommunityAdded>();
			added->communityId = communityId;
			added->community = owner->channelLoaded(communityId);
			added->lifetime.destroy();
			if (!added->community) {
				// The community channel isn't loaded yet, re-resolve once it
				// materializes so that both the card and the text appear.
				using Flag = Data::PeerUpdate::Flag;
				owner->session().changes().peerUpdates(
					owner->channel(communityId),
					Flag::Name | Flag::Photo | Flag::Username | Flag::FullInfo
				) | rpl::filter([=] {
					return (owner->channelLoaded(communityId) != nullptr);
				}) | rpl::take(1) | rpl::on_next([=] {
					const auto added = Get<HistoryServiceCommunityAdded>();
					if (!added) {
						return;
					}
					added->community = owner->channelLoaded(communityId);
					setServiceMessageByAction(action);
					owner->requestItemViewRefresh(this);
				}, added->lifetime);
			}
		}
	} else if (type == mtpc_messageActionChatJoinedViaCommunity) {
		const auto &data = action.c_messageActionChatJoinedViaCommunity();
		const auto communityId = ChannelId(data.vcommunity_id().v);
		const auto owner = &_history->owner();
		UpdateComponents(HistoryServiceJoinedViaCommunity::Bit());
		const auto joined = Get<HistoryServiceJoinedViaCommunity>();
		joined->communityId = communityId;
		joined->community = owner->channelLoaded(communityId);
		joined->lifetime.destroy();
		if (!joined->community || joined->community->name().isEmpty()) {
			using Flag = Data::PeerUpdate::Flag;
			owner->session().changes().peerUpdates(
				owner->channel(communityId),
				Flag::Name | Flag::Photo | Flag::Username | Flag::FullInfo
			) | rpl::filter([=] {
				const auto community = owner->channelLoaded(communityId);
				return community && !community->name().isEmpty();
			}) | rpl::take(1) | rpl::on_next([=] {
				const auto joined = Get<HistoryServiceJoinedViaCommunity>();
				if (!joined) {
					return;
				}
				joined->community = owner->channelLoaded(communityId);
				setServiceMessageByAction(action);
				owner->requestItemViewRefresh(this);
			}, joined->lifetime);
		}
	}
	if (const auto replyTo = message.vreply_to()) {
		replyTo->match([&](const MTPDmessageReplyHeader &data) {
			const auto peerId = data.vreply_to_peer_id()
				? peerFromMTP(*data.vreply_to_peer_id())
				: _history->peer->id;
			const auto id = data.vreply_to_msg_id().value_or_empty();
			if (!id) {
				return;
			}
			if (const auto offer = Get<HistoryServiceGiftOnchainOffer>()) {
				offer->originalOfferLink = JumpToMessageClickHandler(
					_history->owner().peer(peerId),
					id,
					fullId());
			} else if (const auto dependent = GetServiceDependentData()) {
				dependent->peerId = (peerId != _history->peer->id)
					? peerId
					: 0;
				dependent->msgId = id;
				dependent->topId = data.vreply_to_top_id().value_or(id);
				dependent->topicPost = data.is_forum_topic()
					|| Has<HistoryServiceTopicInfo>();
				updateServiceDependent();
			}
		}, [](const MTPDmessageReplyStoryHeader &data) {
		});
	}

	const auto savedSublistPeer = message.vsaved_peer_id()
		? peerFromMTP(*message.vsaved_peer_id())
		: PeerId();
	const auto requiresMonoforumPeer = _history->peer->amMonoforumAdmin();
	if (!isBusinessShortcut()
		&& (savedSublistPeer || requiresMonoforumPeer)) {
		AddComponents(HistoryMessageSaved::Bit());
		const auto saved = Get<HistoryMessageSaved>();
		saved->sublistPeerId = savedSublistPeer
			? savedSublistPeer
			: _from->id;
		if (_history->peer->isSelf()) {
			saved->savedMessagesSublist
				= _history->owner().savedMessages().sublist(
					_history->owner().peer(saved->sublistPeerId));
		}
	}

	setServiceMessageByAction(action);
}

void HistoryItem::setMedia(const MTPMessageMedia &media) {
	_media = CreateMedia(this, media);
	checkStoryForwardInfo();
	checkBuyButton();
}

void HistoryItem::checkStoryForwardInfo() {
	if (const auto storyId = _media ? _media->storyId() : FullStoryId()) {
		const auto adding = !Has<HistoryMessageForwarded>();
		if (adding) {
			AddComponents(HistoryMessageForwarded::Bit());
		}
		const auto forwarded = Get<HistoryMessageForwarded>();
		if (forwarded->story || adding) {
			const auto peer = history()->owner().peer(storyId.peer);
			forwarded->story = true;
			forwarded->originalSender = peer;
		}
	} else if (const auto forwarded = Get<HistoryMessageForwarded>()) {
		if (forwarded->story) {
			RemoveComponents(HistoryMessageForwarded::Bit());
		}
	}
}

void HistoryItem::applyServiceDateEdition(const MTPDmessageService &data) {
	const auto date = data.vdate().v;
	if (_date == date) {
		return;
	}
	_date = date;
}

void HistoryItem::setServiceMessageByAction(const MTPmessageAction &action) {
	auto prepareChatAddUserText = [this](const MTPDmessageActionChatAddUser &action) {
		auto result = PreparedServiceText();
		const auto &users = action.vusers().v;
		if (users.size() == 1) {
			auto u = _history->owner().user(users[0].v);
			if (u == _from) {
				result.links.push_back(fromLink());
				result.text = tr::lng_action_user_joined(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked);
			} else {
				result.links.push_back(fromLink());
				result.links.push_back(u->createOpenLink());
				result.text = tr::lng_action_add_user(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					lt_user,
					tr::link(u->name(), 2), // Link 2.
					tr::marked);
			}
		} else if (users.isEmpty()) {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_add_somebody(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			for (auto i = 0, l = int(users.size()); i != l; ++i) {
				auto user = _history->owner().user(users[i].v);
				result.links.push_back(user->createOpenLink());

				auto linkText = tr::link(user->name(), 2 + i);
				if (i == 0) {
					result.text = linkText;
				} else if (i + 1 == l) {
					result.text = tr::lng_action_add_users_and_last(
						tr::now,
						lt_accumulated,
						result.text,
						lt_user,
						linkText,
						tr::marked);
				} else {
					result.text = tr::lng_action_add_users_and_one(
						tr::now,
						lt_accumulated,
						result.text,
						lt_user,
						linkText,
						tr::marked);
				}
			}
			result.text = tr::lng_action_add_users_many(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_users,
				result.text,
				tr::marked);
		}
		return result;
	};

	auto prepareChatJoinedByLink = [this](const MTPDmessageActionChatJoinedByLink &action) {
		auto result = PreparedServiceText();
		result.links.push_back(fromLink());
		result.text = tr::lng_action_user_joined_by_link(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			tr::marked);
		return result;
	};

	auto prepareChatCreate = [this](const MTPDmessageActionChatCreate &action) {
		auto result = PreparedServiceText();
		if (_history->peer->isMonoforum()) {
			result.text = tr::lng_action_created_monoforum(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_created_chat(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_title,
				{ .text = qs(action.vtitle()) },
				tr::marked);
		}
		return result;
	};

	auto prepareChannelCreate = [this](const MTPDmessageActionChannelCreate &action) {
		auto result = PreparedServiceText();
		if (_history->peer->isMonoforum()) {
			result.text = tr::lng_action_created_monoforum(
				tr::now,
				tr::marked);
		} else if (isPost()) {
			result.text = tr::lng_action_created_channel(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_created_chat(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_title,
				{ .text = qs(action.vtitle()) },
				tr::marked);
		}
		return result;
	};

	auto prepareChatDeletePhoto = [&](const MTPDmessageActionChatDeletePhoto &action) {
		auto result = PreparedServiceText();
		if (isPost()) {
			result.text = tr::lng_action_removed_photo_channel(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_removed_photo(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		}
		return result;
	};

	auto prepareChatDeleteUser = [this](const MTPDmessageActionChatDeleteUser &action) {
		auto result = PreparedServiceText();
		if (peerFromUser(action.vuser_id()) == _from->id) {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_user_left(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		} else {
			auto user = _history->owner().user(action.vuser_id().v);
			result.links.push_back(fromLink());
			result.links.push_back(user->createOpenLink());
			result.text = tr::lng_action_kick_user(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_user,
				tr::link(user->name(), 2), // Link 2.
				tr::marked);
		}
		return result;
	};

	auto prepareChatEditPhoto = [this](const MTPDmessageActionChatEditPhoto &action) {
		auto result = PreparedServiceText();
		if (isPost()) {
			result.text = tr::lng_action_changed_photo_channel(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_changed_photo(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		}
		return result;
	};

	auto prepareChatEditTitle = [this](const MTPDmessageActionChatEditTitle &action) {
		auto result = PreparedServiceText();
		if (isPost()) {
			result.text = tr::lng_action_changed_title_channel(
				tr::now,
				lt_title,
				{ .text = (qs(action.vtitle())) },
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_changed_title(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_title,
				{ .text = qs(action.vtitle()) },
				tr::marked);
		}
		return result;
	};

	auto preparePinMessage = [&](const MTPDmessageActionPinMessage &) {
		return preparePinnedText();
	};

	auto prepareGameScore = [&](const MTPDmessageActionGameScore &) {
		return prepareGameScoreText();
	};

	auto preparePhoneCall = [&](const MTPDmessageActionPhoneCall &) -> PreparedServiceText {
		Unexpected("PhoneCall type in setServiceMessageFromMtp.");
	};

	auto preparePaymentSent = [&](const MTPDmessageActionPaymentSent &) {
		return preparePaymentSentText();
	};

	auto prepareGramTransfer = [&](const MTPDmessageActionGramTransfer &) {
		return prepareGramTransferText();
	};

	auto prepareTonConnectRequest = [&](const MTPDmessageActionWalletTonConnectRequest &) {
		return prepareTonConnectRequestText();
	};

	auto prepareStarGiftOnchainOffer = [&](const MTPDmessageActionStarGiftOnchainOffer &) {
		return PrepareGiftOnchainOfferText(this);
	};

	auto prepareNoPaidMessagesTokenUsed = [this](const MTPDmessageActionNoPaidMessagesTokenUsed &) {
		auto result = PreparedServiceText();
		if (out()) {
			result.text = tr::lng_action_you_no_paid_token_used(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_no_paid_token_used(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		}
		return result;
	};

	auto preparePaymentSentMe = [&](const MTPDmessageActionPaymentSentMe &data) {
		auto result = PreparedServiceText();
		result.text = (data.is_recurring_used()
			? tr::lng_action_payment_bot_recurring
			: tr::lng_action_payment_bot_done)(
				tr::now,
				lt_amount,
				AmountAndStarCurrency(data.vtotal_amount().v, qs(data.vcurrency())),
				tr::marked);
		return result;
	};

	auto prepareScreenshotTaken = [this](const MTPDmessageActionScreenshotTaken &) {
		auto result = PreparedServiceText();
		if (out()) {
			result.text = tr::lng_action_you_took_screenshot(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_took_screenshot(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		}
		return result;
	};

	auto prepareCustomAction = [&](const MTPDmessageActionCustomAction &action) {
		auto result = PreparedServiceText();
		result.text = { .text = qs(action.vmessage()) };
		return result;
	};

	auto prepareBotAllowed = [&](const MTPDmessageActionBotAllowed &action) {
		auto result = PreparedServiceText();
		if (action.is_attach_menu()) {
			result.text = {
				tr::lng_action_attach_menu_bot_allowed(tr::now)
			};
		} else if (action.is_from_request()) {
			result.text = {
				tr::lng_action_webapp_bot_allowed(tr::now)
			};
		} else if (const auto app = action.vapp()) {
			const auto bot = history()->peer->asUser();
			const auto botId = bot ? bot->id : PeerId();
			const auto info = history()->owner().processBotApp(botId, *app);
			const auto url = (bot && info)
				? history()->session().createInternalLinkFull(
					bot->username() + '/' + info->shortName)
				: QString();
			result.text = tr::lng_action_bot_allowed_from_app(
				tr::now,
				lt_app,
				(url.isEmpty()
					? TextWithEntities{ u"App"_q }
					: tr::link(info->title, url)),
				tr::marked);
		} else {
			const auto domain = qs(action.vdomain().value_or_empty());
			result.text = tr::lng_action_bot_allowed_from_domain(
				tr::now,
				lt_domain,
				tr::link(domain, u"http://"_q + domain),
				tr::marked);
		}
		return result;
	};

	auto prepareSecureValuesSent = [&](const MTPDmessageActionSecureValuesSent &action) {
		auto result = PreparedServiceText();
		auto documents = QStringList();
		for (const auto &type : action.vtypes().v) {
			documents.push_back([&] {
				switch (type.type()) {
				case mtpc_secureValueTypePersonalDetails:
					return tr::lng_action_secure_personal_details(tr::now);
				case mtpc_secureValueTypePassport:
				case mtpc_secureValueTypeDriverLicense:
				case mtpc_secureValueTypeIdentityCard:
				case mtpc_secureValueTypeInternalPassport:
					return tr::lng_action_secure_proof_of_identity(tr::now);
				case mtpc_secureValueTypeAddress:
					return tr::lng_action_secure_address(tr::now);
				case mtpc_secureValueTypeUtilityBill:
				case mtpc_secureValueTypeBankStatement:
				case mtpc_secureValueTypeRentalAgreement:
				case mtpc_secureValueTypePassportRegistration:
				case mtpc_secureValueTypeTemporaryRegistration:
					return tr::lng_action_secure_proof_of_address(tr::now);
				case mtpc_secureValueTypePhone:
					return tr::lng_action_secure_phone(tr::now);
				case mtpc_secureValueTypeEmail:
					return tr::lng_action_secure_email(tr::now);
				}
				Unexpected("Type in prepareSecureValuesSent.");
			}());
		};
		result.links.push_back(_history->peer->createOpenLink());
		result.text = tr::lng_action_secure_values_sent(
			tr::now,
			lt_user,
			tr::link(_history->peer->name(), QString()), // Link 1.
			lt_documents,
			{ .text = documents.join(", ") },
			tr::marked);
		return result;
	};

	auto prepareContactSignUp = [this](const MTPDmessageActionContactSignUp &data) {
		auto result = PreparedServiceText();
		result.links.push_back(fromLink());
		result.text = tr::lng_action_user_registered(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			tr::marked);
		return result;
	};

	auto prepareProximityReached = [this](const MTPDmessageActionGeoProximityReached &action) {
		auto result = PreparedServiceText();
		const auto fromId = peerFromMTP(action.vfrom_id());
		const auto fromPeer = _history->owner().peer(fromId);
		const auto toId = peerFromMTP(action.vto_id());
		const auto toPeer = _history->owner().peer(toId);
		const auto selfId = _from->session().userPeerId();
		const auto distanceMeters = action.vdistance().v;
		const auto distance = [&] {
			if (distanceMeters >= 1000) {
				const auto km = (10 * (distanceMeters / 10)) / 1000.;
				return tr::lng_action_proximity_distance_km(
					tr::now,
					lt_count,
					km);
			} else {
				return tr::lng_action_proximity_distance_m(
					tr::now,
					lt_count,
					distanceMeters);
			}
		}();
		result.text = [&] {
			if (fromId == selfId) {
				result.links.push_back(toPeer->createOpenLink());
				return tr::lng_action_you_proximity_reached(
					tr::now,
					lt_distance,
					{ .text = distance },
					lt_user,
					tr::link(toPeer->name(), QString()), // Link 1.
					tr::marked);
			} else if (toId == selfId) {
				result.links.push_back(fromPeer->createOpenLink());
				return tr::lng_action_proximity_reached_you(
					tr::now,
					lt_from,
					tr::link(fromPeer->name(), QString()), // Link 1.
					lt_distance,
					{ .text = distance },
					tr::marked);
			} else {
				result.links.push_back(fromPeer->createOpenLink());
				result.links.push_back(toPeer->createOpenLink());
				return tr::lng_action_proximity_reached(
					tr::now,
					lt_from,
					tr::link(fromPeer->name(), 1), // Link 1.
					lt_distance,
					{ .text = distance },
					lt_user,
					tr::link(toPeer->name(), 2), // Link 2.
					tr::marked);
			}
		}();
		return result;
	};

	auto prepareGroupCall = [this](const MTPDmessageActionGroupCall &action) {
		auto result = PreparedServiceText();
		if (const auto duration = action.vduration()) {
			const auto seconds = duration->v;
			const auto days = seconds / 86400;
			const auto hours = seconds / 3600;
			const auto minutes = seconds / 60;
			auto text = (days > 1)
				? tr::lng_days(tr::now, lt_count, days)
				: (hours > 1)
				? tr::lng_hours(tr::now, lt_count, hours)
				: (minutes > 1)
				? tr::lng_minutes(tr::now, lt_count, minutes)
				: tr::lng_seconds(tr::now, lt_count, seconds);
			if (_history->peer->isBroadcast()) {
				result.text = tr::lng_action_group_call_finished(
					tr::now,
					lt_duration,
					{ .text = text },
					tr::marked);
			} else {
				result.links.push_back(fromLink());
				result.text = tr::lng_action_group_call_finished_group(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					lt_duration,
					{ .text = text },
					tr::marked);
			}
			return result;
		}
		if (_history->peer->isBroadcast()) {
			result.text = tr::lng_action_group_call_started_channel(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_group_call_started_group(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		}
		return result;
	};

	auto prepareInviteToGroupCall = [this](const MTPDmessageActionInviteToGroupCall &action) {
		const auto callId = CallIdFromInput(action.vcall());
		const auto owner = &_history->owner();
		const auto peer = _history->peer;
		for (const auto &id : action.vusers().v) {
			const auto user = owner->user(id.v);
			if (callId) {
				owner->registerInvitedToCallUser(callId, peer, user, false);
			}
		};
		const auto linkCallId = PeerHasThisCall(peer, callId).value_or(false)
			? callId
			: 0;
		return prepareInvitedToCallText(
			ParseInvitedToCallUsers(this, action.vusers().v),
			linkCallId);
	};

	auto prepareSetMessagesTTL = [this](const MTPDmessageActionSetMessagesTTL &action) {
		auto result = PreparedServiceText();
		const auto period = action.vperiod().v;
		const auto duration = (period == 5)
			? u"5 seconds"_q
			: Ui::FormatTTL(period);
		if (const auto from = action.vauto_setting_from(); from && period) {
			if (const auto peer = _from->owner().peer(peerFromUser(*from))) {
				result.text = (peer->id == peer->session().userPeerId())
					? tr::lng_action_ttl_global_me(
						tr::now,
						lt_duration,
						{ .text = duration },
						tr::marked)
					: tr::lng_action_ttl_global(
						tr::now,
						lt_from,
						tr::link(peer->name(), 1), // Link 1.
						lt_duration,
						{ .text = duration },
						tr::marked);
				return result;
			}
		}
		if (isPost()) {
			if (!period) {
				result.text = tr::lng_action_ttl_removed_channel(
					tr::now,
					tr::marked);
			} else {
				result.text = tr::lng_action_ttl_changed_channel(
					tr::now,
					lt_duration,
					{ .text = duration },
					tr::marked);
			}
		} else if (_from->isSelf()) {
			if (!period) {
				result.text = tr::lng_action_ttl_removed_you(
					tr::now,
					tr::marked);
			} else {
				result.text = tr::lng_action_ttl_changed_you(
					tr::now,
					lt_duration,
					{ .text = duration },
					tr::marked);
			}
		} else {
			result.links.push_back(fromLink());
			if (!period) {
				result.text = tr::lng_action_ttl_removed(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked);
			} else {
				result.text = tr::lng_action_ttl_changed(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					lt_duration,
					{ .text = duration },
					tr::marked);
			}
		}
		return result;
	};

	auto prepareGroupCallScheduled = [&](const MTPDmessageActionGroupCallScheduled &data) {
		return prepareCallScheduledText(data.vschedule_date().v);
	};

	auto prepareSetChatTheme = [this](const MTPDmessageActionSetChatTheme &action) {
		auto result = PreparedServiceText();
		action.vtheme().match([&](const MTPDchatTheme &data) {
			const auto text = qs(data.vemoticon());
			if (!text.isEmpty()) {
				if (_from->isSelf()) {
					result.text = tr::lng_action_you_theme_changed(
						tr::now,
						lt_emoji,
						{ .text = text },
						tr::marked);
				} else {
					result.links.push_back(fromLink());
					result.text = tr::lng_action_theme_changed(
						tr::now,
						lt_from,
						fromLinkText(), // Link 1.
						lt_emoji,
						{ .text = text },
						tr::marked);
				}
			} else {
				if (_from->isSelf()) {
					result.text = tr::lng_action_you_theme_disabled(
						tr::now,
						tr::marked);
				} else {
					result.links.push_back(fromLink());
					result.text = tr::lng_action_theme_disabled(
						tr::now,
						lt_from,
						fromLinkText(), // Link 1.
						tr::marked);
				}
			}
		}, [&](const MTPDchatThemeUniqueGift &data) {
			data.vgift().match([&](const MTPDstarGiftUnique &data) {
				const auto giftName = tr::bold(Data::UniqueGiftName(
					qs(data.vtitle()),
					data.vnum().v));
				if (_from->isSelf()) {
					result.text = tr::lng_action_you_gift_theme_changed(
						tr::now,
						lt_name,
						giftName,
						tr::marked);
				} else {
					result.links.push_back(fromLink());
					result.text = tr::lng_action_gift_theme_changed(
						tr::now,
						lt_from,
						fromLinkText(),
						lt_name,
						giftName,
						tr::marked);
				}
			}, [](const MTPDstarGift &) {
			});
		});
		return result;
	};

	auto prepareChatJoinedByRequest = [this](const MTPDmessageActionChatJoinedByRequest &action) {
		auto result = PreparedServiceText();
		result.links.push_back(fromLink());
		result.text = tr::lng_action_user_joined_by_request(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			tr::marked);
		return result;
	};

	auto prepareChatJoinedViaCommunity = [this](
			const MTPDmessageActionChatJoinedViaCommunity &action) {
		auto result = PreparedServiceText();
		result.links.push_back(fromLink());
		const auto joined = Get<HistoryServiceJoinedViaCommunity>();
		const auto community = (joined && joined->community)
			? joined->community
			: _history->owner().channelLoaded(
				ChannelId(action.vcommunity_id().v));
		if (community && !community->name().isEmpty()) {
			result.links.push_back(community->createOpenLink());
			result.text = tr::lng_action_user_joined_via_community(
				tr::now,
				lt_from,
				fromLinkText(),
				lt_community,
				tr::link(community->name(), 2),
				tr::marked);
		} else {
			result.text = tr::lng_action_user_joined_via_community_unknown(
				tr::now,
				lt_from,
				fromLinkText(),
				tr::marked);
		}
		return result;
	};

	auto prepareWebViewDataSent = [](const MTPDmessageActionWebViewDataSent &action) {
		auto result = PreparedServiceText();
		result.text = tr::lng_action_webview_data_done(
			tr::now,
			lt_text,
			{ .text = qs(action.vtext()) },
			tr::marked);
		return result;
	};

	auto prepareGiftPremium = [&](
			const MTPDmessageActionGiftPremium &action) {
		const auto session = &_history->session();
		const auto isSelf = _from->isSelf();
		const auto peer = isSelf ? _history->peer : _from;
		session->giftBoxStickersPacks().load();
		return PrepareGiftCostText(
			_from,
			peer,
			isSelf,
			action.vamount().v,
			qs(action.vcurrency()));
	};

	auto prepareTopicCreate = [&](const MTPDmessageActionTopicCreate &action) {
		auto result = PreparedServiceText();
		const auto topicUrl = UrlClickHandler::EncodeInternalWrappedUrl(
			u"https://t.me/c/%1/%2"_q
				.arg(peerToChannel(_history->peer->id).bare)
				.arg(id.bare));
		result.text = tr::lng_action_topic_created(
			tr::now,
			lt_topic,
			tr::link(
				Data::ForumTopicIconWithTitle(
					id,
					action.vicon_emoji_id().value_or_empty(),
					qs(action.vtitle())),
				topicUrl),
			tr::marked);
		return result;
	};

	auto prepareTopicEdit = [&](const MTPDmessageActionTopicEdit &action) {
		auto result = PreparedServiceText();
		const auto linkText = history()->peer->isBot()
			? tr::lng_action_topic_bot_thread(tr::now)
			: tr::lng_action_topic_placeholder(tr::now);
		if (const auto closed = action.vclosed()) {
			result.links.push_back(fromLink());
			result.text = (mtpIsTrue(*closed)
				? tr::lng_action_topic_closed_inside_by(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked)
				: tr::lng_action_topic_reopened_inside_by(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked));
		} else if (const auto hidden = action.vhidden()) {
			result.text = { mtpIsTrue(*hidden)
				? tr::lng_action_topic_hidden_inside(tr::now)
				: tr::lng_action_topic_unhidden_inside(tr::now) };
		} else if (!action.vtitle()) {
			if (const auto icon = action.vicon_emoji_id()) {
				if (const auto iconId = icon->v) {
					result.links.push_back(fromLink());
					result.text = tr::lng_action_topic_icon_changed(
						tr::now,
						lt_from,
						fromLinkText(), // Link 1.
						lt_link,
						{ linkText },
						lt_emoji,
						Data::SingleCustomEmoji(iconId),
						tr::marked);
				} else {
					result.links.push_back(fromLink());
					result.text = tr::lng_action_topic_icon_removed(
						tr::now,
						lt_from,
						fromLinkText(), // Link 1.
						lt_link,
						{ linkText },
						tr::marked);
				}
			}
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_topic_renamed(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_link,
				{ linkText },
				lt_title,
				Data::ForumTopicIconWithTitle(
					topicRootId(),
					action.vicon_emoji_id().value_or_empty(),
					qs(*action.vtitle())),
				tr::marked);
		}
		if (result.text.empty()) {
			result.text = { tr::lng_message_empty(tr::now) };
		}
		return result;
	};

	auto prepareSuggestProfilePhoto = [this](const MTPDmessageActionSuggestProfilePhoto &action) {
		auto result = PreparedServiceText{};
		const auto isSelf = (_from->id == _from->session().userPeerId());
		const auto isVideo = action.vphoto().match([&](const MTPDphoto &data) {
			return data.vvideo_sizes().has_value()
				&& !data.vvideo_sizes()->v.isEmpty();
		}, [](const MTPDphotoEmpty &) {
			return false;
		});
		const auto peer = isSelf ? history()->peer : _from;
		const auto user = peer->asUser();
		const auto name = (user && !user->firstName.isEmpty())
			? user->firstName
			: peer->name();
		result.links.push_back(peer->createOpenLink());
		result.text = (isSelf
			? (isVideo
				? tr::lng_action_suggested_video_me
				: tr::lng_action_suggested_photo_me)
			: (isVideo
				? tr::lng_action_suggested_video
				: tr::lng_action_suggested_photo))(
				tr::now,
				lt_user,
				tr::link(name, 1), // Link 1.
				tr::marked);
		return result;
	};

	auto prepareRequestedPeer = [&](
			const MTPDmessageActionRequestedPeer &action) {
		auto result = PreparedServiceText{};
		result.links.push_back(history()->peer->createOpenLink());

		const auto &list = action.vpeers().v;
		for (auto i = 0, count = int(list.size()); i != count; ++i) {
			const auto id = peerFromMTP(list[i]);

			auto user = _history->owner().peer(id);
			result.links.push_back(user->createOpenLink());

			auto linkText = tr::link(user->name(), 2 + i);
			if (i == 0) {
				result.text = linkText;
			} else if (i + 1 == count) {
				result.text = tr::lng_action_add_users_and_last(
					tr::now,
					lt_accumulated,
					result.text,
					lt_user,
					linkText,
					tr::marked);
			} else {
				result.text = tr::lng_action_add_users_and_one(
					tr::now,
					lt_accumulated,
					result.text,
					lt_user,
					linkText,
					tr::marked);
			}
		}

		result.text = tr::lng_action_shared_chat_with_bot(
			tr::now,
			lt_chat,
			result.text,
			lt_bot,
			tr::link(history()->peer->name(), 1),
			tr::marked);
		return result;
	};

	auto prepareSetChatWallPaper = [&](
			const MTPDmessageActionSetChatWallPaper &action) {
		const auto isSelf = (_from->id == _from->session().userPeerId());
		const auto same = action.is_same();
		const auto both = action.is_for_both();
		const auto peer = isSelf ? history()->peer : _from;
		const auto user = peer->asUser();
		const auto name = (user && !user->firstName.isEmpty())
			? user->firstName
			: peer->name();
		auto result = PreparedServiceText{};
		if (!isSelf) {
			result.links.push_back(peer->createOpenLink());
		}
		result.text = isSelf
			? ((!same && both)
				? tr::lng_action_set_wallpaper_both_me(
					tr::now,
					lt_user,
					tr::link(tr::bold(name), 1),
					tr::marked)
				: (same
					? tr::lng_action_set_same_wallpaper_me
					: tr::lng_action_set_wallpaper_me)(
						tr::now,
						tr::marked))
			: (same
				? tr::lng_action_set_same_wallpaper
				: tr::lng_action_set_wallpaper)(
					tr::now,
					lt_user,
					tr::link(tr::bold(name), 1),
					tr::marked);
		return result;
	};

	auto prepareGiftCode = [&](const MTPDmessageActionGiftCode &action) {
		auto result = PreparedServiceText();
		_history->session().giftBoxStickersPacks().load();
		if (const auto boosted = action.vboost_peer()) {
			result.text = {
				(action.is_unclaimed()
					? tr::lng_prize_unclaimed_about
					: action.is_via_giveaway()
					? tr::lng_prize_about
					: tr::lng_prize_gift_about)(
						tr::now,
						lt_channel,
						_from->owner().peer(
							peerFromMTP(*action.vboost_peer()))->name()),
			};
		} else {
			const auto isSelf = (_from->id == _from->session().userPeerId());
			const auto peer = isSelf ? _history->peer : _from;
			const auto cost = AmountAndStarCurrency(
				action.vamount().value_or_empty(),
				qs(action.vcurrency().value_or_empty()));
			result.links.push_back(peer->createOpenLink());
			result.text = isSelf
				? tr::lng_action_gift_sent(tr::now,
					lt_cost,
					cost,
					tr::marked)
				: tr::lng_action_gift_received(
					tr::now,
					lt_user,
					tr::link(peer->shortName(), 1), // Link 1.
					lt_cost,
					cost,
					tr::marked);

		}
		return result;
	};

	auto prepareGiveawayLaunch = [&](const MTPDmessageActionGiveawayLaunch &action) {
		const auto credits = action.vstars().value_or_empty();
		auto result = PreparedServiceText();
		result.links.push_back(fromLink());
		result.text = credits
			? (_history->peer->isMegagroup()
				? tr::lng_action_giveaway_credits_started_group
				: tr::lng_action_giveaway_credits_started)(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					lt_amount,
					tr::lng_action_giveaway_credits_started_amount(
						tr::now,
						lt_count_decimal,
						float64(credits),
						tr::bold),
					tr::marked)
			: (_history->peer->isMegagroup()
				? tr::lng_action_giveaway_started_group
				: tr::lng_action_giveaway_started)(
					tr::now,
					lt_from,
					fromLinkText(), // Link 1.
					tr::marked);
		return result;
	};

	auto prepareGiveawayResults = [&](const MTPDmessageActionGiveawayResults &action) {
		auto result = PreparedServiceText();
		const auto winners = action.vwinners_count().v;
		const auto unclaimed = action.vunclaimed_count().v;
		const auto credits = action.is_stars();
		result.text = {
			(!winners
				? tr::lng_action_giveaway_results_none(tr::now)
				: (credits && unclaimed)
				? tr::lng_action_giveaway_results_credits_some(tr::now)
				: (!credits && unclaimed)
				? tr::lng_action_giveaway_results_some(tr::now)
				: (credits && !unclaimed)
				? tr::lng_action_giveaway_results_credits(
					tr::now,
					lt_count,
					winners)
				: tr::lng_action_giveaway_results(tr::now, lt_count, winners))
		};
		return result;
	};

	auto prepareBoostApply = [&](const MTPDmessageActionBoostApply &action) {
		auto result = PreparedServiceText();
		const auto boosts = action.vboosts().v;
		const auto isSelf = (_from->id == _from->session().userPeerId());
		result.links.push_back(fromLink());
		result.text = isSelf
			? tr::lng_action_boost_apply_me(tr::now, tr::marked)
			: tr::lng_action_boost_apply(
				tr::now,
				lt_count,
				boosts,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		const auto channel = _history->peer->asChannel();
		setCustomServiceLink(std::make_shared<LambdaClickHandler>([=](
				ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			const auto weak = my.sessionWindow;
			if (const auto strong = channel ? weak.get() : nullptr) {
				strong->resolveBoostState(channel);
			}
		}));
		return result;
	};
	auto preparePaymentRefunded = [&](const MTPDmessageActionPaymentRefunded &action) {
		auto result = PreparedServiceText();
		const auto refund = Get<HistoryServicePaymentRefund>();
		Assert(refund != nullptr);
		Assert(refund->peer != nullptr);

		const auto amount = refund->amount;
		const auto currency = refund->currency;
		result.links.push_back(refund->peer->createOpenLink());
		result.text = tr::lng_action_payment_refunded(
			tr::now,
			lt_peer,
			tr::link(refund->peer->name(), 1), // Link 1.
			lt_amount,
			AmountAndStarCurrency(amount, currency),
			tr::marked);
		return result;
	};

	auto prepareGiftStars = [&](
			const MTPDmessageActionGiftStars &action) {
		const auto isSelf = (_from->id == _from->session().userPeerId());
		const auto peer = isSelf ? _history->peer : _from;
		_history->session().giftBoxStickersPacks().load();
		return PrepareGiftCostText(
			_from,
			peer,
			isSelf,
			action.vamount().v,
			qs(action.vcurrency()));
	};

	auto prepareGiftTon = [&](
			const MTPDmessageActionGiftTon &action) {
		const auto isSelf = (_from->id == _from->session().userPeerId());
		const auto peer = isSelf ? _history->peer : _from;
		_history->session().giftBoxStickersPacks().tonLoad();
		return PrepareGiftCostText(
			_from,
			peer,
			isSelf,
			action.vamount().v,
			qs(action.vcurrency()));
	};

	auto prepareGiftPrize = [&](
			const MTPDmessageActionPrizeStars &action) {
		auto result = PreparedServiceText();
		_history->session().giftBoxStickersPacks().load();
		result.text = {
			(action.is_unclaimed()
				? tr::lng_prize_unclaimed_about
				: tr::lng_prize_about)(
					tr::now,
					lt_channel,
					_from->owner().peer(
						peerFromMTP(action.vboost_peer()))->name()),
		};
		return result;
	};

	auto prepareStarGift = [&](
			const MTPDmessageActionStarGift &action) {
		auto result = PreparedServiceText();
		const auto upgradeGifted = action.is_prepaid_upgrade();
		const auto upgradeSeparate = action.is_upgrade_separate();
		const auto isSelf = _from->isSelf();
		const auto peer = isSelf ? _history->peer : _from;
		const auto stars = action.vgift().match([&](
				const MTPDstarGift &data) {
			return upgradeGifted
				? uint64(action.vupgrade_stars().value_or_empty())
				: upgradeSeparate
				? uint64(data.vstars().v)
				: (uint64(data.vstars().v)
					+ uint64(action.vupgrade_stars().value_or_empty()));
		}, [](const MTPDstarGiftUnique &) {
			return uint64();
		});
		if (!stars) {
			if (!isSelf) {
				result.links.push_back(peer->createOpenLink());
			}
			result.text = isSelf
				? tr::lng_action_gift_unique_sent(
					tr::now,
					tr::marked)
				: tr::lng_action_gift_unique_received(
					tr::now,
					lt_user,
					tr::link(peer->shortName(), 1), // Link 1.
					tr::marked);
			return result;
		}
		const auto cost = TextWithEntities{
			tr::lng_action_gift_for_stars(tr::now, lt_count, stars),
		};
		const auto giftPeer = action.vpeer()
			? peerFromMTP(*action.vpeer())
			: PeerId();
		const auto service = _from->isServiceUser();
		const auto toChannel = service && peerIsChannel(giftPeer);
		const auto anonymous = service && !toChannel;
		if (toChannel) {
			const auto fromId = action.vfrom_id()
				? peerFromMTP(*action.vfrom_id())
				: PeerId();
			const auto from = fromId
				? peer->owner().peer(fromId).get()
				: nullptr;
			const auto channel = peer->owner().channel(
				peerToChannel(giftPeer));
			if (!from || from->isSelf()) {
				result.links.push_back(channel->createOpenLink());
				if (upgradeGifted) {
					result.text = tr::lng_action_gift_sent_upgrade_self_channel(
						tr::now,
						lt_cost,
						cost,
						lt_name,
						tr::link(channel->name(), 1),
						tr::marked);
				} else {
					result.text = tr::lng_action_gift_sent_self_channel(
							tr::now,
							lt_name,
							tr::link(channel->name(), 1),
							lt_cost,
							cost,
							tr::marked);
				}
			} else {
				result.links.push_back(from->createOpenLink());
				result.links.push_back(channel->createOpenLink());
				if (upgradeGifted) {
					result.text = tr::lng_action_gift_sent_upgrade_self_other(
						tr::now,
						lt_cost,
						cost,
						lt_name,
						tr::link(channel->name(), 2),
						lt_user,
						tr::link(from->shortName(), 1),
						tr::marked);
				} else {
					result.text = tr::lng_action_gift_sent_channel(
						tr::now,
						lt_user,
						tr::link(from->shortName(), 1),
						lt_name,
						tr::link(channel->name(), 2),
						lt_cost,
						cost,
						tr::marked);
				}
			}
		} else if (anonymous || _history->peer->isSelf()) {
			result.text = (action.is_auction_acquired()
				? tr::lng_action_gift_auction_won
				: anonymous
				? tr::lng_action_gift_received_anonymous
				: tr::lng_action_gift_self_bought)(
					tr::now,
					lt_cost,
					cost,
					tr::marked);
		} else if (upgradeGifted) {
			// Who sent the gift.
			const auto fromId = action.vfrom_id()
				? peerFromMTP(*action.vfrom_id())
				: PeerId();
			const auto from = fromId
				? peer->owner().peer(fromId).get()
				: nullptr;
			if (isSelf) {
				result.links.push_back(peer->createOpenLink());
				if (!from || from->isSelf()) {
					result.text = tr::lng_action_gift_sent_upgrade_self(
						tr::now,
						lt_cost,
						cost,
						tr::marked);
				} else {
					result.links.push_back(from->createOpenLink());
					result.text = tr::lng_action_gift_sent_upgrade_self_other(
						tr::now,
						lt_cost,
						cost,
						lt_name,
						tr::link(peer->shortName(), 1),
						lt_user,
						tr::link(from->shortName(), 2),
						tr::marked);
				}
			} else {
				result.links.push_back(peer->createOpenLink());
				if (from && from != peer && !from->isSelf()) {
					result.links.push_back(from->createOpenLink());
					result.text = tr::lng_action_gift_sent_upgrade_other(
						tr::now,
						lt_from,
						tr::link(peer->shortName(), 1),
						lt_cost,
						cost,
						lt_user,
						tr::link(from->shortName(), 2),
						tr::marked);
				} else {
					result.text = tr::lng_action_gift_sent_upgrade(
						tr::now,
						lt_from,
						tr::link(peer->shortName(), 1),
						lt_cost,
						cost,
						tr::marked);
				}
			}
		} else {
			if (!isSelf) {
				result.links.push_back(peer->createOpenLink());
			}
			result.text = isSelf
				? tr::lng_action_gift_sent(
					tr::now,
					lt_cost,
					cost,
					tr::marked)
				: tr::lng_action_gift_received(
					tr::now,
					lt_user,
					tr::link(peer->shortName(), 1), // Link 1.
					lt_cost,
					cost,
					tr::marked);
		}
		return result;
	};

	auto prepareStarGiftUnique = [&](
			const MTPDmessageActionStarGiftUnique &action) {
		auto result = PreparedServiceText();
		const auto isSelf = _from->isSelf();
		const auto resale = CreditsAmountFromTL(action.vresale_amount());
		const auto fromOffer = action.is_from_offer();
		const auto resaleCost = !resale
			? tr::marked()
			: tr::marked(PrepareCreditsAmountText(resale));
		const auto giftPeer = action.vpeer()
			? peerFromMTP(*action.vpeer())
			: PeerId();
		const auto service = _from->isServiceUser();
		const auto toChannel = service && peerIsChannel(giftPeer);
		const auto upgradeHelped = action.is_prepaid_upgrade();
		const auto peer = isSelf ? _history->peer : _from;
		const auto fromId = action.vfrom_id()
			? peerFromMTP(*action.vfrom_id())
			: PeerId();
		const auto from = fromId ? peer->owner().peer(fromId) : peer;
		if (toChannel) {
			const auto channel = peer->owner().channel(
				peerToChannel(giftPeer));
			if (!from->isServiceUser() && !from->isSelf()) {
				result.links.push_back(from->createOpenLink());
				if (resale) {
					result.links.push_back(channel->createOpenLink());
				}
				result.text = resale
					? tr::lng_action_gift_sent_channel(
						tr::now,
						lt_user,
						tr::link(from->shortName(), 1),
						lt_name,
						tr::link(channel->name(), 2),
						lt_cost,
						resaleCost,
						tr::marked)
					: (action.is_upgrade()
						? tr::lng_action_gift_upgraded_channel
						: tr::lng_action_gift_transferred_channel)(
							tr::now,
							lt_user,
							tr::link(from->shortName(), 1),
							lt_channel,
							tr::link(channel->name(), 2),
							tr::marked);
			} else {
				result.text = resale
					? tr::lng_action_gift_sent_self_channel(
						tr::now,
						lt_name,
						tr::link(channel->name(), 1),
						lt_cost,
						resaleCost,
						tr::marked)
					: (from->isServiceUser()
						? tr::lng_action_gift_transferred_unknown_channel
						: action.is_upgrade()
						? tr::lng_action_gift_upgraded_self_channel
						: tr::lng_action_gift_transferred_self_channel)(
							tr::now,
							lt_channel,
							tr::link(channel->name(), 1),
							tr::marked);
			}
			result.links.push_back(channel->createOpenLink());
		} else {
			if (upgradeHelped) {
				result.links.push_back(peer->createOpenLink());
				if (isSelf) {
					result.text = tr::lng_action_gift_upgraded_helped_self(
						tr::now,
						lt_user,
						tr::link(peer->shortName(), 1),
						tr::marked);
				} else {
					result.text = tr::lng_action_gift_upgraded_helped(
						tr::now,
						lt_user,
						tr::link(peer->shortName(), 1),
						tr::marked);
				}
			} else if (!from->isServiceUser() && !_history->peer->isSelf()) {
				if (!resale || !isSelf) {
					result.links.push_back(from->createOpenLink());
				}
				result.text = fromOffer
					? (isSelf
						? tr::lng_action_gift_sent_sold(
							tr::now,
							lt_cost,
							resaleCost,
							tr::marked)
						: tr::lng_action_gift_received_sold(
							tr::now,
							lt_user,
							tr::link(peer->shortName(), 1), // Link 1.
							lt_cost,
							resaleCost,
							tr::marked))
					: resale
					? (isSelf
						? tr::lng_action_gift_sent(
							tr::now,
							lt_cost,
							resaleCost,
							tr::marked)
						: tr::lng_action_gift_received(
							tr::now,
							lt_user,
							tr::link(peer->shortName(), 1), // Link 1.
							lt_cost,
							resaleCost,
							tr::marked))
					: (action.is_upgrade()
						? (isSelf
							? tr::lng_action_gift_upgraded_mine
							: tr::lng_action_gift_upgraded)
						: (isSelf
							? tr::lng_action_gift_transferred_mine
							: tr::lng_action_gift_transferred))(
								tr::now,
								lt_user,
								tr::link(from->shortName(), 1),
								tr::marked);
			} else if (action.is_assigned() && !resale) {
				const auto gift = Api::FromTL(
					&history()->session(),
					action.vgift());
				result.text = tr::lng_action_gift_displayed_self(
					tr::now,
					lt_name,
					TextWithEntities{ (gift && gift->unique)
						? Data::UniqueGiftName(*gift->unique)
						: QString(),
					},
					tr::marked);
			} else if (action.is_craft()) {
				result.text = tr::lng_action_gift_crafted(
					tr::now,
					tr::marked);
			} else {
				result.text = resale
					? tr::lng_action_gift_self_bought(
						tr::now,
						lt_cost,
						resaleCost,
						tr::marked)
					: (from->isServiceUser()
						? tr::lng_action_gift_transferred_unknown
						: action.is_upgrade()
						? tr::lng_action_gift_upgraded_self
						: tr::lng_action_gift_transferred_self)(
							tr::now,
							tr::marked);
			}
		}
		return result;
	};

	auto preparePaidMessagesRefunded = [&](const MTPDmessageActionPaidMessagesRefunded &action) {
		auto result = PreparedServiceText();
		const auto sublist = _history->amMonoforumAdmin()
			? savedSublist()
			: nullptr;
		const auto recipient = sublist
			? sublist->sublistPeer().get()
			: _history->peer.get();
		if (_from->isSelf() || sublist) {
			result.links.push_back(recipient->createOpenLink());
			result.text = tr::lng_action_paid_message_refund_self(
				tr::now,
				lt_count,
				action.vstars().v,
				lt_name,
				tr::link(recipient->shortName(), 1),
				tr::marked);
		} else {
			result.links.push_back(_from->createOpenLink());
			result.text = tr::lng_action_paid_message_refund(
				tr::now,
				lt_count,
				action.vstars().v,
				lt_from,
				tr::link(_from->shortName(), 1),
				tr::marked);
		}
		return result;
	};

	auto preparePaidMessagesPrice = [&](const MTPDmessageActionPaidMessagesPrice &action) {
		const auto stars = action.vstars().v;
		const auto broadcastAllowed = action.is_broadcast_messages_allowed();
		auto result = PreparedServiceText();
		result.text = _history->peer->isBroadcast()
			? (stars > 0
				? tr::lng_action_direct_messages_paid(
					tr::now,
					lt_count,
					stars,
					tr::marked)
				: broadcastAllowed
				? tr::lng_action_direct_messages_enabled(
					tr::now,
					tr::marked)
				: tr::lng_action_direct_messages_disabled(
					tr::now,
					tr::marked))
			: stars
			? tr::lng_action_message_price_paid(
				tr::now,
				lt_count,
				stars,
				tr::marked)
			: tr::lng_action_message_price_free(
				tr::now,
				tr::marked);
		return result;
	};

	auto prepareTodoCompletions = [&](const MTPDmessageActionTodoCompletions &) {
		return prepareTodoCompletionsText();
	};

	auto prepareTodoAppendTasks = [&](const MTPDmessageActionTodoAppendTasks &) {
		return prepareTodoAppendTasksText();
	};

	auto preparePollAppendAnswer = [&](const MTPDmessageActionPollAppendAnswer &) {
		return preparePollAppendAnswerText();
	};

	auto preparePollDeleteAnswer = [&](const MTPDmessageActionPollDeleteAnswer &) {
		return preparePollDeleteAnswerText();
	};

	auto prepareSuggestedPostApproval = [&](const MTPDmessageActionSuggestedPostApproval &data) {
		return PreparedServiceText{ { data.is_rejected()
			? tr::lng_action_post_rejected(tr::now)
			: data.is_balance_too_low()
			? tr::lng_action_not_enough_funds(tr::now)
			: tr::lng_suggest_action_agreement(tr::now) } };
	};

	auto prepareSuggestedPostSuccess = [&](const MTPDmessageActionSuggestedPostSuccess &data) {
		const auto price = CreditsAmountFromTL(&data.vprice());
		auto result = PreparedServiceText();
		result.links.push_back(_from->createOpenLink());
		result.text = (price.stars()
			? tr::lng_action_suggest_success_stars
			: tr::lng_action_suggest_success_ton)(
				tr::now,
				lt_count_decimal,
				price.value(),
				lt_from,
				tr::link(_from->shortName(), 1),
				tr::marked);
		return result;
	};

	auto prepareSuggestedPostRefund = [&](const MTPDmessageActionSuggestedPostRefund &data) {
		return PreparedServiceText{ { data.is_payer_initiated()
			? tr::lng_action_suggest_refund_user(tr::now)
			: tr::lng_action_suggest_refund_admin(tr::now)
		} };
	};

	auto prepareConferenceCall = [&](const MTPDmessageActionConferenceCall &) -> PreparedServiceText {
		Unexpected("PhoneCall type in setServiceMessageFromMtp.");
	};

	auto prepareSuggestBirthday = [&](const MTPDmessageActionSuggestBirthday &action) {
		auto result = PreparedServiceText{};
		const auto isSelf = (_from->id == _from->session().userPeerId());
		const auto peer = isSelf ? history()->peer : _from;
		const auto user = peer->asUser();
		const auto name = (user && !user->firstName.isEmpty())
			? user->firstName
			: peer->name();
		result.links.push_back(peer->createOpenLink());
		result.text = (isSelf
			? tr::lng_action_suggested_birthday_me
			: tr::lng_action_suggested_birthday)(
				tr::now,
				lt_user,
				tr::link(name, 1), // Link 1.
				tr::marked);
		return result;
	};

	auto prepareStarGiftPurchaseOffer = [&](const MTPDmessageActionStarGiftPurchaseOffer &action) {
		auto result = PreparedServiceText{};
		action.vgift().match([&](const MTPDstarGiftUnique &data) {
			const auto amount = CreditsAmountFromTL(action.vprice());
			const auto cost = tr::marked(PrepareCreditsAmountText(amount));
			const auto giftName = tr::bold(Data::UniqueGiftName(
				qs(data.vtitle()),
				data.vnum().v));
			if (_from->isSelf()) {
				result.text = tr::lng_action_gift_offer_you(
					tr::now,
					lt_cost,
					cost,
					lt_name,
					giftName,
					tr::marked);
			} else {
				result.text = tr::lng_action_gift_offer_incoming(
					tr::now,
					lt_amount,
					cost,
					tr::marked);
			}
		}, [](const MTPDstarGift &) {
		});
		return result;
	};

	auto prepareStarGiftPurchaseOfferDeclined = [&](const MTPDmessageActionStarGiftPurchaseOfferDeclined &action) {
		auto result = PreparedServiceText{};
		action.vgift().match([&](const MTPDstarGiftUnique &data) {
			const auto amount = CreditsAmountFromTL(action.vprice());
			const auto cost = tr::marked(PrepareCreditsAmountText(amount));
			const auto giftName = tr::bold(Data::UniqueGiftName(
				qs(data.vtitle()),
				data.vnum().v));
			const auto expired = action.is_expired();
			if (_from->isSelf()) {
				result.links.push_back(_history->peer->createOpenLink());
				result.text = expired
					? tr::lng_action_gift_offer_expired(
						tr::now,
						lt_user,
						tr::link(st::wrap_rtl(_history->peer->name()), 1),
						lt_name,
						giftName,
						lt_cost,
						cost,
						tr::marked)
					: tr::lng_action_gift_offer_declined_you(
						tr::now,
						lt_user,
						tr::link(st::wrap_rtl(_history->peer->name()), 1),
						lt_name,
						giftName,
						lt_cost,
						cost,
						tr::marked);
			} else {
				if (!expired) {
					result.links.push_back(fromLink());
				}
				result.text = expired
					? tr::lng_action_gift_offer_expired_your(
						tr::now,
						lt_name,
						giftName,
						lt_cost,
						cost,
						tr::marked)
					: tr::lng_action_gift_offer_declined(
						tr::now,
						lt_user,
						fromLinkText(),
						lt_name,
						giftName,
						lt_cost,
						cost,
						tr::marked);
			}
		}, [](const MTPDstarGift &) {
		});
		return result;
	};

	auto prepareNewCreatorPending = [this](const MTPDmessageActionNewCreatorPending &action) {
		auto result = PreparedServiceText();
		auto user = _history->owner().user(action.vnew_creator_id().v);
		result.links.push_back(fromLink());
		result.links.push_back(user->createOpenLink());
		result.text = tr::lng_action_new_creator_pending(
			tr::now,
			lt_user,
			tr::link(user->name(), 2),
			lt_from,
			fromLinkText(),
			tr::marked);
		return result;
	};

	auto prepareChangeCreator = [this](const MTPDmessageActionChangeCreator &action) {
		auto result = PreparedServiceText();
		auto user = _history->owner().user(action.vnew_creator_id().v);
		result.links.push_back(fromLink());
		result.links.push_back(user->createOpenLink());
		result.text = tr::lng_action_change_creator(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_user,
			tr::link(user->name(), 2),
			tr::marked);
		return result;
	};

	auto prepareNoForwardsToggle = [this](const MTPDmessageActionNoForwardsToggle &action) {
		auto result = PreparedServiceText();
		const auto enabled = mtpIsTrue(action.vnew_value());
		const auto prevEnabled = mtpIsTrue(action.vprev_value());
		if (enabled == prevEnabled) {
			result.text = tr::lng_action_no_forwards_still_disabled(
				tr::now,
				tr::marked);
		} else if (out()) {
			result.text = (enabled
				? tr::lng_action_no_forwards_you_disabled
				: tr::lng_action_no_forwards_you_enabled)(
					tr::now,
					tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = (enabled
				? tr::lng_action_no_forwards_disabled
				: tr::lng_action_no_forwards_enabled)(
					tr::now,
					lt_from,
					fromLinkText(),
					tr::marked);
		}
		return result;
	};

	auto prepareNoForwardsRequest = [this](const MTPDmessageActionNoForwardsRequest &action) {
		auto result = PreparedServiceText();
		const auto nfr = Get<HistoryServiceNoForwardsRequest>();
		if (nfr && nfr->expired && !nfr->actionTaken) {
			result.text = tr::lng_action_no_forwards_request_expired(
				tr::now,
				tr::marked);
		} else if (_from->isSelf()) {
			result.text = tr::lng_action_no_forwards_request_you(
				tr::now,
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_no_forwards_request(
				tr::now,
				lt_from,
				fromLinkText(),
				tr::marked);
		}
		return result;
	};

	auto prepareManagedBotCreated = [this](const MTPDmessageActionManagedBotCreated &action) {
		auto result = PreparedServiceText();
		auto bot = _history->owner().user(action.vbot_id().v);
		result.links.push_back(fromLink());
		result.links.push_back(bot->createOpenLink());
		result.text = tr::lng_action_managed_bot_created(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_bot,
			tr::link(bot->name(), 2),
			tr::marked);
		return result;
	};

	auto prepareBotInvite = [this](const MTPDmessageActionBotInvite &action) {
		const auto sender = _from->asUser();
		return PrepareBotInviteText(
			_history->owner().user(action.vinviter_id().v),
			sender && sender->isBot(),
			fromLinkText(),
			fromLink());
	};

	auto prepareChangeCommunity = [this](const MTPDmessageActionChangeCommunity &action) {
		auto result = PreparedServiceText();
		const auto fromChatItself = (_from == _history->peer);
		const auto present = action.vcommunity_id().has_value();
		// Resolve against the same cached community as the card uses, so the
		// text and the card never disagree.
		const auto community = [&]() -> ChannelData* {
			if (!present) {
				return nullptr;
			} else if (const auto added = Get<HistoryServiceCommunityAdded>()
				; added && added->community) {
				return added->community;
			}
			return _history->owner().channelLoaded(
				ChannelId(action.vcommunity_id()->v));
		}();
		if (community && !community->name().isEmpty()) {
			if (fromChatItself) {
				result.links.push_back(community->createOpenLink());
				result.text = (_history->peer->isBroadcast()
					? tr::lng_action_community_added_channel
					: tr::lng_action_community_added_chat)(
						tr::now,
						lt_community,
						tr::link(community->name(), 1),
						tr::marked);
			} else {
				result.links.push_back(fromLink());
				result.links.push_back(community->createOpenLink());
				result.text = tr::lng_action_community_added(
					tr::now,
					lt_from,
					fromLinkText(),
					lt_community,
					tr::link(community->name(), 2),
					tr::marked);
			}
		} else if (present) {
			if (fromChatItself) {
				result.text = (_history->peer->isBroadcast()
					? tr::lng_action_community_added_unknown_channel
					: tr::lng_action_community_added_unknown_chat)(
						tr::now,
						tr::marked);
			} else {
				result.links.push_back(fromLink());
				result.text = tr::lng_action_community_added_unknown(
					tr::now,
					lt_from,
					fromLinkText(),
					tr::marked);
			}
		} else if (fromChatItself) {
			result.text = (_history->peer->isBroadcast()
				? tr::lng_action_community_removed_channel
				: tr::lng_action_community_removed_chat)(
					tr::now,
					tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_community_removed(
				tr::now,
				lt_from,
				fromLinkText(),
				tr::marked);
		}
		return result;
	};

	setServiceText(action.match(
		prepareChatAddUserText,
		prepareChatJoinedByLink,
		prepareChatCreate,
		PrepareEmptyText<MTPDmessageActionChatMigrateTo>,
		PrepareEmptyText<MTPDmessageActionChannelMigrateFrom>,
		PrepareEmptyText<MTPDmessageActionHistoryClear>,
		prepareChannelCreate,
		prepareChatDeletePhoto,
		prepareChatDeleteUser,
		prepareChatEditPhoto,
		prepareChatEditTitle,
		preparePinMessage,
		prepareGameScore,
		preparePhoneCall,
		preparePaymentSent,
		prepareScreenshotTaken,
		prepareCustomAction,
		prepareBotAllowed,
		prepareSecureValuesSent,
		prepareContactSignUp,
		prepareProximityReached,
		preparePaymentSentMe,
		PrepareErrorText<MTPDmessageActionSecureValuesSentMe>,
		prepareGroupCall,
		prepareInviteToGroupCall,
		prepareSetMessagesTTL,
		prepareGroupCallScheduled,
		prepareSetChatTheme,
		prepareChatJoinedByRequest,
		prepareChatJoinedViaCommunity,
		prepareWebViewDataSent,
		prepareGiftPremium,
		prepareTopicCreate,
		prepareTopicEdit,
		PrepareErrorText<MTPDmessageActionWebViewDataSentMe>,
		prepareSuggestProfilePhoto,
		prepareRequestedPeer,
		prepareSetChatWallPaper,
		prepareGiftCode,
		prepareGiveawayLaunch,
		prepareGiveawayResults,
		prepareBoostApply,
		preparePaymentRefunded,
		prepareGiftStars,
		prepareGiftTon,
		prepareGiftPrize,
		prepareStarGift,
		prepareStarGiftUnique,
		preparePaidMessagesRefunded,
		preparePaidMessagesPrice,
		prepareConferenceCall,
		prepareTodoCompletions,
		prepareTodoAppendTasks,
		preparePollAppendAnswer,
		prepareSuggestedPostApproval,
		prepareSuggestedPostSuccess,
		prepareSuggestedPostRefund,
		prepareSuggestBirthday,
		prepareStarGiftPurchaseOffer,
		prepareStarGiftPurchaseOfferDeclined,
		prepareNewCreatorPending,
		prepareChangeCreator,
		prepareNoForwardsToggle,
		prepareNoForwardsRequest,
		prepareManagedBotCreated,
		PrepareEmptyText<MTPDmessageActionPollAppendAnswer>,
		preparePollDeleteAnswer,
		PrepareEmptyText<MTPDmessageActionRequestedPeerSentMe>,
		prepareChangeCommunity,
		prepareGramTransfer,
		prepareTonConnectRequest,
		prepareNoPaidMessagesTokenUsed,
		prepareStarGiftOnchainOffer,
		prepareBotInvite,
		PrepareErrorText<MTPDmessageActionEmpty>));

	processAction(action);
}

void HistoryItem::processAction(const MTPMessageAction &action) {
	action.match([&](const MTPDmessageActionChatAddUser &data) {
		if (const auto channel = _history->peer->asMegagroup()) {
			const auto selfUserId = _history->session().userId();
			for (const auto &item : data.vusers().v) {
				if (peerFromUser(item) == selfUserId) {
					channel->mgInfo->joinedMessageFound = true;
					break;
				}
			}
		}
	}, [&](const MTPDmessageActionChatJoinedByLink &data) {
		if (_from->isSelf()) {
			if (const auto channel = _history->peer->asMegagroup()) {
				channel->mgInfo->joinedMessageFound = true;
			}
		}
	}, [&](const MTPDmessageActionChatEditPhoto &data) {
		data.vphoto().match([&](const MTPDphoto &photo) {
			_media = std::make_unique<Data::MediaPhoto>(
				this,
				_history->peer,
				_history->owner().processPhoto(photo));
		}, [](const MTPDphotoEmpty &) {
		});
	}, [&](const MTPDmessageActionChatCreate &) {
		_flags |= MessageFlag::IsGroupEssential;
	}, [&](const MTPDmessageActionChannelCreate &) {
		_flags |= MessageFlag::IsGroupEssential;
	}, [&](const MTPDmessageActionChatMigrateTo &) {
		_flags |= MessageFlag::IsGroupEssential;
	}, [&](const MTPDmessageActionChannelMigrateFrom &) {
		_flags |= MessageFlag::IsGroupEssential;
	}, [&](const MTPDmessageActionContactSignUp &) {
		_flags |= MessageFlag::IsContactSignUp;
	}, [&](const MTPDmessageActionChatJoinedByRequest &data) {
		if (_from->isSelf()) {
			if (const auto channel = _history->peer->asMegagroup()) {
				channel->mgInfo->joinedMessageFound = true;
			}
		}
	}, [&](const MTPDmessageActionChatJoinedViaCommunity &data) {
		if (_from->isSelf()) {
			if (const auto channel = _history->peer->asMegagroup()) {
				channel->mgInfo->joinedMessageFound = true;
			}
		}
	}, [&](const MTPDmessageActionGiftPremium &data) {
		const auto session = &history()->session();
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			Data::GiftCode{
				.message = (data.vmessage()
					? Api::ParseTextWithEntities(session, *data.vmessage())
					: TextWithEntities()),
				.count = data.vdays().v,
				.type = Data::GiftType::Premium,
			});
	}, [&](const MTPDmessageActionSuggestProfilePhoto &data) {
		data.vphoto().match([&](const MTPDphoto &photo) {
			_flags |= MessageFlag::IsUserpicSuggestion;
			_media = std::make_unique<Data::MediaPhoto>(
				this,
				history()->peer,
				history()->owner().processPhoto(photo));
		}, [](const MTPDphotoEmpty &) {
		});
	}, [&](const MTPDmessageActionSetChatWallPaper &data) {
		if (!data.is_same()) {
			using namespace Data;
			const auto session = &history()->session();
			const auto &attached = data.vwallpaper();
			if (const auto paper = WallPaper::Create(session, attached)) {
				_media = std::make_unique<MediaWallPaper>(
					this,
					*paper,
					data.is_for_both());
			}
		}
	}, [&](const MTPDmessageActionSetChatTheme &data) {
		data.vtheme().match([](const MTPDchatTheme &) {
		}, [&](const MTPDchatThemeUniqueGift &data) {
			const auto session = &history()->session();
			if (const auto gift = Api::FromTL(session, data.vgift())) {
				_media = std::make_unique<Data::MediaGiftBox>(
					this,
					_from,
					Data::GiftCode{
						.unique = gift->unique,
						.type = Data::GiftType::ChatTheme,
					});
			}
		}, [](const MTPDchatTheme &) {});
	}, [&](const MTPDmessageActionGiftCode &data) {
		const auto boostedId = data.vboost_peer()
			? peerToChannel(peerFromMTP(*data.vboost_peer()))
			: ChannelId();
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			Data::GiftCode{
				.slug = qs(data.vslug()),
				.message = (data.vmessage()
					? Api::ParseTextWithEntities(
						&history()->session(),
						*data.vmessage())
					: TextWithEntities()),
				.channel = (boostedId
					? history()->owner().channel(boostedId).get()
					: nullptr),
				.count = data.vdays().v,
				.type = Data::GiftType::Premium,
				.viaGiveaway = data.is_via_giveaway(),
				.unclaimed = data.is_unclaimed(),
			});
	}, [&](const MTPDmessageActionGiftStars &data) {
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			Data::GiftType::Credits,
			data.vstars().v);
	}, [&](const MTPDmessageActionGiftTon &data) {
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			Data::GiftType::Ton,
			data.vcrypto_amount().v);
	}, [&](const MTPDmessageActionPrizeStars &data) {
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			Data::GiftCode{
				.slug = qs(data.vtransaction_id()),
				.channel = history()->owner().channel(
					peerToChannel(peerFromMTP(data.vboost_peer()))),
				.giveawayMsgId = data.vgiveaway_msg_id().v,
				.count = int(data.vstars().v),
				.type = Data::GiftType::Credits,
				.viaGiveaway = true,
				.unclaimed = data.is_unclaimed(),
			});
	}, [&](const MTPDmessageActionStarGift &data) {
		const auto service = _from->isServiceUser();
		const auto from = data.vfrom_id()
			? peerFromMTP(*data.vfrom_id())
			: PeerId();
		const auto to = data.vpeer()
			? peerFromMTP(*data.vpeer())
			: PeerId();
		const auto upgradeMsgId = data.vupgrade_msg_id().value_or_empty();
		const auto giftMsgId = data.vgift_msg_id().value_or_empty();
		const auto title = data.vgift().match([&](const MTPDstarGift &gift) {
			return qs(gift.vtitle().value_or_empty());
		}, [](const MTPDstarGiftUnique &) {
			return QString();
		});
		const auto bid = data.vgift().match([&](const MTPDstarGift &gift) {
			return data.is_auction_acquired()
				? (int(gift.vstars().v)
					+ int(gift.vupgrade_stars().value_or_empty()))
				: 0;
		}, [](const MTPDstarGiftUnique &) {
			return 0;
		});
		const auto channel = (service && peerIsChannel(to))
			? history()->owner().channel(peerToChannel(to)).get()
			: nullptr;
		const auto channelSavedId = channel
			? data.vsaved_id().value_or_empty()
			: uint64();
		const auto realGiftMsgId = (peerIsUser(to) && data.vsaved_id())
			? MsgId(data.vsaved_id().value_or_empty())
			: upgradeMsgId
			? upgradeMsgId
			: giftMsgId;

		using Fields = Data::GiftCode;
		auto fields = Fields{
			.message = (data.vmessage()
				? Api::ParseTextWithEntities(
					&history()->session(),
					*data.vmessage())
				: TextWithEntities()),
			.auctionTo = (service
				&& data.is_auction_acquired()
				&& data.vto_id())
				? history()->owner().peer(
					peerFromMTP(*data.vto_id())).get()
				: nullptr,
			.channel = channel,
			.channelFrom = ((service && from)
				? history()->owner().peer(from).get()
				: nullptr),
			.channelSavedId = channelSavedId,
			.giftPrepayUpgradeHash = qs(
				data.vprepaid_upgrade_hash().value_or_empty()),
			.giftTitle = title,
			.realGiftMsgId = realGiftMsgId,
			.starsConverted = int(data.vconvert_stars().value_or_empty()),
			.starsUpgradedBySender = int(
				data.vupgrade_stars().value_or_empty()),
			.starsBid = bid,
			.giftNum = data.vgift_num().value_or_empty(),
			.type = Data::GiftType::StarGift,
			.upgradeSeparate = data.is_upgrade_separate(),
			.upgradeGifted = data.is_prepaid_upgrade(),
			.upgradable = data.is_can_upgrade(),
			.anonymous = data.is_name_hidden(),
			.converted = data.is_converted(),
			.upgraded = data.is_upgraded(),
			.saved = data.is_saved(),
		};
		if (auto gift = Api::FromTL(&history()->session(), data.vgift())) {
			fields.stargiftId = gift->id;
			fields.starsToUpgrade = gift->starsToUpgrade;
			fields.document = gift->document;
			fields.stargiftReleasedBy = gift->releasedBy;
			fields.limitedCount = gift->limitedCount;
			fields.limitedLeft = gift->limitedLeft;
			fields.count = gift->stars;
			fields.unique = gift->unique;
		}
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			std::move(fields));
	}, [&](const MTPDmessageActionStarGiftUnique &data) {
		const auto service = _from->isServiceUser();
		const auto from = data.vfrom_id()
			? peerFromMTP(*data.vfrom_id())
			: PeerId();
		const auto to = data.vpeer()
			? peerFromMTP(*data.vpeer())
			: PeerId();
		const auto channel = (service && peerIsChannel(to))
			? history()->owner().channel(peerToChannel(to)).get()
			: nullptr;
		const auto channelSavedId = channel
			? data.vsaved_id().value_or_empty()
			: uint64();
		const auto realGiftMsgId = (peerIsUser(to) && data.vsaved_id())
			? MsgId(data.vsaved_id().value_or_empty())
			: id;
		auto message = (data.vmessage()
			? Api::ParseTextWithEntities(
				&history()->session(),
				*data.vmessage())
			: TextWithEntities());
		const auto anonymous = data.is_name_hidden();
		auto messageAuthor = static_cast<PeerData*>(nullptr);
		if (!message.empty() && !anonymous) {
			if (data.vfrom_id()) {
				const auto peer = history()->owner().peerLoaded(from);
				if (peer && !peer->isServiceUser()) {
					messageAuthor = peer;
				}
			} else if (!_from->isServiceUser()) {
				messageAuthor = _from.get();
			}
		}

		using Fields = Data::GiftCode;
		auto fields = Fields{
			.message = std::move(message),
			.messageAuthor = messageAuthor,
			.channel = channel,
			.channelFrom = ((service && from)
				? history()->owner().peer(from).get()
				: nullptr),
			.channelSavedId = channelSavedId,
			.realGiftMsgId = realGiftMsgId,
			.starsForDetailsRemove = int(
				data.vdrop_original_details_stars().value_or_empty()),
			.type = Data::GiftType::StarGift,
			.transferred = data.is_transferred(),
			.messageFromUniqueAction = true,
			.anonymous = anonymous,
			.refunded = data.is_refunded(),
			.upgrade = data.is_upgrade(),
			.saved = data.is_saved(),
			.craft = data.is_craft(),
		};
		if (auto gift = Api::FromTL(&history()->session(), data.vgift())) {
			fields.stargiftId = gift->id;
			fields.document = gift->document;
			fields.stargiftReleasedBy = gift->releasedBy;
			fields.limitedCount = gift->limitedCount;
			fields.limitedLeft = gift->limitedLeft;
			fields.count = gift->stars;
			fields.unique = std::move(gift->unique);
			if (const auto unique = fields.unique.get()) {
				unique->starsForTransfer
					= data.vtransfer_stars().value_or(-1);
				unique->exportAt = data.vcan_export_at().value_or_empty();
				unique->canTransferAt = data.vcan_transfer_at().value_or_empty();
				unique->canResellAt = data.vcan_resell_at().value_or_empty();
				unique->canCraftAt = data.vcan_craft_at().value_or_empty();
			}
		}
		_media = std::make_unique<Data::MediaGiftBox>(
			this,
			_from,
			std::move(fields));
	}, [&](const MTPDmessageActionSuggestBirthday &data) {
		const auto &fields = data.vbirthday().data();
		const auto birthday = Data::Birthday(
			fields.vday().v,
			fields.vmonth().v,
			fields.vyear().value_or_empty());
		if (birthday) {
			_media = std::make_unique<Data::MediaGiftBox>(
				this,
				_from,
				Data::GiftCode{
					.count = birthday.serialize(),
					.type = Data::GiftType::BirthdaySuggest,
				});
		}
	}, [&](const MTPDmessageActionStarGiftPurchaseOffer &data) {
		if (const auto suggestion = Get<HistoryMessageSuggestion>()) {
			Assert(suggestion->gift != nullptr);

			_media = std::make_unique<Data::MediaGiftBox>(
				this,
				_from,
				Data::GiftCode{
					.unique = suggestion->gift,
					.type = Data::GiftType::GiftOffer,
				});
		}
	}, [&](const MTPDmessageActionStarGiftOnchainOffer &) {
		_media = CreateGiftOnchainOfferMedia(this);
	}, [](const auto &) {
	});
}

void HistoryItem::setSelfDestruct(
		HistorySelfDestructType type,
		TimeId ttlSeconds) {
	AddComponents(HistoryServiceSelfDestruct::Bit());
	const auto selfdestruct = Get<HistoryServiceSelfDestruct>();
	if (ttlSeconds == TimeId(0x7FFFFFFF)) {
		selfdestruct->timeToLive = TimeToLiveSingleView();
	} else {
		selfdestruct->timeToLive = ttlSeconds;
	}
	selfdestruct->type = type;
}

void HistoryItem::armMediaDestroy(TimeId destroyAt) {
	Expects(destroyAt > 0);

	const auto selfdestruct = Get<HistoryServiceSelfDestruct>();
	if (!selfdestruct) {
		return;
	}
	const auto at = std::get_if<TimeId>(&selfdestruct->destructAt);
	if (!at || *at == destroyAt) {
		return;
	} else if (*at > 0) {
		_history->owner().unregisterMediaDestroy(*at, this);
	}
	selfdestruct->destructAt = destroyAt;
	if (destroyAt <= base::unixtime::now()) {
		clearMediaAsExpired();
	} else {
		_history->owner().registerMediaDestroy(destroyAt, this);
		_history->owner().requestItemRepaint(this);
	}
}

void HistoryItem::unarmMediaDestroy() {
	if (const auto selfdestruct = Get<HistoryServiceSelfDestruct>()) {
		const auto at = std::get_if<TimeId>(&selfdestruct->destructAt);
		if (at && *at > 0) {
			_history->owner().unregisterMediaDestroy(*at, this);
		}
	}
}

void HistoryItem::applyMediaContentsRead(TimeId readDate) {
	const auto media = _media.get();
	const auto ttl = media ? TimeId(media->ttlSeconds()) : TimeId();
	if (ttl <= 0) {
		return;
	}
	const auto now = base::unixtime::now();
	if (media->ttlSecondsSingleView() || !readDate || readDate + ttl <= now) {
		clearMediaAsExpired();
	} else {
		AddComponents(HistoryServiceSelfDestruct::Bit());
		const auto selfdestruct = Get<HistoryServiceSelfDestruct>();
		selfdestruct->timeToLive = ttl;
		selfdestruct->type = media->document()
			? HistoryServiceSelfDestruct::Type::Video
			: HistoryServiceSelfDestruct::Type::Photo;
		armMediaDestroy(readDate + ttl);
	}
}

PreparedServiceText HistoryItem::prepareInvitedToCallText(
		const std::vector<not_null<UserData*>> &users,
		CallId linkCallId) {
	auto chatText = tr::lng_action_invite_user_chat(
		tr::now,
		tr::marked);
	auto result = PreparedServiceText();
	result.links.push_back(fromLink());
	auto linkIndex = 1;
	if (linkCallId) {
		const auto peer = _history->peer;
		result.links.push_back(GroupCallClickHandler(peer, linkCallId));
		chatText = tr::link(chatText.text, ++linkIndex);
	}
	if (users.size() == 1) {
		auto user = users[0];
		result.links.push_back(user->createOpenLink());
		result.text = tr::lng_action_invite_user(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			lt_user,
			tr::link(user->name(), ++linkIndex), // Link N.
			lt_chat,
			chatText,
			tr::marked);
	} else if (users.empty()) {
		result.text = tr::lng_action_invite_somebody(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			lt_chat,
			chatText,
			tr::marked);
	} else {
		for (auto i = 0, l = int(users.size()); i != l; ++i) {
			const auto user = users[i];
			result.links.push_back(user->createOpenLink());

			auto linkText = tr::link(user->name(), ++linkIndex);
			if (i == 0) {
				result.text = linkText;
			} else if (i + 1 == l) {
				result.text = tr::lng_action_invite_users_and_last(
					tr::now,
					lt_accumulated,
					result.text,
					lt_user,
					linkText,
					tr::marked);
			} else {
				result.text = tr::lng_action_invite_users_and_one(
					tr::now,
					lt_accumulated,
					result.text,
					lt_user,
					linkText,
					tr::marked);
			}
		}
		result.text = tr::lng_action_invite_users_many(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			lt_users,
			result.text,
			lt_chat,
			chatText,
			tr::marked);
	}
	return result;
}

PreparedServiceText HistoryItem::preparePinnedText() {
	auto result = PreparedServiceText();
	auto pinned = Get<HistoryServicePinned>();
	if (pinned && pinned->msg) {
		const auto reason = pinned->msg->computeUnavailableReason();
		const auto mediaText = [&] {
			using TTL = HistoryServiceSelfDestruct;
			if (!reason.isEmpty()) {
				return QString();
			} else if (const auto media = pinned->msg->media()) {
				return media->pinnedTextSubstring();
			} else if (const auto selfdestruct = pinned->msg->Get<TTL>()) {
				if (selfdestruct->type == TTL::Type::Photo) {
					return tr::lng_action_pinned_media_photo(tr::now);
				} else if (selfdestruct->type == TTL::Type::Video) {
					return tr::lng_action_pinned_media_video(tr::now);
				}
			}
			return QString();
		}();
		result.links.push_back(fromLink());
		result.links.push_back(pinned->lnk);
		if (mediaText.isEmpty()) {
			auto original = reason.isEmpty()
				? pinned->msg->translatedText()
				: tr::italic(reason);
			auto cutAt = 0;
			auto limit = kPinnedMessageTextLimit;
			auto size = original.text.size();
			for (; limit != 0;) {
				--limit;
				if (cutAt >= size) break;
				if (original.text.at(cutAt).isHighSurrogate()
					&& (cutAt + 1 < size)
					&& original.text.at(cutAt + 1).isLowSurrogate()) {
					cutAt += 2;
				} else {
					++cutAt;
				}
			}
			if (!limit && cutAt + 5 < size) {
				original = Ui::Text::Mid(original, 0, cutAt).append(
					Ui::kQEllipsis);
			}
			original = tr::link(
				Ui::Text::Filtered(
					std::move(original),
					{
						EntityType::Spoiler,
						EntityType::StrikeOut,
						EntityType::Italic,
						EntityType::CustomEmoji,
					}),
				2);
			result.text = tr::lng_action_pinned_message(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_text,
				st::wrap_rtl(original), // Link 2.
				tr::marked);
		} else {
			result.text = tr::lng_action_pinned_media(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_media,
				tr::link(mediaText, 2), // Link 2.
				tr::marked);
		}
	} else if (pinned && pinned->msgId) {
		result.links.push_back(fromLink());
		result.links.push_back(pinned->lnk);
		result.text = tr::lng_action_pinned_media(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			lt_media,
			tr::link(tr::lng_contacts_loading(tr::now), 2), // Link 2.
			tr::marked);
	} else {
		result.links.push_back(fromLink());
		result.text = tr::lng_action_pinned_deleted(
			tr::now,
			lt_from,
			fromLinkText(), // Link 1.
			tr::marked);
	}
	return result;
}

PreparedServiceText HistoryItem::prepareGameScoreText() {
	auto result = PreparedServiceText();
	auto gamescore = Get<HistoryServiceGameScore>();

	auto computeGameTitle = [&]() -> TextWithEntities {
		if (gamescore && gamescore->msg) {
			if (const auto media = gamescore->msg->media()) {
				if (const auto game = media->game()) {
					auto titleText = game->title;
					if (gamescore->msg->hideInlineKeyboard()) {
						setHasHiddenLinks(true);
						return tr::marked(titleText);
					}
					const auto row = 0;
					const auto column = 0;
					result.links.push_back(
						std::make_shared<ReplyMarkupClickHandler>(
							&_history->owner(),
							row,
							column,
							gamescore->msg->fullId()));
					return tr::link(titleText, QString());
				}
			}
			return tr::lng_deleted_message(tr::now, tr::marked);
		} else if (gamescore && gamescore->msgId) {
			return tr::lng_contacts_loading(tr::now, tr::marked);
		}
		return {};
	};

	const auto scoreNumber = gamescore ? gamescore->score : 0;
	if (_from->isSelf()) {
		auto gameTitle = computeGameTitle();
		if (gameTitle.text.isEmpty()) {
			result.text = tr::lng_action_game_you_scored_no_game(
				tr::now,
				lt_count,
				scoreNumber,
				tr::marked);
		} else {
			result.text = tr::lng_action_game_you_scored(
				tr::now,
				lt_count,
				scoreNumber,
				lt_game,
				gameTitle,
				tr::marked);
		}
	} else {
		result.links.push_back(fromLink());
		auto gameTitle = computeGameTitle();
		if (gameTitle.text.isEmpty()) {
			result.text = tr::lng_action_game_score_no_game(
				tr::now,
				lt_count,
				scoreNumber,
				lt_from,
				fromLinkText(), // Link 1.
				tr::marked);
		} else {
			result.text = tr::lng_action_game_score(
				tr::now,
				lt_count,
				scoreNumber,
				lt_from,
				fromLinkText(), // Link 1.
				lt_game,
				gameTitle,
				tr::marked);
		}
	}
	return result;
}

PreparedServiceText HistoryItem::preparePaymentSentText() {
	auto result = PreparedServiceText();
	const auto payment = Get<HistoryServicePayment>();
	Assert(payment != nullptr);

	auto invoiceTitle = [&] {
		if (payment->msg) {
			if (const auto media = payment->msg->media()) {
				if (const auto invoice = media->invoice()) {
					return tr::link(invoice->title, QString());
				}
			}
		}
		return TextWithEntities();
	}();

	if (invoiceTitle.text.isEmpty()) {
		if (payment->recurringUsed) {
			result.text = tr::lng_action_payment_used_recurring(
				tr::now,
				lt_amount,
				payment->amount,
				tr::marked);
		} else {
			result.text = (payment->recurringInit
				? tr::lng_action_payment_init_recurring
				: tr::lng_action_payment_done)(
					tr::now,
					lt_amount,
					payment->amount,
					lt_user,
					{ .text = _history->peer->name() },
					tr::marked);
		}
	} else {
		result.text = (payment->recurringInit
			? tr::lng_action_payment_init_recurring_for
			: tr::lng_action_payment_done_for)(
				tr::now,
				lt_amount,
				payment->amount,
				lt_user,
				{ .text = _history->peer->name() },
				lt_invoice,
				invoiceTitle,
				tr::marked);
		if (payment->msg) {
			result.links.push_back(payment->lnk);
		}
	}
	return result;
}

PreparedServiceText HistoryItem::prepareGramTransferText(
		bool includeComment) {
	auto result = PreparedServiceText();
	const auto transfer = Get<HistoryServiceGramTransfer>();
	if (!transfer) {
		return result;
	}
	auto amount = PrepareGramAmountWithFiat(
		&history()->session(),
		transfer->amount,
		tr::marked(PrepareGramAmountText(transfer->amount)));
	const auto hidden = history()->peer->isNotificationsUser();
	auto name = tr::marked();
	if (!hidden) {
		const auto counterparty = out() ? history()->peer : from();
		const auto user = history()->owner().userLoaded(
			peerToUser(counterparty->id));
		if (user && !user->shortName().isEmpty()) {
			name = tr::link(user->shortName(), 1);
			result.links.push_back(user->createOpenLink());
		} else if (const auto address = Wallet::ParseAddress(
				transfer->peerAddress)) {
			name = tr::marked(Wallet::FormatFriendly(
				address->raw,
				address->bounceable,
				address->testnet));
		}
	}
	if (hidden && !out()) {
		result.text = tr::lng_action_gram_transfer_received_unknown(
			tr::now,
			lt_amount,
			amount,
			tr::marked);
	} else if (name.empty()) {
		result.text = (out()
			? tr::lng_action_gram_transfer_sent_unknown
			: tr::lng_action_gram_transfer_received_unknown)(
				tr::now,
				lt_amount,
				amount,
				tr::marked);
	} else if (out()) {
		result.text = tr::lng_action_gram_transfer_sent(
			tr::now,
			lt_amount,
			amount,
			lt_user,
			name,
			tr::marked);
	} else {
		result.text = tr::lng_action_gram_transfer_received(
			tr::now,
			lt_user,
			name,
			lt_amount,
			amount,
			tr::marked);
	}
	const auto comment = includeComment ? transfer->commentText() : QString();
	if (!comment.isEmpty()) {
		result.text = tr::lng_action_gram_transfer_comment(
			tr::now,
			lt_text,
			result.text,
			lt_comment,
			tr::marked(comment),
			tr::marked);
	}
	return result;
}

PreparedServiceText HistoryItem::prepareTonConnectRequestText() {
	auto result = PreparedServiceText();
	const auto request = Get<HistoryServiceTonConnectRequest>();
	if (!request) {
		return result;
	}
	request->notificationText = {};
	const auto name = TonConnectAppName(&_history->session(), request);
	const auto app = tr::bold(name);
	const auto pick = [&](auto &&named, auto &&unknown) {
		return name.isEmpty()
			? unknown(tr::now, tr::marked)
			: named(tr::now, lt_app, app, tr::marked);
	};
	if (request->accepted) {
		result.text = pick(
			tr::lng_action_ton_connect_accepted,
			tr::lng_action_ton_connect_accepted_unknown);
	} else if (request->declined) {
		result.text = pick(
			tr::lng_action_ton_connect_declined,
			tr::lng_action_ton_connect_declined_unknown);
	} else if (!TonConnectRequestPending(request)) {
		result.text = pick(
			tr::lng_action_ton_connect_expired,
			tr::lng_action_ton_connect_expired_unknown);
	} else {
		const auto text = Wallet::TonConnectRequestText(request->topic, name);
		if (TonConnectTopicReviewable(request->topic)) {
			request->notificationText = text;
			result.text = tr::lng_action_ton_connect_review(
				tr::now,
				lt_text,
				text,
				lt_arrow,
				Ui::Text::IconEmoji(&st::textMoreIconEmoji),
				tr::marked);
		} else {
			result.text = text;
		}
	}
	return result;
}

PreparedServiceText HistoryItem::prepareStoryMentionText() {
	auto result = PreparedServiceText();
	const auto peer = history()->peer;
	result.links.push_back(peer->createOpenLink());
	const auto phrase = (this->media() && this->media()->storyExpired(true))
		? (out()
			? tr::lng_action_story_mention_me_unavailable
			: tr::lng_action_story_mention_unavailable)
		: (out()
			? tr::lng_action_story_mention_me
			: tr::lng_action_story_mention);
	result.text = phrase(
		tr::now,
		lt_user,
		Ui::Text::Wrapped(
			tr::bold(peer->shortName()),
			EntityType::CustomUrl,
			u"internal:index"_q + QChar(1)),
		tr::marked);
	return result;
}

PreparedServiceText HistoryItem::prepareCallScheduledText(
		TimeId scheduleDate) {
	const auto call = Get<HistoryServiceOngoingCall>();
	Assert(call != nullptr);

	const auto scheduled = base::unixtime::parse(scheduleDate);
	const auto date = scheduled.date();
	const auto now = QDateTime::currentDateTime();
	const auto secsToDateAddDays = [&](int days) {
		return now.secsTo(QDateTime(date.addDays(days), QTime(0, 0)));
	};
	auto result = PreparedServiceText();
	const auto prepareWithDate = [&](const QString &date) {
		if (_history->peer->isBroadcast()) {
			result.text = tr::lng_action_group_call_scheduled_channel(
				tr::now,
				lt_date,
				{ .text = date },
				tr::marked);
		} else {
			result.links.push_back(fromLink());
			result.text = tr::lng_action_group_call_scheduled_group(
				tr::now,
				lt_from,
				fromLinkText(), // Link 1.
				lt_date,
				{ .text = date },
				tr::marked);
		}
	};
	const auto time = QLocale().toString(
		scheduled.time(),
		QLocale::ShortFormat);
	const auto prepareGeneric = [&] {
		prepareWithDate(tr::lng_group_call_starts_date(
			tr::now,
			lt_date,
			langDayOfMonthFull(date),
			lt_time,
			time));
	};
	auto nextIn = TimeId(0);
	if (now.date().addDays(1) < scheduled.date()) {
		nextIn = secsToDateAddDays(-1);
		prepareGeneric();
	} else if (now.date().addDays(1) == scheduled.date()) {
		nextIn = secsToDateAddDays(0);
		prepareWithDate(
			tr::lng_group_call_starts_tomorrow(tr::now, lt_time, time));
	} else if (now.date() == scheduled.date()) {
		nextIn = secsToDateAddDays(1);
		prepareWithDate(
			tr::lng_group_call_starts_today(tr::now, lt_time, time));
	} else {
		prepareGeneric();
	}
	if (nextIn) {
		call->lifetime = base::timer_once(
			(nextIn + 2) * crl::time(1000)
		) | rpl::on_next([=] {
			updateServiceText(prepareCallScheduledText(scheduleDate));
		});
	}
	return result;
}

PreparedServiceText HistoryItem::composeTodoIncompleted(
		not_null<HistoryServiceTodoCompletions*> done) {
	const auto tasks = ComposeTodoTasksList(done->msg, done->incompleted);
	if (out()) {
		return {
			tr::lng_action_todo_marked_not_done_self(
				tr::now,
				lt_tasks,
				tasks,
				tr::marked),
		};
	}
	return {
		.text = tr::lng_action_todo_marked_not_done(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_tasks,
			tasks,
			tr::marked),
		.links = { fromLink() },
	};
}

PreparedServiceText HistoryItem::composeTodoCompleted(
		not_null<HistoryServiceTodoCompletions*> done) {
	const auto tasks = ComposeTodoTasksList(done->msg, done->completed);
	if (out()) {
		return {
			tr::lng_action_todo_marked_done_self(
				tr::now,
				lt_tasks,
				tasks,
				tr::marked),
		};
	}
	return {
		.text = tr::lng_action_todo_marked_done(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_tasks,
			tasks,
			tr::marked),
		.links = { fromLink() },
	};
}

PreparedServiceText HistoryItem::prepareTodoCompletionsText() {
	auto result = PreparedServiceText();
	const auto done = Get<HistoryServiceTodoCompletions>();
	Assert(done != nullptr);

	return done->completed.empty()
		? composeTodoIncompleted(done)
		: composeTodoCompleted(done);
}

PreparedServiceText HistoryItem::prepareTodoAppendTasksText() {
	auto result = PreparedServiceText();
	auto append = Get<HistoryServiceTodoAppendTasks>();
	Assert(append != nullptr);

	const auto tasks = ComposeTodoTasksList(append);
	if (out()) {
		return {
			tr::lng_action_todo_added_self(
				tr::now,
				lt_tasks,
				tasks,
				tr::marked),
		};
	}
	return {
		.text = tr::lng_action_todo_added(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_tasks,
			tasks,
			tr::marked),
		.links = { fromLink() },
	};
	return result;
}

PreparedServiceText HistoryItem::preparePollAppendAnswerText() {
	const auto append = Get<HistoryServicePollAppendAnswer>();
	const auto option = append
		? append->answer.text.text
		: QString();
	if (out()) {
		return {
			tr::lng_action_poll_added_answer_self(
				tr::now,
				lt_option,
				{ option },
				tr::marked),
		};
	}
	return {
		.text = tr::lng_action_poll_added_answer(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_option,
			{ option },
			tr::marked),
		.links = { fromLink() },
	};
}

PreparedServiceText HistoryItem::preparePollDeleteAnswerText() {
	const auto del = Get<HistoryServicePollDeleteAnswer>();
	const auto option = del
		? del->answer.text.text
		: QString();
	if (out()) {
		return {
			tr::lng_action_poll_deleted_answer_self(
				tr::now,
				lt_option,
				{ option },
				tr::marked),
		};
	}
	return {
		.text = tr::lng_action_poll_deleted_answer(
			tr::now,
			lt_from,
			fromLinkText(),
			lt_option,
			{ option },
			tr::marked),
		.links = { fromLink() },
	};
}

TextWithEntities HistoryItem::fromLinkText() const {
	return tr::link(st::wrap_rtl(_from->name()), 1);
}

ClickHandlerPtr HistoryItem::fromLink() const {
	return _from->createOpenLink();
}

void HistoryItem::cacheOnlyEmojiAndSpaces(bool only) {
	_flags |= MessageFlag::OnlyEmojiAndSpacesSet;
	if (only) {
		_flags |= MessageFlag::OnlyEmojiAndSpaces;
	} else {
		_flags &= ~MessageFlag::OnlyEmojiAndSpaces;
	}
}

bool HistoryItem::isOnlyEmojiAndSpaces() const {
	if (!(_flags & MessageFlag::OnlyEmojiAndSpacesSet)) {
		const_cast<HistoryItem*>(this)->cacheOnlyEmojiAndSpaces(
			!HasNotEmojiAndSpaces(_text.text));
	}
	return (_flags & MessageFlag::OnlyEmojiAndSpaces);
}

void HistoryItem::setupChatThemeChange() {
	if (const auto user = history()->peer->asUser()) {
		auto link = std::make_shared<LambdaClickHandler>([=](
				ClickContext context) {
			const auto my = context.other.value<ClickHandlerContext>();
			if (const auto controller = my.sessionWindow.get()) {
				controller->toggleChooseChatTheme(user);
			}
		});

		UpdateComponents(HistoryServiceChatThemeChange::Bit());
		Get<HistoryServiceChatThemeChange>()->link = std::move(link);
	} else {
		RemoveComponents(HistoryServiceChatThemeChange::Bit());
	}
}

void HistoryItem::setupTTLChange() {
	const auto peer = history()->peer;
	auto link = std::make_shared<LambdaClickHandler>([=](
			ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			const auto validator = TTLMenu::TTLValidator(
				controller->uiShow(),
				peer);
			if (validator.can()) {
				validator.showBox();
			}
		}
	});

	UpdateComponents(HistoryServiceTTLChange::Bit());
	Get<HistoryServiceTTLChange>()->link = std::move(link);
}

void HistoryItem::setupTonConnectRequest() {
	const auto request = Get<HistoryServiceTonConnectRequest>();
	Assert(request != nullptr);

	const auto sessionId = request->sessionId;
	auto &wallet = _history->session().wallet();
	if (TonConnectRequestPending(request)) {
		setCustomServiceLink(TonConnectRequestLink(fullId()));
		// WHY: nothing else loads the wallet for an incoming request, and
		// the store that names the dApp fills only once the wallet is
		// Ready, so the first pending request asks for that one load.
		wallet.ensureLoaded();
		armTonConnectRequestExpiry();
	}
	wallet.tonConnect().updates(
	) | rpl::filter([=](uint64 id) {
		return !id || (id == sessionId);
	}) | rpl::on_next([=] {
		updateTonConnectRequestText();
	}, Get<HistoryServiceTonConnectRequest>()->lifetime);
}

void HistoryItem::armTonConnectRequestExpiry() {
	const auto request = Get<HistoryServiceTonConnectRequest>();
	if (!request || !TonConnectRequestPending(request)) {
		return;
	}
	const auto session = &_history->session();
	const auto delay = crl::time(request->expires - base::unixtime::now());
	base::call_delayed(
		std::clamp(delay * 1000, crl::time(0), kTonConnectRequestMaxDelay),
		session,
		[session, id = fullId()] {
			if (const auto item = session->data().message(id)) {
				item->updateTonConnectRequestText();
				item->armTonConnectRequestExpiry();
			}
		});
}

void HistoryItem::updateTonConnectRequestText() {
	const auto request = Get<HistoryServiceTonConnectRequest>();
	if (!request) {
		return;
	} else if (!TonConnectRequestPending(request)) {
		RemoveComponents(HistoryServiceCustomLink::Bit());
	}
	updateServiceText(prepareTonConnectRequestText());
}

void HistoryItem::clearDependencyMessage() {
	if (const auto dependent = GetServiceDependentData()) {
		if (dependent->msg) {
			_history->owner().unregisterDependentMessage(
				this,
				dependent->msg);
			dependent->msg = nullptr;
			dependent->msgId = 0;
		}
	}
}

void HistoryItem::overrideMedia(std::unique_ptr<Data::Media> media) {
	Expects(!media || media->parent() == this);

	_media = std::move(media);
}
