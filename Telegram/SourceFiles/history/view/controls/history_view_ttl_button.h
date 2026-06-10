/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"
#include "ui/widgets/icon_button_with_text.h"

namespace Ui {
class Show;
class PopupMenu;
} // namespace Ui

namespace HistoryView::Controls {

class TTLButton final {
public:
	TTLButton(
		not_null<Ui::RpWidget*> parent,
		std::shared_ptr<Ui::Show> show,
		not_null<PeerData*> peer);

	[[nodiscard]] not_null<PeerData*> peer() const {
		return _peer;
	}

	void show();
	void hide();
	void setVisible(bool visible);
	[[nodiscard]] bool isVisible() const;
	[[nodiscard]] bool isHidden() const;
	void move(int x, int y);

	[[nodiscard]] int width() const;

private:
	void showSecretChatMenu();

	const not_null<PeerData*> _peer;
	Ui::IconButtonWithText _button;
	base::unique_qptr<Ui::PopupMenu> _menu;

};

} // namespace HistoryView::Controls
