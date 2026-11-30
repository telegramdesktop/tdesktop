/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_listener_player.h"

#include <macos/Sources/BroadcastAudio/BroadcastAudioCore.h>
#include <macos/Sources/BroadcastMedia/BroadcastListenerAudio.h>
#include <tgcalls/group/GroupInstanceImpl.h>

namespace Calls::Broadcast {
namespace {

[[nodiscard]] int64 Microseconds(crl::time ms) {
	return ms * 1000;
}

} // namespace

ListenerAudio::ListenerAudio() = default;

ListenerAudio::~ListenerAudio() = default;

not_null<broadcast_audio::Core*> ListenerAudio::create() {
	Expects(!_owned);

	_owned = std::make_unique<broadcast_audio::Core>([] {
		return Microseconds(crl::now());
	});
	_core.store(_owned.get(), std::memory_order_release);
	return _owned.get();
}

ListenerPlayer::ListenerPlayer(
	SessionDescriptor &&descriptor,
	not_null<broadcast_audio::Core*> core)
: Session(std::move(descriptor), Format::Listener)
, _core(core) {
	_core->takeLevels();
}

ListenerPlayer::~ListenerPlayer() {
	stop();
}

void ListenerPlayer::mergeLevels(tgcalls::GroupLevelsUpdate &levels) {
	auto &updates = levels.updates;
	for (const auto &level : _core->takeLevels()) {
		const auto i = ranges::find(
			updates,
			level.ssrc,
			&tgcalls::GroupLevelUpdate::ssrc);
		if (i == end(updates)) {
			updates.push_back(tgcalls::GroupLevelUpdate{
				.ssrc = level.ssrc,
				.value = {
					.level = level.level,
					.voice = level.voice,
				},
			});
		} else {
			auto &value = i->value;
			value.level = std::max(value.level, level.level);
			value.voice = value.voice || level.voice;
		}
	}
}

void ListenerPlayer::broadcastDeliver(Segment &&segment) {
	if (segment.parts.empty()) {
		return;
	}
	auto &part = segment.parts.front();
	if (part.request.videoChannel || part.bytes.isEmpty()) {
		return;
	}
	crl::async([
		=,
		weak = base::make_weak(this),
		timestamp = segment.timestamp,
		bytes = std::move(part.bytes)
	] {
		auto decoded = broadcast_media::decodeListenerAudio(
			reinterpret_cast<const uint8_t*>(bytes.constData()),
			size_t(bytes.size()));
		if (!decoded || decoded->ssrcs.empty()) {
			return;
		}
		crl::on_main(weak, [=, audio = std::move(*decoded)] {
			broadcast_media::enqueueListenerAudio(
				*_core,
				timestamp,
				audio);
		});
	});
}

void ListenerPlayer::broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) {
	_core->play(timestamp, Microseconds(hostTime), int32(offset));
}

void ListenerPlayer::broadcastSetUnifiedPosition(int64 position) {
}

void ListenerPlayer::broadcastDiscard(std::vector<PartRequest> &&requests) {
}

} // namespace Calls::Broadcast
