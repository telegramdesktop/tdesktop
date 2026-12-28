/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_sidebar_button.h"

#include "lang/lang_keys.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/labels.h"
#include "ui/painter.h"

#include "styles/style_settings.h"

namespace Settings {

SidebarButton::SidebarButton(
	not_null<QWidget*> parent,
	rpl::producer<QString> title,
	const style::icon *icon,
	Role role,
	rpl::producer<bool> selected)
: SettingsButton(
	parent,
	rpl::combine(
		std::move(title),
		rpl::duplicate(selected)
	) | rpl::map([](const QString &text, bool active) {
		return active ? tr::bold(text) : tr::marked(text);
	}),
	st::settingsButton)
, _icon(icon)
, _role(role) {
	setAllowTextLines();
	rpl::combine(
		std::move(selected),
		rpl::single(rpl::empty) | rpl::then(style::PaletteChanged())
	) | rpl::on_next([=](bool active, rpl::empty_value) {
		if (std::exchange(_selected, active) != active) {
			accessibilityStateChanged({ .selected = true });
		}
		const auto color = active
			? std::make_optional(st::activeButtonFg->c)
			: std::nullopt;
		setColorOverride(color);
		for (const auto child : children()) {
			if (const auto label = dynamic_cast<Ui::FlatLabel*>(child)) {
				label->setTextColorOverride(color);
			}
		}
		update();
	}, lifetime());
}

SidebarButton::SidebarButton(
	not_null<QWidget*> parent,
	rpl::producer<QString> title,
	const style::SettingsButton &st)
: SettingsButton(parent, std::move(title), st)
, _icon(nullptr)
, _role(Role::Result) {
}

Ui::AccessibilityState SidebarButton::accessibilityState() const {
	return (_role == Role::Section)
		? Ui::AccessibilityState{ .selectable = true, .selected = _selected }
		: SettingsButton::accessibilityState();
}

QRect SidebarButton::background() const {
	const auto x = (_role == Role::Result)
		? st::settingsSidebarCardInset
		: (_role == Role::Scale)
		? st::settingsSidebarInset + st::settingsSidebarCardInset
		: st::settingsSidebarInset;
	const auto y = st::settingsSidebarVertical;
	return rect().adjusted(x, y, -x, -y);
}

QImage SidebarButton::prepareRippleMask() const {
	const auto draw = [=](QPainter &p) {
		const auto radius = st::settingsSidebarRadius;
		p.drawRoundedRect(background(), radius, radius);
	};
	return Ui::RippleAnimation::MaskByDrawer(size(), false, draw);
}

void SidebarButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto scale = (_role == Role::Scale);
	const auto result = (_role == Role::Result);
	if (result) {
		p.fillRect(rect(), st::boxBg);
	}
	const auto over = (isOver() || isDown()) && !isDisabled();
	if (_selected || over) {
		const auto hq = PainterHighQualityEnabler(p);
		const auto radius = st::settingsSidebarRadius;
		p.setPen(Qt::NoPen);
		p.setBrush(_selected
			? (over ? st::activeButtonBgOver : st::activeButtonBg)
			: result ? st::lightButtonBgOver
			: scale ? st::windowBgOver
			: st::boxBg);
		p.drawRoundedRect(background(), radius, radius);
	}
	paintRipple(p, 0, 0, _selected ? &st::activeButtonBgRipple->c : nullptr);
	paintText(p, over, width());
	if (scale) {
		paintToggle(p, width());
	}
	if (_icon) {
		const auto x = st().iconLeft;
		const auto y = (height() - _icon->height()) / 2;
		if (_selected) {
			_icon->paint(p, x, y, width(), st::activeButtonFg->c);
		} else {
			_icon->paint(p, x, y, width());
		}
	}
}

} // namespace Settings
