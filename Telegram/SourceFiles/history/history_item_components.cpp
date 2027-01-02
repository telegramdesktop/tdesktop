/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_item_components.h"

#include "api/api_bot.h"
#include "api/api_text_entities.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/algorithm.h"
#include "base/options.h"
#include "core/click_handler_types.h"
#include "core/local_url_handlers.h"
#include "core/ui_integration.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/scheduled_messages.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_document.h"
#include "data/data_file_click_handler.h"
#include "data/data_media_types.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "history/view/media/history_view_document.h"
#include "history/view/history_view_message.h" // FromNameFg.
#include "history/view/history_view_service_message.h"
#include "history/view/history_view_transcribe_button.h"
#include "history/view/history_view_visit_actions.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "media/player/media_player_float.h"
#include "media/player/media_player_instance.h"
#include "support/support_helper.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/voice_once_particles.h"
#include "ui/paint/blobs.h"
#include "ui/text/format_values.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_credits.h"
#include "styles/style_dialogs.h" // dialogsMiniReplyStory.
#include "styles/style_widgets.h"

#include <QtGui/QPainter>
#include <QtGui/QGuiApplication>

namespace {

const auto kPsaForwardedPrefix = "cloud_lng_forwarded_psa_";

[[nodiscard]] bool IsForwardedFromChannel(const PeerData *sender) {
	return sender && sender->isChannel() && !sender->isMegagroup();
}

base::options::toggle FastButtonsModeOption({
	.id = kOptionFastButtonsMode,
	.name = "Fast buttons mode",
	.description = "Trigger inline keyboard buttons by 1-9 keyboard keys.",
});

[[nodiscard]] TextWithEntities ComposeTodoTasksList(
		int fullCount,
		const std::vector<TextWithEntities> &names) {
	const auto count = int(names.size());
	if (!count) {
		return tr::lng_action_todo_tasks_fallback(
			tr::now,
			lt_count,
			fullCount,
			tr::marked);
	} else if (count == 1) {
		return names.front();
	}
	auto full = names.front();
	for (auto i = 1; i != count - 1; ++i) {
		full = tr::lng_action_todo_tasks_and_one(
			tr::now,
			lt_tasks,
			full,
			lt_task,
			names[i],
			tr::marked);
	}
	return tr::lng_action_todo_tasks_and_last(
		tr::now,
		lt_tasks,
		full,
		lt_task,
		names.back(),
		tr::marked);
}

[[nodiscard]] std::shared_ptr<const Iv::RichQuote> RichQuoteFromMTP(
		not_null<Main::Session*> session,
		const MTPVector<MTPRichText> &fragments,
		tl::conditional<MTPint> offset) {
	return Iv::ParseRichQuote(
		session,
		fragments,
		offset ? std::make_optional(offset->v) : std::nullopt);
}

} // namespace

const char kOptionFastButtonsMode[] = "fast-buttons-mode";

bool FastButtonsMode() {
	return FastButtonsModeOption.value();
}

void HistoryMessageVia::create(
		not_null<Data::Session*> owner,
		UserId userId) {
	bot = owner->user(userId);
	maxWidth = st::msgServiceNameFont->width(
		tr::lng_inline_bot_via(
			tr::now,
			lt_inline_bot,
			'@' + bot->username()));
	link = std::make_shared<LambdaClickHandler>([bot = this->bot](
			ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			if (base::IsCtrlPressed()) {
				controller->showPeerInfo(bot);
				return;
			} else if (!bot->isBot()
				|| bot->botInfo->inlinePlaceholder.isEmpty()) {
				controller->showPeerHistory(
					bot->id,
					Window::SectionShow::Way::Forward);
				return;
			}
		}
		const auto delegate = my.elementDelegate
			? my.elementDelegate()
			: nullptr;
		if (delegate) {
			delegate->elementHandleViaClick(bot);
		}
	});
}

void HistoryMessageVia::create(const QString &botUsername) {
	username = botUsername;
	maxWidth = st::msgServiceNameFont->width(
		tr::lng_inline_bot_via(
			tr::now,
			lt_inline_bot,
			'@' + username));
	link = std::make_shared<MentionClickHandler>('@' + username);
}

void HistoryMessageVia::resize(int32 availw) const {
	if (availw < 0) {
		text = QString();
		width = 0;
	} else {
		text = tr::lng_inline_bot_via(
			tr::now,
			lt_inline_bot,
			'@' + (bot ? bot->username() : username));
		maxWidth = st::msgServiceNameFont->width(text);
		if (availw < maxWidth) {
			text = st::msgServiceNameFont->elided(text, availw);
			width = st::msgServiceNameFont->width(text);
		} else if (width < maxWidth) {
			width = maxWidth;
		}
	}
}

void HistoryMessageGuestChat::create(
		not_null<Data::Session*> owner,
		PeerId visitorId) {
	visitor = owner->peer(visitorId);
	const auto firstName = visitor->isUser()
		? visitor->asUser()->firstName
		: visitor->name();
	maxWidth = st::msgServiceNameFont->width(
		tr::lng_guest_chat_for(tr::now, lt_user, firstName));
	link = std::make_shared<LambdaClickHandler>([peer = this->visitor](
			ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			controller->showPeerInfo(peer);
		}
	});
}

void HistoryMessageGuestChat::resize(int32 availw) const {
	if (availw < 0) {
		text = QString();
		width = 0;
	} else {
		const auto firstName = visitor->isUser()
			? visitor->asUser()->firstName
			: visitor->name();
		text = tr::lng_guest_chat_for(tr::now, lt_user, firstName);
		if (availw < maxWidth) {
			text = st::msgServiceNameFont->elided(text, availw);
			width = st::msgServiceNameFont->width(text);
		} else if (width < maxWidth) {
			width = maxWidth;
		}
	}
}

HiddenSenderInfo::HiddenSenderInfo(
	const QString &name,
	bool external,
	std::optional<uint8> colorIndex)
: name(name)
, colorIndex(colorIndex.value_or(
	Data::DecideColorIndex(Data::FakePeerIdForJustName(name))))
, emptyUserpic(
	Ui::EmptyUserpic::UserpicColor(this->colorIndex),
	(external
		? Ui::EmptyUserpic::ExternalName()
		: name)) {
	Expects(!name.isEmpty());

	const auto parts = name.trimmed().split(' ', Qt::SkipEmptyParts);
	if (parts.isEmpty()) {
		return;
	}
	firstName = parts[0];
	for (const auto &part : parts.mid(1)) {
		if (!lastName.isEmpty()) {
			lastName.append(' ');
		}
		lastName.append(part);
	}
}

const Ui::Text::String &HiddenSenderInfo::nameText() const {
	if (_nameText.isEmpty()) {
		_nameText.setText(st::msgNameStyle, name, Ui::NameTextOptions());
	}
	return _nameText;
}

