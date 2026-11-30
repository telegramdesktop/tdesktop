/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_controller.h"

#include "base/algorithm.h"
#include "base/assertion.h"

#include <crl/crl.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace Calls::Broadcast {
namespace {

constexpr auto kPart = crl::time(1000);
constexpr auto kTargetLatency = crl::time(3000);
constexpr auto kStallLatency = crl::time(1000);
constexpr auto kMaxStallLatency = crl::time(1000);
constexpr auto kWindow = crl::time(30000);
constexpr auto kListenerStartBuffer = crl::time(1000);
constexpr auto kUnifiedStartBuffer = crl::time(2000);
constexpr auto kResumeBuffer = crl::time(2000);
constexpr auto kLoadingSegments = 2;
constexpr auto kMaxAhead = crl::time(30000);
constexpr auto kRetryDelay = crl::time(100);
constexpr auto kEdgeRetryDelay = crl::time(1000);
constexpr auto kAbandonCheck = crl::time(100);
constexpr auto kUnifiedChannel = int32(1);
constexpr auto kPartSeconds = 1.;
constexpr auto kSecondPassSlack = 1.;
constexpr auto kAbandonMinLoading = 500.;
constexpr auto kAbandonMaxDelay = 10.;
constexpr auto kFastHalfLife = 3.;
constexpr auto kSlowHalfLife = 9.;
constexpr auto kDefaultTtfb = 100.;
constexpr auto kMinTtfb = 5.;
constexpr auto kMinWeight = 0.001;
constexpr auto kMinSampleTime = 50.;
constexpr auto kBandwidthFactor = 0.95;
constexpr auto kBandwidthUpFactor = 0.7;
constexpr auto kBitrateSamples = 10;
constexpr auto kSeedBitrates = std::array{
	100'000.,
	300'000.,
	1'000'000.,
	3'300'000.,
};

[[nodiscard]] float64 Alpha(float64 halfLife) {
	return std::exp(std::log(0.5) / halfLife);
}

[[nodiscard]] Quality Lower(Quality quality) {
	return Quality(int(quality) - 1);
}

[[nodiscard]] Quality Floor(const VideoChannel &channel) {
	return std::min(channel.minQuality, channel.maxQuality);
}

[[nodiscard]] VideoChannel UnifiedChannel() {
	return { .minQuality = Quality::Medium, .maxQuality = Quality::Full };
}

} // namespace

Controller::Controller(not_null<Delegate*> delegate, Format format)
: _delegate(delegate)
, _format(format) {
}

void Controller::setRequestedVideoChannels(
		std::vector<VideoChannel> channels) {
	if (_stopped || _format != Format::Listener) {
		return;
	}
	_requestedChannels = std::move(channels);
	changed();
}

void Controller::setNetworkClass(NetworkClass networkClass) {
	if (!_stopped && _networkClass != networkClass) {
		_networkClass = networkClass;
		++_epoch;
	}
}

void Controller::start() {
	_edgeRequestAt = 0;
	changed();
}

void Controller::stop() {
	Expects(!_updating);

	if (_stopped) {
		return;
	}
	refreshNow();
	expire();
	_stopped = true;
	auto retired = Retired();
	for (auto &segment : _available) {
		Retire(segment.parts, retired);
		Retire(segment.refetches, retired);
	}
	for (auto &segment : _pending) {
		Retire(segment.parts, retired);
	}
	_available.clear();
	_pending.clear();
	release(std::move(retired));
}

void Controller::rejoined() {
	if (_stopped || !_rejoining) {
		return;
	}
	refreshNow();
	_rejoining = false;
	if (_now - _rejoinAt > kWindow) {
		_drop = Drop::Reanchor;
	}
	changed();
}

void Controller::updatePlayback(int64 position, bool playing) {
	if (_stopped || _format != Format::Unified) {
		return;
	}
	_playerPosition = position;
	if (playing) {
		_playerStopped = false;
	} else if (_started && !_playerStopped) {
		_playerStopped = _stalled = true;
		++_stallCount;
	}
	changed();
}

void Controller::liveEdgeAnswered(int64 edge) {
	if (_stopped || !_waitingEdge) {
		return;
	}
	refreshNow();
	_waitingEdge = false;
	if (edge > 0) {
		_edge = edge;
		_edgeAt = _now;
		anchor();
	} else {
		_edgeRequestAt = _now + kEdgeRetryDelay;
	}
	changed();
}

