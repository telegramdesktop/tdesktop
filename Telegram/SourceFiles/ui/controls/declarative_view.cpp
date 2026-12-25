/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/declarative_view.h"

#include "ui/effects/numbers_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/tooltip.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/ui_utility.h"

#include "styles/style_widgets.h"

namespace Ui::Declarative {
namespace {

struct Counter {
	Counter(not_null<View*> view, style::font font);

	style::font font;
	NumbersAnimation animation;
};

Counter::Counter(not_null<View*> view, style::font font)
: font(font)
, animation(this->font, [=] { view->update(); }) {
}

} // namespace

Item Widget(not_null<RpWidget*> widget, QSize minimum) {
	return {
		.minimum = minimum,
		.place = [weak = QPointer<RpWidget>(widget)](
				QRect rect,
				bool visible) {
			const auto widget = weak.data();
			if (!widget) {
				return;
			}
			if (widget->size() == rect.size()) {
				widget->moveToLeft(rect.x(), rect.y());
			} else {
				widget->setGeometryToLeft(rect);
			}
			if (weak && widget->isHidden() == visible) {
				widget->setVisible(visible);
			}
		},
	};
}

View::View(QWidget *parent, style::color background)
: RpWidget(parent)
, _background(background) {
}

Item View::button(Button args) {
	const auto button = CreateChild<IconButton>(this, args.st);
	button->setAccessibleName(args.text);
	button->setClickedCallback(std::move(args.execute));
	InstallTooltip(button, [=] { return button->accessibleName(); });
	if (args.bind) {
		*args.bind = button;
	}
	return Widget(button, button->size());
}

Item View::number(Number args) {
	const auto counter = lifetime().make_state<Counter>(this, args.font);
	std::move(args.value) | rpl::distinct_until_changed(
	) | rpl::on_next([=](int value) {
		counter->animation.setText(QString::number(value), value);
		update();
	}, lifetime());
	return painted({
		.minimum = { args.font->width(args.reserve), args.font->height },
		.paint = [counter, fg = args.fg](QPainter &p, QSize size) {
			p.setPen(fg);
			counter->animation.paint(p, 0, 0, size.width());
		},
		.finishAnimating = [=] { counter->animation.finishAnimating(); },
	});
}

Item View::text(Text args) {
	return painted({
		.minimum = { args.font->width(args.value), args.font->height },
		.paint = [args = std::move(args)](QPainter &p, QSize size) {
			p.setFont(args.font);
			p.setPen(args.fg);
			DrawTextLeft(p, 0, 0, size.width(), args.value);
		},
	});
}

Item View::painted(Painted args) {
	const auto content = lifetime().make_state<Painted>(std::move(args));
	return {
		.minimum = content->minimum,
		.place = [=](QRect rect, bool visible) {
			_runs.push_back({
				visible ? style::rtlrect(rect, width()) : QRect(),
				content,
			});
		},
	};
}

void View::setContent(Item root) {
	Expects(!_root.place);

	_root = std::move(root);
	layoutContent();
	update();
}

void View::resizeContent(QSize size) {
	resize(size);
	if (testAttribute(Qt::WA_PendingResizeEvent)) {
		layoutContent();
	}
}

void View::finishAnimating() {
	for (const auto &run : _runs) {
		if (run.content->finishAnimating) {
			run.content->finishAnimating();
		}
	}
}

void View::resizeEvent(QResizeEvent *e) {
	layoutContent();
}

void View::layoutContent() {
	_runs.clear();
	if (_root.place) {
		_root.place(rect(), true);
	}
}

void View::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), _background);
	for (const auto &run : _runs) {
		if (run.rect.isEmpty()) {
			continue;
		}
		const auto last = (&run == &_runs.back());
		if (!last) {
			p.save();
		}
		p.translate(run.rect.topLeft());
		run.content->paint(p, run.rect.size());
		if (!last) {
			p.restore();
		}
	}
}

Slide::Slide(QWidget *parent, Args args)
: RpWidget(parent)
, _under(args.under)
, _background(args.background)
, _view(this, args.background) {
	hide();
	_under->geometryValue() | rpl::on_next([=](QRect rect) {
		setGeometry(rect);
		_view.resizeContent(rect.size());
		positionView(_animation.value(_shown ? 1. : 0.));
	}, lifetime());
	if (args.accessibleName) {
		std::move(args.accessibleName) | rpl::on_next([=](QString text) {
			_view.setAccessibleName(text);
		}, lifetime());
	}
}

void Slide::toggle(bool shown, anim::type animated) {
	if (_shown == shown && animated == anim::type::normal) {
		return;
	}
	_shown = shown;
	if (shown) {
		_view.finishAnimating();
		raise();
		show();
	}
	if (animated == anim::type::instant || !_under->isVisible()) {
		_animation.stop();
		_cache = QPixmap();
		positionView(shown ? 1. : 0.);
		setVisible(shown);
		return;
	}
	if (_cache.isNull()) {
		_cache = GrabWidget(_under, {}, _background->c);
	}
	_animation.start(
		[=](float64 progress) { positionView(progress); },
		shown ? 0. : 1.,
		shown ? 1. : 0.,
		st::slideWrapDuration,
		anim::easeOutCirc);
	_animation.setFinishedCallback([=] {
		_cache = QPixmap();
		setVisible(_shown);
	});
}

void Slide::positionView(float64 progress) {
	_view.move(0, anim::interpolate(-height(), 0, progress));
	update();
}

void Slide::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), _background);
	if (!_cache.isNull()) {
		p.drawPixmap(0, _view.y() + height(), _cache);
	}
}

} // namespace Ui::Declarative
