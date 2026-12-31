/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_reply.h"

#include "core/click_handler_types.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_poll.h"
#include "data/data_session.h"
#include "data/data_story.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "history/view/history_view_item_preview.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/text/custom_emoji_helper.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_polls.h"

#include <QtCore/QTextBoundaryFinder>

namespace HistoryView {
namespace {

constexpr auto kNonExpandedLinesLimit = 5;
constexpr auto kPlainTextLimit = 300;

[[nodiscard]] QImage MakeTaskImage() {
	const auto diameter = st::normalFont->ascent;
	const auto line = st::historyPollRadio.thickness;
	const auto size = 2 * line + diameter;
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	result.setDevicePixelRatio(ratio);

	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);

	p.setOpacity(st::historyPollRadioOpacity);

	const auto rect = QRectF(line, line, diameter, diameter).marginsRemoved(
		QMarginsF(line / 2., line / 2., line / 2., line / 2.));
	auto pen = QPen(QColor(255, 255, 255));
	pen.setWidth(line);
	p.setPen(pen);
	p.drawEllipse(rect);

	p.end();

	return result;
}

template <typename PaintShape>
[[nodiscard]] QImage MakeCheckedImage(PaintShape paintShape) {
	const auto white = QColor(255, 255, 255);
	const auto black = QColor(0, 0, 0);

	const auto diameter = st::normalFont->ascent;
	const auto line = st::historyPollRadio.thickness;
	const auto size = 2 * line + diameter;
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.fill(black);
	result.setDevicePixelRatio(ratio);

	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);

	const auto rect = QRectF(line, line, diameter, diameter).marginsRemoved(
		QMarginsF(line / 2., line / 2., line / 2., line / 2.));
	paintShape(p, rect);
	const auto &icon = st::historyPollInChoiceRight;
	icon.paint(
		p,
		line + (diameter - icon.width()) / 2,
		line + (diameter - icon.height()) / 2,
		size,
		black);
	p.end();

	return style::colorizeImage(result, white);
}

[[nodiscard]] QImage MakeTaskDoneImage() {
	return MakeCheckedImage([](QPainter &p, QRectF rect) {
		const auto white = QColor(255, 255, 255);
		const auto line = st::historyPollRadio.thickness;
		auto pen = QPen(white);
		pen.setWidth(line);
		p.setPen(pen);
		p.setBrush(white);
		p.drawEllipse(rect);
	});
}

[[nodiscard]] QImage MakePollAnswerImage() {
	return MakeCheckedImage([](QPainter &p, QRectF rect) {
		const auto white = QColor(255, 255, 255);
		const auto line = st::historyPollRadio.thickness;
		p.setPen(Qt::NoPen);
		p.setBrush(white);
		p.drawRoundedRect(rect, line * 2, line * 2);
	});
}

[[nodiscard]] int CutPosition(const QString &text, int limit) {
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	finder.setPosition(limit);
	return finder.isAtBoundary()
		? limit
		: std::max(int(finder.toPreviousBoundary()), 0);
}

[[nodiscard]] TextWithEntities PlainText(const TextWithEntities &text) {
	auto result = Ui::Text::Filtered(
		text,
		{ EntityType::CustomEmoji, EntityType::Spoiler });
	if (result.text.size() > kPlainTextLimit) {
		result = Ui::Text::Mid(
			result,
			0,
			CutPosition(result.text, kPlainTextLimit));
		result.append(Ui::kQEllipsis);
	}
	return result;
}

[[nodiscard]] bool PreparePlainIcon(
		TextWithEntities &text,
		bool picture,
		bool voice) {
	const auto &list = text.entities;
	const auto i = ranges::find_if(list, [](const EntityInText &entity) {
		return (entity.type() == EntityType::CustomEmoji)
			&& !Data::ParseCustomEmojiData(entity.data());
	});
	const auto found = (i != list.end());
	const auto leading = found && !i->offset();
	if (found && (picture || voice)) {
		auto from = i->offset();
		auto till = from + i->length();
		if (voice) {
			if (till < text.text.size() && text.text[till].isSpace()) {
				++till;
			} else if (from > 0 && text.text[from - 1].isSpace()) {
				--from;
			}
		}
		text = Ui::Text::Mid(text, 0, from).append(
			Ui::Text::Mid(text, till));
	}
	if (voice && !picture) {
		text = Ui::Text::IconEmoji(
			&st::plainReplyVoiceIcon
		).append(std::move(text));
	}
	return !picture && (voice || leading);
}

[[nodiscard]] QString StateText(not_null<const HistoryMessageReply*> data) {
	const auto &fields = data->fields();
	return ((fields.messageId || fields.storyId) && !data->unavailable())
		? tr::lng_profile_loading(tr::now)
		: fields.storyId
		? tr::lng_deleted_story(tr::now)
		: tr::lng_deleted_message(tr::now);
}

} // namespace

void ValidateBackgroundEmoji(
		DocumentId backgroundEmojiId,
		const std::shared_ptr<Ui::ColorCollectible> &collectible,
		not_null<Ui::BackgroundEmojiData*> data,
		not_null<Ui::BackgroundEmojiCache*> cache,
		not_null<Ui::Text::QuotePaintCache*> quote,
		not_null<const Element*> view) {
	if (data->firstFrameMask.isNull() && !data->emoji) {
		data->emoji = CreateBackgroundEmojiInstance(
			&view->history()->owner(),
			backgroundEmojiId,
			crl::guard(view, [=] { view->repaint(); }));
	}
	if (collectible && data->firstGiftFrame.isNull() && !data->gift) {
		data->gift = CreateBackgroundGiftInstance(
			&view->history()->owner(),
			collectible->giftEmojiId,
			crl::guard(view, [=] { view->repaint(); }));
	}
	ValidateBackgroundEmoji(data, cache, quote);
}

