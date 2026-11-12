/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/unique_qptr.h"

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Ui {
class PopupMenu;
class RpWidget;
} // namespace Ui

namespace HistoryView::Controls {

[[nodiscard]] base::unique_qptr<Ui::PopupMenu> MakeAgentModelMenu(
	not_null<Ui::RpWidget*> pill,
	std::shared_ptr<ChatHelpers::Show> show,
	int skip);

} // namespace HistoryView::Controls
