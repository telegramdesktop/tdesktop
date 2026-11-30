/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_feed_events.h"

#include "api/api_news_feed.h"
#include "base/timer_rpl.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_peer.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "apiwrap.h"

#include <QtWidgets/QApplication>

namespace Api {
namespace {

constexpr auto kSendTimeout = crl::time(5000);
constexpr auto kOutboxPref = "feed_events_outbox"_cs;
constexpr auto kHeldPref = "feed_events_held"_cs;
constexpr auto kMaxPerRequest = 100;
constexpr auto kRetryDelay = crl::time(2000);
constexpr auto kMaxRetryShift = 7;
constexpr auto kMaxRefusals = 3;
constexpr auto kMaxHold = crl::time(kMaxEventAge) * 1000;
constexpr auto kMaxDuration = crl::time(std::numeric_limits<int>::max());
constexpr auto kMaxListViews = 10000;

[[nodiscard]] QString ActionString(FeedAction action) {
	switch (action) {
	case FeedAction::OpenPost: return u"open_post"_q;
	case FeedAction::HideChannel: return u"hide_channel"_q;
	case FeedAction::OpenLink: return u"open_link"_q;
	case FeedAction::OpenIv: return u"open_iv"_q;
	case FeedAction::Forward: return u"forward"_q;
	case FeedAction::OpenMedia: return u"open_media"_q;
	case FeedAction::ListView: return u"list_view"_q;
	case FeedAction::OpenChannel: return u"open_channel"_q;
	case FeedAction::LikePost: return u"like_post"_q;
	case FeedAction::HidePost: return u"hide_post"_q;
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
		| ((recommendation && recommendation->id)
			? (Flag::f_recommendation_id | Flag::f_recommendation_rank)
			: Flag())
		| (recommendation ? Flag::f_recommendation_role : Flag())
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

[[nodiscard]] bool IsRating(const MTPInputFeedEvent &event) {
	const auto action = qs(event.data().vaction());
	return (action == u"like_post"_q) || (action == u"hide_post"_q);
}

[[nodiscard]] FullMsgId RatedPost(const MTPDinputFeedEvent &data) {
	const auto peer = data.vpeer().match([](const MTPDinputPeerChannel &data) {
		return peerFromChannel(data.vchannel_id());
	}, [](const auto &) {
		return PeerId();
	});
	return FullMsgId(peer, data.vmsg_id().v);
}

[[nodiscard]] QVector<MTPInputFeedEvent> ReadEvents(const QByteArray &saved) {
	auto from = reinterpret_cast<const mtpPrime*>(saved.constData());
	const auto till = from + saved.size() / sizeof(mtpPrime);
	auto events = MTPvector<MTPInputFeedEvent>(); // Bare, as WriteEvents.
	return (from != till && events.read(from, till))
		? events.v
		: QVector<MTPInputFeedEvent>();
}

[[nodiscard]] QByteArray WriteEvents(const QVector<MTPInputFeedEvent> &events) {
	auto buffer = mtpBuffer();
	MTP_vector<MTPInputFeedEvent>(events).write(buffer);
	return QByteArray(
		reinterpret_cast<const char*>(buffer.constData()),
		buffer.size() * sizeof(mtpPrime));
}

// An empty list leaves no key in the prefs.
void WriteOrClear(
		Storage::Account &local,
		std::string_view key,
		const QVector<MTPInputFeedEvent> &events) {
	if (events.isEmpty()) {
		local.clearPref(key);
	} else {
		local.writePref<QByteArray>(key, WriteEvents(events));
	}
}

} // namespace

FeedEvents::FeedEvents(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance())
, _limit(kMaxPerRequest)
, _timer([=] { send(); })
, _ageTimer([=] { resend(); }) {
	auto &local = _session->local();
	auto events = ReadEvents(local.readPref<QByteArray>(kOutboxPref));
	const auto held = ReadEvents(local.readPref<QByteArray>(kHeldPref));
	events.append(held);

	// A rating an hour old is not replayed: its call carries no time, and
	// the post may have been rated again since, on another device.
	const auto oldest = base::unixtime::now() - kMaxEventAge;
	auto aged = false;
	for (auto &event : events) {
		if (!IsRating(event)) {
			_pending.push_back(std::move(event));
		} else if (EventEnd(event) > oldest) {
			_ratings.push_back(std::move(event));
		} else {
			aged = true;
		}
	}
	if (!held.isEmpty() || aged) {
		save();
		saveHeld();
	}
	if (!_pending.isEmpty()) {
		_timer.callOnce(kSendTimeout);
	}
	crl::on_main(this, [=, ratings = _ratings] {
		for (const auto &rating : ratings) {
			sendRating(rating);
		}
	});
}

FeedEvents::~FeedEvents() {
	writeOutbox();
}

void FeedEvents::add(
		const FeedEvent &event,
		TimeId eventTime,
		std::optional<crl::time> duration) {
	if (event.action == FeedAction::ListView) {
		if (_listViews.size() >= kMaxListViews) {
			_listViews.clear();
		}
		if (!_listViews.emplace(event.peer->id, event.msgId).second) {
			return;
		}
	} else if (repeated(event)) {
		return;
	}
	push(Serialize(event, eventTime, duration, NewRandomId()));
}

void FeedEvents::addTimed(
		const FeedEvent &event,
		rpl::producer<std::optional<crl::time>> duration) {
	if (repeated(event)) {
		return;
	}
	const auto eventTime = base::unixtime::now();
	const auto id = hold(event, eventTime);
	rpl::merge(
		std::move(duration),
		base::timer_once(kMaxHold) | rpl::map_to(
			std::optional<crl::time>(kMaxHold))
	) | rpl::take(1) | rpl::on_next([=](std::optional<crl::time> value) {
		drop(id);
		push(Serialize(event, eventTime, value, id));
		crl::on_main(this, [=] {
			_timed.remove(id);
		});
	}, _timed[id]);
}

uint64 FeedEvents::hold(const FeedEvent &event) {
	return hold(event, base::unixtime::now());
}

uint64 FeedEvents::hold(const FeedEvent &event, TimeId eventTime) {
	const auto id = NewRandomId();
	_held.emplace(id, Serialize(event, eventTime, std::nullopt, id));
	saveHeld();
	return id;
}

void FeedEvents::release(uint64 id) {
	if (auto event = _held.take(id)) {
		saveHeld();
		push(std::move(*event));
	}
}

void FeedEvents::drop(uint64 id) {
	if (_held.remove(id)) {
		saveHeld();
	}
}

// A double click activates twice: its second event is not reported.
bool FeedEvents::repeated(const FeedEvent &event) {
	const auto now = crl::now();
	const auto key = std::tuple(
		FullMsgId(event.peer->id, event.msgId),
		event.action,
		event.kind);
	const auto result = (key == _lastKey)
		&& (now - _lastTime < QApplication::doubleClickInterval());
	_lastKey = key;
	_lastTime = now;
	return result;
}

void FeedEvents::push(MTPInputFeedEvent &&event) {
	if (IsRating(event)) {
		_ratings.push_back(event);
		sendRating(event);
	} else {
		_pending.push_back(std::move(event));
		if (!_requestId && !_timer.isActive()) {
			_timer.callOnce(kSendTimeout);
		}
	}
	save();
}

// A rating goes at once, after the post's previous one (a parked Undo must
// not let it overtake a newer rating), and stays in the outbox until answered.
void FeedEvents::sendRating(const MTPInputFeedEvent &event) {
	const auto &data = event.data();
	const auto randomId = data.vrandom_id()->v;
	const auto post = RatedPost(data);
	const auto answered = [=] {
		_ratings.removeIf([&](const MTPInputFeedEvent &event) {
			return (event.data().vrandom_id()->v == randomId);
		});
		if (ranges::none_of(_ratings, [&](const MTPInputFeedEvent &event) {
			return (RatedPost(event.data()) == post);
		})) {
			_lastRatings.remove(post);
		}
		save();
		checkQuit();
	};
	const auto fail = [=](const MTP::Error &error) {
		CloseNewsOnError(_session, error);
		answered();
	};
	auto &last = _lastRatings[post];
	last = (qs(data.vaction()) == u"like_post"_q)
		? _api.request(MTPfeed_LikePost(
			data.vpeer(),
			data.vmsg_id()
		)).done(answered).fail(fail).afterRequest(last).send()
		: _api.request(MTPfeed_DislikePost(
			data.vpeer(),
			data.vmsg_id()
		)).done(answered).fail(fail).afterRequest(last).send();
}

// Events an hour old are dropped, but the ones in flight.
bool FeedEvents::prune() {
	const auto oldest = base::unixtime::now() - kMaxEventAge;
	const auto from = _pending.begin() + _sending;
	const auto till = std::remove_if(from, _pending.end(), [&](
			const MTPInputFeedEvent &event) {
		return EventEnd(event) <= oldest;
	});
	const auto result = (till != _pending.end());
	_pending.erase(till, _pending.end());
	return result;
}

void FeedEvents::send() {
	if (_requestId) {
		return;
	} else if (prune()) {
		save();
	}
	if (_pending.isEmpty()) {
		return;
	} else if (const auto wait = _floodUntil - crl::now(); wait > 0) {
		_timer.callOnce(std::min(wait, kMaxWait)); // Sent after the wait.
		return;
	}
	const auto done = [=] {
		_limit = kMaxPerRequest;
		finish(base::take(_sending));
	};
	const auto fail = [=](const MTP::Error &error) {
		refused(error);
	};
	_sending = std::min(int(_pending.size()), _limit);
	const auto events = _pending.mid(0, _sending);
	_requestId = _api.request(
		MTPmessages_ReportFeedEvents(MTP_vector<MTPInputFeedEvent>(events))
	).done(done).fail(fail).handleFloodErrors().send();

	// A call MTP still holds (offline) is rebuilt once its oldest event ages.
	auto end = std::numeric_limits<TimeId>::max();
	for (const auto &event : events) {
		end = std::min(end, EventEnd(event));
	}
	// A clock set back makes an event look new: an hour at most.
	const auto now = base::unixtime::now();
	const auto delay = std::min(end + kMaxEventAge - now, kMaxEventAge);
	_ageTimer.callOnce(delay * crl::time(1000));
}

void FeedEvents::resend() {
	_api.request(base::take(_requestId)).cancel();
	_sending = 0;
	send();
}

void FeedEvents::refused(const MTP::Error &error) {
	const auto sent = base::take(_sending);
	if (MTP::IsFloodError(error)) {
		// Waited here, not by MTP: a call rebuilt as its events age waits too.
		_requestId = 0;
		_ageTimer.cancel();
		_floodUntil = FloodUntil(error);
		_timer.callOnce(std::clamp(_floodUntil - crl::now(), crl::time(0), kMaxWait));
		checkQuit();
		return;
	} else if (error.type() == u"ACCESS_DENIED"_q) {
		finish(sent);
		return;
	} else if (sent > 1) {
		_limit = sent / 2;
		resend(); // The half at once: a refusal is no load to wait out.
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
	return _requestId || !_ratings.isEmpty();
}

void FeedEvents::checkQuit() {
	if (Core::Quitting() && !_requestId && _ratings.isEmpty()) {
		Core::App().quitPreventFinished();
	}
}

void FeedEvents::finish(int sent) {
	_requestId = 0;
	_ageTimer.cancel();
	_pending.remove(0, sent);
	save();
	if (Core::Quitting()) {
		if (sent) {
			send();
		}
		checkQuit();
	} else if (!sent) {
		_timer.callOnce(kRetryDelay << std::min(_retries++, kMaxRetryShift));
	} else {
		_retries = 0;
		if (!_pending.isEmpty()) {
			_timer.callOnce(kSendTimeout);
		}
	}
}

// One write of the outbox per event loop pass, however many events it got.
void FeedEvents::save() {
	if (!std::exchange(_saveQueued, true)) {
		crl::on_main(this, [=] { writeOutbox(); });
	}
}

void FeedEvents::writeOutbox() {
	if (base::take(_saveQueued)) {
		prune();
		WriteOrClear(_session->local(), kOutboxPref, _pending + _ratings);
	}
}

void FeedEvents::saveHeld() {
	auto events = QVector<MTPInputFeedEvent>();
	events.reserve(_held.size());
	for (const auto &[randomId, event] : _held) {
		events.push_back(event);
	}
	WriteOrClear(_session->local(), kHeldPref, events);
}

} // namespace Api