void Controller::partAnswered(uint64 id, PartAnswer &&answer) {
	const auto [segment, part] = _stopped ? Found() : findLoad(id);
	if (!part) {
		return;
	}
	refreshNow();
	part->loadId = 0;
	if (answer.status != PartAnswer::Status::Data && part->sentIdle) {
		sampleTtfb(*part, _now - part->sentAt);
	}
	switch (answer.status) {
	case PartAnswer::Status::Data:
		part->bytes = std::move(answer.bytes);
		part->loadedAt = _now;
		part->loaded = true;
		learnBitrate(*part);
		if (part->request.videoChannel) {
			_lastLevels[part->endpoint] = part->request.quality;
		} else {
			landAudio(*segment, std::move(answer.audio));
		}
		break;
	case PartAnswer::Status::NotReady:
		part->retryAt = _now + kRetryDelay;
		break;
	case PartAnswer::Status::Resync:
		if (_format == Format::Listener) {
			const auto channel = part->request.videoChannel;
			const auto i = _endpointChannels.find(part->endpoint);
			if (i != _endpointChannels.end()
				&& (i->second == channel)) {
				_endpointChannels.erase(i);
			}
			_edge = int64(answer.responseTimestamp * 1000.);
			_edgeAt = _now;
			_drop = std::max(_drop, Drop::Resync);
		} else {
			_drop = std::max(_drop, Drop::Reanchor);
		}
		if (_updating) {
			_holdUntil = _now + kRetryDelay;
		}
		break;
	case PartAnswer::Status::Rejoin:
		_drop = Drop::Rejoin;
		break;
	}
	changed();
}

void Controller::landAudio(Pending &segment, AudioPartInfo &&audio) {
	segment.audio = std::move(audio);
	if (segment.timestamp >= _mapTimestamp) {
		_mapTimestamp = segment.timestamp;
		_endpointChannels = segment.audio.videoChannels;
	}
}

void Controller::refreshNow() {
	if (!_updating) {
		_now = _delegate->broadcastNow();
	}
}

void Controller::changed() {
	if (_updating) {
		_rerun = true;
	} else if (!_stopped) {
		update();
	}
}

void Controller::wake(crl::time at) {
	if (_wakeAt == at) {
		_wakeAt = -1;
		changed();
	}
}

void Controller::update() {
	_updating = true;
	_now = _delegate->broadcastNow();
	do {
		expire();
		applyDrop();
		applyChannels();
		requestEdgeIfDue();
		correct();
		replace();
		complete();
		if (_format == Format::Listener) {
			deliver(takeReady());
			announce();
		} else {
			handOver();
		}
		checkAbandon();
		issue();
		scheduleWake();
	} while (base::take(_rerun));
	_updating = false;
}

void Controller::scheduleWake() {
	auto at = crl::time(-1);
	const auto consider = [&](crl::time time) {
		if (time > _now && (at < 0 || time < at)) {
			at = time;
		}
	};
	const auto send = [&](crl::time time) {
		consider(std::max(time, _holdUntil));
	};
	const auto retries = [&](const std::vector<Part> &parts) {
		for (const auto &part : parts) {
			if (!part.loaded && !part.loadId) {
				send(part.retryAt);
			}
		}
	};
	if (_edgeRequestAt >= 0) {
		send(_edgeRequestAt);
	}
	if (!suspended()) {
		for (const auto &segment : _pending) {
			retries(segment.parts);
		}
		for (const auto &segment : _available) {
			retries(segment.refetches);
		}
		if (activeCount() < kLoadingSegments && room()) {
			send(_edgeAt + (_next + kPart - _edge));
		}
	}
	for (const auto &segment : _available) {
		if (segment.announced && segment.hostTime > _now) {
			consider(segment.hostTime);
			break;
		}
	}
	if (!abandonEligible()) {
		_abandonAt = -1;
	} else if (_abandonAt < 0) {
		_abandonAt = _now + kAbandonCheck;
	}
	consider(_abandonAt);
	if (at < 0 || (_wakeAt >= 0 && _wakeAt <= at)) {
		return;
	}
	_wakeAt = at;
	_delegate->broadcastSchedule(
		at - _now,
		crl::guard(this, [=] { wake(at); }));
}

void Controller::expire() {
	auto retired = Retired();
	while (!_available.empty() && frontPlayed()) {
		Retire(_available.front().refetches, retired);
		_available.pop_front();
	}
	release(std::move(retired));
}

bool Controller::frontPlayed() {
	const auto &front = _available.front();
	if (_format == Format::Unified) {
		return (front.timestamp + kPart <= _playerPosition);
	} else if (!front.announced) {
		return false;
	} else if (_available.size() > 1 && _available[1].announced) {
		return (_available[1].hostTime <= _now);
	} else if (_now < front.hostTime + kPart - front.offset) {
		return false;
	}
	_stalled = true;
	++_stallCount;
	return true;
}

