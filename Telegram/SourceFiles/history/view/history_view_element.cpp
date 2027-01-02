/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_element.h"

#include "api/api_read_metrics.h"
#include "api/api_transcribes.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "boxes/premium_preview_box.h"
#include "chat_helpers/stickers_emoji_pack.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/ui_integration.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/data_channel.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_message_reactions.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "history/admin_log/history_admin_log_diff.h"
#include "history/view/media/history_view_community_added.h"
#include "history/view/media/history_view_custom_emoji.h"
#include "history/view/media/history_view_gram_transfer.h"
#include "history/view/media/history_view_large_emoji.h"
#include "history/view/media/history_view_media_common.h"
#include "history/view/media/history_view_media_generic.h"
#include "history/view/media/history_view_media_grouped.h"
#include "history/view/media/history_view_no_forwards_request.h"
#include "history/view/media/history_view_similar_channels.h"
#include "history/view/media/history_view_sticker.h"
#include "history/view/media/history_view_suggest_decision.h"
#include "history/view/media/history_view_unsupported_notice.h"
#include "history/view/reactions/history_view_reactions.h"
#include "history/view/reactions/history_view_reactions_button.h"
#include "history/view/history_view_button_glare.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_log_entry_original.h"
#include "history/view/history_view_message.h"
#include "history/view/history_view_plain_lines.h"
#include "history/view/history_view_read_metrics_tracker.h"
#include "history/view/history_view_reply.h"
#include "history/view/history_view_reply_button.h"
#include "history/view/history_view_rich_quote.h"
#include "history/view/history_view_service_message.h"
#include "history/view/history_view_text_helper.h"
#include "history/history.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "iv/iv_cached_media.h"
#include "iv/iv_rich_page.h"
#include "iv/iv_rich_page_quote.h"
#include "iv/iv_rich_page_quote_builder.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "payments/payments_reaction_process.h" // TryAddingPaidReaction.
#include "spellcheck/spellcheck_highlight_syntax.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/torn_edge.h"
#include "ui/effects/glare.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/effects/reaction_fly_animation.h"
#include "ui/text/text_utilities.h"
#include "ui/arc_angles.h"
#include "ui/item_text_options.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/round_rect.h"
#include "window/themes/window_theme.h" // IsNightMode.
#include "window/section_widget.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"
#include "styles/style_dialogs.h"
#include "styles/style_iv.h"

namespace HistoryView {
namespace {

[[nodiscard]] bool PendingRemoval(not_null<HistoryItem*> item) {
	const auto history = item->history();
	return history->hasPendingMessageRemoval()
		&& history->owner().histories().pendingMessages().hidden(item);
}

[[nodiscard]] auto FlatSelectionEndpointFromState(const TextState &state)
-> MessageSelectionFlatEndpoint {
	if (state.selectionCursor.isFlat()) {
		return state.selectionCursor.flat;
	}
	return {
		.symbol = state.symbol,
		.afterSymbol = state.afterSymbol,
	};
}

[[nodiscard]] auto FlatSelectionEndpointFromOffset(uint16 offset)
-> MessageSelectionFlatEndpoint {
	return {
		.symbol = offset,
		.afterSymbol = false,
	};
}

// A new message from the same sender is attached to previous within 15 minutes.
constexpr int kAttachMessageToPreviousSecondsDelta = 900;
constexpr auto kMaxShownLine = 1024 * 1024;

Element *HoveredElement/* = nullptr*/;
Element *PressedElement/* = nullptr*/;
Element *HoveredLinkElement/* = nullptr*/;
Element *PressedLinkElement/* = nullptr*/;
Element *MousedElement/* = nullptr*/;

class KeyboardStyle : public ReplyKeyboard::Style {
public:
	KeyboardStyle(const style::BotKeyboardButton &st, Fn<void()> repaint);

	Images::CornersMaskRef buttonRounding(
		Ui::BubbleRounding outer,
		RectParts sides) const override;

	const style::TextStyle &textStyle() const override;
	void repaint(not_null<const HistoryItem*> item) const override;

protected:
	void paintButtonBg(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		HistoryMessageMarkupButton::Color color,
		Ui::BubbleRounding rounding,
		float64 howMuchOver) const override;
	void paintButtonStart(
		QPainter &p,
		const Ui::ChatStyle *st,
		HistoryMessageMarkupButton::Color color) const override;
	void paintButtonIcon(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		int outerWidth,
		HistoryMessageMarkupButton::Type type) const override;
	void paintButtonLoading(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		HistoryMessageMarkupButton::Color color,
		int outerWidth,
		Ui::BubbleRounding rounding) const override;
	int minButtonWidth(HistoryMessageMarkupButton::Type type) const override;

private:
	struct CachedBg {
		QImage image;
		QColor color;
	};
	using BubbleRoundingKey = uchar;
	struct CacheKey {
		BubbleRoundingKey rounding = 0;
		HistoryMessageMarkupButton::Color color;

