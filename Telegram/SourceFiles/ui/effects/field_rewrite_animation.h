/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "ui/effects/animations.h"
#include "ui/effects/drifting_particles.h"
#include "ui/rp_widget.h"

namespace Ui {

class InputField;

class FieldRewriteAnimation final {
public:
	explicit FieldRewriteAnimation(not_null<InputField*> field);
	~FieldRewriteAnimation();

	[[nodiscard]] bool start(QColor accent, bool glow);

private:
	struct Row {
		int top = 0;
		int bottom = 0;
		int index = 0;
	};
	struct Segment {
		QRect rect;
		crl::time fade = 0;
		int index = 0;
	};

	void build();
	void rebuild();
	void finish();
	void clear();
	[[nodiscard]] bool tick(crl::time now);
	[[nodiscard]] float64 frontAt(int index, crl::time elapsed) const;
	[[nodiscard]] crl::time wordFade(int position, int index, int right);

	void paint(QPainter &p);
	void paintStrip(QPainter &p, const Row &strip, crl::time elapsed);
	void paintDissolve(QPainter &p, int from, int till, int top, int bottom);
	void paintAccent(QPainter &p, crl::time elapsed);
	void paintGlow(QPainter &p, crl::time elapsed);

	const not_null<InputField*> _field;
	QImage _old;
	QImage _accent;
	QImage _scratch;
	std::vector<Row> _oldRows;
	std::vector<Row> _strips;
	std::vector<Segment> _segments;
	std::vector<uchar> _noise;
	base::flat_map<int, float64> _wordRandom;
	ParticlesRandom _random;
	base::unique_qptr<RpWidget> _overlay;
	Animations::Basic _animation;
	QColor _accentColor;
	QColor _bg;
	float64 _glow = 0.;
	float64 _stagger = 0.;
	float64 _rowDuration = 0.;
	crl::time _started = 0;
	int _ratio = 0;
	int _width = 0;
	int _left = 0;
	int _textWidth = 0;
	int _band = 0;
	int _cell = 0;
	int _noiseColumns = 0;
	int _rows = 0;
	int _firstOrdinal = 0;
	int _startScroll = 0;
	int _anchor = 0;
	int _shift = 0;
	rpl::lifetime _lifetime;

};

} // namespace Ui
