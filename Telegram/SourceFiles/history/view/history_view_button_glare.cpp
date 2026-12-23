/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_button_glare.h"

#include "ui/effects/animations.h"
#include "ui/effects/glare.h"

namespace HistoryView {
namespace {

constexpr auto kTimeout = crl::time(0);
constexpr auto kDuration = crl::time(1100);
constexpr auto kIdleTimeout = crl::time(1000);

} // namespace

ButtonGlare::ButtonGlare(Fn<void()> repaint)
: _repaint(std::move(repaint)) {
}

ButtonGlare::~ButtonGlare() = default;

const Ui::GlareEffect *ButtonGlare::validate(
		bool page,
		const QColor &color,
		int width) {
	const auto slot = &_slots[page ? 1 : 0];
	slot->painted = crl::now();
	if (slot->effect
		&& slot->effect->animation.animating()
		&& slot->effect->glare.birthTime
		&& slot->color == color) {
		return slot->effect.get();
	}
	slot->effect = std::make_unique<Ui::GlareEffect>();
	slot->effect->width = width;
	slot->color = color;
	slot->effect->validate(color, [=] {
		if (crl::now() - slot->painted > kIdleTimeout) {
			slot->effect->animation.stop();
		}
		_repaint();
	}, kTimeout, kDuration);
	return nullptr;
}

} // namespace HistoryView
