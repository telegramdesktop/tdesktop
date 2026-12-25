/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_name_line.h"

#include "boxes/peers/tag_info_box.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/stickers/data_custom_emoji.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_plain_lines.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/ripple_animation.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/unread_badge.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"

namespace HistoryView {
namespace {

constexpr auto kPlayStatusLimit = 2;
constexpr auto kNameLineTagBgOpacity = 0.12;

} // namespace

bool IsPrivateBotChat(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	return user
		&& user->isBot()
		&& !user->isRepliesChat()
		&& !user->isVerifyCodes();
}

DocumentId FromNameVerificationId(PeerData *from) {
	const auto details = from ? from->botVerifyDetails() : nullptr;
	return details ? details->iconId : 0;
}

int FromNameVerificationSkip(DocumentId iconId, int availableWidth) {
	const auto skip = st::emojiSize + st::dialogsChatTypeSkip;
	return (iconId && availableWidth > skip) ? skip : 0;
}

BadgePillGeometry ComputeBadgePillGeometry(
		not_null<const RightBadge*> badge,
		int textMaxWidth) {
	const auto &padding = st::msgTagBadgePadding;
	const auto textWidth = std::min(badge->tag.maxWidth(), textMaxWidth);
	const auto contentWidth = padding.left()
		+ textWidth
		+ padding.right();
	const auto height = padding.top()
		+ st::msgFont->height
		+ padding.bottom();
	return {
		.textWidth = textWidth,
		.width = std::max(contentWidth, height),
		.height = height,
	};
}

void PaintBadgePill(
		QPainter &p,
		not_null<const RightBadge*> badge,
		QRect rect,
		int textWidth,
		QColor color,
		float64 bgOpacity,
		int outerWidth,
		crl::time now) {
	auto bgColor = color;
	bgColor.setAlphaF(bgOpacity);
	p.setPen(Qt::NoPen);
	p.setBrush(bgColor);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.drawRoundedRect(rect, rect.height() / 2., rect.height() / 2.);
	}
	if (badge->ripple) {
		auto rippleColor = color;
		rippleColor.setAlphaF(0.1);
		badge->ripple->paint(
			p,
			rect.x(),
			rect.y(),
			outerWidth,
			&rippleColor);
		if (badge->ripple->empty()) {
			badge->ripple.reset();
		}
	}
	p.setPen(color);
	badge->tag.draw(p, {
		.position = QPoint(
			rect.x() + (rect.width() - textWidth) / 2,
			rect.y() + st::msgTagBadgePadding.top()),
		.availableWidth = textWidth,
		.now = now,
		.elisionLines = 1,
	});
}

void Message::paintFromNameStatus(
		QPainter &p,
		const PaintContext &context,
		PeerData *from,
		QPoint position,
		QColor nameFg) const {
	Expects(_fromNameStatus != nullptr);

	auto color = nameFg;
	color.setAlpha(115);
	const auto id = from ? fromNameStatusId(from) : EmojiStatusId();
	if (_fromNameStatus->id != id) {
		const auto that = const_cast<Message*>(this);
		_fromNameStatus->custom = id
			? MakeWrappedEmoji<Ui::Text::LimitedLoopsEmoji>(
				history()->owner().customEmojiManager().create(
					Data::EmojiStatusCustomId(id),
					[=] { that->customEmojiRepaint(); }),
				kPlayStatusLimit)
			: nullptr;
		if (id && !_fromNameStatus->id) {
			history()->owner().registerHeavyViewPart(that);
		} else if (!id && _fromNameStatus->id) {
			that->checkHeavyPart();
		}
		_fromNameStatus->id = id;
	}
	if (_fromNameStatus->custom) {
		clearCustomEmojiRepaint();
		const auto skip = _fromNameStatus->skip;
		const auto statusContext = Ui::Text::CustomEmoji::Context{
			.textColor = color,
			.now = context.now,
			.position = position + QPoint(-2 * skip, skip),
			.paused = context.paused || On(PowerSaving::kEmojiStatus),
		};
		_fromNameStatus->custom->paintWithRepaint(
			p,
			statusContext,
			delegate()->elementEmojiRepaint(this, p));
	} else if (from && from->isPremium()) {
		st::dialogsPremiumIcon.icon.paint(p, position, width(), color);
	}
}

bool Message::getStateFromNameStatus(
		int x,
		int statusLeft,
		not_null<PeerData*> from,
		not_null<TextState*> outResult) const {
	Expects(_fromNameStatus != nullptr);

	if (!from->isPremium() && !fromNameStatusId(from)) {
		return false;
	}
	const auto custom = (_fromNameStatus->custom != nullptr);
	const auto skip = custom ? (2 * _fromNameStatus->skip) : 0;
	const auto left = statusLeft - skip;
	const auto statusWidth = custom
		? (st::emojiSize - skip)
		: st::dialogsPremiumIcon.icon.width();
	if (x < left || x >= left + statusWidth) {
		return false;
	}
	ensureFromNameStatusLink(from);
	outResult->link = _fromNameStatus->link;
	return true;
}

