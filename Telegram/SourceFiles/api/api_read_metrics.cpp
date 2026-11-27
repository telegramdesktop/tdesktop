/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_read_metrics.h"

#include "apiwrap.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_peer.h"

namespace Api {
namespace {

constexpr auto kSendTimeout = crl::time(5000);

// The server refuses a call over its flood limit whole: at most 100 reads a
// call, the rest wait for the next one.
constexpr auto kMaxPerRequest = 100;

} // namespace

uint64 NewRandomId() {
	auto result = uint64();
	do {
		result = base::RandomValue<uint64>();
	} while (!result);
	return result;
}

crl::time FloodUntil(const MTP::Error &error) {
	const auto &type = error.type();
	const auto seconds = type.mid(type.lastIndexOf('_') + 1).toInt();
	return crl::now() + seconds * crl::time(1000);
}

QString EventSurfaceString(EventSurface surface) {
	switch (surface) {
	case EventSurface::Channel: return u"channel"_q;
	case EventSurface::Discussion: return u"discussion"_q;
	case EventSurface::Feed: return u"feed"_q;
	case EventSurface::Search: return u"search"_q;
	case EventSurface::Chat: return u"chat"_q;
	case EventSurface::Saved: return u"saved"_q;
	case EventSurface::Added: return u"added"_q;
	case EventSurface::ChatList: return u"chat_list"_q;
	case EventSurface::ChannelRec: return u"channel_rec"_q;
	case EventSurface::Bot: return u"bot"_q;
	case EventSurface::Group: return u"group"_q;
	}
	Unexpected("Surface in EventSurfaceString.");
}

QString RecommendationRoleString(RecommendationRole role) {
	switch (role) {
	case RecommendationRole::Preview: return u"preview"_q;
	case RecommendationRole::Opened: return u"opened"_q;
	case RecommendationRole::Neighbour: return u"neighbour"_q;
	case RecommendationRole::Card: return u"card"_q;
	}
	Unexpected("Role in RecommendationRoleString.");
}

ReadMetrics::ReadMetrics(not_null<ApiWrap*> api)
: _api(&api->instance())
, _timer([=] { send(); })
, _ageTimer([=] { dropAged(); }) {
}

void ReadMetrics::add(
		not_null<PeerData*> peer,
		FinalizedReadMetric metric) {
	_pending[peer].push_back(metric);
	if (!_timer.isActive()) {
		_timer.callOnce(kSendTimeout);
	}
}

rpl::producer<> ReadMetrics::flushRequests() const {
	return _flushRequests.events();
}

bool ReadMetrics::isQuitPrevent() {
	_flushRequests.fire({});
	send();
	return !_requests.empty();
}

void ReadMetrics::send() {
	prune();
	if (const auto wait = _floodUntil - crl::now(); wait > 0) {
		_timer.callOnce(std::min(wait, kMaxWait)); // Sent after the wait.
		return;
	}
	for (auto i = _pending.begin(); i != _pending.end();) {
		if (_requests.contains(i->first)) {
			++i;
			continue;
		}

		auto &list = i->second;
		auto metrics = QVector<MTPInputMessageReadMetric>();
		metrics.reserve(std::min(int(list.size()), kMaxPerRequest));
		auto batch = std::vector<FinalizedReadMetric>();
		auto first = std::numeric_limits<TimeId>::max();
		auto taken = list.begin();
		for (; taken != list.end() && metrics.size() < kMaxPerRequest; ++taken) {
			const auto &m = *taken;
			first = std::min(first, m.eventTime);
			batch.push_back(m);
			using Flag = MTPDinputMessageReadMetric::Flag;
			const auto &recommendation = m.tag.recommendation;
			const auto flags = Flag::f_surface
				| ((recommendation && recommendation->id)
					? (Flag::f_recommendation_id
						| Flag::f_recommendation_rank)
					: Flag())
				| (recommendation ? Flag::f_recommendation_role : Flag())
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
		list.erase(list.begin(), taken);
		const auto peer = i->first;
		i = list.empty() ? _pending.erase(i) : std::next(i);
		const auto requestId = _api.request(MTPmessages_ReportReadMetrics(
			peer->input(),
			MTP_vector<MTPInputMessageReadMetric>(std::move(metrics))
		)).done([=](const MTPBool &) {
			finish(peer);
		}).fail([=](const MTP::Error &error) {
			// The server wrote nothing on a flood error: the reads go again
			// after the wait, ahead of the ones queued since. Any other
			// error drops them (a read is sent at most once), and so does
			// any error at quit.
			if (!MTP::IsFloodError(error) || Core::Quitting()) {
				finish(peer);
				return;
			}
			_requests.erase(peer);
			auto &list = _pending[peer];
			list.insert(list.begin(), batch.begin(), batch.end());
			_floodUntil = std::max(_floodUntil, FloodUntil(error));
			_timer.callOnce(std::clamp(_floodUntil - crl::now(), crl::time(0), kMaxWait));
		}).handleAllErrors().send();

		_requests.emplace(peer, Request{ requestId, first + kMaxEventAge });
	}
	dropAged();
}

// Reads an hour old are dropped, the ones a flood wait holds too.
void ReadMetrics::prune() {
	const auto oldest = base::unixtime::now() - kMaxEventAge;
	for (auto i = _pending.begin(); i != _pending.end();) {
		auto &list = i->second;
		std::erase_if(list, [&](const FinalizedReadMetric &m) {
			return (m.eventTime <= oldest);
		});
		i = list.empty() ? _pending.erase(i) : std::next(i);
	}
}

void ReadMetrics::finish(not_null<PeerData*> peer) {
	_requests.erase(peer);
	finished();
}

void ReadMetrics::finished() {
	if (Core::Quitting()) {
		send();
		if (_requests.empty()) {
			Core::App().quitPreventFinished();
		}
	} else if (!_pending.empty() && !_timer.isActive()) {
		_timer.callOnce(kSendTimeout);
	}
}

// A call MTP still holds (offline) is dropped once its oldest read ages:
// reads are sent at most once. One timer, for the next call to age.
void ReadMetrics::dropAged() {
	const auto now = base::unixtime::now();
	auto next = std::numeric_limits<TimeId>::max();
	auto dropped = false;
	for (auto i = _requests.begin(); i != _requests.end();) {
		if (i->second.expires <= now) {
			_api.request(i->second.id).cancel();
			i = _requests.erase(i);
			dropped = true;
		} else {
			next = std::min(next, i->second.expires);
			++i;
		}
	}
	if (next != std::numeric_limits<TimeId>::max()) {
		// A clock set back makes a read look new: an hour at most.
		const auto delay = std::min(next - now, kMaxEventAge);
		_ageTimer.callOnce(delay * crl::time(1000));
	}
	if (dropped) {
		finished(); // Once for them all: at quit it sends, and that ages none.
	}
}

} // namespace Api