		friend inline constexpr auto operator<=>(
			CacheKey,
			CacheKey) = default;
	};
	mutable base::flat_map<CacheKey, CachedBg> _cachedBg;
	mutable base::flat_map<CacheKey, QPainterPath> _cachedOutline;
	mutable ButtonGlare _glare;

};

KeyboardStyle::KeyboardStyle(
	const style::BotKeyboardButton &st,
	Fn<void()> repaint)
: ReplyKeyboard::Style(st)
, _glare(std::move(repaint)) {
}

void KeyboardStyle::paintButtonStart(
		QPainter &p,
		const Ui::ChatStyle *st,
		HistoryMessageMarkupButton::Color color) const {
	using Color = HistoryMessageMarkupButton::Color;
	Expects(st != nullptr);

	p.setPen((color == Color::Normal) ? st->msgServiceFg() : st::white);
}

const style::TextStyle &KeyboardStyle::textStyle() const {
	return st::serviceTextStyle;
}

void KeyboardStyle::repaint(not_null<const HistoryItem*> item) const {
	item->history()->owner().requestItemRepaint(item);
}

Images::CornersMaskRef KeyboardStyle::buttonRounding(
		Ui::BubbleRounding outer,
		RectParts sides) const {
	using namespace Images;
	using namespace Ui;
	using Radius = CachedCornerRadius;
	using Corner = BubbleCornerRounding;
	auto result = CornersMaskRef(CachedCornersMasks(Radius::BubbleSmall));
	const auto &large = CachedCornersMasks(Radius::BubbleLarge);
	const auto round = [&](RectPart vert, RectPart horiz, int index) {
		if ((sides & vert)
			&& (sides & horiz)
			&& (outer[index] == Corner::Large)) {
			result.p[index] = &large[index];
		}
	};
	round(RectPart::Top, RectPart::Left, kTopLeft);
	round(RectPart::Top, RectPart::Right, kTopRight);
	round(RectPart::Bottom, RectPart::Left, kBottomLeft);
	round(RectPart::Bottom, RectPart::Right, kBottomRight);
	return result;
}

void KeyboardStyle::paintButtonBg(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		HistoryMessageMarkupButton::Color color,
		Ui::BubbleRounding rounding,
		float64 howMuchOver) const {
	Expects(st != nullptr);

	using Corner = Ui::BubbleCornerRounding;
	const auto key = CacheKey{ rounding.key(), color };
	auto &cachedBg = _cachedBg[key];

	const auto sti = &st->imageStyle(false);
	const auto ratio = style::DevicePixelRatio();
	if (cachedBg.image.isNull()
		|| cachedBg.image.width() != (rect.width() * ratio)
		|| cachedBg.color != sti->msgServiceBg->c) {
		cachedBg.color = sti->msgServiceBg->c;
		cachedBg.image = QImage(
			rect.size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		cachedBg.image.setDevicePixelRatio(ratio);
		cachedBg.image.fill(Qt::transparent);
		{
			auto painter = QPainter(&cachedBg.image);

			using Color = HistoryMessageMarkupButton::Color;
			const auto normal = (color == Color::Normal);
			const auto colored = style::owned_color((color == Color::Primary)
				? st::botKbInlinePrimaryBg->c
				: (color == Color::Danger)
				? st::botKbInlineDangerBg->c
				: st::botKbInlineSuccessBg->c);
			const auto smallColored = normal
				? Ui::CornersPixmaps()
				: Ui::PrepareCornerPixmaps(
					Ui::BubbleRadiusSmall(),
					colored.color());
			const auto largeColored = normal
				? Ui::CornersPixmaps()
				: Ui::PrepareCornerPixmaps(
					Ui::BubbleRadiusLarge(),
					colored.color());
			const auto small = normal
				? &sti->msgServiceBgCornersSmall
				: &smallColored;
			const auto large = normal
				? &sti->msgServiceBgCornersLarge
				: &largeColored;
			auto corners = Ui::CornersPixmaps();
			int radiuses[4];
			for (auto i = 0; i != 4; ++i) {
				const auto isLarge = (rounding[i] == Corner::Large);
				corners.p[i] = (isLarge ? large : small)->p[i];
				radiuses[i] = Ui::CachedCornerRadiusValue(isLarge
					? Ui::CachedCornerRadius::BubbleLarge
					: Ui::CachedCornerRadius::BubbleSmall);
			}
			const auto r = Rect(rect.size());
			_cachedOutline[key] = Ui::ComplexRoundedRectPath(
				r - Margins(st::lineWidth),
				radiuses[0],
				radiuses[1],
				radiuses[2],
				radiuses[3]);
			Ui::FillRoundRect(
				painter,
				r,
				normal ? sti->msgServiceBg : colored.color(),
				corners);
		}
	}
	p.drawImage(rect.topLeft(), cachedBg.image);
	if (howMuchOver > 0) {
		auto o = p.opacity();
		p.setOpacity(o * howMuchOver);
		const auto &small = st->msgBotKbOverBgAddCornersSmall();
		const auto &large = st->msgBotKbOverBgAddCornersLarge();
		auto over = Ui::CornersPixmaps();
		for (auto i = 0; i != 4; ++i) {
			over.p[i] = (rounding[i] == Corner::Large ? large : small).p[i];
		}
		Ui::FillRoundRect(p, rect, st->msgBotKbOverBgAdd(), over);
		p.setOpacity(o);
	}
}

void KeyboardStyle::paintButtonIcon(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		int outerWidth,
		HistoryMessageMarkupButton::Type type) const {
	Expects(st != nullptr);

	using TypeIcon = HistoryMessageMarkupButton::TypeIcon;
	const auto icon = [&]() -> const style::icon* {
		switch (HistoryMessageMarkupButton::IconOfType(type)) {
		case TypeIcon::Url: return &st->msgBotKbUrlIcon();
		case TypeIcon::Payment: return &st->msgBotKbPaymentIcon();
		case TypeIcon::SwitchPm: return &st->msgBotKbSwitchPmIcon();
		case TypeIcon::Webview: return &st->msgBotKbWebviewIcon();
		case TypeIcon::Copy: return &st->msgBotKbCopyIcon();
		case TypeIcon::None: return nullptr;
		}
		Unexpected("TypeIcon in KeyboardStyle::paintButtonIcon.");
	}();
	if (icon) {
		icon->paint(p, rect.x() + rect.width() - icon->width() - st::msgBotKbIconPadding, rect.y() + st::msgBotKbIconPadding, outerWidth);
	}
}

void KeyboardStyle::paintButtonLoading(
		QPainter &p,
		const Ui::ChatStyle *st,
		const QRect &rect,
		HistoryMessageMarkupButton::Color color,
		int outerWidth,
		Ui::BubbleRounding rounding) const {
	Expects(st != nullptr);

	const auto page = (st->surface() == Ui::ChatSurface::Page)
		&& (color == HistoryMessageMarkupButton::Color::Normal);
	if (anim::Disabled()) {
		const auto &icon = page
			? st->historySendingIcon()
			: st->historySendingInvertedIcon();
		icon.paint(
			p,
			rect::right(rect) - icon.width() - st::msgBotKbIconPadding,
			rect::bottom(rect) - icon.height() - st::msgBotKbIconPadding,
			rect.x() * 2 + rect.width());
		return;
	}

	const auto glareColor = page
		? st->activeButtonBg()->c
		: st::premiumButtonFg->c;
	const auto key = CacheKey{ rounding.key(), color };
	auto &cachedBg = _cachedBg[key];
	if (!cachedBg.image.isNull()) {
		if (const auto glare = _glare.validate(page, glareColor, outerWidth)) {
			const auto progress = glare->progress(crl::now());
			const auto w = glare->width;
			const auto h = rect.height();
			const auto x = (-w) + (w * 2) * progress;

			auto frame = cachedBg.image;
			frame.fill(Qt::transparent);
			{
				auto painter = QPainter(&frame);
				auto hq = PainterHighQualityEnabler(painter);
				painter.setPen(Qt::NoPen);
				painter.drawTiledPixmap(x, 0, w, h, glare->pixmap, 0, 0);

				auto path = QPainterPath();
				path.addRect(Rect(rect.size()));
				path -= _cachedOutline[key];

				constexpr auto kBgOutlineAlpha = 0.5;
				constexpr auto kFgOutlineAlpha = 0.8;
				const auto &c = glareColor;
				painter.setPen(Qt::NoPen);
				painter.setBrush(c);
				painter.setOpacity(kBgOutlineAlpha);
				painter.drawPath(path);
				auto gradient = QLinearGradient(-w, 0, w * 2, 0);
				{
					constexpr auto kShiftLeft = 0.01;
					constexpr auto kShiftRight = 0.99;
					auto stops = glare->computeGradient(c).stops();
					stops[1] = {
						std::clamp(progress, kShiftLeft, kShiftRight),
						QColor(c.red(), c.green(), c.blue(), kFgOutlineAlpha),
					};
					gradient.setStops(std::move(stops));
				}
				painter.setBrush(QBrush(gradient));
				painter.setOpacity(1);
				painter.drawPath(path);

				painter.setCompositionMode(
					QPainter::CompositionMode_DestinationIn);
				painter.drawImage(0, 0, cachedBg.image);
			}
			constexpr auto kPageGlareOpacity = 0.3;
			const auto opacity = ScopedPainterOpacity(
				p,
				p.opacity() * (page ? kPageGlareOpacity : 1.));
			p.drawImage(rect.x(), rect.y(), frame);
		}
	}
}

int KeyboardStyle::minButtonWidth(
		HistoryMessageMarkupButton::Type type) const {
	using TypeIcon = HistoryMessageMarkupButton::TypeIcon;
	auto result = 2 * buttonPadding();
	auto iconWidth = 0;
	switch (HistoryMessageMarkupButton::IconOfType(type)) {
	case TypeIcon::Url:
		iconWidth = st::msgBotKbUrlIcon.width();
		break;
	case TypeIcon::Payment:
		iconWidth = st::msgBotKbPaymentIcon.width();
		break;
	case TypeIcon::SwitchPm:
		iconWidth = st::msgBotKbSwitchPmIcon.width();
		break;
	case TypeIcon::Webview:
		iconWidth = st::msgBotKbWebviewIcon.width();
		break;
	case TypeIcon::Copy:
		iconWidth = st::msgBotKbCopyIcon.width();
		break;
	case TypeIcon::None:
		break;
	default: Unexpected("TypeIcon in KeyboardStyle::minButtonWidth.");
	}
	if (HistoryMessageMarkupButton::LoadsOnActivate(type)) {
		iconWidth = std::max(
			iconWidth,
			st::historySendingInvertedIcon.width());
	}
	if (iconWidth > 0) {
		result = std::max(
			result,
			2 * iconWidth + 4 * int(st::msgBotKbIconPadding));
	}
	return result;
}

[[nodiscard]] bool IsAttachedToPreviousInSavedMessages(
		not_null<HistoryItem*> previous,
		HistoryMessageForwarded *prevForwarded,
		not_null<HistoryItem*> item,
		HistoryMessageForwarded *forwarded) {
	const auto sender = previous->displayFrom();
	if ((prevForwarded != nullptr) != (forwarded != nullptr)) {
		return false;
	} else if (sender != item->displayFrom()) {
		return false;
	} else if (!prevForwarded || sender) {
		return true;
	}
	const auto previousInfo = prevForwarded->savedFromHiddenSenderInfo
		? prevForwarded->savedFromHiddenSenderInfo.get()
		: prevForwarded->originalHiddenSenderInfo.get();
	const auto itemInfo = forwarded->savedFromHiddenSenderInfo
		? forwarded->savedFromHiddenSenderInfo.get()
		: forwarded->originalHiddenSenderInfo.get();
	Assert(previousInfo != nullptr);
	Assert(itemInfo != nullptr);
	return (*previousInfo == *itemInfo);
}

[[nodiscard]] Window::SessionController *ContextOrSessionWindow(
		const ClickHandlerContext &context,
		not_null<Main::Session*> session) {
	if (const auto controller = context.sessionWindow.get()) {
		if (&controller->session() == session) {
			return controller;
		}
	}
	return session->tryResolveWindow();
}

} // namespace

std::pair<int64, int64> ApplyModificationsFrom(
		int64 from,
		int64 to,
		const Ui::Text::String &text) {
	if (from == to) {
		return { from, to };
	}
	for (const auto &modification : text.modifications()) {
		if (modification.position >= to) {
			break;
		}
		if (modification.added) {
			to += modification.added;
		}
		const auto shiftTo = std::min(
			int64(modification.skipped),
			to - modification.position);
		to -= shiftTo;
		if (modification.position < from) {
			if (modification.added) {
				from += modification.added;
			}
			const auto shiftFrom = std::min(
				int64(modification.skipped),
				from - modification.position);
			from -= shiftFrom;
		} else if (modification.position == from) {
			if (!modification.skipped) {
				from += modification.added;
			}
		}
	}
	return { from, to };
}

TextSelection ApplyModificationsFrom(
		TextSelection result,
		const Ui::Text::String &text) {
	const auto [from, to] = ApplyModificationsFrom(
		result.from,
		result.to,
		text);
	return { uint16(from), uint16(to) };
}

Fn<bool(QRect)> ElementDelegate::elementEmojiRepaint(
		not_null<const Element*> view,
		const QPainter &p) const {
	return nullptr;
}

Api::ReadMetricTag ElementDelegate::elementReadMetricTag(
		not_null<HistoryItem*> item) {
	return { .surface = ChatReadSurface(item->history()->peer) };
}

std::unique_ptr<Ui::PathShiftGradient> MakePathShiftGradient(
		not_null<const Ui::ChatStyle*> st,
		Fn<void()> update) {
	return std::make_unique<Ui::PathShiftGradient>(
		st->msgServiceBg(),
		st->msgServiceBgSelected(),
		std::move(update),
		st->paletteChanged());
}

bool DefaultElementDelegate::elementUnderCursor(
		not_null<const Element*> view) {
	return false;
}

SelectionModeResult DefaultElementDelegate::elementInSelectionMode(
		const Element *view) {
	return {};
}

bool DefaultElementDelegate::elementIntersectsRange(
		not_null<const Element*> view,
		int from,
		int till) {
	return true;
}

void DefaultElementDelegate::elementStartStickerLoop(
	not_null<const Element*> view) {
}

void DefaultElementDelegate::elementShowPollResults(
	not_null<PollData*> poll,
	FullMsgId context) {
}

void DefaultElementDelegate::elementShowAddPollOption(
	not_null<Element*> view,
	not_null<PollData*> poll,
	FullMsgId context,
	QRect optionRect) {
}

void DefaultElementDelegate::elementSubmitAddPollOption(FullMsgId context) {
}

void DefaultElementDelegate::elementOpenPhoto(
	not_null<PhotoData*> photo,
	FullMsgId context) {
}

void DefaultElementDelegate::elementOpenDocument(
	not_null<DocumentData*> document,
	FullMsgId context,
	bool showInMediaView) {
}

bool DefaultElementDelegate::elementScrollToLocalY(
		not_null<const Element*> view,
		int localTop) {
	return false;
}

void DefaultElementDelegate::elementCancelUpload(const FullMsgId &context) {
}

void DefaultElementDelegate::elementShowTooltip(
	const TextWithEntities &text,
	Fn<void()> hiddenCallback) {
}

void DefaultElementDelegate::elementShowHiddenSenderTooltip(
	FullMsgId itemId,
	const TextWithEntities &text) {
}

bool DefaultElementDelegate::elementHideReply(
		not_null<const Element*> view) {
	return false;
}

bool DefaultElementDelegate::elementShownUnread(
		not_null<const Element*> view) {
	return view->data()->unread(view->data()->history());
}

void DefaultElementDelegate::elementSendBotCommand(
	const QString &command,
	const FullMsgId &context) {
}

void DefaultElementDelegate::elementSearchInList(
	const QString &query,
	const FullMsgId &context) {
}

void DefaultElementDelegate::elementHandleViaClick(
	not_null<UserData*> bot) {
}

ElementChatMode DefaultElementDelegate::elementChatMode() {
	return ElementChatMode::Default;
}

void DefaultElementDelegate::elementReplyTo(const FullReplyTo &to) {
}

void DefaultElementDelegate::elementStartInteraction(
	not_null<const Element*> view) {
}

void DefaultElementDelegate::elementStartPremium(
	not_null<const Element*> view,
	Element *replacing) {
}

void DefaultElementDelegate::elementCancelPremium(
	not_null<const Element*> view) {
}

void DefaultElementDelegate::elementStartEffect(
	not_null<const Element*> view,
	Element *replacing) {
}

QString DefaultElementDelegate::elementAuthorRank(
		not_null<const Element*> view) {
	return {};
}

bool DefaultElementDelegate::elementHideTopicButton(
		not_null<const Element*> view) {
	return true;
}

GramReadLine *DefaultElementDelegate::elementGramReadLine() {
	return nullptr;
}

SimpleElementDelegate::SimpleElementDelegate(
	not_null<Window::SessionController*> controller,
	Fn<void()> update)
: _controller(controller)
, _pathGradient(
	MakePathShiftGradient(
		controller->chatStyle(),
		std::move(update))) {
}

SimpleElementDelegate::~SimpleElementDelegate() = default;

bool SimpleElementDelegate::elementAnimationsPaused() {
	return _controller->isGifPausedAtLeastFor(Window::GifPauseReason::Any);
}

auto SimpleElementDelegate::elementPathShiftGradient()
-> not_null<Ui::PathShiftGradient*> {
	return _pathGradient.get();
}

TextSelection UnshiftItemSelection(
		TextSelection selection,
		uint16 byLength) {
	return (selection == FullSelection)
		? selection
		: ::unshiftSelection(selection, byLength);
}

TextSelection ShiftItemSelection(
		TextSelection selection,
		uint16 byLength) {
	return (selection == FullSelection)
		? selection
		: ::shiftSelection(selection, byLength);
}

TextSelection UnshiftItemSelection(
		TextSelection selection,
		const Ui::Text::String &byText) {
	return UnshiftItemSelection(selection, byText.length());
}

TextSelection ShiftItemSelection(
		TextSelection selection,
		const Ui::Text::String &byText) {
	return ShiftItemSelection(selection, byText.length());
}

QString DateTooltipText(not_null<Element*> view) {
	const auto locale = QLocale();
	const auto format = QLocale::LongFormat;
	const auto item = view->data();
	auto dateText = locale.toString(view->dateTime(), format);
	if (item->awaitingVideoProcessing()) {
		dateText += '\n' + tr::lng_approximate_about(tr::now);
	}
	if (const auto editedDate = view->displayedEditDate()) {
		dateText += '\n' + tr::lng_edited_date(
			tr::now,
			lt_date,
			locale.toString(base::unixtime::parse(editedDate), format));
	}
	if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
		if (!forwarded->story && forwarded->psaType.isEmpty()) {
			dateText += '\n' + tr::lng_forwarded_date(
				tr::now,
				lt_date,
				locale.toString(
					base::unixtime::parse(forwarded->originalDate),
					format));
			if (forwarded->imported) {
				dateText = tr::lng_forwarded_imported(tr::now)
					+ "\n\n" + dateText;
			}
			if (forwarded->savedFromDate
				&& forwarded->savedFromDate != forwarded->originalDate) {
				const auto parsed = base::unixtime::parse(
					forwarded->savedFromDate);
				if (parsed != view->dateTime()) {
					dateText += '\n' + tr::lng_forwarded_forwarded_date(
						tr::now,
						lt_date,
						locale.toString(parsed, format));
				}
			}
		}
	}
	if (view->isSignedAuthorElided()) {
		if (const auto msgsigned = item->Get<HistoryMessageSigned>()) {
			dateText += '\n' + tr::lng_signed_author(
				tr::now,
				lt_user,
				msgsigned->author);
		}
	}
	if (item->isScheduled() && item->isSilent()) {
		dateText += '\n' + QChar(0xD83D) + QChar(0xDD15);
	}
	if (const auto stars = item->out() ? item->starsPaid() : 0) {
		dateText += '\n' + tr::lng_you_paid_stars(tr::now, lt_count, stars);
	}
	return dateText;
}

void UnreadBar::init(const QString &string) {
	text = string;
	width = st::semiboldFont->width(text);
}

int UnreadBar::height() {
	return st::historyUnreadBarHeight + st::historyUnreadBarMargin;
}

int UnreadBar::marginTop() {
	return st::lineWidth + st::historyUnreadBarMargin;
}

void UnreadBar::paint(
		QPainter &p,
		const PaintContext &context,
		int y,
		int w,
		ElementChatMode mode) const {
	const auto previousTranslation = p.transform().dx();
	if (previousTranslation != 0) {
		p.translate(-previousTranslation, 0);
	}
	const auto st = context.st;
	const auto bottom = y + height();
	y += marginTop();
	p.fillRect(
		0,
		y,
		w,
		height() - marginTop() - st::lineWidth,
		st->historyUnreadBarBg());
	p.fillRect(
		0,
		bottom - st::lineWidth,
		w,
		st::lineWidth,
		st->historyUnreadBarBorder());
	p.setFont(st::historyUnreadBarFont);
	p.setPen(st->historyUnreadBarFg());

	int maxwidth = w;
	if (mode == ElementChatMode::Wide) {
		maxwidth = std::min(
			maxwidth,
			st::msgMaxWidth
				+ 2 * st::msgPhotoSkip
				+ 2 * st::msgMargin.left());
	}
	w = maxwidth;

	const auto skip = st::historyUnreadBarHeight
		- 2 * st::lineWidth
		- st::historyUnreadBarFont->height;
	p.drawText(
		(w - width) / 2,
		y + (skip / 2) + st::historyUnreadBarFont->ascent,
		text);
	if (previousTranslation != 0) {
		p.translate(previousTranslation, 0);
	}
}

void DateBadge::init(const QString &date) {
	text = date;
	width = st::msgServiceFont->width(text);
}

int DateBadge::height() const {
	return st::msgServiceMargin.top()
		+ st::msgServicePadding.top()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.bottom()
		+ st::msgServiceMargin.bottom();
}

void DateBadge::paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		int y,
		int w,
		bool chatWide) const {
	ServiceMessagePainter::PaintDate(p, st, text, width, y, w, chatWide);
}

void ForumThreadBar::init(
		not_null<PeerData*> parentChat,
		not_null<Data::Thread*> thread) {
	this->thread = thread;
	if (thread->asHistory()) {
		text.setText(
			st::semiboldTextStyle,
			tr::lng_bot_off_thread_messages(tr::now));
		width = text.maxWidth() + rect::m::sum::h(st::msgServicePadding);
		return;
	}
	const auto sublist = thread->asSublist();
	if (sublist) {
		text.setText(st::semiboldTextStyle, sublist->sublistPeer()->name());
	} else if (const auto topic = thread->asTopic()) {
		text.setMarkedText(
			st::semiboldTextStyle,
			topic->titleWithIconOrLogo(),
			kMarkupTextOptions,
			Core::TextContext({
				.session = &topic->session(),
				.customEmojiLoopLimit = -1, // First frame only
			}));
	}
	const auto skip = st::monoforumBarUserpicSkip;
	const auto userpic = sublist
		? (st::msgServicePadding.top()
			+ st::msgServiceFont->height
			+ st::msgServicePadding.bottom()
			- 2 * skip)
		: (st::msgServicePadding.left() - 3 * skip);

	width = skip
		+ userpic
		+ skip * 2
		+ text.maxWidth()
		+ st::topicButtonArrowSkip
		+ st::msgServicePadding.right();
}

int ForumThreadBar::height() const {
	return st::msgServiceMargin.top()
		+ st::msgServicePadding.top()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.bottom()
		+ st::msgServiceMargin.bottom();
}

void ForumThreadBar::paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		int y,
		int w,
		bool chatWide,
		bool skipPatternLine) const {
	if (const auto strong = thread.get()) {
		if (skipPatternLine && strong->asHistory()) {
			return;
		}
		Paint(
			p,
			st,
			strong,
			text,
			width,
			view,
			y,
			w,
			chatWide,
			skipPatternLine);
	}
}

int ForumThreadBar::PaintForGetWidth(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		not_null<Element*> itemView,
		Ui::PeerUserpicView &userpicView,
		int y,
		int w,
		bool chatWide) {
	const auto item = itemView->data();
	const auto topic = item->topic();
	const auto sublist = item->savedSublist();
	const auto sender = topic
		? (Data::Thread*)topic
		: (sublist && sublist->parentChat())
		? (Data::Thread*)sublist
		: nullptr;
	auto text = Ui::Text::String();
	if (!sender
		|| !topic
		|| (sublist && sublist->sublistPeer()->isMonoforum())) {
		return 0;
	} else if (topic) {
		text.setMarkedText(
			st::semiboldTextStyle,
			topic->titleWithIconOrLogo(),
			kMarkupTextOptions,
			Core::TextContext({
				.session = &topic->session(),
				.customEmojiLoopLimit = -1, // First frame only
			}));
	} else {
		text.setText(st::semiboldTextStyle, sublist->sublistPeer()->name());
	}
	const auto skip = st::monoforumBarUserpicSkip;
	const auto userpic = sublist
		? (st::msgServicePadding.top()
			+ st::msgServiceFont->height
			+ st::msgServicePadding.bottom()
			- 2 * skip)
		: (st::msgServicePadding.left() - 3 * skip);
	const auto width = skip
		+ userpic
		+ skip * 2
		+ text.maxWidth()
		+ st::topicButtonArrowSkip
		+ st::msgServicePadding.right();
	Paint(p, st, sender, text, width, userpicView, y, w, chatWide, true);
	return width;
}

