/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_feed_events.h"

#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_peer.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "apiwrap.h"

namespace Api {
namespace {

constexpr auto kSendTimeout = crl::time(1000);
constexpr auto kOutboxPref = "feed_events_outbox"_cs;
constexpr auto kMaxPerRequest = 100;
constexpr auto kRetryDelay = crl::time(2000);
constexpr auto kMaxRetryShift = 7;
constexpr auto kMaxRefusals = 3;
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

[[nodiscard]] TimeId EventEnd(const MTPInputFeedEvent &event) {
	const auto &data = event.data();
	const auto duration = data.vduration_ms();
	return data.vevent_time()->v + (duration ? (duration->v / 1000) : 0);
}

} // namespace

FeedEvents::FeedEvents(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance())
, _limit(kMaxPerRequest)
, _timer([=] { send(); }) {
	const auto saved = _session->local().readPref<QByteArray>(kOutboxPref);
	auto from = reinterpret_cast<const mtpPrime*>(saved.constData());
	const auto till = from + saved.size() / sizeof(mtpPrime);
	auto events = MTPVector<MTPInputFeedEvent>();
	if (from != till && events.read(from, till)) {
		_pending = events.v;
		_timer.callOnce(kSendTimeout);
	}
}

void FeedEvents::add(
		const FeedEvent &event,
		TimeId eventTime,
		std::optional<crl::time> duration) {
	_pending.push_back(Serialize(event, eventTime, duration, NewRandomId()));
	save();
	if (!_requestId && !_timer.isActive()) {
		_timer.callOnce(kSendTimeout);
	}
}

void FeedEvents::addTimed(
		const FeedEvent &event,
		rpl::producer<std::optional<crl::time>> duration) {
	const auto eventTime = base::unixtime::now();
	const auto key = ++_timedCounter;
	std::move(
		duration
	) | rpl::take(1) | rpl::on_next([=](std::optional<crl::time> value) {
		add(event, eventTime, value);
		crl::on_main(this, [=] {
			_timed.remove(key);
		});
	}, _timed[key]);
}

void FeedEvents::send() {
	if (_requestId) {
		return;
	}
	const auto oldest = base::unixtime::now() - kMaxEventAge;
	if (_pending.removeIf([&](const MTPInputFeedEvent &event) {
		return EventEnd(event) <= oldest;
	})) {
		save();
	}
	if (_pending.isEmpty()) {
		return;
	}
	_sending = std::min(int(_pending.size()), _limit);
	const auto events = _pending.mid(0, _sending);
	const auto requestId = _requestId = _api.request(
		MTPmessages_ReportFeedEvents(MTP_vector<MTPInputFeedEvent>(events))
	).done([=] {
		_limit = kMaxPerRequest;
		finish(base::take(_sending));
	}).fail([=](const MTP::Error &error) {
		refused(error);
	}).send();

	// A call MTP still holds (offline) is rebuilt once its oldest event ages.
	auto end = std::numeric_limits<TimeId>::max();
	for (const auto &event : events) {
		end = std::min(end, EventEnd(event));
	}
	const auto delay = (end + kMaxEventAge - base::unixtime::now()) * crl::time(1000);
	base::call_delayed(delay, this, [=] {
		if (_requestId == requestId) {
			_api.request(base::take(_requestId)).cancel();
			_sending = 0;
			send();
		}
	});
}

void FeedEvents::refused(const MTP::Error &error) {
	const auto sent = base::take(_sending);
	if (error.type() == u"ACCESS_DENIED"_q) {
		finish(sent);
		return;
	} else if (sent > 1) {
		_limit = sent / 2;
		finish(0);
		return;
	}
	const auto randomId = _pending.front().data().vrandom_id()->v;
	if (std::exchange(_refusedId, randomId) != randomId) {
		_refusals = 0;
	}
	finish((++_refusals < kMaxRefusals) ? 0 : 1);
}

bool FeedEvents::isQuitPrevent() {
	_timer.cancel();
	send();
	return _requestId != 0;
}

void FeedEvents::finish(int sent) {
	_requestId = 0;
	_pending.remove(0, sent);
	save();
	if (Core::Quitting()) {
		if (sent) {
			send();
		}
		if (!_requestId) {
			Core::App().quitPreventFinished();
		}
	} else if (!sent) {
		_timer.callOnce(kRetryDelay << std::min(_retries++, kMaxRetryShift));
	} else {
		_retries = 0;
		if (!_pending.isEmpty()) {
			_timer.callOnce(kSendTimeout);
		}
	}
}

void FeedEvents::save() {
	auto buffer = mtpBuffer();
	MTP_vector<MTPInputFeedEvent>(_pending).write(buffer);
	_session->local().writePref<QByteArray>(
		kOutboxPref,
		QByteArray(
			reinterpret_cast<const char*>(buffer.constData()),
			buffer.size() * sizeof(mtpPrime)));
}

} // namespace Api
