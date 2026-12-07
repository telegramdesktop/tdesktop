/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/algorithm.h"
#include "calls/broadcast/calls_broadcast_controller.h"
#include "calls/broadcast/calls_broadcast_handoff.h"
#include "calls/broadcast/calls_broadcast_unified_part.h"
#include "tests/test_named_checks.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <utility>

namespace {

using namespace Calls::Broadcast;
using Test::NamedChecks::Check;
using Test::NamedChecks::FirstFailure;
using Trace = std::vector<QString>;
using Map = base::flat_map<std::string, int32>;

constexpr auto kScriptLimit = 64;
constexpr auto kShownBytes = 8;
constexpr auto kLow = Quality::Thumbnail;
constexpr auto kMedium = Quality::Medium;
constexpr auto kFull = Quality::Full;
constexpr auto kNone = Handoff::Mode::None;
constexpr auto kRtc = Handoff::Mode::Rtc;
constexpr auto kBroadcast = Handoff::Mode::Broadcast;

struct Load {
	uint64 id = 0;
	PartRequest request;
	bool open = true;
};

class Host final : public Controller::Delegate {
public:
	crl::time broadcastNow() override;
	void broadcastSchedule(crl::time delay, Fn<void()> callback) override;
	void broadcastRequestLiveEdge() override;
	void broadcastLoadPart(
		uint64 id,
		const PartRequest &request) override;
	void broadcastCancelPart(uint64 id) override;
	void broadcastDeliver(Segment &&segment) override;
	void broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) override;
	void broadcastSetUnifiedPosition(int64 position) override;
	void broadcastDiscard(std::vector<PartRequest> &&requests) override;
	void broadcastRequestRejoin() override;

	void advance(crl::time to);
	void edge(int64 value);
	void answer(int64 timestamp, PartAnswer value, int32 channel = 0);
	void answerId(uint64 id, PartAnswer value);
	void drain(int64 edgeValue);
	void expect(const Trace &lines);

	Controller *controller = nullptr;
	Fn<void(const Load &load)> onLoad;
	Fn<void(const Segment &segment)> onDeliver;
	Fn<void()> onEdge;
	std::multimap<crl::time, Fn<void()>> timers;
	std::vector<Load> loads;
	Trace trace;
	Trace expected;
	QString failure;
	crl::time now = 0;
	bool edgeOpen = false;

};

class HandoffHost final {
public:
	HandoffHost();

	void mode(Handoff::Mode value);
	void rtc(bool ready);
	void tick();
	void activate(int play);
	void end();
	[[nodiscard]] QString expect(const Trace &lines);

	Trace trace;
	Trace expected;

private:
	void record(const QString &action);

	QString _calls;
	Handoff _handoff;

};

[[nodiscard]] QString Key(const PartRequest &request) {
	return u"%1:%2:%3"_q
		.arg(request.timestamp)
		.arg(request.videoChannel)
		.arg(int(request.quality));
}

[[nodiscard]] QString ExpectTrace(const Trace &got, const Trace &expected) {
	const auto size = int(std::max(got.size(), expected.size()));
	for (auto i = 0; i != size; ++i) {
		const auto observed = (i < int(got.size()))
			? got[i]
			: u"nothing"_q;
		const auto wanted = (i < int(expected.size()))
			? expected[i]
			: u"nothing"_q;
		if (observed != wanted) {
			return u"event %1: got '%2', expected '%3'"_q
				.arg(i)
				.arg(observed, wanted);
		}
	}
	return QString();
}

[[nodiscard]] Trace Only(const Trace &trace, const QString &kind) {
	auto result = Trace();
	for (const auto &line : trace) {
		if (line.section(' ', 1, 1) == kind) {
			result.push_back(line);
		}
	}
	return result;
}

[[nodiscard]] PartAnswer Data(
		const char *bytes = "d",
		crl::time duration = 1000,
		Map map = {}) {
	return {
		.bytes = QByteArray(bytes),
		.audio = {
			.videoChannels = std::move(map),
			.duration = duration,
		},
		.status = PartAnswer::Status::Data,
	};
}

[[nodiscard]] PartAnswer Sized(int size, Map map = {}) {
	return {
		.bytes = QByteArray(size, 'x'),
		.audio = {
			.videoChannels = std::move(map),
			.duration = 1000,
		},
		.status = PartAnswer::Status::Data,
	};
}

[[nodiscard]] PartAnswer NotReady() {
	return { .status = PartAnswer::Status::NotReady };
}

[[nodiscard]] PartAnswer Resync(float64 seconds) {
	return {
		.responseTimestamp = seconds,
		.status = PartAnswer::Status::Resync,
	};
}

[[nodiscard]] PartAnswer Rejoin() {
	return { .status = PartAnswer::Status::Rejoin };
}

[[nodiscard]] Map MapA() {
	return Map{ { "a", 1 } };
}

[[nodiscard]] Map MapAB() {
	return Map{ { "a", 1 }, { "b", 2 } };
}

[[nodiscard]] Map MapB() {
	return Map{ { "b", 2 } };
}

[[nodiscard]] VideoChannel Tile(
		std::string endpoint,
		Quality minQuality,
		Quality maxQuality) {
	return {
		.endpoint = std::move(endpoint),
		.minQuality = minQuality,
		.maxQuality = maxQuality,
	};
}

[[nodiscard]] VideoChannel TileA() {
	return {
		.endpoint = "a",
		.minQuality = Quality::Medium,
		.maxQuality = Quality::Medium,
	};
}

crl::time Host::broadcastNow() {
	return now;
}

void Host::broadcastSchedule(crl::time delay, Fn<void()> callback) {
	timers.emplace(now + delay, std::move(callback));
}

void Host::broadcastRequestLiveEdge() {
	edgeOpen = true;
	trace.push_back(u"%1 edge"_q.arg(now));
	if (onEdge) {
		onEdge();
	}
}

void Host::broadcastLoadPart(uint64 id, const PartRequest &request) {
	const auto load = Load{ .id = id, .request = request };
	loads.push_back(load);
	trace.push_back(u"%1 load %2 %3"_q
		.arg(now)
		.arg(id)
		.arg(Key(request)));
	if (onLoad) {
		onLoad(load);
	}
}

void Host::broadcastCancelPart(uint64 id) {
	for (auto &load : loads) {
		if (load.id == id) {
			load.open = false;
		}
	}
	trace.push_back(u"%1 cancel %2"_q.arg(now).arg(id));
}

void Host::broadcastDeliver(Segment &&segment) {
	auto parts = QString();
	for (const auto &part : segment.parts) {
		const auto bytes = (part.bytes.size() > kShownBytes)
			? u"#%1"_q.arg(part.bytes.size())
			: QString::fromLatin1(part.bytes);
		parts += (parts.isEmpty() ? QString() : u","_q)
			+ Key(part.request)
			+ '='
			+ bytes;
	}
	trace.push_back(u"%1 deliver %2 %3"_q
		.arg(now)
		.arg(segment.timestamp)
		.arg(parts));
	if (onDeliver) {
		onDeliver(segment);
	}
}

void Host::broadcastPlay(
		int64 timestamp,
		crl::time hostTime,
		crl::time offset) {
	trace.push_back(u"%1 play %2 %3 %4"_q
		.arg(now)
		.arg(timestamp)
		.arg(hostTime)
		.arg(offset));
}

void Host::broadcastSetUnifiedPosition(int64 position) {
	trace.push_back(u"%1 position %2"_q.arg(now).arg(position));
}

void Host::broadcastDiscard(std::vector<PartRequest> &&requests) {
	auto keys = QString();
	for (const auto &request : requests) {
		keys += (keys.isEmpty() ? QString() : u","_q) + Key(request);
	}
	trace.push_back(u"%1 discard %2"_q.arg(now).arg(keys));
}

void Host::broadcastRequestRejoin() {
	trace.push_back(u"%1 rejoin"_q.arg(now));
}

void Host::advance(crl::time to) {
	while (!timers.empty() && timers.begin()->first <= to) {
		const auto i = timers.begin();
		now = i->first;
		auto callback = std::move(i->second);
		timers.erase(i);
		callback();
	}
	now = to;
}

void Host::edge(int64 value) {
	edgeOpen = false;
	controller->liveEdgeAnswered(value);
}

void Host::answer(int64 timestamp, PartAnswer value, int32 channel) {
	for (auto i = loads.rbegin(); i != loads.rend(); ++i) {
		if (i->open
			&& i->request.timestamp == timestamp
			&& i->request.videoChannel == channel) {
			answerId(i->id, std::move(value));
			return;
		}
	}
	trace.push_back(u"%1 no open load %2"_q.arg(now).arg(timestamp));
}

void Host::answerId(uint64 id, PartAnswer value) {
	for (auto &load : loads) {
		if (load.id == id) {
			load.open = false;
		}
	}
	controller->partAnswered(id, std::move(value));
}

void Host::drain(int64 edgeValue) {
	while (true) {
		const auto i = std::find_if(
			loads.begin(),
			loads.end(),
			[](const Load &load) { return load.open; });
		if (edgeOpen) {
			edge(edgeValue);
		} else if (i != loads.end()) {
			answerId(i->id, Data());
		} else {
			return;
		}
	}
}

void Host::expect(const Trace &lines) {
	expected.insert(expected.end(), lines.begin(), lines.end());
	if (failure.isEmpty()) {
		failure = ExpectTrace(trace, expected);
	}
}

void Start(Host &host, Controller &controller, int64 edge) {
	host.controller = &controller;
	controller.start();
	host.edge(edge);
}

void PlayTwo(Host &host, Controller &controller, PartAnswer second) {
	Start(host, controller, 100500);
	host.advance(100);
	host.answer(97000, Data("a"));
	host.advance(200);
	host.answer(98000, std::move(second));
}

[[nodiscard]] Trace TwoPlaying() {
	return {
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"100 deliver 97000 97000:0:0=a"_q,
		u"100 load 3 99000:0:0"_q,
		u"200 deliver 98000 98000:0:0=b"_q,
		u"200 play 97000 200 500"_q,
		u"200 play 98000 700 0"_q,
	};
}

void HandTwo(Host &host, Controller &controller) {
	Start(host, controller, 63000);
	host.advance(100);
	host.answer(60000, Data("a"), 1);
	host.advance(200);
	host.answer(61000, Data("b"), 1);
}

[[nodiscard]] Trace HandedTwo() {
	return {
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
		u"100 load 3 62000:1:2"_q,
		u"200 position 60000"_q,
		u"200 deliver 60000 60000:1:2=a"_q,
		u"200 deliver 61000 61000:1:2=b"_q,
	};
}

