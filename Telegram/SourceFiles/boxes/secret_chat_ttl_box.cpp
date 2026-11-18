/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/secret_chat_ttl_box.h"

#include "base/event_filter.h"
#include "lang/lang_keys.h"
#include "secret_chats/secret_chats_lifetime.h"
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
	const auto result = Ui::CreateChild<Ui::VerticalDrumPicker>(
		parent,
		Ui::VerticalDrumPicker::DefaultPaintCallback(
			st::boxTextFont,
			itemHeight,
			std::move(paint)),
		count,
		itemHeight,
		startIndex);
	result->setAttribute(Qt::WA_TransparentForMouseEvents);
	return result;
}

void HandlePickerPress(
		not_null<Ui::VerticalDrumPicker*> picker,
		not_null<QMouseEvent*> e) {
	if (e->type() == QEvent::MouseButtonPress) {
		picker->handleMouseEvent(e);
		return;
	}
	auto press = QMouseEvent(
		QEvent::MouseButtonPress,
		e->position(),
		e->globalPosition(),
		e->button(),
		e->buttons(),
		e->modifiers());
	picker->handleMouseEvent(&press);
}

} // namespace

SecretChatTtlParts SecretChatTtlPartsFrom(TimeId ttl) {
	return {
		.days = ttl / 86400,
		.hours = (ttl / 3600) % 24,
		.minutes = (ttl / 60) % 60,
		.seconds = ttl % 60,
	};
}

TimeId SecretChatTtlSeconds(SecretChatTtlParts parts) {
	return parts.days * 86400
		+ parts.hours * 3600
		+ parts.minutes * 60
		+ parts.seconds;
}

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

	const auto parts = SecretChatTtlPartsFrom(current);
	const auto days = CreateWheel(
		content,
		SecretChats::kMaxTtlDays + 1,
		std::min(parts.days, SecretChats::kMaxTtlDays),
		u"d"_q);
	const auto hours = CreateWheel(content, 24, parts.hours, u"h"_q);
	const auto minutes = CreateWheel(content, 60, parts.minutes, u"m"_q);
	const auto seconds = CreateWheel(content, 60, parts.seconds, u"s"_q);

	const auto selectedTtl = [=] {
		return SecretChatTtlSeconds({
			.days = days->index(),
			.hours = hours->index(),
			.minutes = minutes->index(),
			.seconds = seconds->index(),
		});
	};
	auto showSubday
		= rpl::combine(
		days->value(),
		hours->value(),
		minutes->value(),
		seconds->value()
	) | rpl::map(
		[=] {
		return (days->index() < SecretChats::kMaxTtlDays)
			|| (current > SecretChats::kMaxTtl
				&& selectedTtl() == current);
	}) | rpl::distinct_until_changed();

	rpl::combine(
		content->sizeValue(),
		std::move(showSubday)
	) | rpl::on_next(
		[=](const QSize &s, bool subday) {
		hours->setVisible(subday);
		minutes->setVisible(subday);
		seconds->setVisible(subday);
		const auto quarter = s.width() / 4;
		days->setGeometry(
			0,
			0,
			subday ? quarter : s.width(),
			s.height());
		hours->setGeometry(quarter, 0, quarter, s.height());
		minutes->setGeometry(2 * quarter, 0, quarter, s.height());
		seconds->setGeometry(
			3 * quarter,
			0,
			s.width() - 3 * quarter,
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

	struct State {
		Ui::VerticalDrumPicker *active = nullptr;
		Ui::VerticalDrumPicker *keyboard = nullptr;
	};
	const auto state = box->lifetime().make_state<State>();
	const auto pickerAt = [=](int x) {
		return (hours->isHidden() || x < hours->x())
			? days
			: (x < minutes->x())
			? hours
			: (x < seconds->x())
			? minutes
			: seconds;
	};
	base::install_event_filter(
		content,
		[=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Wheel) {
			const auto w = static_cast<QWheelEvent*>(e.get());
			pickerAt(int(w->position().x()))->handleWheelEvent(w);
		} else if (type == QEvent::MouseButtonPress
			|| type == QEvent::MouseButtonDblClick) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			state->active = pickerAt(int(m->position().x()));
			state->keyboard = state->active;
			HandlePickerPress(state->active, m);
		} else if (type == QEvent::MouseMove
			|| type == QEvent::MouseButtonRelease) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			const auto picker = state->active
				? state->active
				: pickerAt(int(m->position().x())).get();
			picker->handleMouseEvent(m);
			if (type == QEvent::MouseButtonRelease) {
				state->active = nullptr;
			}
		}
		return base::EventFilterResult::Continue;
	});
	base::install_event_filter(
		box,
		[=](not_null<QEvent*> e) {
		if (e->type() == QEvent::KeyPress) {
			const auto target = state->keyboard
				? state->keyboard
				: hours.get();
			const auto picker
				= target->isHidden() ? days.get() : target;
			picker->handleKeyEvent(
				static_cast<QKeyEvent*>(
				e.get()));
		}
		return base::EventFilterResult::Continue;
	});

	box->addButton(
		tr::lng_settings_save(),
		[=] {
		const auto ttl = selectedTtl();
		const auto effective = (ttl == current)
			? ttl
			: std::min(ttl, SecretChats::kMaxTtl);
		const auto onstack = save;
		box->closeBox();
		onstack(effective);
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

void SecretChatSendTtlBox(
		not_null<Ui::GenericBox*> box,
		TimeId current,
		Fn<void(TimeId)> save) {
	box->setTitle(tr::lng_secret_chat_send_ttl());
	box->setWidth(st::boxWideWidth);

	const auto content = box->addRow(
		object_ptr<Ui::FixedHeightWidget>(
			box,
			st::historyMessagesTTLPickerHeight));

	const auto seconds = CreateWheel(
		content,
		61,
		std::clamp(current, TimeId(0), TimeId(60)),
		u"s"_q);

	content->sizeValue(
	) | rpl::on_next([=](const QSize &s) {
		seconds->setGeometry(0, 0, s.width(), s.height());
	}, content->lifetime());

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
		content,
		[=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Wheel) {
			seconds->handleWheelEvent(
				static_cast<QWheelEvent*>(
				e.get()));
		} else if (type == QEvent::MouseButtonPress
			|| type == QEvent::MouseButtonDblClick) {
			HandlePickerPress(
				seconds,
				static_cast<QMouseEvent*>(
				e.get()));
		} else if (type == QEvent::MouseMove
			|| type == QEvent::MouseButtonRelease) {
			seconds->handleMouseEvent(
				static_cast<QMouseEvent*>(
				e.get()));
		}
		return base::EventFilterResult::Continue;
	});
	base::install_event_filter(
		box,
		[=](not_null<QEvent*> e) {
		if (e->type() == QEvent::KeyPress) {
			seconds->handleKeyEvent(
				static_cast<QKeyEvent*>(
				e.get()));
		}
		return base::EventFilterResult::Continue;
	});

	box->addButton(
		tr::lng_settings_save(),
		[=] {
		const auto ttl = seconds->index();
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
