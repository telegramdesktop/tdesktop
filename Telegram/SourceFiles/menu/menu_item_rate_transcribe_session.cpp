/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "menu/menu_item_rate_transcribe_session.h"

#include "api/api_transcribes.h"
#include "apiwrap.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/rect.h"
#include "ui/vertical_list.h"

namespace Menu {

Fn<void(bool)> RateTranscribeCallbackFactory(
		not_null<HistoryItem*> item) {
	const auto owner = &item->history()->owner();
	const auto itemId = item->fullId();
	return [=](bool good) {
		if (const auto item = owner->message(itemId)) {
			owner->session().api().transcribes().rate(item, good);
		}
	};
}

bool HasRateTranscribeItem(not_null<HistoryItem*> item) {
	const auto &transcribes = item->history()->session().api().transcribes();
	const auto &entry = transcribes.entry(item);
	return entry.transcriptionId
		&& !entry.result.isEmpty()
		&& !transcribes.isRated(item);
}

} // namespace Menu
