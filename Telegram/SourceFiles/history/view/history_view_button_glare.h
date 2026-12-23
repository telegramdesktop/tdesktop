/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
struct GlareEffect;
} // namespace Ui

namespace HistoryView {

class ButtonGlare final {
public:
	explicit ButtonGlare(Fn<void()> repaint);
	~ButtonGlare();

	[[nodiscard]] const Ui::GlareEffect *validate(
		bool page,
		const QColor &color,
		int width);

private:
	struct Slot {
		std::unique_ptr<Ui::GlareEffect> effect;
		QColor color;
		crl::time painted = 0;
	};

	const Fn<void()> _repaint;
	std::array<Slot, 2> _slots;

};

} // namespace HistoryView
