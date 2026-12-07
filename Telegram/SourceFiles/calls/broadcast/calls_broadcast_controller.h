/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_map.h"
#include "base/weak_ptr.h"

#include <crl/crl_time.h>

#include <array>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace Calls::Broadcast {

enum class Format : uchar {
	Listener,
	Unified,
};

enum class Quality : uchar {
	Thumbnail,
	Medium,
	Full,
};

enum class NetworkClass : uchar {
	Wifi,
	Cellular,
};

struct PartRequest {
	int64 timestamp = 0;
	int32 videoChannel = 0;
	Quality quality = Quality::Thumbnail;

	friend inline bool operator==(
		const PartRequest &,
		const PartRequest &) = default;
};

struct AudioPartInfo {
	base::flat_map<std::string, int32> videoChannels;
	crl::time duration = 0;
};

struct PartAnswer {
	enum class Status : uchar {
		Data,
		NotReady,
		Resync,
		Rejoin,
	};

	QByteArray bytes;
	AudioPartInfo audio;
	float64 responseTimestamp = 0.;
	Status status = Status::NotReady;
};

struct LoadedPart {
	PartRequest request;
	QByteArray bytes;
	std::string endpoint;
};

struct Segment {
	int64 timestamp = 0;
	std::vector<LoadedPart> parts;
};

struct VideoChannel {
	std::string endpoint;
	Quality minQuality = Quality::Thumbnail;
	Quality maxQuality = Quality::Thumbnail;
};

class Controller final : public base::has_weak_ptr {
public:
	class Delegate {
	public:
		virtual ~Delegate() = default;

		[[nodiscard]] virtual crl::time broadcastNow() = 0;
		virtual void broadcastSchedule(
			crl::time delay,
			Fn<void()> callback) = 0;
		virtual void broadcastRequestLiveEdge() = 0;
		virtual void broadcastLoadPart(
			uint64 id,
			const PartRequest &request) = 0;
		virtual void broadcastCancelPart(uint64 id) = 0;
		virtual void broadcastDeliver(Segment &&segment) = 0;
		virtual void broadcastPlay(
			int64 timestamp,
			crl::time hostTime,
			crl::time offset) = 0;
		virtual void broadcastSetUnifiedPosition(int64 position) = 0;
		virtual void broadcastDiscard(
			std::vector<PartRequest> &&requests) = 0;
		virtual void broadcastRequestRejoin() = 0;

	};

	Controller(not_null<Delegate*> delegate, Format format);

	void setRequestedVideoChannels(std::vector<VideoChannel> channels);
	void setNetworkClass(NetworkClass networkClass);
	void start();
	void stop();
	void rejoined();
	void updatePlayback(int64 position, bool playing);
	void liveEdgeAnswered(int64 edge);
	void partAnswered(uint64 id, PartAnswer &&answer);

private:
	enum class Drop : uchar {
		None,
		Resync,
		Reanchor,
		Rejoin,
	};
	struct Part {
		PartRequest request;
		std::string endpoint;
		QByteArray bytes;
		uint64 loadId = 0;
		crl::time sentAt = 0;
		crl::time loadedAt = 0;
		crl::time retryAt = 0;
		int epoch = 0;
		bool sentIdle = false;
		bool loaded = false;
		bool video = false;
	};
	struct Pending {
		int64 timestamp = 0;
		std::vector<Part> parts;
		std::vector<Part> refetches;
		AudioPartInfo audio;
		crl::time completedAt = -1;
		bool corrected = false;
	};
	struct Available {
		int64 timestamp = 0;
		std::vector<Part> parts;
		std::vector<Part> refetches;
		crl::time duration = 0;
		crl::time hostTime = 0;
		crl::time offset = 0;
		bool announced = false;
	};
	struct Found {
		Pending *segment = nullptr;
		Part *part = nullptr;
	};
	struct Retired {
		std::vector<uint64> cancels;
		std::vector<PartRequest> dropped;
	};
	struct Ewma {
		float64 estimate = 0.;
		float64 weight = 0.;
	};
	struct Estimate {
		Ewma fast;
		Ewma slow;
		Ewma ttfb;
		float64 fallback = 0.;
		bool known = false;
	};

