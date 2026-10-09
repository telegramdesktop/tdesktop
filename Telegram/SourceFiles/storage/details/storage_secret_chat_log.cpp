/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_log.h"

#include "base/crc32hash.h"
#include "base/flat_map.h"
#include "logs.h"

#include <QtCore/QFile>

#ifdef Q_OS_WIN
#include <windows.h>
#else // Q_OS_WIN
#include <unistd.h>
#endif // Q_OS_WIN

namespace Storage::details {
namespace {

constexpr auto kBlockSize = int64(CtrState::kBlockSize);

constexpr auto kMaxPayloadSize = qint32(4 * 1024 * 1024);
constexpr auto kCompactThreshold = int64(128);

struct FrameHeader {
	qint32 op = 0;
	qint32 size = 0;
	qint64 key = 0;
};

static_assert(sizeof(FrameHeader) == kBlockSize);

[[nodiscard]] QString CompactPath(const QString &path) {
	return path + 'c';
}

[[nodiscard]] int64 BodySize(qint32 payloadSize) {
	const auto raw = int64(payloadSize) + sizeof(qint32);
	return (raw + kBlockSize - 1) / kBlockSize * kBlockSize;
}

[[nodiscard]] qint32 FrameChecksum(
		const FrameHeader &header,
		const QByteArray &payload) {
	auto data = QByteArray();
	data.reserve(sizeof(header) + payload.size());
	data.append(reinterpret_cast<const char*>(&header), sizeof(header));
	data.append(payload);
	return base::crc32(data.constData(), data.size());
}

[[nodiscard]] bool SyncPathToDisk(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadWrite)) {
		return false;
	}
#ifdef Q_OS_WIN
	return FlushFileBuffers(reinterpret_cast<HANDLE>(file.handle())) != 0;
#else // Q_OS_WIN
	return ::fsync(file.handle()) == 0;
#endif // Q_OS_WIN
}

} // namespace

int64 SecretChatLog::ReplayResult::liveCount() const {
	auto result = int64();
	for (const auto &[key, payload] : live) {
		if (!payload.isEmpty()) {
			++result;
		}
	}
	return result;
}

SecretChatLog::SecretChatLog(const QString &path, EncryptionKey key)
: _path(path)
, _key(std::move(key)) {
}

SecretChatLog::~SecretChatLog() {
	close();
}

std::vector<QByteArray> SecretChatLog::readAll() {
	auto replayed = openAndReplay();
	if (!replayed) {
		return {};
	}
	auto result = std::vector<QByteArray>();
	result.reserve(replayed->live.size());
	for (const auto &[key, payload] : replayed->live) {
		if (!payload.isEmpty()) {
			result.push_back(payload);
		}
	}
	if (compactRequired()) {
		compact(std::move(*replayed));
	}
	return result;
}

void SecretChatLog::write(const std::vector<SecretChatLogOp> &ops) {
	if (!ensureOpened()) {
		return;
	}
	if (_tornTail) {
		rewriteTornTail();
	}
	auto cleared = false;
	for (const auto &op : ops) {
		if (!WriteFrame(_file, op)) {
			LOG(
				("SecretChats Error: could not append to "
					"history log '%1'."
				).arg(_path));
			break;
		}
		applyToCounters(op);
		if (op.type == SecretChatLogOp::Type::Clear) {
			cleared = true;
		}
	}
	_file.flush();
	if (!SyncPathToDisk(_path)) {
		LOG(("SecretChats Error: could not sync log '%1' to disk."
			).arg(_path));
	}
	if (cleared || compactRequired()) {
		compactFromDisk();
	}
}

void SecretChatLog::close() {
	_file.close();
	_opened = false;
}

bool SecretChatLog::ensureOpened() {
	if (_opened) {
		return true;
	}
	auto replayed = openAndReplay();
	if (!replayed) {
		return false;
	}
	if (compactRequired()) {
		compact(std::move(*replayed));
	}
	return _opened;
}

auto SecretChatLog::openAndReplay() -> std::optional<ReplayResult> {
	if (_detached) {
		return std::nullopt;
	}
	if (!_file.isOpen() && !openFile()) {
		_detached = true;
		return std::nullopt;
	}
	auto replayed = replay();
	if (!replayed) {
		LOG(("SecretChats Error: could not replay history log '%1'."
			).arg(_path));
		_file.close();
		_opened = false;
		_detached = true;
		return std::nullopt;
	}
	_frameCount = replayed->frames;
	_liveCount = replayed->liveCount();
	_opened = true;
	return replayed;
}

bool SecretChatLog::openFile() {
	if (!QFile::exists(_path) && QFile::exists(CompactPath(_path))) {
		File::Move(CompactPath(_path), _path);
	}
	const auto result = _file.open(_path, File::Mode::ReadAppend, _key);
	if (result == File::Result::Success) {
		return true;
	} else if (result == File::Result::LockFailed) {
		LOG(
			("SecretChats Error: history log '%1' is "
				"locked.").arg(
			_path));
		return false;
	}
	LOG(("SecretChats Error: could not open history log '%1', recreating."
		).arg(_path));
	QFile::remove(_path);
	return _file.open(_path, File::Mode::ReadAppend, _key)
		== File::Result::Success;
}

