/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class History;

namespace Main {
class Session;
} // namespace Main

namespace HistoryView {

void ClearWithUndo(
	std::vector<not_null<History*>> histories,
	bool revoke);

void DeleteByDatesWithUndo(
	not_null<History*> history,
	QDate firstDay,
	QDate lastDay,
	bool revoke);

void DeleteMessagesWithUndo(
	not_null<Main::Session*> session,
	const MessageIdsList &ids,
	bool revoke,
	QWidget *source = nullptr);

} // namespace HistoryView
