/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_ai_tooltip.h"

#include "base/event_filter.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/tooltip.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_widgets.h"

#include <QtCore/QCoreApplication>
#include <QtGui/QInputMethodEvent>

namespace HistoryView::Controls {
namespace {

constexpr auto kComposeTooltipDuration = crl::time(4000);

void PointAtButton(
		not_null<Ui::ImportantTooltip*> tooltip,
		not_null<Ui::RpWidget*> button) {
	const auto skip = st::historyAiComposeTooltipSkip;
	const auto position = Ui::MapFrom(
		tooltip->parentWidget(),
		button,
		QPoint());
	const auto area = QRect(position, button->size());
	tooltip->pointAt(area.adjusted(0, -skip, 0, skip));
}

} // namespace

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
	PointAtButton(_tooltip.get(), _button);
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

base::unique_qptr<Ui::ImportantTooltip> ShowComposeTooltip(
		not_null<QWidget*> parent,
		not_null<Ui::RpWidget*> button,
		TextWithEntities text) {
	auto result = base::make_unique_q<Ui::ImportantTooltip>(
		parent,
		object_ptr<Ui::PaddingWrap<Ui::FlatLabel>>(
			parent,
			Ui::MakeNiceTooltipLabel(
				parent,
				rpl::single(std::move(text)),
				st::historyMessagesTTLLabel.minWidth,
				st::ttlMediaImportantTooltipLabel),
			st::defaultImportantTooltip.padding),
		st::historyAiComposeTooltip);
	const auto raw = result.get();
	raw->setAttribute(Qt::WA_TransparentForMouseEvents);
	raw->setHiddenCallback([=] {
		raw->deleteLater();
	});
	PointAtButton(raw, button);
	raw->raise();
	raw->toggleAnimated(true);
	raw->hideAfter(kComposeTooltipDuration);
	base::install_event_filter(
		raw,
		QCoreApplication::instance(),
		[=](not_null<QEvent*> e) {
			const auto type = e->type();
			const auto typed = [&] {
				const auto event = static_cast<QInputMethodEvent*>(e.get());
				return !event->commitString().isEmpty()
					|| !event->preeditString().isEmpty();
			};
			if (type == QEvent::MouseButtonPress
				|| type == QEvent::KeyPress
				|| (type == QEvent::InputMethod && typed())) {
				raw->toggleAnimated(false);
			}
			return base::EventFilterResult::Continue;
		});
	return result;
}

} // namespace HistoryView::Controls