void ForumThreadBar::Paint(
		QPainter &p,
		not_null<const Ui::ChatStyle*> st,
		not_null<Data::Thread*> thread,
		const Ui::Text::String &text,
		int width,
		Ui::PeerUserpicView &view,
		int y,
		int w,
		bool chatWide,
		bool skipPatternLine) {
	int left = st::msgServiceMargin.left();
	const auto maxwidth = chatWide
		? std::min(w, WideChatWidth())
		: w;
	w = maxwidth - st::msgServiceMargin.left() - st::msgServiceMargin.left();

	const auto use = std::min(w, width);

	left += (w - use) / 2;
	int h = st::msgServicePadding.top() + st::msgServiceFont->height + st::msgServicePadding.bottom();
	ServiceMessagePainter::PaintBubble(
		p,
		st->msgServiceBg(),
		st->serviceBgCornersNormal(),
		QRect(left, y + st::msgServiceMargin.top(), use, h));

	const auto skip = st::monoforumBarUserpicSkip;
	if (!skipPatternLine) {
		auto pen = st->msgServiceBg()->p;
		pen.setWidthF(skip);
		pen.setCapStyle(Qt::RoundCap);
		pen.setDashPattern({ 2., 2. });
		p.setPen(pen);
		const auto top = y + st::msgServiceMargin.top() + (h / 2);
		p.drawLine(0, top, left, top);
		p.drawLine(left + use, top, 2 * w, top);
	}

	if (thread->asHistory()) {
		p.setPen(st->msgServiceFg());
		const auto position = QPoint(
			left + st::msgServicePadding.left(),
			y + st::msgServiceMargin.top() + st::msgServicePadding.top());
		const auto available = use - rect::m::sum::h(st::msgServicePadding);
		text.draw(
			p,
			{
				.position = position,
				.availableWidth = available,
				.elisionLines = 1,
			});
		return;
	}
	const auto sublist = thread->asSublist();
	const auto userpic = sublist
		? (st::msgServicePadding.top()
			+ st::msgServiceFont->height
			+ st::msgServicePadding.bottom()
			- 2 * skip)
		: (st::msgServicePadding.left() - 3 * skip);
	const auto available = use
		- (skip
			+ userpic
			+ skip * 2
			+ st::topicButtonArrowSkip
			+ st::msgServicePadding.right());

	if (sublist) {
		sublist->sublistPeer()->paintUserpic(
			p,
			view,
			left + skip,
			y + st::msgServiceMargin.top() + skip,
			userpic);
	}

	const auto textLeft = left + skip + userpic + skip * 2;
	const auto textTop = y
		+ st::msgServiceMargin.top()
		+ st::msgServicePadding.top();
	p.setFont(st::msgServiceFont);
	p.setPen(st->msgServiceFg());
	text.draw(p, {
		.position = { textLeft, textTop },
		.availableWidth = available,
		.paused = true,
		.elisionLines = 1,
	});

	st::topicButtonArrow.paint(
		p,
		textLeft + available + st::topicButtonArrowPosition.x(),
		textTop + st::topicButtonArrowPosition.y(),
		w,
		st->msgServiceFg()->c);
}

void ServicePreMessage::init(
		not_null<Element*> view,
		PreparedServiceText string,
		ClickHandlerPtr fullClickHandler,
		std::unique_ptr<Media> media,
		bool below) {
	this->below = below;
	text = Ui::Text::String(
		st::serviceTextStyle,
		string.text,
		kMarkupTextOptions,
		st::msgMinWidth,
		Core::TextContext({
			.session = &view->history()->session(),
			.repaint = [=] { view->customEmojiRepaint(); },
		}));
	handler = std::move(fullClickHandler);
	for (auto i = 0; i != int(string.links.size()); ++i) {
		text.setLink(i + 1, string.links[i]);
	}
	this->media = std::move(media);
}

int ServicePreMessage::resizeToWidth(int newWidth, ElementChatMode mode) {
	width = newWidth;
	if (mode == ElementChatMode::Wide) {
		accumulate_min(
			width,
			st::msgMaxWidth + 2 * st::msgPhotoSkip + 2 * st::msgMargin.left());
	}

	if (media) {
		media->initDimensions();
		media->resizeGetHeight(width);
	}

	if (media && media->hideServiceText()) {
		height = media->height() + st::msgServiceMargin.bottom();
	} else {
		auto contentWidth = width;
		contentWidth -= st::msgServiceMargin.left() + st::msgServiceMargin.right();
		if (contentWidth < st::msgServicePadding.left() + st::msgServicePadding.right() + 1) {
			contentWidth = st::msgServicePadding.left() + st::msgServicePadding.right() + 1;
		}

		auto maxWidth = text.maxWidth()
			+ st::msgServicePadding.left()
			+ st::msgServicePadding.right();
		auto minHeight = text.minHeight();

		auto nwidth = std::max(contentWidth
			- st::msgServicePadding.left()
			- st::msgServicePadding.right(), 0);
		height = (contentWidth >= maxWidth)
			? minHeight
			: text.countHeight(nwidth);
		height += st::msgServicePadding.top()
			+ st::msgServicePadding.bottom()
			+ st::msgServiceMargin.top()
			+ st::msgServiceMargin.bottom();
	}

	return height;
}

void ServicePreMessage::paint(
		QPainter &p,
		const PaintContext &context,
		QRect g,
		ElementChatMode mode) const {
	if (media && media->hideServiceText()) {
		const auto left = (width - media->width()) / 2;
		const auto top = below
			? (g.top() + g.height() - st::msgServiceMargin.top() + st::msgServiceMargin.bottom())
			: (g.top() - height - st::msgMargin.bottom());
		const auto position = QPoint(left, top);
		p.translate(position);
		media->draw(p, context.selected()
			? context.translated(-position)
			: context.translated(-position).withSelection({}));
		p.translate(-position);
	} else {
		const auto top = below
			? (g.top() + g.height() - st::msgServiceMargin.top() + st::msgServiceMargin.bottom())
			: (g.top() - height - st::msgMargin.top());
		p.translate(0, top);

		const auto rect = QRect(0, 0, width, height)
			- st::msgServiceMargin;
		const auto trect = rect - st::msgServicePadding;

		ServiceMessagePainter::PaintComplexBubble(
			p,
			context.st,
			rect.left(),
			rect.width(),
			text,
			trect);

		p.setBrush(Qt::NoBrush);
		p.setPen(context.st->msgServiceFg());
		p.setFont(st::msgServiceFont);
		text.draw(p, {
			.position = trect.topLeft(),
			.availableWidth = trect.width(),
			.align = style::al_top,
			.palette = &context.st->serviceTextPalette(),
			.now = context.now,
			.fullWidthSelection = false,
			//.selection = context.selection,
		});

		p.translate(0, -top);
	}
}

ClickHandlerPtr ServicePreMessage::textState(
		QPoint point,
		const StateRequest &request,
		QRect g) const {
	if (media && media->hideServiceText()) {
		const auto left = (width - media->width()) / 2;
		const auto top = below
			? (g.top() + g.height() - st::msgServiceMargin.top() + st::msgServiceMargin.bottom())
			: (g.top() - height - st::msgMargin.bottom());
		const auto position = QPoint(left, top);
		return media->textState(point - position, request).link;
	}
	const auto top = below
		? (g.top() + g.height() - st::msgServiceMargin.top() + st::msgServiceMargin.bottom())
		: (g.top() - height - st::msgMargin.top());
	const auto rect = QRect(0, top, width, height)
		- st::msgServiceMargin;
	const auto trect = rect - st::msgServicePadding;
	if (trect.contains(point)) {
		auto textRequest = request.forText();
		textRequest.align = style::al_center;
		const auto link = text.getState(
			point - trect.topLeft(),
			trect.width(),
			textRequest).link;
		if (link) {
			return link;
		}
	}
	if (handler && rect.contains(point)) {
		return handler;
	}
	return {};
}



void FakeBotAboutTop::init() {
	if (!text.isEmpty()) {
		return;
	}
	text.setText(
		st::msgNameStyle,
		tr::lng_bot_description(tr::now),
		Ui::NameTextOptions());
	maxWidth = st::msgPadding.left()
		+ text.maxWidth()
		+ st::msgPadding.right();
	height = st::msgNameStyle.font->height + st::botDescSkip;
}

void EphemeralBadge::init(not_null<const Element*> view) {
	if (!text.isEmpty()) {
		return;
	}
	const auto item = view->data();
	const auto plain = (view->context() == Context::WelcomeMessages);
	receiver = (!plain && item->out())
		? item->history()->session().ephemeralMessages().replyReceiver(item)
		: nullptr;
	if (!plain && item->out() && !receiver) {
		return;
	}
	text.setText(
		st::msgNameStyle,
		(receiver
			? tr::lng_ephemeral_visible_to(
				tr::now,
				lt_user,
				(receiver->username().isEmpty()
					? receiver->name()
					: ('@' + receiver->username())))
			: tr::lng_ephemeral_visible_you(tr::now)),
		Ui::NameTextOptions());
	maxWidth = st::msgPadding.left()
		+ st::historyEphemeralIconIn.width()
		+ st::historyEphemeralIconSkip
		+ text.maxWidth()
		+ st::msgPadding.right();
	height = st::msgNameStyle.font->height + st::historyEphemeralBadgeBottom;
}

Element::Element(
	not_null<ElementDelegate*> delegate,
	not_null<HistoryItem*> data,
	Element *replacing,
	Flag serviceFlag)
: _delegate(delegate)
, _data(data)
, _dateTime((IsItemScheduledUntilOnline(data) || data->shortcutId())
	? QDateTime()
	: ItemDateTime(data))
, _text(st::msgMinWidth)
, _flags(serviceFlag
	| Flag::NeedsResize
	| (IsItemScheduledUntilOnline(data)
		? Flag::ScheduledUntilOnline
		: Flag())
	| (countIsTopicRootReply() ? Flag::TopicRootReply : Flag()))
, _context(delegate->elementContext()) {
	history()->owner().registerItemView(this);
	if (data->isTtlCoveredMedia()) {
		AddComponents(TtlPaintState::Bit());
	}
	refreshMedia(replacing);
	if (_context == Context::History) {
		history()->setHasPendingResizedItems();
	}
	if (data->isFakeAboutView()) {
		const auto user = data->history()->peer->asUser();
		if (user
			&& user->isBot()
			&& !user->isRepliesChat()
			&& !user->isVerifyCodes()
			&& !user->botManagerId()) {
			AddComponents(FakeBotAboutTop::Bit());
		}
	}
	refreshEphemeralBadge();
}

bool Element::embedReactionsInBubble() const {
	return false;
}

not_null<ElementDelegate*> Element::delegate() const {
	return _delegate;
}

not_null<HistoryItem*> Element::data() const {
	return _data;
}

not_null<History*> Element::history() const {
	return _data->history();
}

PeerData *Element::displayFrom() const {
	return (_context == Context::WelcomeMessages)
		? _data->history()->peer.get()
		: _data->displayFrom();
}

uint8 Element::colorIndex() const {
	if (const auto from = displayFrom()) {
		return from->colorIndex();
	}
	return data()->colorIndex();
}

auto Element::colorCollectible() const
-> const std::shared_ptr<Ui::ColorCollectible> & {
	if (const auto from = displayFrom()) {
		return from->colorCollectible();
	}
	return data()->colorCollectible();
}

uint8 Element::contentColorIndex() const {
	return data()->contentColorIndex();
}

DocumentId Element::contentBackgroundEmojiId() const {
	return data()->contentBackgroundEmojiId();
}

auto Element::contentColorCollectible() const
-> const std::shared_ptr<Ui::ColorCollectible> & {
	return data()->contentColorCollectible();
}

QDateTime Element::dateTime() const {
	return _dateTime;
}

Media *Element::media() const {
	return _media.get();
}

Context Element::context() const {
	return _context;
}

int Element::y() const {
	return _y;
}

void Element::setY(int y) {
	_y = y;
}

void Element::refreshDataIdHook() {
}

void Element::clearSpecialOnlyEmoji() {
	if (!(_flags & Flag::SpecialOnlyEmoji)) {
		return;
	}
	history()->session().emojiStickersPack().remove(this);
	_flags &= ~Flag::SpecialOnlyEmoji;
}

void Element::checkSpecialOnlyEmoji() {
	if (data()->richPage()) {
		return;
	}
	if (history()->session().emojiStickersPack().add(this)) {
		_flags |= Flag::SpecialOnlyEmoji;
	}
}

void Element::hideSpoilers() {
	if (_text.hasSpoilers()) {
		_text.setSpoilerRevealed(false, anim::type::instant);
	}
	if (_media) {
		_media->hideSpoilers();
	}
	if (const auto rich = richpage()) {
		rich->article.hideSpoilers();
	}
}

void Element::customEmojiRepaint() {
	if (!(_flags & Flag::CustomEmojiRepainting)) {
		_flags |= Flag::CustomEmojiRepainting;
		history()->owner().requestViewRepaint(this);
	}
}

void Element::clearCustomEmojiRepaint() const {
	_flags &= ~Flag::CustomEmojiRepainting;
	data()->_flags &= ~MessageFlag::CustomEmojiRepainting;
}

void Element::prepareCustomEmojiPaint(const Ui::Text::String &text) const {
	if (!text.hasPersistentAnimation()) {
		return;
	}
	clearCustomEmojiRepaint();
	if (!(_flags & Flag::HeavyCustomEmoji)) {
		_flags |= Flag::HeavyCustomEmoji;
		history()->owner().registerHeavyViewPart(const_cast<Element*>(this));
	}
}

void Element::prepareCustomEmojiPaint(
		const Reactions::InlineList &reactions) const {
	if (!reactions.hasCustomEmoji()) {
		return;
	}
	clearCustomEmojiRepaint();
	if (!(_flags & Flag::HeavyCustomEmoji)) {
		_flags |= Flag::HeavyCustomEmoji;
		history()->owner().registerHeavyViewPart(const_cast<Element*>(this));
	}
}

void Element::repaint(QRect r) const {
	history()->owner().requestViewRepaint(this, r);
}

void Element::paintHighlight(
		QPainter &p,
		const PaintContext &context,
		int geometryHeight) const {
	if (context.highlight.opacity == 0.) {
		return;
	}
	const auto top = marginTop();
	const auto bottom = marginBottom();
	const auto fill = std::min(top, bottom);
	const auto skiptop = top - fill;
	const auto fillheight = fill + geometryHeight + fill;

	paintCustomHighlight(p, context, skiptop, fillheight, data());
}

