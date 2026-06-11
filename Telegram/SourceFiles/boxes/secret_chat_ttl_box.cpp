/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/secret_chat_ttl_box.h"

#include "base/event_filter.h"
#include "lang/lang_keys.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/vertical_drum_picker.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"

namespace {

[[nodiscard]] not_null<Ui::VerticalDrumPicker*> CreateWheel(
		not_null<Ui::RpWidget*> parent,
		int count,
		int startIndex,
		const QString &unit) {
	const auto itemHeight = st::historyMessagesTTLPickerItemHeight;
	auto paint = [=](QPainter &p, QRectF rect, int index) {
		p.drawText(
			rect,
			QString::number(
			index)
			+ unit,
			style::al_center);
	};
	return Ui::CreateChild<Ui::VerticalDrumPicker>(
		parent,
		Ui::VerticalDrumPicker::DefaultPaintCallback(
			st::boxTextFont,
			itemHeight,
			std::move(paint)),
		count,
		itemHeight,
		startIndex,
		true);
}

} // namespace

void SecretChatTtlBox(
		not_null<Ui::GenericBox*> box,
		TimeId current,
		Fn<void(TimeId)> save) {
	box->setTitle(tr::lng_secret_chat_ttl_title());
	box->setWidth(st::boxWideWidth);

	const auto content = box->addRow(
		object_ptr<Ui::FixedHeightWidget>(
			box,
			st::historyMessagesTTLPickerHeight));

	const auto hours = CreateWheel(
		content,
		24,
		(current / 3600) % 24,
		u"h"_q);
	const auto minutes = CreateWheel(
		content,
		60,
		(current / 60) % 60,
		u"m"_q);
	const auto seconds = CreateWheel(content, 60, current % 60, u"s"_q);

	content->sizeValue(
	) | rpl::on_next(
		[=](const QSize &s) {
		const auto third = s.width() / 3;
		hours->setGeometry(0, 0, third, s.height());
		minutes->setGeometry(third, 0, third, s.height());
		seconds->setGeometry(
			2 * third,
			0,
			s.width() - 2 * third,
			s.height());
	},
		content->lifetime());

	const auto itemHeight = st::historyMessagesTTLPickerItemHeight;
	content->paintRequest(
	) | rpl::on_next(
		[=](const QRect &clip) {
		auto p = QPainter(content);
		p.fillRect(clip, Qt::transparent);
		const auto lineRect = QRect(
			0,
			content->height() / 2,
			content->width(),
			st::defaultInputField.borderActive);
		p.fillRect(
			lineRect.translated(0, itemHeight / 2),
			st::activeLineFg);
		p.fillRect(
			lineRect.translated(0, -itemHeight / 2),
			st::activeLineFg);
	},
		content->lifetime());

	base::install_event_filter(
		box,
		[=](not_null<QEvent*> e) {
		if (e->type() == QEvent::KeyPress) {
			hours->handleKeyEvent(
				static_cast<QKeyEvent*>(
				e.get()));
		}
		return base::EventFilterResult::Continue;
	});

	box->addButton(
		tr::lng_settings_save(),
		[=] {
		const auto ttl = hours->index() * 3600
			+ minutes->index() * 60
			+ seconds->index();
		const auto onstack = save;
		box->closeBox();
		onstack(ttl);
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	if (current > 0) {
		box->addLeftButton(
			tr::lng_manage_messages_ttl_disable(),
			[=] {
			const auto onstack = save;
			box->closeBox();
			onstack(0);
		});
	}
}
