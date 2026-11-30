/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QMutex>

namespace Calls::Broadcast {

class Handoff final {
public:
	enum class Mode : uchar {
		None,
		Rtc,
		Broadcast,
	};
	struct State {
		int play = 0;
		bool connected = false;
		bool transitioning = false;
	};

	// setActive runs inside the lock, on the engine's thread for a cut.
	explicit Handoff(Fn<void(bool active)> setActive);

	void setMode(Mode mode);
	void setRtcConnected(bool connected);
	void tick();
	void activate(int play);
	void end();
	[[nodiscard]] State state() const;

private:
	void refresh();

	const Fn<void(bool active)> _setActive;
	mutable QMutex _mutex;
	State _state;
	Mode _mode = Mode::None;
	int _plays = 0;
	bool _kept = false;
	bool _rtcConnected = false;
	bool _broadcastConnected = false;

};

} // namespace Calls::Broadcast
