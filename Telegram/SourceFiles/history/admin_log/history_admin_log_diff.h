/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

struct TextWithEntities;
class HistoryItem;

namespace HistoryView {
class Element;
} // namespace HistoryView

namespace HistoryView::ReplyButton {
struct ButtonParameters;
} // namespace HistoryView::ReplyButton

namespace AdminLog {

[[nodiscard]] TextWithEntities RemovedText(TextWithEntities text);
[[nodiscard]] TextWithEntities AddedText(TextWithEntities text);
[[nodiscard]] TextWithEntities TextChanges(
	const QString &before,
	const QString &after);

[[nodiscard]] TextWithEntities ComparisonText(not_null<HistoryItem*> item);
[[nodiscard]] HistoryView::ReplyButton::ButtonParameters ComparisonButton(
	not_null<HistoryView::Element*> view,
	QPoint position,
	bool overButton);

} // namespace AdminLog
