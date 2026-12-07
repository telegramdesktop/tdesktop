/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_filter_updates.h"
#include "base/random.h"
#include "calls/broadcast/calls_broadcast_handoff.h"
#include "calls/broadcast/calls_broadcast_listener_player.h"
#include "calls/broadcast/calls_broadcast_unified_player.h"
#include "calls/group/calls_group_call.h"
#include "data/data_group_call.h"
#include "data/data_peer.h"
#include "main/main_session.h"
#include "webrtc/webrtc_video_track.h"

#include <macos/Sources/BroadcastAudio/BroadcastAudioCore.h>
#include <tgcalls/group/GroupInstanceImpl.h>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Calls {
namespace {

constexpr auto kHandoffTick = crl::time(500);

[[nodiscard]] Broadcast::Quality ListenerQuality(
		tgcalls::VideoChannelDescription::Quality quality) {
	using Quality = tgcalls::VideoChannelDescription::Quality;
	switch (quality) {
	case Quality::Thumbnail: return Broadcast::Quality::Thumbnail;
	case Quality::Medium: return Broadcast::Quality::Medium;
	case Quality::Full: return Broadcast::Quality::Full;
	}
	Unexpected("Quality in ListenerQuality.");
}

} // namespace

void GroupCall::sendStreamJoinRequest() {
	const auto ssrc = uint32(1 + base::RandomIndex(0x7FFFFFFE));
	_joinState.payload = {
		.ssrc = ssrc,
		.json = QJsonDocument(QJsonObject{
			{ "ssrc", int(ssrc) },
			{ "ufrag", QString() },
			{ "pwd", QString() },
			{ "fingerprints", QJsonArray() },
		}).toJson(QJsonDocument::Compact),
	};
	LOG(("Call Info: Joining stream with ssrc: %1.").arg(ssrc));
	sendJoinRequest();
}

QByteArray GroupCall::StreamJoinParams(const MTPUpdates &result) {
	auto count = 0;
	auto params = QByteArray();
	Api::ForEachUpdate(result, [&](const MTPUpdate &update) {
		if (update.type() != mtpc_updateGroupCallConnection) {
			return;
		}
		const auto &data = update.c_updateGroupCallConnection();
		if (!data.is_presentation()) {
			++count;
			params = data.vparams().data().vdata().v;
		}
	});
	return (count == 1) ? params : QByteArray();
}

void GroupCall::finishStreamJoin(uint32 ssrc, const Group::RtmpInfo *answer) {
	const auto real = lookupReal();
	if (_joinState.ssrc != ssrc || state() != State::Connecting) {
		return;
	} else if (answer && real) {
		setRtmpInfo(*answer);
		setInstanceMode(InstanceMode::Stream);
		if (_broadcast) {
			_broadcast->rejoined();
		} else {
			startBroadcast(real);
		}
	} else {
		LOG(("Call Error: No stream answer in the join result."));
		hangup();
	}
}

void GroupCall::startBroadcast(not_null<Data::GroupCall*> real) {
	_broadcast = std::make_unique<Broadcast::UnifiedPlayer>(
		Broadcast::SessionDescriptor{
			.mtp = &_peer->session().mtp(),
			.call = inputCall(),
			.streamDcId = real->streamDcId(),
			.streamDcIdChanges = real->streamDcIdChanges(),
			.requestRejoin = [=] { startRejoin(); },
			.listed = [=](bool empty) { _emptyRtmp = empty; },
		},
		_playbackDeviceId.value());
	addPendingVideoOutputs();
	_broadcast->setVolume(singleSourceVolumeValue());
	_broadcast->start();
}