void ValidateBackgroundEmoji(
		not_null<Ui::BackgroundEmojiData*> data,
		not_null<Ui::BackgroundEmojiCache*> cache,
		not_null<Ui::Text::QuotePaintCache*> quote) {
	Expects(!data->firstFrameMask.isNull() || data->emoji != nullptr);

	if (data->gift && data->firstGiftFrame.isNull()) {
		if (data->gift->ready()) {
			const auto tag = Data::CustomEmojiSizeTag::Normal;
			const auto size = Data::FrameSizeFromTag(tag);
			data->firstGiftFrame = QImage(
				QSize(size, size),
				QImage::Format_ARGB32_Premultiplied);
			data->firstGiftFrame.fill(Qt::transparent);
			data->firstGiftFrame.setDevicePixelRatio(style::DevicePixelRatio());
			auto p = QPainter(&data->firstGiftFrame);
			data->gift->paint(p, {
				.textColor = QColor(255, 255, 255),
				.position = QPoint(0, 0),
				.internal = {
					.forceFirstFrame = true,
				},
			});
			p.end();

			data->gift = nullptr;
		}
	}
	if (data->firstFrameMask.isNull()) {
		if (!cache->frames[0].isNull()) {
			for (auto &frame : cache->frames) {
				frame = QImage();
			}
		}
		if (!data->emoji->ready()) {
			return;
		}
		const auto tag = Data::CustomEmojiSizeTag::Isolated;
		const auto size = Data::FrameSizeFromTag(tag);
		data->firstFrameMask = QImage(
			QSize(size, size),
			QImage::Format_ARGB32_Premultiplied);
		data->firstFrameMask.fill(Qt::transparent);
		data->firstFrameMask.setDevicePixelRatio(style::DevicePixelRatio());
		auto p = QPainter(&data->firstFrameMask);
		data->emoji->paint(p, {
			.textColor = QColor(255, 255, 255),
			.position = QPoint(0, 0),
			.internal = {
				.forceFirstFrame = true,
			},
		});
		p.end();

		data->emoji = nullptr;
	}
	if (!cache->frames[0].isNull() && cache->color == quote->icon) {
		return;
	}
	cache->color = quote->icon;
	const auto ratio = style::DevicePixelRatio();
	auto colorized = QImage(
		data->firstFrameMask.size(),
		QImage::Format_ARGB32_Premultiplied);
	colorized.setDevicePixelRatio(ratio);
	style::colorizeImage(
		data->firstFrameMask,
		cache->color,
		&colorized,
		QRect(), // src
		QPoint(), // dst
		true); // use alpha
	const auto make = [&](int size) {
		size = style::ConvertScale(size) * ratio;
		auto result = colorized.scaled(
			size,
			size,
			Qt::IgnoreAspectRatio,
			Qt::SmoothTransformation);
		result.setDevicePixelRatio(ratio);
		return result;
	};

	constexpr auto kSize1 = 12;
	constexpr auto kSize2 = 16;
	constexpr auto kSize3 = 20;
	cache->frames[0] = make(kSize1);
	cache->frames[1] = make(kSize2);
	cache->frames[2] = make(kSize3);
}

auto CreateBackgroundEmojiInstance(
	not_null<Data::Session*> owner,
	DocumentId backgroundEmojiId,
	Fn<void()> repaint)
-> std::unique_ptr<Ui::Text::CustomEmoji> {
	return owner->customEmojiManager().create(
		backgroundEmojiId,
		repaint,
		Data::CustomEmojiSizeTag::Isolated);
}

auto CreateBackgroundGiftInstance(
	not_null<Data::Session*> owner,
	DocumentId giftEmojiId,
	Fn<void()> repaint)
-> std::unique_ptr<Ui::Text::CustomEmoji> {
	return owner->customEmojiManager().create(
		giftEmojiId,
		repaint,
		Data::CustomEmojiSizeTag::Normal);
}

void FillPreviewSpoiler(
		QPainter &p,
		QRect rect,
		const QPixmap &preview,
		const Ui::SpoilerMessFrame &frame,
		QImage &cache) {
	const auto ratio = style::DevicePixelRatio();
	const auto full = rect.size() * ratio;
	if (cache.size() != full) {
		cache = QImage(full, QImage::Format_ARGB32_Premultiplied);
		cache.setDevicePixelRatio(ratio);
	}
	cache.fill(Qt::transparent);
	const auto to = QRect(QPoint(), rect.size());
	auto q = QPainter(&cache);
	Ui::FillSpoilerRect(q, to, frame);
	q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	q.drawPixmap(to, preview);
	q.end();
	p.drawImage(rect, cache);
}