ClickHandlerPtr Message::badgeTagLink(
		not_null<const RightBadge*> badge) const {
	if (!badge->tagLink) {
		const auto weak = base::make_weak(this);
		badge->tagLink = std::make_shared<LambdaClickHandler>([
			weak
		](ClickContext context) {
			if (const auto controller = ExtractController(context)) {
				if (const auto view = weak.get()) {
					const auto badge = view->Get<RightBadge>();
					if (!badge) {
						return;
					}
					const auto item = view->data();
					const auto peer = item->history()->peer;
					const auto author = item->author();
					controller->uiShow()->show(Box(
						TagInfoBox,
						controller->uiShow(),
						peer,
						author,
						badge->tag.toString(),
						badge->role));
				}
			}
		});
	}
	return badge->tagLink;
}

ClickHandlerPtr Message::badgeBoostsLink(
		not_null<const RightBadge*> badge) const {
	if (!badge->boostsLink) {
		const auto fullId = data()->fullId();
		badge->boostsLink = std::make_shared<LambdaClickHandler>([
			fullId
		](ClickContext context) {
			if (const auto controller = ExtractController(context)) {
				if (const auto item = controller->session().data().message(fullId)) {
					if (const auto channel = item->history()->peer->asChannel()) {
						controller->resolveBoostState(channel);
					}
				}
			}
		});
	}
	return badge->boostsLink;
}

QRect Message::plainHeaderGeometry() const {
	return QRect(
		bubblelessColumnLeft(),
		marginTop(),
		bubblelessColumnWidth(width()),
		plainHeaderHeight());
}

int Message::plainInfoMaxWidth(int width) const {
	const auto userpic = hasFromPhoto()
		? 0
		: (st::nameLineUserpicSize + st::nameLineUserpicSkip);
	return std::max(
		bubblelessColumnWidth(width)
			- userpic
			- st::msgNameFont->width(Ui::kQEllipsis)
			- st::nameLineTimeSkip,
		1);
}

Message::NameLineLayout Message::nameLineLayout() const {
	Expects(hasPlainNameLine());

	const auto item = data();
	const auto header = plainHeaderGeometry();
	const auto top = header.y() + plainReplyHeight();
	const auto height = st::msgNameFont->height;
	auto left = hasFromPhoto()
		? header.x()
		: (rect::right(plainUserpicGeometry()) + st::nameLineUserpicSkip);

	const auto from = displayFrom();
	validateFromNameText(from);
	auto result = NameLineLayout{ .from = from };
	if (from) {
		result.nameText = &_fromName;
	} else if (const auto info = item->displayHiddenSenderInfo()) {
		result.nameText = &info->nameText();
	}
	const auto nameMaxWidth = result.nameText
		? result.nameText->maxWidth()
		: 0;
	const auto nameMinWidth = std::min(
		nameMaxWidth,
		st::msgNameFont->width(Ui::kQEllipsis));

	auto available = rect::right(header)
		- left
		- nameMinWidth
		- st::nameLineTimeSkip
		- _bottomInfo.width();
	const auto take = [&](int width) {
		if (width > available) {
			return 0;
		}
		available -= width;
		return width;
	};
	result.verificationSkip = take(
		FromNameVerificationSkip(FromNameVerificationId(from)));
	const auto statusWidth = take(!_fromNameStatus
		? 0
		: fromNameStatusId(from)
		? (st::emojiSize - 4 * _fromNameStatus->skip)
		: st::dialogsPremiumIcon.icon.width());

	const auto badge = Get<RightBadge>();
	const auto pill = (badge && !badge->tag.isEmpty())
		? ComputeBadgePillGeometry(badge, st::nameLineTagMaxWidth)
		: BadgePillGeometry();
	const auto boostsWidth = (badge && !badge->boosts.isEmpty())
		? badge->boosts.maxWidth()
		: 0;
	const auto boostsSkip = pill.width
		? st::msgTagBadgeBoostSkip
		: st::nameLineTagSkip;
	const auto badgeWidth = take(
		(pill.width ? (st::nameLineTagSkip + pill.width) : 0)
		+ (boostsWidth ? (boostsSkip + boostsWidth) : 0));

	const auto guestChat = item->Get<HistoryMessageGuestChat>();
	const auto guestChatSkip = st::msgServiceFont->spacew;
	if (guestChat) {
		guestChat->resize(available - guestChatSkip);
		if (guestChat->width) {
			available -= guestChatSkip + guestChat->width;
		}
	}
	const auto nameWidth = std::clamp(
		nameMinWidth + available,
		0,
		nameMaxWidth);

	const auto place = [&](int skip, int width) {
		const auto x = left + (width ? skip : 0);
		left = x + width;
		return QRect(x, top, width, height);
	};
	result.name = place(0, result.verificationSkip + nameWidth);
	result.status = place(0, statusWidth);
	result.guestChat = place(
		guestChatSkip,
		guestChat ? guestChat->width : 0);
	if (badgeWidth > 0) {
		result.tagTextWidth = pill.textWidth;
		result.tag = place(st::nameLineTagSkip, pill.width);
		result.tag.setSize({ pill.width, pill.height });
		result.tag.translate(0, (height - pill.height) / 2);
		result.boosts = place(boostsSkip, boostsWidth);
	}
	result.time = QRect(
		QPoint(
			left + st::nameLineTimeSkip,
			top + st::msgNameFont->ascent - st::msgDateFont->ascent),
		_bottomInfo.currentSize());
	return result;
}

