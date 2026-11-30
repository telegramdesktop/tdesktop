/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_listener_player.h"

#include "core/application.h"
#include "core/core_settings.h"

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
	const std::shared_ptr<ListenerAudio> &audio)
: Session(std::move(descriptor), Format::Listener)
, _core(audio->core())
, _video(audio, Core::App().settings().hardwareAcceleratedVideo()) {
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

void ListenerPlayer::setVideoChannels(
		std::vector<VideoChannel> channels,
		SinkMap sinks) {
	_video.setSinks(std::move(sinks));
	controller().setRequestedVideoChannels(std::move(channels));
}

void ListenerPlayer::broadcastDeliver(Segment &&segment) {
	for (auto &part : segment.parts) {
		if (part.request.videoChannel) {
			_video.deliver(std::move(part));
		} else if (!part.bytes.isEmpty()) {
			deliverAudio(
				segment.timestamp,
				std::move(part.bytes));
		}
	}
}

void ListenerPlayer::deliverAudio(int64 timestamp, QByteArray &&bytes) {
	crl::async([
		=,
		weak = base::make_weak(this),
		bytes = std::move(bytes)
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
	_video.play(timestamp, hostTime, offset);
}

void ListenerPlayer::broadcastSetUnifiedPosition(int64 position) {
}

void ListenerPlayer::broadcastDiscard(std::vector<PartRequest> &&requests) {
}

} // namespace Calls::Broadcast
