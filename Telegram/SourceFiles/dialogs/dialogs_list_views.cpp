/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_list_views.h"

#include "base/unixtime.h"

namespace Dialogs {
namespace {

constexpr auto kStandstill = crl::time(2000);

// A list left open while away is no longer read: capped as a post's read.
constexpr auto kMaxDuration = 5 * 60 * crl::time(1000);

} // namespace

ListViews::ListViews(Fn<std::vector<FullMsgId>()> rows, Send send)
: _rows(std::move(rows))
, _send(std::move(send))
, _timer([=] { collect(); }) {
}

void ListViews::setShown(bool shown) {
	if (_shown == shown) {
		return;
	}
	_shown = shown;
	if (shown) {
		start();
	} else {
		finish();
	}
}

void ListViews::moved() {
	if (_shown) {
		finish();
		start();
	}
}

void ListViews::start() {
	_start = crl::now();
	_startTime = base::unixtime::now();
	_timer.callOnce(kStandstill);
}

void ListViews::collect() {
	_collected = _rows();
}

void ListViews::finish() {
	_timer.cancel();
	const auto duration = std::min(crl::now() - _start, kMaxDuration);
	for (const auto &id : base::take(_collected)) {
		_send(id, _startTime, duration);
	}
}

} // namespace Dialogs