ClickHandlerPtr HiddenSenderInfo::ForwardClickHandler() {
	static const auto hidden = std::make_shared<LambdaClickHandler>([](
			ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		auto text = tr::lng_forwarded_hidden(tr::now, Ui::Text::WithEntities);
		const auto delegate = my.elementDelegate
			? my.elementDelegate()
			: nullptr;
		if (delegate) {
			delegate->elementShowHiddenSenderTooltip(my.itemId, text);
		} else if (const auto strong = my.sessionWindow.get()) {
			strong->showToast(std::move(text));
		}
	});
	return hidden;
}

bool HiddenSenderInfo::paintCustomUserpic(
		QPainter &p,
		Ui::PeerUserpicView &view,
		int x,
		int y,
		int outerWidth,
		int size) const {
	Expects(!customUserpic.empty());

	auto valid = true;
	if (!customUserpic.isCurrentView(view.cloud)) {
		view.cloud = customUserpic.createView();
		valid = false;
	}
	const auto image = *view.cloud;
	if (image.isNull()) {
		emptyUserpic.paintCircle(p, x, y, outerWidth, size);
		return valid;
	}
	Ui::ValidateUserpicCache(
		view,
		image.isNull() ? nullptr : &image,
		image.isNull() ? &emptyUserpic : nullptr,
		size * style::DevicePixelRatio(),
		Ui::PeerUserpicShape::Circle);
	p.drawImage(QRect(x, y, size, size), view.cached);
	return valid;
}

TextWithEntities HistoryMessageForwarded::phrase(
		const HistoryMessageVia *via,
		TextWithEntities userpic) const {
	const auto fromChannel = IsForwardedFromChannel(originalSender);
	const auto name = TextWithEntities{
		.text = (originalSender
			? originalSender->name()
			: originalHiddenSenderInfo->name)
	};
	auto result = std::move(userpic);
	if (!originalPostAuthor.isEmpty()) {
		result.append(
			tr::lng_forwarded_signed(
				tr::now,
				lt_channel,
				name,
				lt_user,
				{ .text = originalPostAuthor },
				tr::marked));
	} else {
		result.append(name);
	}
	if (story) {
		result = tr::lng_forwarded_story(
			tr::now,
			lt_user,
			Ui::Text::Wrapped(result, EntityType::CustomUrl, QString()), // Link 1.
			tr::marked);
	} else if (via && psaType.isEmpty()) {
		const auto linkData = tr::link(
			QString(),
			1).entities.front().data(); // Link 1.
		if (fromChannel) {
			result = tr::lng_forwarded_channel_via(
				tr::now,
				lt_channel,
				Ui::Text::Wrapped(result, EntityType::CustomUrl, linkData), // Link 1.
				lt_inline_bot,
				tr::link('@' + via->bot->username(), 2), // Link 2.
				tr::marked);
		} else {
			result = tr::lng_forwarded_via(
				tr::now,
				lt_user,
				Ui::Text::Wrapped(result, EntityType::CustomUrl, linkData), // Link 1.
				lt_inline_bot,
				tr::link('@' + via->bot->username(), 2), // Link 2.
				tr::marked);
		}
	} else {
		if (fromChannel || !psaType.isEmpty()) {
			auto custom = psaType.isEmpty()
				? QString()
				: Lang::GetNonDefaultValue(
					kPsaForwardedPrefix + psaType.toUtf8());
			if (!custom.isEmpty()) {
				custom = custom.replace("{channel}", result.text);
				const auto index = int(custom.indexOf(result.text));
				const auto size = int(result.text.size());
				result = TextWithEntities{
					.text = custom,
					.entities = {{ EntityType::CustomUrl, index, size, {} }},
				};
			} else {
				result = (psaType.isEmpty()
					? tr::lng_forwarded_channel
					: tr::lng_forwarded_psa_default)(
						tr::now,
						lt_channel,
						Ui::Text::Wrapped(
							result,
							EntityType::CustomUrl,
							QString()), // Link 1.
						tr::marked);
			}
		} else {
			result = tr::lng_forwarded(
				tr::now,
				lt_user,
				Ui::Text::Wrapped(result, EntityType::CustomUrl, QString()), // Link 1.
				tr::marked);
		}
	}
	return result;
}

void HistoryMessageForwarded::create(
		const HistoryMessageVia *via,
		not_null<const HistoryItem*> item) const {
	auto context = Core::TextContext({
		.session = &item->history()->session(),
	});
	auto userpic = tr::marked();
	if (const auto copy = originalSender) {
		context.repaint = [=] {
			// It is important to capture here originalSender by value,
			// not capture the HistoryMessageForwarded* and read the
			// originalSender field, because the components themselves
			// get moved from place to place and the captured `this`
			// pointer may become invalid, resulting in a crash.
			copy->owner().requestItemRepaint(item);
		};
		userpic = Ui::Text::SingleCustomEmoji(
			copy->owner().customEmojiManager().peerUserpicEmojiData(
				copy,
				st::fwdTextUserpicPadding));
	}
	text.setMarkedText(
		st::fwdTextStyle,
		phrase(via, std::move(userpic)),
		kMarkupTextOptions,
		context);

	text.setLink(1, sourceLink());
	if (via) {
		text.setLink(2, via->link);
	}
}

ClickHandlerPtr HistoryMessageForwarded::sourceLink() const {
	return IsForwardedFromChannel(originalSender)
		? HistoryView::VisitForwardHeaderLink(
			JumpToMessageClickHandler(originalSender, originalId))
		: originalSender
		? originalSender->openLink()
		: HiddenSenderInfo::ForwardClickHandler();
}

ReplyFields ReplyFields::clone(not_null<HistoryItem*> parent) const {
	return {
		.quote = quote,
		.richQuote = richQuote,
		.externalMedia = (externalMedia
			? externalMedia->clone(parent)
			: nullptr),
		.externalSenderId = externalSenderId,
		.externalSenderName = externalSenderName,
		.externalPostAuthor = externalPostAuthor,
		.externalPeerId = externalPeerId,
		.messageId = messageId,
		.topMessageId = topMessageId,
		.storyId = storyId,
		.todoItemId = todoItemId,
		.pollOption = pollOption,
		.quoteOffset = quoteOffset,
		.manualQuote = manualQuote,
		.topicPost = topicPost,
		.preferExternalSender = preferExternalSender,
	};
}

const TextWithEntities &ReplyFields::displayQuote() const {
	return richQuote ? richQuote->text : quote;
}

MessageHighlightId ReplyFields::highlight() const {
	return {
		.quote = manualQuote ? quote : TextWithEntities(),
		.quoteOffset = int(quoteOffset),
		.todoItemId = todoItemId,
		.pollOption = pollOption,
		.richQuote = manualQuote ? richQuote : nullptr,
	};
}

