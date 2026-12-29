/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/history_view_element.h"

struct HistoryMessageLogEntryOriginal;

namespace HistoryView {

class WebPage;

// Special type of Component for the channel actions log.
struct LogEntryOriginal : RuntimeComponent<LogEntryOriginal, Element> {
	LogEntryOriginal();
	LogEntryOriginal(LogEntryOriginal &&other);
	LogEntryOriginal &operator=(LogEntryOriginal &&other);
	~LogEntryOriginal();

	void init(
		not_null<Element*> view,
		const HistoryMessageLogEntryOriginal &entry);

	std::unique_ptr<WebPage> page;
	ClickHandlerPtr toggle;
	bool combined = false;

private:
	void refresh(not_null<Element*> view);

};

} // namespace HistoryView