void Element::paintSwipeReplyIcon(
		QPainter &p,
		const PaintContext &context,
		QRect g) const {
	constexpr auto kShiftRatio = 1.5;
	constexpr auto kBouncePart = 0.25;
	constexpr auto kActionClearance = 1.75;
	constexpr auto kStrokeWidth = 2.;
	constexpr auto kWaveWidth = 10.;
	const auto visible = g.intersected(context.area);
	if (visible.isEmpty()) {
		return;
	}
	const auto mirrored = !context.gestureHorizontal.inverted;
	const auto byBubble = (mirrored == hasRightLayout());
	const auto ratio = std::min(context.gestureHorizontal.ratio, 1.);
	const auto reachRatio = context.gestureHorizontal.reachRatio;
	const auto size = st::historyFastShareSize;
	const auto bubbleRight = mirrored
		? (width() - g.x())
		: rect::right(g);
	const auto nearAction = (rect::bottom(g) - rect::center(visible).y()
		< size * kActionClearance);
	const auto actionWidth = (byBubble && nearAction)
		? rightActionSize().value_or(QSize()).width()
		: 0;
	const auto skip = st::historySwipeIconSkip;
	const auto edge = width() + skip * (1. - ratio);
	const auto anchor = byBubble
		? std::min(edge, bubbleRight + actionWidth + skip * (1. - .7 * ratio))
		: edge;
	const auto shift = std::min(
		(size * kShiftRatio * context.gestureHorizontal.ratio),
		-1. * context.gestureHorizontal.translation);
	const auto top = (g.height() <= size)
		? g.y() + (g.height() - size) / 2
		: std::clamp(
			visible.y() + (visible.height() - size) / 2,
			g.y(),
			rect::bottom(g) - size);
	const auto rect = QRectF(anchor - shift, top, size, size);
	const auto center = rect::center(rect);
	const auto spanAngle = ratio * arc::kFullLength;
	const auto strokeWidth = style::ConvertFloatScale(kStrokeWidth);

	const auto reachScale = std::clamp(
		(reachRatio > kBouncePart)
			? (kBouncePart * 2 - reachRatio)
			: reachRatio,
		0.,
		1.);
	const auto foregroundArc = Window::Theme::IsNightMode()
		|| (context.st->surface() == Ui::ChatSurface::Page);
	auto pen = foregroundArc
		? QPen(anim::with_alpha(context.st->msgServiceFg()->c, 0.3))
		: QPen(context.st->msgServiceBg());
	pen.setWidthF(strokeWidth - (1. * (reachScale / kBouncePart)));
	const auto arcRect = rect - Margins(strokeWidth);
	p.save();
	if (mirrored) {
		p.translate(width(), 0);
		p.scale(-1., 1.);
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(context.st->msgServiceBg());
		p.setOpacity(ratio);
		const auto scale = 1. + 1. * reachScale;
		p.translate(center);
		p.scale(mirrored ? scale : -scale, scale);
		p.translate(-center);
		p.drawEllipse(rect);
		context.st->historyFastShareIcon().paintInCenter(p, rect);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawArc(arcRect, arc::kQuarterLength, spanAngle);
		// p.drawArc(arcRect, arc::kQuarterLength, spanAngle);
		if (reachRatio) {
			const auto w = style::ConvertFloatScale(kWaveWidth);
			p.setOpacity(ratio - reachRatio);
			p.drawArc(
				arcRect + Margins(reachRatio * reachRatio * w),
				arc::kQuarterLength,
				spanAngle);
		}
	}
	p.restore();
}

void Element::paintCustomHighlight(
		QPainter &p,
		const PaintContext &context,
		int y,
		int height,
		not_null<const HistoryItem*> item) const {
	const auto o = p.opacity();
	p.setOpacity(o * context.highlight.opacity);
	p.fillRect(0, y, width(), height, context.st->msgSelectOverlay());
	p.setOpacity(o);
}

bool Element::isUnderCursor() const {
	return _delegate->elementUnderCursor(this);
}

bool Element::isLastAndSelfMessage() const {
	if (!hasOutLayout() || data()->_history->peer->isSelf()) {
		return false;
	}
	if (const auto last = data()->_history->lastMessage()) {
		return last == data();
	}
	return false;
}

void Element::addVerticalMargins(int top, int bottom) {
	if (top || bottom) {
		AddComponents(ViewAddedMargins::Bit());
		const auto margins = Get<ViewAddedMargins>();
		margins->top = top;
		margins->bottom = bottom;
	} else {
		RemoveComponents(ViewAddedMargins::Bit());
	}
}

void Element::mediaHeightChanged(int delta) {
	adjustHeight(delta);
	history()->viewHeightAdjusted(this, delta);
}

void Element::setPendingResize() {
	_flags |= Flag::NeedsResize;
	if (_context == Context::History) {
		data()->_history->setHasPendingResizedItems();
	}
}

bool Element::pendingResize() const {
	return _flags & Flag::NeedsResize;
}

bool Element::isAttachedToPrevious() const {
	return _flags & Flag::AttachedToPrevious;
}

bool Element::isAttachedToNext() const {
	return _flags & Flag::AttachedToNext;
}

bool Element::isBubbleAttachedToPrevious() const {
	return _flags & Flag::BubbleAttachedToPrevious;
}

bool Element::isBubbleAttachedToNext() const {
	return _flags & Flag::BubbleAttachedToNext;
}

bool Element::isTopicRootReply() const {
	return _flags & Flag::TopicRootReply;
}

bool Element::hidesBottomInfo() const {
	return bubbleless()
		|| data()->isWelcomeTemplate()
		|| (data()->isFakeHistoryItem()
			&& context() == Context::MediaEditor);
}

ReplyKeyboard *Element::inlineReplyKeyboard() const {
	return (_context == Context::MediaEditor)
		? nullptr
		: _data->inlineReplyKeyboard();
}

bool Element::hasCommentsButton() const {
	return (_context != Context::MediaEditor)
		&& (_data->repliesAreComments() || _data->externalReply());
}

int Element::skipBlockWidth() const {
	if (hidesBottomInfo()) {
		return 0;
	}
	return st::msgDateSpace + infoWidth() - st::msgDateDelta.x();
}

int Element::skipBlockHeight() const {
	if (hidesBottomInfo()) {
		return 0;
	}
	return st::msgDateFont->height - st::msgDateDelta.y();
}

int Element::infoWidth() const {
	return 0;
}

int Element::bottomInfoFirstLineWidth() const {
	return 0;
}

bool Element::bottomInfoIsWide() const {
	return false;
}

bool Element::isHiddenByGroup() const {
	return _flags & Flag::HiddenByGroup;
}

bool Element::isHidden() const {
	return isHiddenByGroup() || PendingRemoval(data());
}

void Element::overrideMedia(std::unique_ptr<Media> media) {
	Expects(!history()->owner().groups().find(data()));

	_text = Ui::Text::String(st::msgMinWidth);
	invalidateTextSizeCache();

	_media = std::move(media);
	if (!pendingResize()) {
		history()->owner().requestViewResize(this);
	}
	_flags |= Flag::MediaOverriden;
}

void Element::overrideRightBadge(const QString &text, BadgeRole role) {
	if (text.isEmpty()) {
		if (Has<RightBadge>()) {
			Get<RightBadge>()->overridden = false;
			RemoveComponents(RightBadge::Bit());
		}
		return;
	}
	if (!Has<RightBadge>()) {
		AddComponents(RightBadge::Bit());
	}
	const auto badge = Get<RightBadge>();
	badge->overridden = true;
	badge->role = role;
	badge->tag.setMarkedText(
		st::defaultTextStyle,
		{ text },
		Ui::NameTextOptions());
	badge->boosts.clear();
	if (role == BadgeRole::User) {
		badge->width = badge->tag.maxWidth();
	} else {
		const auto &padding = st::msgTagBadgePadding;
		const auto tagTextWidth = badge->tag.maxWidth();
		const auto contentWidth = padding.left()
			+ tagTextWidth
			+ padding.right();
		const auto pillHeight = padding.top()
			+ st::msgFont->height
			+ padding.bottom();
		badge->width = std::max(contentWidth, pillHeight);
	}
}

not_null<PurchasedTag*> Element::enforcePurchasedTag() {
	if (const auto purchased = Get<PurchasedTag>()) {
		return purchased;
	}
	AddComponents(PurchasedTag::Bit());
	return Get<PurchasedTag>();
}

int Element::AdditionalSpaceForSelectionCheckbox(
		not_null<const Element*> view,
		QRect countedGeometry) {
	if (!view->hasOutLayout()
		|| view->delegate()->elementChatMode() == ElementChatMode::Wide) {
		return 0;
	}
	if (countedGeometry.isEmpty()) {
		countedGeometry = view->innerGeometry();
	}
	const auto diff = view->width()
		- (countedGeometry.x() + countedGeometry.width())
		- st::msgPadding.right()
		- st::msgSelectionOffset
		- view->rightActionSize().value_or(QSize()).width();
	return (diff < 0)
		? -(std::min(st::msgSelectionOffset, -diff))
		: 0;
}

void Element::refreshMedia(Element *replacing) {
	if (_flags & Flag::MediaOverriden) {
		return;
	}
	_flags &= ~Flag::HiddenByGroup;

	const auto item = data();
	if (!item->computeUnavailableReason().isEmpty()) {
		_media = nullptr;
		return;
	}
	if (const auto media = item->media()) {
		if (media->canBeGrouped()) {
			if (const auto group = history()->owner().groups().find(item)) {
				const auto filter = history()->hasPendingMessageRemoval()
					&& !history()->pendingClear();
				auto visible = HistoryItemsList();
				if (filter) {
					ranges::remove_copy_if(
						group->items,
						ranges::back_inserter(visible),
						PendingRemoval);
				}
				const auto &items = filter ? visible : group->items;
				if (items.empty() || items.front() != item) {
					_media = nullptr;
					_flags |= Flag::HiddenByGroup;
				} else if (items.size() == 1) {
					_media = media->createView(this, replacing);
				} else {
					_media = std::make_unique<GroupedMedia>(this, items);
					if (!pendingResize()) {
						history()->owner().requestViewResize(this);
					}
				}
				return;
			}
		}
		_media = media->createView(this, replacing);
	} else if (item->Has<HistoryServiceGramTransfer>()) {
		_media = CreateGramTransferMedia(this, replacing);
	} else if (item->showSimilarChannels()) {
		_media = std::make_unique<SimilarChannels>(this);
	} else if (isOnlyCustomEmoji()
		&& Core::App().settings().largeEmoji()
		&& !item->isSponsored()) {
		_media = std::make_unique<UnwrappedMedia>(
			this,
			std::make_unique<CustomEmoji>(this, onlyCustomEmoji()));
	} else if (isIsolatedEmoji()
		&& Core::App().settings().largeEmoji()
		&& !item->isSponsored()) {
		const auto emoji = isolatedEmoji();
		const auto emojiStickers = &history()->session().emojiStickersPack();
		const auto skipPremiumEffect = false;
		if (const auto sticker = emojiStickers->stickerForEmoji(emoji)) {
			auto content = std::make_unique<Sticker>(
				this,
				sticker.document,
				skipPremiumEffect,
				replacing,
				sticker.replacements);
			content->setEmojiSticker();
			_media = std::make_unique<UnwrappedMedia>(
				this,
				std::move(content));
		} else {
			_media = std::make_unique<UnwrappedMedia>(
				this,
				std::make_unique<LargeEmoji>(this, emoji));
		}
	} else if (const auto nfr = item->Get<HistoryServiceNoForwardsRequest>()
		; nfr && (!nfr->expired || nfr->actionTaken)) {
		_media = std::make_unique<MediaGeneric>(
			this,
			GenerateNoForwardsRequestMedia(this, nfr),
			MediaGenericDescriptor{
				.maxWidth = st::chatSuggestInfoWidth,
				.service = true,
				.hideServiceText = true,
			});
	} else if (const auto decision = item->Get<HistoryServiceSuggestDecision>()) {
		_media = std::make_unique<MediaGeneric>(
			this,
			GenerateSuggestDecisionMedia(this, decision),
			MediaGenericDescriptor{
				.maxWidth = st::chatSuggestInfoWidth,
				.fullAreaLink = decision->lnk,
				.service = true,
				.hideServiceText = true,
			});
	} else if (const auto added = item->Get<HistoryServiceCommunityAdded>()) {
		if (!added->community && added->communityId) {
			// Resolve lazily in case the channel loaded after parse time.
			added->community = history()->owner().channelLoaded(
				added->communityId);
		}
		if (added->community) {
			_media = std::make_unique<MediaGeneric>(
				this,
				GenerateCommunityAddedMedia(this, added->community),
				MediaGenericDescriptor{
					.maxWidth = st::msgServiceGiftBoxSize.width(),
					.service = true,
					.hideServiceText = true,
				});
		} else {
			_media = nullptr;
		}
	} else if (item->isLegacyMessage() && !item->richPage()) {
		_media = std::make_unique<UnsupportedNotice>(this);
	} else {
		_media = nullptr;
	}
}

HistoryItem *Element::textItem() const {
	return _textItem;
}

Ui::Text::IsolatedEmoji Element::isolatedEmoji() const {
	return _text.toIsolatedEmoji();
}

Ui::Text::OnlyCustomEmoji Element::onlyCustomEmoji() const {
	return _text.toOnlyCustomEmoji();
}

void Element::skipInactiveTextAppearing() {
	if (pendingResize()) {
		// This message isn't displayed right now,
		// so we can skip text animation.
		if (const auto appearing = Get<TextAppearing>()) {
			appearing->widthAnimation.stop();
			appearing->heightAnimation.stop();
			appearing->shownLine = kMaxShownLine;
			appearing->shownWidth
				= appearing->shownHeight
				= appearing->revealedLineWidth
				= 0;
			appearing->geometryValid = false;
		}
	}
}

const Ui::Text::String &Element::text() const {
	return _text;
}

HistoryMessageRichPage *Element::richpage() {
	return Get<HistoryMessageRichPage>();
}

const HistoryMessageRichPage *Element::richpage() const {
	return const_cast<Element*>(this)->richpage();
}

OnlyEmojiAndSpaces Element::isOnlyEmojiAndSpaces() const {
	if (data()->Has<HistoryMessageTranslation>()) {
		return OnlyEmojiAndSpaces::No;
	} else if (!_text.isEmpty()) {
		return _text.hasNotEmojiAndSpaces()
			? OnlyEmojiAndSpaces::No
			: OnlyEmojiAndSpaces::Yes;
	} else if (data()->originalText().empty()) {
		return OnlyEmojiAndSpaces::Yes;
	} else {
		return OnlyEmojiAndSpaces::Unknown;
	}
}

int Element::richPageWidthFor(int textWidth) const {
	const auto &padding = bubblePadding();
	return textWidth + padding.left() + padding.right();
}

int Element::textHeightFor(int textWidth) const {
	constexpr auto kMaxWidth = (1 << 16) - 1;
	if (textWidth <= 0 || textWidth > kMaxWidth) {
		return 0;
	}
	const_cast<Element*>(this)->validateText();
	if (_textWidth != textWidth) {
		_textWidth = textWidth;
		if (const auto rich = const_cast<Element*>(this)->richpage()) {
			const auto articleHeight = rich->article.resizeGetHeight(
				richPageWidthFor(textWidth));
			const auto skips = rich->edgeSkips();
			_textHeight = skips.top()
				+ articleHeight
				+ skips.bottom()
				+ ((_text.hasSkipBlock() && !rich->article.hasSkipBlock())
					? skipBlockHeight()
					: 0);
			rich->article.setVisibleTopBottom(0, articleHeight);
			_textRealWidth = std::clamp(
				rich->article.lastLayoutWidth(),
				0,
				kMaxWidth);
			const auto next = rich->article.nextFormattedDateUpdate();
			if (next && next != rich->registeredFormattedDateUpdate) {
				rich->registeredFormattedDateUpdate = next;
				history()->session().data().registerFormattedDateUpdate(
					next,
					const_cast<Element*>(this));
			}
		} else {
			const auto result = _text.countSize(textWidth);
			_textRealWidth = std::clamp(result.width(), 0, kMaxWidth);
			_textHeight = result.height();
		}
	}
	return _textHeight;
}

