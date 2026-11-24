/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_agent_model_pill.h"

#include "base/event_filter.h"
#include "history/view/controls/history_view_agent_model_menu.h"
#include "lang/lang_keys.h"
#include "ui/controls/button_context_menu.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"

namespace HistoryView::Controls {
namespace {

[[nodiscard]] int ComposeFieldMinHeight(
		not_null<Ui::InputField*> field,
		bool twoLines) {
	if (!twoLines) {
		return st::historySendSize.height() - 2 * st::historySendPadding;
	}
	const auto &style = field->st().style;
	const auto line = (style.lineHeight > 0)
		? std::max(style.lineHeight, style.font->height)
		: style.font->height;
	const auto margins = field->fullTextMargins();
	return 2 * line
		+ margins.top()
		+ margins.bottom()
		+ int(std::ceil(field->document()->documentMargin()));
}

void PaintCapsule(QPainter &p, QRect rect) {
	const auto radius = rect.height() / 2.;
	p.drawRoundedRect(rect, radius, radius);
}

[[nodiscard]] QPoint MenuAnchor(not_null<QWidget*> pill) {
	return pill->mapToGlobal(QPoint(
		style::RightToLeft() ? pill->width() : 0,
		0));
}

} // namespace

AgentModelPill::AgentModelPill(
	QWidget *parent,
	std::shared_ptr<ChatHelpers::Show> show,
	Fn<void()> connect)
: RippleButton(parent, st::historyAgentModelPill.ripple)
, _show(std::move(show))
, _connect(std::move(connect)) {
	setClickedCallback([=] {
		if (_connected) {
			showMenu();
		} else if (nameFits()) {
			_connect();
		}
	});
	hide();
}

AgentModelPill::~AgentModelPill() {
	if (_menu) {
		_menu->setDestroyedCallback(nullptr);
	}
}

void AgentModelPill::setState(const AgentChatState &state) {
	_connected = state.connected;
	setIsMenuButton(_connected);
	auto label = (_connected && !state.model.name.isEmpty())
		? state.model
		: AgentModelLabel{ .name = tr::lng_agent_choose_model(tr::now) };
	if (_label == label) {
		return;
	}
	_label = std::move(label);
	const auto &st = st::historyAgentModelPill;
	_name.setText(st.name, _label.name);
	_effort.setText(st.effort, _label.effort);
	setNaturalWidth(st.padding.left()
		+ _name.maxWidth()
		+ (_effort.isEmpty() ? 0 : (st.effortSkip + _effort.maxWidth()))
		+ st.padding.right());
	setPointerCursor(nameFits());
	show();
	accessibilityNameChanged();
	update();
}

void AgentModelPill::updateMenuAnchor(int skip) {
	_menuSkip = skip;
	if (const auto menu = _menu.get()) {
		Ui::PostponeCall(menu, [=] {
			if (MenuAnchor(this) != _menuAnchor) {
				closeMenu();
			}
		});
	}
}

QString AgentModelPill::accessibilityName() {
	return AgentModelStatusText(_label);
}

int AgentModelPill::resizeGetHeight(int newWidth) {
	return st::historyAgentModelPill.height;
}

void AgentModelPill::paintEvent(QPaintEvent *e) {
	if (!nameFits()) {
		return;
	}
	const auto &st = st::historyAgentModelPill;
	auto p = QPainter(this);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st.bg);
		PaintCapsule(p, rect());
	}
	paintRipple(p, 0, 0);
	const auto nameWidth = std::min(_name.maxWidth(), availableNameWidth());
	const auto nameTop = (height() - st.name.font->height) / 2;
	p.setPen(st.nameFg);
	_name.draw(p, {
		.position = QPoint(st.padding.left(), nameTop),
		.outerWidth = width(),
		.availableWidth = nameWidth,
		.elisionLines = 1,
	});
	if (!_effort.isEmpty()) {
		p.setPen(st.effortFg);
		_effort.draw(p, {
			.position = QPoint(
				st.padding.left() + nameWidth + st.effortSkip,
				nameTop + st.name.font->ascent - st.effort.font->ascent),
			.outerWidth = width(),
			.availableWidth = _effort.maxWidth(),
		});
	}
}

