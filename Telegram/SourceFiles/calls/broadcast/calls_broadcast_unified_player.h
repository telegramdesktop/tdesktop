/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "calls/broadcast/calls_broadcast_session.h"
#include "webrtc/webrtc_audio_output.h"
#include "webrtc/webrtc_video_track.h"

#include <crl/crl_object_on_queue.h>

namespace Calls::Broadcast {

class UnifiedPlayer final : public Session {
public:
	UnifiedPlayer(
		SessionDescriptor &&descriptor,
		rpl::producer<Webrtc::DeviceResolvedId> playbackDeviceId);
	~UnifiedPlayer();

	void setVolume(float64 volume);
	void setVideoSink(std::weak_ptr<Webrtc::SinkInterface> sink);

private:
	class Shared;
	class Playback;

	void broadcastDeliver(Segment &&segment) override;
	void broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) override;
	void broadcastSetUnifiedPosition(int64 position) override;
	void broadcastDiscard(std::vector<PartRequest> &&requests) override;

	void reported(int64 position, bool playing);

	const std::shared_ptr<Shared> _shared;
	crl::object_on_queue<Playback> _playback;
	rpl::variable<Webrtc::DeviceResolvedId> _playbackDeviceId;
	std::optional<Webrtc::AudioOutput> _output;
	int64 _commanded = 0;

};

} // namespace Calls::Broadcast
