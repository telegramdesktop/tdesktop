/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_drafts.h"

namespace Main {
class Session;
} // namespace Main

namespace Serialize {

void writeDraftReplies(
	QDataStream &stream,
	not_null<Main::Session*> session,
	const std::vector<std::pair<Data::DraftKey, FullReplyTo>> &replies);
void readDraftReplies(
	QDataStream &stream,
	not_null<Main::Session*> session,
	Data::HistoryDrafts &drafts);

} // namespace Serialize
