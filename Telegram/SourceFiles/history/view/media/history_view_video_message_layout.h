/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

namespace Media::Streaming {
struct FrameRequest;
} // namespace Media::Streaming

namespace HistoryView {

class Element;

class VideoMessageLayout final {
public:
	explicit VideoMessageLayout(not_null<Element*> view);

	[[nodiscard]] static bool Active(not_null<Element*> view);
	[[nodiscard]] int maxSide() const;
	void trackProgress(QRect rect, float64 value);
	[[nodiscard]] QSize frameSize() const;
	[[nodiscard]] int resize(
		not_null<Element*> view,
		int previous,
		int available,
		Fn<void(int)> step);
	[[nodiscard]] bool collapsing(not_null<Element*> view) const;

private:
	void repaintProgress(not_null<Element*> view, float64 value);

	rpl::lifetime _lifetime;
	QRect _progressRect;
	float64 _progress = 0.;
	int _limit = 0;
	Ui::Animations::Simple _animation;
	int _target = 0;
	bool _expanded = false;

};

[[nodiscard]] QRect VideoMessageProgressRect(
	QRect rect,
	float64 from,
	float64 to);
[[nodiscard]] ::Media::Streaming::FrameRequest VideoMessageCircleRequest(
	QSize frame,
	QSize outer,
	QImage mask = QImage());
void PaintVideoMessageCircle(QPainter &p, QRect rect, const QImage &image);

} // namespace HistoryView