void StageJump(Host &host, Controller &controller) {
	HandTwo(host, controller);
	host.advance(300);
	host.answer(62000, Resync(0.), 1);
	host.advance(400);
	host.edge(90000);
	host.advance(500);
	host.answer(87000, Data("c"), 1);
	host.advance(600);
	host.answer(88000, Resync(0.), 1);
	host.advance(700);
}

[[nodiscard]] Trace StagedJump() {
	return {
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
		u"100 load 3 62000:1:2"_q,
		u"200 position 60000"_q,
		u"200 deliver 60000 60000:1:2=a"_q,
		u"200 deliver 61000 61000:1:2=b"_q,
		u"400 edge"_q,
		u"400 load 4 87000:1:2"_q,
		u"400 load 5 88000:1:2"_q,
		u"500 load 6 89000:1:2"_q,
		u"600 cancel 6"_q,
		u"600 discard 87000:1:2"_q,
		u"700 edge"_q,
	};
}

void PlayMapped(
		Host &host,
		Controller &controller,
		std::vector<VideoChannel> tiles) {
	controller.setRequestedVideoChannels(std::move(tiles));
	Start(host, controller, 100500);
	host.advance(100);
	host.answer(97000, Data("a", 1000, MapA()));
	host.advance(200);
	host.answer(98000, Data("b", 1000, MapA()));
}

[[nodiscard]] Trace PlayingMapped(Quality quality) {
	return {
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"100 deliver 97000 97000:0:0=a"_q,
		u"100 load 3 99000:0:0"_q,
		u"100 load 4 99000:1:%1"_q.arg(int(quality)),
		u"200 deliver 98000 98000:0:0=b"_q,
		u"200 play 97000 200 500"_q,
		u"200 play 98000 700 0"_q,
	};
}

void LoadPartial(Host &host, Controller &controller) {
	PlayMapped(host, controller, { TileA() });
	host.advance(300);
	host.answer(99000, Data("v"), 1);
	host.advance(600);
	host.answer(100000, Data("c", 1000, MapA()));
}

[[nodiscard]] Trace LoadedPartial() {
	auto result = PlayingMapped(kMedium);
	result.push_back(u"500 load 5 100000:0:0"_q);
	result.push_back(u"500 load 6 100000:1:1"_q);
	return result;
}

[[nodiscard]] QString CheckLoading(const Host &host) {
	auto timestamps = std::set<int64>();
	for (const auto &load : host.loads) {
		if (load.open) {
			timestamps.emplace(load.request.timestamp);
		}
	}
	return (timestamps.size() <= 2)
		? QString()
		: u"%1 timestamps loading at %2"_q
			.arg(timestamps.size())
			.arg(host.now);
}

[[nodiscard]] QString CheckStartListener() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(100500);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
	});
	host.advance(100);
	host.answer(97000, Data());
	host.expect({
		u"100 deliver 97000 97000:0:0=d"_q,
		u"100 load 3 99000:0:0"_q,
	});
	host.advance(200);
	host.answer(98000, Data());
	host.expect({
		u"200 deliver 98000 98000:0:0=d"_q,
		u"200 play 97000 200 500"_q,
		u"200 play 98000 700 0"_q,
	});
	host.advance(499);
	host.expect({});
	host.advance(500);
	host.expect({ u"500 load 4 100000:0:0"_q });
	return host.failure;
}

[[nodiscard]] QString CheckStartUnified() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	host.controller = &controller;
	controller.start();
	host.edge(63000);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
	});
	host.advance(10);
	host.answer(60000, Data(), 1);
	host.expect({ u"10 load 3 62000:1:2"_q });
	host.advance(20);
	host.answer(61000, Data(), 1);
	host.expect({
		u"20 position 60000"_q,
		u"20 deliver 60000 60000:1:2=d"_q,
		u"20 deliver 61000 61000:1:2=d"_q,
	});
	host.advance(999);
	host.expect({});
	host.advance(1000);
	host.expect({ u"1000 load 4 63000:1:2"_q });
	return host.failure;
}

[[nodiscard]] QString CheckStartNoPosition() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(3000);
	host.advance(999);
	host.expect({ u"0 edge"_q });
	host.advance(1000);
	host.expect({ u"1000 edge"_q });
	host.edge(0);
	host.advance(1999);
	host.expect({});
	host.advance(2000);
	host.expect({ u"2000 edge"_q });
	host.edge(2000);
	host.advance(2999);
	host.expect({});
	host.advance(3000);
	host.expect({ u"3000 edge"_q });
	host.edge(3001);
	host.expect({
		u"3000 load 1 0:0:0"_q,
		u"3000 load 2 1000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckFetchSlots() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(100500);
	host.advance(10000);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
	});
	host.answer(98000, Data());
	host.expect({ u"10000 load 3 99000:0:0"_q });
	host.advance(20000);
	host.expect({});
	return host.failure;
}

[[nodiscard]] QString CheckFetchWindow() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	host.controller = &controller;
	host.onEdge = [&] { host.edge(63000); };
	host.onLoad = [&](const Load &load) {
		host.answerId(load.id, Data());
	};
	controller.start();
	host.advance(60000);
	auto lines = Trace{ u"0 edge"_q };
	const auto load = [&](crl::time at, int i) {
		lines.push_back(u"%1 load %2 %3:1:2"_q
			.arg(at)
			.arg(i + 1)
			.arg(60000 + i * 1000));
	};
	const auto deliver = [&](crl::time at, int i) {
		lines.push_back(u"%1 deliver %2 %2:1:2=d"_q
			.arg(at)
			.arg(60000 + i * 1000));
	};
	load(0, 0);
	load(0, 1);
	lines.push_back(u"0 position 60000"_q);
	deliver(0, 0);
	deliver(0, 1);
	for (auto i = 2; i != 30; ++i) {
		load(i * 1000 - 2000, i);
		deliver(i * 1000 - 2000, i);
	}
	host.expect(lines);
	controller.updatePlayback(70000, true);
	lines.clear();
	for (auto i = 30; i != 40; ++i) {
		load(60000, i);
		deliver(60000, i);
	}
	host.expect(lines);
	return host.failure;
}

[[nodiscard]] QString CheckFetchLimits() {
	return FirstFailure({ CheckFetchSlots(), CheckFetchWindow() });
}

