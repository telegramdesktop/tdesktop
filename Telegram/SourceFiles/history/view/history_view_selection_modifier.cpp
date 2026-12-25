/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_selection_modifier.h"

#include "base/qt/qt_key_modifiers.h"
#include "history/view/history_view_cursor_state.h"

namespace HistoryView {

TextSelectType MouseTextSelectType(
		TextSelectType type,
		const TextState &anchor) {
	return (type == TextSelectType::Letters
		&& !anchor.link
		&& base::IsAltPressed())
		? TextSelectType::Words
		: type;
}

} // namespace HistoryView
