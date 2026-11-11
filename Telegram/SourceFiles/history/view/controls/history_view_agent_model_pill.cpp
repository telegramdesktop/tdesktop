/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_agent_model_pill.h"

#include "ui/painter.h"
#include "ui/widgets/fields/input_field.h"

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

} // namespace

AgentModelPill::AgentModelPill(QWidget *parent)
: RpWidget(parent) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	hide();
}

void AgentModelPill::setLabel(const AgentModelLabel &label) {
	if (_label == label) {
		return;
	}
	_label = label;
	const auto &st = st::historyAgentModelPill;
	_name.setText(st.name, _label.name);
	_effort.setText(st.effort, _label.effort);
	setNaturalWidth(st.padding.left()
		+ _name.maxWidth()
		+ (_effort.isEmpty() ? 0 : (st.effortSkip + _effort.maxWidth()))
		+ st.padding.right());
	setVisible(!_label.name.isEmpty());
	accessibilityNameChanged();
	update();
}

QAccessible::Role AgentModelPill::accessibilityRole() {
	return QAccessible::Role::StaticText;
}

QString AgentModelPill::accessibilityName() {
	return AgentModelStatusText(_label);
}

int AgentModelPill::resizeGetHeight(int newWidth) {
	return st::historyAgentModelPill.height;
}

void AgentModelPill::paintEvent(QPaintEvent *e) {
	const auto &st = st::historyAgentModelPill;
	const auto effortWidth = _effort.isEmpty()
		? 0
		: (st.effortSkip + _effort.maxWidth());
	const auto available = width()
		- st.padding.left()
		- st.padding.right()
		- effortWidth;
	if (available < std::min(_name.maxWidth(), st.name.font->elidew)) {
		return;
	}
	auto p = QPainter(this);
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = height() / 2.;
		p.setPen(Qt::NoPen);
		p.setBrush(st.bg);
		p.drawRoundedRect(rect(), radius, radius);
	}
	const auto nameWidth = std::min(_name.maxWidth(), available);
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

bool ApplyAgentChatState(
		base::unique_qptr<AgentModelPill> &pill,
		not_null<Ui::RpWidget*> parent,
		not_null<Ui::InputField*> field,
		const AgentChatState &state) {
	auto created = false;
	if (!state.active) {
		pill = nullptr;
	} else if (!pill) {
		pill = base::make_unique_q<AgentModelPill>(parent.get());
		created = true;
	}
	if (pill) {
		pill->setLabel(state.model);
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
	pill->moveToLeft(
		left,
		top + (slot.height() - pill->height()) / 2,
		outerWidth);
}

} // namespace HistoryView::Controls
