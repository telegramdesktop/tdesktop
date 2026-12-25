/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/streaming/media_streaming_file.h"

#include "ffmpeg/ffmpeg_utility.h"
#include "media/streaming/media_streaming_file_delegate.h"

namespace Media {
namespace Streaming {
namespace {

constexpr auto kMaxSingleReadAmount = 8 * 1024 * 1024;
constexpr auto kMaxQueuedPackets = 1024;
constexpr auto kStopTimeout = crl::time(50);
constexpr auto kMaxAbandoned = 4;
constexpr auto kAbandonedCheckEach = std::chrono::milliseconds(20);

std::atomic<int> Abandoned = 0;

[[nodiscard]] bool UnreliableFormatDuration(
		not_null<AVFormatContext*> format,
		not_null<AVStream*> stream,
		Mode mode) {
	return (mode == Mode::Video || mode == Mode::Inspection)
		&& stream->codecpar
		&& (stream->codecpar->codec_id == AV_CODEC_ID_VP9)
		&& format->iformat
		&& format->iformat->name
		&& QString::fromLatin1(
			format->iformat->name
		).split(QChar(',')).contains(u"webm");
}

} // namespace

File::Context::Context(
	not_null<FileDelegate*> delegate,
	not_null<Reader*> reader)
: _delegate(delegate)
, _reader(reader)
, _size(reader->size())
, _lock(_mutex, std::defer_lock) {
}

File::Context::~Context() = default;

template <typename Callback>
auto File::Context::unlocked(Callback &&callback) {
	_lock.unlock();
	const auto guard = gsl::finally([&] { _lock.lock(); });
	return callback();
}

int File::Context::Read(void *opaque, uint8_t *buffer, int bufferSize) {
	const auto context = static_cast<Context*>(opaque);
	const auto relock = !context->_lock.owns_lock();
	if (relock) {
		context->_lock.lock();
	}
	const auto guard = gsl::finally([&] {
		if (relock) {
			context->_lock.unlock();
		}
	});
	return context->read(bytes::make_span(buffer, bufferSize));
}

int64_t File::Context::Seek(void *opaque, int64_t offset, int whence) {
	return static_cast<Context*>(opaque)->seek(offset, whence);
}

int File::Context::read(bytes::span buffer) {
	Expects(_size >= _offset);

	const auto amount = std::min(_size - _offset, int64(buffer.size()));

	if (unroll()) {
		return AVERROR_EXTERNAL;
	} else if (amount > kMaxSingleReadAmount) {
		LOG(("Streaming Error: Read callback asked for too much data: %1"
			).arg(amount));
		return AVERROR_EXTERNAL;
	} else if (!amount) {
		return AVERROR_EOF;
	}

	buffer = buffer.subspan(0, amount);
	while (true) {
		const auto result = _reader->fill(_offset, buffer, &_semaphore);
		if (result == Reader::FillState::Success) {
			break;
		} else if (result == Reader::FillState::WaitingRemote) {
			// Perhaps for the correct sleeping in case of enough packets
			// being read already we require SleepPolicy::Allowed here.
			// Otherwise if we wait for the remote frequently and
			// _queuedPackets never get to kMaxQueuedPackets and we don't call
			// processQueuedPackets(SleepPolicy::Allowed) ever.
			//
			// But right now we can't simply pass SleepPolicy::Allowed here,
			// it freezes because of two _semaphore.acquire one after another.
			processQueuedPackets(SleepPolicy::Disallowed);
			_delegate->fileWaitingForData();
		}
		unlocked([&] { _semaphore.acquire(); });
		if (_interrupted) {
			return AVERROR_EXTERNAL;
		} else if (const auto error = _reader->streamingError()) {
			fail(*error);
			return AVERROR_EXTERNAL;
		}
	}

	sendFullInCache();

	_offset += amount;
	return amount;
}

int64_t File::Context::seek(int64_t offset, int whence) {
	const auto checkedSeek = [&](int64_t offset) {
		if (_failed || !_seekable || offset < 0 || offset > _size) {
			return int64(-1);
		}
		return (_offset = offset);
	};
	switch (whence) {
	case SEEK_SET: return checkedSeek(offset);
	case SEEK_CUR: return checkedSeek(_offset + offset);
	case SEEK_END: return checkedSeek(_size + offset);
	case AVSEEK_SIZE: return _size;
	}
	return -1;
}

void File::Context::logError(QLatin1String method) {
	if (!unroll()) {
		FFmpeg::LogError(method);
	}
}

void File::Context::logError(
		QLatin1String method,
		FFmpeg::AvErrorWrap error) {
	if (!unroll()) {
		FFmpeg::LogError(method, error);
	}
}

void File::Context::logFatal(QLatin1String method) {
	if (!unroll()) {
		FFmpeg::LogError(method);
		fail(_format ? Error::InvalidData : Error::OpenFailed);
	}
}

void File::Context::logFatal(
		QLatin1String method,
		FFmpeg::AvErrorWrap error) {
	if (!unroll()) {
		FFmpeg::LogError(method, error);
		fail(_format ? Error::InvalidData : Error::OpenFailed);
	}
}

Stream File::Context::initStream(
		not_null<AVFormatContext*> format,
		AVMediaType type,
		Mode mode,
		StartOptions options) {
	auto result = Stream();
	const auto index = result.index = av_find_best_stream(
		format,
		type,
		-1,
		-1,
		nullptr,
		0);
	if (index < 0) {
		return {};
	}

	const auto info = format->streams[index];
	if (type == AVMEDIA_TYPE_VIDEO) {
		if (info->disposition & AV_DISPOSITION_ATTACHED_PIC) {
			// ignore cover streams
			return Stream();
		}
		result.codec = FFmpeg::MakeCodecPointer({
			.parameters = info->codecpar,
			.timeBase = info->time_base,
			.hwAllowed = options.hwAllow,
			.videoMaxArea = kMaxFrameArea,
		});
		if (!result.codec) {
			return result;
		} else if (result.codec->codec
			!= FFmpeg::FindDecoder(result.codec.get())) {
			result.parameters = FFmpeg::CopyCodecParameters(
				info->codecpar);
			result.softwareFallback = bool(result.parameters);
		}
		result.rotation = FFmpeg::ReadRotationFromMetadata(info);
		result.aspect = FFmpeg::ValidateAspectRatio(
			info->sample_aspect_ratio);
	} else if (type == AVMEDIA_TYPE_AUDIO) {
		result.frequency = info->codecpar->sample_rate;
		if (!result.frequency) {
			return result;
		}
		result.codec = FFmpeg::MakeCodecPointer({
			.parameters = info->codecpar,
			.timeBase = info->time_base,
		});
		if (!result.codec) {
			return result;
		}
	}

	result.decodedFrame = FFmpeg::MakeFramePointer();
	if (!result.decodedFrame) {
		result.codec = nullptr;
		return result;
	}
	result.timeBase = info->time_base;
	result.duration = options.durationOverride
		? options.durationOverride
		: (info->duration != AV_NOPTS_VALUE)
		? FFmpeg::PtsToTime(info->duration, result.timeBase)
		: UnreliableFormatDuration(format, info, mode)
		? kTimeUnknown
		: FFmpeg::PtsToTime(format->duration, FFmpeg::kUniversalTimeBase);
	if (result.duration == kTimeUnknown) {
		result.duration = kDurationUnavailable;
	} else if (result.duration <= 0) {
		result.codec = nullptr;
	} else {
		++result.duration;
		if (result.duration > kDurationMax) {
			result.duration = 0;
			result.codec = nullptr;
		}
	}
	return result;
}

void File::Context::seekToPosition(
		not_null<AVFormatContext*> format,
		const Stream &stream,
		crl::time position,
		std::optional<int64> seekPts) {
	if (seekPts) {
		const auto native = format->streams[stream.index];
		const auto start = native->start_time;
		const auto first = avformat_index_get_entry(native, 0);
		if (*seekPts == AV_NOPTS_VALUE
			|| (start != AV_NOPTS_VALUE && *seekPts <= start)
			|| (first && *seekPts <= first->timestamp)) {
			return;
		}
	} else if (!position || stream.duration == kDurationUnavailable) {
		return;
	}
	//
	// Non backward search reads the whole file if the position is after
	// the last keyframe inside the index. So we search only backward.
	//
	//const auto seekFlags = 0;
	//error = av_seek_frame(
	//	format,
	//	streamIndex,
	//	TimeToPts(position, kUniversalTimeBase),
	//	seekFlags);
	//if (!error) {
	//	return;
	//}
	//
	const auto pts = seekPts
		? *seekPts
		: FFmpeg::TimeToPts(
			std::clamp(position, crl::time(0), stream.duration - 1),
			stream.timeBase);
	const auto error = FFmpeg::AvErrorWrap(unlocked([&] {
		return av_seek_frame(
			format,
			stream.index,
			pts,
			AVSEEK_FLAG_BACKWARD);
	}));
	if (!error) {
		return;
	}
	return logFatal(qstr("av_seek_frame"), error);
}

std::variant<FFmpeg::Packet, FFmpeg::AvErrorWrap> File::Context::readPacket() {
	auto error = FFmpeg::AvErrorWrap();

	auto result = FFmpeg::Packet();
	error = unlocked([&] {
		return av_read_frame(_format.get(), &result.fields());
	});
	if (unroll()) {
		return FFmpeg::AvErrorWrap();
	} else if (!error) {
		return result;
	} else if (error.code() != AVERROR_EOF) {
		logFatal(qstr("av_read_frame"), error);
	}
	return error;
}

void File::Context::start(StartOptions options) {
	Expects(options.seekable || !options.position);

	auto error = FFmpeg::AvErrorWrap();

	if (unroll()) {
		return;
	}
	_seekable = options.seekable;
	auto format = unlocked([&] {
		return FFmpeg::MakeFormatPointer(
			static_cast<void*>(this),
			&Context::Read,
			nullptr,
			&Context::Seek,
			{ .seekable = options.seekable });
	});
	if (unroll()) {
		return;
	} else if (!format) {
		return fail(Error::OpenFailed);
	}

	error = unlocked([&] {
		return avformat_find_stream_info(format.get(), nullptr);
	});
	if (unroll()) {
		return;
	} else if (error) {
		return logFatal(qstr("avformat_find_stream_info"), error);
	}

	const auto mode = _delegate->fileOpenMode();
	auto video = unlocked([&] {
		return initStream(
			format.get(),
			AVMEDIA_TYPE_VIDEO,
			mode,
			options);
	});
	if (unroll()) {
		return;
	}

	auto audio = unlocked([&] {
		return initStream(
			format.get(),
			AVMEDIA_TYPE_AUDIO,
			mode,
			options);
	});
	if (unroll()) {
		return;
	}

	_reader->headerDone();
	if (_reader->isRemoteLoader()) {
		sendFullInCache(true);
	}
	if (options.seekable && (video.codec || audio.codec)) {
		seekToPosition(
			format.get(),
			video.codec ? video : audio,
			options.position,
			video.codec ? options.videoSeekPts : std::nullopt);
	}
	if (unroll()) {
		return;
	}

	if (video.codec) {
		_queuedPackets[video.index].reserve(kMaxQueuedPackets);
	}
	if (audio.codec) {
		_queuedPackets[audio.index].reserve(kMaxQueuedPackets);
	}

	const auto header = _reader->headerSize();
	if (!_delegate->fileReady(header, std::move(video), std::move(audio))) {
		return fail(Error::OpenFailed);
	}
	_format = std::move(format);
}

void File::Context::sendFullInCache(bool force) {
	const auto started = _fullInCache.has_value();
	if (force || started) {
		const auto nowFullInCache = _reader->fullInCache();
		if (!started || *_fullInCache != nowFullInCache) {
			_fullInCache = nowFullInCache;
			_delegate->fileFullInCache(nowFullInCache);
		}
	}
}

void File::Context::readNextPacket() {
	auto result = readPacket();
	if (unroll()) {
		return;
	} else if (const auto packet = std::get_if<FFmpeg::Packet>(&result)) {
		const auto index = packet->fields().stream_index;
		const auto i = _queuedPackets.find(index);
		if (i == end(_queuedPackets)) {
			return;
		}
		i->second.push_back(std::move(*packet));
		if (i->second.size() == kMaxQueuedPackets) {
			processQueuedPackets(SleepPolicy::Allowed);
		}
		Assert(i->second.size() < kMaxQueuedPackets);
	} else {
		// Still trying to read by drain.
		Assert(v::is<FFmpeg::AvErrorWrap>(result));
		Assert(v::get<FFmpeg::AvErrorWrap>(result).code() == AVERROR_EOF);
		processQueuedPackets(SleepPolicy::Allowed);
		if (!finished()) {
			handleEndOfFile();
		}
	}
}

void File::Context::handleEndOfFile() {
	_delegate->fileProcessEndOfFile();
	if (_delegate->fileReadMore()) {
		_readTillEnd = false;
		auto error = FFmpeg::AvErrorWrap(unlocked([&] {
			return av_seek_frame(
				_format.get(),
				-1, // stream_index
				0, // timestamp
				AVSEEK_FLAG_BACKWARD);
		}));
		if (interrupted()) {
			return;
		} else if (error) {
			logFatal(qstr("av_seek_frame"));
		}

		// If we loaded a file till the end then we think it is fully cached,
		// assume we finished loading and don't want to keep all other
		// download tasks throttled because of an active streaming.
		_reader->tryRemoveLoaderAsync();
	} else {
		_readTillEnd = true;
	}
}

void File::Context::processQueuedPackets(SleepPolicy policy) {
	const auto more = _delegate->fileProcessPackets(_queuedPackets);
	if (!more && policy == SleepPolicy::Allowed) {
		do {
			_reader->startSleep(&_semaphore);
			unlocked([&] { _semaphore.acquire(); });
			if (_abandoned) {
				return;
			}
			_reader->stopSleep();
		} while (!unroll() && !_delegate->fileReadMore());
	}
}

void File::Context::run(StartOptions options) {
	_lock.lock();
	while (Abandoned >= kMaxAbandoned && !interrupted()) {
		unlocked([] { std::this_thread::sleep_for(kAbandonedCheckEach); });
	}
	start(options);
	while (!finished()) {
		readNextPacket();
	}
	if (!interrupted()) {
		stopStreamingAsync();
	}
	_done = true;
	if (_abandoned) {
		--Abandoned;
	}
	_lock.unlock();
}

void File::Context::interrupt() {
	_interrupted = true;
	_semaphore.release();
}

bool File::Context::abandon() {
	const auto lock = std::unique_lock(_mutex);
	if (_done) {
		return false;
	}
	_abandoned = true;
	++Abandoned;
	return true;
}

void File::Context::wake() {
	_semaphore.release();
}

bool File::Context::interrupted() const {
	return _interrupted;
}

bool File::Context::failed() const {
	return _failed;
}

bool File::Context::unroll() const {
	return failed() || interrupted();
}

void File::Context::fail(Error error) {
	_failed = true;
	_delegate->fileError(error);
}

bool File::Context::finished() const {
	return unroll() || _readTillEnd;
}

void File::Context::stopStreamingAsync() {
	// If we finished loading we don't want to keep all other
	// download tasks throttled because of an active streaming.
	_reader->stopStreamingAsync();
}

File::File(std::shared_ptr<Reader> reader)
: _reader(std::move(reader)) {
}

void File::start(not_null<FileDelegate*> delegate, StartOptions options) {
	stop(true);

	_reader->startStreaming();
	_context = std::make_shared<Context>(delegate, _reader.get());

	auto finished = std::promise<void>();
	_finished = finished.get_future();
	_thread = std::thread([
		options,
		context = _context,
		finished = std::move(finished)
	]() mutable {
		crl::toggle_fp_exceptions(true);
		context->run(options);
		finished.set_value();
	});
}

void File::wake() {
	Expects(_context != nullptr);

	_context->wake();
}

void File::stop(bool stillActive) {
	if (_thread.joinable()) {
		_context->interrupt();
		const auto timeout = std::chrono::milliseconds(kStopTimeout);
		const auto finished = (_finished.wait_for(timeout)
			== std::future_status::ready);
		if (finished || !_context->abandon()) {
			_thread.join();
		} else {
			// Deep in a parser it sees the interrupt later, on its own.
			LOG(("Streaming Error: Parser is busy, left to finish alone."));
			_thread.detach();
			_reader->stopSleep();
		}
	}
	_reader->stopStreaming(stillActive);
	_context.reset();
}

bool File::isRemoteLoader() const {
	return _reader->isRemoteLoader();
}

void File::setLoaderPriority(int priority) {
	_reader->setLoaderPriority(priority);
}

int64 File::size() const {
	return _reader->size();
}

rpl::producer<SpeedEstimate> File::speedEstimate() const {
	return _reader->speedEstimate();
}

File::~File() {
	stop();
}

} // namespace Streaming
} // namespace Media
