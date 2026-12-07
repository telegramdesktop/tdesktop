/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_link_preview.h"

#include "data/data_thread.h"
#include "history/view/history_view_preview_tooltip.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/elastic_scroll.h"
#include "window/window_session_controller.h"

namespace HistoryView {
namespace {

constexpr auto kRepeatDelay = crl::time(300);

} // namespace

bool LinkPreview::Setting::operator==(const Setting &other) const {
	return controlId == other.controlId
		&& section->samePreviewSection(other.section);
}

bool LinkPreview::suppressRepeat(const Target &target) {
	if (!_changedAt
		|| _last != target
		|| crl::now() - _changedAt >= kRepeatDelay) {
		return false;
	}
	_changedAt = 0;
	return true;
}

void LinkPreview::showTooltip(
		not_null<QWidget*> source,
		not_null<PreviewTooltip*> tooltip,
		Target target) {
	QObject::connect(
		source.get(),
		&QObject::destroyed,
		tooltip.get(),
		[=] {
			tooltip->hide();
			tooltip->deleteLater();
		});
	remember(std::move(target));
	tooltip->raise();
	tooltip->setShownAnimated(true);
}

void LinkPreview::remember(Target target) {
	_last = std::move(target);
	_changedAt = crl::now();
}

Core::DeepLinks::PreviewHandlers LinkPreview::handlers(
		not_null<QWidget*> source,
		Ui::ElasticScroll *scroll,
		Window::SessionController *controller,
		PreviewDestination destination,
		QPoint globalPoint) {
	if (!scroll || !controller) {
		return {};
	}
	const auto weak = base::make_weak(controller);
	const auto thread = base::make_weak(destination.thread);
	const auto rootId = destination.repliesRootId;
	const auto ready = [owner = QPointer(source.get()),
			area = QPointer(scroll),
			weak] {
		return owner && owner->isVisible() && area && weak;
	};
	return {
		.showSettingsControl = [=, this](
				Settings::Type section,
				const QString &id) {
			if (!ready()) {
				return false;
			}
			return showSettings(
				source,
				scroll,
				controller,
				globalPoint,
				{ section, id });
		},
		.showVersion = [=, this] {
			if (ready()) {
				showVersion(
					source,
					scroll,
					controller,
					{ thread.get(), rootId },
					globalPoint);
			}
		},
	};
}

} // namespace HistoryView