auto SecretChatLog::replay() -> std::optional<ReplayResult> {
	if (!_file.seek(0)) {
		return std::nullopt;
	}
	auto result = ReplayResult();
	auto index = base::flat_map<qint64, size_t>();
	auto body = QByteArray();
	const auto size = _file.size();
	auto torn = false;
	const auto rollbackToTail = [&](int64 frameStart) {
		return _file.seek(frameStart);
	};
	while (_file.offset() < size) {
		const auto frameStart = _file.offset();
		auto header = FrameHeader();
		const auto headerBytes = bytes::object_as_span(&header);
		if (_file.read(headerBytes) != headerBytes.size()) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		using Type = SecretChatLogOp::Type;
		const auto type = static_cast<Type>(header.op);
		const auto known = (header.op >= qint32(Type::Append))
			&& (header.op <= qint32(Type::Clear));
		const auto emptyOp
			= (type == Type::Remove)
			|| (type == Type::Clear);
		const auto sane = known
			&& (header.size >= 0)
			&& (header.size <= kMaxPayloadSize)
			&& (emptyOp == !header.size);
		const auto bodySize = sane ? BodySize(header.size) : 0;
		if (!sane
			|| (frameStart
				+ int64(
				sizeof(header))
				+ bodySize > size)) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		body.resize(bodySize);
		if (_file.read(bytes::make_detached_span(body)) != bodySize) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		auto payload = QByteArray(body.constData(), header.size);
		auto storedChecksum = qint32();
		memcpy(
			&storedChecksum,
			body.constData()
				+ header.size,
			sizeof(storedChecksum));
		if (storedChecksum != FrameChecksum(header, payload)) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		++result.frames;
		switch (type) {
		case Type::Append:
		case Type::Update: {
			const auto i = index.find(header.key);
			if (i != end(index)) {
				result.live[i->second].second = std::move(
					payload);
			} else {
				index.emplace(header.key, result.live.size());
				result.live.push_back(
					{ header.key, std::move(
					payload) });
			}
		} break;
		case Type::Remove: {
			const auto i = index.find(header.key);
			if (i != end(index)) {
				result.live[i->second].second = QByteArray();
				index.erase(i);
			}
		} break;
		case Type::Clear:
			result.live.clear();
			index.clear();
			break;
		}
	}
	_tornTail = torn;
	return result;
}

bool SecretChatLog::WriteFrame(File &file, const SecretChatLogOp &op) {
	if (op.payload.size() > kMaxPayloadSize) {
		LOG(("SecretChats Error: oversized history log frame (%1)."
			).arg(op.payload.size()));
		return false;
	}
	const auto header = FrameHeader{
		.op = qint32(op.type),
		.size = qint32(op.payload.size()),
		.key = op.key,
	};
	const auto checksum = FrameChecksum(header, op.payload);
	const auto frameSize = sizeof(header) + BodySize(header.size);
	auto frame = QByteArray();
	frame.reserve(frameSize);
	frame.append(reinterpret_cast<const char*>(&header), sizeof(header));
	frame.append(op.payload);
	frame.append(
		reinterpret_cast<const char*>(&checksum),
		sizeof(checksum));
	if (const auto pad = int(frameSize) - int(frame.size())) {
		auto random = bytes::vector(pad);
		bytes::set_random(random);
		frame.append(
			reinterpret_cast<const char*>(
			random.data()),
			pad);
	}
	return file.write(bytes::make_detached_span(frame));
}

void SecretChatLog::applyToCounters(const SecretChatLogOp &op) {
	++_frameCount;
	switch (op.type) {
	case SecretChatLogOp::Type::Append:
		++_liveCount;
		break;
	case SecretChatLogOp::Type::Update:
		break;
	case SecretChatLogOp::Type::Remove:
		if (_liveCount > 0) {
			--_liveCount;
		}
		break;
	case SecretChatLogOp::Type::Clear:
		_liveCount = 0;
		break;
	}
}

bool SecretChatLog::compactRequired() const {
	const auto stale = _frameCount - _liveCount;
	return stale >= std::max(_liveCount, kCompactThreshold);
}

void SecretChatLog::compact(ReplayResult &&replayed) {
	const auto ready = CompactPath(_path);
	auto fresh = File();
	if (fresh.open(
		ready,
		File::Mode::Write,
		_key) != File::Result::Success) {
		LOG(
			("SecretChats Error: could not create history log "
				"compaction "
			"'%1'."
			).arg(ready));
		return;
	}
	for (const auto &[key, payload] : replayed.live) {
		if (payload.isEmpty()) {
			continue;
		}
		const auto op = SecretChatLogOp{
			.type = SecretChatLogOp::Type::Append,
			.key = key,
			.payload = payload,
		};
		if (!WriteFrame(fresh, op)) {
			LOG(
				("SecretChats Error: could not write history "
					"log compaction "
				"'%1'.").arg(ready));
			fresh.close();
			QFile::remove(ready);
			return;
		}
	}
	fresh.flush();
	if (!SyncPathToDisk(ready)) {
		LOG(("SecretChats Error: could not sync log '%1' to disk."
			).arg(ready));
	}
	fresh.close();
	_file.close();
	_opened = false;
	if (!File::Move(ready, _path)) {
		LOG(("SecretChats Error: could not swap history log '%1'."
			).arg(_path));
	}
	openAndReplay();
}

void SecretChatLog::compactFromDisk() {
	auto replayed = openAndReplay();
	if (!replayed || replayed->frames == replayed->liveCount()) {
		return;
	}
	compact(std::move(*replayed));
}

void SecretChatLog::rewriteTornTail() {
	auto replayed = openAndReplay();
	if (!replayed) {
		return;
	}
	compact(std::move(*replayed));
}

} // namespace Storage::details