auto Element::contextDependentServiceText() -> TextWithLinks {
	const auto item = data();
	if (item->Has<HistoryServiceGramTransfer>()) {
		auto prepared = item->prepareGramTransferText(false);
		return { std::move(prepared.text), std::move(prepared.links) };
	}
	const auto info = item->Get<HistoryServiceTopicInfo>();
	if (!info) {
		return {};
	}
	if (_context == Context::Replies) {
		if (info->created()) {
			return { { tr::lng_action_topic_created_inside(tr::now) } };
		}
		return {};
	} else if (info->created()) {
		return{};
	}
	const auto peerId = item->history()->peer->id;
	const auto topicRootId = item->topicRootId();
	if (!peerIsChannel(peerId)) {
		return {};
	}
	const auto from = item->from();
	const auto topicUrl = UrlClickHandler::EncodeInternalWrappedUrl(
		u"https://t.me/c/%1/%2"_q
			.arg(peerToChannel(peerId).bare)
			.arg(topicRootId.bare));
	const auto fromLink = [&](int index) {
		return tr::link(from->name(), index);
	};
	const auto placeholderLink = [&] {
		const auto linkText = history()->peer->isBot()
			? tr::lng_action_topic_bot_thread(tr::now)
			: tr::lng_action_topic_placeholder(tr::now);
		return tr::link(linkText, topicUrl);
	};
	const auto wrapTopic = [&](
			const QString &title,
			std::optional<DocumentId> iconId) {
		return tr::link(
			Data::ForumTopicIconWithTitle(
				topicRootId,
				iconId.value_or(0),
				title),
			topicUrl);
	};
	const auto wrapParentTopic = [&] {
		const auto forum = history()->asForum();
		if (!forum || forum->topicDeleted(topicRootId)) {
			return wrapTopic(
				tr::lng_deleted_message(tr::now),
				std::nullopt);
		} else if (const auto topic = forum->topicFor(topicRootId)) {
			return wrapTopic(topic->title(), topic->iconId());
		} else {
			forum->requestTopic(topicRootId, crl::guard(this, [=] {
				itemTextUpdated();
				history()->owner().requestViewResize(this);
			}));
			return wrapTopic(
				tr::lng_profile_loading(tr::now),
				std::nullopt);
		}
	};

	if (info->closed) {
		return {
			tr::lng_action_topic_closed_by(
				tr::now,
				lt_from,
				fromLink(1),
				lt_topic,
				wrapParentTopic(),
				tr::marked),
			{ from->createOpenLink() },
		};
	} else if (info->reopened) {
		return {
			tr::lng_action_topic_reopened_by(
				tr::now,
				lt_from,
				fromLink(1),
				lt_topic,
				wrapParentTopic(),
				tr::marked),
			{ from->createOpenLink() },
		};
	} else if (info->hidden) {
		return {
			tr::lng_action_topic_hidden(
				tr::now,
				lt_topic,
				wrapParentTopic(),
				tr::marked),
		};
	} else if (info->unhidden) {
		return {
			tr::lng_action_topic_unhidden(
				tr::now,
				lt_topic,
				wrapParentTopic(),
				tr::marked),
		};
	} else if (info->renamed) {
		return {
			tr::lng_action_topic_renamed(
				tr::now,
				lt_from,
				fromLink(1),
				lt_link,
				placeholderLink(),
				lt_title,
				wrapTopic(
					info->title,
					(info->reiconed
						? info->iconId
						: std::optional<DocumentId>())),
				tr::marked),
			{ from->createOpenLink() },
		};
	} else if (info->reiconed) {
		if (const auto iconId = info->iconId) {
			return {
				tr::lng_action_topic_icon_changed(
					tr::now,
					lt_from,
					fromLink(1),
					lt_link,
					placeholderLink(),
					lt_emoji,
					Data::SingleCustomEmoji(iconId),
					tr::marked),
				{ from->createOpenLink() },
			};
		} else {
			return {
				tr::lng_action_topic_icon_removed(
					tr::now,
					lt_from,
					fromLink(1),
					lt_link,
					placeholderLink(),
					tr::marked),
				{ from->createOpenLink() },
			};
		}
	} else {
		return {};
	}
}

void Element::validateText() {
	const auto clearRichPage = [&] {
		if (const auto rich = richpage()) {
			const auto heavy = rich->article.hasHeavyPart();
			ClickHandler::clearActive(this);
			RemoveComponents(0
				| HistoryMessageRichPage::Bit()
				| InstantViewMediaRuntime::Bit());
			invalidateTextSizeCache();
			if (heavy) {
				checkHeavyPart();
			}
		}
	};
	const auto ensureRichPage = [&](
			std::shared_ptr<const Iv::RichPage> page) {
		const auto message = dynamic_cast<Message*>(this);
		if (!message || !page) {
			clearRichPage();
			return;
		}
		auto collapsed = Iv::Markdown::MarkdownArticleCollapsed();
		if (const auto carried = Get<HistoryMessageRichPageCollapsed>()) {
			collapsed = std::move(carried->collapsed);
			RemoveComponents(HistoryMessageRichPageCollapsed::Bit());
		}
		if (!Has<HistoryMessageRichPage>()) {
			AddComponents(0
				| HistoryMessageRichPage::Bit()
				| InstantViewMediaRuntime::Bit());
		}
		const auto runtime = Get<HistoryMessageRichPage>();
		const auto needsBinding = (runtime->article.mediaBlockHost()
			!= runtime->host.get());
		const auto needsHighlightSubscription = !runtime->highlightReadyLifetime;
		if (needsBinding || needsHighlightSubscription) {
			const auto weak = base::make_weak(message);
			runtime->host->owner = weak;
			if (needsBinding) {
				runtime->article.setMediaBlockHost(runtime->host.get());
				runtime->article.setTextRepaintCallbacks(
					[weak] {
						if (const auto owner = weak.get()) {
							owner->requestRichPageRepaint(QRect());
						}
					},
					[weak](QRect articleRect) {
						if (const auto owner = weak.get()) {
							owner->requestRichPageRepaint(articleRect);
						}
					},
					[weak](const ClickContext &context) {
						const auto owner = weak.get();
						if (context.button != Qt::LeftButton || !owner) {
							return false;
						}
						owner->history()->owner().registerShownSpoiler(owner);
						return true;
					});
			}
		}
		if (needsHighlightSubscription) {
			Spellchecker::HighlightReady(
			) | rpl::on_next([weak = runtime->host->owner](
					Spellchecker::HighlightProcessId processId) {
				if (const auto owner = weak.get()) {
					if (const auto rich = owner->richpage()) {
						if (rich->article.highlightProcessDone(processId)) {
							owner->requestRichPageRepaint(QRect());
						}
					}
				}
			}, runtime->highlightReadyLifetime);
		}
		if (runtime->page == page && runtime->mediaRuntime) {
			return;
		}
		const auto heavy = runtime->article.hasHeavyPart();
		const auto &layoutSt = st::messageMarkdown;
		const auto session = &history()->session();
		const auto richLimits = Iv::ResolveRichMessageLimits(session);
		runtime->page = std::move(page);
		runtime->mediaRuntime = Iv::CreateMessageMediaRuntime(
			session,
			not_null<Element*>{ this },
			[](QString) {}, // openChannel
			[](QString) {}); // joinChannel
		auto prepared = Iv::Markdown::TryPrepareNativeInstantView({
			.richPage = runtime->page,
			.mediaRuntime = runtime->mediaRuntime,
			.dimensionsOverride = Iv::Markdown::CaptureMarkdownPrepareDimensions(
				layoutSt),
			.tableRenderLimits = Iv::Markdown::PrepareTableRenderLimitsForRichMessage(
				richLimits),
			.unsupportedBlockNotices = true,
			.disableButtons = _textItem->hideLinks(),
		});
		if (!prepared.supported()) {
			clearRichPage();
			if (data()->isLegacyMessage() && !_media) {
				_media = std::make_unique<UnsupportedNotice>(this);
			}
			return;
		}
		if (prepared.buttonsDisabled) {
			data()->setHasHiddenLinks(true);
			_textItem->setHasHiddenLinks(true);
		}
		ClickHandler::clearActive(this);
		if (collapsed.empty()) {
			collapsed = runtime->article.collapsed();
		}
		Iv::Markdown::RestoreCollapsed(&prepared.content, collapsed);
		runtime->article.setContent(std::move(prepared.content));
		runtime->hasUnsupportedBlocks
			= runtime->article.hasUnsupportedNotices();
		if (!runtime->hasUnsupportedBlocks) {
			runtime->tornEdges = nullptr;
		}
		runtime->handler = nullptr;
		runtime->handlerTaskItem = std::nullopt;
		runtime->handlerPreparedLink = std::nullopt;
		runtime->handlerMediaActivation = {};
		runtime->handlerPlaceholderId = {};
		runtime->handlerPlaceholderPoint = QPoint();
		runtime->pressedPlaceholderId = {};
		runtime->pressedPlaceholderHandler = nullptr;
		runtime->handlerButtonRow = {};
		runtime->handlerButtonRowHandler = nullptr;
		runtime->pressedButtonRow = {};
		runtime->pressedButtonRowHandler = nullptr;
		runtime->handlerInlineButtonPoint = std::nullopt;
		runtime->handlerInlineButtonHandler = nullptr;
		runtime->pressedInlineButtonHandler = nullptr;
		invalidateTextSizeCache();
		if (heavy) {
			checkHeavyPart();
		}
	};
	const auto item = data();
	const auto media = item->media();
	const auto storyMention = media && media->storyMention();
	const auto storyExpired = media && media->storyExpired();
	const auto storyUnsupported = media && media->storyUnsupported();
	if (storyExpired || storyUnsupported) {
		_media = nullptr;
		_textItem = item;
		clearRichPage();
		if (!storyMention) {
			if (_text.isEmpty() || unavailableReasonShown()) {
				setTextWithLinks(tr::italic(storyUnsupported
					? tr::lng_stories_unsupported(tr::now)
					: tr::lng_forwarded_story_expired(tr::now)));
			}
			return;
		}
	}

	// Albums may show text of a different item than the parent one.
	// Media::itemForText may initialize data within the object.
	_textItem = _media ? _media->itemForText() : item.get();

	const auto unavailable = (_textItem && !(_flags & Flag::ServiceMessage))
		? item->computeUnavailableReason()
		: QString();
	if (!unavailable.isEmpty()) {
		if (!unavailableReasonShown()) {
			setTextWithLinks(tr::italic(unavailable));
			_flags |= Flag::UnavailableReasonShown;
		}
		_flags &= ~Flag::SummaryShown;
		clearRichPage();
		return;
	}

	const auto &summary = item->summaryEntry();
	const auto summaryShownWas = (_flags & Flag::SummaryShown) != 0;
	const auto summaryShownNow = !summary.result.empty() && summary.shown;
	const auto summaryShownChanged = (summaryShownWas != summaryShownNow);
	if (summaryShownNow) {
		_flags |= Flag::SummaryShown;
		if (summaryShownChanged) {
			setTextWithLinks(summary.result);
		}
		clearRichPage();
		return;
	} else {
		_flags &= ~Flag::SummaryShown;
	}

	if (!_textItem) {
		if (!_text.isEmpty()) {
			setTextWithLinks({});
		}
		clearRichPage();
		return;
	}
	if (const auto log = Get<LogEntryOriginal>(); log && log->combined) {
		if (_text.isEmpty()
			|| unavailableReasonShown()
			|| summaryShownChanged) {
			setTextWithLinks(AdminLog::ComparisonText(item));
		}
		clearRichPage();
		return;
	}
	const auto &text = _textItem->_text;
	if (!summaryShownChanged
		&& !unavailableReasonShown()
		&& _text.isEmpty() == text.empty()) {
	} else if (_flags & Flag::ServiceMessage) {
		const auto contextDependentText = contextDependentServiceText();
		const auto &markedText = contextDependentText.text.empty()
			? text
			: contextDependentText.text;
		const auto &customLinks = contextDependentText.text.empty()
			? _textItem->customTextLinks()
			: contextDependentText.links;
		setTextWithLinks(markedText, customLinks);

		if (const auto done = item->Get<HistoryServiceTodoCompletions>()) {
			if (!done->completed.empty() && !done->incompleted.empty()) {
				const auto todoItemId = (done->incompleted.size() == 1)
					? done->incompleted.front()
					: 0;
				setServicePreMessage(
					item->composeTodoIncompleted(done),
					JumpToMessageClickHandler(
						(done->peerId
							? history()->owner().peer(done->peerId)
							: history()->peer),
						done->msgId,
						item->fullId(),
						{ .todoItemId = todoItemId }));
			} else {
				setServicePreMessage({});
			}
		}
	} else {
		setTextWithLinks(_textItem->translatedTextWithLocalEntities());
	}
	ensureRichPage((_flags & Flag::ServiceMessage)
		? nullptr
		: _textItem->translatedRichPage());
}

void Element::setTextWithLinks(
		const TextWithEntities &text,
		const std::vector<ClickHandlerPtr> &links) {
	_flags &= ~Flag::UnavailableReasonShown;
	const auto context = Core::TextContext({
		.session = &history()->session(),
		.repaint = [=] { customEmojiRepaint(); },
	});
	if (_flags & Flag::ServiceMessage) {
		const auto &options = Ui::ItemTextServiceOptions();
		_text.setMarkedText(st::serviceTextStyle, text, options, context);
		auto linkIndex = 0;
		for (const auto &link : links) {
			// Link indices start with 1.
			_text.setLink(++linkIndex, link);
		}
	} else {
		const auto item = data();
		const auto &options = Ui::ItemTextOptions(item);
		clearSpecialOnlyEmoji();
		_text.setMarkedText(st::messageTextStyle, text, options, context);
		if (!item->_text.empty() && _text.isEmpty()){
			// If server has allowed some text that we've trim-ed entirely,
			// just replace it with something so that UI won't look buggy.
			_text.setMarkedText(
				st::messageTextStyle,
				{ u":-("_q },
				Ui::ItemTextOptions(item));
		}
		if (!item->media()) {
			checkSpecialOnlyEmoji();
			refreshMedia(nullptr);
		}
	}
	InitElementTextPart(this, _text);
	if (const auto next = _text.nextFormattedDateUpdate()) {
		history()->session().data().registerFormattedDateUpdate(next, this);
	}
	invalidateTextSizeCache();
}

void Element::validateTextSkipBlock(bool has, int width, int height) {
	validateText();
	if (!has) {
		if (_text.removeSkipBlock()) {
			invalidateTextSizeCache();
		}
	} else if (_text.updateSkipBlock(width, height)) {
		invalidateTextSizeCache();
	}
}

void Element::validateInlineKeyboard(HistoryMessageReplyMarkup *markup) {
	if (!markup
		|| markup->inlineKeyboard
		|| markup->hiddenBy(data()->media())) {
		return;
	}
	const auto item = data();
	if (item->hideInlineKeyboard()) {
		item->setHasHiddenLinks(true);
		return;
	}
	markup->inlineKeyboard = std::make_unique<ReplyKeyboard>(
		item,
		std::make_unique<KeyboardStyle>(
			st::msgBotKbButton,
			[=] { item->history()->owner().requestItemRepaint(item); }));
}

void Element::previousInBlocksChanged() {
	recountThreadBarInBlocks();
	recountDisplayDateInBlocks();
	recountAttachToPreviousInBlocks();
}

void Element::nextInBlocksRemoved() {
	setAttachToNext(false);
}

