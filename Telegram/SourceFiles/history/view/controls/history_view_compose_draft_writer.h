/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_drafts.h"

class History;

namespace Data {
class Thread;
} // namespace Data

namespace Dialogs {
class Entry;
} // namespace Dialogs

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView::Controls {

struct DraftBinding {
	History *history = nullptr;
	MsgId topicRootId = 0;
	PeerId monoforumPeerId = 0;
	Data::DraftKey normal = Data::DraftKey::None();
	Data::DraftKey current = Data::DraftKey::None();
};

class DraftWriter final {
public:
	[[nodiscard]] bool writes(const DraftBinding &binding) const;
	[[nodiscard]] Data::Thread *ownedThread(
		const DraftBinding &binding) const;
	[[nodiscard]] bool loadsReleased(
		const DraftBinding &binding,
		not_null<Dialogs::Entry*> entry) const;

	[[nodiscard]] bool take(const DraftBinding &binding, bool onlyFree);
	[[nodiscard]] bool unregisters(const DraftBinding &binding);
	[[nodiscard]] bool registers(const DraftBinding &binding);

private:
	History *_renewHistory = nullptr;
	Data::DraftKey _renewKey = Data::DraftKey::None();

};

[[nodiscard]] bool NormalDraftFree(
	const DraftBinding &binding,
	Window::SessionController *window);
[[nodiscard]] bool SavesThroughHistory(
	const DraftBinding &binding,
	Window::SessionController *window);

} // namespace HistoryView::Controls
