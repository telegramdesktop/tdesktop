/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_plain_lines.h"

#include "data/data_peer.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_message.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/animation_value.h"
#include "ui/text/custom_emoji_instance.h"
#include "ui/text/text_utilities.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/item_text_options.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

#include <QtGui/QPainterPath>

namespace HistoryView {
namespace {

constexpr auto kForwardColorIndex = uint8(5);
constexpr auto kNameWidthShare = 0.3;
constexpr auto kTextDateColorShare = 0.25;
constexpr auto kCurveOpacityDark = 0.45;
constexpr auto kCurveOpacityLight = 0.4;
constexpr auto kPressOpacityDark = 0.16;
constexpr auto kPressOpacityLight = 0.11;

[[nodiscard]] TextWithEntities PlainForwardText(
		not_null<const HistoryMessageForwarded*> forwarded) {
	auto result = forwarded->originalSender
		? forwarded->phrase(
			nullptr,
			Ui::Text::SingleCustomEmoji(u"userpic"_q))
		: forwarded->phrase(nullptr);
	auto &entities = result.entities;
	const auto source = ranges::find(
		entities,
		EntityType::CustomUrl,
		&EntityInText::type);
	if (source == entities.end()) {
		return result;
	}
	const auto from = source->offset();
	const auto till = from + source->length();
	const auto size = int(result.text.size());
	entities.erase(source);
	if (from > 0) {
		entities.push_front({ EntityType::Semibold, 0, from });
	}
	if (till < size) {
		entities.push_back({ EntityType::Semibold, till, size - till });
	}
	return result;
}

[[nodiscard]] int PlainNameSkip(const Reply::PlainLayout &layout) {
	return layout.nameWidth
		? (layout.nameWidth + st::plainLineNameSkip)
		: 0;
}

[[nodiscard]] Ui::Text::GeometryDescriptor PlainTextGeometry(
		const Reply::PlainLayout &layout,
		bool *outElided = nullptr) {
	const auto skip = PlainNameSkip(layout);
	const auto first = layout.firstWidth;
	const auto second = layout.secondWidth;
	return { .layout = [=](int line) {
		return Ui::Text::LineGeometry{
			.left = line ? 0 : skip,
			.width = line ? second : first,
			.elided = line || !second,
		};
	}, .outElided = outElided };
}

void PaintPressed(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect rect,
		QColor color) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(anim::with_alpha(
		color,
		context.st->dark() ? kPressOpacityDark : kPressOpacityLight));
	p.drawRoundedRect(
		rect + st::plainLinePressPadding,
		st::plainLinePressRadius,
		st::plainLinePressRadius);
}

void PaintCurve(
		QPainter &p,
		const Ui::ChatPaintContext &context,
		QRect userpic,
		QPoint reply,
		QColor color) {
	const auto x = userpic.x() + userpic.width() / 2.;
	const auto y = reply.y() + st::plainLineStyle.lineHeight / 2.;
	const auto top = style::ConvertScaleExact(st::plainCurveTop);
	const auto start = userpic.y() - top;
	const auto radius = std::min(
		style::ConvertScaleExact(st::plainCurveRadius),
		start - y);
	auto path = QPainterPath(QPointF(x, start));
	path.lineTo(x, y + radius);
	path.quadTo(x, y, x + radius, y);
	path.lineTo(reply.x() - st::plainCurveRight, y);

	auto pen = QPen(anim::with_alpha(
		color,
		context.st->dark() ? kCurveOpacityDark : kCurveOpacityLight));
	pen.setWidthF(style::ConvertScaleExact(st::plainCurveStroke));
	pen.setCapStyle(Qt::RoundCap);

	p.save();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawPath(path);
	}
	p.restore();
}

} // namespace