void AgentModelPill::resizeEvent(QResizeEvent *e) {
	setPointerCursor(nameFits());
	if (forceRippled()) {
		// A forced ripple keeps the mask of the size it was created with.
		finishAnimating();
		setForceRippled(false, anim::type::instant);
		setForceRippled(true, anim::type::instant);
	}
}

void AgentModelPill::hideEvent(QHideEvent *e) {
	closeMenu();
}

QImage AgentModelPill::prepareRippleMask() const {
	return Ui::RippleAnimation::MaskByDrawer(size(), false, [&](QPainter &p) {
		PaintCapsule(p, rect());
	});
}

int AgentModelPill::availableNameWidth() const {
	const auto &st = st::historyAgentModelPill;
	const auto effortWidth = _effort.isEmpty()
		? 0
		: (st.effortSkip + _effort.maxWidth());
	return width()
		- st.padding.left()
		- st.padding.right()
		- effortWidth;
}

bool AgentModelPill::nameFits() const {
	const auto &font = st::historyAgentModelPill.name.font;
	return availableNameWidth() >= std::min(_name.maxWidth(), font->elidew);
}

void AgentModelPill::showMenu() {
	if (_menu || !nameFits()) {
		return;
	}
	_menu = MakeAgentModelMenu(this, _show, _menuSkip);
	const auto menu = _menu.get();
	if (!menu) {
		return;
	}
	_menuAnchor = MenuAnchor(this);
	setForceRippled(true);
	Ui::KeepHoveredWhileShown(this, menu);
	menu->setDestroyedCallback([=] {
		setForceRippled(false);
		Ui::SendSynteticMouseEvent(this, QEvent::MouseMove, Qt::NoButton);
	});
	const auto closing = std::array{
		QEvent::Move,
		QEvent::Resize,
		QEvent::Hide,
	};
	base::install_event_filter(window(), [=](not_null<QEvent*> e) {
		if (ranges::contains(closing, e->type())) {
			closeMenu();
		}
		return base::EventFilterResult::Continue;
	}, menu->lifetime());
	menu->popupPrepared();
}

void AgentModelPill::closeMenu() {
	if (_menu) {
		_menu->hideMenu(true);
	}
}

bool ApplyAgentChatState(
		base::unique_qptr<AgentModelPill> &pill,
		not_null<Ui::RpWidget*> parent,
		not_null<Ui::InputField*> field,
		std::shared_ptr<ChatHelpers::Show> show,
		Fn<void()> connect,
		const AgentChatState &state) {
	auto created = false;
	if (!state.active) {
		pill = nullptr;
	} else if (!pill) {
		pill = base::make_unique_q<AgentModelPill>(
			parent.get(),
			std::move(show),
			std::move(connect));
		created = true;
	}
	if (pill) {
		pill->setState(state);
	}
	field->setMinHeight(ComposeFieldMinHeight(field, state.active));
	return created;
}

bool RestoreAgentFieldMinHeight(
		const base::unique_qptr<AgentModelPill> &pill,
		not_null<Ui::InputField*> field,
		int maxHeight) {
	if (!pill) {
		return false;
	}
	field->setMinHeight(
		std::min(maxHeight, ComposeFieldMinHeight(field, true)));
	return true;
}

void LayoutAgentControlsRow(
		not_null<AgentModelPill*> pill,
		std::initializer_list<Ui::RpWidget*> tools,
		QSize slot,
		int left,
		int right,
		int top,
		int outerWidth) {
	for (const auto tool : tools) {
		if (tool && !tool->isHidden()) {
			tool->moveToRight(
				right + (slot.width() - tool->width()) / 2,
				top + (slot.height() - tool->height()) / 2,
				outerWidth);
			right += slot.width();
		}
	}
	pill->resizeToNaturalWidth(std::max(outerWidth - right - left, 0));
	const auto skip = (slot.height() - pill->height()) / 2;
	pill->moveToLeft(left, top + skip, outerWidth);
	pill->updateMenuAnchor(std::max(skip, 0));
}

} // namespace HistoryView::Controls
