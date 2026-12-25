/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/rhi_overlay.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#include "ui/gl/gl_detection.h"
#include "ui/widgets/shadow.h"
#include "ui/resize_area.h"

#include <QBackingStore>
#include <qpa/qplatformbackingstore.h>
#include <rhi/qrhi.h>
#endif

namespace Ui {

QRect RhiOverlayRect(QWidget *widget) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) \
	&& !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (!Ui::GL::WidgetsRhiEnabled()) {
		return {};
	}
	const auto window = widget->window();
	const auto store = window->backingStore();
	const auto handle = store ? store->handle() : nullptr;
	const auto rhi = (handle && window->windowHandle())
		? handle->rhi(window->windowHandle())
		: nullptr;
	if (!rhi || rhi->isDeviceLost()) {
		return {};
	}
	// A topmost texture must yield to ordinary widgets above the widget.
	auto area = widget->rect();
	auto offset = QPoint();
	for (auto child = widget; !child->isWindow();) {
		const auto parent = child->parentWidget();
		offset += child->pos();
		area.translate(child->pos());
		area &= parent->rect();
		if (area.isEmpty()
			|| (!parent->mask().isEmpty()
				&& !QRegion(area).subtracted(parent->mask()).isEmpty())) {
			return {};
		}
		const auto &siblings = parent->children();
		for (auto i = siblings.crbegin(); i != siblings.crend(); ++i) {
			if (*i == child) {
				break;
			}
			const auto above = qobject_cast<QWidget*>(*i);
			if (above
				&& above->isVisible()
				&& !above->isWindow()
				&& above->geometry().intersects(area)
				&& !dynamic_cast<ResizeArea*>(above)) {
				if (dynamic_cast<PlainShadow*>(above)) {
					const auto rest = QRegion(area) - above->geometry();
					if (rest.rectCount() == 1) {
						area = rest.boundingRect();
						continue;
					}
				}
				return {};
			}
		}
		child = parent;
	}
	return area.translated(-offset);
#else
	return {};
#endif
}

} // namespace Ui