void FillBackgroundEmoji(
		QPainter &p,
		const QRect &rect,
		bool quote,
		const Ui::BackgroundEmojiCache &cache,
		const QImage &firstGiftFrame) {
	p.setClipRect(rect);

	const auto &frames = cache.frames;
	const auto right = rect.x() + rect.width();
	const auto paintImage = [&](
			int x,
			int y,
			const QImage &frame,
			float64 opacity) {
		y = style::ConvertScale(y);
		if (y >= rect.height()) {
			return;
		}
		p.setOpacity(opacity);
		p.drawImage(
			right - style::ConvertScale(x + (quote ? 12 : 0)),
			rect.y() + y,
			frame);
	};
	const auto paint = [&](int x, int y, int index, float64 opacity) {
		paintImage(x, y, frames[index], opacity);
	};

	if (firstGiftFrame.isNull()) {
		paint(28, 4, 2, 0.32);
	} else {
		paintImage(28, 4, firstGiftFrame, 1.);
	}
	paint(51, 15, 1, 0.32);
	paint(64, -2, 0, 0.28);
	paint(87, 11, 1, 0.24);
	paint(125, -2, 2, 0.16);

	paint(28, 31, 1, 0.24);
	paint(72, 33, 2, 0.2);

	paint(46, 52, 1, 0.24);
	paint(24, 55, 2, 0.18);

	if (quote) {
		paint(4, 23, 1, 0.28);
		paint(0, 48, 0, 0.24);
	}

	p.setClipping(false);
	p.setOpacity(1.);
}

Reply::Reply()
: _name(st::maxSignatureSize / 2)
, _text(st::maxSignatureSize / 2) {
}

Reply &Reply::operator=(Reply &&other) = default;

Reply::~Reply() = default;

void Reply::update(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data) {
	const auto item = view->data();
	const auto &fields = data->fields();
	const auto &quote = fields.displayQuote();
	const auto message = data->resolvedMessage.get();
	const auto restricted = message
		&& !message->computeUnavailableReason().isEmpty();
	const auto media = (message && !restricted)
		? message->media()
		: nullptr;
	const auto messageMedia = (fields.todoItemId
			|| !fields.pollOption.isEmpty())
		? media
		: nullptr;
	const auto messageTodoList = messageMedia
		? messageMedia->todolist()
		: nullptr;
	const auto taskIndex = messageTodoList
		? int(ranges::find(
			messageTodoList->items,
			fields.todoItemId,
			&TodoListItem::id) - begin(messageTodoList->items))
		: -1;
	const auto task = (taskIndex >= 0
		&& taskIndex < messageTodoList->items.size())
		? &messageTodoList->items[taskIndex]
		: nullptr;
	const auto messagePoll = media ? media->poll() : nullptr;
	const auto pollAnswer = (messagePoll && !fields.pollOption.isEmpty())
		? messagePoll->answerByOption(fields.pollOption)
		: nullptr;
	const auto story = data->resolvedStory.get();
	const auto externalMedia = fields.externalMedia.get();
	const auto previewMedia = message ? media : externalMedia;
	const auto hasMediaPreview = previewMedia
		&& previewMedia->hasReplyPreview();
	if (!_externalSender) {
		if (const auto id = fields.externalSenderId) {
			_externalSender = view->history()->owner().peer(id);
		}
	}
	_colorPeer = message
		? message->contentColorsFrom()
		: story
		? story->peer().get()
		: _externalSender
		? _externalSender
		: nullptr;
	_hiddenSenderColorIndexPlusOne = (!_colorPeer && message)
		? (message->originalHiddenSenderInfo()->colorIndex + 1)
		: 0;
	_hasBackgroundEmoji = hasBackgroundEmoji();
	const auto pollMediaPtr = pollAnswer
		? &pollAnswer->media
		: (messagePoll && fields.pollOption.isEmpty())
		? &messagePoll->attachedMedia
		: nullptr;
	const auto plain = view->bubbleless();
	const auto pollPreview = pollMediaPtr
		&& (pollMediaPtr->photo
			|| (pollMediaPtr->document
				&& (!plain || pollMediaPtr->document->hasThumbnail())));
	const auto hasPreview = !restricted
		&& ((story && story->hasReplyPreview())
			|| hasMediaPreview
			|| pollPreview);
	_hasPreview = hasPreview ? 1 : 0;
	_displaying = data->displaying() ? 1 : 0;
	_multiline = data->multiline() ? 1 : 0;
	const auto hasQuoteIcon = _displaying
		&& fields.manualQuote
		&& !quote.empty();
	_hasQuoteIcon = hasQuoteIcon ? 1 : 0;

	const auto repaint = [=] { item->customEmojiRepaint(); };
	auto helper = Ui::Text::CustomEmojiHelper(Core::TextContext({
		.session = &view->history()->session(),
		.repaint = repaint,
	}));
	auto text = (!_displaying && data->unavailable())
		? TextWithEntities()
		: task
		? Ui::Text::Colorized(task->completionDate
			? helper.image({
				.image = MakeTaskDoneImage(),
				.margin = QMargins(0, st::lineWidth, st::lineWidth, 0),
			})
			: helper.image({
				.image = MakeTaskImage(),
				.margin = QMargins(0, st::lineWidth, st::lineWidth, 0),
			})).append(task->text)
		: pollAnswer
		? Ui::Text::Colorized(helper.image({
			.image = MakePollAnswerImage(),
			.margin = QMargins(0, st::lineWidth, st::lineWidth, 0),
		})).append(pollAnswer->text)
		: messagePoll
		? Ui::Text::Colorized(
			Ui::Text::IconEmoji(plain
				? &st::dialogsMiniPollIcon
				: &st::historyPollReplyIcon)
		).append(messagePoll->question)
		: (message && (restricted || quote.empty() || !fields.manualQuote))
		? message->inReplyText()
		: !quote.empty()
		? quote
		: story
		? Ui::Text::Colorized(
			Ui::Text::IconEmoji(plain
				? &st::dialogsMiniStoryIcon
				: &st::historyReplyStoryIcon)
		).append(story->inReplyText())
		: externalMedia
		? externalMedia->toPreview({
			.hideSender = true,
			.hideCaption = true,
			.ignoreMessageText = true,
			.generateImages = false,
			.ignoreGroup = true,
			.ignoreTopic = true,
		}).text
		: TextWithEntities();
	if (!_displaying
		|| !hasMediaPreview
		|| !previewMedia->hasSpoilerForPreview()) {
		_spoiler = nullptr;
	} else if (!_spoiler) {
		_spoiler = std::make_unique<Ui::SpoilerAnimation>(repaint);
	}
	if (plain) {
		const auto shown = message ? media : externalMedia;
		const auto document = shown ? shown->document() : nullptr;
		const auto voice = document && document->isVoiceMessage();
		const auto quoted = !quote.empty()
			&& (!message || fields.manualQuote);
		// Written words can have icons of their own, for example formulas.
		const auto label = task
			|| messagePoll
			|| (!quoted && (story || (shown && !shown->webpage())));
		_plainIcon = (_displaying
			&& label
			&& PreparePlainIcon(text, _hasPreview, voice)) ? 1 : 0;
		text = _displaying
			? PlainText(text)
			: tr::marked(StateText(data));
		if (hasQuoteIcon && !label && !restricted) {
			text = Ui::Text::IconEmoji(
				&st::plainReplyQuoteIcon
			).append(std::move(text));
		}
		updatePlain(view, data, text, helper.context());
		return;
	}
	_text.setMarkedText(
		st::defaultTextStyle,
		text,
		_multiline ? Ui::ItemTextDefaultOptions() : Ui::DialogTextOptions(),
		helper.context());
	if (view->context() == Context::MediaEditor) {
		_text.setSpoilerRevealed(true, anim::type::instant);
	}

	updateName(view, data);

	if (_displaying) {
		setLinkFrom(view, data);
	}
}