[[nodiscard]] QString CheckListenerChain() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(300);
	host.answer(99000, Data("c"));
	host.advance(699);
	host.expected = TwoPlaying();
	host.expect({
		u"300 deliver 99000 99000:0:0=c"_q,
		u"500 load 4 100000:0:0"_q,
	});
	host.advance(700);
	host.expect({ u"700 play 99000 1700 0"_q });
	host.advance(1000);
	host.answer(100000, Data("d"));
	host.advance(1700);
	host.expect({
		u"1000 deliver 100000 100000:0:0=d"_q,
		u"1500 load 5 101000:0:0"_q,
		u"1700 play 100000 2700 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckShortAudio() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b", 600));
	host.advance(300);
	host.answer(99000, Data("c"));
	host.advance(700);
	host.expected = TwoPlaying();
	host.expect({
		u"300 deliver 99000 99000:0:0=c"_q,
		u"500 load 4 100000:0:0"_q,
		u"700 play 99000 1300 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckEmptyAudio() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b", 0));
	host.advance(300);
	host.answer(99000, Data("c"));
	host.advance(600);
	host.answer(100000, Data("d"));
	host.advance(700);
	host.expected = TwoPlaying();
	host.expect({
		u"300 deliver 99000 99000:0:0=c"_q,
		u"500 load 4 100000:0:0"_q,
		u"600 deliver 100000 100000:0:0=d"_q,
		u"700 play 99000 700 0"_q,
		u"700 play 100000 1700 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckLateSuccessor() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b", 600));
	host.advance(1500);
	host.answer(99000, Data("c"));
	host.expected = TwoPlaying();
	host.expect({
		u"500 load 4 100000:0:0"_q,
		u"1500 deliver 99000 99000:0:0=c"_q,
		u"1500 play 99000 1500 0"_q,
		u"1500 load 5 101000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckVideoLength(const char *video, crl::time next) {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayMapped(host, controller, { TileA() });
	host.advance(300);
	host.answer(99000, Data("c", 600, MapA()));
	host.answer(99000, Data(video), 1);
	host.advance(600);
	host.answer(100000, Data("d", 1000, MapA()));
	host.answer(100000, Data("w"), 1);
	host.advance(1700);
	host.expected = PlayingMapped(kMedium);
	host.expect({
		u"300 deliver 99000 99000:0:0=c,99000:1:1=%1"_q.arg(video),
		u"500 load 5 100000:0:0"_q,
		u"500 load 6 100000:1:1"_q,
		u"600 deliver 100000 100000:0:0=d,100000:1:1=w"_q,
		u"700 play 99000 1700 0"_q,
		u"1500 load 7 101000:0:0"_q,
		u"1500 load 8 101000:1:1"_q,
		u"1700 play 100000 %1 0"_q.arg(next),
	});
	return host.failure;
}

[[nodiscard]] QString CheckListenerEarlyEnd() {
	return FirstFailure({
		CheckShortAudio(),
		CheckEmptyAudio(),
		CheckLateSuccessor(),
		CheckVideoLength("v", 2700),
		CheckVideoLength("", 2300),
	});
}

[[nodiscard]] QString CheckListenerUnderrun() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(1999);
	host.expected = TwoPlaying();
	host.expect({ u"500 load 4 100000:0:0"_q });
	host.advance(2000);
	host.answer(99000, Data("c"));
	host.expect({
		u"2000 deliver 99000 99000:0:0=c"_q,
		u"2000 load 5 101000:0:0"_q,
	});
	host.advance(2100);
	host.answer(100000, Data("d"));
	host.expect({
		u"2100 deliver 100000 100000:0:0=d"_q,
		u"2100 play 99000 2100 0"_q,
		u"2100 play 100000 3100 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStreamStartBuffer() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	controller.updatePlayback(0, false);
	Start(host, controller, 63500);
	host.advance(100);
	host.answer(61000, Data("b"), 1);
	host.advance(200);
	host.answer(60000, Data("a"), 1);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
		u"100 load 3 62000:1:2"_q,
	});
	host.advance(300);
	host.answer(62000, Data("c"), 1);
	host.expect({
		u"300 position 60500"_q,
		u"300 deliver 60000 60000:1:2=a"_q,
		u"300 deliver 61000 61000:1:2=b"_q,
		u"300 deliver 62000 62000:1:2=c"_q,
	});
	host.advance(400);
	controller.updatePlayback(62500, true);
	host.advance(600);
	host.answer(63000, Data("d"), 1);
	host.expect({
		u"500 load 4 63000:1:2"_q,
		u"600 deliver 63000 63000:1:2=d"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStreamStallHold() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	HandTwo(host, controller);
	host.advance(2000);
	controller.updatePlayback(61800, false);
	host.advance(2050);
	controller.updatePlayback(61800, false);
	host.advance(2100);
	host.answer(62000, Data("c"), 1);
	host.expected = HandedTwo();
	host.expect({
		u"1000 load 4 63000:1:2"_q,
		u"2100 load 5 64000:1:2"_q,
	});
	host.advance(2200);
	host.answer(63000, Data("d"), 1);
	host.expect({
		u"2200 deliver 62000 62000:1:2=c"_q,
		u"2200 deliver 63000 63000:1:2=d"_q,
	});
	host.advance(2250);
	controller.updatePlayback(63100, false);
	host.advance(2300);
	host.answer(64000, Data("e"), 1);
	host.expect({ u"2300 deliver 64000 64000:1:2=e"_q });
	host.advance(2400);
	controller.updatePlayback(63400, true);
	host.advance(2500);
	controller.updatePlayback(64100, false);
	host.advance(3100);
	host.answer(65000, Data("f"), 1);
	host.expect({ u"3000 load 6 65000:1:2"_q });
	host.advance(4100);
	host.answer(66000, Data("g"), 1);
	host.expect({
		u"4000 load 7 66000:1:2"_q,
		u"4100 deliver 65000 65000:1:2=f"_q,
		u"4100 deliver 66000 66000:1:2=g"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStreamReportInHandoff() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	host.onDeliver = [&](const Segment &segment) {
		if (segment.timestamp == 61000) {
			controller.updatePlayback(61000, true);
		}
	};
	HandTwo(host, controller);
	host.advance(300);
	controller.stop();
	host.expected = HandedTwo();
	host.expect({
		u"300 cancel 3"_q,
		u"300 discard 61000:1:2"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRetry() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(100500);
	host.advance(50);
	host.answer(97000, NotReady());
	host.advance(149);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
	});
	host.advance(150);
	host.expect({ u"150 load 3 97000:0:0"_q });
	host.advance(160);
	host.answerId(1, Data());
	host.expect({});
	host.advance(170);
	host.answer(97000, Data());
	host.expect({
		u"170 deliver 97000 97000:0:0=d"_q,
		u"170 load 4 99000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckResyncCancels() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(100500);
	host.advance(100);
	host.answer(98000, Data());
	host.advance(300);
	host.answer(99000, Resync(120.));
	host.advance(310);
	host.answerId(1, Data());
	host.advance(420);
	host.answer(117000, Data());
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"100 load 3 99000:0:0"_q,
		u"300 cancel 1"_q,
		u"300 discard 98000:0:0"_q,
		u"400 load 4 117000:0:0"_q,
		u"400 load 5 118000:0:0"_q,
		u"420 deliver 117000 117000:0:0=d"_q,
		u"420 play 117000 420 0"_q,
		u"420 load 6 119000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] Trace InlineDataTrace(bool synchronous) {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	if (synchronous) {
		host.onEdge = [&] { host.edge(100500); };
		host.onLoad = [&](const Load &load) {
			host.answerId(load.id, Data());
		};
	}
	controller.start();
	if (!synchronous) {
		host.drain(100500);
	}
	for (auto at = crl::time(100); at <= 3000; at += 100) {
		host.advance(at);
		if (!synchronous) {
			host.drain(100500);
		}
	}
	return host.trace;
}

[[nodiscard]] QString CheckInlineData() {
	const auto synchronous = InlineDataTrace(true);
	const auto returned = InlineDataTrace(false);
	const auto loads = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"0 load 3 99000:0:0"_q,
		u"500 load 4 100000:0:0"_q,
		u"1500 load 5 101000:0:0"_q,
		u"2500 load 6 102000:0:0"_q,
	};
	const auto deliveries = Trace{
		u"0 deliver 97000 97000:0:0=d"_q,
		u"0 deliver 98000 98000:0:0=d"_q,
		u"0 deliver 99000 99000:0:0=d"_q,
		u"500 deliver 100000 100000:0:0=d"_q,
		u"1500 deliver 101000 101000:0:0=d"_q,
		u"2500 deliver 102000 102000:0:0=d"_q,
	};
	const auto plays = Trace{
		u"0 play 97000 0 500"_q,
		u"0 play 98000 500 0"_q,
		u"500 play 99000 1500 0"_q,
		u"1500 play 100000 2500 0"_q,
		u"2500 play 101000 3500 0"_q,
	};
	const auto same = [&](const QString &kind) {
		return ExpectTrace(
			Only(returned, kind),
			Only(synchronous, kind));
	};
	return FirstFailure({
		ExpectTrace(Only(synchronous, u"load"_q), loads),
		ExpectTrace(Only(synchronous, u"deliver"_q), deliveries),
		ExpectTrace(Only(synchronous, u"play"_q), plays),
		same(u"edge"_q),
		same(u"load"_q),
		same(u"deliver"_q),
		same(u"play"_q),
	});
}

[[nodiscard]] Trace InlineVideoLoads(bool synchronous) {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.onLoad = [&](const Load &load) {
		if (synchronous && load.id == 1) {
			host.answerId(1, Sized(12000, MapA()));
		}
	};
	controller.setRequestedVideoChannels({ Tile("a", kLow, kFull) });
	Start(host, controller, 100000);
	if (!synchronous) {
		host.answer(97000, Sized(12000, MapA()));
	}
	return Only(host.trace, u"load"_q);
}

[[nodiscard]] QString CheckInlineQuality() {
	const auto synchronous = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"0 load 3 98000:1:1"_q,
		u"0 load 4 99000:0:0"_q,
		u"0 load 5 99000:1:1"_q,
	};
	const auto returned = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"0 load 3 99000:0:0"_q,
		u"0 load 4 99000:1:1"_q,
	};
	return FirstFailure({
		ExpectTrace(InlineVideoLoads(true), synchronous),
		ExpectTrace(InlineVideoLoads(false), returned),
	});
}

[[nodiscard]] QString CheckInlineCorrection() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.onLoad = [&](const Load &load) {
		const auto channel = load.request.videoChannel;
		if (load.request.timestamp != 99000) {
			return;
		} else if (!channel) {
			host.answerId(
				load.id,
				Data("c", 1000, Map{ { "a", 2 } }));
		} else if (channel == 1) {
			host.answerId(load.id, Data("v"));
		}
	};
	controller.setRequestedVideoChannels({ TileA() });
	Start(host, controller, 100500);
	host.advance(600);
	host.answer(97000, Data("a", 1000, MapA()));
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"600 deliver 97000 97000:0:0=a"_q,
		u"600 load 3 99000:0:0"_q,
		u"600 load 4 99000:2:1"_q,
	});
	return FirstFailure({ host.failure, CheckLoading(host) });
}

[[nodiscard]] QString CheckInlineVideo() {
	return FirstFailure({
		CheckInlineQuality(),
		CheckInlineCorrection(),
	});
}

[[nodiscard]] QString CheckInlineNotReady() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	auto answers = 0;
	host.onEdge = [&] { host.edge(100500); };
	host.onLoad = [&](const Load &load) {
		if (++answers <= kScriptLimit) {
			host.answerId(load.id, NotReady());
		}
	};
	controller.start();
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
	});
	host.advance(99);
	host.expect({});
	host.advance(1000);
	auto lines = Trace();
	for (auto i = 1; i <= 10; ++i) {
		lines.push_back(u"%1 load %2 97000:0:0"_q
			.arg(i * 100)
			.arg(2 * i + 1));
		lines.push_back(u"%1 load %2 98000:0:0"_q
			.arg(i * 100)
			.arg(2 * i + 2));
	}
	host.expect(lines);
	return host.failure;
}

[[nodiscard]] QString CheckInlineResync() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	auto answers = 0;
	host.onEdge = [&] { host.edge(100500); };
	host.onLoad = [&](const Load &load) {
		if (++answers <= kScriptLimit) {
			host.answerId(load.id, Resync(100.5));
		}
	};
	controller.start();
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
	});
	host.advance(99);
	host.expect({});
	host.advance(1000);
	auto lines = Trace();
	for (auto i = 1; i <= 10; ++i) {
		lines.push_back(u"%1 load %2 97000:0:0"_q
			.arg(i * 100)
			.arg(i + 1));
	}
	host.expect(lines);
	return host.failure;
}

[[nodiscard]] QString CheckInlineResyncUnified() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	host.controller = &controller;
	auto answers = 0;
	host.onEdge = [&] {
		if (++answers <= kScriptLimit) {
			host.edge(63000);
		}
	};
	host.onLoad = [&](const Load &load) {
		if (++answers <= kScriptLimit) {
			host.answerId(load.id, Resync(0.));
		}
	};
	controller.start();
	host.expect({
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
	});
	host.advance(99);
	host.expect({});
	host.advance(1000);
	auto lines = Trace();
	for (auto i = 1; i <= 10; ++i) {
		lines.push_back(u"%1 edge"_q.arg(i * 100));
		lines.push_back(u"%1 load %2 60000:1:2"_q
			.arg(i * 100)
			.arg(i + 1));
	}
	host.expect(lines);
	return host.failure;
}

[[nodiscard]] QString CheckInlineRejoin() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	auto edge = int64(100500);
	auto first = true;
	host.onEdge = [&] { host.edge(edge); };
	host.onLoad = [&](const Load &load) {
		if (std::exchange(first, false)) {
			host.answerId(load.id, Rejoin());
		}
	};
	controller.start();
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 rejoin"_q,
	});
	host.advance(5000);
	host.expect({});
	controller.rejoined();
	controller.rejoined();
	host.expect({
		u"5000 load 2 97000:0:0"_q,
		u"5000 load 3 98000:0:0"_q,
	});
	host.advance(5100);
	host.answer(98000, Rejoin());
	host.advance(5150);
	host.answerId(2, Data());
	host.expect({
		u"5100 cancel 2"_q,
		u"5100 rejoin"_q,
	});
	host.advance(35100);
	controller.rejoined();
	host.expect({
		u"35100 load 4 97000:0:0"_q,
		u"35100 load 5 98000:0:0"_q,
	});
	host.advance(35200);
	host.answer(97000, Rejoin());
	host.advance(65201);
	edge = 166000;
	controller.rejoined();
	host.expect({
		u"35200 cancel 5"_q,
		u"35200 rejoin"_q,
		u"65201 edge"_q,
		u"65201 load 6 163000:0:0"_q,
		u"65201 load 7 164000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStoppedInputs() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	host.controller = &controller;
	controller.start();
	host.edge(100500);
	host.advance(50);
	host.answer(97000, NotReady());
	host.advance(60);
	host.answer(98000, Data());
	host.advance(70);
	controller.stop();
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"60 load 3 99000:0:0"_q,
		u"70 cancel 3"_q,
		u"70 discard 98000:0:0"_q,
	});
	host.answerId(3, Data());
	host.answerId(1, Data());
	controller.liveEdgeAnswered(100500);
	controller.rejoined();
	controller.updatePlayback(98000, true);
	controller.setRequestedVideoChannels({
		VideoChannel{ .endpoint = "a" },
	});
	controller.setNetworkClass(NetworkClass::Cellular);
	controller.start();
	controller.stop();
	host.advance(5000);
	host.expect({});
	return host.failure;
}