ReplyFields ReplyFieldsFromMTP(
		not_null<HistoryItem*> item,
		const MTPMessageReplyHeader &reply) {
	return reply.match([&](const MTPDmessageReplyHeader &data) {
		auto result = ReplyFields();
		if (const auto peer = data.vreply_to_peer_id()) {
			result.externalPeerId = peerFromMTP(*peer);
		} else if (item->isAdminLogEntry()) {
			result.externalPeerId = item->history()->peer->id;
		}
		const auto owner = &item->history()->owner();
		if (const auto id = data.vreply_to_msg_id().value_or_empty()) {
			result.messageId = data.is_reply_to_scheduled()
				? owner->session().scheduledMessages().localMessageId(id)
				: item->shortcutId()
				? owner->shortcutMessages().localMessageId(id)
				: id;
			result.topMessageId
				= data.vreply_to_top_id().value_or(result.messageId.bare);
			result.topicPost = data.is_forum_topic() ? 1 : 0;
		}
		result.todoItemId = data.vtodo_item_id().value_or_empty();
		result.pollOption = data.vpoll_option().value_or_empty();
		const auto hasQuoteText = data.vquote_text().has_value();
		if (const auto header = data.vreply_from()) {
			const auto &data = header->data();
			result.externalPostAuthor
				= qs(data.vpost_author().value_or_empty());
			result.externalSenderId = data.vfrom_id()
				? peerFromMTP(*data.vfrom_id())
				: (hasQuoteText && data.vsaved_from_peer())
				? peerFromMTP(*data.vsaved_from_peer())
				: PeerId();
			result.externalSenderName
				= qs(data.vfrom_name().value_or_empty());
		}
		if (hasQuoteText) {
			if (result.externalPeerId
				&& peerIsUser(result.externalPeerId)
				&& result.externalPeerId != item->history()->peer->id) {
				result.externalSenderId = result.externalPeerId;
			}
			result.preferExternalSender = result.externalSenderId
				|| !result.externalSenderName.isEmpty();
		}
		if (const auto media = data.vreply_media()) {
			result.externalMedia = HistoryItem::CreateMedia(item, *media);
		}
		// WHY: the server rejects a flat copy of a rich quote, so the flat
		// fields stay empty and replyTo() resends it only as richQuote.
		if (const auto rich = data.vquote_rich()) {
			result.richQuote = RichQuoteFromMTP(
				&owner->session(),
				*rich,
				data.vquote_offset());
		} else {
			result.quote = TextWithEntities{
				qs(data.vquote_text().value_or_empty()),
				Api::EntitiesFromMTP(
					&owner->session(),
					data.vquote_entities().value_or_empty()),
			};
			result.quoteOffset = data.vquote_offset().value_or_empty();
		}
		result.manualQuote = data.is_quote() ? 1 : 0;
		return result;
	}, [&](const MTPDmessageReplyStoryHeader &data) {
		return ReplyFields{
			.externalPeerId = peerFromMTP(data.vpeer()),
			.storyId = data.vstory_id().v,
		};
	});
}

FullReplyTo ReplyToFromMTP(
		not_null<History*> history,
		const MTPInputReplyTo &reply) {
	return reply.match([&](const MTPDinputReplyToMessage &data) {
		auto result = FullReplyTo{
			.messageId = { history->peer->id, data.vreply_to_msg_id().v },
		};
		if (const auto peer = data.vreply_to_peer_id()) {
			const auto parsed = Data::PeerFromInputMTP(
				&history->owner(),
				*peer);
			if (!parsed) {
				return FullReplyTo();
			}
			result.messageId.peer = parsed->id;
		}
		result.topicRootId = data.vtop_msg_id().value_or_empty();
		if (const auto rich = data.vquote_rich()) {
			if (!rich->v.isEmpty()) {
				result.richQuote = RichQuoteFromMTP(
					&history->session(),
					*rich,
					data.vquote_offset());
			}
		} else {
			result.quote = TextWithEntities{
				qs(data.vquote_text().value_or_empty()),
				Api::EntitiesFromMTP(
					&history->session(),
					data.vquote_entities().value_or_empty()),
			};
			result.quoteOffset = data.vquote_offset().value_or_empty();
		}
		result.todoItemId = data.vtodo_item_id().value_or_empty();
		result.pollOption = data.vpoll_option().value_or_empty();
		return result;
	}, [&](const MTPDinputReplyToStory &data) {
		if (const auto parsed = Data::PeerFromInputMTP(
				&history->owner(),
				data.vpeer())) {
			return FullReplyTo{
				.storyId = { parsed->id, data.vstory_id().v },
			};
		}
		return FullReplyTo();
	}, [&](const MTPDinputReplyToMonoForum &data) {
		const auto parsed = Data::PeerFromInputMTP(
			&history->owner(),
			data.vmonoforum_peer_id());
		return FullReplyTo{
			.monoforumPeerId = parsed ? parsed->id : PeerId(),
		};
	}, [&](const MTPDinputReplyToEphemeralMessage &) {
		return FullReplyTo();
	});
}

HistoryMessageReply::HistoryMessageReply() = default;

HistoryMessageReply &HistoryMessageReply::operator=(
	HistoryMessageReply &&other) = default;

HistoryMessageReply::~HistoryMessageReply() {
	// clearData() should be called by holder.
	Expects(resolvedMessage.empty());
	_fields.externalMedia = nullptr;
}

void HistoryMessageReply::updateData(
		not_null<HistoryItem*> holder,
		bool force) {
	const auto guard = gsl::finally([&] { refreshReplyToMedia(); });
	if (!force) {
		if (resolvedMessage || resolvedStory || _unavailable) {
			_pendingResolve = 0;
			return;
		}
	}
	const auto peerId = _fields.externalPeerId
		? _fields.externalPeerId
		: holder->history()->peer->id;
	if (!resolvedMessage && _fields.messageId) {
		resolvedMessage = holder->history()->owner().message(
			peerId,
			_fields.messageId);
		if (resolvedMessage) {
			if (resolvedMessage->isEmpty()) {
				// Really it is deleted.
				resolvedMessage = nullptr;
				force = true;
			} else {
				holder->history()->owner().registerDependentMessage(
					holder,
					resolvedMessage.get());
			}
		}
	}
	if (!resolvedStory && _fields.storyId) {
		const auto maybe = holder->history()->owner().stories().lookup({
			peerId,
			_fields.storyId,
		});
		if (maybe) {
			resolvedStory = *maybe;
			holder->history()->owner().stories().registerDependentMessage(
				holder,
				resolvedStory.get());
		} else if (maybe.error() == Data::NoStory::Deleted) {
			force = true;
		}
	}

	const auto asExternal = displayAsExternal(holder);
	const auto nonEmptyQuote = !_fields.displayQuote().empty()
		&& (asExternal || _fields.manualQuote);
	_multiline = !_fields.storyId && (asExternal || nonEmptyQuote);

	const auto displaying = resolvedMessage
		|| resolvedStory
		|| ((nonEmptyQuote || _fields.externalMedia)
			&& (!_fields.messageId || force));
	_displaying = displaying ? 1 : 0;

	const auto unavailable = !resolvedMessage
		&& !resolvedStory
		&& ((!_fields.storyId && !_fields.messageId) || force);
	_unavailable = unavailable ? 1 : 0;

	if (force) {
		if (!_displaying && (_fields.messageId || _fields.storyId)) {
			_unavailable = 1;
		}
		holder->history()->owner().requestItemResize(holder);
	}
	if (resolvedMessage
		|| resolvedStory
		|| (!_fields.messageId && !_fields.storyId && external())
		|| _unavailable) {
		_pendingResolve = 0;
	} else if (!force) {
		_pendingResolve = 1;
		_requestedResolve = 0;
	}
}