void Reply::updatePlain(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data,
		const TextWithEntities &text,
		const Ui::Text::MarkedContext &context) {
	_ripple.animation = nullptr;
	_expandable = 0;
	if (_displaying) {
		updatePlainAuthor(view, data);
		setLinkFrom(view, data);
	} else {
		_name.clear();
		_colorPeer = nullptr;
		_hiddenSenderColorIndexPlusOne = 0;
		_link = nullptr;
		_hasPreview = 0;
	}
	_hasBackgroundEmoji = hasBackgroundEmoji();
	auto options = Ui::ItemTextServiceOptions();
	if (_plainIcon) {
		options.dir = Qt::LeftToRight;
	}
	_text.setMarkedText(st::plainLineStyle, text, options, context);
}

bool Reply::expand() {
	if (!_expandable || _expanded) {
		return false;
	}
	_expanded = true;
	return true;
}

void Reply::setLinkFrom(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data) {
	const auto weak = base::make_weak(view);
	const auto &fields = data->fields();
	const auto isAdminLogEntry = view->data()->isAdminLogEntry();
	const auto externalChannelId = peerToChannel(fields.externalPeerId);
	const auto messageId = fields.messageId;
	const auto highlight = fields.highlight();
	const auto returnToId = view->data()->fullId();
	const auto externalLink = [=](ClickContext context) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			auto error = QString();
			const auto owner = &controller->session().data();
			if (const auto view = weak.get()) {
				if (const auto reply = view->Get<Reply>()) {
					if (reply->expand()) {
						owner->requestViewResize(view);
						return;
					}
				}
			}
			if (externalChannelId) {
				const auto channel = owner->channel(externalChannelId);
				if (!channel->isForbidden()) {
					if (messageId) {
						JumpToMessageClickHandler(
							channel,
							messageId,
							returnToId,
							highlight
						)->onClick(context);
					} else {
						controller->showPeerInfo(channel);
					}
				} else if (channel->isBroadcast()) {
					error = tr::lng_channel_not_accessible(tr::now);
				} else {
					error = tr::lng_group_not_accessible(tr::now);
				}
			} else {
				error = tr::lng_reply_from_private_chat(tr::now);
			}
			if (!error.isEmpty()) {
				controller->showToast(error);
			}
		}
	};
	const auto message = data->resolvedMessage.get();
	const auto story = data->resolvedStory.get();
	_link = isAdminLogEntry
		? std::make_shared<LambdaClickHandler>(externalLink)
		: message
		? JumpToMessageClickHandler(message, returnToId, highlight)
		: story
		? JumpToStoryClickHandler(story)
		: (data->external()
			&& (!fields.messageId
				|| (data->unavailable() && externalChannelId)))
		? std::make_shared<LambdaClickHandler>(externalLink)
		: nullptr;
}

PeerData *Reply::sender(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data) const {
	const auto message = data->resolvedMessage.get();
	if (const auto story = data->resolvedStory.get()) {
		return story->peer();
	} else if (!message || data->fields().preferExternalSender) {
		return _externalSender;
	} else if (view->data()->Has<HistoryMessageForwarded>()) {
		// Forward of a reply. Show reply-to original sender.
		const auto forwarded = message->Get<HistoryMessageForwarded>();
		if (forwarded) {
			return forwarded->originalSender;
		}
	}
	return message->displayFrom();
}

