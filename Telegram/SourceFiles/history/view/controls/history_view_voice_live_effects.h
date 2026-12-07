/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/text/text.h"

namespace HistoryView::Controls {

inline constexpr auto kLiveTextMarkColor = 1;

struct LiveTextPalette {
	QColor text;
	QColor accent;
};

void PaintLiveText(
	QPainter &p,
	const Ui::Text::String &text,
	QPoint position,
	int width,
	const LiveTextPalette &palette);

class LiveTextEffects final {
public:
	explicit LiveTextEffects(Fn<void()> update);

	[[nodiscard]] static bool Replaced(
		const QString &before,
		const QString &after);

	void recognized(
		const Ui::Text::String &text,
		const QString &before,
		const QString &after,
		crl::time arrived,
		QRect window,
		const LiveTextPalette &palette);
	void capture(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette);
	void captureShown(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette);
	void blend(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette);
	void hold(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette);
	void unhold();
	[[nodiscard]] bool paint(QPainter &p, QPoint origin, QRect field);
	void clear();

private:
	struct Cell {
		TextSelection range;
		QRect rect;
		crl::time start = 0;
		float64 opacity = 0.;
	};

	void prepare(const Ui::Text::String &text, const LiveTextPalette &palette);
	void paintCells(QPainter &p, QPoint position);
	void paintBlend(QPainter &p, QPoint origin, QRect field);
	void paintReplace(QPainter &p, QPoint origin, QRect field);
	void start();
	void release();

	const Fn<void()> _update;
	std::vector<Cell> _cells;
	QRect _window;
	QRect _capturedWindow;
	QImage _ink;
	QImage _accent;
	QImage _mixed;
	QImage _captured;
	QImage _layer;
	crl::time _now = 0;
	crl::time _till = 0;
	Ui::Animations::Basic _animation;
	bool _replacing = false;

};

struct LiveTextSweep {
	QSize field;
	QPoint origin;
	int radius = 0;
	crl::time duration = 0;
};

class LiveTextRebuild final {
public:
	[[nodiscard]] static float64 Curve(float64 progress);

	void capture(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette);
	void start(
		const Ui::Text::String &text,
		QRect window,
		const LiveTextPalette &palette,
		const LiveTextSweep &sweep);
	[[nodiscard]] bool paint(
		QPainter &p,
		QRect field,
		QRect clip,
		crl::time elapsed);
	void clear();

private:
	struct Grain {
		QPointF from;
		QPointF to;
		crl::time start = 0;
		crl::time life = 0;
		bool converge = false;
	};

	[[nodiscard]] float64 distance(QPointF point) const;
	[[nodiscard]] float64 edge(crl::time elapsed) const;
	[[nodiscard]] crl::time reached(float64 distance) const;
	[[nodiscard]] QRect band(
		const QImage &image,
		float64 from,
		float64 till) const;
	void prepareGrains();
	void place(
		QLinearGradient &gradient,
		float64 from,
		float64 till,
		QPointF shift = QPointF()) const;
	void paintGrains(
		QPainter &p,
		QRect clip,
		QPointF position,
		crl::time elapsed) const;

	QImage _old;
	QImage _fresh;
	QImage _layer;
	std::vector<Grain> _grains;
	QLinearGradient _light;
	QLinearGradient _tint;
	QLinearGradient _mask;
	QColor _accent;
	QSize _field;
	QPoint _origin;
	float64 _oldTill = 0.;
	float64 _freshFrom = 0.;
	crl::time _duration = 0;
	int _radius = 0;
	bool _rtl = false;

};

} // namespace HistoryView::Controls