void HistoryMessageReply::setInLogReplyTo(
		not_null<HistoryItem*> holder,
		not_null<HistoryItem*> message) {
	if (resolvedMessage.get() == message) {
		return;
	} else if (resolvedMessage) {
		holder->history()->owner().unregisterDependentMessage(
			holder,
			resolvedMessage.get());
		resolvedMessage = nullptr;
	}
	_fields.externalPeerId = PeerId();
	_fields.messageId = message->id;
	_unavailable = 0;
	updateData(holder, true);
}

void HistoryMessageReply::set(ReplyFields fields) {
	_fields = std::move(fields);
}

void HistoryMessageReply::updateFields(
		not_null<HistoryItem*> holder,
		MsgId messageId,
		MsgId topMessageId,
		bool topicPost) {
	_fields.topicPost = topicPost ? 1 : 0;
	if ((_fields.messageId != messageId)
		&& !IsServerMsgId(_fields.messageId)) {
		_fields.messageId = messageId;
		updateData(holder);
	}
	if ((_fields.topMessageId != topMessageId)
		&& !IsServerMsgId(_fields.topMessageId)) {
		_fields.topMessageId = topMessageId;
	}
}

bool HistoryMessageReply::acquireResolve() {
	if (!_pendingResolve || _requestedResolve) {
		return false;
	}
	_requestedResolve = 1;
	return true;
}

void HistoryMessageReply::setTopMessageId(MsgId topMessageId) {
	_fields.topMessageId = topMessageId;
}

void HistoryMessageReply::clearData(not_null<HistoryItem*> holder) {
	if (resolvedMessage) {
		holder->history()->owner().unregisterDependentMessage(
			holder,
			resolvedMessage.get());
		resolvedMessage = nullptr;
	}
	if (resolvedStory) {
		holder->history()->owner().stories().unregisterDependentMessage(
			holder,
			resolvedStory.get());
		resolvedStory = nullptr;
	}
	_unavailable = 1;
	_displaying = 0;
	if (_multiline) {
		holder->history()->owner().requestItemResize(holder);
		_multiline = 0;
	}
	refreshReplyToMedia();
}

bool HistoryMessageReply::external() const {
	return _fields.externalPeerId
		|| _fields.externalSenderId
		|| !_fields.externalSenderName.isEmpty();
}

bool HistoryMessageReply::displayAsExternal(
		not_null<HistoryItem*> holder) const {
	// Don't display replies that could be local as external.
	return external()
		&& (!resolvedMessage
			|| (holder->history() != resolvedMessage->history())
			|| (holder->topicRootId() != resolvedMessage->topicRootId()));
}

void HistoryMessageReply::itemRemoved(
		not_null<HistoryItem*> holder,
		not_null<HistoryItem*> removed) {
	if (resolvedMessage.get() == removed) {
		clearData(holder);
		holder->history()->owner().requestItemResize(holder);
	}
}

void HistoryMessageReply::storyRemoved(
		not_null<HistoryItem*> holder,
		not_null<Data::Story*> removed) {
	if (resolvedStory.get() == removed) {
		clearData(holder);
		holder->history()->owner().requestItemResize(holder);
	}
}

void HistoryMessageReply::refreshReplyToMedia() {
	replyToDocumentId = 0;
	replyToWebPageId = 0;
	if (const auto media = resolvedMessage
			? resolvedMessage->media()
			: nullptr) {
		if (const auto document = media->document()) {
			replyToDocumentId = document->id;
		} else if (const auto webpage = media->webpage()) {
			replyToWebPageId = webpage->id;
		}
	}
}

ReplyMarkupClickHandler::ReplyMarkupClickHandler(
	not_null<Data::Session*> owner,
	int row,
	int column,
	FullMsgId context)
: _owner(owner)
, _itemId(context)
, _row(row)
, _column(column) {
}

QString ReplyMarkupClickHandler::dragText() const {
	const auto button = getUrlButton();
	return button ? QString::fromUtf8(button->data) : QString();
}

// Copy to clipboard support.
QString ReplyMarkupClickHandler::copyToClipboardText() const {
	const auto button = getUrlButton();
	return button ? QString::fromUtf8(button->data) : QString();
}

QString ReplyMarkupClickHandler::copyToClipboardContextItemText() const {
	const auto button = getUrlButton();
	return button ? tr::lng_context_copy_link(tr::now) : QString();
}

// Finds the corresponding button in the items markup struct.
// If the button is not found it returns nullptr.
// Note: it is possible that we will point to the different button
// than the one was used when constructing the handler, but not a big deal.
const HistoryMessageMarkupButton *ReplyMarkupClickHandler::getButton() const {
	return HistoryMessageMarkupButton::Get(_owner, _itemId, _row, _column);
}

auto ReplyMarkupClickHandler::getUrlButton() const
-> const HistoryMessageMarkupButton* {
	if (const auto button = getButton()) {
		using Type = HistoryMessageMarkupButton::Type;
		if (button->type == Type::Url || button->type == Type::Auth) {
			return button;
		}
	}
	return nullptr;
}

void ReplyMarkupClickHandler::onClick(ClickContext context) const {
	if (context.button != Qt::LeftButton) {
		return;
	}
	auto my = context.other.value<ClickHandlerContext>();
	my.itemId = _itemId;
	Api::ActivateBotCommand(my, _row, _column);
}

// Returns the full text of the corresponding button.
QString ReplyMarkupClickHandler::buttonText() const {
	if (const auto button = getButton()) {
		return button->text;
	}
	return QString();
}

QString ReplyMarkupClickHandler::tooltip() const {
	if (const auto button = getButton()) {
		if (button->type == HistoryMessageMarkupButton::Type::CopyText) {
			return tr::lng_bot_copy_text_tooltip(
				tr::now,
				lt_text,
				st::wrap_rtl(QString::fromUtf8(button->data)));
		}
	}
	const auto button = getUrlButton();
	const auto url = button ? QString::fromUtf8(button->data) : QString();
	const auto text = _fullDisplayed ? QString() : buttonText();
	if (!url.isEmpty() && !text.isEmpty()) {
		return QString("%1\n\n%2").arg(text, url);
	} else if (url.isEmpty() != text.isEmpty()) {
		return text + url;
	} else {
		return QString();
	}
}

