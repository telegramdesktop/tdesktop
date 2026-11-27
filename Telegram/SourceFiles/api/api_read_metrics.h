/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "mtproto/sender.h"

class ApiWrap;
class PeerData;

namespace Api {

// The server drops an event older than this.
inline constexpr auto kMaxEventAge = TimeId(3600);

// A view_id or a random_id: never 0.
[[nodiscard]] uint64 NewRandomId();

// A FLOOD_WAIT_X or FLOOD_PREMIUM_WAIT_X: when the call may go again.
[[nodiscard]] crl::time FloodUntil(const MTP::Error &error);

// A longer wait is waited in parts: base::Timer takes an int.
inline constexpr auto kMaxWait = crl::time(3600 * 1000);

enum class EventSurface : uchar {
	Channel,
	Discussion,
	Feed,
	Search,
	Chat,
	Saved,
	Added,
	ChatList,
	ChannelRec,
	Bot,
	Group,
};

enum class RecommendationRole : uchar {
	Preview,
	Opened,
	Neighbour,
	Card,
};

struct Recommendation {
	uint64 id = 0;
	int rank = 0;
	RecommendationRole role = RecommendationRole::Preview;

	friend inline bool operator==(
		const Recommendation&,
		const Recommendation&) = default;
};

struct ReadMetricTag {
	std::optional<Recommendation> recommendation;
	EventSurface surface = EventSurface::Chat;

	friend inline bool operator==(
		const ReadMetricTag&,
		const ReadMetricTag&) = default;
};

[[nodiscard]] QString EventSurfaceString(EventSurface surface);
[[nodiscard]] QString RecommendationRoleString(RecommendationRole role);

struct FinalizedReadMetric {
	MsgId msgId = 0;
	uint64 viewId = 0;
	int timeInViewMs = 0;
	int activeTimeInViewMs = 0;
	int heightToViewportRatioPermille = 0;
	int seenRangeRatioPermille = 0;
	ReadMetricTag tag;
	TimeId eventTime = 0;
};

class ReadMetrics final {
public:
	explicit ReadMetrics(not_null<ApiWrap*> api);

	void add(not_null<PeerData*> peer, FinalizedReadMetric metric);

	// The trackers end their open reads on it, before the quit.
	[[nodiscard]] rpl::producer<> flushRequests() const;
	[[nodiscard]] bool isQuitPrevent();
	void send();

private:
	struct Request {
		mtpRequestId id = 0;
		TimeId expires = 0;
	};

	void prune();
	void finish(not_null<PeerData*> peer);
	void finished();
	void dropAged();

	MTP::Sender _api;
	rpl::event_stream<> _flushRequests;
	base::flat_map<
		not_null<PeerData*>,
		std::vector<FinalizedReadMetric>> _pending;
	base::flat_map<not_null<PeerData*>, Request> _requests;
	base::Timer _timer;
	base::Timer _ageTimer;
	crl::time _floodUntil = 0;

};

} // namespace Api
