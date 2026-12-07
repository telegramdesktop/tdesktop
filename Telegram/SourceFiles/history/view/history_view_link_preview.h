/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/deep_links/deep_links_preview.h"
#include "crl/crl_time.h"

#include <variant>

namespace Ui {
class ElasticScroll;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView {

class PreviewTooltip;

class LinkPreview final {
public:
	[[nodiscard]] Core::DeepLinks::PreviewHandlers handlers(
		not_null<QWidget*> source,
		Ui::ElasticScroll *scroll,
		Window::SessionController *controller,
		QPoint globalPoint);

private:
	struct Version {
		bool operator==(const Version &) const = default;
	};
	struct Setting {
		Settings::Type section;
		QString controlId;

		bool operator==(const Setting &other) const;
	};
	using Target = std::variant<Version, Setting>;

	bool showSettings(
		not_null<QWidget*> source,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<Window::SessionController*> controller,
		QPoint globalPoint,
		Setting setting);
	void showTooltip(
		not_null<QWidget*> source,
		not_null<PreviewTooltip*> tooltip,
		Target target);
	bool suppressRepeat(const Target &target);
	void remember(Target target);

	Target _last = Version();
	crl::time _changedAt = 0;

};

} // namespace HistoryView
