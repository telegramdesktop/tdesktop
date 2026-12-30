/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

struct AVFrame;

namespace Ui {
class RpWidgetWrap;
} // namespace Ui

namespace ChatHelpers {

struct GifVideoFrame {
	QRect outer;
	QSize scaled;
	std::shared_ptr<const AVFrame> data;
	int position = -1;
};

struct GifVideoScene {
	qreal devicePixelRatio = 1.;
	qreal framePixelRatio = 1.;
	QColor background;
	QColor imageBackground;
	QPoint origin;
	QColor alphaBackground;
	std::vector<GifVideoFrame> frames;
};

[[nodiscard]] std::unique_ptr<Ui::RpWidgetWrap> CreateGifVideoSurface(
	QWidget *parent,
	Fn<GifVideoScene()> scene,
	Fn<void()> failed);

} // namespace ChatHelpers
