/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_read_metrics.h"
#include "base/timer.h"
#include "mtproto/sender.h"

class ApiWrap;
class PeerData;

namespace Api {

enum class FeedAction : uchar {
	OpenPost,
	HideChannel,
};

struct FeedEvent {
	not_null<PeerData*> peer;
	MsgId msgId = 0;
	FeedAction action = FeedAction::OpenPost;
	ReadMetricTag tag;
};

class FeedEvents final {
public:
	explicit FeedEvents(not_null<ApiWrap*> api);

	void add(const FeedEvent &event);

private:
	void send();
	void finish();

	MTP::Sender _api;
	QVector<MTPInputFeedEvent> _pending;
	mtpRequestId _requestId = 0;
	base::Timer _timer;

};

} // namespace Api
