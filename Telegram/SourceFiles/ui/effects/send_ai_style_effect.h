/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/effects/drifting_particles.h"

namespace Ui {

class SendAiStyleEffect final {
public:
	enum class Placement : uchar {
		Send,
		Schedule,
		Paid,
	};
	struct Layout {
		QRectF icon;
		QRectF bounds;
		QRectF pill;
		QColor color;
		float64 diameter = 0.;
		Placement placement = Placement::Send;
		bool stars = false;
	};

	explicit SendAiStyleEffect(Fn<void()> update);

	void setStars(bool shown);
	void startProgress();
	crl::time stopProgress();
	void reset();

	[[nodiscard]] float64 progressOpacity() const;
	void paint(QPainter &p, const Layout &layout);

private:
	static constexpr auto kSparklesMax = 6;

	struct Sparkle {
		float64 drift = 0.;
		float64 direction = 0.;
	};
	struct Sprite {
		QImage image;
		QColor color;
		int size = 0;
		int ratio = 0;
	};

	[[nodiscard]] bool tick(crl::time now);
	[[nodiscard]] bool animating(crl::time now) const;
	void refresh(crl::time now);
	void refreshStars(crl::time now);
	void refreshSparkles(crl::time now);
	[[nodiscard]] float64 starsOpacity(crl::time now) const;

	void paintStars(QPainter &p, const Layout &layout, crl::time now);
	void paintProgress(QPainter &p, const Layout &layout, crl::time now);
	void paintSparkles(
		QPainter &p,
		const Layout &layout,
		float64 opacity,
		crl::time now);
	[[nodiscard]] const QImage &sprite(float64 size, const QColor &color);

	const Fn<void()> _update;
	Animations::Basic _animation;
	ParticlesRandom _random;
	std::array<Sparkle, kSparklesMax> _sparkles;
	std::vector<Sprite> _sprites;
	rpl::lifetime _starsLifetime;

	crl::time _starsStarted = 0;
	crl::time _starsChanged = 0;
	float64 _starsFrom = 0.;
	float64 _starsTo = 0.;
	crl::time _progressStarted = 0;
	crl::time _progressStopped = 0;
	crl::time _sparklesGenerated = 0;
	bool _starsShown = false;
	bool _starsActive = false;
	bool _starsVisible = false;
	bool _painted = false;

};

} // namespace Ui
