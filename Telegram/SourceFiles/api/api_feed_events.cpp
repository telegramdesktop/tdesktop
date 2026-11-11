/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_feed_events.h"

#include "base/random.h"
#include "base/unixtime.h"
#include "data/data_peer.h"
#include "apiwrap.h"

namespace Api {
namespace {

constexpr auto kSendTimeout = crl::time(5000);
constexpr auto kMaxPerRequest = 100;

[[nodiscard]] QString ActionString(FeedAction action) {
	switch (action) {
	case FeedAction::OpenPost: return u"open_post"_q;
	case FeedAction::HideChannel: return u"hide_channel"_q;
	}
	Unexpected("Action in ActionString.");
}

[[nodiscard]] MTPInputFeedEvent Serialize(
		const FeedEvent &event,
		TimeId eventTime,
		uint64 randomId) {
	using Flag = MTPDinputFeedEvent::Flag;
	const auto &recommendation = event.tag.recommendation;
	const auto flags = Flag::f_event_time
		| Flag::f_random_id
		| (recommendation
			? (Flag::f_recommendation_id
				| Flag::f_recommendation_rank
				| Flag::f_recommendation_role)
			: Flag());
	return MTP_inputFeedEvent(
		event.peer->input(),
		MTP_int(event.msgId.bare),
		MTP_string(ActionString(event.action)),
		MTP_string(EventSurfaceString(event.tag.surface)),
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
		MTP_string(), // kind
		MTP_int(0), // duration_ms
		MTP_int(eventTime), // event_time
		MTP_long(randomId)); // random_id
}

} // namespace

FeedEvents::FeedEvents(not_null<ApiWrap*> api)
: _api(&api->instance())
, _timer([=] { send(); }) {
}

void FeedEvents::add(const FeedEvent &event) {
	auto randomId = uint64();
	do {
		randomId = base::RandomValue<uint64>();
	} while (!randomId);
	_pending.push_back(Serialize(event, base::unixtime::now(), randomId));
	if (!_requestId && !_timer.isActive()) {
		_timer.callOnce(kSendTimeout);
	}
}

void FeedEvents::send() {
	if (_requestId || _pending.isEmpty()) {
		return;
	}
	const auto count = std::min(int(_pending.size()), kMaxPerRequest);
	auto events = _pending.mid(0, count);
	_pending.remove(0, count);
	_requestId = _api.request(MTPmessages_ReportFeedEvents(
		MTP_vector<MTPInputFeedEvent>(std::move(events))
	)).done([=] {
		finish();
	}).fail([=] {
		finish();
	}).send();
}

void FeedEvents::finish() {
	_requestId = 0;
	if (!_pending.isEmpty()) {
		_timer.callOnce(kSendTimeout);
	}
}

} // namespace Api