[[nodiscard]] QString CheckDestroyedWake() {
	auto host = Host();
	auto old = std::make_unique<Controller>(&host, Format::Listener);
	host.controller = old.get();
	old->start();
	host.edge(100500);
	host.advance(50);
	host.answer(97000, NotReady());
	old->stop();
	old = nullptr;
	const auto armed = host.timers.empty()
		? u"no wake was armed"_q
		: QString();
	auto fresh = Controller(&host, Format::Listener);
	host.controller = &fresh;
	fresh.start();
	host.advance(1000);
	host.edge(100500);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"50 cancel 2"_q,
		u"50 edge"_q,
		u"1000 load 1 97000:0:0"_q,
		u"1000 load 2 98000:0:0"_q,
	});
	return FirstFailure({ armed, host.failure });
}

[[nodiscard]] QString CheckAfterStop() {
	return FirstFailure({ CheckStoppedInputs(), CheckDestroyedWake() });
}

[[nodiscard]] QString CheckResyncForward() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(300);
	host.answer(99000, Resync(120.));
	host.advance(400);
	host.answer(117000, Data("c"));
	host.advance(700);
	host.expected = TwoPlaying();
	host.expect({
		u"400 load 4 117000:0:0"_q,
		u"400 load 5 118000:0:0"_q,
		u"400 deliver 117000 117000:0:0=c"_q,
		u"400 load 6 119000:0:0"_q,
		u"700 play 117000 1700 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckResyncAfterStall() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(2000);
	host.answer(99000, Resync(120.));
	host.advance(2100);
	host.expected = TwoPlaying();
	host.expect({
		u"500 load 4 100000:0:0"_q,
		u"2000 cancel 4"_q,
		u"2100 load 5 116000:0:0"_q,
		u"2100 load 6 117000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckResyncBehind() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(300);
	host.answer(99000, Data("c"));
	host.advance(600);
	host.answer(100000, Resync(101.5));
	host.advance(700);
	host.expected = TwoPlaying();
	host.expect({
		u"300 deliver 99000 99000:0:0=c"_q,
		u"500 load 4 100000:0:0"_q,
		u"700 play 99000 1700 0"_q,
		u"700 load 5 100000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckResyncVideoChannel() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayMapped(host, controller, { TileA() });
	host.onLoad = [&](const Load &load) {
		if (load.request.videoChannel != 1) {
			return;
		}
		const auto id = load.id;
		host.timers.emplace(host.now + 10, [&host, id] {
			host.answerId(id, Resync(101.3));
		});
	};
	host.advance(300);
	host.answer(99000, Resync(101.3), 1);
	host.advance(400);
	host.answer(99000, Data("c", 1000, Map{ { "a", 3 } }));
	host.advance(450);
	host.answer(99000, Data("x"), 3);
	host.advance(700);
	host.expected = PlayingMapped(kMedium);
	host.expect({
		u"300 cancel 3"_q,
		u"400 load 5 99000:0:0"_q,
		u"400 load 6 100000:0:0"_q,
		u"400 load 7 99000:3:1"_q,
		u"450 deliver 99000 99000:0:0=c,99000:3:1=x"_q,
		u"700 play 99000 1700 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckListenerResync() {
	return FirstFailure({
		CheckResyncForward(),
		CheckResyncAfterStall(),
		CheckResyncBehind(),
		CheckResyncVideoChannel(),
	});
}

[[nodiscard]] QString CheckJumpForward() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	HandTwo(host, controller);
	host.advance(300);
	controller.updatePlayback(61200, true);
	host.advance(400);
	host.answer(62000, Resync(0.), 1);
	host.advance(1399);
	host.expected = HandedTwo();
	host.expect({ u"500 edge"_q });
	host.advance(1400);
	host.edge(90000);
	host.advance(1500);
	host.answer(87000, Data("c"), 1);
	host.expect({
		u"1400 load 4 87000:1:2"_q,
		u"1400 load 5 88000:1:2"_q,
		u"1500 load 6 89000:1:2"_q,
	});
	host.advance(1600);
	host.answer(88000, Data("d"), 1);
	host.expect({
		u"1600 discard 61000:1:2"_q,
		u"1600 position 87000"_q,
		u"1600 deliver 87000 87000:1:2=c"_q,
		u"1600 deliver 88000 88000:1:2=d"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckJumpAfterPlayed() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	HandTwo(host, controller);
	host.advance(300);
	controller.updatePlayback(62000, true);
	host.advance(350);
	controller.updatePlayback(62000, false);
	host.advance(400);
	host.answer(62000, Resync(0.), 1);
	host.advance(1400);
	host.edge(90000);
	host.advance(1500);
	host.answer(86000, Data("c"), 1);
	host.advance(1600);
	host.answer(87000, Data("d"), 1);
	host.advance(1700);
	host.answer(88000, Data("e"), 1);
	host.expected = HandedTwo();
	host.expect({
		u"500 edge"_q,
		u"1400 load 4 86000:1:2"_q,
		u"1400 load 5 87000:1:2"_q,
		u"1500 load 6 88000:1:2"_q,
		u"1600 position 86000"_q,
		u"1600 deliver 86000 86000:1:2=c"_q,
		u"1600 deliver 87000 87000:1:2=d"_q,
		u"1600 load 7 89000:1:2"_q,
		u"1700 deliver 88000 88000:1:2=e"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStreamJump() {
	return FirstFailure({ CheckJumpForward(), CheckJumpAfterPlayed() });
}

[[nodiscard]] QString CheckJumpSuperseded() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	StageJump(host, controller);
	host.edge(64000);
	host.advance(800);
	host.answer(62000, Data("e"), 1);
	host.advance(900);
	host.answer(63000, Data("f"), 1);
	host.expected = StagedJump();
	host.expect({
		u"700 load 7 62000:1:2"_q,
		u"700 load 8 63000:1:2"_q,
		u"800 deliver 62000 62000:1:2=e"_q,
		u"900 deliver 63000 63000:1:2=f"_q,
	});
	host.onLoad = [&](const Load &load) {
		host.answerId(load.id, Data());
	};
	host.advance(10900);
	return FirstFailure({
		host.failure,
		ExpectTrace(
			Only(host.trace, u"position"_q),
			{ u"200 position 60000"_q }),
		ExpectTrace(
			Only(host.trace, u"discard"_q),
			{ u"600 discard 87000:1:2"_q }),
	});
}

[[nodiscard]] QString CheckJumpAtHandedEnd() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	StageJump(host, controller);
	host.edge(65000);
	host.advance(800);
	host.answer(62000, Data("e"), 1);
	host.expected = StagedJump();
	host.expect({
		u"700 load 7 62000:1:2"_q,
		u"700 load 8 63000:1:2"_q,
		u"800 deliver 62000 62000:1:2=e"_q,
		u"800 load 9 64000:1:2"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckStreamStaleJump() {
	return FirstFailure({
		CheckJumpSuperseded(),
		CheckJumpAtHandedEnd(),
	});
}

[[nodiscard]] QString CheckRejoinListener(crl::time back, bool reanchor) {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(300);
	host.answer(99000, Data("c"));
	host.advance(600);
	host.answer(100000, Rejoin());
	host.advance(back - 1);
	host.expected = TwoPlaying();
	host.expect({
		u"300 deliver 99000 99000:0:0=c"_q,
		u"500 load 4 100000:0:0"_q,
		u"600 rejoin"_q,
		u"700 play 99000 1700 0"_q,
	});
	host.advance(back);
	controller.rejoined();
	if (!reanchor) {
		host.expect({
			u"%1 load 5 100000:0:0"_q.arg(back),
			u"%1 load 6 101000:0:0"_q.arg(back),
		});
		return host.failure;
	}
	host.edge(131000);
	host.expect({
		u"%1 edge"_q.arg(back),
		u"%1 load 5 127000:0:0"_q.arg(back),
		u"%1 load 6 128000:0:0"_q.arg(back),
	});
	return host.failure;
}

void HoldFirstAndRejoin(Host &host, Controller &controller) {
	Start(host, controller, 63000);
	host.advance(100);
	host.answer(60000, Data("a"), 1);
	host.advance(200);
	host.answer(61000, Rejoin(), 1);
}

[[nodiscard]] Trace HeldFirstAndRejoined() {
	return {
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
		u"100 load 3 62000:1:2"_q,
		u"200 cancel 3"_q,
		u"200 rejoin"_q,
	};
}

[[nodiscard]] QString CheckRejoinUnifiedShort() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	HoldFirstAndRejoin(host, controller);
	host.advance(5000);
	controller.rejoined();
	host.advance(5100);
	host.answer(61000, Data("b"), 1);
	host.expected = HeldFirstAndRejoined();
	host.expect({
		u"5000 load 4 61000:1:2"_q,
		u"5000 load 5 62000:1:2"_q,
		u"5100 position 60000"_q,
		u"5100 deliver 60000 60000:1:2=a"_q,
		u"5100 deliver 61000 61000:1:2=b"_q,
		u"5100 load 6 63000:1:2"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRejoinUnifiedLong() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	HoldFirstAndRejoin(host, controller);
	host.advance(30201);
	controller.rejoined();
	host.edge(93000);
	host.expected = HeldFirstAndRejoined();
	host.expect({
		u"30201 discard 60000:1:2"_q,
		u"30201 edge"_q,
		u"30201 load 4 90000:1:2"_q,
		u"30201 load 5 91000:1:2"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRejoin() {
	return FirstFailure({
		CheckRejoinListener(30600, false),
		CheckRejoinListener(30601, true),
		CheckRejoinUnifiedShort(),
		CheckRejoinUnifiedLong(),
	});
}

[[nodiscard]] QString CheckDiscardStop() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	LoadPartial(host, controller);
	host.advance(800);
	controller.stop();
	host.expected = LoadedPartial();
	host.expect({
		u"800 cancel 3"_q,
		u"800 cancel 6"_q,
		u"800 discard 98000:0:0,99000:1:1,100000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckDiscardPlayedOut() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	PlayTwo(host, controller, Data("b"));
	host.advance(2000);
	controller.stop();
	host.expected = TwoPlaying();
	host.expect({
		u"500 load 4 100000:0:0"_q,
		u"2000 cancel 3"_q,
		u"2000 cancel 4"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckDiscardResync() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	LoadPartial(host, controller);
	host.advance(650);
	host.answer(100000, Resync(120.), 1);
	host.advance(750);
	host.expected = LoadedPartial();
	host.expect({
		u"650 cancel 3"_q,
		u"650 discard 99000:1:1,100000:0:0"_q,
		u"750 load 7 117000:0:0"_q,
		u"750 load 8 118000:0:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckDiscard() {
	return FirstFailure({
		CheckDiscardStop(),
		CheckDiscardPlayedOut(),
		CheckDiscardResync(),
	});
}

struct HeaderFields {
	uint32 signature = 0xa12e810d;
	QByteArray container = "mp4";
	int32 count = 1;
	int32 offset = 0;
	QByteArray endpoint;
	int32 rotation = 0;
};

struct NamedValue {
	const char *name = nullptr;
	int64 got = 0;
	int64 expected = 0;
};

[[nodiscard]] QByteArray LittleEndian(uint32 value) {
	auto result = QByteArray();
	for (auto i = 0; i != 4; ++i) {
		result.append(char((value >> (8 * i)) & 0xFF));
	}
	return result;
}

[[nodiscard]] QByteArray TLString(const QByteArray &value) {
	const auto size = uint32(value.size());
	auto result = (size < 254)
		? QByteArray(1, char(size))
		: (QByteArray(1, char(254)) + LittleEndian(size).left(3));
	result.append(value);
	while (result.size() % 4) {
		result.append(char(0));
	}
	return result;
}

[[nodiscard]] QByteArray UnifiedPart(
		const HeaderFields &fields,
		const char *payload = "ftyp") {
	return LittleEndian(fields.signature)
		+ TLString(fields.container)
		+ LittleEndian(0)
		+ LittleEndian(uint32(fields.count))
		+ LittleEndian(uint32(fields.offset))
		+ TLString(fields.endpoint)
		+ LittleEndian(uint32(fields.rotation))
		+ LittleEndian(0)
		+ QByteArray(payload);
}

[[nodiscard]] std::optional<UnifiedHeader> Header(
		int sliceOffset,
		std::string endpoint = std::string(),
		int rotation = 0) {
	return UnifiedHeader{
		.sliceOffset = sliceOffset,
		.rotation = rotation,
		.endpoint = std::move(endpoint),
	};
}

[[nodiscard]] QString HeaderText(const std::optional<UnifiedHeader> &header) {
	return header
		? u"%1/%2/'%3'"_q
			.arg(header->sliceOffset)
			.arg(header->rotation)
			.arg(QString::fromStdString(header->endpoint))
		: u"none"_q;
}

[[nodiscard]] QString ExpectHeader(
		const QString &name,
		const QByteArray &bytes,
		const std::optional<UnifiedHeader> &expected) {
	const auto got = HeaderText(ParseUnifiedHeader(bytes));
	const auto wanted = HeaderText(expected);
	return (got == wanted)
		? QString()
		: u"%1: got %2, expected %3"_q.arg(name, got, wanted);
}

[[nodiscard]] QString ExpectTruncated(
		const QString &name,
		const QByteArray &bytes,
		int sliceOffset) {
	for (auto size = 0; size <= sliceOffset; ++size) {
		const auto failure = ExpectHeader(
			u"%1 cut at %2"_q.arg(name).arg(size),
			bytes.left(size),
			std::nullopt);
		if (!failure.isEmpty()) {
			return failure;
		}
	}
	return QString();
}

[[nodiscard]] QString ExpectValues(std::initializer_list<NamedValue> list) {
	for (const auto &value : list) {
		if (value.got != value.expected) {
			return u"%1: got %2, expected %3"_q
				.arg(QString::fromUtf8(value.name))
				.arg(value.got)
				.arg(value.expected);
		}
	}
	return QString();
}

[[nodiscard]] QString CheckUnifiedHeader() {
	const auto valid = UnifiedPart({});
	const auto named = UnifiedPart({ .endpoint = "unified" });
	const auto padded = UnifiedPart({ .endpoint = "ab" });
	const auto longName = QByteArray(301, 'e');
	const auto extended = UnifiedPart({ .endpoint = longName });
	auto reserved = valid;
	reserved[4] = char(255);
	return FirstFailure({
		ExpectHeader(u"valid"_q, valid, Header(32)),
		ExpectTruncated(u"valid"_q, valid, 32),
		ExpectHeader(u"short"_q, named, Header(36, "unified")),
		ExpectTruncated(u"short"_q, named, 36),
		ExpectHeader(u"padded"_q, padded, Header(32, "ab")),
		ExpectTruncated(u"padded"_q, padded, 32),
		ExpectHeader(
			u"extended"_q,
			extended,
			Header(336, longName.toStdString())),
		ExpectTruncated(u"extended"_q, extended, 336),
		ExpectHeader(u"reserved"_q, reserved, std::nullopt),
		ExpectHeader(
			u"offset"_q,
			UnifiedPart({ .offset = 3 }, "skipftyp"),
			Header(35)),
		ExpectHeader(
			u"offset past payload"_q,
			UnifiedPart({ .offset = 4 }),
			std::nullopt),
		ExpectHeader(
			u"rotation"_q,
			UnifiedPart({ .rotation = 270 }),
			Header(32, std::string(), 270)),
		ExpectHeader(
			u"unknown rotation"_q,
			UnifiedPart({ .rotation = 45 }),
			Header(32)),
		ExpectHeader(
			u"signature"_q,
			UnifiedPart({ .signature = 0xa12e810c }),
			std::nullopt),
		ExpectHeader(
			u"zero count"_q,
			UnifiedPart({ .count = 0 }),
			std::nullopt),
		ExpectHeader(
			u"negative count"_q,
			UnifiedPart({ .count = -1 }),
			std::nullopt),
		ExpectHeader(
			u"two events"_q,
			UnifiedPart({ .count = 2 }),
			Header(32)),
		ExpectHeader(
			u"negative offset"_q,
			UnifiedPart({ .offset = -1 }),
			std::nullopt),
	});
}

[[nodiscard]] QString CheckUnifiedPlacement() {
	const auto first = PlacedPart{
		.timestamp = 60000,
		.start = PlacedStart(nullptr, 60000),
		.audio = 48128,
	};
	const auto second = PlacedPart{
		.timestamp = 61000,
		.start = PlacedStart(&first, 61000),
		.audio = 47104,
	};
	const auto silent = PlacedPart{
		.timestamp = 62000,
		.start = PlacedStart(&second, 62000),
	};
	const auto firstEnd = PlacedEnd(first);
	const auto secondEnd = PlacedEnd(second);
	const auto silentEnd = PlacedEnd(silent);
	const auto anchor = 60250 * kUnifiedSamplesPerMs;
	const auto middle = second.start + 24000;
	return ExpectValues({
		{ "first start", first.start, 2880000 },
		{ "first end", firstEnd, 2928128 },
		{ "chained start", second.start, 2928128 },
		{ "chained end", secondEnd, 2975232 },
		{ "anchor", PlacedPosition(first, anchor), 60250 },
		{ "part start", PlacedPosition(second, second.start), 61000 },
		{ "intra-part", PlacedPosition(second, middle), 61500 },
		{ "nominal end", PlacedPosition(first, firstEnd), 61000 },
		{ "short end", PlacedPosition(second, secondEnd), 61981 },
		{ "silent start", silent.start, 2975232 },
		{ "silent end", silentEnd, 3023232 },
		{ "silent played", PlacedPosition(silent, silentEnd), 63000 },
		{ "after silent", PlacedStart(&silent, 63000), 3024000 },
		{ "gap", PlacedStart(&second, 63000), 3024000 },
		{ "fresh jump", PlacedStart(nullptr, 61000), 2928000 },
	});
}

struct Step {
	crl::time at = 0;
	int64 timestamp = 0;
	int size = 0;
};

void StartTiles(
		Host &host,
		Controller &controller,
		std::vector<VideoChannel> tiles) {
	controller.setRequestedVideoChannels(std::move(tiles));
	Start(host, controller, 100000);
}

[[nodiscard]] std::vector<VideoChannel> TwoTiles() {
	return { Tile("a", kLow, kMedium), Tile("b", kLow, kFull) };
}

[[nodiscard]] Trace FirstVideo(
		std::vector<VideoChannel> tiles,
		crl::time at,
		int size,
		Map map) {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, std::move(tiles));
	host.advance(at);
	host.answer(97000, Sized(size, std::move(map)));
	return Only(host.trace, u"load"_q);
}

[[nodiscard]] Trace FirstLoads(crl::time at, const Trace &video) {
	auto result = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"%1 load 3 99000:0:0"_q.arg(at),
	};
	auto id = 4;
	for (const auto &key : video) {
		result.push_back(u"%1 load %2 %3"_q
			.arg(at)
			.arg(id++)
			.arg(key));
	}
	return result;
}

[[nodiscard]] Trace StreamLoads(const std::vector<Step> &steps) {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	Start(host, controller, 63000);
	for (const auto &step : steps) {
		host.advance(step.at);
		host.answer(step.timestamp, Sized(step.size), 1);
	}
	return Only(host.trace, u"load"_q);
}

[[nodiscard]] Trace StreamExpected(const Trace &more) {
	auto result = Trace{
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
	};
	result.insert(result.end(), more.begin(), more.end());
	return result;
}

[[nodiscard]] QString CheckQualityCeilings() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, TwoTiles());
	host.advance(180);
	host.answer(97000, Sized(0, MapAB()));
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"180 deliver 97000 97000:0:0="_q,
		u"180 play 97000 180 0"_q,
		u"180 load 3 99000:0:0"_q,
		u"180 load 4 99000:1:1"_q,
		u"180 load 5 99000:2:2"_q,
	});
	return FirstFailure({
		host.failure,
		ExpectTrace(
			StreamLoads({
				{ 100, 60000, 0 },
				{ 1000, 62000, 0 },
			}),
			StreamExpected({
				u"100 load 3 62000:1:2"_q,
				u"1000 load 4 63000:1:2"_q,
			})),
	});
}

[[nodiscard]] QString CheckSecondPass() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, { Tile("b", kLow, kFull) });
	host.advance(950);
	host.answer(97000, NotReady());
	host.advance(1000);
	host.answer(98000, NotReady());
	host.advance(2080);
	host.answer(97000, Sized(50000, MapB()));
	const auto expected = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"1050 load 3 97000:0:0"_q,
		u"1100 load 4 98000:0:0"_q,
		u"2080 load 5 99000:0:0"_q,
		u"2080 load 6 99000:2:2"_q,
	};
	return ExpectTrace(Only(host.trace, u"load"_q), expected);
}

[[nodiscard]] QString CheckQualityLevels() {
	const auto even = std::vector{
		Tile("a", kLow, kFull),
		Tile("b", kLow, kFull),
	};
	const auto swapped = std::vector{ even[1], even[0] };
	const auto single = std::vector{ Tile("b", kLow, kFull) };
	return FirstFailure({
		ExpectTrace(
			FirstVideo(TwoTiles(), 180, 50000, MapAB()),
			FirstLoads(180, { u"99000:1:0"_q, u"99000:2:2"_q })),
		ExpectTrace(
			FirstVideo(TwoTiles(), 350, 50000, MapAB()),
			FirstLoads(350, { u"99000:1:0"_q, u"99000:2:0"_q })),
		ExpectTrace(
			FirstVideo(even, 180, 50000, MapAB()),
			FirstLoads(180, { u"99000:1:0"_q, u"99000:2:2"_q })),
		ExpectTrace(
			FirstVideo(swapped, 180, 50000, MapAB()),
			FirstLoads(180, { u"99000:2:0"_q, u"99000:1:2"_q })),
		ExpectTrace(
			FirstVideo(single, 700, 50000, MapB()),
			FirstLoads(700, { u"99000:2:0"_q })),
		CheckSecondPass(),
		ExpectTrace(
			StreamLoads({
				{ 1000, 61000, 250000 },
				{ 1250, 62000, 112500 },
			}),
			StreamExpected({
				u"1000 load 3 62000:1:1"_q,
				u"1250 load 4 63000:1:1"_q,
			})),
	});
}

[[nodiscard]] QString CheckIsolatedTtfb() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, TwoTiles());
	host.advance(300);
	host.answer(97000, NotReady());
	host.advance(350);
	host.answer(98000, NotReady());
	host.advance(780);
	host.answer(97000, Sized(50000, MapAB()));
	const auto expected = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"400 load 3 97000:0:0"_q,
		u"450 load 4 98000:0:0"_q,
		u"780 load 5 99000:0:0"_q,
		u"780 load 6 99000:1:0"_q,
		u"780 load 7 99000:2:1"_q,
	};
	return ExpectTrace(Only(host.trace, u"load"_q), expected);
}

[[nodiscard]] QString CheckBitrateWindow() {
	auto steps = std::vector<Step>{ { 3000, 61000, 62500 } };
	auto loads = Trace();
	for (auto k = 1; k <= 11; ++k) {
		const auto at = crl::time(3000) * k;
		if (k > 1) {
			steps.push_back({ at, 60000 + 1000 * k, 131250 });
		}
		loads.push_back(u"%1 load %2 %3:1:%4"_q
			.arg(at)
			.arg(k + 2)
			.arg(61000 + 1000 * k)
			.arg((k < 11) ? 2 : 1));
	}
	return ExpectTrace(StreamLoads(steps), StreamExpected(loads));
}

[[nodiscard]] QString CheckBusyUnion() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, { Tile("a", kLow, kFull) });
	host.advance(100);
	host.answer(97000, Sized(0, MapA()));
	host.advance(200);
	host.answer(98000, Sized(0, MapA()));
	host.advance(700);
	host.answer(99000, Sized(25000, MapA()));
	host.answer(99000, Sized(275000), 1);
	host.advance(1000);
	const auto expected = Trace{
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"100 load 3 99000:0:0"_q,
		u"100 load 4 99000:1:2"_q,
		u"1000 load 5 100000:0:0"_q,
		u"1000 load 6 100000:1:2"_q,
	};
	return ExpectTrace(Only(host.trace, u"load"_q), expected);
}

[[nodiscard]] QString CheckQualityEstimates() {
	return FirstFailure({
		CheckIsolatedTtfb(),
		CheckBusyUnion(),
		ExpectTrace(
			FirstVideo(TwoTiles(), 120, 30000, MapAB()),
			FirstLoads(120, { u"99000:1:0"_q, u"99000:2:2"_q })),
		ExpectTrace(
			StreamLoads({
				{ 440, 61000, 275000 },
				{ 4840, 62000, 275000 },
			}),
			StreamExpected({
				u"440 load 3 62000:1:2"_q,
				u"4840 load 4 63000:1:1"_q,
			})),
		ExpectTrace(
			StreamLoads({
				{ 3680, 61000, 230000 },
				{ 3880, 62000, 125000 },
			}),
			StreamExpected({
				u"3680 load 3 62000:1:1"_q,
				u"3880 load 4 63000:1:1"_q,
			})),
		CheckBitrateWindow(),
	});
}

[[nodiscard]] QString CheckQualityNetworkClass() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	Start(host, controller, 63000);
	host.advance(600);
	host.answer(60000, NotReady(), 1);
	host.advance(700);
	host.answer(61000, Sized(250000), 1);
	host.advance(800);
	controller.setNetworkClass(NetworkClass::Cellular);
	host.advance(3000);
	host.answer(62000, Sized(125000), 1);
	host.advance(3700);
	host.answer(63000, Sized(250000), 1);
	host.advance(3800);
	controller.setNetworkClass(NetworkClass::Wifi);
	host.advance(4400);
	host.answer(64000, Sized(250000), 1);
	const auto expected = StreamExpected({
		u"700 load 3 60000:1:2"_q,
		u"700 load 4 62000:1:1"_q,
		u"3000 load 5 63000:1:2"_q,
		u"3700 load 6 64000:1:2"_q,
		u"4400 load 7 65000:1:1"_q,
	});
	return ExpectTrace(Only(host.trace, u"load"_q), expected);
}

[[nodiscard]] QString CheckQualityStreamLadder() {
	return FirstFailure({
		ExpectTrace(
			StreamLoads({ { 1100, 60000, 400000 } }),
			StreamExpected({ u"1100 load 3 62000:1:1"_q })),
		ExpectTrace(
			StreamLoads({ { 1100, 60000, 1000 } }),
			StreamExpected({ u"1100 load 3 62000:1:2"_q })),
		ExpectTrace(
			StreamLoads({ { 4100, 60000, 400000 } }),
			StreamExpected({ u"4100 load 3 62000:1:1"_q })),
	});
}

[[nodiscard]] QString CheckAbandonStream() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	Start(host, controller, 63000);
	host.advance(400);
	host.answer(61000, Sized(400000), 1);
	host.advance(500);
	host.answer(60000, Sized(400000), 1);
	host.advance(1000);
	controller.updatePlayback(61900, true);
	host.advance(1500);
	host.answer(63000, Sized(0), 1);
	host.advance(1600);
	host.answer(62000, Sized(0), 1);
	host.answerId(3, Sized(400000));
	host.advance(1999);
	const auto stopped = (host.timers.size() == 1)
		? QString()
		: u"abandon checks kept running"_q;
	host.advance(2000);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 60000:1:2"_q,
		u"0 load 2 61000:1:2"_q,
		u"400 load 3 62000:1:2"_q,
		u"500 position 60000"_q,
		u"500 deliver 60000 60000:1:2=#400000"_q,
		u"500 deliver 61000 61000:1:2=#400000"_q,
		u"1000 load 4 63000:1:2"_q,
		u"1100 cancel 3"_q,
		u"1100 load 5 62000:1:1"_q,
		u"1600 deliver 62000 62000:1:1="_q,
		u"1600 deliver 63000 63000:1:2="_q,
		u"2000 load 6 64000:1:1"_q,
	});
	return FirstFailure({ host.failure, stopped });
}

[[nodiscard]] QString CheckAbandonNoEstimate() {
	auto host = Host();
	auto controller = Controller(&host, Format::Unified);
	Start(host, controller, 63000);
	host.advance(100);
	host.answer(60000, Sized(0), 1);
	host.advance(200);
	host.answer(61000, Sized(0), 1);
	host.advance(300);
	controller.updatePlayback(61900, true);
	host.advance(5000);
	return ExpectTrace(Only(host.trace, u"cancel"_q), {});
}

[[nodiscard]] QString CheckQualityAbandonUnified() {
	return FirstFailure({
		CheckAbandonStream(),
		CheckAbandonNoEstimate(),
	});
}

[[nodiscard]] QString CheckQualityAbandonListener() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	StartTiles(host, controller, { Tile("b", kLow, kFull) });
	host.advance(180);
	host.answer(97000, Sized(50000, MapB()));
	host.advance(1100);
	host.answer(98000, Sized(0, MapB()));
	host.advance(1500);
	host.answer(100000, Sized(0, MapB()));
	host.answer(100000, Sized(0), 2);
	host.advance(1700);
	host.answer(99000, Sized(0, MapB()));
	host.answer(99000, Sized(0), 2);
	host.answerId(4, Data("f"));
	host.advance(2000);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"180 deliver 97000 97000:0:0=#50000"_q,
		u"180 play 97000 180 0"_q,
		u"180 load 3 99000:0:0"_q,
		u"180 load 4 99000:2:2"_q,
		u"1100 deliver 98000 98000:0:0="_q,
		u"1100 play 98000 1180 0"_q,
		u"1100 load 5 100000:0:0"_q,
		u"1100 load 6 100000:2:2"_q,
		u"1680 cancel 4"_q,
		u"1680 load 7 99000:2:1"_q,
		u"1700 deliver 99000 99000:0:0=,99000:2:1="_q,
		u"1700 deliver 100000 100000:0:0=,100000:2:2="_q,
		u"1700 play 99000 2180 0"_q,
		u"2000 load 8 101000:0:0"_q,
		u"2000 load 9 101000:2:0"_q,
	});
	return host.failure;
}