void Controller::applyDrop() {
	const auto drop = base::take(_drop);
	if (drop == Drop::None) {
		return;
	} else if (drop == Drop::Rejoin) {
		_rejoining = true;
		_rejoinAt = _now;
		cancelLoads();
		_delegate->broadcastRequestRejoin();
		return;
	}
	_next = _jump = -1;
	dropPending();
	if (drop == Drop::Resync) {
		anchor();
	} else {
		_edgeRequestAt = _now;
	}
}

void Controller::dropPending() {
	auto retired = Retired();
	for (auto &segment : _pending) {
		Retire(segment.parts, retired);
	}
	_pending.clear();
	for (auto &segment : _available) {
		Retire(segment.refetches, retired);
		segment.refetches.clear();
	}
	release(std::move(retired));
}

void Controller::cancelLoads() {
	auto retired = Retired();
	for (auto &segment : _pending) {
		Cancel(segment.parts, retired);
	}
	for (auto &segment : _available) {
		Cancel(segment.refetches, retired);
	}
	release(std::move(retired));
}

void Controller::release(Retired &&retired) {
	for (const auto id : retired.cancels) {
		_delegate->broadcastCancelPart(id);
	}
	if (!retired.dropped.empty()) {
		_delegate->broadcastDiscard(std::move(retired.dropped));
	}
}

void Controller::applyChannels() {
	if (!_requestedChannels) {
		return;
	}
	const auto was = std::exchange(
		_channels,
		*base::take(_requestedChannels));
	const auto find = [&](const std::string &endpoint) {
		return std::find_if(
			_channels.begin(),
			_channels.end(),
			[&](const VideoChannel &channel) {
				return (channel.endpoint == endpoint);
			});
	};
	const auto removed = [&](const Part &part) {
		return part.request.videoChannel
			&& !part.loaded
			&& (find(part.endpoint) == _channels.end());
	};
	const auto unwanted = [&](const Part &part) {
		const auto i = find(part.endpoint);
		if (part.loaded) {
			return false;
		} else if (i == _channels.end()) {
			return true;
		}
		return !part.loadId && (part.request.quality > i->maxQuality);
	};
	auto retired = Retired();
	const auto remove = [&](std::vector<Part> &parts, const auto &drop) {
		for (auto &part : parts) {
			if (drop(part)) {
				Retire(part, retired);
			}
		}
		std::erase_if(parts, drop);
	};
	for (auto &segment : _pending) {
		remove(segment.parts, removed);
		remove(segment.refetches, unwanted);
	}
	for (auto &segment : _available) {
		remove(segment.refetches, unwanted);
	}
	for (const auto &channel : was) {
		const auto i = find(channel.endpoint);
		if (i != _channels.end()
			&& i->maxQuality > channel.maxQuality) {
			raise(channel.endpoint, retired);
		}
	}
	release(std::move(retired));
}

void Controller::raise(const std::string &endpoint, Retired &retired) {
	for (auto &segment : _pending) {
		upgrade(segment.parts, segment.refetches, endpoint, retired);
	}
	for (auto &segment : _available) {
		if (playing(segment)) {
			continue;
		}
		upgrade(segment.parts, segment.refetches, endpoint, retired);
	}
}

void Controller::upgrade(
		std::vector<Part> &parts,
		std::vector<Part> &refetches,
		const std::string &endpoint,
		Retired &retired) {
	const auto level = levelFor(parts, endpoint);
	for (auto &part : parts) {
		if (!part.request.videoChannel
			|| (part.endpoint != endpoint)
			|| (part.request.quality >= level)) {
			continue;
		} else if (!part.loaded) {
			Retire(part, retired);
			part.retryAt = 0;
			part.request.quality = level;
			continue;
		}
		const auto channel = part.request.videoChannel;
		const auto i = FindChannel(refetches, channel);
		if (i != refetches.end()) {
			if (i->request.quality >= level) {
				continue;
			}
			Retire(*i, retired);
			refetches.erase(i);
		}
		refetches.push_back({
			.request = {
				.timestamp = part.request.timestamp,
				.videoChannel = channel,
				.quality = level,
			},
			.endpoint = endpoint,
		});
	}
}

void Controller::anchor() {
	const auto position = liveSyncPosition();
	if (position <= 0) {
		_edgeRequestAt = _now + kEdgeRetryDelay;
		return;
	}
	const auto start = position - (position % kPart);
	if (_deliveredEnd < 0) {
		_position = position;
		_next = start;
	} else if (_format == Format::Unified && position > _deliveredEnd) {
		_jump = position;
		_next = start;
	} else {
		_next = std::max(start, _deliveredEnd);
	}
}