	void landAudio(Pending &segment, AudioPartInfo &&audio);
	void refreshNow();
	void changed();
	void wake(crl::time at);
	void update();
	void scheduleWake();
	void expire();
	[[nodiscard]] bool frontPlayed();
	void applyDrop();
	void dropPending();
	void cancelLoads();
	void release(Retired &&retired);
	void applyChannels();
	void raise(const std::string &endpoint, Retired &retired);
	void upgrade(
		std::vector<Part> &parts,
		std::vector<Part> &refetches,
		const std::string &endpoint,
		Retired &retired);
	void anchor();
	void requestEdgeIfDue();
	void correct();
	void replace();
	void complete();
	[[nodiscard]] std::vector<Segment> takeReady();
	void deliver(std::vector<Segment> &&segments);
	void announce();
	void play(Available &segment, crl::time hostTime, crl::time offset);
	void handOver();
	void takeJump();
	void checkAbandon();
	void abandon(Part &part, crl::time watch, Retired &retired);
	void issue();
	[[nodiscard]] Available *findBorrower();
	bool sendDue(std::vector<Part> &parts);
	void send(Part &part);
	[[nodiscard]] Pending makeSegment(int64 timestamp) const;
	void addVideo(
		Pending &segment,
		const base::flat_map<std::string, int32> &map) const;
	[[nodiscard]] Found findLoad(uint64 id);
	[[nodiscard]] bool suspended() const;
	[[nodiscard]] bool canAdmit() const;
	[[nodiscard]] int activeCount() const;
	[[nodiscard]] bool anyLoading() const;
	[[nodiscard]] bool abandonable(const Part &part) const;
	[[nodiscard]] bool abandonEligible() const;
	[[nodiscard]] bool playing(const Available &segment) const;
	[[nodiscard]] bool room() const;
	[[nodiscard]] crl::time bufferAhead() const;
	[[nodiscard]] int64 loadedUntil(int64 from) const;
	[[nodiscard]] int64 edgeNow() const;
	[[nodiscard]] int64 liveSyncPosition() const;
	[[nodiscard]] std::vector<VideoChannel> channelsIn(
		const base::flat_map<std::string, int32> &map) const;
	[[nodiscard]] std::vector<VideoChannel> channelsOf(
		const std::vector<Part> &parts) const;
	[[nodiscard]] Quality levelFor(
		const std::vector<Part> &parts,
		const std::string &endpoint) const;
	[[nodiscard]] Quality floorFor(const Part &part) const;
	[[nodiscard]] std::vector<Quality> chooseLevels(
		const std::vector<VideoChannel> &channels) const;
	[[nodiscard]] std::optional<std::vector<Quality>> choosePass(
		const std::vector<VideoChannel> &channels,
		float64 maxFetch) const;
	[[nodiscard]] bool fits(
		const std::vector<VideoChannel> &channels,
		const std::vector<Quality> &levels,
		float64 maxFetch) const;
	[[nodiscard]] float64 levelsBitrate(
		const std::vector<Quality> &levels) const;
	[[nodiscard]] float64 bitrate(int slot) const;
	void learnBitrate(const Part &part);
	void sample(const Pending &segment);
	void sampleTtfb(const Part &part, crl::time elapsed);
	[[nodiscard]] Estimate &estimate();
	[[nodiscard]] const Estimate &estimate() const;
	[[nodiscard]] float64 bandwidth() const;
	[[nodiscard]] float64 ttfb() const;
	[[nodiscard]] static bool Complete(const Pending &segment);
	[[nodiscard]] static bool Loading(const std::vector<Part> &parts);
	[[nodiscard]] static bool Started(const std::vector<Part> &parts);
	[[nodiscard]] static crl::time PlayLength(const Available &segment);
	[[nodiscard]] static crl::time PlayEnd(const Available &segment);
	[[nodiscard]] static bool HasEndpoint(
		const std::vector<Part> &parts,
		const std::string &endpoint);
	[[nodiscard]] static std::vector<Part>::iterator FindChannel(
		std::vector<Part> &parts,
		int32 channel);
	[[nodiscard]] static int Slot(const PartRequest &request);
	static void Retire(Part &part, Retired &retired);
	static void Retire(std::vector<Part> &parts, Retired &retired);
	static void Cancel(std::vector<Part> &parts, Retired &retired);
	static void Sample(
		Ewma &ewma,
		float64 halfLife,
		float64 weight,
		float64 value);
	[[nodiscard]] static float64 Value(
		const Ewma &ewma,
		float64 halfLife);

	const not_null<Delegate*> _delegate;
	const Format _format;
	std::vector<VideoChannel> _channels;
	std::optional<std::vector<VideoChannel>> _requestedChannels;
	base::flat_map<std::string, int32> _endpointChannels;
	base::flat_map<std::string, Quality> _lastLevels;
	std::deque<Pending> _pending;
	std::deque<Available> _available;
	std::array<std::vector<int64>, 4> _bitrates;
	std::array<Estimate, 2> _estimates;
	uint64 _loadId = 0;
	crl::time _now = 0;
	crl::time _edgeAt = 0;
	crl::time _edgeRequestAt = -1;
	crl::time _holdUntil = 0;
	crl::time _rejoinAt = 0;
	crl::time _wakeAt = -1;
	crl::time _abandonAt = -1;
	crl::time _completedAt = -1;
	int64 _edge = 0;
	int64 _next = -1;
	int64 _position = -1;
	int64 _deliveredEnd = -1;
	int64 _jump = -1;
	int64 _mapTimestamp = -1;
	int64 _playerPosition = 0;
	int _stallCount = 0;
	int _epoch = 0;
	NetworkClass _networkClass = NetworkClass::Wifi;
	Drop _drop = Drop::None;
	bool _updating = false;
	bool _rerun = false;
	bool _waitingEdge = false;
	bool _rejoining = false;
	bool _started = false;
	bool _stalled = false;
	bool _playerStopped = false;
	bool _stopped = false;

};

} // namespace Calls::Broadcast
