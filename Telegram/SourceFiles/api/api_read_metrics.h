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

// A view_id or a random_id: never 0.
[[nodiscard]] uint64 NewRandomId();

enum class EventSurface : uchar {
	Channel,
	Discussion,
	Feed,
	Search,
	Chat,
	Saved,
};

enum class RecommendationRole : uchar {
	Preview,
	Opened,
	Neighbour,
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

private:
	void send();

	MTP::Sender _api;
	base::flat_map<
		not_null<PeerData*>,
		std::vector<FinalizedReadMetric>> _pending;
	base::flat_map<not_null<PeerData*>, mtpRequestId> _requests;
	base::Timer _timer;

};

} // namespace Api
