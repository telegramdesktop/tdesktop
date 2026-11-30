/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "calls/broadcast/calls_broadcast_session.h"

#include <atomic>

namespace tgcalls {
struct GroupLevelsUpdate;
} // namespace tgcalls

namespace broadcast_audio {
class Core;
} // namespace broadcast_audio

namespace Calls::Broadcast {

// Created on main by the engine's first listener play, read on any thread.
class ListenerAudio final {
public:
	ListenerAudio();
	~ListenerAudio();

	not_null<broadcast_audio::Core*> create();
	[[nodiscard]] broadcast_audio::Core *core() const {
		return _core.load(std::memory_order_acquire);
	}

private:
	std::unique_ptr<broadcast_audio::Core> _owned;
	std::atomic<broadcast_audio::Core*> _core = nullptr;

};

class ListenerPlayer final : public Session {
public:
	ListenerPlayer(
		SessionDescriptor &&descriptor,
		not_null<broadcast_audio::Core*> core);
	~ListenerPlayer();

	void mergeLevels(tgcalls::GroupLevelsUpdate &levels);

private:
	void broadcastDeliver(Segment &&segment) override;
	void broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) override;
	void broadcastSetUnifiedPosition(int64 position) override;
	void broadcastDiscard(std::vector<PartRequest> &&requests) override;

	const not_null<broadcast_audio::Core*> _core;

};

} // namespace Calls::Broadcast