void RecordEndpoints(Host &host, not_null<Trace*> endpoints) {
	host.onDeliver = [=](const Segment &segment) {
		for (const auto &part : segment.parts) {
			endpoints->push_back(u"%1>%2"_q.arg(
				Key(part.request),
				QString::fromStdString(part.endpoint)));
		}
	};
}

[[nodiscard]] QString CheckPartsMapping() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	auto endpoints = Trace();
	RecordEndpoints(host, &endpoints);
	PlayMapped(
		host,
		controller,
		{ Tile("a", kLow, kLow), Tile("b", kLow, kLow) });
	host.advance(300);
	host.answer(99000, Data("v"), 1);
	host.advance(400);
	host.answer(99000, Data("c", 1000, Map{ { "a", 3 }, { "b", 2 } }));
	host.advance(600);
	host.answer(99000, Data("x"), 3);
	host.answer(99000, Data("y"), 2);
	host.advance(800);
	host.answer(100000, Data("p"), 3);
	host.answer(100000, Data("q"), 2);
	host.advance(1600);
	host.answer(101000, Data("e", 1000, Map{ { "a", 4 }, { "b", 2 } }));
	host.advance(1650);
	host.answer(100000, Data("d", 1000, Map{ { "a", 3 }, { "b", 5 } }));
	host.advance(1700);
	host.answer(100000, Data("r"), 5);
	host.advance(1800);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kLow) });
	host.advance(1900);
	host.answer(101000, Data("s"), 4);
	host.advance(2500);
	host.expected = PlayingMapped(kLow);
	host.expect({
		u"400 discard 99000:1:0"_q,
		u"400 load 5 99000:3:0"_q,
		u"400 load 6 99000:2:0"_q,
		u"500 load 7 100000:0:0"_q,
		u"500 load 8 100000:3:0"_q,
		u"500 load 9 100000:2:0"_q,
		u"600 deliver 99000 99000:0:0=c,99000:3:0=x,99000:2:0=y"_q,
		u"700 play 99000 1700 0"_q,
		u"1500 load 10 101000:0:0"_q,
		u"1500 load 11 101000:3:0"_q,
		u"1500 load 12 101000:2:0"_q,
		u"1600 cancel 11"_q,
		u"1600 load 13 101000:4:0"_q,
		u"1650 discard 100000:2:0"_q,
		u"1650 load 14 100000:5:0"_q,
		u"1700 deliver 100000 100000:0:0=d,"
			"100000:3:0=p,100000:5:0=r"_q,
		u"1700 play 100000 2700 0"_q,
		u"1800 cancel 12"_q,
		u"1900 deliver 101000 101000:0:0=e,101000:4:0=s"_q,
		u"2500 load 15 102000:0:0"_q,
		u"2500 load 16 102000:4:0"_q,
	});
	const auto delivered = Trace{
		u"97000:0:0>"_q,
		u"98000:0:0>"_q,
		u"99000:0:0>"_q,
		u"99000:3:0>a"_q,
		u"99000:2:0>b"_q,
		u"100000:0:0>"_q,
		u"100000:3:0>a"_q,
		u"100000:5:0>b"_q,
		u"101000:0:0>"_q,
		u"101000:4:0>a"_q,
	};
	return FirstFailure({
		host.failure,
		ExpectTrace(endpoints, delivered),
	});
}