ReplyKeyboard::Button::Button() = default;
ReplyKeyboard::Button::Button(Button &&other) = default;
ReplyKeyboard::Button &ReplyKeyboard::Button::operator=(
	Button &&other) = default;
ReplyKeyboard::Button::~Button() = default;

ReplyKeyboard::ReplyKeyboard(
	not_null<const HistoryItem*> item,
	std::unique_ptr<Style> &&s)
: _item(item)
, _st(std::move(s)) {
	if (const auto markup = _item->Get<HistoryMessageReplyMarkup>()) {
		const auto owner = &_item->history()->owner();
		const auto session = &owner->session();
		const auto context = _item->fullId();
		const auto rowCount = int(markup->data.rows.size());
		_rows.reserve(rowCount);
		for (auto i = 0; i != rowCount; ++i) {
			const auto &row = markup->data.rows[i];
			const auto rowSize = int(row.size());
			auto newRow = std::vector<Button>();
			newRow.reserve(rowSize);
			for (auto j = 0; j != rowSize; ++j) {
				auto button = Button();
				using Type = HistoryMessageMarkupButton::Type;
				static const auto RegExp = QRegularExpression("\\b"
					+ Ui::kCreditsCurrency
					+ "\\b");
				const auto type = row[j].type;
				const auto text = (type == Type::Buy)
					? base::duplicate(row[j].text).replace(
						RegExp,
						QChar(0x2B50))
					: row[j].text;
				auto prependsIcon = false;
				const auto withEmoji = [&](const style::IconEmoji &icon) {
					prependsIcon = true;
					return Ui::Text::IconEmoji(&icon).append(text);
				};
				const auto textWithEntities = [&] {
					if (type == Type::SuggestAccept) {
						return withEmoji(st::chatSuggestAcceptIcon);
					} else if (type == Type::SuggestDecline) {
						return withEmoji(st::chatSuggestDeclineIcon);
					} else if (type == Type::SuggestChange) {
						return withEmoji(st::chatSuggestChangeIcon);
					}
					auto result = TextWithEntities();
					if (const auto iconId = row[j].visual.iconId) {
						using namespace Data;
						result.append(SingleCustomEmoji(iconId));
						if (!text.isEmpty()) {
							result.append(' ');
						}
					}
					if (type == Type::Buy) {
						auto firstPart = true;
						for (const auto &part : text.split(QChar(0x2B50))) {
							if (!firstPart) {
								result.append(Ui::Text::IconEmoji(
									&st::starIconEmojiLarge));
							}
							result.append(part);
							firstPart = false;
						}
					} else if (!result.entities.empty()) {
						result.append(text);
					}
					return result.entities.empty()
						? TextWithEntities()
						: result;
				}();
				button.type = type;
				button.iconType = (type == Type::Url
					&& Core::IsMiniAppUrl(QString::fromUtf8(row[j].data)))
					? Type::WebView
					: type;
				button.link = std::make_shared<ReplyMarkupClickHandler>(
					owner,
					i,
					j,
					context);
				if (!textWithEntities.text.isEmpty()) {
					button.text.setMarkedText(
						_st->textStyle(),
						TextUtilities::SingleLine(textWithEntities),
						kMarkupTextOptions,
						Core::TextContext({
							.session = session,
							.repaint = [=] { _st->repaint(_item); },
						}));
					if (prependsIcon) {
						button.textWithoutIcon.setText(
							_st->textStyle(),
							TextUtilities::SingleLine(text),
							kPlainTextOptions);
					}
				} else {
					button.text.setText(
						_st->textStyle(),
						TextUtilities::SingleLine(text),
						kPlainTextOptions);
				}
				button.characters = text.isEmpty() ? 1 : text.size();
				button.color = row[j].visual.color;
				newRow.push_back(std::move(button));
			}
			_rows.push_back(std::move(newRow));
		}
	}
}

void ReplyKeyboard::updateMessageId() {
	const auto msgId = _item->fullId();
	for (const auto &row : _rows) {
		for (const auto &button : row) {
			button.link->setMessageId(msgId);
		}
	}
}

void ReplyKeyboard::resize(int width, int height) {
	_width = width;

	auto y = 0.;
	auto buttonHeight = _rows.empty()
		? float64(_st->buttonHeight())
		: (float64(height + _st->buttonSkip()) / _rows.size());
	for (auto &row : _rows) {
		auto s = int(row.size());

		auto widthForButtons = _width - ((s - 1) * _st->buttonSkip());
		auto widthForText = widthForButtons;
		auto widthOfText = 0;
		auto maxMinButtonWidth = 0;
		for (const auto &button : row) {
			widthOfText += std::max(button.text.maxWidth(), 1);
			int minButtonWidth = _st->minButtonWidth(button.iconType);
			widthForText -= minButtonWidth;
			accumulate_max(maxMinButtonWidth, minButtonWidth);
		}
		const auto exact = (widthForText == widthOfText);
		const auto enough
			= (widthForButtons - s * maxMinButtonWidth) >= widthOfText;

		auto x = 0.;
		for (auto &button : row) {
			int buttonw = std::max(button.text.maxWidth(), 1);
			float64 textw = buttonw, minw = _st->minButtonWidth(button.iconType);
			float64 w = textw;
			if (exact) {
				w += minw;
			} else if (enough) {
				w = (widthForButtons / float64(s));
				textw = w - minw;
			} else {
				textw = (widthForText / float64(s));
				w = minw + textw;
				accumulate_max(w, 2 * float64(_st->buttonPadding()));
			}

			const auto rectx = static_cast<int>(std::floor(x));
			const auto rectw = static_cast<int>(std::floor(x + w)) - rectx;
			button.rect = QRect(
				rectx,
				int(base::SafeRound(y)),
				rectw,
				int(base::SafeRound(buttonHeight - _st->buttonSkip())));
			if (rtl()) {
				button.rect.setX(
					_width - button.rect.x() - button.rect.width());
			}
			x += w + _st->buttonSkip();

			button.fullDisplayed = (textw >= buttonw);
		}
		y += buttonHeight;
	}
}

void ReplyKeyboard::resizeToWidth(int width) {
	if (_width != width) {
		resize(width, naturalHeight());
	}
}

bool ReplyKeyboard::isEnoughSpace(
		int width,
		const style::BotKeyboardButton &st) const {
	for (const auto &row : _rows) {
		auto s = int(row.size());
		auto widthLeft = width - ((s - 1) * st.margin + s * 2 * st.padding);
		for (const auto &button : row) {
			widthLeft -= std::max(button.text.maxWidth(), 1);
			if (widthLeft < 0) {
				if (row.size() > 3) {
					return false;
				} else {
					break;
				}
			}
		}
	}
	return true;
}

