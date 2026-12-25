/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"
#include "base/algorithm.h"

#include <cstdint>
#include <crl/crl_time.h>

#include <QSize>
#include <QString>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/version.h>
} // extern "C"

#define DA_FFMPEG_CONST_WRITE_CALLBACK (LIBAVFORMAT_VERSION_INT >= \
	AV_VERSION_INT(61, 01, 100))

class QImage;

namespace FFmpeg {

inline constexpr auto kPixelBytesSize = 4;
// See https://github.com/telegramdesktop/tdesktop/issues/7225
inline constexpr auto kAlignImageBy = 64;
inline constexpr auto kAVBlockSize = 4096; // 4Kb for ffmpeg blocksize

constexpr auto kUniversalTimeBase = AVRational{ 1, AV_TIME_BASE };
constexpr auto kNormalAspect = AVRational{ 1, 1 };

extern const char kOptionFFmpegMultiThread[];
extern const char kOptionFFmpegThreadCount[];

class AvErrorWrap {
public:
	AvErrorWrap(int code = 0) : _code(code) {
	}

	[[nodiscard]] bool failed() const {
		return (_code < 0);
	}
	[[nodiscard]] explicit operator bool() const {
		return failed();
	}

	[[nodiscard]] int code() const {
		return _code;
	}

	[[nodiscard]] QString text() const {
		char string[AV_ERROR_MAX_STRING_SIZE] = { 0 };
		return QString::fromUtf8(av_make_error_string(
			string,
			sizeof(string),
			_code));
	}

private:
	int _code = 0;

};

class Packet {
public:
	Packet() = default;
	Packet(Packet &&other) : _data(base::take(other._data)) {
	}
	Packet &operator=(Packet &&other) {
		if (this != &other) {
			release();
			_data = base::take(other._data);
		}
		return *this;
	}
	~Packet() {
		release();
	}

	[[nodiscard]] AVPacket &fields() {
		if (!_data) {
			_data = av_packet_alloc();
		}
		return *_data;
	}
	[[nodiscard]] const AVPacket &fields() const {
		if (!_data) {
			_data = av_packet_alloc();
		}
		return *_data;
	}

	[[nodiscard]] bool empty() const {
		return !_data || !fields().data;
	}
	void release() {
		av_packet_free(&_data);
	}

private:
	mutable AVPacket *_data = nullptr;

};

struct IODeleter {
	void operator()(AVIOContext *value);
};
using IOPointer = std::unique_ptr<AVIOContext, IODeleter>;
[[nodiscard]] IOPointer MakeIOPointer(
	void *opaque,
	int(*read)(void *opaque, uint8_t *buffer, int bufferSize),
#if DA_FFMPEG_CONST_WRITE_CALLBACK
	int(*write)(void *opaque, const uint8_t *buffer, int bufferSize),
#else
	int(*write)(void *opaque, uint8_t *buffer, int bufferSize),
#endif
	int64_t(*seek)(void *opaque, int64_t offset, int whence));

struct FormatDeleter {
	void operator()(AVFormatContext *value);
};
using FormatPointer = std::unique_ptr<AVFormatContext, FormatDeleter>;

struct FormatSettings {
	bool ignoreEditList = false;
	bool seekable = true; // false: seek only reports the size
};

[[nodiscard]] FormatPointer MakeFormatPointer(
	void *opaque,
	int(*read)(void *opaque, uint8_t *buffer, int bufferSize),
#if DA_FFMPEG_CONST_WRITE_CALLBACK
	int(*write)(void *opaque, const uint8_t *buffer, int bufferSize),
#else
	int(*write)(void *opaque, uint8_t *buffer, int bufferSize),
#endif
	int64_t(*seek)(void *opaque, int64_t offset, int whence),
	FormatSettings settings = {});
[[nodiscard]] FormatPointer MakeWriteFormatPointer(
	void *opaque,
	int(*read)(void *opaque, uint8_t *buffer, int bufferSize),
#if DA_FFMPEG_CONST_WRITE_CALLBACK
	int(*write)(void *opaque, const uint8_t *buffer, int bufferSize),
#else
	int(*write)(void *opaque, uint8_t *buffer, int bufferSize),
#endif
	int64_t(*seek)(void *opaque, int64_t offset, int whence),
	const QByteArray &format);

// Forbids ffmpeg from opening any external resource (network URL or local
// file) referenced by the media being decoded. All our input is provided
// through custom IO callbacks, so no protocol is ever needed for the input
// itself; an empty whitelist stops demuxers like dash / hls from fetching the
// segment URLs they may reference in the file (which would otherwise leak the
// user's IP or read arbitrary local files). Call on a freshly allocated
// context, before avformat_open_input().
void RestrictToCustomIO(AVFormatContext *format);

struct CodecDeleter {
	void operator()(AVCodecContext *value);
};
using CodecPointer = std::unique_ptr<AVCodecContext, CodecDeleter>;

struct CodecDescriptor {
	not_null<const AVCodecParameters*> parameters;
	AVRational timeBase = {};
	bool hwAllowed = false;
	int64_t videoMaxArea = 0;
};
[[nodiscard]] CodecPointer MakeCodecPointer(CodecDescriptor descriptor);

struct CodecParametersDeleter {
	void operator()(AVCodecParameters *value);
};
using CodecParametersPointer = std::unique_ptr<
	AVCodecParameters,
	CodecParametersDeleter>;
[[nodiscard]] CodecParametersPointer CopyCodecParameters(
	not_null<const AVCodecParameters*> parameters);

struct FrameDeleter {
	void operator()(AVFrame *value);
};
using FramePointer = std::unique_ptr<AVFrame, FrameDeleter>;
[[nodiscard]] FramePointer MakeFramePointer();
[[nodiscard]] FramePointer DuplicateFramePointer(AVFrame *frame);
[[nodiscard]] bool FrameHasData(AVFrame *frame);
void ClearFrameMemory(AVFrame *frame);

struct SwscaleDeleter {
	QSize srcSize;
	int srcFormat = int(AV_PIX_FMT_NONE);
	QSize dstSize;
	int dstFormat = int(AV_PIX_FMT_NONE);

