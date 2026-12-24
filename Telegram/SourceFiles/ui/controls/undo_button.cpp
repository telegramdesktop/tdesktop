/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/undo_button.h"

#include "base/timer.h"
#include "ui/controls/undo_shortcut.h"
#include "ui/effects/numbers_animation.h"
#include "ui/abstract_button.h"
#include "ui/arc_angles.h"
#include "ui/painter.h"

#include "styles/style_chat.h"
#include "styles/style_premium.h"

namespace Ui {

int UndoButtonWidth(const QString &text, bool countdown) {
	return st::historyPremiumViewSet.style.font->width(text)
		+ st::toastUndoSpace
		+ (countdown ? st::toastUndoSpace + st::toastUndoDiameter : 0)
		+ st::toastUndoSkip;
}

void AddUndoButton(
		not_null<RpWidget*> parent,
		const QString &text,
		rpl::producer<crl::time> finish,
		crl::time total,
		Fn<bool()> active,
		Fn<void()> click,
		Fn<void()> timeout,
		rpl::producer<int> bottomRowHeight) {
	const auto button = CreateChild<AbstractButton>(parent);
	button->setAccessibleName(text);
	button->setFocusPolicy(Qt::TabFocus);
	const auto natural = UndoButtonWidth(text, total > 0);
	rpl::combine(
		parent->sizeValue(),
		std::move(bottomRowHeight)
	) | rpl::on_next([=](QSize size, int row) {
		const auto height = row ? row : size.height();
		button->resize(std::min(natural, size.width()), height);
		button->moveToRight(0, size.height() - height, size.width());
	}, button->lifetime());

	struct State {
		NumbersAnimation countdown;
		crl::time finish = 0;
		Animations::Basic animation;
		base::Timer timer{};
	};
	const auto repaint = [=] { button->update(); };
	const auto state = button->lifetime().make_state<State>(
		NumbersAnimation(st::toastUndoFont, repaint));
	const auto available = [=] {
		return crl::now() < state->finish && active();
	};
	SetupUndoShortcut(button, available, std::move(click));
	state->animation.init(repaint);
	const auto tick = [=] {
		const auto left = state->finish - crl::now();
		if (left <= 0) {
			state->animation.stop();
			state->timer.cancel();
			timeout();
			return;
		}
		const auto seconds = int((left + 999) / 1000);
		const auto first = !state->countdown.maxWidth();
		state->countdown.setText(QString::number(seconds), seconds);
		if (first) {
			state->countdown.finishAnimating();
		}
		state->timer.callOnce((left - 1) % 1000 + 1, Qt::PreciseTimer);
		button->update();
	};
	state->timer.setCallback(tick);

	button->paintOn([=](QPainter &p) {
		const auto font = st::historyPremiumViewSet.style.font;
		const auto width = button->width();
		const auto label = (width < natural)
			? font->elided(text, font->width(text) - (natural - width))
			: text;
		const auto top = (button->height() - font->height) / 2;
		auto pen = st::historyPremiumViewSet.textFg->p;
		p.setPen(pen);
		p.setFont(font->underline(button->hasFocus() || button->isOver()));
		const auto x = style::rtlrect(
			st::toastUndoSpace,
			top,
			font->width(label),
			font->height,
			width).x();
		p.drawText(x, top + font->ascent, label);
		if (total <= 0) {
			return;
		}

		const auto inner = QRect(
			width - st::toastUndoSkip - st::toastUndoDiameter,
			(button->height() - st::toastUndoDiameter) / 2,
			st::toastUndoDiameter,
			st::toastUndoDiameter);
		state->countdown.paint(
			p,
			inner.x() + (inner.width() - state->countdown.countWidth()) / 2,
			inner.y() + (inner.height() - st::toastUndoFont->height) / 2,
			width);

		const auto progress = std::clamp(
			(state->finish - crl::now()) / float64(total),
			0.,
			1.);
		const auto len = int(base::SafeRound(arc::kFullLength * progress));
		if (len > 0) {
			const auto from = arc::kFullLength / 4;
			auto hq = PainterHighQualityEnabler(p);
			pen.setWidthF(st::toastUndoStroke);
			p.setPen(pen);
			p.drawArc(style::rtlrect(inner, width), from, len);
		}
	});
	button->show();
	std::move(finish) | rpl::on_next([=](crl::time value) {
		state->finish = value;
		if (total <= 0) {
			return;
		}
		if (!anim::Disabled() && !state->animation.animating()) {
			state->animation.start();
		}
		tick();
	}, button->lifetime());
}

} // namespace Ui