QString Reply::senderName(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data,
		bool shorten) const {
	if (const auto peer = sender(view, data)) {
		return senderName(peer, shorten);
	} else if (!data->resolvedMessage
		|| data->fields().preferExternalSender) {
		return data->fields().externalSenderName;
	} else if (view->data()->Has<HistoryMessageForwarded>()) {
		// Forward of a reply. Show reply-to original sender.
		const auto forwarded
			= data->resolvedMessage->Get<HistoryMessageForwarded>();
		if (forwarded) {
			Assert(forwarded->originalHiddenSenderInfo != nullptr);
			return forwarded->originalHiddenSenderInfo->name;
		}
	}
	return data->resolvedMessage->displayHiddenSenderInfo()->name;
}

QString Reply::senderName(
		not_null<PeerData*> peer,
		bool shorten) const {
	const auto user = shorten ? peer->asUser() : nullptr;
	return user ? user->firstName : peer->name();
}

bool Reply::isNameUpdated(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data) const {
	const auto plain = view->bubbleless();
	if (plain && !_displaying) {
		return false;
	} else if (hasBackgroundEmoji() != _hasBackgroundEmoji) {
		return true;
	}
	const auto from = sender(view, data);
	const auto watched = (plain && !from) ? _colorPeer : from;
	if (watched && _nameVersion < watched->nameVersion()) {
		if (!plain) {
			updateName(view, data, from);
		}
		return true;
	}
	return false;
}

void Reply::updateName(
		not_null<const Element*> view,
		not_null<HistoryMessageReply*> data,
		std::optional<PeerData*> resolvedSender) const {
	auto viaBotUsername = QString();
	const auto message = data->resolvedMessage.get();
	const auto forwarded = message
		? message->Get<HistoryMessageForwarded>()
		: nullptr;
	if (message && !forwarded) {
		if (const auto bot = message->viaBot()) {
			viaBotUsername = bot->username();
		}
	}
	const auto history = view->history();
	const auto &fields = data->fields();
	const auto sender = resolvedSender.value_or(this->sender(view, data));
	const auto externalPeer = fields.externalPeerId
		? history->owner().peer(fields.externalPeerId).get()
		: nullptr;
	const auto displayAsExternal = data->displayAsExternal(view->data());
	const auto groupNameAdded = displayAsExternal
		&& externalPeer
		&& (externalPeer != sender)
		&& (externalPeer->isChat() || externalPeer->isMegagroup());
	const auto originalNameAdded = !displayAsExternal
		&& forwarded
		&& !fields.preferExternalSender
		&& !message->isDiscussionPost()
		&& (forwarded->forwardOfForward()
			|| (!message->showForwardsFromSender(forwarded)
				&& !view->data()->Has<HistoryMessageForwarded>()));
	const auto shorten = !viaBotUsername.isEmpty()
		|| groupNameAdded
		|| originalNameAdded;
	const auto name = sender
		? senderName(sender, shorten)
		: senderName(view, data, shorten);
	const auto previewSkip = _hasPreview
		? (st::messageQuoteStyle.outline
			+ st::historyReplyPreviewMargin.left()
			+ st::historyReplyPreview
			+ st::historyReplyPreviewMargin.right()
			- st::historyReplyPadding.left())
		: 0;
	auto nameFull = TextWithEntities();
	if (displayAsExternal && !groupNameAdded && !fields.storyId) {
		nameFull.append(PeerEmoji(sender));
	}
	nameFull.append(name);
	if (groupNameAdded) {
		nameFull.append(' ').append(PeerEmoji(externalPeer));
		nameFull.append(externalPeer->name());
	} else if (originalNameAdded) {
		nameFull.append(' ').append(
			st::historyReplyForward
		).append(forwarded->originalSender
			? forwarded->originalSender->name()
			: forwarded->originalHiddenSenderInfo->name);
	}
	if (!viaBotUsername.isEmpty()) {
		nameFull.append(u" @"_q).append(viaBotUsername);
	}
	const auto context = Core::TextContext({
		.session = &history->session(),
		.customEmojiLoopLimit = 1,
	});
	_name.setMarkedText(
		st::fwdTextStyle,
		nameFull,
		Ui::NameTextOptions(),
		context);
	if (sender) {
		_nameVersion = sender->nameVersion();
	}
	const auto nameMaxWidth = previewSkip
		+ _name.maxWidth()
		+ nameIconsSkip();
	const auto optimalTextSize = _multiline
		? countMultilineOptimalSize(previewSkip)
		: QSize(
			(previewSkip
				+ std::min(_text.maxWidth(), st::maxSignatureSize)),
			st::normalFont->height);
	_maxWidth = std::max(nameMaxWidth, optimalTextSize.width());
	if (!data->displaying()) {
		_stateText = StateText(data);
		const auto phraseWidth = st::msgDateFont->width(_stateText);
		_maxWidth = data->unavailable()
			? phraseWidth
			: std::max(_maxWidth, phraseWidth);
	} else {
		_stateText = QString();
	}
	_maxWidth = st::historyReplyPadding.left()
		+ _maxWidth
		+ st::historyReplyPadding.right();
	_minHeight = st::historyReplyPadding.top()
		+ st::msgServiceNameFont->height
		+ optimalTextSize.height()
		+ st::historyReplyPadding.bottom();
}