void Message::paintNameLine(QPainter &p, const PaintContext &context) const {
	const auto layout = nameLineLayout();
	const auto stm = context.messageStyle();
	const auto nameFg = FromNameFg(
		context,
		colorIndex(),
		colorCollectible());
	const auto position = layout.name.topLeft();
	if (!layout.status.isEmpty()) {
		paintFromNameStatus(
			p,
			context,
			layout.from,
			layout.status.topLeft(),
			nameFg);
	}
	const auto lines = Get<PlainLines>();
	if (!layout.from && (!lines || !lines->forwardHit)) {
		if (const auto tooltip = Get<HiddenSenderTooltip>()) {
			tooltip->linkRect = layout.name;
		}
	}
	p.setPen(nameFg);
	paintLinkRipple(p, fromLink(), layout.name, position);
	paintFromNameVerification(
		p,
		(layout.verificationSkip
			? FromNameVerificationId(layout.from)
			: 0),
		position,
		nameFg,
		context.now);
	const auto nameWidth = layout.name.width() - layout.verificationSkip;
	if (nameWidth > 0) {
		layout.nameText->draw(p, {
			.position = position + QPoint(layout.verificationSkip, 0),
			.availableWidth = nameWidth,
			.elisionLines = 1,
		});
	}
	if (!layout.guestChat.isEmpty()) {
		const auto guestChat = data()->Get<HistoryMessageGuestChat>();
		p.setFont(st::msgServiceNameFont);
		p.setPen(stm->msgServiceFg);
		paintLinkRipple(p, guestChat->link, layout.guestChat, position);
		p.drawText(
			layout.guestChat.x(),
			layout.guestChat.y() + st::msgServiceNameFont->ascent,
			guestChat->text);
	}
	if (const auto badge = Get<RightBadge>()) {
		if (!layout.tag.isEmpty()) {
			PaintBadgePill(
				p,
				badge,
				layout.tag,
				layout.tagTextWidth,
				nameFg,
				kNameLineTagBgOpacity,
				width(),
				context.now);
		}
		if (!layout.boosts.isEmpty()) {
			p.setPen(nameFg);
			badge->boosts.draw(p, {
				.position = layout.boosts.topLeft(),
				.availableWidth = layout.boosts.width(),
				.now = context.now,
			});
		}
	}

	p.setFont(st::msgDateFont);
	p.setPen(stm->msgDateFg);
	_bottomInfo.paint(
		p,
		layout.time.topLeft(),
		width(),
		delegate()->elementShownUnread(this),
		false,
		false,
		context);
	if (context.reactionInfo && !_reactions) {
		const auto add = QPoint(0, rect::bottom(layout.time));
		context.reactionInfo->position = add;
		if (context.reactionInfo->effectPaint) {
			context.reactionInfo->effectOffset -= add;
		}
	}
}

bool Message::getStateNameLine(
		QPoint point,
		not_null<TextState*> outResult) const {
	if (!hasPlainNameLine() || !plainHeaderGeometry().contains(point)) {
		return false;
	}
	const auto layout = nameLineLayout();
	const auto position = layout.name.topLeft();
	if (point.y() >= rect::bottom(layout.name)
		|| (!layout.status.isEmpty()
			&& getStateFromNameStatus(
				point.x(),
				layout.status.x(),
				layout.from,
				outResult))) {
		return true;
	} else if (layout.name.contains(point)) {
		outResult->link = fromLink();
		recordLinkRipplePoint(point, position);
		_fromLinkRipplePointSet = 1;
	} else if (layout.guestChat.contains(point)) {
		outResult->link = data()->Get<HistoryMessageGuestChat>()->link;
		recordLinkRipplePoint(point, position);
	} else if (layout.tag.contains(point)) {
		const auto badge = Get<RightBadge>();
		if (!badge->special) {
			badge->lastPoint = point - layout.tag.topLeft();
			outResult->link = badgeTagLink(badge);
		}
	} else if (layout.boosts.contains(point)) {
		outResult->link = badgeBoostsLink(Get<RightBadge>());
	} else if (layout.time.contains(point)) {
		const auto info = _bottomInfo.textState(
			this,
			point - layout.time.topLeft());
		outResult->link = info.link;
		outResult->cursor = info.cursor;
		outResult->customTooltip = info.customTooltip;
		outResult->customTooltipText = info.customTooltipText;
	}
	return true;
}

QRect Message::plainEffectIconGeometry() const {
	const auto g = countGeometry();
	if (g.width() < 1 || isHidden()) {
		return {};
	}
	const auto icon = _bottomInfo.effectIconGeometry();
	return hasPlainNameLine()
		? icon.translated(nameLineLayout().time.topLeft())
		: QRect(g.topLeft(), icon.size());
}

} // namespace HistoryView
