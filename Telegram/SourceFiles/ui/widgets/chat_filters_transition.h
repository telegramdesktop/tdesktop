/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace Ui {

class ScrollArea;

class ChatFiltersTransition final : public RpWidget {
public:
	struct Item {
		int id = 0;
		QRect rect;
		QPoint anchor;
	};
	using Layout = std::vector<Item>;

	ChatFiltersTransition(
		not_null<ScrollArea*> scroll,
		style::color background);

	void begin(const Layout &layout);
	void finish(const Layout &layout);
	void stop();

private:
	struct Frame {
		int id = 0;
		QPoint center;
		QImage image;
		QPoint anchor;
		float64 opacity = 1.;

		[[nodiscard]] QRect bounds() const;
	};
	using Frames = std::vector<Frame>;

	struct Motion {
		Frame from;
		Frame to;
		bool blend = false;

		[[nodiscard]] QPoint center(float64 progress) const;
		[[nodiscard]] QPoint anchor(float64 progress) const;
		[[nodiscard]] float64 opacity(float64 progress) const;
		void paint(QPainter &p, QPoint position, float64 progress) const;
	};

	[[nodiscard]] Frames capture(const Layout &layout) const;
	[[nodiscard]] float64 visibility(
		const Motion &motion,
		float64 progress) const;
	[[nodiscard]] Frames current(float64 progress) const;
	void paintEvent(QPaintEvent *e) override;

	const not_null<ScrollArea*> _scroll;
	const style::color _background;
	QPoint _origin;
	Frames _from;
	std::vector<Motion> _motions;
	Animations::Simple _animation;

};

} // namespace Ui
