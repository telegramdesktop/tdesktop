/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/controls/declarative_layout.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace style {
struct IconButton;
} // namespace style

namespace Ui::Declarative {

struct Painted {
	QSize minimum;
	Fn<void(QPainter&, QSize)> paint;
	Fn<void()> finishAnimating;
};

struct Number {
	rpl::producer<int> value;
	style::font font;
	style::color fg;
	QString reserve = u"0"_q;
};

struct Text {
	QString value;
	style::font font;
	style::color fg;
};

struct Button {
	const style::IconButton &st;
	QString text;
	Fn<void()> execute;
	RpWidget **bind = nullptr;
};

[[nodiscard]] Item Widget(not_null<RpWidget*> widget, QSize minimum);

class View final : public RpWidget {
public:
	View(QWidget *parent, style::color background);

	[[nodiscard]] Item painted(Painted args);
	[[nodiscard]] Item button(Button args);
	[[nodiscard]] Item number(Number args);
	[[nodiscard]] Item text(Text args);
	void setContent(Item root);
	void resizeContent(QSize size);
	void finishAnimating();

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	struct Run {
		QRect rect;
		not_null<Painted*> content;
	};

	void layoutContent();

	const style::color _background;
	Item _root;
	std::vector<Run> _runs;

};

class Slide final : public RpWidget {
public:
	struct Args {
		not_null<RpWidget*> under;
		style::color background;
		rpl::producer<QString> accessibleName;
	};

	Slide(QWidget *parent, Args args);

	[[nodiscard]] View *entity() { return &_view; }
	void toggle(bool shown, anim::type animated);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	void positionView(float64 progress);

	const not_null<RpWidget*> _under;
	const style::color _background;
	View _view;
	QPixmap _cache;
	bool _shown = false;
	Animations::Simple _animation;

};

} // namespace Ui::Declarative
