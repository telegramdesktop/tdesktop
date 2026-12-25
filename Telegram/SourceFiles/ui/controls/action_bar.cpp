/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/action_bar.h"

#include "ui/controls/declarative_view.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/tooltip.h"
#include "ui/qt_object_factory.h"

#include "styles/style_widgets.h"

#include <QtGui/QPainter>

namespace Ui {
using Declarative::AnimatedLayout;

class ActionBar::Button final : public IconButton {
public:
	explicit Button(ActionBar *parent);

	void setAction(const ActionBarItem &action);
	void place(AnimatedLayout::Frame frame);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	const Declarative::Transition &_transition;
	const style::icon *_icon = nullptr;
	const style::icon *_previous = nullptr;
	float64 _opacity = 0.;
	bool _reversed = false;
	Animations::Simple _swap;

};

ActionBar::Button::Button(ActionBar *parent)
: IconButton(parent, parent->_st)
, _transition(parent->_transition) {
	InstallTooltip(this, [=] { return accessibleName(); });
}

void ActionBar::Button::setAction(const ActionBarItem &action) {
	setAccessibleName(action.text);
	setClickedCallback(action.execute);
	const auto icon = action.icon ? action.icon : &st().icon;
	if (_icon == icon) {
		return;
	}
	const auto reverse = (_previous == icon) && _swap.animating();
	const auto from = reverse ? 1. - _swap.value(1.) : 0.;
	_reversed = reverse && !_reversed;
	_swap.stop();
	_previous = std::exchange(_icon, icon);
	if (_previous && isVisible() && _transition.duration > 0) {
		_swap.start(
			[=] { update(); },
			from,
			1.,
			_transition.duration,
			_transition.easing);
	}
}

void ActionBar::Button::place(AnimatedLayout::Frame frame) {
	const auto leaving = (frame.phase == AnimatedLayout::Phase::Leaving);
	if (leaving != testAttribute(Qt::WA_TransparentForMouseEvents)) {
		setAttribute(Qt::WA_TransparentForMouseEvents, leaving);
		if (leaving) {
			setClickedCallback(nullptr);
		}
	}
	_opacity = frame.opacity;
	moveToLeft(frame.rect.x(), frame.rect.y());
	if (isHidden()) {
		show();
	}
	update();
}

void ActionBar::Button::paintEvent(QPaintEvent *e) {
	if (!isVisible()) {
		return;
	}
	const auto progress = _swap.value(1.);
	const auto color = anim::color(
		st::menuIconFg,
		st::menuIconFgOver,
		iconOverOpacity());
	auto p = QPainter(this);
	p.setOpacity(_opacity);
	paintRipple(p, st().rippleAreaPosition);
	const auto paint = [&](
			const style::icon *icon,
			QPoint offset,
			float64 t) {
		p.setOpacity(_opacity * t);
		icon->paintInCenter(p, rect().translated(offset * (1. - t)), color);
	};
	const auto enter = _transition.enter;
	const auto exit = _transition.exit;
	if (progress < 1.) {
		paint(_previous, _reversed ? enter : exit, 1. - progress);
	}
	paint(_icon, _reversed ? exit : enter, progress);
}

ActionBar::ActionBar(
	QWidget *parent,
	const style::IconButton &st,
	int maxActions,
	int maxStep,
	Declarative::Transition transition)
: RpWidget(parent)
, _st(st)
, _maxActions(maxActions)
, _maxStep(maxStep)
, _transition(std::move(transition))
, _layout(_transition, [=](int key, AnimatedLayout::Frame frame) {
	const auto i = _buttons.find(key);
	if (frame.phase == AnimatedLayout::Phase::Removed) {
		i->second->hide();
		i->second->deleteLater();
		_buttons.erase(i);
	} else {
		i->second->place(frame);
	}
}) {
	Expects(_maxActions > 0 && _st.width > 0 && _maxStep >= _st.width);
}

void ActionBar::setActions(std::vector<ActionBarItem> actions) {
	Expects(actions.size() <= _maxActions);

	_actions = std::move(actions);
	layoutButtons(anim::type::normal);
}

void ActionBar::showEvent(QShowEvent *e) {
	RpWidget::showEvent(e);
	layoutButtons(anim::type::instant);
}

void ActionBar::resizeEvent(QResizeEvent *e) {
	layoutButtons(anim::type::instant);
}

int ActionBar::shownCount() const {
	return std::min(width() / _st.width, int(_actions.size()));
}

void ActionBar::layoutButtons(anim::type animated) {
	const auto shown = isVisible() ? shownCount() : 0;
	const auto step = std::clamp(width() / _maxActions, _st.width, _maxStep);
	const auto top = (height() - _st.height) / 2;
	auto targets = std::vector<AnimatedLayout::Target>();
	targets.reserve(shown);
	for (auto i = 0; i != shown; ++i) {
		const auto &action = _actions[i];
		auto &button = _buttons[action.key];
		if (!button) {
			button = CreateChild<Button>(this);
		}
		button->setAction(action);
		targets.push_back({
			action.key,
			QRect(width() - (i + 1) * step, top, _st.width, _st.height),
		});
	}
	_layout.set(
		std::move(targets),
		isVisible() ? animated : anim::type::instant);
}

void ActionBar::fillMenu(
		not_null<PopupMenu*> menu,
		Menu::TriggeredSource source) const {
	const auto start = (source == Menu::TriggeredSource::Keyboard)
		? 0
		: shownCount();
	for (auto i = start; i != int(_actions.size()); ++i) {
		const auto &action = _actions[i];
		menu->addAction(action.text, action.execute, action.icon);
	}
}

namespace Declarative {

Item Actions(not_null<RpWidget*> parent, ActionsArgs args) {
	const auto bar = CreateChild<ActionBar>(
		parent,
		args.st,
		args.maxActions,
		args.maxStep,
		std::move(args.transition));
	std::move(args.items) | rpl::on_next([=](
			std::vector<ActionBarItem> &&items) {
		bar->setActions(std::move(items));
	}, bar->lifetime());
	if (args.bind) {
		*args.bind = bar;
	}
	return Flexible(Widget(bar, { 0, args.st.height }));
}

} // namespace Declarative
} // namespace Ui
