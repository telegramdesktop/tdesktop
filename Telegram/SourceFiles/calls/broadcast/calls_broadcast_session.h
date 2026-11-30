/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "calls/broadcast/calls_broadcast_controller.h"
#include "calls/broadcast/calls_broadcast_fetcher.h"

namespace Calls::Broadcast {

struct SessionDescriptor {
	not_null<MTP::Instance*> mtp;
	MTPInputGroupCall call;
	MTP::DcId streamDcId = 0;
	rpl::producer<MTP::DcId> streamDcIdChanges;
	Fn<void()> requestRejoin;
	Fn<void(bool empty)> listed;
};

class Session : public Controller::Delegate, public base::has_weak_ptr {
public:
	Session(SessionDescriptor &&descriptor, Format format);

	void start();
	void rejoined();

protected:
	void stop();
	[[nodiscard]] Controller &controller();

private:
	crl::time broadcastNow() override;
	void broadcastSchedule(crl::time delay, Fn<void()> callback) override;
	void broadcastRequestLiveEdge() override;
	void broadcastLoadPart(
		uint64 id,
		const PartRequest &request) override;
	void broadcastCancelPart(uint64 id) override;
	void broadcastRequestRejoin() override;

	const Fn<void()> _requestRejoin;
	const Fn<void(bool empty)> _listed;
	Fetcher _fetcher;
	Controller _controller;
	rpl::lifetime _lifetime;

};

} // namespace Calls::Broadcast