void BufferTwoTiles(
		Host &host,
		Controller &controller,
		std::vector<VideoChannel> tiles,
		Map later) {
	controller.setRequestedVideoChannels(std::move(tiles));
	Start(host, controller, 100500);
	host.advance(10);
	host.answer(97000, Sized(0, MapA()));
	host.advance(20);
	host.answer(98000, Sized(0, MapA()));
	host.advance(30);
	host.answer(99000, Sized(0, MapA()));
	host.advance(40);
	host.answer(99000, Sized(0), 1);
	host.advance(600);
	host.answer(100000, Sized(0, std::move(later)));
}

[[nodiscard]] Trace BufferedTwoTiles() {
	return {
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"10 deliver 97000 97000:0:0="_q,
		u"10 load 3 99000:0:0"_q,
		u"10 load 4 99000:1:0"_q,
		u"20 deliver 98000 98000:0:0="_q,
		u"20 play 97000 20 500"_q,
		u"20 play 98000 520 0"_q,
		u"40 deliver 99000 99000:0:0=,99000:1:0="_q,
		u"500 load 5 100000:0:0"_q,
		u"500 load 6 100000:1:0"_q,
		u"520 play 99000 1520 0"_q,
		u"600 cancel 6"_q,
	};
}

void MoveTile(
		Host &host,
		Controller &controller,
		std::vector<VideoChannel> tiles = { Tile("a", kLow, kLow) },
		Map later = Map{ { "a", 2 } }) {
	BufferTwoTiles(host, controller, std::move(tiles), std::move(later));
	host.advance(700);
	host.answer(100000, Sized(0), 2);
}