void ReplyKeyboard::setStyle(std::unique_ptr<Style> &&st) {
	_st = std::move(st);
}

int ReplyKeyboard::naturalWidth() const {
	auto result = 0;
	for (const auto &row : _rows) {
		auto maxMinButtonWidth = 0;
		for (const auto &button : row) {
			accumulate_max(
				maxMinButtonWidth,
				_st->minButtonWidth(button.iconType));
		}
		auto rowMaxButtonWidth = 0;
		for (const auto &button : row) {
			accumulate_max(
				rowMaxButtonWidth,
				std::max(button.text.maxWidth(), 1) + maxMinButtonWidth);
		}

		const auto rowSize = int(row.size());
		accumulate_max(
			result,
			rowSize * rowMaxButtonWidth + (rowSize - 1) * _st->buttonSkip());
	}
	return result;
}

int ReplyKeyboard::naturalHeight() const {
	return (_rows.size() - 1) * _st->buttonSkip()
		+ _rows.size() * _st->buttonHeight();
}

void ReplyKeyboard::paint(
		QPainter &p,
		const Ui::ChatStyle *st,
		Ui::BubbleRounding rounding,
		int outerWidth,
		const QRect &clip,
		bool paused) const {
	Assert(_st != nullptr);
	Assert(_width > 0);

	auto number = hasFastButtonMode() ? 1 : 0;
	for (auto y = 0, rowsCount = int(_rows.size()); y != rowsCount; ++y) {
		for (auto x = 0, count = int(_rows[y].size()); x != count; ++x) {
			const auto guard = gsl::finally([&] { if (number) ++number; });
			const auto &button = _rows[y][x];
			const auto rect = button.rect;
			if (rect.y() >= clip.y() + clip.height()) {
				return;
			} else if (rect.y() + rect.height() < clip.y()) {
				continue;
			}

			// just ignore the buttons that didn't layout well
			if (rect.x() + rect.width() > _width) {
				break;
			}

			auto buttonRounding = Ui::BubbleRounding();
			using Corner = Ui::BubbleCornerRounding;
			buttonRounding.topLeft = ((!y)
				&& !x
				&& (rounding.topLeft == Corner::Large))
				? Corner::Large
				: Corner::Small;
			buttonRounding.topRight = ((!y)
				&& (x + 1 == count)
				&& (rounding.topRight == Corner::Large))
				? Corner::Large
				: Corner::Small;
			buttonRounding.bottomLeft = ((y + 1 == rowsCount)
				&& !x
				&& (rounding.bottomLeft == Corner::Large))
				? Corner::Large
				: Corner::Small;
			buttonRounding.bottomRight = ((y + 1 == rowsCount)
				&& (x + 1 == count)
				&& (rounding.bottomRight == Corner::Large))
				? Corner::Large
				: Corner::Small;
			_st->paintButton(
				p,
				st,
				outerWidth,
				button,
				buttonRounding,
				paused);

			if (number) {
				p.setFont(st::dialogsUnreadFont);
				p.setPen(st->msgServiceFg());
				p.drawText(
					rect.x() + st::msgBotKbIconPadding,
					rect.y() + st::dialogsUnreadFont->ascent,
					QString::number(number));
			}
		}
	}
}

bool ReplyKeyboard::hasFastButtonMode() const {
	return FastButtonsMode()
		&& _item->inlineReplyKeyboard()
		&& (_item == _item->history()->lastMessage())
		&& _item->history()->session().fastButtonsBots().enabled(
			_item->history()->peer);
}

ClickHandlerPtr ReplyKeyboard::getLink(QPoint point) const {
	Assert(_width > 0);

	for (const auto &row : _rows) {
		for (const auto &button : row) {
			QRect rect(button.rect);

			// just ignore the buttons that didn't layout well
			if (rect.x() + rect.width() > _width) {
				break;
			}

			if (rect.contains(point)) {
				if (_item->isAdminLogEntry()
					&& button.type != HistoryMessageMarkupButton::Type::Url
					&& button.type != HistoryMessageMarkupButton::Type::Callback) {
					return ClickHandlerPtr();
				}
				_savedCoords = point;
				button.link->setFullDisplayed(button.fullDisplayed);
				return button.link;
			}
		}
	}
	return ClickHandlerPtr();
}

ClickHandlerPtr ReplyKeyboard::getLinkByIndex(int index) const {
	auto number = 1;
	for (const auto &row : _rows) {
		for (const auto &button : row) {
			if (number == index + 1) {
				return button.link;
			}
			++number;
		}
	}
	return ClickHandlerPtr();
}

void ReplyKeyboard::clickHandlerActiveChanged(
		const ClickHandlerPtr &p,
		bool active) {
	if (!p) {
		return;
	}

	_savedActive = active ? p : ClickHandlerPtr();
	auto coords = findButtonCoordsByClickHandler(p);
	if (coords.i >= 0 && _savedPressed != p) {
		_rows[coords.i][coords.j].howMuchOver = active ? 1. : 0.;
		_st->repaint(_item);
	}
}

ReplyKeyboard::ButtonCoords ReplyKeyboard::findButtonCoordsByClickHandler(
		const ClickHandlerPtr &p) {
	for (int i = 0, rows = _rows.size(); i != rows; ++i) {
		const auto &row = _rows[i];
		for (int j = 0, cols = row.size(); j != cols; ++j) {
			if (row[j].link == p) {
				return { i, j };
			}
		}
	}
	return { -1, -1 };
}

void ReplyKeyboard::clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed,
		Ui::BubbleRounding rounding) {
	if (!handler) {
		return;
	}

	_savedPressed = pressed ? handler : ClickHandlerPtr();
	auto coords = findButtonCoordsByClickHandler(handler);
	if (coords.i >= 0) {
		auto &button = _rows[coords.i][coords.j];
		if (pressed) {
			if (!button.ripple
				|| button.rippleSize != button.rect.size()) {
				const auto sides = RectPart()
					| (!coords.i ? RectPart::Top : RectPart())
					| (!coords.j ? RectPart::Left : RectPart())
					| ((coords.i + 1 == _rows.size())
						? RectPart::Bottom
						: RectPart())
					| ((coords.j + 1 == _rows[coords.i].size())
						? RectPart::Right
						: RectPart());
				auto mask = Ui::RippleAnimation::RoundRectMask(
					button.rect.size(),
					_st->buttonRounding(rounding, sides));
				button.ripple = std::make_unique<Ui::RippleAnimation>(
					_st->_st->ripple,
					std::move(mask),
					[=] { _st->repaint(_item); });
				button.rippleSize = button.rect.size();
			}
			button.ripple->add(_savedCoords - button.rect.topLeft());
		} else {
			if (button.ripple) {
				button.ripple->lastStop();
			}
			if (_savedActive != handler) {
				button.howMuchOver = 0.;
				_st->repaint(_item);
			}
		}
	}
}

