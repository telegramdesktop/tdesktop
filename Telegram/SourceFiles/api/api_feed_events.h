/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_read_metrics.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "base/weak_ptr.h"
#include "mtproto/sender.h"

class ApiWrap;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Api {

enum class FeedAction : uchar {
	OpenPost,
	HideChannel,
	OpenLink,
	OpenIv,
	Forward,
	OpenMedia,
	ListView,
	OpenChannel,
	LikePost, // Sent alone as feed.likePost.
	HidePost, // Sent alone as feed.dislikePost.
};

enum class FeedEventKind : uchar {
	None,
	External,
	InApp,
	CopyLink,
	Photo,
	Video,
	Gif,
	Voice,
	Round,
	Document,
};

struct FeedEvent {
	not_null<PeerData*> peer;
	MsgId msgId = 0;
	FeedAction action = FeedAction::OpenPost;
	FeedEventKind kind = FeedEventKind::None;
	ReadMetricTag tag;
};

class FeedEvents final : public base::has_weak_ptr {
public:
	explicit FeedEvents(not_null<ApiWrap*> api);
	~FeedEvents();

	// A list_view goes once per post and session.
	void add(
		const FeedEvent &event,
		TimeId eventTime = base::unixtime::now(),
		std::optional<crl::time> duration = std::nullopt);
	void addTimed(
		const FeedEvent &event,
		rpl::producer<std::optional<crl::time>> duration);

	// Kept on disk and sent at the next start, unless released or dropped.
	[[nodiscard]] uint64 hold(const FeedEvent &event);
	void release(uint64 id);
	void drop(uint64 id);

	[[nodiscard]] bool isQuitPrevent();

private:
	uint64 hold(const FeedEvent &event, TimeId eventTime);
	[[nodiscard]] bool repeated(const FeedEvent &event);
	void push(MTPInputFeedEvent &&event);
	void sendRating(const MTPInputFeedEvent &event);
	bool prune();
	void send();
	void resend();
	void refused(const MTP::Error &error);
	void finish(int sent);
	void checkQuit();
	void save();
	void writeOutbox();
	void saveHeld();

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	QVector<MTPInputFeedEvent> _pending;
	QVector<MTPInputFeedEvent> _ratings; // Sent alone, at once.
	base::flat_map<FullMsgId, mtpRequestId> _lastRatings;
	int _sending = 0;
	int _limit = 0;
	int _retries = 0;
	uint64 _refusedId = 0;
	int _refusals = 0;
	mtpRequestId _requestId = 0;
	bool _saveQueued = false;
	base::Timer _timer;
	base::Timer _ageTimer;
	crl::time _floodUntil = 0;
	std::tuple<FullMsgId, FeedAction, FeedEventKind> _lastKey;
	crl::time _lastTime = 0;
	base::flat_map<uint64, MTPInputFeedEvent> _held;
	base::flat_set<FullMsgId> _listViews;
	base::flat_map<uint64, rpl::lifetime> _timed;

};

} // namespace Api
