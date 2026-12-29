/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "chat_helpers/tabbed_grid_navigation.h"

namespace ChatHelpers {

enum class PickerFocus {
	Strip,
	Search,
	Grid,
};

enum class PickerAction {
	Ignore,
	Strip,
	Search,
	Grid,
	Toggle,
	Collapse,
	Type,
	Submit,
};

[[nodiscard]] inline PickerAction PickerKeyAction(
		PickerFocus focus,
		int key,
		Qt::KeyboardModifiers modifiers,
		bool typing,
		bool expanded,
		bool firstRow) {
	using Action = PickerAction;
	using Focus = PickerFocus;
	const auto mods = modifiers & ~Qt::KeypadModifier;
	const auto erase = key == Qt::Key_Backspace || key == Qt::Key_Delete;
	const auto enter = key == Qt::Key_Return || key == Qt::Key_Enter;
	const auto tab = key == Qt::Key_Tab || key == Qt::Key_Backtab;
	if (mods == Qt::ControlModifier) {
		return enter
			? Action::Submit
			: (key == Qt::Key_F) ? Action::Search : Action::Ignore;
	} else if (mods && mods != Qt::ShiftModifier) {
		return Action::Ignore;
	} else if (tab) {
		const auto back = key == Qt::Key_Backtab || mods == Qt::ShiftModifier;
		if (focus == Focus::Search) {
			return back ? Action::Strip : Action::Grid;
		} else if (focus == Focus::Grid) {
			return back ? Action::Search : Action::Strip;
		}
		return back && expanded ? Action::Grid : Action::Search;
	} else if (!mods && key == Qt::Key_Escape && expanded) {
		return (focus == Focus::Grid) ? Action::Search : Action::Collapse;
	} else if (!mods && focus == Focus::Search) {
		if (key == Qt::Key_Up) {
			return Action::Strip;
		}
		return (enter || IsGridMoveKey(key, true))
			? Action::Grid
			: Action::Ignore;
	} else if (focus == Focus::Search) {
		return Action::Ignore;
	} else if (!mods && (enter || key == Qt::Key_Space)) {
		return Action::Toggle;
	} else if (typing || (!mods && expanded && erase)) {
		return Action::Type;
	} else if (mods || !IsGridMoveKey(key, false)) {
		return Action::Ignore;
	} else if (focus == Focus::Grid) {
		return (key == Qt::Key_Up && firstRow)
			? Action::Search
			: Action::Grid;
	} else if (key == Qt::Key_Down || key == Qt::Key_PageDown) {
		return Action::Search;
	}
	return Action::Strip;
}

} // namespace ChatHelpers
