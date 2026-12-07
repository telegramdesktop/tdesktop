/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace HistoryView::Controls {

[[nodiscard]] not_null<QObject*> KeyPressSource(not_null<QWidget*> widget);

[[nodiscard]] bool KeyMeantForComposer(
	not_null<QWidget*> composer,
	not_null<QWidget*> container);

void FocusComposer(
	not_null<QWidget*> composer,
	not_null<QWidget*> container);

} // namespace HistoryView::Controls