void Controller::requestEdgeIfDue() {
	if (_edgeRequestAt < 0
		|| std::max(_edgeRequestAt, _holdUntil) > _now) {
		return;
	}
	_edgeRequestAt = -1;
	_waitingEdge = true;
	_delegate->broadcastRequestLiveEdge();
}

void Controller::correct() {
	auto retired = Retired();
	for (auto &segment : _pending) {
		if (segment.corrected || !segment.parts.front().loaded) {
			continue;
		}
		segment.corrected = true;
		const auto &own = segment.audio.videoChannels;
		const auto wrong = [&](const Part &part) {
			const auto i = own.find(part.endpoint);
			const auto channel = part.request.videoChannel;
			return channel
				&& (i == own.end() || i->second != channel);
		};
		for (auto &part : segment.parts) {
			if (wrong(part)) {
				Retire(part, retired);
			}
		}
		std::erase_if(segment.parts, wrong);
		std::erase_if(segment.refetches, wrong);
		addVideo(segment, own);
	}
	release(std::move(retired));
}

void Controller::replace() {
	auto replaced = std::vector<std::pair<Segment, PartRequest>>();
	for (auto &segment : _available) {
		const auto timestamp = segment.timestamp;
		auto &parts = segment.parts;
		for (auto &refetch : segment.refetches) {
			const auto channel = refetch.request.videoChannel;
			const auto i = FindChannel(parts, channel);
			if (!refetch.loaded || i == parts.end()) {
				continue;
			}
			i->video = !refetch.bytes.isEmpty();
			auto delivered = Segment{ .timestamp = timestamp };
			delivered.parts.push_back({
				.request = refetch.request,
				.bytes = base::take(refetch.bytes),
				.endpoint = refetch.endpoint,
			});
			replaced.emplace_back(
				std::move(delivered),
				std::exchange(i->request, refetch.request));
		}
		std::erase_if(segment.refetches, [](const Part &part) {
			return part.loaded;
		});
	}
	for (auto &[segment, old] : replaced) {
		_delegate->broadcastDeliver(std::move(segment));
		_delegate->broadcastDiscard({ old });
	}
}

void Controller::complete() {
	for (auto &segment : _pending) {
		if (segment.completedAt < 0 && Complete(segment)) {
			segment.completedAt = _now;
			sample(segment);
		}
	}
}

std::vector<Segment> Controller::takeReady() {
	auto result = std::vector<Segment>();
	while (!_pending.empty() && Complete(_pending.front())) {
		auto segment = std::move(_pending.front());
		_pending.pop_front();
		auto &available = _available.emplace_back(Available{
			.timestamp = segment.timestamp,
			.refetches = std::move(segment.refetches),
			.duration = std::clamp(
				segment.audio.duration,
				crl::time(0),
				kPart),
		});
		auto &delivered = result.emplace_back(Segment{
			.timestamp = segment.timestamp,
		});
		for (auto &part : segment.parts) {
			part.video = part.request.videoChannel
				&& !part.bytes.isEmpty();
			delivered.parts.push_back({
				.request = part.request,
				.bytes = base::take(part.bytes),
				.endpoint = part.endpoint,
			});
			available.parts.push_back(std::move(part));
		}
		_deliveredEnd = segment.timestamp + kPart;
		_completedAt = segment.completedAt;
	}
	return result;
}

void Controller::deliver(std::vector<Segment> &&segments) {
	for (auto &segment : segments) {
		_delegate->broadcastDeliver(std::move(segment));
	}
}

void Controller::announce() {
	if (_available.empty()) {
		return;
	} else if (!_available.front().announced) {
		auto &front = _available.front();
		const auto offset = _started
			? crl::time(0)
			: (_position - front.timestamp);
		const auto needed = _started
			? kResumeBuffer
			: kListenerStartBuffer;
		if (int64(_available.size()) * kPart - offset < needed) {
			return;
		}
		_started = true;
		_stalled = false;
		play(front, _now, offset);
	}
	for (auto i = 1; i < int(_available.size()); ++i) {
		const auto &previous = _available[i - 1];
		if (_available[i].announced) {
			continue;
		} else if (previous.hostTime > _now) {
			return;
		}
		play(_available[i], std::max(PlayEnd(previous), _now), 0);
	}
}

void Controller::play(
		Available &segment,
		crl::time hostTime,
		crl::time offset) {
	segment.announced = true;
	segment.hostTime = hostTime;
	segment.offset = offset;
	_delegate->broadcastPlay(segment.timestamp, hostTime, offset);
}

