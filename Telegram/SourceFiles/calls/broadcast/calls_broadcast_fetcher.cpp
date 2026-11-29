/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_fetcher.h"

#include "base/unixtime.h"
#include "calls/broadcast/calls_broadcast_audio_part.h"

namespace Calls::Broadcast {
namespace {

constexpr auto kScale = 0;
constexpr auto kAudioLimit = 128 * 1024;
constexpr auto kVideoLimit = 512 * 1024;
constexpr auto kUnifiedChannel = 1;
constexpr auto kEdgeAhead = int64(1000);
constexpr auto kMaxEdge = int64(1) << 52;

[[nodiscard]] float64 ResponseTimestamp(const MTP::Response &response) {
	return response.outerMsgId
		? (response.outerMsgId / float64(1ULL << 32))
		: float64(base::unixtime::now());
}

[[nodiscard]] int64 LiveEdge(const MTPphone_GroupCallStreamChannels &result) {
	const auto &list = result.data().vchannels().v;
	if (list.isEmpty()) {
		return 0;
	}
	const auto unified = [](const MTPGroupCallStreamChannel &channel) {
		const auto &data = channel.data();
		return (data.vchannel().v == kUnifiedChannel)
			&& (data.vscale().v == kScale);
	};
	const auto i = ranges::find_if(list, unified);
	const auto &row = ((i != list.end()) ? *i : list.front()).data();
	const auto last = int64(row.vlast_timestamp_ms().v);
	return (last >= 0 && last < kMaxEdge) ? (last + kEdgeAhead) : 0;
}

[[nodiscard]] PartAnswer::Status FailStatus(const MTP::Error &error) {
	const auto &type = error.type();
	if (MTP::IsFloodError(error) || type == u"TIME_TOO_BIG"_q) {
		return PartAnswer::Status::NotReady;
	} else if (type == u"GROUPCALL_JOIN_MISSING"_q) {
		return PartAnswer::Status::Rejoin;
	}
	return PartAnswer::Status::Resync;
}

[[nodiscard]] PartAnswer FileAnswer(
		const MTPupload_File &result,
		float64 timestamp,
		bool audio) {
	return result.match([&](const MTPDupload_file &data) {
		auto answer = PartAnswer{
			.bytes = data.vbytes().v,
			.responseTimestamp = timestamp,
			.status = PartAnswer::Status::Data,
		};
		if (audio) {
			answer.audio = ReadAudioPartInfo(answer.bytes);
		}
		return answer;
	}, [&](const MTPDupload_fileCdnRedirect &) {
		LOG(("Voice Chat Stream Error: fileCdnRedirect received."));
		return PartAnswer{
			.responseTimestamp = timestamp,
			.status = PartAnswer::Status::NotReady,
		};
	});
}

} // namespace

Fetcher::Fetcher(
	not_null<MTP::Instance*> mtp,
	MTPInputGroupCall call,
	MTP::DcId streamDcId,
	Format format)
: _api(mtp)
, _call(std::move(call))
, _dcId(MTP::groupCallStreamDcId(streamDcId))
, _format(format) {
}

void Fetcher::setStreamDcId(MTP::DcId streamDcId) {
	_dcId = MTP::groupCallStreamDcId(streamDcId);
}

void Fetcher::requestLiveEdge(Fn<void(
		int64 edge,
		bool rejoin,
		std::optional<bool> empty)> done) {
	if (_format == Format::Listener) {
		const auto now = int64(base::unixtime::now()) * 1000;
		done(now, false, std::nullopt);
		return;
	}
	_api.request(MTPphone_GetGroupCallStreamChannels(
		_call
	)).done([=](const MTPphone_GroupCallStreamChannels &result) {
		const auto empty = result.data().vchannels().v.isEmpty();
		done(LiveEdge(result), false, empty);
	}).fail([=](const MTP::Error &error) {
		const auto type = error.type();
		done(0, type == u"GROUPCALL_JOIN_MISSING"_q, std::nullopt);
	}).handleAllErrors().toDC(_dcId).send();
}

void Fetcher::loadPart(
		uint64 id,
		const PartRequest &request,
		Fn<void(PartAnswer &&answer)> done) {
	using Flag = MTPDinputGroupCallStream::Flag;
	const auto audio = !request.videoChannel;
	const auto flags = audio
		? Flag(0)
		: (Flag::f_video_channel | Flag::f_video_quality);
	const auto requestId = _api.request(MTPupload_GetFile(
		MTP_flags(0),
		MTP_inputGroupCallStream(
			MTP_flags(flags),
			_call,
			MTP_long(request.timestamp),
			MTP_int(kScale),
			MTP_int(request.videoChannel),
			MTP_int(int(request.quality))),
		MTP_long(0),
		MTP_int(audio ? kAudioLimit : kVideoLimit)
	)).done([=](
			const MTPupload_File &result,
			const MTP::Response &response) {
		_parts.remove(id);
		done(FileAnswer(result, ResponseTimestamp(response), audio));
	}).fail([=](const MTP::Error &error, const MTP::Response &response) {
		_parts.remove(id);
		done({
			.responseTimestamp = ResponseTimestamp(response),
			.status = FailStatus(error),
		});
	}).handleAllErrors().toDC(_dcId).send();
	_parts.emplace(id, requestId);
}

void Fetcher::cancelPart(uint64 id) {
	if (const auto requestId = _parts.take(id)) {
		_api.request(*requestId).cancel();
	}
}

} // namespace Calls::Broadcast