void GroupCall::setupListener(
		tgcalls::GroupInstanceDescriptor &descriptor,
		std::shared_ptr<Broadcast::ListenerAudio> audio) {
	const auto weak = base::make_weak(&_instanceGuard);
	const auto handoff = std::make_shared<Broadcast::Handoff>([=](
			bool active) {
		if (const auto core = audio->core()) {
			core->setActive(active);
		}
	});
	descriptor.onPlayoutFrame = [=](
			int16_t *samples,
			size_t frames,
			size_t channels,
			uint32_t rate) {
		if (const auto core = audio->core()) {
			core->render(samples, frames, channels, rate);
		}
	};
	descriptor.rtcConnectivityUpdated = [=](bool connected) {
		handoff->setRtcConnected(connected);
		crl::on_main(weak, [=] { syncListener(); });
	};
	_listenerAudio = audio;
	_handoff = handoff;
	_handoffTimer.setCallback([=] {
		_handoff->tick();
		syncListener();
	});
	_handoffTimer.callEach(kHandoffTick);
}

void GroupCall::setListenerMode() {
	using Mode = Broadcast::Handoff::Mode;
	const auto stream = (_instanceMode == InstanceMode::Stream);
	_handoff->setMode(stream
		? Mode::Broadcast
		: (_instanceMode == InstanceMode::Rtc)
		? Mode::Rtc
		: Mode::None);
	if (stream && _listener && _listenerPlay == _handoff->state().play) {
		_instance->ensurePlayoutRunning();
		_listener->rejoined();
	}
}

void GroupCall::syncListener() {
	if (_rtmp) {
		_handoff->end();
	}
	const auto state = _handoff->state();
	if (_listener && _listenerPlay != state.play) {
		_listener = nullptr;
		_listenerResetDue = true;
	}
	if (_listenerResetDue) {
		_listenerResetDue = !_listenerAudio->core()->reset();
	}
	if (state.play && !_listener) {
		_instance->ensurePlayoutRunning();
		const auto real = lookupReal();
		if (real && !_listenerResetDue) {
			startListener(real, state.play);
		}
	}
	setInstanceConnected(state.connected, state.transitioning);
}

void GroupCall::startListener(not_null<Data::GroupCall*> real, int play) {
	if (!_listenerAudio->core()) {
		_listenerAudio->create();
		updateInstanceVolumes();
	}
	_listenerPlay = play;
	_listener = std::make_unique<Broadcast::ListenerPlayer>(
		Broadcast::SessionDescriptor{
			.mtp = &_peer->session().mtp(),
			.call = inputCall(),
			.streamDcId = real->streamDcId(),
			.streamDcIdChanges = real->streamDcIdChanges(),
			.requestRejoin = [=] { startRejoin(); },
		},
		_listenerAudio);
	updateRequestedVideoChannels();
	_listener->start();
	_handoff->activate(play);
}

void GroupCall::syncListenerVideo(
		const std::vector<
			tgcalls::VideoChannelDescription> &channels) {
	if (!_listener) {
		return;
	}
	auto list = std::vector<Broadcast::VideoChannel>();
	auto sinks = Broadcast::ListenerPlayer::SinkMap();
	list.reserve(channels.size());
	for (const auto &channel : channels) {
		list.push_back({
			.endpoint = channel.endpointId,
			.minQuality = ListenerQuality(channel.minQuality),
			.maxQuality = ListenerQuality(channel.maxQuality),
		});
		sinks.emplace(channel.endpointId);
	}
	const auto focused = ranges::find(
		list,
		_videoEndpointLarge.current().id,
		&Broadcast::VideoChannel::endpoint);
	if (focused != end(list)) {
		std::rotate(focused, focused + 1, end(list));
	}
	for (const auto &[endpoint, track] : _activeVideoTracks) {
		const auto i = sinks.find(endpoint.id);
		if (i != end(sinks)) {
			i->second = TrackPointer(track)->sink();
		}
	}
	_listener->setVideoChannels(std::move(list), std::move(sinks));
}

void GroupCall::destroyListener() {
	_handoffTimer.cancel();
	_handoff->end();
	_listener = nullptr;
	_listenerResetDue = false;
	_listenerAudio = nullptr;
	_handoff = nullptr;
}

void GroupCall::setSsrcVolume(uint32 ssrc, float64 volume) {
	_instance->setVolume(ssrc, volume);
	if (const auto core = _listenerAudio->core()) {
		core->setVolume(ssrc, float(volume));
	}
}

} // namespace Calls