bool Element::markSponsoredViewed(int shownFromTop) const {
	const auto sponsoredTextTop = height()
		- st::msgPadding.bottom()
		- st::historyViewButtonHeight;
	return shownFromTop >= sponsoredTextTop;
}

void Element::refreshDataId() {
	if (const auto media = this->media()) {
		media->refreshParentId(data());
	}
	refreshDataIdHook();
}

bool Element::computeIsAttachToPrevious(not_null<Element*> previous) {
	const auto mayBeAttached = [](not_null<Element*> view) {
		const auto item = view->data();
		return !item->isService()
			&& !item->isEmpty()
			&& !item->isSponsored()
			&& !item->isPostHidingAuthor()
			&& !item->isGuestChatBotMessage()
			&& (!item->history()->peer->isMegagroup()
				|| !view->hasOutLayout()
				|| !item->from()->isChannel());
	};
	const auto item = data();
	if (!Has<DateBadge>()
		&& !Has<UnreadBar>()
		&& !Has<ServicePreMessage>()
		&& !Has<ForumThreadBar>()) {
		const auto prev = previous->data();
		const auto previousMarkup = prev->inlineReplyMarkup();
		const auto ignoresDateGap = (_context == Context::WelcomeMessages);
		const auto sameReceiver = [&] {
			if (!item->isEphemeral()
				|| !prev->isEphemeral()
				|| !item->out()
				|| !prev->out()) {
				return true;
			}
			if (item->isSending() || prev->isSending()) {
				return true;
			}
			const auto &ephemeral
				= item->history()->session().ephemeralMessages();
			const auto idA = ephemeral.receiverId(item);
			const auto idB = ephemeral.receiverId(prev);
			if (idA && idB) {
				return (idA == idB);
			}
			return (ephemeral.replyReceiver(item)
				== ephemeral.replyReceiver(prev));
		};
		const auto sameAnchored = [&] {
			const auto &ephemeral
				= item->history()->session().ephemeralMessages();
			return (ephemeral.anchored(item) == ephemeral.anchored(prev));
		};
		const auto possible = (ignoresDateGap
				|| (std::abs(prev->date() - item->date())
					< kAttachMessageToPreviousSecondsDelta))
			&& (item->isEphemeral() == prev->isEphemeral())
			&& mayBeAttached(this)
			&& mayBeAttached(previous)
			&& (!previousMarkup || previousMarkup->hiddenBy(prev->media()))
			&& (item->topicRootId() == prev->topicRootId())
			&& sameReceiver()
			&& sameAnchored();
		if (possible) {
			const auto forwarded = item->Get<HistoryMessageForwarded>();
			const auto prevForwarded = prev->Get<HistoryMessageForwarded>();
			const auto peer = item->history()->peer;
			if (peer->isSelf()
				|| peer->isRepliesChat()
				|| peer->isVerifyCodes()
				|| (forwarded && forwarded->imported)
				|| (prevForwarded && prevForwarded->imported)) {
				return IsAttachedToPreviousInSavedMessages(
					prev,
					prevForwarded,
					item,
					forwarded);
			} else if (prev->from() != item->from()) {
			    return false;
			} else if (!item->author()->isMegagroup()) {
				return true;
			}
			const auto rank = [&](not_null<HistoryItem*> item) {
			    const auto msgsigned = item->Get<HistoryMessageSigned>();
				return (msgsigned && msgsigned->isAnonymousRank)
					? msgsigned->author
					: QString();
			};
			return rank(item) == rank(prev);
		}
	}
	return false;
}

ClickHandlerPtr Element::fromLink() const {
	if (_fromLink) {
		return _fromLink;
	}
	const auto item = data();
	if (const auto from = displayFrom()) {
		_fromLink = std::make_shared<LambdaClickHandler>([=](
				ClickContext context) {
			if (context.button != Qt::LeftButton) {
				return;
			}
			const auto my = context.other.value<ClickHandlerContext>();
			const auto session = &from->session();
			if (const auto window = ContextOrSessionWindow(my, session)) {
				window->showPeerInfo(from);
			}
		});
		_fromLink->setProperty(kPeerLinkPeerIdProperty, from->id.value);
		return _fromLink;
	}
	if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
		if (forwarded->imported) {
			static const auto imported = std::make_shared<LambdaClickHandler>([](
					ClickContext context) {
				const auto my = context.other.value<ClickHandlerContext>();
				const auto weak = my.sessionWindow;
				if (const auto strong = weak.get()) {
					strong->showToast(tr::lng_forwarded_imported(tr::now));
				}
			});
			return imported;
		}
	}
	_fromLink = HiddenSenderInfo::ForwardClickHandler();
	return _fromLink;
}

void Element::createUnreadBar(rpl::producer<QString> text) {
	if (!AddComponents(UnreadBar::Bit())) {
		return;
	}
	const auto bar = Get<UnreadBar>();
	std::move(
		text
	) | rpl::on_next([=](const QString &text) {
		if (const auto bar = Get<UnreadBar>()) {
			bar->init(text);
		}
	}, bar->lifetime);
	if (data()->mainView() == this) {
		recountAttachToPreviousInBlocks();
	}
	history()->owner().requestViewResize(this);
}

void Element::destroyUnreadBar() {
	if (!Has<UnreadBar>()) {
		return;
	}
	RemoveComponents(UnreadBar::Bit());
	if (data()->mainView() == this) {
		recountAttachToPreviousInBlocks();
	}
	history()->owner().requestViewResize(this);
}

int Element::displayedDateHeight() const {
	if (auto date = Get<DateBadge>()) {
		return date->height();
	}
	return 0;
}

bool Element::displayDate() const {
	return Has<DateBadge>();
}

bool Element::isInOneDayWithPrevious() const {
	return !data()->isEmpty() && !displayDate();
}

bool Element::displayForumThreadBar() const {
	return Has<ForumThreadBar>();
}

bool Element::isInOneBunchWithPrevious() const {
	return !data()->isEmpty() && !displayForumThreadBar();
}

void Element::recountAttachToPreviousInBlocks() {
	if (isHidden() || data()->isEmpty()) {
		if (const auto next = nextDisplayedInBlocks()) {
			next->recountAttachToPreviousInBlocks();
		} else if (const auto previous = previousDisplayedInBlocks()) {
			previous->setAttachToNext(false);
		}
		return;
	}
	auto attachToPrevious = false;
	const auto previous = previousDisplayedInBlocks();
	if (previous) {
		attachToPrevious = computeIsAttachToPrevious(previous);
		previous->setAttachToNext(attachToPrevious, this);
	}
	setAttachToPrevious(attachToPrevious, previous);
}

void Element::recountThreadBarInBlocks() {
	const auto enabled = history()->hasForumThreadBars()
		|| data()->savedSublist();
	refreshForumThreadBar(
		enabled ? previousDisplayedInBlocks() : nullptr,
		enabled);
}

void Element::refreshForumThreadBar(Element *previous, bool enabled) {
	if (!enabled) {
		if (Has<ForumThreadBar>()) {
			RemoveComponents(ForumThreadBar::Bit());
			setPendingResize();
		}
		return;
	}
	const auto item = data();
	const auto topic = item->topic();
	const auto sublist = item->savedSublist();
	const auto offThread = !topic
		&& previous
		&& item->history()->peer->isForum()
		&& Data::IsBotCreatesTopics(item->history()->peer)
		&& item->topicRootId() == Data::ForumTopic::kGeneralId
		&& previous->data()->topicRootId() != Data::ForumTopic::kGeneralId;
	const auto parentChat = offThread
		? item->history()->peer.get()
		: (topic && topic->peer()->useSubsectionTabs())
		? topic->peer().get()
		: sublist
		? sublist->parentChat()
		: nullptr;
	const auto barThread = [&]() -> Data::Thread* {
		if (!parentChat
			|| isHidden()
			|| item->isEmpty()
			|| item->isSponsored()) {
			return nullptr;
		}
		if (offThread) {
			return item->history();
		}
		if (previous) {
			const auto prev = previous->data();
			if (const auto prevTopic = prev->topic()) {
				if (topic && prevTopic->rootId() == topic->rootId()) {
					return nullptr;
				}
			} else if (const auto prevSublist = prev->savedSublist()) {
				if (sublist
					&& prevSublist->sublistPeer() == sublist->sublistPeer()) {
					return nullptr;
				}
			}
		}
		return topic
			? (Data::Thread*)topic
			: (sublist && sublist->sublistPeer() != parentChat)
			? (Data::Thread*)sublist
			: nullptr;
	}();
	const auto bar = Get<ForumThreadBar>();
	if (barThread && (!bar || bar->thread.get() != barThread)) {
		AddComponents(ForumThreadBar::Bit());
		Get<ForumThreadBar>()->init(parentChat, barThread);
		setPendingResize();
	} else if (!barThread && bar) {
		RemoveComponents(ForumThreadBar::Bit());
		setPendingResize();
	}
}

void Element::recountDisplayDateInBlocks() {
	setDisplayDate([&] {
		const auto item = data();
		if (isHidden() || item->isEmpty()) {
			return false;
		}
		if (item->isSponsored()) {
			return false;
		}

		if (const auto previous = previousDisplayedInBlocks()) {
			const auto prev = previous->data();
			return prev->hideDisplayDate()
				|| (previous->dateTime().date() != dateTime().date());
		}
		return true;
	}());
}

QSize Element::countOptimalSize() {
	_flags &= ~Flag::NeedsResize;
	return performCountOptimalSize();
}

QSize Element::countCurrentSize(int newWidth) {
	if (PendingRemoval(data())) {
		_flags &= ~Flag::NeedsResize;
		return QSize(newWidth, 0);
	}
	if (_flags & Flag::NeedsResize) {
		initDimensions();
	}
	return performCountCurrentSize(newWidth);
}

bool Element::countIsTopicRootReply() const {
	const auto item = data();
	if (!item->history()->isForum()) {
		return false;
	}
	const auto replyTo = item->replyToId();
	return !replyTo || (item->topicRootId() == replyTo);
}

void Element::setDisplayDate(bool displayDate) {
	const auto item = data();
	if (item->hideDisplayDate()) {
		displayDate = false;
	}
	if (displayDate && !Has<DateBadge>()) {
		AddComponents(DateBadge::Bit());
		Get<DateBadge>()->init(
			ItemDateText(item, (_flags & Flag::ScheduledUntilOnline)));
		setPendingResize();
	} else if (!displayDate && Has<DateBadge>()) {
		RemoveComponents(DateBadge::Bit());
		setPendingResize();
	}
}

void Element::refreshEphemeralBadge() {
	const auto shown = (data()->isEphemeral()
			|| _context == Context::WelcomeMessages)
		&& !isAttachedToPrevious();
	if (shown && !Has<EphemeralBadge>()) {
		AddComponents(EphemeralBadge::Bit());
		setPendingResize();
	} else if (!shown && Has<EphemeralBadge>()) {
		RemoveComponents(EphemeralBadge::Bit());
		setPendingResize();
	}
}

void Element::setServicePreMessage(
		PreparedServiceText text,
		ClickHandlerPtr fullClickHandler,
		std::unique_ptr<Media> media) {
	if (!text.text.empty() || media) {
		AddComponents(ServicePreMessage::Bit());
		const auto service = Get<ServicePreMessage>();
		service->init(
			this,
			std::move(text),
			std::move(fullClickHandler),
			std::move(media),
			false);
		setPendingResize();
	} else if (Has<ServicePreMessage>()) {
		RemoveComponents(ServicePreMessage::Bit());
		setPendingResize();
	}
}

void Element::setServicePostMessage(
		PreparedServiceText text,
		ClickHandlerPtr fullClickHandler,
		std::unique_ptr<Media> media) {
	if (!text.text.empty() || media) {
		AddComponents(ServicePreMessage::Bit());
		const auto service = Get<ServicePreMessage>();
		service->init(
			this,
			std::move(text),
			std::move(fullClickHandler),
			std::move(media),
			true);
		setPendingResize();
	} else if (Has<ServicePreMessage>()) {
		RemoveComponents(ServicePreMessage::Bit());
		setPendingResize();
	}
}

void Element::setAttachToNext(bool attachToNext, Element *next) {
	Expects(next || !attachToNext);

	auto pending = false;
	if (attachToNext && !(_flags & Flag::AttachedToNext)) {
		_flags |= Flag::AttachedToNext;
		pending = true;
	} else if (!attachToNext && (_flags & Flag::AttachedToNext)) {
		_flags &= ~Flag::AttachedToNext;
		pending = true;
	}
	const auto bubble = attachToNext && !next->unwrapped();
	if (bubble && !(_flags & Flag::BubbleAttachedToNext)) {
		_flags |= Flag::BubbleAttachedToNext;
		pending = true;
	} else if (!bubble && (_flags & Flag::BubbleAttachedToNext)) {
		_flags &= ~Flag::BubbleAttachedToNext;
		pending = true;
	}
	if (pending) {
		setPendingResize();
	}
}

void Element::setAttachToPrevious(bool attachToPrevious, Element *previous) {
	Expects(previous || !attachToPrevious);

	auto pending = false;
	if (attachToPrevious && !(_flags & Flag::AttachedToPrevious)) {
		_flags |= Flag::AttachedToPrevious;
		pending = true;
	} else if (!attachToPrevious && (_flags & Flag::AttachedToPrevious)) {
		_flags &= ~Flag::AttachedToPrevious;
		pending = true;
	}
	const auto bubble = attachToPrevious && !previous->unwrapped();
	if (bubble && !(_flags & Flag::BubbleAttachedToPrevious)) {
		_flags |= Flag::BubbleAttachedToPrevious;
		pending = true;
	} else if (!bubble && (_flags & Flag::BubbleAttachedToPrevious)) {
		_flags &= ~Flag::BubbleAttachedToPrevious;
		pending = true;
	}
	if (pending) {
		setPendingResize();
	}
	refreshEphemeralBadge();
}

bool Element::displayFromPhoto() const {
	return false;
}

bool Element::hasFromPhoto() const {
	return false;
}

bool Element::hasFromName() const {
	return false;
}

bool Element::displayReply() const {
	return headerReply() != nullptr;
}

const Reply *Element::headerReply() const {
	return bubbleless() ? nullptr : Get<Reply>();
}

bool Element::displayFromName() const {
	return false;
}

TopicButton *Element::displayedTopicButton() const {
	return nullptr;
}

bool Element::displayForwardedFrom() const {
	return false;
}

const HistoryMessageForwarded *Element::headerForwarded() const {
	return (bubbleless() && !displayForwardedFrom())
		? nullptr
		: data()->Get<HistoryMessageForwarded>();
}

bool Element::hasOutLayout() const {
	return false;
}

bool Element::hasRightLayout() const {
	return hasOutLayout()
		&& (_delegate->elementChatMode() != ElementChatMode::Wide);
}

bool Element::drawBubble() const {
	return false;
}

bool Element::hasBubble() const {
	return false;
}

bool Element::unwrapped() const {
	return true;
}

std::optional<QSize> Element::rightActionSize() const {
	return std::nullopt;
}

void Element::drawRightAction(
	QPainter &p,
	const PaintContext &context,
	int left,
	int top,
	int outerWidth) const {
}

ClickHandlerPtr Element::rightActionLink(
		std::optional<QPoint> pressPoint) const {
	return ClickHandlerPtr();
}

TimeId Element::displayedEditDate() const {
	return TimeId(0);
}