void ReplyKeyboard::clearSelection() {
	for (auto &row : _rows) {
		for (auto &button : row) {
			button.howMuchOver = 0.;
		}
	}
}

int ReplyKeyboard::Style::buttonSkip() const {
	return _st->margin;
}

int ReplyKeyboard::Style::buttonPadding() const {
	return _st->padding;
}

int ReplyKeyboard::Style::buttonHeight() const {
	return _st->height;
}

void ReplyKeyboard::Style::paintButton(
		QPainter &p,
		const Ui::ChatStyle *st,
		int outerWidth,
		const ReplyKeyboard::Button &button,
		Ui::BubbleRounding rounding,
		bool paused) const {
	const auto &rect = button.rect;
	paintButtonBg(p, st, rect, button.color, rounding, button.howMuchOver);
	if (button.ripple && button.rippleSize == rect.size()) {
		const auto color = st
			? &st->msgBotKbRippleBg()->c
			: (button.color != HistoryMessageMarkupButton::Color::Normal)
			? &st::shadowFg->c
			: nullptr;
		button.ripple->paint(p, rect.x(), rect.y(), outerWidth, color);
		if (button.ripple->empty()) {
			button.ripple.reset();
		}
	}
	paintButtonIcon(p, st, rect, outerWidth, button.iconType);
	if (HistoryMessageMarkupButton::LoadsOnActivate(button.type)) {
		if (const auto data = button.link->getButton()) {
			if (data->requestId) {
				paintButtonLoading(
					p,
					st,
					rect,
					button.color,
					outerWidth,
					rounding);
			}
		}
	}

	int tx = rect.x(), tw = rect.width();
	if (tw >= st::botKbStyle.font->elidew + _st->padding * 2) {
		tx += _st->padding;
		tw -= _st->padding * 2;
	} else if (tw > st::botKbStyle.font->elidew) {
		tx += (tw - st::botKbStyle.font->elidew) / 2;
		tw = st::botKbStyle.font->elidew;
	}
	paintButtonStart(p, st, button.color);
	const auto &text = (!button.textWithoutIcon.isEmpty()
		&& button.text.maxWidth() > tw)
		? button.textWithoutIcon
		: button.text;
	text.draw(p, {
		.position = {
			tx,
			rect.y() + _st->textTop + ((rect.height() - _st->height) / 2),
		},
		.availableWidth = tw,
		.align = style::al_top,
		.paused = paused || On(PowerSaving::kEmojiChat),
		.elisionLines = 1,
	});
	if (button.type == HistoryMessageMarkupButton::Type::SimpleWebView) {
		const auto &icon = st::markupWebview;
		st::markupWebview.paint(
			p,
			rect::right(rect) - icon.width() - _st->padding / 2,
			rect.y() + _st->padding / 2,
			rect.width(),
			p.pen().color());
	}
}

void HistoryMessageReplyMarkup::createForwarded(
		const HistoryMessageReplyMarkup &original) {
	Expects(!inlineKeyboard);

	data.fillForwardedData(original.data);
}

void HistoryMessageReplyMarkup::updateData(
		HistoryMessageMarkupData &&markup) {
	data = std::move(markup);
	inlineKeyboard = nullptr;
}

bool HistoryMessageReplyMarkup::hiddenBy(Data::Media *media) const {
	if (media && (data.flags & ReplyMarkupFlag::OnlyBuyButton)) {
		if (const auto invoice = media->invoice()) {
			if (HasUnpaidMedia(*invoice)
				|| (HasExtendedMedia(*invoice) && !invoice->receiptMsgId)) {
				return true;
			}
		}
	}
	return false;
}

void HistoryMessageReplyMarkup::updateSuggestControls(
		SuggestionActions actions) {
	if (actions == SuggestionActions::AcceptAndDecline
		|| actions == SuggestionActions::GiftOfferActions
		|| actions == SuggestionActions::NoForwardsRequest) {
		data.flags |= ReplyMarkupFlag::SuggestionAccept;
	} else {
		data.flags &= ~ReplyMarkupFlag::SuggestionAccept;
	}
	if (actions == SuggestionActions::None) {
		data.flags &= ~ReplyMarkupFlag::SuggestionDecline;
	} else {
		data.flags |= ReplyMarkupFlag::Inline
			| ReplyMarkupFlag::SuggestionDecline;
	}
	using Type = HistoryMessageMarkupButton::Type;
	using Visual = HistoryMessageMarkupButton::Visual;
	const auto has = [&](Type type) {
		return !data.rows.empty()
			&& ranges::contains(
				data.rows.back(),
				type,
				&HistoryMessageMarkupButton::type);
	};
	if (actions == SuggestionActions::GiftOfferActions) {
		if (has(Type::SuggestAccept)) {
			// Nothing changed.
		}
		data.rows.push_back({
			{
				Type::SuggestDecline,
				tr::lng_action_gift_offer_decline(tr::now),
				Visual(),
			},
			{
				Type::SuggestAccept,
				tr::lng_action_gift_offer_accept(tr::now),
				Visual(),
			},
		});
	} else if (actions == SuggestionActions::NoForwardsRequest) {
		data.rows.push_back({
			{
				Type::SuggestDecline,
				tr::lng_action_no_forwards_reject(tr::now),
				Visual(),
			},
			{
				Type::SuggestAccept,
				tr::lng_action_no_forwards_accept(tr::now),
				Visual(),
			},
		});
	} else if (actions == SuggestionActions::AcceptAndDecline) {
		//     ... rows ...
		// [decline] | [accept]
		//   [suggestchanges]
		if (has(Type::SuggestChange)) {
			// Nothing changed.
		} else {
			if (has(Type::SuggestDecline)) {
				data.rows.pop_back();
			}
			data.rows.push_back({
				{
					Type::SuggestDecline,
					tr::lng_suggest_action_decline(tr::now),
					Visual(),
				},
				{
					Type::SuggestAccept,
					tr::lng_suggest_action_accept(tr::now),
					Visual(),
				},
			});
			data.rows.push_back({ {
				Type::SuggestChange,
				tr::lng_suggest_action_change(tr::now),
				Visual(),
			} });
			data.flags |= ReplyMarkupFlag::SuggestionAccept
				| ReplyMarkupFlag::SuggestionDecline;
		}
		if (data.rows.size() > 2) {
			data.flags |= ReplyMarkupFlag::SuggestionSeparator;
		} else {
			data.flags &= ~ReplyMarkupFlag::SuggestionSeparator;
		}
	} else {
		while (!data.rows.empty()) {
			if (has(Type::SuggestChange) || has(Type::SuggestAccept)) {
				data.rows.pop_back();
			} else if (has(Type::SuggestDecline)
				&& actions == SuggestionActions::None) {
				data.rows.pop_back();
			} else {
				break;
			}
		}
		data.flags &= ~ReplyMarkupFlag::SuggestionAccept;
		if (actions == SuggestionActions::None) {
			data.flags &= ~ReplyMarkupFlag::SuggestionDecline;
			data.flags &= ~ReplyMarkupFlag::SuggestionSeparator;
		} else {
			if (!has(Type::SuggestDecline)) {
				// ... rows ...
				//  [decline]
				data.rows.push_back({ {
					Type::SuggestDecline,
					tr::lng_suggest_action_decline(tr::now),
					Visual(),
				} });
				data.flags |= ReplyMarkupFlag::SuggestionDecline;
			}
			if (data.rows.size() > 1) {
				data.flags |= ReplyMarkupFlag::SuggestionSeparator;
			} else {
				data.flags &= ~ReplyMarkupFlag::SuggestionSeparator;
			}
		}
	}

	inlineKeyboard = nullptr;
}

