/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_filter_updates.h"
#include "base/random.h"
#include "calls/group/calls_group_call.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Calls {

void GroupCall::sendStreamJoinRequest() {
	const auto ssrc = uint32(1 + base::RandomIndex(0x7FFFFFFE));
	_joinState.payload = {
		.ssrc = ssrc,
		.json = QJsonDocument(QJsonObject{
			{ "ssrc", int(ssrc) },
			{ "ufrag", QString() },
			{ "pwd", QString() },
			{ "fingerprints", QJsonArray() },
		}).toJson(QJsonDocument::Compact),
	};
	LOG(("Call Info: Joining stream with ssrc: %1.").arg(ssrc));
	sendJoinRequest();
}

QByteArray GroupCall::StreamJoinParams(const MTPUpdates &result) {
	auto count = 0;
	auto params = QByteArray();
	Api::ForEachUpdate(result, [&](const MTPUpdate &update) {
		if (update.type() != mtpc_updateGroupCallConnection) {
			return;
		}
		const auto &data = update.c_updateGroupCallConnection();
		if (!data.is_presentation()) {
			++count;
			params = data.vparams().data().vdata().v;
		}
	});
	return (count == 1) ? params : QByteArray();
}

void GroupCall::finishStreamJoin(uint32 ssrc, const Group::RtmpInfo *answer) {
	if (_joinState.ssrc != ssrc || state() != State::Connecting) {
		return;
	} else if (answer && lookupReal()) {
		setRtmpInfo(*answer);
		setInstanceMode(InstanceMode::Stream);
	} else {
		LOG(("Call Error: No stream answer in the join result."));
		hangup();
	}
}

} // namespace Calls
