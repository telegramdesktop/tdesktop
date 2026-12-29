/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_log_entry_original.h"

#include "data/data_session.h"
#include "data/data_web_page.h"
#include "history/view/media/history_view_web_page.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"

namespace HistoryView {

LogEntryOriginal::LogEntryOriginal() = default;

LogEntryOriginal::LogEntryOriginal(LogEntryOriginal &&other)
: page(std::move(other.page))
, toggle(std::move(other.toggle))
, combined(other.combined) {
}

LogEntryOriginal &LogEntryOriginal::operator=(
	LogEntryOriginal &&other) = default;

LogEntryOriginal::~LogEntryOriginal() = default;

void LogEntryOriginal::init(
		not_null<Element*> view,
		const HistoryMessageLogEntryOriginal &entry) {
	const auto item = view->data();
	if (!item->richPage()
		&& entry.page->description.text != item->originalText().text) {
		combined = true;
		toggle = std::make_shared<LambdaClickHandler>(crl::guard(view, [=] {
			const auto state = view->Get<LogEntryOriginal>();
			state->combined = !state->combined;
			state->refresh(view);
			view->itemTextUpdated();
			view->history()->owner().requestViewResize(view);
		}));
	}
	refresh(view);
}

void LogEntryOriginal::refresh(not_null<Element*> view) {
	const auto entry = view->data()->Get<HistoryMessageLogEntryOriginal>();
	const auto data = entry->page;
	page.reset();
	if (!combined || data->photo || data->document) {
		page = std::make_unique<WebPage>(view, data, MediaWebPageFlags());
	}
}

} // namespace HistoryView
