/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Data {
class Thread;
} // namespace Data

namespace HistoryView {

void UnpinWithUndo(
	not_null<Main::Session*> session,
	const MessageIdsList &ids);
void UnpinAllWithUndo(not_null<Data::Thread*> thread);
void HidePinnedWithUndo(
	not_null<PeerData*> peer,
	MsgId topicRootId,
	PeerId monoforumPeerId,
	MsgId hiddenId,
	Fn<void()> onHidden);

} // namespace HistoryView
