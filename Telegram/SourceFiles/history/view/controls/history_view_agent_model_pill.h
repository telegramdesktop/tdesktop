/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/controls/history_view_agent_model.h"
#include "ui/rp_widget.h"
#include "ui/text/text.h"

namespace Ui {
class InputField;
} // namespace Ui

namespace HistoryView::Controls {

class AgentModelPill final : public Ui::RpWidget {
public:
	explicit AgentModelPill(QWidget *parent);

	void setLabel(const AgentModelLabel &label);

	QAccessible::Role accessibilityRole() override;
	QString accessibilityName() override;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	AgentModelLabel _label;
	Ui::Text::String _name;
	Ui::Text::String _effort;

};

[[nodiscard]] bool ApplyAgentChatState(
	base::unique_qptr<AgentModelPill> &pill,
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::InputField*> field,
	const AgentChatState &state);
[[nodiscard]] bool RestoreAgentFieldMinHeight(
	const base::unique_qptr<AgentModelPill> &pill,
	not_null<Ui::InputField*> field,
	int maxHeight);
void LayoutAgentControlsRow(
	not_null<AgentModelPill*> pill,
	std::initializer_list<Ui::RpWidget*> tools,
	QSize slot,
	int left,
	int right,
	int top,
	int outerWidth);

} // namespace HistoryView::Controls