Reply::PlainLayout Reply::layoutPlain(
		int top,
		int column,
		int iconSkip,
		int secondLimit) const {
	const auto named = !_name.isEmpty();
	const auto natural = _text.maxWidth();
	auto result = PlainLayout{ .iconSkip = iconSkip };
	if (named) {
		result.nameWidth = std::max(
			std::min(_name.maxWidth(), int(column * kNameWidthShare)),
			1);
	}
	const auto skip = PlainNameSkip(result);
	const auto available = column - iconSkip - skip;
	result.firstWidth = std::max(
		std::min({ natural, available, named ? available : (column / 2) }),
		1);
	if (named && natural > result.firstWidth) {
		result.secondWidth = std::max(secondLimit - iconSkip, 1);
	}

	auto elided = false;
	const auto size = _text.countDimensions(
		PlainTextGeometry(result, &elided));
	const auto rtl = ranges::any_of(
		_text.countLinesGeometry(natural),
		&Ui::Text::LineLayoutInfo::rtl);
	const auto first = skip + result.firstWidth;
	const auto last = result.secondWidth ? result.secondWidth : first;
	const auto width = std::max({
		result.nameWidth,
		size.width,
		rtl ? first : 0,
		(rtl || elided) ? last : 0,
	});
	result.rect = QRect(
		0,
		top,
		std::min(iconSkip + width, column),
		std::max(size.height, st::plainLineStyle.lineHeight));
	return result;
}

void Reply::paintPlain(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context,
		QPoint origin,
		const PlainLayout &layout,
		bool pressed) const {
	const auto grey = context.messageStyle()->msgDateFg->c;
	const auto color = _colorPeer
		? FromNameFg(
			context,
			_colorPeer->colorIndex(),
			_colorPeer->colorCollectible())
		: _hiddenSenderColorIndexPlusOne
		? FromNameFg(context, _hiddenSenderColorIndexPlusOne - 1, nullptr)
		: grey;
	const auto rect = layout.rect.translated(origin);
	if (pressed) {
		PaintPressed(p, context, rect, color);
	}
	if (layout.iconSkip) {
		st::plainLineReplyIcon.paint(
			p,
			rect.topLeft() - QPoint(st::plainLineIconLeft, 0),
			view->width(),
			color);
	} else {
		PaintCurve(
			p,
			context,
			view->plainUserpicGeometry(),
			rect.topLeft(),
			color);
	}
	const auto position = rect.topLeft() + QPoint(layout.iconSkip, 0);
	if (layout.nameWidth) {
		p.setPen(color);
		_name.draw(p, {
			.position = position,
			.availableWidth = layout.nameWidth,
			.elisionLines = 1,
		});
	}
	p.setPen(anim::color(color, grey, kTextDateColorShare));
	view->prepareCustomEmojiPaint(_text);
	_text.draw(p, {
		.position = position,
		.geometry = PlainTextGeometry(layout),
		.palette = context.textPalette,
		.spoiler = Ui::Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
		.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
	});
}

int Element::plainLinesHeight() const {
	const auto lines = (bubbleless() && !isHidden())
		? Get<PlainLines>()
		: nullptr;
	return lines
		? std::max(
			rect::bottom(lines->forwardRect),
			rect::bottom(lines->reply.rect))
		: 0;
}

void Message::refreshPlainLines() {
	const auto plain = bubbleless() && !isHidden();
	const auto forwarded = (plain
		&& data()->displayForwardedFrom()
		&& !Has<PsaTooltipState>())
		? data()->Get<HistoryMessageForwarded>()
		: nullptr;
	if (!forwarded && (!plain || !Has<Reply>())) {
		RemoveComponents(PlainLines::Bit());
		return;
	}
	AddComponents(PlainLines::Bit());
	const auto lines = Get<PlainLines>();
	*lines = PlainLines();
	if (!forwarded) {
		return;
	}
	const auto peer = forwarded->originalSender;
	auto factory = [=](
			QStringView data,
			const Ui::Text::MarkedContext &context)
	-> std::unique_ptr<Ui::Text::CustomEmoji> {
		return std::make_unique<Ui::CustomEmoji::DynamicImageEmoji>(
			data.toString(),
			Ui::MakeUserpicThumbnail(peer),
			context.repaint,
			st::plainLineUserpicPadding,
			st::plainLineUserpicSize);
	};
	lines->forward.setMarkedText(
		st::plainLineStyle,
		PlainForwardText(forwarded),
		Ui::ItemTextServiceOptions(),
		{
			.repaint = [=] { customEmojiRepaint(); },
			.customEmojiFactory = std::move(factory),
		});
	lines->forwardLink = forwarded->sourceLink();
}