void Controller::handOver() {
	if (_jump >= 0) {
		if (loadedUntil(_jump) - _jump >= kUnifiedStartBuffer) {
			takeJump();
		}
		return;
	} else if (!_started) {
		const auto loaded = loadedUntil(_position) - _position;
		if (loaded < kUnifiedStartBuffer) {
			return;
		}
		_started = true;
		_playerPosition = _position;
		auto segments = takeReady();
		_delegate->broadcastSetUnifiedPosition(_position);
		deliver(std::move(segments));
		return;
	} else if (_stalled) {
		const auto ahead = loadedUntil(_deliveredEnd)
			- _playerPosition;
		if (ahead < kResumeBuffer) {
			return;
		}
		_stalled = false;
	}
	deliver(takeReady());
}

void Controller::takeJump() {
	const auto position = std::exchange(_jump, -1);
	auto retired = Retired();
	for (auto &segment : _available) {
		Retire(segment.parts, retired);
	}
	_available.clear();
	_deliveredEnd = position - (position % kPart);
	_playerPosition = position;
	_stalled = _playerStopped = false;
	auto segments = takeReady();
	release(std::move(retired));
	_delegate->broadcastSetUnifiedPosition(position);
	deliver(std::move(segments));
}

void Controller::checkAbandon() {
	if (_abandonAt < 0 || _now < _abandonAt) {
		return;
	}
	_abandonAt = -1;
	if (!abandonEligible()) {
		return;
	}
	auto retired = Retired();
	auto watch = _completedAt;
	for (auto &segment : _pending) {
		for (auto &part : segment.parts) {
			if (abandonable(part)) {
				abandon(part, watch, retired);
			}
		}
		if (!Complete(segment)) {
			break;
		}
		watch = segment.completedAt;
	}
	release(std::move(retired));
}

void Controller::abandon(Part &part, crl::time watch, Retired &retired) {
	const auto loading = _now - std::max(part.sentAt, watch);
	if (loading <= std::max(ttfb(), kAbandonMinLoading)) {
		return;
	}
	const auto estimated = bandwidth();
	const auto firstByte = ttfb() / 1000.;
	const auto buffer = bufferAhead() / 1000.;
	const auto loadedDelay = firstByte
		+ bitrate(Slot(part.request)) / estimated;
	if (loadedDelay <= buffer) {
		return;
	}
	const auto floor = floorFor(part);
	const auto limit = std::min(buffer, kPartSeconds + firstByte);
	auto lower = part.request;
	auto delay = 0.;
	do {
		lower.quality = Lower(lower.quality);
		delay = firstByte + bitrate(Slot(lower)) / estimated;
	} while (lower.quality > floor && delay >= limit);
	if (delay >= loadedDelay || delay > kAbandonMaxDelay) {
		return;
	}
	sampleTtfb(part, loading);
	const auto lowerBitrate = bitrate(Slot(lower));
	if (bandwidth() * kBandwidthUpFactor > lowerBitrate) {
		estimate() = Estimate{
			.fallback = lowerBitrate,
			.known = true,
		};
	}
	Retire(part, retired);
	part.request = lower;
	part.retryAt = 0;
}

void Controller::issue() {
	if (suspended() || _rerun || _now < _holdUntil) {
		return;
	}
	for (auto &segment : _pending) {
		if (!sendDue(segment.parts)) {
			return;
		}
	}
	const auto borrower = findBorrower();
	while (canAdmit()) {
		if (borrower && activeCount() + 1 >= kLoadingSegments) {
			auto retired = Retired();
			Cancel(borrower->refetches, retired);
			release(std::move(retired));
		}
		_pending.push_back(makeSegment(_next));
		_next += kPart;
		if (!sendDue(_pending.back().parts)) {
			return;
		}
	}
	if (borrower && activeCount() < kLoadingSegments) {
		sendDue(borrower->refetches);
	}
}

Controller::Available *Controller::findBorrower() {
	auto result = (Available*)nullptr;
	for (auto &segment : _available) {
		if (Started(segment.refetches)) {
			return &segment;
		} else if (!result && !segment.refetches.empty()) {
			result = &segment;
		}
	}
	return result;
}

bool Controller::sendDue(std::vector<Part> &parts) {
	for (auto &part : parts) {
		if (part.loaded || part.loadId || part.retryAt > _now) {
			continue;
		}
		send(part);
		if (suspended() || _rerun) {
			return false;
		}
	}
	return true;
}

void Controller::send(Part &part) {
	part.sentIdle = !anyLoading();
	part.sentAt = _now;
	part.epoch = _epoch;
	part.loadId = ++_loadId;
	_delegate->broadcastLoadPart(part.loadId, part.request);
}

