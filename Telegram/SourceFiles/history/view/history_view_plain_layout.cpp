/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_name_line.h"

#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/view/media/history_view_media.h"
#include "history/view/history_view_view_button.h"
#include "iv/markdown/iv_markdown_article.h"
#include "lang/lang_keys.h"
#include "ui/rect.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_chat_style.h"

#include <QtGui/QPainter>

namespace HistoryView {

bool Element::bubbleless() const {
	return _flags & Flag::Bubbleless;
}

bool Element::setBubbleless(bool bubbleless) {
	if (this->bubbleless() == bubbleless) {
		return false;
	} else if (bubbleless) {
		_flags |= Flag::Bubbleless;
	} else {
		_flags &= ~Flag::Bubbleless;
	}
	return true;
}

const style::margins &Element::bubblePadding() const {
	return bubbleless() ? st::msgBubblelessPadding : st::msgPadding;
}

bool Element::hasPlainNameLine() const {
	return bubbleless() && !isHidden() && !isAttachedToPrevious();
}

QRect Element::plainUserpicGeometry() const {
	const auto top = marginTop() + plainReplyHeight();
	if (hasFromPhoto()) {
		return QRect(
			st::historyPhotoLeft,
			top,
			st::msgPhotoSize,
			st::msgPhotoSize);
	}
	const auto size = st::nameLineUserpicSize;
	return QRect(
		countGeometry().x(),
		top + (st::msgNameFont->height - size) / 2,
		size,
		size);
}

bool Message::computeBubbleless() const {
	const auto item = data();
	return delegate()->elementBubblelessIncoming()
		&& !hasOutLayout()
		&& !item->isEmpty()
		&& !item->isFakeAboutView()
		&& !item->isSponsored()
		&& !logEntryOriginal();
}

int Message::bubblelessSkipTop() const {
	const auto item = data();
	return (isAttachedToPrevious()
		? st::msgMarginTopAttached
		: st::msgBubblelessSkip)
		+ st::mediaInBubbleSkip
		+ (item->isPost()
			? st::msgBubblelessPostSkip
			: IsPrivateBotChat(item->history()->peer)
			? st::msgBubblelessBotSkip
			: 0);
}

int Message::bubblelessSkipBottom() const {
	return st::mediaInBubbleSkip
		+ (isAttachedToNext()
			? st::msgMargin.bottom()
			: st::msgBubblelessSkip);
}

QRect Message::bubblelessRowRect() const {
	const auto top = marginTop() - bubblelessSkipTop();
	const auto bottom = height() - marginBottom() + bubblelessSkipBottom();
	return QRect(0, top, width(), bottom - top);
}

QRect Message::bubblelessContentRect() const {
	const auto media = this->media();
	const auto column = bubblelessColumnWidth(width());
	const auto bareMedia = media && media->isDisplayed() && !drawBubble();
	const auto top = marginTop() + plainHeaderHeight();
	return QRect(
		bubblelessColumnLeft(),
		top,
		bareMedia ? std::min(column, media->width()) : column,
		height() - top - marginBottom());
}

QRect Message::servicePreMessageRect(QRect content) const {
	if (!bubbleless() || isHidden()) {
		return content;
	}
	const auto row = bubblelessRowRect();
	return QRect(
		content.x(),
		row.y() + st::msgMargin.top(),
		content.width(),
		row.height() - st::msgMargin.top());
}

int Message::plainHeaderHeight() const {
	const auto lines = plainLinesHeight();
	const auto name = hasPlainNameLine() ? st::msgNameFont->height : 0;
	if (!lines && !name) {
		return 0;
	}
	const auto mediaOnTop = [&] {
		const auto media = this->media();
		const auto mediaDisplayed = media && media->isDisplayed();
		if (!drawBubble()) {
			return mediaDisplayed;
		} else if (mediaDisplayed && media->isBubbleTop()) {
			return true;
		}
		using Block = Iv::Markdown::MarkdownArticleEdgeBlock;
		const auto rich = hasVisibleText() ? richpage() : nullptr;
		return rich
			&& rich->article.bubbleEdges().top
			&& (rich->article.edgeBlocks().top == Block::VisualMedia);
	}();
	return lines + name + (mediaOnTop ? st::mediaInBubbleSkip : 0);
}

int Message::bubblelessColumnLeft() const {
	return st::msgMargin.left() + (hasFromPhoto() ? st::msgPhotoSkip : 0);
}

int Message::bubblelessColumnWidth(int width) const {
	const auto column = hasFromPhoto();
	const auto narrow = (delegate()->elementChatMode()
		== ElementChatMode::Narrow);
	auto right = column
		? (st::msgMargin.right() - st::msgPhotoSkip)
		: narrow
		? st::msgMargin.left()
		: st::msgMargin.right();
	const auto action = rightActionSize();
	if (action || hasSummarizeButton()) {
		const auto actionWidth = action
			? action->width()
			: st::historyFastShareSize;
		right = std::max({
			right,
			st::msgMargin.right(),
			st::historyFastShareLeft + actionWidth,
		});
	}
	const auto &check = st::msgSelectionCheck;
	right = std::max(
		right,
		check.size + check.width + st::historyScroll.deltax);
	return std::max(width - bubblelessColumnLeft() - right, 1);
}

void Message::resizeBubblelessMedia(int contentWidth) {
	_bubbleWidthLimit = 0x3FFFFFF;
	if (const auto media = this->media(); media && media->isDisplayed()) {
		media->resizeGetHeight(std::min(
			contentWidth,
			std::max(st::msgMaxWidth, media->bubbleWidthLimit())));
	}
}

int Message::roundActionSize() const {
	const auto usual = st::historyFastShareSize;
	return bubbleless()
		? std::clamp(bubblelessRowRect().height(), 0, usual)
		: usual;
}

int Message::plainActionTop(QRect content, int height) const {
	const auto row = bubblelessRowRect();
	const auto skip = std::min(
		(content.height() - height) / 2,
		st::historyFastShareBottom);
	return std::clamp(
		rect::bottom(content) - skip - height,
		row.y(),
		std::max(rect::bottom(row) - height, row.y()));
}

int Message::plainReplyCenter() const {
	const auto gap = bubblelessSkipTop() + (isAttachedToPrevious()
		? (st::mediaInBubbleSkip + st::msgMargin.bottom())
		: 0);
	return QRect(0, marginTop() - gap, width(), gap).center().y();
}

void Message::fitPlainSelectionCheck(QPainter &p, QRect check) const {
	const auto row = bubblelessRowRect();
	const auto left = bubblelessColumnLeft() + bubblelessColumnWidth(width());
	const auto free = width() - left - st::historyScroll.deltax;
	const auto full = check.width() + st::msgSelectionCheck.width;
	const auto scale = std::clamp(free / float64(full), 0., 1.);
	const auto top = row.y() + (row.height() - check.height()) / 2;
	const auto center = QRectF(check).center();
	p.translate(
		std::max(center.x(), left + scale * full / 2.),
		center.y() + std::max(top - check.y(), 0));
	p.scale(scale, scale);
	p.translate(-center);
}

int Message::bubblelessHeaderWidth(int available, int maxWidth) const {
	return bubbleless() ? std::min(available, maxWidth) : available;
}

int Message::bubblelessKeyboardWidth(int contentWidth) const {
	const auto keyboard = inlineReplyKeyboard();
	return (bubbleless() && keyboard)
		? std::min(
			contentWidth,
			std::max(st::msgMaxWidth, keyboard->naturalWidth()))
		: contentWidth;
}

int Message::layoutInlineKeyboard(
		not_null<ReplyKeyboard*> keyboard,
		int contentWidth) const {
	const auto width = bubblelessKeyboardWidth(contentWidth);
	if (bubbleless() && keyboard->width() != width) {
		keyboard->resize(width, keyboard->naturalHeight());
	}
	return width;
}

QRect Message::mediaEffectRect(QRect bubble) const {
	const auto media = this->media();
	return (bubbleless() && media)
		? QRect(
			bubble.topLeft(),
			QSize(std::min(bubble.width(), media->width()), bubble.height()))
		: bubble;
}

QRect Message::viewButtonRect(QRect area) const {
	auto result = _viewButton->countRect(area);
	if (bubbleless()) {
		result.setWidth(std::min(result.width(), st::msgMaxWidth));
	}
	return result;
}

bool Message::mediaEndsContent() const {
	const auto media = this->media();
	return media
		&& media->isDisplayed()
		&& (!_invertMedia || !hasVisibleText());
}

int Message::reactionsSkip() const {
	if (!bubbleless()) {
		return st::mediaInBubbleSkip;
	}
	using Block = Iv::Markdown::MarkdownArticleEdgeBlock;
	const auto rich = richpage();
	const auto afterMedia = mediaEndsContent()
		|| factcheckBlock()
		|| (rich && (rich->article.edgeBlocks().bottom == Block::VisualMedia));
	return afterMedia
		? st::msgBubblelessMediaReactionsSkip
		: st::msgBubblelessReactionsSkip;
}

int Message::keyboardSkip() const {
	return (bubbleless() ? st::mediaInBubbleSkip : 0)
		+ st::msgBotKbButton.margin;
}

int Message::plainFooterHeight() const {
	return (bubbleless() && hasCommentsButton())
		? (st::mediaInBubbleSkip + st::historyCommentsButtonHeight)
		: 0;
}

QRect Message::plainCommentsGeometry() const {
	const auto g = countGeometry();
	const auto views = data()->Get<HistoryMessageViews>();
	const auto limit = HistoryMessageViews::kMaxRecentRepliers;
	const auto count = views
		? std::min(int(views->recentRepliers.size()), limit)
		: 0;
	const auto single = st::historyCommentsUserpics.size;
	const auto shift = st::historyCommentsUserpics.shift;
	const auto width = (count
		? (single + (count - 1) * (single - shift))
		: st::historyCommentsIn.width())
		+ st::historyCommentsSkipText
		+ (views
			? views->replies.textWidth
			: st::semiboldFont->width(
				tr::lng_replies_view_original(tr::now)))
		+ ((views && data()->areCommentsUnread())
			? (st::mediaUnreadSkip + st::mediaUnreadSize)
			: 0)
		+ st::historyCommentsSkipRight
		+ st::historyCommentsOpenIn.width();
	return QRect(
		g.x(),
		rect::bottom(g) - st::historyCommentsButtonHeight,
		std::min(width, bubblelessColumnWidth(this->width())),
		st::historyCommentsButtonHeight);
}

Ui::BubbleRounding Message::bubblelessRounding() const {
	using Corner = Ui::BubbleCornerRounding;
	return Ui::BubbleRounding{
		.topLeft = Corner::Large,
		.topRight = Corner::Large,
		.bottomLeft = Corner::Large,
		.bottomRight = Corner::Large,
	};
}

Ui::BubbleRounding Message::countKeyboardRounding() const {
	auto result = countMessageRounding();
	if (!bubbleless()) {
		result.topLeft
			= result.topRight
			= Ui::BubbleCornerRounding::Small;
	}
	return result;
}

} // namespace HistoryView