bool Reply::hasBackgroundEmoji() const {
	return _colorPeer && (_colorPeer->backgroundEmojiId() != 0);
}

int Reply::nameIconsSkip() const {
	return (_hasQuoteIcon
		? st::messageTextStyle.blockquote.icon.width()
		: 0)
		+ (_hasBackgroundEmoji ? st::messageGiftIconSkip : 0);
}

int Reply::previewSkip() const {
	return (_hasPreview && !_previewHidden)
		? (st::messageQuoteStyle.outline
			+ st::historyReplyPreviewMargin.left()
			+ st::historyReplyPreview
			+ st::historyReplyPreviewMargin.right()
			- st::historyReplyPadding.left())
		: 0;
}

int Reply::resizeToWidth(int width) const {
	_ripple.animation = nullptr;

	const auto innerw = width
		- st::historyReplyPadding.left()
		- st::historyReplyPadding.right();
	_previewHidden = 0;
	_previewHidden = (width < _maxWidth
		&& (innerw - previewSkip() < _text.minResizeWidth())) ? 1 : 0;
	if (width >= _maxWidth || !_multiline) {
		_nameTwoLines = 0;
		_expandable = _minHeightExpandable;
		_height = _minHeight;
		return height();
	}
	const auto previewSkip = Reply::previewSkip();
	const auto namew = innerw - previewSkip - nameIconsSkip();
	const auto desiredNameHeight = _name.countHeight(namew);
	_nameTwoLines = (desiredNameHeight > st::semiboldFont->height) ? 1 : 0;
	const auto nameh = (_nameTwoLines ? 2 : 1) * st::semiboldFont->height;
	const auto firstLineSkip = _nameTwoLines ? 0 : previewSkip;
	auto elided = false;
	const auto texth = _text.countDimensions(
		textGeometry(innerw, firstLineSkip, &elided)).height;
	_expandable = elided ? 1 : 0;
	_height = st::historyReplyPadding.top()
		+ nameh
		+ std::max(texth, st::normalFont->height)
		+ st::historyReplyPadding.bottom();
	return height();
}

Ui::Text::GeometryDescriptor Reply::textGeometry(
		int available,
		int firstLineSkip,
		bool *outElided) const {
	return { .layout = [=](int line) {
		const auto skip = (line ? 0 : firstLineSkip);
		const auto elided = !_multiline
			|| (!_expanded && (line + 1 >= kNonExpandedLinesLimit));
		return Ui::Text::LineGeometry{
			.left = skip,
			.width = available - skip,
			.elided = elided,
		};
	}, .outElided = outElided };
}

int Reply::height() const {
	return _height + st::historyReplyTop + st::historyReplyBottom;
}

QMargins Reply::margins() const {
	return QMargins(0, st::historyReplyTop, 0, st::historyReplyBottom);
}

QSize Reply::countMultilineOptimalSize(
		int previewSkip) const {
	auto elided = false;
	const auto max = previewSkip + _text.maxWidth();
	const auto result = _text.countDimensions(
		textGeometry(max, previewSkip, &elided));
	_minHeightExpandable = elided ? 1 : 0;
	return {
		result.width + st::historyReplyPadding.right(),
		std::max(result.height, st::normalFont->height),
	};
}