[[nodiscard]] Trace MovedTile() {
	auto result = BufferedTwoTiles();
	result.push_back(u"600 load 7 100000:2:0"_q);
	result.push_back(u"700 deliver 100000 100000:0:0=,100000:2:0="_q);
	return result;
}

void RaiseFull(Host &host, Controller &controller) {
	MoveTile(host, controller);
	host.advance(1510);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kFull) });
}

[[nodiscard]] Trace RaisedFull() {
	auto result = MovedTile();
	const auto more = Trace{
		u"1500 load 8 101000:0:0"_q,
		u"1500 load 9 101000:2:0"_q,
		u"1510 cancel 9"_q,
		u"1510 load 10 101000:2:2"_q,
		u"1510 load 11 99000:1:2"_q,
		u"1520 play 100000 2520 0"_q,
		u"1550 deliver 99000 99000:1:2=F1"_q,
		u"1550 discard 99000:1:0"_q,
	};
	result.insert(result.end(), more.begin(), more.end());
	return result;
}

void RaiseMedium(Host &host, Controller &controller) {
	BufferTwoTiles(host, controller, { Tile("a", kLow, kLow) }, MapB());
	host.advance(700);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kMedium) });
	host.advance(1510);
	host.answer(101000, Sized(0, MapB()));
}

[[nodiscard]] Trace RaisedMedium() {
	auto result = BufferedTwoTiles();
	const auto more = Trace{
		u"600 deliver 100000 100000:0:0="_q,
		u"700 load 7 99000:1:1"_q,
		u"1500 load 8 101000:0:0"_q,
		u"1510 deliver 101000 101000:0:0="_q,
		u"1520 play 100000 2520 0"_q,
		u"2500 load 9 102000:0:0"_q,
	};
	result.insert(result.end(), more.begin(), more.end());
	return result;
}

[[nodiscard]] QString CheckRefetchRaise() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	RaiseFull(host, controller);
	host.advance(1550);
	host.answer(99000, Data("F1"), 1);
	host.advance(1600);
	host.answer(100000, Data("F2"), 2);
	host.advance(1620);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kLow) });
	host.advance(1650);
	controller.setRequestedVideoChannels({});
	host.expected = RaisedFull();
	host.expect({
		u"1550 load 12 100000:2:2"_q,
		u"1600 deliver 100000 100000:2:2=F2"_q,
		u"1600 discard 100000:2:0"_q,
		u"1650 cancel 10"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRefetchOwnChannel() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	RaiseMedium(host, controller);
	host.advance(1530);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kFull) });
	host.advance(2600);
	host.answerId(7, Data("F1"));
	host.expected = RaisedMedium();
	host.expect({
		u"2520 cancel 7"_q,
		u"2520 play 101000 3520 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRefetchAtExpiry() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	RaiseMedium(host, controller);
	host.advance(2519);
	host.now = 2520;
	host.answerId(7, Data("M1"));
	host.advance(2600);
	host.answerId(7, Data("M2"));
	host.expected = RaisedMedium();
	host.expect({
		u"2520 discard 99000:1:1"_q,
		u"2520 play 101000 3520 0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRefetchHeld() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kLow) });
	Start(host, controller, 100500);
	host.advance(100);
	host.answer(97000, Sized(0, MapA()));
	host.advance(200);
	host.answer(99000, Sized(0, MapA()));
	host.answer(99000, Sized(0), 1);
	host.advance(600);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kFull) });
	const auto raised = CheckLoading(host);
	host.advance(700);
	host.answer(98000, Sized(0, MapA()));
	const auto delivered = CheckLoading(host);
	host.advance(800);
	host.answer(99000, Data("F"), 1);
	host.expect({
		u"0 edge"_q,
		u"0 load 1 97000:0:0"_q,
		u"0 load 2 98000:0:0"_q,
		u"100 deliver 97000 97000:0:0="_q,
		u"100 load 3 99000:0:0"_q,
		u"100 load 4 99000:1:0"_q,
		u"500 load 5 100000:0:0"_q,
		u"500 load 6 100000:1:0"_q,
		u"600 cancel 6"_q,
		u"600 load 7 100000:1:2"_q,
		u"700 deliver 98000 98000:0:0="_q,
		u"700 deliver 99000 99000:0:0=,99000:1:0="_q,
		u"700 play 97000 700 500"_q,
		u"700 play 98000 1200 0"_q,
		u"700 load 8 99000:1:2"_q,
		u"800 deliver 99000 99000:1:2=F"_q,
		u"800 discard 99000:1:0"_q,
	});
	return FirstFailure({ host.failure, raised, delivered });
}

[[nodiscard]] QString CheckRefetchPrimarySlot() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	MoveTile(host, controller);
	host.advance(1600);
	host.answer(101000, Sized(0), 2);
	host.advance(1990);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kFull) });
	host.advance(2500);
	host.expected = MovedTile();
	host.expect({
		u"1500 load 8 101000:0:0"_q,
		u"1500 load 9 101000:2:0"_q,
		u"1520 play 100000 2520 0"_q,
		u"1990 load 10 100000:2:2"_q,
		u"2500 cancel 10"_q,
		u"2500 load 11 102000:0:0"_q,
		u"2500 load 12 102000:2:2"_q,
	});
	return FirstFailure({ host.failure, CheckLoading(host) });
}

[[nodiscard]] QString CheckRefetchRetry() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	MoveTile(
		host,
		controller,
		{ Tile("a", kLow, kLow), Tile("b", kLow, kLow) },
		MapB());
	host.advance(900);
	controller.setRequestedVideoChannels({
		Tile("a", kLow, kLow),
		Tile("b", kLow, kFull),
	});
	host.advance(1000);
	controller.setRequestedVideoChannels({
		Tile("a", kLow, kFull),
		Tile("b", kLow, kFull),
	});
	host.advance(1050);
	host.answer(100000, NotReady(), 2);
	host.advance(1200);
	host.answer(100000, Data("F2"), 2);
	host.advance(1500);
	host.expected = MovedTile();
	host.expect({
		u"900 load 8 100000:2:2"_q,
		u"1150 load 9 100000:2:2"_q,
		u"1200 deliver 100000 100000:2:2=F2"_q,
		u"1200 discard 100000:2:0"_q,
		u"1200 load 10 99000:1:2"_q,
		u"1500 load 11 101000:0:0"_q,
		u"1500 load 12 101000:2:2"_q,
	});
	return FirstFailure({ host.failure, CheckLoading(host) });
}

