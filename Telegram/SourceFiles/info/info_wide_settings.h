/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "settings/settings_type.h"
#include "ui/effects/animations.h"

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Window {
class SectionMemento;
struct SectionShow;
} // namespace Window

namespace Info {

class ContentWidget;
class Memento;
class SettingsTransition;
class WrapWidget;

class WideSettings final {
public:
	explicit WideSettings(not_null<WrapWidget*> content);
	~WideSettings();

	[[nodiscard]] static bool Fits(int width);
	[[nodiscard]] static float64 ProfileTintOpacity(QWidget *parent);
	[[nodiscard]] static bool Applies(not_null<WrapWidget*> content);
	[[nodiscard]] static const rpl::variable<::Settings::Type> *SelectionFor(
		not_null<WrapWidget*> wrap);
	[[nodiscard]] static bool IsMenuRequest(
		not_null<Window::SectionMemento*> memento);
	[[nodiscard]] static bool MenuVisible(not_null<WrapWidget*> content);
	[[nodiscard]] static int WidthFor(QSize parent);
	QRect layout(QSize parent, int width, SettingsTransition *transition);
	void paint(QPainter &p, QRect rect) const;
	void showFinished();
	void collapse();

	bool navigate(
		not_null<Memento*> memento,
		const Window::SectionShow &params);
	bool back();

private:
	[[nodiscard]] bool searching() const;
	[[nodiscard]] static ::Settings::Type Root(not_null<WrapWidget*> content);
	void refreshTop();
	void refreshDividers();

	const not_null<WrapWidget*> _content;
	rpl::variable<::Settings::Type> _selection;
	std::unique_ptr<WrapWidget> _sidebar;
	std::vector<base::unique_qptr<Ui::RpWidget>> _dividerTints;
	QPointer<ContentWidget> _defaultPage;

};

} // namespace Info