Controller::Pending Controller::makeSegment(int64 timestamp) const {
	const auto unified = (_format == Format::Unified);
	auto result = Pending{
		.timestamp = timestamp,
		.corrected = unified || (_mapTimestamp < 0),
	};
	result.parts.push_back({
		.request = {
			.timestamp = timestamp,
			.videoChannel = unified ? kUnifiedChannel : 0,
			.quality = (unified
				? chooseLevels({ UnifiedChannel() }).front()
				: Quality::Thumbnail),
		},
	});
	if (!result.corrected) {
		addVideo(result, _endpointChannels);
	}
	return result;
}

void Controller::addVideo(
		Pending &segment,
		const base::flat_map<std::string, int32> &map) const {
	const auto channels = channelsIn(map);
	const auto levels = chooseLevels(channels);
	for (auto i = 0; i != int(channels.size()); ++i) {
		const auto &endpoint = channels[i].endpoint;
		if (HasEndpoint(segment.parts, endpoint)) {
			continue;
		}
		const auto channel = map.find(endpoint)->second;
		segment.parts.push_back({
			.request = {
				.timestamp = segment.timestamp,
				.videoChannel = channel,
				.quality = levels[i],
			},
			.endpoint = endpoint,
		});
	}
}

Controller::Found Controller::findLoad(uint64 id) {
	if (!id) {
		return {};
	}
	for (auto &segment : _pending) {
		for (auto &part : segment.parts) {
			if (part.loadId == id) {
				return { &segment, &part };
			}
		}
	}
	for (auto &segment : _available) {
		for (auto &part : segment.refetches) {
			if (part.loadId == id) {
				return { nullptr, &part };
			}
		}
	}
	return {};
}

bool Controller::suspended() const {
	return (_next < 0)
		|| _waitingEdge
		|| _rejoining
		|| (_drop != Drop::None);
}

bool Controller::canAdmit() const {
	return !suspended()
		&& (activeCount() < kLoadingSegments)
		&& room()
		&& (_next + kPart <= edgeNow());
}

int Controller::activeCount() const {
	return int(std::ranges::count_if(
		_pending,
		[](const Pending &segment) { return !Complete(segment); }));
}

bool Controller::anyLoading() const {
	const auto pending = [](const Pending &segment) {
		return Loading(segment.parts);
	};
	const auto refetching = [](const Available &segment) {
		return Loading(segment.refetches);
	};
	return std::ranges::any_of(_pending, pending)
		|| std::ranges::any_of(_available, refetching);
}

bool Controller::abandonable(const Part &part) const {
	return part.loadId
		&& part.request.videoChannel
		&& (part.request.quality > floorFor(part));
}

bool Controller::abandonEligible() const {
	if (!_started || !estimate().known) {
		return false;
	}
	for (const auto &segment : _pending) {
		for (const auto &part : segment.parts) {
			if (abandonable(part)) {
				return true;
			}
		}
	}
	return false;
}

bool Controller::playing(const Available &segment) const {
	return segment.announced && (segment.hostTime <= _now);
}

bool Controller::room() const {
	const auto segments = int64(_pending.size() + _available.size());
	return segments * kPart < kMaxAhead;
}

crl::time Controller::bufferAhead() const {
	if (_format == Format::Unified) {
		const auto from = _started ? _deliveredEnd : _position;
		const auto position = _started ? _playerPosition : _position;
		return std::max<crl::time>(loadedUntil(from) - position, 0);
	}
	auto end = _now;
	for (const auto &segment : _available) {
		end = segment.announced
			? PlayEnd(segment)
			: (end + PlayLength(segment));
	}
	if (!_started && !_available.empty()) {
		end -= _position - _available.front().timestamp;
	}
	return std::max(end - _now, crl::time(0));
}

int64 Controller::loadedUntil(int64 from) const {
	auto result = from;
	for (const auto &segment : _pending) {
		if (segment.timestamp > result || !Complete(segment)) {
			break;
		}
		result = segment.timestamp + kPart;
	}
	return result;
}

int64 Controller::edgeNow() const {
	return _edge + (_now - _edgeAt);
}

int64 Controller::liveSyncPosition() const {
	const auto edge = edgeNow();
	const auto latency = kTargetLatency
		+ std::min(_stallCount * kStallLatency, kMaxStallLatency);
	return std::min(
		std::max(edge - kWindow, edge - latency),
		edge - kPart);
}

std::vector<VideoChannel> Controller::channelsIn(
		const base::flat_map<std::string, int32> &map) const {
	auto result = std::vector<VideoChannel>();
	for (const auto &channel : _channels) {
		if (map.contains(channel.endpoint)) {
			result.push_back(channel);
		}
	}
	return result;
}

