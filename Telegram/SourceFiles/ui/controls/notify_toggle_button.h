/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/widgets/buttons.h"

namespace Lottie {
class Icon;
} // namespace Lottie

namespace Ui {

class NotifyToggleButton final : public RippleButton {
public:
	NotifyToggleButton(
		QWidget *parent,
		const style::IconButton &st,
		bool silent);
	~NotifyToggleButton();

	[[nodiscard]] bool silent() const;
	[[nodiscard]] QAccessible::Role accessibilityRole() override;
	[[nodiscard]] AccessibilityState accessibilityState() const override;

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;
	QPoint prepareRippleStartPosition() const override;

private:
	[[nodiscard]] QRect rippleArea() const;

	const style::IconButton &_st;
	bool _silent = false;
	const std::unique_ptr<Lottie::Icon> _icon;

};

} // namespace Ui