HistoryMessageLogEntryOriginal::HistoryMessageLogEntryOriginal() = default;

HistoryMessageLogEntryOriginal::HistoryMessageLogEntryOriginal(
	HistoryMessageLogEntryOriginal &&other)
: page(std::move(other.page)) {
}

HistoryMessageLogEntryOriginal &HistoryMessageLogEntryOriginal::operator=(
		HistoryMessageLogEntryOriginal &&other) {
	page = std::move(other.page);
	return *this;
}

HistoryMessageLogEntryOriginal::~HistoryMessageLogEntryOriginal() = default;

MessageFactcheck FromMTP(
		not_null<HistoryItem*> item,
		const tl::conditional<MTPFactCheck> &factcheck) {
	return FromMTP(&item->history()->session(), factcheck);
}

MessageFactcheck FromMTP(
		not_null<Main::Session*> session,
		const tl::conditional<MTPFactCheck> &factcheck) {
	auto result = MessageFactcheck();
	if (!factcheck) {
		return result;
	}
	const auto &data = factcheck->data();
	if (const auto text = data.vtext()) {
		result.text = Api::ParseTextWithEntities(session, *text);
	}
	if (const auto country = data.vcountry()) {
		result.country = qs(country->v);
	}
	result.hash = data.vhash().v;
	result.needCheck = data.is_need_check();
	return result;
}

TextWithEntities ComposeTodoTasksList(
		HistoryItem *itemWithList,
		const std::vector<int> &ids) {
	const auto media = itemWithList ? itemWithList->media() : nullptr;
	const auto list = media ? media->todolist() : nullptr;
	auto names = std::vector<TextWithEntities>();
	if (list) {
		names.reserve(ids.size());
		for (const auto &id : ids) {
			const auto i = ranges::find(list->items, id, &TodoListItem::id);
			if (i == end(list->items)) {
				names.clear();
				break;
			}
			names.push_back(tr::lng_action_todo_task_quote(
				tr::now,
				lt_task,
				i->text,
				tr::marked));
		}
	}
	return ComposeTodoTasksList(ids.size(), names);
}

TextWithEntities ComposeTodoTasksList(
		not_null<HistoryServiceTodoAppendTasks*> append) {
	auto names = std::vector<TextWithEntities>();
	names.reserve(append->list.size());
	for (const auto &task : append->list) {
		names.push_back(tr::lng_action_todo_task_quote(
			tr::now,
			lt_task,
			task.text,
			tr::marked));
	}
	return ComposeTodoTasksList(names.size(), names);
}

QString HistoryServiceGramTransfer::commentText() const {
	return commentEncrypted
		? tr::lng_action_gram_transfer_encrypted_comment(tr::now)
		: TextUtilities::SingleLine(comment);
}

HistoryDocumentCaptioned::HistoryDocumentCaptioned()
: caption(st::msgFileMinWidth - rect::m::sum::h(st::msgPadding)) {
}

HistoryDocumentVoicePlayback::HistoryDocumentVoicePlayback(
	const HistoryView::Document *that)
: progress(0., 0.)
, progressAnimation([=](crl::time now) {
	const auto nonconst = const_cast<HistoryView::Document*>(that);
	return nonconst->voiceProgressAnimationCallback(now);
}) {
}

HistoryDocumentVoicePlayback::~HistoryDocumentVoicePlayback() = default;

HistoryDocumentVoice &HistoryDocumentVoice::operator=(
		HistoryDocumentVoice &&other) {
	if (this == &other) {
		return *this;
	}
	if (_seeking) {
		stopSeeking();
	}
	playback = std::move(other.playback);
	seekl = std::move(other.seekl);
	lastDurationMs = base::take(other.lastDurationMs);
	transcribe = std::move(other.transcribe);
	transcribeText = std::move(other.transcribeText);
	transcribeCollapsed = base::take(other.transcribeCollapsed);
	transcribeLayoutWidth = base::take(other.transcribeLayoutWidth);
	transcribeHeight = base::take(other.transcribeHeight);
	transcribeShowMoreWidth = base::take(other.transcribeShowMoreWidth);
	transcribeQuery = base::take(other.transcribeQuery);
	transcribeExcerpt = std::move(other.transcribeExcerpt);
	transcribeExcerptFrom = base::take(other.transcribeExcerptFrom);
	round = std::move(other.round);
	once = std::move(other.once);
	_seeking = base::take(other._seeking);
	_seekingStart = base::take(other._seekingStart);
	_seekingCurrent = base::take(other._seekingCurrent);
	return *this;
}

HistoryDocumentVoice::~HistoryDocumentVoice() {
	if (_seeking) {
		stopSeeking();
	}
}

void HistoryDocumentVoice::ensurePlayback(
		const HistoryView::Document *that) const {
	if (!playback) {
		playback = std::make_unique<HistoryDocumentVoicePlayback>(that);
	}
}

void HistoryDocumentVoice::checkPlaybackFinished() const {
	if (playback && !playback->progressAnimation.animating()) {
		playback.reset();
	}
}

void HistoryDocumentVoice::startSeeking() {
	_seeking = true;
	_seekingCurrent = _seekingStart;
	Media::Player::instance()->startSeeking(AudioMsgId::Type::Voice);
}

void HistoryDocumentVoice::stopSeeking() {
	_seeking = false;
	Media::Player::instance()->cancelSeeking(AudioMsgId::Type::Voice);
}

bool HistoryDocumentVoice::seeking() const {
	return _seeking;
}

float64 HistoryDocumentVoice::seekingStart() const {
	return _seekingStart / kFloatToIntMultiplier;
}

void HistoryDocumentVoice::setSeekingStart(float64 seekingStart) const {
	const auto value = seekingStart * kFloatToIntMultiplier;
	_seekingStart = int(base::SafeRound(value));
}

float64 HistoryDocumentVoice::seekingCurrent() const {
	return _seekingCurrent / kFloatToIntMultiplier;
}

void HistoryDocumentVoice::setSeekingCurrent(float64 seekingCurrent) {
	const auto value = seekingCurrent * kFloatToIntMultiplier;
	_seekingCurrent = int(base::SafeRound(value));
}