void Message::layoutPlainLines(int newWidth, int contentWidth) {
	const auto lines = Get<PlainLines>();
	if (!lines) {
		return;
	}
	const auto height = st::plainLineStyle.lineHeight;
	const auto forward = !lines->forward.isEmpty();
	const auto forwardWidth = st::plainLineIconSkip
		+ lines->forward.maxWidth();
	lines->forwardHit = false;
	lines->forwardRect = forward
		? QRect(0, 0, std::min(contentWidth, forwardWidth), height)
		: QRect();

	const auto reply = Get<Reply>();
	const auto curve = hasPlainNameLine() && hasFromPhoto();
	const auto secondLimit = newWidth
		- bubblelessColumnLeft()
		- st::plainLineSecondRight;
	lines->reply = reply
		? reply->layoutPlain(
			forward ? (height + st::plainLineSkip) : 0,
			contentWidth,
			curve ? 0 : st::plainLineIconSkip,
			std::min(contentWidth, secondLimit))
		: Reply::PlainLayout();
}

void Message::paintPlainLines(
		QPainter &p,
		const PaintContext &context) const {
	if (!plainLinesHeight()) {
		return;
	}
	const auto lines = Get<PlainLines>();
	const auto origin = plainHeaderGeometry().topLeft();
	const auto pressed = [&](const ClickHandlerPtr &link) {
		return (PressedLink() == this) && ClickHandler::showAsPressed(link);
	};
	if (!lines->forwardRect.isEmpty()) {
		const auto rect = lines->forwardRect.translated(origin);
		const auto color = FromNameFg(context, kForwardColorIndex, nullptr);
		if (lines->forwardHit && pressed(lines->forwardLink)) {
			PaintPressed(p, context, rect, color);
		}
		st::historyReplyForward.icon.paint(
			p,
			rect.topLeft() - QPoint(st::plainLineIconLeft, 0),
			width(),
			color);
		p.setPen(color);
		prepareCustomEmojiPaint(lines->forward);
		lines->forward.draw(p, {
			.position = rect.topLeft() + QPoint(st::plainLineIconSkip, 0),
			.availableWidth = rect.width() - st::plainLineIconSkip,
			.now = context.now,
			.elisionLines = 1,
		});
	}
	if (!lines->reply.rect.isEmpty()) {
		const auto reply = Get<Reply>();
		reply->paintPlain(
			p,
			this,
			context,
			origin,
			lines->reply,
			pressed(reply->link()));
	}
}

bool Message::getStatePlainLines(
		QPoint point,
		StateRequest request,
		not_null<TextState*> outResult) const {
	const auto header = plainHeaderGeometry();
	const auto height = plainLinesHeight();
	const auto local = point - header.topLeft();
	if (!height
		|| !header.contains(point)
		|| (hasPlainNameLine() && local.y() >= height)) {
		return false;
	}
	const auto lines = Get<PlainLines>();
	if (lines->reply.rect.contains(local)) {
		outResult->link = Get<Reply>()->link();
	} else if (const auto forwarded = lines->forwardRect.contains(local)
		? data()->Get<HistoryMessageForwarded>()
		: nullptr) {
		using Flag = Ui::Text::StateRequest::Flag;
		if (request.flags & Flag::LookupLink) {
			outResult->link = lines->forwardLink;
			lines->forwardHit = true;
			const auto tooltip = Get<HiddenSenderTooltip>();
			if (tooltip && !forwarded->originalSender) {
				tooltip->linkRect = lines->forwardRect.translated(
					header.topLeft());
				tooltip->cachedWidth = -1;
			}
		}
		const auto available = lines->forwardRect.width()
			- st::plainLineIconSkip;
		if (available < lines->forward.maxWidth()) {
			outResult->customTooltip = true;
			if (request.flags & Flag::LookupCustomTooltip) {
				outResult->customTooltipText = forwarded->phrase(
					nullptr).text;
			}
		}
	}
	return true;
}

} // namespace HistoryView
