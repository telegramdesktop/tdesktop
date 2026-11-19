/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_read_metrics.h"

#include "apiwrap.h"
#include "base/random.h"
#include "data/data_peer.h"

namespace Api {
namespace {

constexpr auto kSendTimeout = crl::time(5000);

} // namespace

uint64 NewRandomId() {
	auto result = uint64();
	do {
		result = base::RandomValue<uint64>();
	} while (!result);
	return result;
}

QString EventSurfaceString(EventSurface surface) {
	switch (surface) {
	case EventSurface::Channel: return u"channel"_q;
	case EventSurface::Discussion: return u"discussion"_q;
	case EventSurface::Feed: return u"feed"_q;
	case EventSurface::Search: return u"search"_q;
	case EventSurface::Chat: return u"chat"_q;
	case EventSurface::Saved: return u"saved"_q;
	}
	Unexpected("Surface in EventSurfaceString.");
}

QString RecommendationRoleString(RecommendationRole role) {
	switch (role) {
	case RecommendationRole::Preview: return u"preview"_q;
	case RecommendationRole::Opened: return u"opened"_q;
	case RecommendationRole::Neighbour: return u"neighbour"_q;
	}
	Unexpected("Role in RecommendationRoleString.");
}

ReadMetrics::ReadMetrics(not_null<ApiWrap*> api)
: _api(&api->instance())
, _timer([=] { send(); }) {
}

void ReadMetrics::add(
		not_null<PeerData*> peer,
		FinalizedReadMetric metric) {
	_pending[peer].push_back(metric);
	if (!_timer.isActive()) {
		_timer.callOnce(kSendTimeout);
	}
}

void ReadMetrics::send() {
	for (auto i = _pending.begin(); i != _pending.end();) {
		if (_requests.contains(i->first)) {
			++i;
			continue;
		}

		auto metrics = QVector<MTPInputMessageReadMetric>();
		metrics.reserve(i->second.size());
		for (const auto &m : i->second) {
			using Flag = MTPDinputMessageReadMetric::Flag;
			const auto &recommendation = m.tag.recommendation;
			const auto flags = Flag::f_surface
				| (recommendation
					? (Flag::f_recommendation_id
						| Flag::f_recommendation_rank
						| Flag::f_recommendation_role)
					: Flag())
				| (m.eventTime ? Flag::f_event_time : Flag());
			metrics.push_back(MTP_inputMessageReadMetric(
				MTP_int(m.msgId.bare),
				MTP_long(m.viewId),
				MTP_int(m.timeInViewMs),
				MTP_int(m.activeTimeInViewMs),
				MTP_int(m.heightToViewportRatioPermille),
				MTP_int(m.seenRangeRatioPermille),
				MTP_flags(flags),
				MTP_long(recommendation
					? recommendation->id
					: 0), // recommendation_id
				MTP_int(recommendation
					? recommendation->rank
					: 0), // recommendation_rank
				MTP_string(recommendation
					? RecommendationRoleString(recommendation->role)
					: QString()), // recommendation_role
				MTP_string(EventSurfaceString(m.tag.surface)), // surface
				MTP_int(m.eventTime))); // event_time
		}
		const auto peer = i->first;
		const auto finish = [=] {
			_requests.erase(peer);
			if (!_pending.empty() && !_timer.isActive()) {
				_timer.callOnce(kSendTimeout);
			}
		};
		const auto requestId = _api.request(MTPmessages_ReportReadMetrics(
			peer->input(),
			MTP_vector<MTPInputMessageReadMetric>(std::move(metrics))
		)).done([=](const MTPBool &) {
			finish();
		}).fail([=](const MTP::Error &) {
			finish();
		}).send();

		_requests.emplace(peer, requestId);
		i = _pending.erase(i);
	}
}

} // namespace Api
