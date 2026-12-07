/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_map.h"
#include "webrtc/webrtc_video_track.h"

#include <crl/crl_object_on_queue.h>

namespace Calls::Broadcast {

class ListenerAudio;
struct LoadedPart;

class ListenerVideo final {
public:
	using SinkMap = base::flat_map<
		std::string,
		std::weak_ptr<Webrtc::SinkInterface>>;

	ListenerVideo(std::weak_ptr<ListenerAudio> audio, bool hwAllowed);
	~ListenerVideo();

	void setSinks(SinkMap sinks);
	void deliver(LoadedPart &&part);
	void play(int64 timestamp, crl::time hostTime, crl::time offset);

private:
	class Playhead;
	class Decoder;
	struct Endpoint {
		std::weak_ptr<Webrtc::SinkInterface> sink;
		std::unique_ptr<crl::object_on_queue<Decoder>> decoder;
		int64 newest = 0;
	};

	void retire(Endpoint &endpoint);

	const std::weak_ptr<ListenerAudio> _audio;
	const std::shared_ptr<Playhead> _playhead;
	const bool _hwAllowed = false;
	base::flat_map<std::string, Endpoint> _endpoints;

};

} // namespace Calls::Broadcast