void Reply::paint(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		int x,
		int y,
		int w,
		bool inBubble) const {
	const auto st = context.st;
	const auto stm = context.messageStyle();

	y += st::historyReplyTop;
	const auto rect = QRect(x, y, w, _height);
	const auto selected = context.selected();
	const auto backgroundEmojiId = _colorPeer
		? _colorPeer->backgroundEmojiId()
		: DocumentId();
	const auto colorIndexPlusOne = _colorPeer
		? (_colorPeer->colorIndex() + 1)
		: _hiddenSenderColorIndexPlusOne;
	const auto &colorCollectible = _colorPeer
		? _colorPeer->colorCollectible()
		: nullptr;
	const auto useColorCollectible = colorCollectible && !context.outbg;
	const auto useColorIndex = colorIndexPlusOne && !context.outbg;
	const auto colorPattern = colorCollectible
		? st->collectiblePatternIndex(colorCollectible)
		: colorIndexPlusOne
		? st->colorPatternIndex(colorIndexPlusOne - 1)
		: 0;
	const auto cache = !inBubble
		? (_hasQuoteIcon
			? st->serviceQuoteCache(colorPattern)
			: st->serviceReplyCache(colorPattern)).get()
		: useColorCollectible
		? (_hasQuoteIcon
			? st->collectibleQuoteCache(selected, colorCollectible)
			: st->collectibleReplyCache(selected, colorCollectible)).get()
		: useColorIndex
		? (_hasQuoteIcon
			? st->coloredQuoteCache(selected, colorIndexPlusOne - 1)
			: st->coloredReplyCache(selected, colorIndexPlusOne - 1)).get()
		: (_hasQuoteIcon
			? stm->quoteCache[colorPattern]
			: stm->replyCache[colorPattern]).get();
	const auto &quoteSt = _hasQuoteIcon
		? st::messageTextStyle.blockquote
		: st::messageQuoteStyle;
	const auto backgroundEmojiData = backgroundEmojiId
		? st->backgroundEmojiData(backgroundEmojiId, colorCollectible).get()
		: nullptr;
	const auto backgroundEmojiCache = !backgroundEmojiData
		? nullptr
		: useColorCollectible
		? &backgroundEmojiData->collectibleCaches[colorCollectible]
		: &backgroundEmojiData->caches[Ui::BackgroundEmojiData::CacheIndex(
			selected,
			context.outbg,
			inBubble,
			useColorIndex ? colorIndexPlusOne : 0)];
	const auto rippleColor = cache->bg;
	if (!inBubble) {
		cache->bg = QColor(0, 0, 0, 0);
	}
	Ui::Text::ValidateQuotePaintCache(*cache, quoteSt);
	Ui::Text::FillQuotePaint(p, rect, *cache, quoteSt);
	if (backgroundEmojiData) {
		ValidateBackgroundEmoji(
			backgroundEmojiId,
			colorCollectible,
			backgroundEmojiData,
			backgroundEmojiCache,
			cache,
			view);
		if (!backgroundEmojiCache->frames[0].isNull()) {
			FillBackgroundEmoji(
				p,
				rect,
				_hasQuoteIcon,
				*backgroundEmojiCache,
				backgroundEmojiData->firstGiftFrame);
		}
	}
	if (!inBubble) {
		cache->bg = rippleColor;
	}

	if (_ripple.animation) {
		_ripple.lastPaintedPoint = inBubble ? QPoint(x, y) : QPoint();
		_ripple.animation->paint(p, x, y, w, &rippleColor);
		if (_ripple.animation->empty()) {
			_ripple.animation.reset();
			_ripple.lastPaintedPoint = {};
		}
	}

	auto previewSkip = Reply::previewSkip();
	if (w <= st::historyReplyPadding.left() + previewSkip) {
		previewSkip = 0;
	}
	const auto hasPreview = (previewSkip > 0);

	const auto pausedSpoiler = context.paused
		|| On(PowerSaving::kChatSpoiler);
	auto textLeft = x + st::historyReplyPadding.left();
	auto textTop = y
		+ st::historyReplyPadding.top()
		+ (st::msgServiceNameFont->height * (_nameTwoLines ? 2 : 1));
	if (w > st::historyReplyPadding.left()) {
		if (_displaying) {
			if (hasPreview) {
				paintPreview(
					p,
					view,
					context,
					style::rtlrect(
						x + st::historyReplyPreviewMargin.left(),
						y + st::historyReplyPreviewMargin.top(),
						st::historyReplyPreview,
						st::historyReplyPreview,
						w + 2 * x));
			}
			const auto textw = w
				- st::historyReplyPadding.left()
				- st::historyReplyPadding.right();
			const auto namew = textw - previewSkip - nameIconsSkip();
			auto firstLineSkip = _nameTwoLines ? 0 : previewSkip;
			if (namew > 0) {
				p.setPen(!inBubble
					? st->msgImgReplyBarColor()->c
					: (colorCollectible || colorIndexPlusOne)
					? FromNameFg(
						context,
						colorIndexPlusOne - 1,
						colorCollectible)
					: stm->msgServiceFg->c);
				_name.draw(
					p,
					{
						.position = style::rtlpoint(
							x + st::historyReplyPadding.left() + previewSkip,
							y + st::historyReplyPadding.top(),
							w + 2 * x - namew),
						.availableWidth = namew,
						.palette = context.textPalette,
						.paused = context.paused,
						.elisionLines = _nameTwoLines ? 2 : 1,
					});

				p.setPen(inBubble
					? stm->historyTextFg
					: st->msgImgReplyBarColor());
				view->prepareCustomEmojiPaint(_text);
				auto replyToTextPalette = &(!inBubble
					? st->imgReplyTextPalette()
					: useColorCollectible
					? st->collectibleTextPalette(selected, colorCollectible)
					: useColorIndex
					? st->coloredTextPalette(selected, colorIndexPlusOne - 1)
					: stm->replyTextPalette);
				auto owned = std::optional<style::owned_color>();
				auto copy = std::optional<style::TextPalette>();
				if (inBubble && colorIndexPlusOne) {
					copy.emplace(*replyToTextPalette);
					owned.emplace(cache->icon);
					copy->linkFg = owned->color();
					replyToTextPalette = &*copy;
				}
				_text.draw(p, {
					.position = { textLeft, textTop },
					.geometry = textGeometry(textw, firstLineSkip),
					.palette = replyToTextPalette,
					.spoiler = Ui::Text::DefaultSpoilerCache(),
					.now = context.now,
					.pausedEmoji = (context.paused
						|| On(PowerSaving::kEmojiChat)),
					.pausedSpoiler = pausedSpoiler,
					.elisionLines = 1,
				});
			}
		} else {
			p.setFont(st::msgDateFont);
			p.setPen(cache->icon);
			Ui::DrawTextLeft(
				p,
				textLeft,
				(y
					+ st::historyReplyPadding.top()
					+ (st::msgDateFont->height / 2)),
				w + 2 * x,
				st::msgDateFont->elided(
					_stateText,
					x + w - textLeft - st::historyReplyPadding.right()));
		}
	}
}

