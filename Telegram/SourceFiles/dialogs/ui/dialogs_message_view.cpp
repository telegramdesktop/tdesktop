/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/ui/dialogs_message_view.h"

#include "core/ui_integration.h"
#include "data/data_secret_chat.h"
#include "data/data_user.h"
#include "dialogs/ui/dialogs_layout.h"
#include "dialogs/ui/dialogs_topics_view.h"
#include "dialogs/dialogs_three_state_icon.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_item_preview.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "lang/lang_text_entity.h"
#include "main/main_session.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/text/custom_emoji_helper.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/power_saving.h"
#include "ui/rect.h"

#include "styles/style_dialogs.h"

#include <QtGui/QPainter>

namespace {

constexpr auto kEmojiLoopCount = 2;

template <ushort kTag>
struct TextWithTagOffset {
	TextWithTagOffset(TextWithEntities text) : text(std::move(text)) {
	}
	TextWithTagOffset(QString text) : text({ std::move(text) }) {
	}
	static TextWithTagOffset FromString(const QString &text) {
		return { { text } };
	}

	TextWithEntities text;
	int offset = -1;
};

[[nodiscard]] bool QuoteTargetLoaded(not_null<const HistoryItem*> item) {
	return LookupReplyTo(item->history(), item->replyToFullId()) != nullptr;
}

[[nodiscard]] TextWithEntities LeadingVoiceIcon(
		const TextWithEntities &text,
		int from,
		int till) {
	while (from < till && text.text[from].isSpace()) {
		++from;
	}
	auto icon = Ui::Text::IconEmoji(&st::dialogsMiniVoiceIcon);
	const auto &data = icon.entities.front().data();
	for (const auto &entity : text.entities) {
		if (entity.offset() == from
			&& entity.offset() + entity.length() <= till
			&& entity.type() == EntityType::CustomEmoji
			&& entity.data() == data) {
			return icon;
		}
	}
	return {};
}

} // namespace

namespace Lang {

template <ushort kTag>
struct ReplaceTag<TextWithTagOffset<kTag>> {
	static TextWithTagOffset<kTag> Call(
		TextWithTagOffset<kTag> &&original,
		ushort tag,
		const TextWithTagOffset<kTag> &replacement);
};

template <ushort kTag>
TextWithTagOffset<kTag> ReplaceTag<TextWithTagOffset<kTag>>::Call(
		TextWithTagOffset<kTag> &&original,
		ushort tag,
		const TextWithTagOffset<kTag> &replacement) {
	const auto replacementPosition = FindTagReplacementPosition(
		original.text.text,
		tag);
	if (replacementPosition < 0) {
		return std::move(original);
	}
	original.text = ReplaceTag<TextWithEntities>::Replace(
		std::move(original.text),
		replacement.text,
		replacementPosition);
	if (tag == kTag) {
		original.offset = replacementPosition;
	} else if (original.offset > replacementPosition) {
		constexpr auto kReplaceCommandLength = 4;
		const auto replacementSize = replacement.text.text.size();
		original.offset += replacementSize - kReplaceCommandLength;
	}
	return std::move(original);
}

} // namespace Lang

