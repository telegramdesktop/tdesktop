/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_session.h"

#include "base/call_delayed.h"

namespace Calls::Broadcast {

Session::Session(SessionDescriptor &&descriptor, Format format)
: _requestRejoin(std::move(descriptor.requestRejoin))
, _listed(std::move(descriptor.listed))
, _fetcher(
	descriptor.mtp,
	std::move(descriptor.call),
	descriptor.streamDcId,
	format)
, _controller(this, format) {
}

void Session::start() {
	_controller.start();
}

void Session::rejoined() {
	_controller.rejoined();
}

void Session::setStreamDcId(MTP::DcId streamDcId) {
	_fetcher.setStreamDcId(streamDcId);
}

void Session::stop() {
	_controller.stop();
}

Controller &Session::controller() {
	return _controller;
}

crl::time Session::broadcastNow() {
	return crl::now();
}

void Session::broadcastSchedule(crl::time delay, Fn<void()> callback) {
	base::call_delayed(delay, std::move(callback));
}

void Session::broadcastRequestLiveEdge() {
	auto done = [=](int64 edge, bool rejoin, std::optional<bool> empty) {
		_controller.liveEdgeAnswered(edge);
		if (rejoin) {
			broadcastRequestRejoin();
		}
		if (empty && _listed) {
			_listed(*empty);
		}
	};
	_fetcher.requestLiveEdge(std::move(done));
}

void Session::broadcastLoadPart(uint64 id, const PartRequest &request) {
	_fetcher.loadPart(
		id,
		request,
		[=](PartAnswer &&answer) {
			_controller.partAnswered(id, std::move(answer));
		});
}

void Session::broadcastCancelPart(uint64 id) {
	_fetcher.cancelPart(id);
}

void Session::broadcastRequestRejoin() {
	crl::on_main(this, [=] { _requestRejoin(); });
}

} // namespace Calls::Broadcast
