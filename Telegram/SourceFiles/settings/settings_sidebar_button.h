/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/widgets/buttons.h"

namespace Settings {

class SidebarButton final : public Ui::SettingsButton {
public:
	enum class Role {
		Section,
		Action,
		Scale,
		Result,
	};

	SidebarButton(
		not_null<QWidget*> parent,
		rpl::producer<QString> title,
		const style::icon *icon,
		Role role,
		rpl::producer<bool> selected = rpl::single(false));

	SidebarButton(
		not_null<QWidget*> parent,
		rpl::producer<QString> title,
		const style::SettingsButton &st);

	Ui::AccessibilityState accessibilityState() const override;

private:
	QImage prepareRippleMask() const override;
	[[nodiscard]] QRect background() const;
	void paintEvent(QPaintEvent *e) override;

	const style::icon *const _icon;
	const Role _role;
	bool _selected = false;

};

} // namespace Settings