std::vector<VideoChannel> Controller::channelsOf(
		const std::vector<Part> &parts) const {
	auto result = std::vector<VideoChannel>();
	for (const auto &channel : _channels) {
		if (HasEndpoint(parts, channel.endpoint)) {
			result.push_back(channel);
		}
	}
	return result;
}

Quality Controller::levelFor(
		const std::vector<Part> &parts,
		const std::string &endpoint) const {
	const auto channels = channelsOf(parts);
	const auto levels = chooseLevels(channels);
	for (auto i = 0; i != int(channels.size()); ++i) {
		if (channels[i].endpoint == endpoint) {
			return levels[i];
		}
	}
	return Quality::Thumbnail;
}

Quality Controller::floorFor(const Part &part) const {
	if (_format == Format::Unified) {
		return Floor(UnifiedChannel());
	}
	for (const auto &channel : _channels) {
		if (channel.endpoint == part.endpoint) {
			return Floor(channel);
		}
	}
	return Quality::Thumbnail;
}

std::vector<Quality> Controller::chooseLevels(
		const std::vector<VideoChannel> &channels) const {
	auto ceilings = std::vector<Quality>();
	auto floors = std::vector<Quality>();
	auto current = std::vector<Quality>();
	for (const auto &channel : channels) {
		const auto i = _lastLevels.find(channel.endpoint);
		const auto floor = Floor(channel);
		const auto ceiling = channel.maxQuality;
		ceilings.push_back(ceiling);
		floors.push_back(floor);
		current.push_back((i != _lastLevels.end())
			? std::clamp(i->second, floor, ceiling)
			: ceiling);
	}
	if (!estimate().known || channels.empty()) {
		return ceilings;
	}
	const auto buffer = bufferAhead() / 1000.;
	if (buffer > 0.) {
		if (auto levels = choosePass(channels, buffer)) {
			return std::move(*levels);
		}
	}
	if (auto levels = choosePass(channels, buffer + kSecondPassSlack)) {
		return std::move(*levels);
	}
	return (levelsBitrate(floors) < levelsBitrate(current))
		? floors
		: current;
}

std::optional<std::vector<Quality>> Controller::choosePass(
		const std::vector<VideoChannel> &channels,
		float64 maxFetch) const {
	auto order = std::vector<int>(channels.size());
	std::iota(order.begin(), order.end(), 0);
	const auto byCeiling = [&](int a, int b) {
		return channels[a].maxQuality < channels[b].maxQuality;
	};
	std::ranges::stable_sort(order, byCeiling);
	auto levels = std::vector<Quality>();
	for (const auto &channel : channels) {
		levels.push_back(channel.maxQuality);
	}
	const auto lowerable = [&](int index) {
		return levels[index] > Floor(channels[index]);
	};
	while (!fits(channels, levels, maxFetch)) {
		const auto i = std::ranges::find_if(order, lowerable);
		if (i == order.end()) {
			return std::nullopt;
		}
		levels[*i] = Lower(levels[*i]);
	}
	return levels;
}

bool Controller::fits(
		const std::vector<VideoChannel> &channels,
		const std::vector<Quality> &levels,
		float64 maxFetch) const {
	auto up = false;
	for (auto i = 0; i != int(channels.size()); ++i) {
		const auto j = _lastLevels.find(channels[i].endpoint);
		up = up || (j != _lastLevels.end() && levels[i] > j->second);
	}
	const auto adjusted = bandwidth()
		* (up ? kBandwidthUpFactor : kBandwidthFactor);
	const auto bits = levelsBitrate(levels);
	return (adjusted >= bits)
		&& (ttfb() / 1000. + bits / adjusted < maxFetch);
}

float64 Controller::levelsBitrate(const std::vector<Quality> &levels) const {
	auto result = (_format == Format::Listener) ? bitrate(0) : 0.;
	for (const auto level : levels) {
		result += bitrate(1 + int(level));
	}
	return result;
}

float64 Controller::bitrate(int slot) const {
	const auto &list = _bitrates[slot];
	if (list.empty()) {
		return kSeedBitrates[slot];
	}
	const auto sum = std::accumulate(list.begin(), list.end(), 0.);
	return sum / list.size();
}

void Controller::learnBitrate(const Part &part) {
	if (part.bytes.isEmpty()) {
		return;
	}
	auto &list = _bitrates[Slot(part.request)];
	list.push_back(int64(part.bytes.size()) * 8);
	if (list.size() > kBitrateSamples) {
		list.erase(list.begin());
	}
}