	void operator()(SwsContext *value);
};
using SwscalePointer = std::unique_ptr<SwsContext, SwscaleDeleter>;
[[nodiscard]] SwscalePointer MakeSwscalePointer(
	QSize srcSize,
	int srcFormat,
	QSize dstSize,
	int dstFormat,
	SwscalePointer *existing = nullptr);
[[nodiscard]] SwscalePointer MakeSwscalePointer(
	not_null<AVFrame*> frame,
	QSize resize,
	SwscalePointer *existing = nullptr);

struct SwresampleDeleter {
	AVSampleFormat srcFormat = AV_SAMPLE_FMT_NONE;
	int srcRate = 0;
	int srcChannels = 0;
	AVSampleFormat dstFormat = AV_SAMPLE_FMT_NONE;
	int dstRate = 0;
	int dstChannels = 0;

	void operator()(SwrContext *value);
};
using SwresamplePointer = std::unique_ptr<SwrContext, SwresampleDeleter>;
[[nodiscard]] SwresamplePointer MakeSwresamplePointer(
	AVChannelLayout *srcLayout,
	AVSampleFormat srcFormat,
	int srcRate,
	AVChannelLayout *dstLayout,
	AVSampleFormat dstFormat,
	int dstRate,
	SwresamplePointer *existing = nullptr);

void LogError(const QString &method, const QString &details = {});
void LogError(
	const QString &method,
	FFmpeg::AvErrorWrap error,
	const QString &details = {});

[[nodiscard]] const AVCodec *FindDecoder(
	not_null<AVCodecContext*> context,
	bool preferHw = false);
[[nodiscard]] int64_t MaxPixelsForAreaLimit(int64_t area);
[[nodiscard]] crl::time PtsToTime(int64_t pts, AVRational timeBase);
// Used for full duration conversion.
[[nodiscard]] crl::time PtsToTimeCeil(int64_t pts, AVRational timeBase);
[[nodiscard]] int64_t TimeToPts(crl::time time, AVRational timeBase);
[[nodiscard]] crl::time PacketPosition(
	const FFmpeg::Packet &packet,
	AVRational timeBase);
[[nodiscard]] crl::time PacketDuration(
	const FFmpeg::Packet &packet,
	AVRational timeBase);
[[nodiscard]] int DurationByPacket(
	const FFmpeg::Packet &packet,
	AVRational timeBase);
[[nodiscard]] int ReadRotationFromMetadata(not_null<AVStream*> stream);
[[nodiscard]] AVRational ValidateAspectRatio(AVRational aspect);
[[nodiscard]] bool RotationSwapWidthHeight(int rotation);
[[nodiscard]] QSize TransposeSizeByRotation(QSize size, int rotation);
[[nodiscard]] QSize CorrectByAspect(QSize size, AVRational aspect);

[[nodiscard]] bool GoodStorageForFrame(
	const QImage &storage,
	QSize size,
	int minBytesPerLine = 0);
[[nodiscard]] QImage CreateFrameStorage(QSize size, int minBytesPerLine = 0);

void UnPremultiply(QImage &to, const QImage &from);
void PremultiplyInplace(QImage &image);

} // namespace FFmpeg
