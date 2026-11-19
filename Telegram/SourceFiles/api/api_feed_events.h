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

	void add(
		const FeedEvent &event,
		TimeId eventTime = base::unixtime::now(),
		std::optional<crl::time> duration = std::nullopt);
	void addTimed(
		const FeedEvent &event,
		rpl::producer<std::optional<crl::time>> duration);

	[[nodiscard]] bool isQuitPrevent();

private:
	void send();
	void refused(const MTP::Error &error);
	void finish(int sent);
	void save();

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	QVector<MTPInputFeedEvent> _pending;
	int _sending = 0;
	int _limit = 0;
	int _retries = 0;
	uint64 _refusedId = 0;
	int _refusals = 0;
	mtpRequestId _requestId = 0;
	base::Timer _timer;
	uint64 _timedCounter = 0;
	base::flat_map<uint64, rpl::lifetime> _timed;

};

} // namespace Api
