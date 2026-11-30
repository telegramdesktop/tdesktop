/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_handoff.h"

#include "base/algorithm.h"

#include <utility>

namespace Calls::Broadcast {

Handoff::Handoff(Fn<void(bool active)> setActive)
: _setActive(std::move(setActive)) {
}

void Handoff::setMode(Mode mode) {
	QMutexLocker lock(&_mutex);
	if (_mode == mode && mode != Mode::None) {
		return;
	}
	if (std::exchange(_mode, mode) == Mode::Broadcast) {
		_kept = true;
	}
	if (mode == Mode::Broadcast) {
		_broadcastConnected = false;
		if (!_state.play) {
			_state.play = ++_plays;
		}
	}
	refresh();
}

void Handoff::setRtcConnected(bool connected) {
	QMutexLocker lock(&_mutex);
	if (_rtcConnected == connected) {
		return;
	}
	_rtcConnected = connected;
	if (base::take(_kept) && base::take(_state.play)) {
		_setActive(false);
	}
	refresh();
}

void Handoff::tick() {
	QMutexLocker lock(&_mutex);
	if ((_mode != Mode::Broadcast && !_kept) || _broadcastConnected) {
		return;
	}
	_broadcastConnected = true;
	refresh();
}

void Handoff::activate(int play) {
	QMutexLocker lock(&_mutex);
	if (_state.play == play) {
		_setActive(true);
	}
}

void Handoff::end() {
	QMutexLocker lock(&_mutex);
	_kept = false;
	if (base::take(_state.play)) {
		_setActive(false);
	}
	refresh();
}

Handoff::State Handoff::state() const {
	QMutexLocker lock(&_mutex);
	return _state;
}

void Handoff::refresh() {
	const auto kept = _kept && _broadcastConnected;
	_state.connected = (_mode == Mode::Broadcast)
		? _broadcastConnected
		: (kept || (_mode == Mode::Rtc && _rtcConnected));
	_state.transitioning = (_mode != Mode::Broadcast) && kept;
}

} // namespace Calls::Broadcast
