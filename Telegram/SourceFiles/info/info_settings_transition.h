/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace Info {

class LayerWidget;

class SettingsTransition final : public Ui::RpWidget {
public:
	SettingsTransition(not_null<LayerWidget*> layer, QRect content);

	void start(bool fromLeft, int inset);
	[[nodiscard]] bool advance();
	[[nodiscard]] int widthFor(int target) const;
	[[nodiscard]] int heightFor(int target) const;
	[[nodiscard]] int contentHeightFor(int target) const;
	[[nodiscard]] int topFor(int target) const;
	[[nodiscard]] QPoint offset(int width, int target) const;

private:
	void paintEvent(QPaintEvent *e) override;

	const not_null<LayerWidget*> _layer;
	const QRect _start;
	const QRect _startContent;
	int _targetInset = 0;
	const QPixmap _frame;
	Ui::Animations::Basic _animation;
	crl::time _started = 0;
	float64 _progress = 0.;
	bool _fromLeft = false;

};

} // namespace Info
