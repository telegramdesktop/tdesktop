/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_ai_tooltip.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "ui/widgets/tooltip.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_widgets.h"

namespace HistoryView::Controls {

ComposeTooltipManager::ComposeTooltipManager(
	not_null<QWidget*> parent,
	not_null<Ui::RpWidget*> button,
	rpl::producer<TextWithEntities> text,
	base::const_string prefKey)
: _button(button)
, _prefKey(prefKey) {
	_tooltip.reset(Ui::CreateChild<Ui::ImportantTooltip>(
		parent,
		Ui::MakeTooltipWithClose(
			parent,
			std::move(text),
			st::historyMessagesTTLLabel.minWidth,
			st::ttlMediaImportantTooltipLabel,
			st::importantTooltipHide,
			st::defaultImportantTooltip.padding,
			[=] { hideAndRemember(); }),
		st::historyAiComposeTooltip));
	_tooltip->toggleFast(false);
	_button->geometryValue(
	) | rpl::on_next([=](const QRect &geometry) {
		if (!geometry.isEmpty()) {
			updateGeometry();
		}
	}, _tooltip->lifetime());
}

void ComposeTooltipManager::hideAndRemember() {
	if (!Core::App().settings().readPref<bool>(_prefKey)) {
		Core::App().settings().writePref<bool>(_prefKey, true);
	}
	_shown = false;
	_tooltip->toggleAnimated(false);
}

void ComposeTooltipManager::updateVisibility(bool buttonShown) {
	const auto showTooltip = buttonShown
		&& !Core::App().settings().readPref<bool>(_prefKey);
	if (showTooltip) {
		updateGeometry();
	}
	if ((_shown != showTooltip)
		|| (showTooltip && _tooltip->isHidden())) {
		_shown = showTooltip;
		_tooltip->toggleAnimated(showTooltip);
	}
}

void ComposeTooltipManager::updateGeometry() {
	if (_button->isHidden()) {
		return;
	}
	const auto skip = st::historyAiComposeTooltipSkip;
	const auto position = Ui::MapFrom(
		_tooltip->parentWidget(),
		_button,
		QPoint());
	const auto area = QRect(position, _button->size());
	_tooltip->pointAt(area.adjusted(0, -skip, 0, skip));
}

void ComposeTooltipManager::raise() {
	_tooltip->raise();
}

void ComposeTooltipManager::hideFast() {
	_tooltip->toggleFast(false);
}

void ComposeTooltipManager::showFinished() {
	hideFast();
	updateVisibility(!_button->isHidden());
}

} // namespace HistoryView::Controls
