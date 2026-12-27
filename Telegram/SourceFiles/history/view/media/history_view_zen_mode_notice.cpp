/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_zen_mode_notice.h"

#include "data/data_document.h"
#include "data/data_media_types.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "ui/chat/chat_style.h"
#include "ui/painter.h"

#include "styles/style_chat.h"
#include "styles/style_menu_icons.h"

namespace HistoryView {
namespace {

struct Label {
	const style::icon *icon = nullptr;
	QString text;
};

[[nodiscard]] Label LabelFor(not_null<const Data::Media*> media) {
	if (media->storyId()) {
		return {
			&st::menuIconStoriesSavedSection,
			tr::lng_in_dlg_story(tr::now),
		};
	} else if (const auto invoice = media->invoice()) {
		return (invoice->extendedMedia.size() > 1)
			? Label{ &st::menuIconPhoto, tr::lng_in_dlg_album(tr::now) }
			: LabelFor(invoice->extendedMedia.front().get());
	}
	const auto document = media->document();
	if (!document) {
		return { &st::menuIconPhoto, tr::lng_in_dlg_photo(tr::now) };
	} else if (document->sticker()) {
		return {
			&st::menuIconStickers,
			media->notificationText().text,
		};
	} else if (document->isVideoMessage()) {
		return {
			&st::menuIconStartStream,
			tr::lng_in_dlg_video_message(tr::now),
		};
	} else if (document->isVideoFile()) {
		return { &st::menuIconStartStream, tr::lng_in_dlg_video(tr::now) };
	}
	return { &st::menuIconGif, u"GIF"_q };
}

[[nodiscard]] Label LabelFor(const HistoryItemsList &items) {
	return items.empty()
		? Label{ &st::menuIconEmoji, tr::lng_zen_mode_emoji(tr::now) }
		: (items.size() > 1)
		? Label{ &st::menuIconPhoto, tr::lng_in_dlg_album(tr::now) }
		: LabelFor(items.front()->media());
}

[[nodiscard]] ClickHandlerPtr MakeRevealHandler(not_null<Element*> view) {
	const auto weak = base::make_weak(view);
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		if (context.button != Qt::LeftButton) {
			return;
		}
		// The notice is destroyed, so wait for the click to be processed.
		crl::on_main(weak, [=] {
			weak->setZenModeRevealed(true);
		});
	});
}

} // namespace

ZenModeNotice::ZenModeNotice(not_null<Element*> parent)
: ZenModeNotice(parent, HistoryItemsList()) {
}

ZenModeNotice::ZenModeNotice(
	not_null<Element*> parent,
	HistoryItemsList items)
: Media(parent)
, _items(std::move(items))
, _link(MakeRevealHandler(parent)) {
	auto label = LabelFor(_items);
	_icon = label.icon;
	_text = std::move(label.text);
	_textWidth = st::semiboldFont->width(_text);
}

int ZenModeNotice::contentTop() const {
	return isBubbleTop() ? st::msgPadding.top() : 0;
}

QSize ZenModeNotice::countOptimalSize() {
	const auto bottom = isBubbleBottom();
	const auto width = st::msgPadding.left()
		+ _icon->width()
		+ st::zenModeNoticeSkip
		+ _textWidth
		+ (bottom ? _parent->skipBlockWidth() : 0)
		+ st::msgPadding.right();
	const auto height = contentTop()
		+ _icon->height()
		+ (bottom ? st::msgPadding.bottom() : 0);
	return { width, height };
}

QSize ZenModeNotice::countCurrentSize(int newWidth) {
	return { std::min(newWidth, maxWidth()), minHeight() };
}

void ZenModeNotice::draw(QPainter &p, const PaintContext &context) const {
	const auto stm = context.messageStyle();
	const auto &color = stm->msgServiceFg;
	const auto top = contentTop();
	auto left = st::msgPadding.left();
	_icon->paint(p, left, top, width(), color->c);
	left += _icon->width() + st::zenModeNoticeSkip;

	const auto &font = ClickHandler::showAsActive(_link)
		? st::semiboldFont->underline()
		: st::semiboldFont;
	const auto available = width() - left - st::msgPadding.right();
	p.setFont(font);
	p.setPen(color);
	Ui::DrawTextLeft(
		p,
		left,
		top + (_icon->height() - font->height) / 2,
		width(),
		((_textWidth > available) ? font->elided(_text, available) : _text));
}

TextState ZenModeNotice::textState(
		QPoint point,
		StateRequest request) const {
	auto result = TextState(_parent);
	const auto left = st::msgPadding.left();
	const auto area = QRect(
		left,
		contentTop(),
		_icon->width() + st::zenModeNoticeSkip + _textWidth,
		_icon->height());
	if (area.contains(point)) {
		result.link = _link;
	}
	return result;
}

HistoryItem *ZenModeNotice::itemForText() const {
	if (_items.size() < 2) {
		return Media::itemForText();
	}
	auto result = (HistoryItem*)nullptr;
	for (const auto &item : _items) {
		if (!item->emptyText()) {
			if (result) {
				return nullptr;
			}
			result = item;
		}
	}
	return result;
}

bool ZenModeNotice::hideMessageText() const {
	return _items.empty();
}

bool ZenModeNotice::toggleSelectionByHandlerClick(
		const ClickHandlerPtr &p) const {
	return true;
}

bool ZenModeNotice::dragItemByHandler(const ClickHandlerPtr &p) const {
	return true;
}

bool ZenModeNotice::needsBubble() const {
	return true;
}

bool ZenModeNotice::customInfoLayout() const {
	return false;
}

} // namespace HistoryView
