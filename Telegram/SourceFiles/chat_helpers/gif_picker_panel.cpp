/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/gif_picker_panel.h"

#include "base/event_filter.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/tabbed_panel.h"
#include "chat_helpers/tabbed_selector.h"
#include "data/data_document.h"
#include "data/data_peer.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"

#include <QtWidgets/QApplication>

namespace ChatHelpers {

base::unique_qptr<TabbedPanel> ShowGifPickerPanel(
		not_null<QWidget*> parent,
		not_null<Ui::RpWidget*> button,
		std::shared_ptr<Show> show,
		not_null<PeerData*> peer,
		Fn<void(not_null<DocumentData*>)> chosen) {
	const auto &pan = st::gifPickerPan;
	auto selector = object_ptr<TabbedSelector>(
		nullptr,
		TabbedSelectorDescriptor{
			.show = show,
			.st = pan,
			.level = PauseReason::TabbedPanel,
			.mode = TabbedSelector::Mode::GifsOnly,
		});
	selector->setCurrentPeer(peer);
	auto result = base::make_unique_q<TabbedPanel>(
		parent,
		TabbedPanelDescriptor{
			.regularWindow = show->resolveWindow(),
			.ownedSelector = std::move(selector),
		});
	const auto panel = result.get();
	panel->setShowAnimationOrigin(Ui::PanelAnimation::Origin::BottomLeft);
	const auto search = pan.search.height
		+ rect::m::sum::v(pan.searchMargin)
		+ st::gifsPadding.top();
	const auto row = st::inlineMediaHeight + st::inlineResultsSkip;
	panel->setDesiredHeightValues(
		1.,
		search + row - st::inlineResultsSkip,
		search + 3 * row - st::inlineResultsSkip);
	const auto reposition = crl::guard(button, [=] {
		const auto anchor = Ui::MapFrom(parent, button, button->rect());
		const auto left = st::rtl()
			? parent->width() - anchor.x() - anchor.width()
			: anchor.x();
		panel->moveBottomRight(anchor.y(), left + panel->width());
	});
	button->geometryValue() | rpl::on_next(reposition, panel->lifetime());
	base::install_event_filter(
		panel,
		button->parentWidget(),
		[=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Move || e->type() == QEvent::Resize) {
				reposition();
			}
			return base::EventFilterResult::Continue;
		});
	panel->selector()->fileChosen() | rpl::on_next([=](
			const FileChosen &entry) {
		panel->hideAnimated();
		chosen(entry.document);
	}, panel->lifetime());
	base::install_event_filter(
		panel,
		qApp,
		[=](not_null<QEvent*> e) {
			if (e->type() == QEvent::MouseButtonPress) {
				const auto mouse = static_cast<QMouseEvent*>(e.get());
				const auto global = mouse->globalPosition().toPoint();
				const auto point = panel->mapFromGlobal(global);
				if (!panel->rect().contains(point)) {
					panel->hideAnimated();
				}
			}
			return base::EventFilterResult::Continue;
		});
	panel->showAnimated();
	panel->shownValue() | rpl::on_next([=](bool shown) {
		if (!shown) {
			panel->deleteLater();
		}
	}, panel->lifetime());
	return result;
}

} // namespace ChatHelpers