namespace Dialogs::Ui {

TextWithEntities DialogsPreviewText(TextWithEntities text) {
	auto result = Ui::Text::Filtered(
		std::move(text),
		{
			EntityType::Pre,
			EntityType::Code,
			EntityType::Spoiler,
			EntityType::StrikeOut,
			EntityType::Underline,
			EntityType::Italic,
			EntityType::CustomEmoji,
			EntityType::Colorized,
		});
	for (auto &entity : result.entities) {
		if (entity.type() == EntityType::Pre) {
			entity = EntityInText(
				EntityType::Code,
				entity.offset(),
				entity.length());
		} else if (entity.type() == EntityType::Colorized
			&& !entity.data().isEmpty()) {
			// Drop 'data' so that only link-color colorization takes place.
			entity = EntityInText(
				EntityType::Colorized,
				entity.offset(),
				entity.length());
		}
	}
	return result;
}

struct MessageView::LoadingContext {
	std::any context;
	rpl::lifetime lifetime;
};

MessageView::MessageView()
: _senderCache(st::dialogsTextWidthMin)
, _textCache(st::dialogsTextWidthMin) {
}

MessageView::~MessageView() = default;

void MessageView::itemInvalidated(not_null<const HistoryItem*> item) {
	if (_textCachedFor == item.get()) {
		_textCachedFor = nullptr;
	}
}

bool MessageView::dependsOn(not_null<const HistoryItem*> item) const {
	return (_textCachedFor == item.get());
}

bool MessageView::prepared(
		not_null<const HistoryItem*> item,
		Data::Forum *forum,
		Data::SavedMessages *monoforum) const {
	return (_textCachedFor == item.get())
		&& (_unreadMedia == item->isUnreadMedia())
		&& (!_quoteTargetMissing || !QuoteTargetLoaded(item))
		&& ((!forum && !monoforum)
			|| (_topics
				&& _topics->forum() == forum
				&& _topics->monoforum() == monoforum
				&& _topics->prepared()));
}

void MessageView::prepare(
		not_null<const SecretChatData*> secretChat,
		Fn<void()> customEmojiRepaint) {
	const auto state = secretChat->state();
	const auto version = secretChat->user()->nameVersion();
	if (_secretChatStateCached == int(state)
		&& _secretChatNameVersionCached == version) {
		return;
	}
	_secretChatStateCached = int(state);
	_secretChatNameVersionCached = version;
	_textCachedFor = nullptr;
	_topics = nullptr;
	_senderCache = { st::dialogsTextWidthMin };
	_imagesCache.clear();
	_leftIcon = nullptr;
	_hasPlainLinkAtBegin = false;
	const auto text = [&] {
		switch (state) {
		case SecretChatState::Pending:
			return tr::lng_secret_chat_waiting(
				tr::now,
				lt_user,
				secretChat->user()->shortName());
		case SecretChatState::Ready:
			return secretChat->out()
				? tr::lng_secret_chat_joined(
					tr::now,
					lt_user,
					secretChat->user()->shortName())
				: tr::lng_secret_chat_created(tr::now);
		case SecretChatState::Closed:
			return tr::lng_secret_chat_closed(tr::now);
		}
		Unexpected("State in MessageView::prepare.");
	}();
	_textCache.setMarkedText(
		st::dialogsTextStyle,
		Text::Colorized(text),
		DialogTextOptions());
}

void MessageView::prepare(
		not_null<const HistoryItem*> item,
		Data::Forum *forum,
		Data::SavedMessages *monoforum,
		Fn<void()> customEmojiRepaint,
		ToPreviewOptions options) {
	_secretChatStateCached = _secretChatNameVersionCached = -1;
	if (!forum && !monoforum) {
		_topics = nullptr;
	} else if (!_topics
		|| _topics->forum() != forum
		|| _topics->monoforum() != monoforum) {
		_topics = std::make_unique<TopicsView>(forum, monoforum);
		if (forum) {
			_topics->prepare(item->topicRootId(), customEmojiRepaint);
		} else {
			_topics->prepare(item->sublistPeerId(), customEmojiRepaint);
		}
	} else if (!_topics->prepared()) {
		if (forum) {
			_topics->prepare(item->topicRootId(), customEmojiRepaint);
		} else {
			_topics->prepare(item->sublistPeerId(), customEmojiRepaint);
		}
	}
	if (_textCachedFor == item.get()
		&& (!_quoteTargetMissing || !QuoteTargetLoaded(item))) {
		_unreadMedia = item->isUnreadMedia();
		return;
	}
	options.existing = &_imagesCache;
	options.ignoreTopic = true;
	options.spoilerLoginCode = true;
	auto preview = item->toPreview(options);
	_leftIcon = (preview.icon == ItemPreview::Icon::ForwardedMessage)
		? &st::dialogsMiniForward
		: (preview.icon == ItemPreview::Icon::ReplyToStory)
		? &st::dialogsMiniReplyStory
		: nullptr;
	const auto hasImages = !preview.images.empty();
	const auto history = item->history();
	auto context = Core::TextContext({
		.session = &history->session(),
		.repaint = customEmojiRepaint,
		.customEmojiLoopLimit = kEmojiLoopCount,
	});
	const auto senderTill = (preview.arrowInTextPosition > 0)
		? preview.arrowInTextPosition
		: preview.imagesInTextPosition;
	const auto senderSplit = (hasImages || _leftIcon) && (senderTill > 0);
	const auto bodyFrom = senderSplit ? 0 : std::max(senderTill, 0);
	if (senderSplit) {
		auto sender = Text::Mid(preview.text, 0, senderTill);
		TextUtilities::Trim(sender);
		_senderCache.setMarkedText(
			st::dialogsTextStyle,
			std::move(sender),
			DialogTextOptions());
		preview.text = Text::Mid(preview.text, senderTill);
	} else {
		_senderCache = { st::dialogsTextWidthMin };
	}
	TextUtilities::Trim(preview.text);
	auto textToCache = DialogsPreviewText(std::move(preview.text));

	_quoteTargetMissing = false;
	if (!options.searchLowerText.isEmpty()) {
		static constexpr auto kLeftShift = 15;
		auto minFrom = std::numeric_limits<uint16>::max();

		const auto words = Ui::Text::Words(options.searchLowerText);
		textToCache.entities.reserve(textToCache.entities.size()
			+ words.size());

		for (const auto &word : words) {
			const auto selection = HistoryView::FindSearchQueryHighlight(
				textToCache.text,
				word);
			if (!selection.empty()) {
				minFrom = std::min(minFrom, selection.from);
				textToCache.entities.push_back(EntityInText{
					EntityType::Colorized,
					selection.from,
					selection.to - selection.from
				});
			}
		}

		const auto reply = (minFrom == std::numeric_limits<uint16>::max())
			? item->Get<HistoryMessageReply>()
			: nullptr;
		const auto quote = (reply && reply->messageId())
			? reply->fields().displayQuote()
			: TextWithEntities();
		const auto quoted = quote.empty()
			? nullptr
			: LookupReplyTo(history, item->replyToFullId());
		if (!quote.empty()
			&& (!quoted || quoted->computeUnavailableReason().isEmpty())) {
			auto textQuote = TextWithEntities();
			for (const auto &word : words) {
				const auto selection = HistoryView::FindSearchQueryHighlight(
					quote.text,
					word);
				if (!selection.empty()) {
					minFrom = 0;
					if (textQuote.empty()) {
						textQuote = quote;
					}
					textQuote.entities.push_back(EntityInText{
						EntityType::Colorized,
						selection.from,
						selection.to - selection.from
					});
				}
			}
			if (!textQuote.empty()) {
				auto helper = Ui::Text::CustomEmojiHelper(context);
				const auto factory = Ui::Text::PaletteDependentEmoji{
					.factory = [=] {
						const auto &icon = st::dialogsMiniQuoteIcon;
						auto image = QImage(
							icon.size() * style::DevicePixelRatio(),
							QImage::Format_ARGB32_Premultiplied);
						image.setDevicePixelRatio(style::DevicePixelRatio());
						image.fill(Qt::transparent);
						{
							auto p = QPainter(&image);
							icon.paintInCenter(
								p,
								Rect(icon.size()),
								st::dialogsTextFg->c);
						}
						return image;
					},
					.margin = QMargins(
						st::lineWidth * 2,
						0,
						st::lineWidth * 2,
						0),
				};
				textToCache = textQuote
					.append(helper.paletteDependent(factory))
					.append(std::move(textToCache));
				context = helper.context(customEmojiRepaint);
				_quoteTargetMissing = !quoted;
			}
		}

		if (!words.empty() && minFrom != std::numeric_limits<uint16>::max()) {
			std::sort(
				textToCache.entities.begin(),
				textToCache.entities.end(),
				[](const auto &a, const auto &b) {
					return a.offset() < b.offset();
				});

			const auto textSize = textToCache.text.size();
			minFrom = (minFrom > textSize || minFrom < kLeftShift)
				? 0
				: minFrom - kLeftShift;

			if (minFrom > 0) {
				textToCache = LeadingVoiceIcon(textToCache, bodyFrom, minFrom)
					.append(kQEllipsis)
					.append(Text::Mid(textToCache, minFrom));
			}
		}
	}
	_hasPlainLinkAtBegin = !textToCache.entities.empty()
		&& (textToCache.entities.front().type() == EntityType::Colorized);
	_textCache.setMarkedText(
		st::dialogsTextStyle,
		std::move(textToCache),
		DialogTextOptions(),
		std::move(context));
	_textCachedFor = item;
	_unreadMedia = item->isUnreadMedia();
	_imagesCache = std::move(preview.images);
	if (!ranges::any_of(_imagesCache, &ItemPreviewImage::hasSpoiler)) {
		_spoiler = nullptr;
	} else if (!_spoiler) {
		_spoiler = std::make_unique<SpoilerAnimation>(customEmojiRepaint);
	}
	if (preview.loadingContext.has_value()) {
		if (!_loadingContext) {
			_loadingContext = std::make_unique<LoadingContext>();
			item->history()->session().downloaderTaskFinished(
			) | rpl::on_next([=] {
				_textCachedFor = nullptr;
			}, _loadingContext->lifetime);
		}
		_loadingContext->context = std::move(preview.loadingContext);
	} else {
		_loadingContext = nullptr;
	}
}

bool MessageView::isInTopicJump(int x, int y) const {
	return _topics && _topics->isInTopicJumpArea(x, y);
}

void MessageView::addTopicJumpRipple(
		QPoint origin,
		not_null<TopicJumpCache*> topicJumpCache,
		Fn<void()> updateCallback) {
	if (_topics) {
		_topics->addTopicJumpRipple(
			origin,
			topicJumpCache,
			std::move(updateCallback));
	}
}

void MessageView::stopLastRipple() {
	if (_topics) {
		_topics->stopLastRipple();
	}
}

void MessageView::clearRipple() {
	if (_topics) {
		_topics->clearRipple();
	}
}

int MessageView::countWidth() const {
	auto result = 0;
	if (!_senderCache.isEmpty()) {
		result += _senderCache.maxWidth();
		if (!_imagesCache.empty() && !_leftIcon) {
			result += st::dialogsMiniPreviewSkip
				+ st::dialogsMiniPreviewRight;
		}
	}
	if (_leftIcon) {
		const auto w = _leftIcon->icon.icon.width();
		result += w
			+ (_imagesCache.empty()
				? _leftIcon->skipText
				: _leftIcon->skipMedia);
	}
	if (!_imagesCache.empty()) {
		result += (_imagesCache.size()
			* (st::dialogsMiniPreview + st::dialogsMiniPreviewSkip))
			+ st::dialogsMiniPreviewRight;
	}
	return result + _textCache.maxWidth();
}

bool MessageView::hasAnimatedContent() const {
	if (_textCache.hasCustomEmoji()
		|| _textCache.hasSpoilers()
		|| _senderCache.hasCustomEmoji()) {
		return true;
	}
	for (const auto &image : _imagesCache) {
		if (image.hasSpoiler()) {
			return true;
		}
	}
	return false;
}

void MessageView::resetLastPaintGeometry() {
	_lastPaintGeometry = QRect();
}

void MessageView::paint(
		QPainter &p,
		const QRect &geometry,
		const PaintContext &context) const {
	if (geometry.isEmpty()) {
		return;
	}
	_lastPaintGeometry = geometry;
	p.setFont(st::dialogsTextFont);
	p.setPen(context.active
		? st::dialogsTextFgActive
		: context.selected
		? st::dialogsTextFgOver
		: st::dialogsTextFg);
	const auto withTopic = _topics && context.st->topicsHeight;
	const auto palette = &(withTopic
		? (context.active
			? st::dialogsTextPaletteInTopicActive
			: context.selected
			? st::dialogsTextPaletteInTopicOver
			: st::dialogsTextPaletteInTopic)
		: (context.active
			? st::dialogsTextPaletteActive
			: context.selected
			? st::dialogsTextPaletteOver
			: st::dialogsTextPalette));

	auto rect = geometry;
	const auto checkJump = withTopic && !context.active;
	const auto jump1 = checkJump ? _topics->jumpToTopicWidth() : 0;
	if (jump1) {
		paintJumpToLast(p, rect, context, jump1);
	} else if (_topics) {
		_topics->clearTopicJumpGeometry();
	}

	if (withTopic) {
		_topics->paint(p, rect, context);
		rect.setTop(rect.top() + context.st->topicsHeight);
	}

	auto finalRight = rect.x() + rect.width();
	if (jump1) {
		rect.setWidth(rect.width() - st::forumDialogJumpArrowSkip);
		finalRight -= st::forumDialogJumpArrowSkip;
	}
	const auto pausedSpoiler = context.paused
		|| On(PowerSaving::kChatSpoiler);
	if (!_senderCache.isEmpty()) {
		_senderCache.draw(p, {
			.position = rect.topLeft(),
			.availableWidth = rect.width(),
			.palette = palette,
			.elisionHeight = rect.height(),
		});
		rect.setLeft(rect.x() + _senderCache.maxWidth());
		if (!_imagesCache.empty() && !_leftIcon) {
			const auto skip = st::dialogsMiniPreviewSkip
				+ st::dialogsMiniPreviewRight;
			rect.setLeft(rect.x() + skip);
		}
	}

	if (_leftIcon) {
		const auto &icon = ThreeStateIcon(
			_leftIcon->icon,
			context.active,
			context.selected);
		const auto w = (icon.width());
		if (rect.width() > w) {
			if (_hasPlainLinkAtBegin && !context.active) {
				icon.paint(
					p,
					rect.topLeft(),
					rect.width(),
					palette->linkFg->c);
			} else {
				icon.paint(p, rect.topLeft(), rect.width());
			}
			rect.setLeft(rect.x()
				+ w
				+ (_imagesCache.empty()
					? _leftIcon->skipText
					: _leftIcon->skipMedia));
		}
	}
	for (const auto &image : _imagesCache) {
		const auto w = st::dialogsMiniPreview + st::dialogsMiniPreviewSkip;
		if (rect.width() < w) {
			break;
		}
		const auto mini = QRect(
			rect.x(),
			rect.y() + st::dialogsMiniPreviewTop,
			st::dialogsMiniPreview,
			st::dialogsMiniPreview);
		if (!image.data.isNull()) {
			p.drawImage(mini, image.data);
			if (image.hasSpoiler()) {
				const auto frame = DefaultImageSpoiler().frame(
					_spoiler->index(context.now, pausedSpoiler));
				if (image.isEllipse()) {
					const auto radius = st::dialogsMiniPreview / 2;
					static auto mask = Images::CornersMask(radius);
					FillSpoilerRect(
						p,
						mini,
						Images::CornersMaskRef(mask),
						frame,
						_cornersCache);
				} else {
					FillSpoilerRect(p, mini, frame);
				}
			}
		}
		rect.setLeft(rect.x() + w);
	}
	if (!_imagesCache.empty()) {
		rect.setLeft(rect.x() + st::dialogsMiniPreviewRight);
	}
	// Style of _textCache.
	static const auto ellipsisWidth = st::dialogsTextStyle.font->width(
		kQEllipsis);
	if (rect.width() > ellipsisWidth) {
		_textCache.draw(p, {
			.position = rect.topLeft(),
			.availableWidth = rect.width(),
			.palette = palette,
			.spoiler = Text::DefaultSpoilerCache(),
			.now = context.now,
			.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
			.pausedSpoiler = pausedSpoiler,
			.elisionHeight = rect.height(),
		});
		rect.setLeft(rect.x() + _textCache.maxWidth());
	}
	if (jump1) {
		const auto position = st::forumDialogJumpArrowPosition
			+ QPoint((rect.width() > 0) ? rect.x() : finalRight, rect.y());
		(context.selected
			? st::forumDialogJumpArrowOver
			: st::forumDialogJumpArrow).paint(p, position, context.width);
	}
}

void MessageView::paintJumpToLast(
		QPainter &p,
		const QRect &rect,
		const PaintContext &context,
		int width1) const {
	if (!context.topicJumpCache) {
		_topics->clearTopicJumpGeometry();
		return;
	}
	const auto width2 = countWidth() + st::forumDialogJumpArrowSkip;
	const auto geometry = FillJumpToLastBg(p, {
		.st = context.st,
		.corners = (context.selected
			? &context.topicJumpCache->over
			: &context.topicJumpCache->corners),
		.geometry = rect,
		.bg = (context.selected
			? st::dialogsRippleBg
			: st::dialogsBgOver),
		.width1 = width1,
		.width2 = width2,
	});
	if (context.topicJumpSelected) {
		p.setOpacity(0.1);
		FillJumpToLastPrepared(p, {
			.st = context.st,
			.corners = &context.topicJumpCache->selected,
			.bg = st::dialogsTextFg,
			.prepared = geometry,
		});
		p.setOpacity(1.);
	}
	if (!_topics->changeTopicJumpGeometry(geometry)) {
		auto color = st::dialogsTextFg->c;
		color.setAlpha(color.alpha() / 10);
		if (color.alpha() > 0) {
			_topics->paintRipple(p, 0, 0, context.width, &color);
		}
	}
}

HistoryView::ItemPreview PreviewWithSender(
		HistoryView::ItemPreview &&preview,
		const QString &sender,
		TextWithEntities topic) {
	const auto wrappedSender = st::wrap_rtl(sender);
	auto senderWithOffset = topic.empty()
		? TextWithTagOffset<lt_from>::FromString(wrappedSender)
		: tr::lng_dialogs_text_from_in_topic(
			tr::now,
			lt_from,
			{ wrappedSender },
			lt_topic,
			std::move(topic),
			TextWithTagOffset<lt_from>::FromString);
	auto wrappedWithOffset = tr::lng_dialogs_text_from_wrapped(
		tr::now,
		lt_from,
		std::move(senderWithOffset.text),
		TextWithTagOffset<lt_from>::FromString);
	const auto wrappedSize = wrappedWithOffset.text.text.size();
	auto fullWithOffset = tr::lng_dialogs_text_with_from(
		tr::now,
		lt_from_part,
		Ui::Text::Colorized(std::move(wrappedWithOffset.text)),
		lt_message,
		std::move(preview.text),
		TextWithTagOffset<lt_from_part>::FromString);
	preview.text = std::move(fullWithOffset.text);
	preview.arrowInTextPosition = (fullWithOffset.offset < 0
		|| wrappedWithOffset.offset < 0
		|| senderWithOffset.offset < 0)
		? -1
		: (fullWithOffset.offset
			+ wrappedWithOffset.offset
			+ senderWithOffset.offset
			+ sender.size());
	preview.imagesInTextPosition = (fullWithOffset.offset < 0)
		? 0
		: (fullWithOffset.offset + wrappedSize);
	return std::move(preview);
}

} // namespace Dialogs::Ui