bool Element::toggleSelectionByHandlerClick(
		const ClickHandlerPtr &handler) const {
	return false;
}

bool Element::allowTextSelectionByHandler(
		const ClickHandlerPtr &handler,
		bool fromTouch) const {
	return false;
}

bool Element::usesBubblePattern(const PaintContext &context) const {
	return !context.selected()
		&& hasOutLayout()
		&& context.bubblesPattern
		&& !context.viewport.isEmpty()
		&& !context.bubblesPattern->pixmap.size().isEmpty();
}

bool Element::hasVisibleText() const {
	return false;
}

int Element::textualMaxWidth() const {
	if (const auto rich = richpage()) {
		return rich->article.maxWidth();
	}
	const auto &padding = bubblePadding();
	return padding.left()
		+ (hasVisibleText() ? text().maxWidth() : 0)
		+ padding.right();
}

auto Element::verticalRepaintRange() const -> VerticalRepaintRange {
	const auto media = this->media();
	const auto add = media ? media->bubbleRollRepaintMargins() : QMargins();
	return {
		.top = -add.top(),
		.height = height() + add.top() + add.bottom()
	};
}

bool Element::hasHeavyPart() const {
	const auto rich = richpage();
	return (_flags & Flag::HeavyCustomEmoji)
		|| (_media && _media->hasHeavyPart())
		|| (rich && rich->article.hasHeavyPart());
}

void Element::checkHeavyPart() {
	if (!hasHeavyPart()) {
		history()->owner().unregisterHeavyViewPart(this);
	}
}

bool Element::isSignedAuthorElided() const {
	return false;
}

void Element::setupReactions(Element *replacing) {
	refreshReactions();
	auto animations = replacing
		? replacing->takeReactionAnimations()
		: base::flat_map<
		Data::ReactionId,
		std::unique_ptr<Ui::ReactionFlyAnimation>>();
	if (!animations.empty()) {
		const auto repainter = [=] { repaint(); };
		for (const auto &[id, animation] : animations) {
			animation->setRepaintCallback(repainter);
		}
		if (_reactions) {
			_reactions->continueAnimations(std::move(animations));
		}
	}
}

void Element::refreshReactions() {
	using namespace Reactions;
	auto reactionsData = InlineListDataFromMessage(this);
	if (reactionsData.reactions.empty()
		|| context() == Context::MediaEditor) {
		setReactions(nullptr);
		return;
	}
	if (!_reactions) {
		const auto handlerFactory = [=](ReactionId id) {
			const auto weak = base::make_weak(this);
			return std::make_shared<LambdaClickHandler>([=](
					ClickContext context) {
				const auto strong = weak.get();
				if (!strong) {
					return;
				}
				const auto item = strong->data();
				const auto controller = ExtractController(context);
				const auto wasChosen = ranges::contains(
					item->chosenReactions(),
					id);
				if (item->reactionsAreTags()) {
					if (item->history()->session().premium()) {
						const auto tag = Data::SearchTagToQuery(id);
						HashtagClickHandler(tag).onClick(context);
					} else if (controller) {
						ShowPremiumPreviewBox(
							controller,
							PremiumFeature::TagsForMessages);
					}
					return;
				}
				if (id.paid()) {
					if (!controller) {
						return;
					}
					Payments::TryAddingPaidReaction(
						item,
						weak.get(),
						1,
						std::nullopt,
						controller->uiShow());
					return;
				} else if (!wasChosen
					&& controller
					&& Window::ShowReactPremiumError(controller, item, id)) {
					return;
				} else {
					const auto source = HistoryReactionSource::Existing;
					item->toggleReaction(id, source);
				}
				if (const auto now = weak.get()) {
					const auto chosen = now->data()->chosenReactions();
					if (id.paid() || ranges::contains(chosen, id)) {
						now->animateReaction({
							.id = id,
						});
					}
				}
			});
		};
		setReactions(std::make_unique<InlineList>(
			&history()->owner().reactions(),
			handlerFactory,
			[=] { customEmojiRepaint(); },
			std::move(reactionsData)));
	} else {
		auto was = _reactions->computeTagsList();
		_reactions->update(std::move(reactionsData), width());
		auto now = _reactions->computeTagsList();
		if (!was.empty() || !now.empty()) {
			auto &owner = history()->owner();
			owner.viewTagsChanged(this, std::move(was), std::move(now));
		}
	}
}

void Element::setReactions(std::unique_ptr<Reactions::InlineList> list) {
	auto was = _reactions
		? _reactions->computeTagsList()
		: std::vector<Data::ReactionId>();
	_reactions = std::move(list);
	auto now = _reactions
		? _reactions->computeTagsList()
		: std::vector<Data::ReactionId>();
	if (!was.empty() || !now.empty()) {
		auto &owner = history()->owner();
		owner.viewTagsChanged(this, std::move(was), std::move(now));
	}
}

bool Element::updateReactions() {
	const auto wasReactions = _reactions
		? _reactions->currentSize()
		: QSize();
	refreshReactions();
	const auto nowReactions = _reactions
		? _reactions->currentSize()
		: QSize();
	return (wasReactions != nowReactions);
}

void Element::itemDataChanged() {
	if (updateReactions()) {
		history()->owner().requestViewResize(this);
	} else {
		repaint();
	}
}

void Element::itemTextUpdated() {
	if (const auto media = _media.get()) {
		media->parentTextUpdated();
	}
	if (const auto rich = richpage()) {
		rich->registeredFormattedDateUpdate = 0;
		rich->article.refreshFormattedDates(base::unixtime::now());
	}
	_flags &= ~Flag::SummaryShown;
	clearSpecialOnlyEmoji();
	_text = Ui::Text::String(st::msgMinWidth);
	invalidateTextSizeCache();
	if (_media && !data()->media()) {
		refreshMedia(nullptr);
	}
}

void Element::blockquoteExpandChanged() {
	invalidateTextSizeCache();
	history()->owner().requestViewResize(this);
}

void Element::invalidateTextSizeCache() {
	_textWidth = 0;
	_textHeight = 0;
	_textRealWidth = 0;
	invalidateTextDependentCache();
}

void Element::unloadHeavyPart() {
	history()->owner().unregisterHeavyViewPart(this);
	if (_reactions) {
		_reactions->unloadCustomEmoji();
	}
	if (_media) {
		_media->unloadHeavyPart();
	}
	if (const auto rich = richpage()) {
		rich->article.unloadHeavyPart();
	}
	if (_flags & Flag::HeavyCustomEmoji) {
		_flags &= ~Flag::HeavyCustomEmoji;
		_text.unloadPersistentAnimation();
		if (const auto reply = Get<Reply>()) {
			reply->unloadPersistentAnimation();
		}
		if (const auto lines = Get<PlainLines>()) {
			lines->forward.unloadPersistentAnimation();
		}
	}
}

HistoryBlock *Element::block() {
	return _block;
}

const HistoryBlock *Element::block() const {
	return _block;
}

void Element::attachToBlock(not_null<HistoryBlock*> block, int index) {
	Expects(_data->isHistoryEntry());
	Expects(_block == nullptr);
	Expects(_indexInBlock < 0);
	Expects(index >= 0);

	_block = block;
	_indexInBlock = index;
	_data->setMainView(this);
	previousInBlocksChanged();
}

void Element::removeFromBlock(Data::ViewRemovalReason reason) {
	Expects(_block != nullptr);

	_block->remove(this, reason);
}

void Element::refreshInBlock() {
	Expects(_block != nullptr);

	_block->refreshView(this);
}

void Element::setIndexInBlock(int index) {
	Expects(_block != nullptr);
	Expects(index >= 0);

	_indexInBlock = index;
}

int Element::indexInBlock() const {
	Expects((_indexInBlock >= 0) == (_block != nullptr));
	Expects((_block == nullptr) || (_block->messages[_indexInBlock].get() == this));

	return _indexInBlock;
}

Element *Element::previousInBlocks() const {
	if (_block && _indexInBlock >= 0) {
		if (_indexInBlock > 0) {
			return _block->messages[_indexInBlock - 1].get();
		}
		if (auto previous = _block->previousBlock()) {
			Assert(!previous->messages.empty());
			return previous->messages.back().get();
		}
	}
	return nullptr;
}

Element *Element::previousDisplayedInBlocks() const {
	auto result = previousInBlocks();
	while (result && (result->data()->isEmpty() || result->isHidden())) {
		result = result->previousInBlocks();
	}
	return result;
}

Element *Element::nextInBlocks() const {
	if (_block && _indexInBlock >= 0) {
		if (_indexInBlock + 1 < _block->messages.size()) {
			return _block->messages[_indexInBlock + 1].get();
		}
		if (auto next = _block->nextBlock()) {
			Assert(!next->messages.empty());
			return next->messages.front().get();
		}
	}
	return nullptr;
}

Element *Element::nextDisplayedInBlocks() const {
	auto result = nextInBlocks();
	while (result && (result->data()->isEmpty() || result->isHidden())) {
		result = result->nextInBlocks();
	}
	return result;
}

void Element::drawInfo(
	QPainter &p,
	const PaintContext &context,
	int right,
	int bottom,
	int width,
	InfoDisplayType type) const {
}

TextState Element::bottomInfoTextState(
		int right,
		int bottom,
		QPoint point,
		InfoDisplayType type) const {
	return TextState();
}

MessageSelection Element::selectionFromStates(
		const TextState &anchor,
		const TextState &current,
		TextSelectType type) const {
	if (anchor.selectionCursor.isRichPage()
		|| current.selectionCursor.isRichPage()) {
		return {};
	}
	return adjustSelection(
		MessageSelection::Flat(
			FlatSelectionEndpointFromState(anchor),
			FlatSelectionEndpointFromState(current)),
		type);
}

TextForMimeData Element::selectedText(
		const MessageSelection &selection) const {
	if (const auto flat = selection.flatSelection(); !flat.empty()) {
		return selectedText(flat);
	}
	return {};
}

Iv::RichPageBlocksSlice Element::selectedRichBlocks(
		const MessageSelection &selection) const {
	const auto rich = richpage();
	if (!rich || !selection.isRichPage()) {
		return {};
	}
	return {
		.blocks = rich->article.richPageSliceForSelection(
			selection.richPage.selection),
		.rtl = (rich->page && rich->page->rtl),
	};
}

std::optional<Iv::BuiltRichQuote> Element::selectedRichQuote(
		const MessageSelection &selection) const {
	const auto rich = richpage();
	if (!rich || !selection.isRichPage()) {
		return std::nullopt;
	}
	const auto item = textItem() ? textItem() : data().get();
	return RichQuoteForSelection(rich, item, selection.richPage.selection);
}

SelectedQuote Element::selectedQuote(
		const MessageSelection &selection) const {
	if (const auto flat = selection.flatSelection(); !flat.empty()) {
		return selectedQuote(flat);
	}
	return {};
}

TextSelection Element::adjustSelection(
		TextSelection selection,
		TextSelectType type) const {
	return selection;
}

MessageSelection Element::adjustSelection(
		const MessageSelection &selection,
		TextSelectType type) const {
	if (!selection.isFlat()) {
		return {};
	}
	const auto adjusted = adjustSelection(selection.flatSelection(), type);
	if (adjusted.empty() || (adjusted == FullSelection)) {
		return {};
	}
	const auto anchorOffset = selection.anchor.isFlat()
		? selection.anchor.flat.offset()
		: adjusted.from;
	const auto focusOffset = selection.focus.isFlat()
		? selection.focus.flat.offset()
		: adjusted.to;
	return MessageSelection::Flat(
		(anchorOffset <= focusOffset)
			? FlatSelectionEndpointFromOffset(adjusted.from)
			: FlatSelectionEndpointFromOffset(adjusted.to),
		(anchorOffset <= focusOffset)
			? FlatSelectionEndpointFromOffset(adjusted.to)
			: FlatSelectionEndpointFromOffset(adjusted.from));
}

bool Element::selectionContains(
		const MessageSelection &selection,
		const TextState &state) const {
	return (state.cursor == CursorState::Text)
		&& selection.contains(state.selectionCursor);
}

SelectedQuote Element::FindSelectedQuote(
		const Ui::Text::String &text,
		TextSelection selection,
		not_null<HistoryItem*> item) {
	if (selection.to > text.length()) {
		return {};
	}
	auto modified = selection;
	for (const auto &modification : text.modifications()) {
		if (modification.position >= selection.to) {
			break;
		} else if (modification.position < selection.from) {
			modified.from += modification.skipped;
			if (modification.added) {
				modified.from = uint16(std::max(
					0,
					int(modified.from) - int(modification.added)));
			}
		} else if (modification.position == selection.from) {
			if (!modification.added) {
				modified.from += modification.skipped;
			}
		}
		modified.to += modification.skipped;
		if (modification.added && modified.to > modified.from) {
			modified.to = uint16(std::max(
				int(modified.from),
				int(modified.to) - int(modification.added)));
		}
	}
	auto result = item->originalText();
	if (modified.empty() || modified.to > result.text.size()) {
		return {};
	}
	const auto session = &item->history()->session();
	const auto limit = session->appConfig().quoteLengthMax();
	const auto overflown = (modified.from + limit < modified.to);
	if (overflown) {
		modified.to = modified.from + limit;
	}
	result.text = result.text.mid(
		modified.from,
		modified.to - modified.from);
	const auto allowed = std::array{
		EntityType::Bold,
		EntityType::Italic,
		EntityType::Underline,
		EntityType::StrikeOut,
		EntityType::Spoiler,
		EntityType::CustomEmoji,
		EntityType::FormattedDate,
	};
	for (auto i = result.entities.begin(); i != result.entities.end();) {
		const auto offset = i->offset();
		const auto till = offset + i->length();
		if ((till <= modified.from)
			|| (offset >= modified.to)
			|| !ranges::contains(allowed, i->type())) {
			i = result.entities.erase(i);
		} else {
			if (till > modified.to) {
				i->shrinkFromRight(till - modified.to);
			}
			i->shiftLeft(modified.from);
			++i;
		}
	}
	return { item, { result, modified.from }, overflown };
}

TextSelection Element::FindSelectionFromQuote(
		const Ui::Text::String &text,
		const SelectedQuote &quote) {
	Expects(quote.item != nullptr);

	const auto &rich = quote.highlight.quote;
	if (rich.empty()) {
		return {};
	}
	const auto &original = quote.item->originalText();
	if (quote.highlight.quoteOffset == kSearchQueryOffsetHint) {
		return ApplyModificationsFrom(
			FindSearchQueryHighlight(original.text, rich.text),
			text);
	}
	const auto length = int(original.text.size());
	const auto qlength = int(rich.text.size());
	const auto checkAt = [&](int offset) {
		return TextSelection{
			uint16(offset),
			uint16(offset + qlength),
		};
	};
	const auto findOneAfter = [&](int offset) {
		if (offset > length - qlength) {
			return TextSelection();
		}
		const auto i = original.text.indexOf(rich.text, offset);
		return (i >= 0) ? checkAt(i) : TextSelection();
	};
	const auto findOneBefore = [&](int offset) {
		if (!offset) {
			return TextSelection();
		}
		const auto end = std::min(offset + qlength - 1, length);
		const auto from = end - length - 1;
		const auto i = original.text.lastIndexOf(rich.text, from);
		return (i >= 0) ? checkAt(i) : TextSelection();
	};
	const auto findAfter = [&](int offset) {
		while (true) {
			const auto result = findOneAfter(offset);
			if (!result.empty() || result == TextSelection()) {
				return result;
			}
			offset = result.from;
		}
	};
	const auto findBefore = [&](int offset) {
		while (true) {
			const auto result = findOneBefore(offset);
			if (!result.empty() || result == TextSelection()) {
				return result;
			}
			offset = result.from - 2;
			if (offset < 0) {
				return result;
			}
		}
	};
	const auto findTwoWays = [&](int offset) {
		const auto after = findAfter(offset);
		if (after.empty()) {
			return findBefore(offset);
		} else if (after.from == offset) {
			return after;
		}
		const auto before = findBefore(offset);
		return before.empty()
			? after
			: (offset - before.from < after.from - offset)
			? before
			: after;
	};
	auto result = findTwoWays(quote.highlight.quoteOffset);
	if (result.empty()) {
		return {};
	}
	return ApplyModificationsFrom(result, text);
}

