/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_sidebar.h"

#include "lang/lang_keys.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/scroll_area.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/ui_utility.h"

#include "styles/style_dialogs.h"
#include "styles/style_info.h"
#include "styles/style_settings.h"

#include <QtGui/QPainterPath>

namespace Settings {

void PaintSidebarCard(not_null<Ui::RpWidget*> wrap) {
	wrap->paintOn([=](QPainter &p) {
		const auto x = st::settingsSidebarInset;
		const auto radius = st::settingsSidebarRadius;
		const auto hq = PainterHighQualityEnabler(p);
		const auto rect = wrap->rect().adjusted(x, 0, -x, 0);
		const auto border = st::lineWidth;
		p.setPen(Qt::NoPen);
		p.setBrush(st::shadowFg);
		p.drawRoundedRect(rect, radius, radius);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(
			rect.adjusted(border, border, -border, -border),
			radius - border,
			radius - border);
	});
}

SidebarSearch::SidebarSearch(
	not_null<Ui::RpWidget*> parent,
	Fn<void()> open,
	Fn<void()> back)
: RpWidget(parent)
, _field(_controller.createField(this, st::settingsSidebarFilter).release())
, _back(Ui::CreateChild<Ui::IconButton>(this, st::settingsSidebarBack))
, _menu(Ui::CreateChild<Ui::IconButton>(this, st::settingsSidebarMenu))
, _clear(Ui::CreateChild<Ui::CrossButton>(this, st::dialogsCancelSearch)) {
	_back->setAccessibleName(tr::lng_go_back(tr::now));
	_back->setClickedCallback(std::move(back));
	_clear->setAccessibleName(tr::lng_sr_clear_search(tr::now));
	_clear->setClickedCallback([=] {
		_field->setText(QString());
		_field->setFocus();
	});
	_clear->hide(anim::type::instant);
	_field->changes() | rpl::on_next([=] {
		_clear->toggle(!_field->getLastText().isEmpty(), anim::type::normal);
	}, lifetime());
	_field->focusedChanges() | rpl::on_next([=](bool focused) {
		if (focused && !_searching) {
			open();
		}
	}, lifetime());
	parent->widthValue() | rpl::on_next([=](int width) {
		resize(width, st::infoLayerTopBarHeight);
		updateControls();
	}, lifetime());
	show();
}

Ui::SearchFieldController *SidebarSearch::controller() {
	return &_controller;
}

Ui::InputField *SidebarSearch::field() const {
	return _field;
}

Ui::IconButton *SidebarSearch::menu() const {
	return _menu;
}

void SidebarSearch::saveList() {
	const auto parent = parentWidget();
	const auto area = parent->rect().adjusted(0, height(), 0, 0);
	if (area.isEmpty() || !isVisible() || anim::Disabled()) {
		return;
	}
	const auto image = Ui::GrabWidget(parent, area, st::boxDividerBg->c);
	_previous = base::make_unique_q<Ui::RpWidget>(parent);
	_previous->setAttribute(Qt::WA_TransparentForMouseEvents);
	_previous->setGeometry(area);
	_previous->paintOn([=](QPainter &p) {
		const auto progress = _animation.value(_searching ? 1. : 0.);
		p.setOpacity(_searching ? 1. - progress : progress);
		p.drawPixmap(0, 0, image);
	});
}

void SidebarSearch::setSearching(bool searching) {
	if (_searching == searching) {
		return;
	}
	if (!searching) {
		_field->clearFocus();
		_field->setText(QString());
	}
	const auto from = _animation.value(_searching ? 1. : 0.);
	_searching = searching;
	if (_previous) {
		_previous->raise();
		_previous->show();
	}
	const auto tick = [=] {
		updateControls();
		if (_previous) {
			_previous->update();
		}
	};
	_animation.start(
		tick,
		from,
		searching ? 1. : 0.,
		st::dialogsFilterSlideDuration,
		anim::easeOutCubic);
	_animation.setFinishedCallback([=] { _previous = nullptr; });
	updateControls();
}

void SidebarSearch::updateControls() {
	const auto progress = _animation.value(_searching ? 1. : 0.);
	const auto inset = st::settingsSidebarInset;
	const auto left = anim::interpolate(inset, _back->width(), progress);
	const auto right = anim::interpolate(_menu->width(), inset, progress);
	const auto top = (height() - _field->height()) / 2;
	_back->setVisible(progress > 0.);
	_menu->setVisible(progress < 1.);
	_back->moveToLeft(anim::interpolate(-_back->width(), 0, progress), 0);
	_menu->moveToRight(anim::interpolate(0, -_menu->width(), progress), 0);
	_field->setGeometryToLeft(
		left,
		top,
		std::max(0, width() - left - right),
		_field->height());
	_clear->moveToRight(right, (height() - _clear->height()) / 2);
}

void RoundSidebarResults(
		not_null<Ui::ScrollArea*> scroll,
		not_null<Ui::RpWidget*> results) {
	const auto mask = Ui::CreateChild<Ui::RpWidget>(scroll->viewport());
	mask->setAttribute(Qt::WA_TransparentForMouseEvents);
	scroll->sizeValue() | rpl::on_next([=](QSize size) {
		mask->resize(size);
	}, mask->lifetime());
	results->heightValue() | rpl::on_next([=] {
		mask->update();
	}, mask->lifetime());
	mask->paintOn([=](QPainter &p) {
		const auto radius = st::settingsSidebarRadius;
		const auto inset = st::settingsSidebarInset;
		const auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRect(mask->rect());
		const auto height = std::min(results->height(), mask->height());
		const auto width = mask->width() - 2 * inset;
		const auto padding = st::settingsSidebarCardInset
			- st::settingsSidebarVertical;
		if (height > 2 * padding && width > 0) {
			path.addRoundedRect(
				QRect(inset, 0, width, height),
				radius,
				radius);
		}
		p.fillPath(path, st::boxDividerBg);
	});
	mask->show();
}

} // namespace Settings