void Reply::paintPreview(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		QRect to) const {
	const auto data = view->data()->Get<HistoryMessageReply>();
	const auto message = data ? data->resolvedMessage.get() : nullptr;
	const auto media = message ? message->media() : nullptr;
	const auto messagePoll = media ? media->poll() : nullptr;
	const auto pollAnswer = (messagePoll
			&& !data->fields().pollOption.isEmpty())
		? messagePoll->answerByOption(data->fields().pollOption)
		: nullptr;
	const auto pollMediaPtr = pollAnswer
		? &pollAnswer->media
		: (messagePoll && data->fields().pollOption.isEmpty())
		? &messagePoll->attachedMedia
		: nullptr;
	const auto image = [&]() -> Image* {
		if (pollMediaPtr) {
			if (pollMediaPtr->photo) {
				return pollMediaPtr->photo->getReplyPreview(message);
			} else if (pollMediaPtr->document) {
				return pollMediaPtr->document->getReplyPreview(message);
			}
		}
		if (media) {
			return media->replyPreview();
		}
		if (!data || message) {
			return nullptr;
		}
		if (data->resolvedStory) {
			return data->resolvedStory->replyPreview();
		}
		if (data->fields().externalMedia) {
			return data->fields().externalMedia->replyPreview();
		}
		return nullptr;
	}();
	if (!image) {
		return;
	}
	const auto args = Images::PrepareArgs{
		.colored = (context.selected()
			? &context.st->msgStickerOverlay()
			: nullptr),
		.options = Images::Option::RoundSmall,
		.outer = to.size(),
	};
	const auto preview = view->bubbleless()
		? image->pix(to.size(), args)
		: image->pixSingle(image->size() / style::DevicePixelRatio(), args);
	p.drawPixmap(to.x(), to.y(), preview);
	const auto mediaEditor = (view->context() == Context::MediaEditor);
	if (_spoiler && !mediaEditor) {
		const auto paused = context.paused || On(PowerSaving::kChatSpoiler);
		view->clearCustomEmojiRepaint();
		FillPreviewSpoiler(
			p,
			to,
			preview,
			Ui::DefaultImageSpoiler().frame(
				_spoiler->index(context.now, paused)),
			_spoilerCache);
	}
}

void Reply::createRippleAnimation(
		not_null<const Element*> view,
		QSize size) const {
	_ripple.animation = std::make_unique<Ui::RippleAnimation>(
		st::defaultRippleAnimation,
		Ui::RippleAnimation::RoundRectMask(
			size,
			st::messageQuoteStyle.radius),
		[=] {
			const auto reply = view->Get<Reply>();
			const auto point = reply
				? reply->_ripple.lastPaintedPoint
				: QPoint();
			view->repaint(point.isNull() ? QRect() : QRect(point, size));
		});
}

void Reply::saveRipplePoint(QPoint point) const {
	_ripple.lastPoint = point;
}

void Reply::addRipple() {
	if (_ripple.animation) {
		_ripple.animation->add(_ripple.lastPoint);
	}
}

void Reply::stopLastRipple() {
	if (_ripple.animation) {
		_ripple.animation->lastStop();
	}
}

TextWithEntities Reply::PeerEmoji(PeerData *peer) {
	using namespace std;
	const auto icon = !peer
		? &st::historyReplyUser
		: peer->isBroadcast()
		? &st::historyReplyChannel
		: (peer->isChannel() || peer->isChat())
		? &st::historyReplyGroup
		: &st::historyReplyUser;
	return Ui::Text::IconEmoji(icon);
}

TextWithEntities Reply::ComposePreviewName(
		not_null<History*> history,
		not_null<HistoryItem*> to,
		const FullReplyTo &replyTo) {
	if (const auto media = ((replyTo.todoItemId
				|| !replyTo.pollOption.isEmpty())
			&& to->computeUnavailableReason().isEmpty())
		? to->media()
		: nullptr) {
		if (const auto todolist = media->todolist()) {
			return tr::lng_preview_reply_to_task(
				tr::now,
				lt_title,
				todolist->title,
				tr::marked);
		} else if (const auto poll = media->poll()) {
			return tr::lng_preview_reply_to_poll_option(
				tr::now,
				lt_title,
				poll->question,
				tr::marked);
		}
	}
	const auto sender = to->displayFrom();
	const auto toPeer = to->history()->peer;
	const auto displayAsExternal = (to->history() != history);
	const auto groupNameAdded = displayAsExternal
		&& (toPeer != sender)
		&& (toPeer->isChat() || toPeer->isMegagroup());
	const auto quote = replyTo && !ComposePreviewQuote(replyTo).empty();
	const auto shorten = groupNameAdded || quote;

	auto nameFull = TextWithEntities();
	using namespace HistoryView;
	if (displayAsExternal && !groupNameAdded) {
		nameFull.append(Reply::PeerEmoji(sender));
	}
	nameFull.append(!sender
		? to->displayHiddenSenderInfo()->name
		: shorten
		? sender->shortName()
		: sender->name());
	if (groupNameAdded) {
		nameFull.append(' ').append(Reply::PeerEmoji(toPeer));
		nameFull.append(toPeer->name());
	}
	return (quote
		? tr::lng_preview_reply_to_quote
		: tr::lng_preview_reply_to)(
			tr::now,
			lt_name,
			nameFull,
			tr::marked);

}

const TextWithEntities &Reply::ComposePreviewQuote(
		const FullReplyTo &replyTo) {
	return replyTo.richQuote ? replyTo.richQuote->text : replyTo.quote;
}

void Reply::unloadPersistentAnimation() {
	_name.unloadPersistentAnimation();
	_text.unloadPersistentAnimation();
}

} // namespace HistoryView
