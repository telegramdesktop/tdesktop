/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/secret_chat_ttl_box.h"

#include "base/event_filter.h"
#include "data/data_secret_chat.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_lifetime.h"
#include "ui/boxes/time_picker_box.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/widgets/vertical_drum_picker.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"

namespace {

[[nodiscard]] not_null<Ui::VerticalDrumPicker*> CreateWheel(
		not_null<Ui::RpWidget*> parent,
		int count,
		int startIndex,
		tr::phrase<lngtag_count> unit) {
	const auto itemHeight = st::historyMessagesTTLPickerItemHeight;
	auto paint = [=](QPainter &p, QRectF rect, int index) {
		p.drawText(
			rect,
			unit(tr::now, lt_count, index),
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

void SetupPickerInput(
		not_null<Ui::GenericBox*> box,
		not_null<Ui::RpWidget*> content,
		not_null<Ui::VerticalDrumPicker*> initial,
		Fn<not_null<Ui::VerticalDrumPicker*>(int)> pickerAt) {
	struct State {
		Ui::VerticalDrumPicker *active = nullptr;
		Ui::VerticalDrumPicker *keyboard = nullptr;
	};
	const auto state = box->lifetime().make_state<State>();
	base::install_event_filter(
		content,
		[=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Wheel) {
			const auto w = static_cast<QWheelEvent*>(e.get());
			const auto picker = pickerAt(int(w->position().x()));
			if (w->angleDelta().y() || w->pixelDelta().y()) {
				state->keyboard = picker;
			}
			picker->handleWheelEvent(w);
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
				: initial.get();
			const auto picker = target->isHidden()
				? pickerAt(0).get()
				: target;
			picker->handleKeyEvent(static_cast<QKeyEvent*>(e.get()));
		}
		return base::EventFilterResult::Continue;
	});
}

void AddTimerButtons(
		not_null<Ui::GenericBox*> box,
		TimeId current,
		Fn<TimeId()> selected,
		Fn<void(TimeId)> save) {
	const auto apply = [=](TimeId ttl) {
		const auto onstack = save;
		box->closeBox();
		onstack(ttl);
	};
	box->addButton(tr::lng_settings_save(), [=] { apply(selected()); });
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	if (current > 0) {
		box->addLeftButton(tr::lng_manage_messages_ttl_disable(), [=] {
			apply(0);
		});
	}
}

} // namespace

void ShowSecretChatTtlBox(
		std::shared_ptr<Ui::Show> show,
		not_null<SecretChatData*> peer) {
	if (peer->state() != SecretChatState::Ready) {
		return;
	}
	const auto save = [=](TimeId period) {
		peer->session().secretChats().postUserAction([=] {
			return peer->session().secretChats().setTTL(peer, period);
		});
	};
	show->showBox(Box(SecretChatTtlBox, peer->messagesTTL(), save));
}

void SecretChatTtlBox(
		not_null<Ui::GenericBox*> box,
		TimeId current,
		Fn<void(TimeId)> save) {
	box->setTitle(tr::lng_secret_chat_ttl_title());
	box->setWidth(st::boxWideWidth);

	const auto content = Ui::AddTimePickerRow(box);

	const auto parts = SecretChatTtlPartsFrom(current);
	const auto days = CreateWheel(
		content,
		SecretChats::kMaxTtlDays + 1,
		std::min(parts.days, SecretChats::kMaxTtlDays),
		tr::lng_days_tiny);
	const auto hours = CreateWheel(
		content,
		24,
		parts.hours,
		tr::lng_hours_tiny);
	const auto minutes = CreateWheel(
		content,
		60,
		parts.minutes,
		tr::lng_minutes_tiny);
	const auto seconds = CreateWheel(
		content,
		60,
		parts.seconds,
		tr::lng_seconds_tiny);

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

	const auto pickerAt = [=](int x) {
		return (hours->isHidden() || x < hours->x())
			? days
			: (x < minutes->x())
			? hours
			: (x < seconds->x())
			? minutes
			: seconds;
	};
	SetupPickerInput(box, content, hours, pickerAt);
	const auto apply = [=](TimeId ttl) {
		const auto limited = std::min(ttl, SecretChats::kMaxTtl);
		if (ttl != current && limited != current) {
			save(limited);
		}
	};
	AddTimerButtons(box, current, selectedTtl, apply);
}

void SecretChatSendTtlBox(
		not_null<Ui::GenericBox*> box,
		TimeId current,
		Fn<void(TimeId)> save) {
	box->setTitle(tr::lng_secret_chat_send_ttl());
	box->setWidth(st::boxWideWidth);

	const auto content = Ui::AddTimePickerRow(box);

	const auto seconds = CreateWheel(
		content,
		61,
		std::clamp(current, TimeId(0), TimeId(60)),
		tr::lng_seconds_tiny);

	content->sizeValue(
	) | rpl::on_next([=](const QSize &s) {
		seconds->setGeometry(0, 0, s.width(), s.height());
	}, content->lifetime());

	SetupPickerInput(box, content, seconds, [=](int) { return seconds; });
	const auto selected = [=] { return seconds->index(); };
	AddTimerButtons(box, current, selected, std::move(save));
}
