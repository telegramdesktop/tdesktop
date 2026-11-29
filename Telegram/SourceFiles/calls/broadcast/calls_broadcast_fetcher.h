/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "calls/broadcast/calls_broadcast_controller.h"
#include "mtproto/sender.h"

namespace Calls::Broadcast {

class Fetcher final {
public:
	Fetcher(
		not_null<MTP::Instance*> mtp,
		MTPInputGroupCall call,
		MTP::DcId streamDcId,
		Format format);

	void setStreamDcId(MTP::DcId streamDcId);
	void requestLiveEdge(Fn<void(
		int64 edge,
		bool rejoin,
		std::optional<bool> empty)> done);
	void loadPart(
		uint64 id,
		const PartRequest &request,
		Fn<void(PartAnswer &&answer)> done);
	void cancelPart(uint64 id);

private:
	MTP::Sender _api;
	const MTPInputGroupCall _call;
	MTP::ShiftedDcId _dcId = 0;
	const Format _format = Format::Listener;
	base::flat_map<uint64, mtpRequestId> _parts;

};

} // namespace Calls::Broadcast
