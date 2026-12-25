/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_plain_lines.h"

#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_message.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/animation_value.h"
#include "ui/text/custom_emoji_instance.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/text/text_utilities.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/empty_userpic.h"
#include "ui/item_text_options.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

#include <QtGui/QPainterPath>

namespace HistoryView {
namespace {

constexpr auto kForwardColorIndex = uint8(5);
constexpr auto kCurveOpacity = 0.35;
constexpr auto kCurveTurnShare = 0.75;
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

[[nodiscard]] Ui::Text::GeometryDescriptor PlainTextGeometry(
		const Reply::PlainLayout &layout,
		bool *outElided = nullptr) {
	const auto skip = layout.firstLeft;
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
		QRect userpic,
		QPoint reply,
		QColor color) {
	const auto x = userpic.x() + userpic.width() / 2.;
	const auto y = reply.y() + st::plainLineStyle.lineHeight / 2.;
	const auto top = style::ConvertScaleExact(st::plainCurveTop);
	const auto start = userpic.y() - top;
	const auto radius = std::min(
		style::ConvertScaleExact(st::plainCurveRadius),
		(start - y) * kCurveTurnShare);
	auto path = QPainterPath(QPointF(x, start));
	path.lineTo(x, y + radius);
	path.quadTo(x, y, x + radius, y);
	path.lineTo(reply.x() - st::plainCurveRight, y);

	auto pen = QPen(anim::with_alpha(color, kCurveOpacity));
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

void Reply::updatePlainAuthor(
		not_null<Element*> view,
		not_null<HistoryMessageReply*> data) {
	const auto &fields = data->fields();
	const auto from = sender(view, data);
	auto peer = from;
	auto name = senderName(view, data, false);
	if (name.isEmpty()
		&& fields.externalPeerId
		&& !fields.storyId
		&& data->displayAsExternal(view->data())) {
		peer = view->history()->owner().peer(fields.externalPeerId);
		name = senderName(peer, false);
	}
	if (const auto watched = from ? from : peer) {
		_nameVersion = watched->nameVersion();
	}
	const auto message = data->resolvedMessage.get();
	const auto hidden = message
		? message->originalHiddenSenderInfo()
		: nullptr;
	const auto colorIndex = peer
		? peer->colorIndex()
		: hidden
		? hidden->colorIndex
		: Data::DecideColorIndex(Data::FakePeerIdForJustName(name));
	_colorPeer = peer;
	_hiddenSenderColorIndexPlusOne = (peer || name.isEmpty())
		? 0
		: (colorIndex + 1);
	if (name.isEmpty()) {
		_name.clear();
		return;
	}
	auto factory = [=](
			QStringView entity,
			const Ui::Text::MarkedContext &context)
	-> std::unique_ptr<Ui::Text::CustomEmoji> {
		const auto size = st::plainReplyUserpicSize;
		if (peer) {
			return std::make_unique<Ui::CustomEmoji::DynamicImageEmoji>(
				entity.toString(),
				Ui::MakeUserpicThumbnail(peer),
				context.repaint,
				st::plainReplyUserpicPadding,
				size);
		}
		return std::make_unique<Ui::Text::PaletteDependentCustomEmoji>(
			[=] {
				const auto colors = Ui::EmptyUserpic::UserpicColor(colorIndex);
				return Ui::EmptyUserpic(colors, name).generate(size).toImage();
			},
			entity.toString(),
			st::plainReplyUserpicPadding);
	};
	auto options = Ui::NameTextOptions();
	options.dir = Qt::LeftToRight;
	_name.setMarkedText(
		st::plainLineNameStyle,
		Ui::Text::SingleCustomEmoji(u"userpic"_q).append(name),
		options,
		{
			.repaint = [=] { view->customEmojiRepaint(); },
			.customEmojiFactory = std::move(factory),
		});
}

Reply::PlainLayout Reply::layoutPlain(
		int column,
		int iconSkip,
		int secondLimit) const {
	const auto natural = _text.maxWidth();
	const auto available = column - iconSkip;
	const auto pictureSkip = st::plainReplyUserpicPadding.right();
	auto result = PlainLayout{
		.iconSkip = iconSkip,
		.firstLeft = _hasPreview
			? (st::plainReplyPreviewSize + pictureSkip)
			: 0,
	};
	if (!_name.isEmpty()) {
		const auto skip = result.firstLeft
			+ (_plainIcon ? st::plainReplyIconSkip : st::plainLineNameSkip);
		const auto limit = std::max(
			available / 2,
			available - skip - natural);
		result.nameWidth = std::max(std::min(_name.maxWidth(), limit), 1);
		result.firstLeft = result.nameWidth + skip;
	}
	result.firstWidth = std::max(
		std::min(natural, available - result.firstLeft),
		1);
	if (natural > result.firstWidth) {
		result.secondWidth = std::max(secondLimit - iconSkip, 1);
	}

	auto elided = false;
	const auto size = _text.countDimensions(
		PlainTextGeometry(result, &elided));
	const auto rtl = ranges::any_of(
		_text.countLinesGeometry(natural),
		&Ui::Text::LineLayoutInfo::rtl);
	const auto first = result.firstLeft + result.firstWidth;
	const auto last = result.secondWidth ? result.secondWidth : first;
	const auto width = std::max({
		_hasPreview ? (result.firstLeft - pictureSkip) : result.nameWidth,
		size.width,
		rtl ? first : 0,
		(rtl || elided) ? last : 0,
	});
	result.rect = QRect(
		0,
		0,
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
			grey);
	} else {
		PaintCurve(
			p,
			view->plainUserpicGeometry(),
			rect.topLeft(),
			grey);
	}
	const auto position = rect.topLeft() + QPoint(layout.iconSkip, 0);
	if (layout.nameWidth) {
		p.setPen(color);
		view->prepareCustomEmojiPaint(_name);
		_name.draw(p, {
			.position = position,
			.availableWidth = layout.nameWidth,
			.elisionLines = 1,
		});
	}
	if (_hasPreview) {
		const auto size = st::plainReplyPreviewSize;
		const auto left = layout.firstLeft
			- st::plainReplyUserpicPadding.right()
			- size;
		const auto top = (st::plainLineStyle.lineHeight - size) / 2;
		paintPreview(
			p,
			view,
			context,
			QRect(position + QPoint(left, top), QSize(size, size)));
	}
	p.setPen(grey);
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

int Element::plainReplyHeight() const {
	const auto lines = Get<PlainLines>();
	return (lines && !lines->reply.rect.isEmpty())
		? (rect::bottom(lines->reply.rect) + st::plainReplySkip)
		: 0;
}

int Element::plainLinesHeight() const {
	const auto lines = (bubbleless() && !isHidden())
		? Get<PlainLines>()
		: nullptr;
	return lines
		? (plainReplyHeight() + lines->forwardRect.height())
		: 0;
}

bool Message::hasPlainReply() const {
	return !_hideReply
		&& data()->Has<HistoryMessageReply>()
		&& computeBubbleless();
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
	const auto reply = Get<Reply>();
	const auto secondLimit = newWidth
		- bubblelessColumnLeft()
		- st::plainLineSecondRight;
	lines->reply = reply
		? reply->layoutPlain(
			contentWidth,
			hasFromPhoto() ? 0 : st::plainLineIconSkip,
			std::min(contentWidth, secondLimit))
		: Reply::PlainLayout();

	const auto name = hasPlainNameLine() ? st::msgNameFont->height : 0;
	const auto forwardWidth = st::plainLineIconSkip
		+ lines->forward.maxWidth();
	lines->forwardHit = false;
	lines->forwardRect = lines->forward.isEmpty()
		? QRect()
		: QRect(
			0,
			plainReplyHeight() + name,
			std::min(contentWidth, forwardWidth),
			st::plainLineStyle.lineHeight);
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
	const auto local = point - header.topLeft();
	const auto nameTop = plainReplyHeight();
	const auto nameBottom = nameTop
		+ (hasPlainNameLine() ? st::msgNameFont->height : 0);
	if (!plainLinesHeight()
		|| !header.contains(point)
		|| (local.y() >= nameTop && local.y() < nameBottom)) {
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
