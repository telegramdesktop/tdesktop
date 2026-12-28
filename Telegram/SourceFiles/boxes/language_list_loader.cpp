/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/language_list_loader.h"

#include "boxes/language_box.h"
#include "lang/lang_cloud_manager.h"
#include "lang/lang_instance.h"
#include "lang/lang_keys.h"
#include "settings/settings_common.h"
#include "ui/effects/skeleton_glare.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_passport.h"
#include "styles/style_settings.h"

namespace {

Fn<void()> ShowSkeleton(
		not_null<Ui::VerticalLayout*> rows,
		rpl::producer<int> available) {
	const auto height = LanguageList::RowHeight();
	const auto overlay = rows->add(object_ptr<Ui::FixedHeightWidget>(rows));
	const auto glare = overlay->lifetime().make_state<Ui::Skeleton::Glare>(
		overlay,
		st::windowBg->c);
	const auto fade = overlay->lifetime()
		.make_state<Ui::Animations::Simple>();
	std::move(available) | rpl::on_next([=](int h) {
		overlay->resize(overlay->width(), h);
	}, overlay->lifetime());
	overlay->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(overlay);
		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(fade->value(1.));
		p.fillRect(clip, st::windowBg);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		const auto w = overlay->width();
		const auto pad = st::passportRowPadding.left();
		const auto radio = st::langsRadio.diameter;
		const auto left = 2 * pad + radio;
		const auto unit = std::max(w - left - pad, 0) / 12;
		const auto bar = st::normalFont->height / 2;
		const auto start = st::defaultBox.margin.top();
		for (auto i = 0; start + i * height < clip.bottom(); ++i) {
			const auto y = start + i * height;
			const auto circle = QRect(
				pad,
				y + (height - radio) / 2,
				radio,
				radio);
			p.drawEllipse(style::rtlrect(circle, w));
			const auto line = [&](int top, int length, int h) {
				const auto rect = QRect(
					left,
					top + (h - bar) / 2,
					length,
					bar);
				const auto radius = bar / 2.;
				p.drawRoundedRect(style::rtlrect(rect, w), radius, radius);
			};
			const auto top = y + st::passportRowPadding.top();
			line(top, (3 + i % 3) * unit, st::semiboldFont->height);
			line(
				top + st::semiboldFont->height + st::passportRowSkip,
				(2 + (i + 1) % 3) * unit,
				st::normalFont->height);
		}
		glare->paint(p, overlay->size());
	}, overlay->lifetime());
	return [=] {
		if (anim::Disabled()) {
			overlay->deleteLater();
			return;
		}
		glare->stop();
		overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
		overlay->raise();
		overlay->show();
		const auto repaint = [=] {
			overlay->update();
			if (!fade->animating()) {
				overlay->hide();
				overlay->deleteLater();
			}
		};
		fade->start(repaint, 1., 0., st::fadeWrapDuration);
	};
}

} // namespace

void LoadLanguageList(
		not_null<Ui::VerticalLayout*> rows,
		rpl::producer<int> available,
		Fn<void(not_null<LanguageList*>)> ready) {
	rows->clear();
	auto &manager = Lang::CurrentCloudManager();
	const auto show = [=] {
		ready(rows->add(object_ptr<LanguageList>(rows)));
	};
	if (!manager.languageList().empty()) {
		show();
	} else {
		const auto reveal = ShowSkeleton(rows, rpl::duplicate(available));
		rpl::merge(
			manager.languageListChanged(),
			manager.languageListFailed()
		) | rpl::take(1) | rpl::on_next([=, &manager] {
			if (manager.languageList().empty()) {
				rows->clear();
				const auto retry = Settings::AddButtonWithIcon(
					rows,
					tr::lng_bot_download_retry(),
					st::settingsButtonLightNoIcon);
				retry->setClickedCallback([=] {
					LoadLanguageList(rows, rpl::duplicate(available), ready);
				});
			} else {
				rows->detachRows();
				show();
				reveal();
			}
		}, rows->lifetime());
	}
	manager.requestLanguageList();
}
