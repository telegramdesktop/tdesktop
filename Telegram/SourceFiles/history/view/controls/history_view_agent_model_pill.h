/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/controls/history_view_agent_model.h"
#include "ui/text/text.h"
#include "ui/widgets/buttons.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Ui {
class InputField;
class PopupMenu;
} // namespace Ui

namespace HistoryView::Controls {

class AgentModelPill final : public Ui::RippleButton {
public:
	AgentModelPill(
		QWidget *parent,
		std::shared_ptr<ChatHelpers::Show> show,
		Fn<void()> connect);
	~AgentModelPill();

	void setState(const AgentChatState &state);
	void updateMenuAnchor(int skip);

	QString accessibilityName() override;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void hideEvent(QHideEvent *e) override;

	QImage prepareRippleMask() const override;

private:
	[[nodiscard]] int availableNameWidth() const;
	[[nodiscard]] bool nameFits() const;
	void showMenu();
	void closeMenu();

	const std::shared_ptr<ChatHelpers::Show> _show;
	const Fn<void()> _connect;
	AgentModelLabel _label;
	bool _connected = false;
	Ui::Text::String _name;
	Ui::Text::String _effort;
	base::unique_qptr<Ui::PopupMenu> _menu;
	QPoint _menuAnchor;
	int _menuSkip = 0;

};

[[nodiscard]] bool ApplyAgentChatState(
	base::unique_qptr<AgentModelPill> &pill,
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::InputField*> field,
	std::shared_ptr<ChatHelpers::Show> show,
	Fn<void()> connect,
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