[[nodiscard]] QString CheckRefetchLowered() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	RaiseFull(host, controller);
	host.advance(1530);
	controller.setRequestedVideoChannels({ Tile("a", kLow, kLow) });
	host.advance(1550);
	host.answer(99000, Data("F1"), 1);
	host.advance(2520);
	host.expected = RaisedFull();
	host.expect({
		u"2500 load 12 102000:0:0"_q,
		u"2500 load 13 102000:2:0"_q,
	});
	return host.failure;
}

[[nodiscard]] QString CheckRefetchEndpoints() {
	auto host = Host();
	auto controller = Controller(&host, Format::Listener);
	auto endpoints = Trace();
	RecordEndpoints(host, &endpoints);
	RaiseFull(host, controller);
	host.advance(1550);
	host.answer(99000, Data("F1"), 1);
	host.advance(1600);
	host.answer(100000, Sized(0), 2);
	host.expected = RaisedFull();
	host.expect({
		u"1550 load 12 100000:2:2"_q,
		u"1600 deliver 100000 100000:2:2="_q,
		u"1600 discard 100000:2:0"_q,
	});
	const auto delivered = Trace{
		u"97000:0:0>"_q,
		u"98000:0:0>"_q,
		u"99000:0:0>"_q,
		u"99000:1:0>a"_q,
		u"100000:0:0>"_q,
		u"100000:2:0>a"_q,
		u"99000:1:2>a"_q,
		u"100000:2:2>a"_q,
	};
	return FirstFailure({
		host.failure,
		ExpectTrace(endpoints, delivered),
	});
}

[[nodiscard]] QString CheckPartsRefetch() {
	return FirstFailure({
		CheckRefetchRaise(),
		CheckRefetchEndpoints(),
		CheckRefetchOwnChannel(),
		CheckRefetchAtExpiry(),
		CheckRefetchHeld(),
		CheckRefetchPrimarySlot(),
		CheckRefetchRetry(),
		CheckRefetchLowered(),
	});
}

HandoffHost::HandoffHost()
: _handoff([=](bool active) { _calls += active ? u", on"_q : u", off"_q; }) {
}

void HandoffHost::mode(Handoff::Mode value) {
	const auto name = (value == kBroadcast)
		? u"broadcast"_q
		: (value == kRtc)
		? u"rtc"_q
		: u"none"_q;
	_handoff.setMode(value);
	record(name);
}

void HandoffHost::rtc(bool ready) {
	_handoff.setRtcConnected(ready);
	record(ready ? u"ready"_q : u"not ready"_q);
}

void HandoffHost::tick() {
	_handoff.tick();
	record(u"tick"_q);
}

void HandoffHost::activate(int play) {
	_handoff.activate(play);
	record(u"activate %1"_q.arg(play));
}

void HandoffHost::end() {
	_handoff.end();
	record(u"end"_q);
}

QString HandoffHost::expect(const Trace &lines) {
	expected.insert(expected.end(), lines.begin(), lines.end());
	return ExpectTrace(trace, expected);
}

void HandoffHost::record(const QString &action) {
	const auto state = _handoff.state();
	trace.push_back(u"%1%2: play %3%4%5"_q
		.arg(action)
		.arg(base::take(_calls))
		.arg(state.play)
		.arg(state.connected ? u" connected"_q : QString())
		.arg(state.transitioning ? u" transitioning"_q : QString()));
}

void Listen(HandoffHost &host) {
	host.mode(kBroadcast);
	host.activate(1);
	host.tick();
}

[[nodiscard]] Trace Listening() {
	return {
		u"broadcast: play 1"_q,
		u"activate 1, on: play 1"_q,
		u"tick: play 1 connected"_q,
	};
}

[[nodiscard]] QString CheckHandoffListener() {
	auto host = HandoffHost();
	host.tick();
	Listen(host);
	host.tick();
	host.rtc(true);
	host.mode(kBroadcast);
	host.activate(2);
	return host.expect({
		u"tick: play 0"_q,
		u"broadcast: play 1"_q,
		u"activate 1, on: play 1"_q,
		u"tick: play 1 connected"_q,
		u"tick: play 1 connected"_q,
		u"ready: play 1 connected"_q,
		u"broadcast: play 1 connected"_q,
		u"activate 2: play 1 connected"_q,
	});
}

[[nodiscard]] QString CheckHandoffPromotion() {
	auto host = HandoffHost();
	Listen(host);
	host.mode(kNone);
	host.tick();
	host.mode(kRtc);
	host.rtc(false);
	host.rtc(true);
	host.rtc(true);
	host.tick();
	host.activate(1);
	host.expected = Listening();
	return host.expect({
		u"none: play 1 connected transitioning"_q,
		u"tick: play 1 connected transitioning"_q,
		u"rtc: play 1 connected transitioning"_q,
		u"not ready: play 1 connected transitioning"_q,
		u"ready, off: play 0 connected"_q,
		u"ready: play 0 connected"_q,
		u"tick: play 0 connected"_q,
		u"activate 1: play 0 connected"_q,
	});
}

[[nodiscard]] QString CheckHandoffRestart() {
	auto host = HandoffHost();
	Listen(host);
	host.mode(kNone);
	host.mode(kRtc);
	host.rtc(true);
	host.mode(kNone);
	host.mode(kBroadcast);
	host.activate(1);
	host.activate(2);
	host.expected = Listening();
	return host.expect({
		u"none: play 1 connected transitioning"_q,
		u"rtc: play 1 connected transitioning"_q,
		u"ready, off: play 0 connected"_q,
		u"none: play 0"_q,
		u"broadcast: play 2"_q,
		u"activate 1: play 2"_q,
		u"activate 2, on: play 2"_q,
	});
}

[[nodiscard]] QString CheckHandoffRejoinQuirk() {
	auto host = HandoffHost();
	Listen(host);
	host.mode(kNone);
	host.mode(kBroadcast);
	host.tick();
	host.rtc(true);
	host.mode(kNone);
	host.mode(kBroadcast);
	host.activate(1);
	host.rtc(false);
	host.activate(2);
	host.expected = Listening();
	return host.expect({
		u"none: play 1 connected transitioning"_q,
		u"broadcast: play 1"_q,
		u"tick: play 1 connected"_q,
		u"ready, off: play 0 connected"_q,
		u"none: play 0 connected transitioning"_q,
		u"broadcast: play 2"_q,
		u"activate 1: play 2"_q,
		u"not ready, off: play 0"_q,
		u"activate 2: play 0"_q,
	});
}

[[nodiscard]] QString CheckHandoffNoneQuirk() {
	auto host = HandoffHost();
	Listen(host);
	host.mode(kNone);
	host.rtc(true);
	host.mode(kBroadcast);
	host.activate(2);
	host.tick();
	host.mode(kNone);
	host.rtc(false);
	host.expected = Listening();
	return host.expect({
		u"none: play 1 connected transitioning"_q,
		u"ready, off: play 0"_q,
		u"broadcast: play 2"_q,
		u"activate 2, on: play 2"_q,
		u"tick: play 2 connected"_q,
		u"none: play 2 connected transitioning"_q,
		u"not ready, off: play 0"_q,
	});
}

[[nodiscard]] QString CheckHandoffRtc() {
	auto host = HandoffHost();
	host.mode(kRtc);
	host.tick();
	host.rtc(true);
	host.mode(kNone);
	host.mode(kRtc);
	host.rtc(false);
	return host.expect({
		u"rtc: play 0"_q,
		u"tick: play 0"_q,
		u"ready: play 0 connected"_q,
		u"none: play 0"_q,
		u"rtc: play 0 connected"_q,
		u"not ready: play 0"_q,
	});
}

[[nodiscard]] QString CheckHandoffTeardown() {
	auto host = HandoffHost();
	Listen(host);
	host.mode(kNone);
	host.end();
	host.rtc(true);
	host.tick();
	host.activate(1);
	host.expected = Listening();
	return host.expect({
		u"none: play 1 connected transitioning"_q,
		u"end, off: play 0"_q,
		u"ready: play 0"_q,
		u"tick: play 0"_q,
		u"activate 1: play 0"_q,
	});
}

[[nodiscard]] std::vector<Check> Checks() {
	return {
		{ "start.listener", CheckStartListener },
		{ "start.unified", CheckStartUnified },
		{ "start.no-position", CheckStartNoPosition },
		{ "fetch.limits", CheckFetchLimits },
		{ "listener.chain", CheckListenerChain },
		{ "listener.early-end", CheckListenerEarlyEnd },
		{ "listener.underrun", CheckListenerUnderrun },
		{ "stream.start-buffer", CheckStreamStartBuffer },
		{ "stream.stall-hold", CheckStreamStallHold },
		{ "stream.report-in-handoff", CheckStreamReportInHandoff },
		{ "answers.retry", CheckRetry },
		{ "answers.resync-cancels", CheckResyncCancels },
		{ "answers.inline-data", CheckInlineData },
		{ "answers.inline-video", CheckInlineVideo },
		{ "answers.inline-not-ready", CheckInlineNotReady },
		{ "answers.inline-resync", CheckInlineResync },
		{ "answers.inline-resync-unified", CheckInlineResyncUnified },
		{ "answers.inline-rejoin", CheckInlineRejoin },
		{ "answers.after-stop", CheckAfterStop },
		{ "answers.listener-resync", CheckListenerResync },
		{ "answers.stream-jump", CheckStreamJump },
		{ "answers.stream-stale-jump", CheckStreamStaleJump },
		{ "answers.rejoin", CheckRejoin },
		{ "quality.ceilings", CheckQualityCeilings },
		{ "quality.levels", CheckQualityLevels },
		{ "quality.estimates", CheckQualityEstimates },
		{ "quality.network-class", CheckQualityNetworkClass },
		{ "quality.stream-ladder", CheckQualityStreamLadder },
		{ "quality.abandon-unified", CheckQualityAbandonUnified },
		{ "quality.abandon-listener", CheckQualityAbandonListener },
		{ "parts.mapping", CheckPartsMapping },
		{ "parts.refetch", CheckPartsRefetch },
		{ "parts.discard", CheckDiscard },
		{ "parts.unified-header", CheckUnifiedHeader },
		{ "parts.unified-placement", CheckUnifiedPlacement },
		{ "handoff.listener", CheckHandoffListener },
		{ "handoff.promotion", CheckHandoffPromotion },
		{ "handoff.restart", CheckHandoffRestart },
		{ "handoff.rejoin-quirk", CheckHandoffRejoinQuirk },
		{ "handoff.none-quirk", CheckHandoffNoneQuirk },
		{ "handoff.rtc", CheckHandoffRtc },
		{ "handoff.teardown", CheckHandoffTeardown },
	};
}

} // namespace

int main() {
	return Test::NamedChecks::Run(Checks());
}