Ui::ChatPaintRichQuote Element::richSelectionFromQuote(
		const SelectedQuote &quote) const {
	Expects(quote.item != nullptr);

	const auto &payload = quote.highlight.richQuote;
	const auto rich = richpage();
	if (!payload || !rich || !rich->page) {
		return {};
	}
	const auto item = quote.item;
	const auto &translated = item->translatedText();
	const auto &original = item->originalText();
	if (&translated != &original || rich->page != item->richPage()) {
		return {};
	}
	const auto found = Iv::LocateRichQuote(
		&history()->session(),
		*rich->page,
		payload->fragments.v,
		payload->offset.value_or(0));
	if (!found) {
		return {};
	}
	return { rich->page, found->from, found->till };
}

HighlightYRange Element::richQuoteHighlightYRange(
		const Ui::ChatPaintRichQuote &quote) const {
	return {};
}

Reactions::ButtonParameters Element::reactionButtonParameters(
		QPoint position,
		const TextState &reactionState) const {
	return {};
}

ReplyButton::ButtonParameters Element::replyButtonParameters(
		QPoint position,
		const TextState &replyState) const {
	return {};
}

int Element::reactionsOptimalWidth() const {
	return 0;
}

void Element::clickHandlerActiveChanged(
		const ClickHandlerPtr &handler,
		bool active) {
	if (const auto markup = _data->Get<HistoryMessageReplyMarkup>()) {
		if (const auto keyboard = markup->inlineKeyboard.get()) {
			keyboard->clickHandlerActiveChanged(handler, active);
		}
	}
	HoveredLink(active ? this : nullptr);
	repaint();
	if (const auto media = this->media()) {
		media->clickHandlerActiveChanged(handler, active);
	}
	if (const auto rich = richpage()) {
		rich->article.clickHandlerActiveChanged(handler, active);
	}
}

void Element::clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) {
	PressedLink(pressed ? this : nullptr);
	repaint();
	if (const auto media = this->media()) {
		media->clickHandlerPressedChanged(handler, pressed);
	}
	if (const auto rich = richpage()) {
		rich->article.clickHandlerPressedChanged(handler, pressed);
	}
}

void Element::animateUnreadReactions() {
	const auto &recent = data()->recentReactions();
	for (const auto &[id, list] : recent) {
		if (ranges::contains(list, true, &Data::RecentReaction::unread)) {
			animateReaction({ .id = id });
		}
	}
}

auto Element::takeReactionAnimations()
-> base::flat_map<
		Data::ReactionId,
		std::unique_ptr<Ui::ReactionFlyAnimation>> {
	if (_reactions) {
		return _reactions->takeAnimations();
	}
	return {};
}

auto Element::takeEffectAnimation()
-> std::unique_ptr<Ui::ReactionFlyAnimation> {
	return nullptr;
}

QRect Element::effectIconGeometry() const {
	return QRect();
}

QPoint Element::mediaTopLeft() const {
	return innerGeometry().topLeft();
}

Element::~Element() {
	ClickHandler::clearActive(this);
	setReactions(nullptr);

	// Delete media while owner still exists.
	clearSpecialOnlyEmoji();
	base::take(_media);
	if (_flags & Flag::HeavyCustomEmoji) {
		_flags &= ~Flag::HeavyCustomEmoji;
		_text.unloadPersistentAnimation();
		checkHeavyPart();
	}
	if (const auto rich = richpage()) {
		const auto hadHeavyPart = rich->article.hasHeavyPart();
		rich->article.clearBeforeDestroy();
		if (hadHeavyPart) {
			checkHeavyPart();
		}
	}
	if (_data->mainView() == this) {
		_data->clearMainView();
	}
	if (_context == Context::History) {
		history()->owner().notifyViewRemoved(this);
	}
	history()->owner().unregisterItemView(this);
}

void Element::Hovered(Element *view) {
	HoveredElement = view;
}

Element *Element::Hovered() {
	return HoveredElement;
}

void Element::Pressed(Element *view) {
	PressedElement = view;
}

Element *Element::Pressed() {
	return PressedElement;
}

void Element::HoveredLink(Element *view) {
	HoveredLinkElement = view;
}

Element *Element::HoveredLink() {
	return HoveredLinkElement;
}

void Element::PressedLink(Element *view) {
	PressedLinkElement = view;
}

Element *Element::PressedLink() {
	return PressedLinkElement;
}

void Element::Moused(Element *view) {
	MousedElement = view;
}

Element *Element::Moused() {
	return MousedElement;
}

void Element::ClearGlobal() {
	HoveredElement = nullptr;
	PressedElement = nullptr;
	HoveredLinkElement = nullptr;
	PressedLinkElement = nullptr;
	MousedElement = nullptr;
}

int FindViewY(not_null<Element*> view, uint16 symbol, int yfrom) {
	auto request = HistoryView::StateRequest();
	request.flags = Ui::Text::StateRequest::Flag::LookupSymbol;
	const auto single = st::messageTextStyle.font->height;
	const auto inner = view->innerGeometry();
	const auto origin = inner.topLeft();
	const auto top = 0;
	const auto bottom = view->height();
	if (origin.y() < top
		|| origin.y() + inner.height() > bottom
		|| inner.height() <= 0) {
		return yfrom;
	}
	const auto fory = [&](int y) {
		return view->textState(origin + QPoint(0, y), request).symbol;
	};
	yfrom = std::max(yfrom - origin.y(), 0);
	auto ytill = inner.height() - 1;
	auto symbolfrom = fory(yfrom);
	auto symboltill = fory(ytill);
	if ((yfrom >= ytill) || (symbolfrom >= symbol)) {
		return origin.y() + yfrom;
	} else if (symboltill <= symbol) {
		return origin.y() + ytill;
	}
	while (ytill - yfrom >= 2 * single) {
		const auto middle = (yfrom + ytill) / 2;
		const auto found = fory(middle);
		if (found == symbol
			|| symbolfrom > found
			|| symboltill < found) {
			return middle;
		} else if (found < symbol) {
			yfrom = middle;
			symbolfrom = found;
		} else {
			ytill = middle;
			symboltill = found;
		}
	}
	return origin.y() + (yfrom + ytill) / 2;
}

int FindViewTaskY(not_null<Element*> view, int taskId, int yfrom) {
	auto request = HistoryView::StateRequest();
	request.flags = Ui::Text::StateRequest::Flag::LookupLink;
	const auto single = st::messageTextStyle.font->height;
	const auto inner = view->innerGeometry();
	const auto origin = inner.topLeft();
	const auto top = 0;
	const auto bottom = view->height();
	if (origin.y() < top
		|| origin.y() + inner.height() > bottom
		|| inner.height() <= 0) {
		return yfrom;
	}
	const auto media = view->data()->media();
	const auto todolist = media ? media->todolist() : nullptr;
	if (!todolist) {
		return yfrom;
	}
	const auto &items = todolist->items;
	const auto indexOf = [&](int id) -> int {
		return ranges::find(items, id, &TodoListItem::id) - begin(items);
	};
	const auto index = indexOf(taskId);
	const auto count = int(items.size());
	if (index == count) {
		return yfrom;
	}
	yfrom = std::max(yfrom - origin.y(), 0);
	auto ytill = inner.height() - 1;
	const auto middle = (yfrom + ytill) / 2;
	const auto fory = [&](int y) {
		const auto state = view->textState(origin + QPoint(0, y), request);
		const auto &link = state.link;
		const auto id = link
			? link->property(kTodoListItemIdProperty).toInt()
			: -1;
		const auto index = (id >= 0) ? indexOf(id) : int(items.size());
		return (index < count) ? index : (y < middle) ? -1 : count;
	};
	auto indexfrom = fory(yfrom);
	auto indextill = fory(ytill);
	if ((yfrom >= ytill) || (indexfrom >= index)) {
		return origin.y() + yfrom;
	} else if (indextill <= index) {
		return origin.y() + ytill;
	}
	while (ytill - yfrom >= 2 * single) {
		const auto middle = (yfrom + ytill) / 2;
		const auto found = fory(middle);
		if (found == index
			|| indexfrom > found
			|| indextill < found) {
			return origin.y() + middle;
		} else if (found < index) {
			yfrom = middle;
			indexfrom = found;
		} else {
			ytill = middle;
			indextill = found;
		}
	}
	return origin.y() + (yfrom + ytill) / 2;
}

int FindViewPollOptionY(
		not_null<Element*> view,
		const QByteArray &option,
		int yfrom) {
	auto request = HistoryView::StateRequest();
	request.flags = Ui::Text::StateRequest::Flag::LookupLink;
	const auto single = st::messageTextStyle.font->height;
	const auto inner = view->innerGeometry();
	const auto origin = inner.topLeft();
	if (origin.y() < 0
		|| origin.y() + inner.height() > view->height()
		|| inner.height() <= 0) {
		return yfrom;
	}
	const auto media = view->data()->media();
	const auto poll = media ? media->poll() : nullptr;
	if (!poll) {
		return yfrom;
	}
	const auto &answers = poll->answers;
	const auto indexOf = [&](const QByteArray &opt) -> int {
		return int(ranges::find(
			answers, opt, &PollAnswer::option) - begin(answers));
	};
	const auto index = indexOf(option);
	const auto count = int(answers.size());
	if (index == count) {
		return yfrom;
	}
	yfrom = std::max(yfrom - origin.y(), 0);
	auto ytill = inner.height() - 1;
	const auto middle = (yfrom + ytill) / 2;
	const auto fory = [&](int y) {
		const auto state = view->textState(origin + QPoint(0, y), request);
		const auto &link = state.link;
		const auto opt = link
			? link->property(kPollOptionProperty).toByteArray()
			: QByteArray();
		const auto idx = !opt.isEmpty() ? indexOf(opt) : count;
		return (idx < count) ? idx : (y < middle) ? -1 : count;
	};
	auto indexfrom = fory(yfrom);
	auto indextill = fory(ytill);
	if ((yfrom >= ytill) || (indexfrom >= index)) {
		return origin.y() + yfrom;
	} else if (indextill <= index) {
		return origin.y() + ytill;
	}
	while (ytill - yfrom >= 2 * single) {
		const auto mid = (yfrom + ytill) / 2;
		const auto found = fory(mid);
		if (found == index
			|| indexfrom > found
			|| indextill < found) {
			return origin.y() + mid;
		} else if (found < index) {
			yfrom = mid;
			indexfrom = found;
		} else {
			ytill = mid;
			indextill = found;
		}
	}
	return origin.y() + (yfrom + ytill) / 2;
}

HighlightYRange FindHighlightYRange(
		not_null<Element*> view,
		const Ui::ChatPaintHighlight &highlight) {
	const auto sel = highlight.range;
	const auto single = st::messageTextStyle.font->height;
	if (IsSubGroupSelection(sel)) {
		const auto index = FirstGroupItemIndex(sel);
		if (index < 0) {
			return {};
		}
		const auto media = view->media();
		if (!media) {
			return {};
		}
		const auto rect = media->groupItemRect(index);
		if (rect.isEmpty()) {
			return {};
		}
		const auto inner = view->innerGeometry();
		return {
			inner.y() + rect.y() - 2 * single,
			inner.y() + rect.y() + rect.height() + 2 * single,
		};
	}
	if (highlight.todoItemId) {
		const auto y = FindViewTaskY(view, highlight.todoItemId);
		return { y - 4 * single, y + 4 * single };
	}
	if (!highlight.pollOption.isEmpty()) {
		const auto y = FindViewPollOptionY(view, highlight.pollOption);
		return { y - 4 * single, y + 4 * single };
	}
	if (highlight.richQuote) {
		return view->richQuoteHighlightYRange(highlight.richQuote);
	}
	if (!sel.empty()) {
		const auto begin = FindViewY(view, sel.from) - single;
		const auto end = FindViewY(view, sel.to, begin + single)
			+ 2 * single;
		return { begin, end };
	}
	return {};
}

int AdjustScrollForRange(
		int viewTop,
		int available,
		HighlightYRange range) {
	auto result = viewTop;
	if (range.end > available) {
		result = std::max(result, viewTop + range.end - available);
	}
	if (viewTop + range.begin < result) {
		result = viewTop + range.begin;
	}
	return result;
}

Window::SessionController *ExtractController(const ClickContext &context) {
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto controller = my.sessionWindow.get()) {
		return controller;
	}
	return nullptr;
}

TextSelection FindSearchQueryHighlight(
		const QString &text,
		const QString &query) {
	const auto lower = query.toLower();
	return FindSearchQueryHighlight(text, QStringView(lower));
}

TextSelection FindSearchQueryHighlight(
		const QString &text,
		QStringView lower) {
	const auto inside = text.toLower();
	const auto find = [&](QStringView part) {
		for (auto from = inside.indexOf(part); from >= 0
			; from = inside.indexOf(part, from + 1)) {
			if (!from || !inside[from - 1].isLetterOrNumber()) {
				return int(from);
			}
		}
		return -1;
	};
	const auto selection = [&](int from, int till) {
		if (inside.size() == text.size()) {
			return TextSelection{ uint16(from), uint16(till) };
		}
		// toLower() makes U+0130 two units long, map back to the text.
		auto original = 0;
		auto lowered = 0;
		const auto endpoint = [&](int offset) {
			while (lowered < offset) {
				lowered += (text[original++].unicode() == 0x130) ? 2 : 1;
			}
			return original;
		};
		const auto start = endpoint(from);
		const auto end = endpoint(till);
		return TextSelection{ uint16(start), uint16(end) };
	};
	if (const auto from = find(lower); from >= 0) {
		const auto till = from + lower.size();
		if (till >= inside.size()
			|| !(inside.begin() + till)->isLetterOrNumber()) {
			return selection(from, till);
		}
	}
	const auto tillEndOfWord = [&](int from) {
		for (auto till = from + 1; till != inside.size(); ++till) {
			if (!inside[till].isLetterOrNumber()) {
				return selection(from, till);
			}
		}
		return selection(from, inside.size());
	};
	const auto words = Ui::Text::Words(lower);
	for (const auto &word : words) {
		const auto length = int(word.size());
		const auto cut = length / 2;
		const auto part = word.mid(0, length - cut);
		const auto offset = find(part);
		if (offset < 0) {
			continue;
		}
		for (auto i = 0; i != cut; ++i) {
			const auto part = word.mid(0, length - i);
			if (const auto from = find(part); from >= 0) {
				return tillEndOfWord(from);
			}
		}
		return tillEndOfWord(offset);
	}
	return {};
}

} // namespace HistoryView
