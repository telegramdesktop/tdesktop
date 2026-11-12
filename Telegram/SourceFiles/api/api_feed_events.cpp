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
constexpr auto kMaxDuration = crl::time(std::numeric_limits<int>::max());

[[nodiscard]] QString ActionString(FeedAction action) {
	switch (action) {
	case FeedAction::OpenPost: return u"open_post"_q;
	case FeedAction::HideChannel: return u"hide_channel"_q;
	case FeedAction::OpenLink: return u"open_link"_q;
	case FeedAction::OpenIv: return u"open_iv"_q;
	case FeedAction::Forward: return u"forward"_q;
	case FeedAction::OpenMedia: return u"open_media"_q;
	}
	Unexpected("Action in ActionString.");
}

[[nodiscard]] QString KindString(FeedEventKind kind) {
	switch (kind) {
	case FeedEventKind::None: return QString();
	case FeedEventKind::External: return u"external"_q;
	case FeedEventKind::InApp: return u"in_app"_q;
	case FeedEventKind::CopyLink: return u"copy_link"_q;
	case FeedEventKind::Photo: return u"photo"_q;
	case FeedEventKind::Video: return u"video"_q;
	case FeedEventKind::Gif: return u"gif"_q;
	case FeedEventKind::Voice: return u"voice"_q;
	case FeedEventKind::Round: return u"round"_q;
	case FeedEventKind::Document: return u"document"_q;
	}
	Unexpected("Kind in KindString.");
}

[[nodiscard]] MTPInputFeedEvent Serialize(
		const FeedEvent &event,
		TimeId eventTime,
		std::optional<crl::time> duration,
		uint64 randomId) {
	using Flag = MTPDinputFeedEvent::Flag;
	const auto &recommendation = event.tag.recommendation;
	const auto flags = Flag::f_event_time
		| Flag::f_random_id
		| (recommendation
			? (Flag::f_recommendation_id
				| Flag::f_recommendation_rank
				| Flag::f_recommendation_role)
			: Flag())
		| ((event.kind != FeedEventKind::None) ? Flag::f_kind : Flag())
		| (duration ? Flag::f_duration_ms : Flag());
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
		MTP_string(KindString(event.kind)), // kind
		MTP_int(duration
			? int(std::clamp(*duration, crl::time(0), kMaxDuration))
			: 0), // duration_ms
		MTP_int(eventTime), // event_time
		MTP_long(randomId)); // random_id
}

} // namespace

FeedEvents::FeedEvents(not_null<ApiWrap*> api)
: _api(&api->instance())
, _timer([=] { send(); }) {
}

void FeedEvents::add(const FeedEvent &event) {
	queue(event, base::unixtime::now(), std::nullopt);
}

void FeedEvents::addTimed(
		const FeedEvent &event,
		rpl::producer<std::optional<crl::time>> duration) {
	const auto eventTime = base::unixtime::now();
	const auto key = ++_timedCounter;
	std::move(
		duration
	) | rpl::take(1) | rpl::on_next([=](std::optional<crl::time> value) {
		queue(event, eventTime, value);
		crl::on_main(this, [=] {
			_timed.remove(key);
		});
	}, _timed[key]);
}

void FeedEvents::queue(
		const FeedEvent &event,
		TimeId eventTime,
		std::optional<crl::time> duration) {
	auto randomId = uint64();
	do {
		randomId = base::RandomValue<uint64>();
	} while (!randomId);
	_pending.push_back(Serialize(event, eventTime, duration, randomId));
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