void Controller::sample(const Pending &segment) {
	auto bytes = int64(0);
	auto intervals = std::vector<std::pair<crl::time, crl::time>>();
	for (const auto &part : segment.parts) {
		if (part.epoch != _epoch) {
			return;
		}
		bytes += part.bytes.size();
		intervals.emplace_back(part.sentAt, part.loadedAt);
	}
	if (!bytes) {
		return;
	}
	std::sort(intervals.begin(), intervals.end());
	const auto start = intervals.front().first;
	auto busy = crl::time(0);
	auto end = start;
	for (const auto &[from, till] : intervals) {
		busy += std::max(till - std::max(from, end), crl::time(0));
		end = std::max(end, till);
	}
	const auto first = [&](const Part &part) {
		return part.sentIdle && (part.sentAt == start);
	};
	const auto idle = std::ranges::any_of(segment.parts, first);
	const auto ms = busy - (idle ? ttfb() : 0.);
	const auto seconds = std::max(ms, kMinSampleTime) / 1000.;
	const auto value = 8. * bytes / seconds;
	auto &current = estimate();
	Sample(current.fast, kFastHalfLife, 1., value);
	Sample(current.slow, kSlowHalfLife, 1., value);
	current.known = true;
}

void Controller::sampleTtfb(const Part &part, crl::time elapsed) {
	if (part.epoch != _epoch) {
		return;
	}
	const auto seconds = elapsed / 1000.;
	const auto weight = std::sqrt(2.) * std::exp(-seconds * seconds / 2.);
	Sample(
		estimate().ttfb,
		kSlowHalfLife,
		weight,
		std::max(float64(elapsed), kMinTtfb));
}

Controller::Estimate &Controller::estimate() {
	return _estimates[int(_networkClass)];
}

const Controller::Estimate &Controller::estimate() const {
	return _estimates[int(_networkClass)];
}

float64 Controller::bandwidth() const {
	const auto &current = estimate();
	return (current.fast.weight >= kMinWeight)
		? std::min(
			Value(current.fast, kFastHalfLife),
			Value(current.slow, kSlowHalfLife))
		: current.fallback;
}

float64 Controller::ttfb() const {
	const auto &current = estimate();
	return (current.ttfb.weight >= kMinWeight)
		? Value(current.ttfb, kSlowHalfLife)
		: kDefaultTtfb;
}

bool Controller::Complete(const Pending &segment) {
	return std::ranges::all_of(segment.parts, &Part::loaded);
}

bool Controller::Loading(const std::vector<Part> &parts) {
	return std::ranges::any_of(parts, &Part::loadId);
}

bool Controller::Started(const std::vector<Part> &parts) {
	return std::ranges::any_of(parts, [](const Part &part) {
		return part.loadId || part.retryAt;
	});
}

crl::time Controller::PlayLength(const Available &segment) {
	return std::ranges::any_of(segment.parts, &Part::video)
		? kPart
		: segment.duration;
}

crl::time Controller::PlayEnd(const Available &segment) {
	const auto left = PlayLength(segment) - segment.offset;
	return segment.hostTime + std::max(left, crl::time(0));
}

bool Controller::HasEndpoint(
		const std::vector<Part> &parts,
		const std::string &endpoint) {
	return std::ranges::any_of(parts, [&](const Part &part) {
		return part.request.videoChannel
			&& (part.endpoint == endpoint);
	});
}

std::vector<Controller::Part>::iterator Controller::FindChannel(
		std::vector<Part> &parts,
		int32 channel) {
	return std::ranges::find_if(parts, [&](const Part &part) {
		return (part.request.videoChannel == channel);
	});
}

int Controller::Slot(const PartRequest &request) {
	return request.videoChannel ? (1 + int(request.quality)) : 0;
}

void Controller::Retire(Part &part, Retired &retired) {
	if (part.loaded) {
		retired.dropped.push_back(part.request);
	} else if (const auto id = base::take(part.loadId)) {
		retired.cancels.push_back(id);
	}
}

void Controller::Retire(std::vector<Part> &parts, Retired &retired) {
	for (auto &part : parts) {
		Retire(part, retired);
	}
}

void Controller::Cancel(std::vector<Part> &parts, Retired &retired) {
	for (auto &part : parts) {
		if (const auto id = base::take(part.loadId)) {
			retired.cancels.push_back(id);
		}
	}
}

void Controller::Sample(
		Ewma &ewma,
		float64 halfLife,
		float64 weight,
		float64 value) {
	const auto factor = std::pow(Alpha(halfLife), weight);
	ewma.estimate = value * (1. - factor) + factor * ewma.estimate;
	ewma.weight += weight;
}

float64 Controller::Value(const Ewma &ewma, float64 halfLife) {
	const auto zero = 1. - std::pow(Alpha(halfLife), ewma.weight);
	return (zero > 0.) ? (ewma.estimate / zero) : ewma.estimate;
}

} // namespace Calls::Broadcast
