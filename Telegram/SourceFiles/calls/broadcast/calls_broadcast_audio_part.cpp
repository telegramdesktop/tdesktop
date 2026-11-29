/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_audio_part.h"

#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "ffmpeg/ffmpeg_utility.h"

#include <QtCore/QtEndian>

#include <bit>
#include <cstring>

namespace Calls::Broadcast {
namespace {

constexpr auto kPageHeaderSize = int64(27);
constexpr auto kTypeOffset = 5;
constexpr auto kSegmentsOffset = 26;
constexpr auto kEndOfStream = uchar(0x04);
constexpr auto kMaxChannels = 8;
constexpr auto kCountOffset = 4;
constexpr auto kUpdatesHeaderSize = int64(8);
constexpr auto kUpdateSize = int64(12);
constexpr auto kMaskBits = 32;

[[nodiscard]] bool CompletePages(const QByteArray &bytes) {
	const auto data = reinterpret_cast<const uchar*>(bytes.constData());
	const auto size = int64(bytes.size());
	auto offset = int64(0);
	auto ended = false;
	while (offset < size) {
		if (size - offset < kPageHeaderSize
			|| memcmp(data + offset, "OggS", 4) != 0) {
			return false;
		}
		const auto table = offset + kPageHeaderSize;
		const auto segments = int64(data[offset + kSegmentsOffset]);
		if (size - table < segments) {
			return false;
		}
		auto body = int64(0);
		for (auto i = int64(0); i != segments; ++i) {
			body += data[table + i];
		}
		ended = (data[offset + kTypeOffset] & kEndOfStream) != 0;
		offset = table + segments + body;
	}
	return ended && (offset == size);
}

[[nodiscard]] AVStream *FirstAudioStream(not_null<AVFormatContext*> format) {
	for (auto i = 0u; i != format->nb_streams; ++i) {
		const auto stream = format->streams[i];
		if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
			return stream;
		}
	}
	return nullptr;
}

[[nodiscard]] QByteArray Tag(not_null<AVStream*> stream, const char *key) {
	const auto entry = av_dict_get(stream->metadata, key, nullptr, 0);
	return entry ? QByteArray(entry->value) : QByteArray();
}

[[nodiscard]] bool HasChannelUpdates(const QByteArray &meta) {
	if (meta.size() < kUpdatesHeaderSize) {
		return false;
	}
	const auto count = qFromLittleEndian<qint32>(
		meta.constData() + kCountOffset);
	return (count > 0)
		&& (kUpdatesHeaderSize + kUpdateSize * count <= meta.size());
}

[[nodiscard]] base::flat_map<std::string, int32> VideoChannels(
		not_null<AVStream*> stream) {
	const auto mask = Tag(stream, "ACTIVE_MASK").toUInt();
	auto endpoints = Tag(stream, "ENDPOINTS").split(' ');
	if (endpoints.back().isEmpty()) {
		endpoints.pop_back();
	}
	if (std::popcount(mask) != endpoints.size()) {
		return {};
	}
	auto result = base::flat_map<std::string, int32>();
	auto index = 0;
	for (auto bit = 0; bit != kMaskBits; ++bit) {
		if (mask & (1U << bit)) {
			result.emplace(
				endpoints[index++].toStdString(),
				bit + 1);
		}
	}
	return result;
}

[[nodiscard]] crl::time Duration(not_null<AVStream*> stream) {
	const auto channels = stream->codecpar->ch_layout.nb_channels;
	const auto timeBase = stream->time_base;
	if (channels < 1
		|| channels > kMaxChannels
		|| stream->duration <= 0
		|| timeBase.den <= 0) {
		return 0;
	}
	const auto meta = QByteArray::fromBase64(Tag(stream, "TG_META"));
	if (!HasChannelUpdates(meta)) {
		return 0;
	}
	return av_rescale_rnd(
		stream->duration,
		int64(timeBase.num) * 1000,
		timeBase.den,
		AV_ROUND_DOWN);
}

} // namespace

AudioPartInfo ReadAudioPartInfo(const QByteArray &bytes) {
	if (!CompletePages(bytes)) {
		return {};
	}
	auto wrap = FFmpeg::ReadBytesWrap{
		.size = bytes.size(),
		.data = reinterpret_cast<const uchar*>(bytes.constData()),
	};
	const auto format = FFmpeg::MakeFormatPointer(
		&wrap,
		&FFmpeg::ReadBytesWrap::Read,
		nullptr,
		&FFmpeg::ReadBytesWrap::Seek);
	if (!format || strcmp(format->iformat->name, "ogg") != 0) {
		return {};
	}
	const auto stream = FirstAudioStream(format.get());
	if (!stream || stream->codecpar->codec_id != AV_CODEC_ID_OPUS) {
		return {};
	}
	return {
		.videoChannels = VideoChannels(stream),
		.duration = Duration(stream),
	};
}

} // namespace Calls::Broadcast
