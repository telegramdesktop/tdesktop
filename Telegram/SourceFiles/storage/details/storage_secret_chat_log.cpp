/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_log.h"

#include "base/crc32hash.h"
#include "base/flat_map.h"
#include "base/openssl_help.h"
#include "logs.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#ifdef Q_OS_WIN
#include <windows.h>
#else // Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif // Q_OS_WIN

namespace Storage::details {
namespace {

constexpr auto kBlockSize = int64(CtrState::kBlockSize);

constexpr auto kMaxPayloadSize = qint32(4 * 1024 * 1024);
constexpr auto kCompactThreshold = int64(128);

constexpr auto kLogFormatVersion = qint32(1);
constexpr auto kHeaderSize = int64(32);
constexpr auto kMacSize = int64(32);
constexpr auto kChainSaltSize = int64(32);
constexpr auto kAnchorBodySize = int64(8) + kMacSize; // seq + mac
constexpr auto kJournalEntrySize = kAnchorBodySize + kMacSize; // + tag
constexpr auto kJournalMaxEntries = 256;

struct FrameHeader {
	qint32 op = 0;
	qint32 size = 0;
	qint64 key = 0;
	qint64 seq = 0;
	qint64 reserved = 0;
};

static_assert(sizeof(FrameHeader) == kHeaderSize);


[[nodiscard]] QString CompactPath(const QString &path) {
	return path + 'c';
}

[[nodiscard]] QString AnchorPath(const QString &path) {
	return path + 'a';
}

[[nodiscard]] QString JournalPath(const QString &path) {
	return path + 'j';
}

[[nodiscard]] QString CorruptPath(const QString &path) {
	return path + u".corrupt"_q;
}

[[nodiscard]] int64 BodySize(qint32 payloadSize) {
	const auto raw = int64(payloadSize) + sizeof(qint32) + kMacSize;
	return (raw + kBlockSize - 1) / kBlockSize * kBlockSize;
}

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] QByteArray HmacSha256(
		bytes::const_span key,
		bytes::const_span data) {
	const auto mac = openssl::HmacSha256(key, data);
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

// HKDF-Expand (RFC 5869) with the account key as PRK and a label per role.
[[nodiscard]] QByteArray DeriveKey(
		const EncryptionKey &key,
		const QByteArray &label) {
	const auto info = label;
	auto result = QByteArray();
	result.reserve(kMacSize * 2);
	auto block = QByteArray();
	auto counter = char(1);
	while (result.size() < int(kMacSize)) {
		auto data = block;
		data.append(info);
		data += counter;
		block = HmacSha256(key.data(), ConstSpan(data));
		result.append(block);
		++counter;
	}
	return result.left(kMacSize);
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

[[nodiscard]] QByteArray FrameMac(
		const QByteArray &macKey,
		const SecretChatLogChain &chain,
		const FrameHeader &header,
		const QByteArray &body,
		int payloadAndCrcSize) {
	auto data = QByteArray();
	data.reserve(chain.prev.size() + kHeaderSize + body.size());
	data.append(chain.prev);
	data.append(reinterpret_cast<const char*>(&header), sizeof(header));
	data.append(body.constData(), payloadAndCrcSize);
	data.append(
		body.constData() + payloadAndCrcSize + kMacSize,
		int(body.size() - payloadAndCrcSize - kMacSize));
	return HmacSha256(ConstSpan(macKey), ConstSpan(data));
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

[[nodiscard]] bool ReplaceFileAtomic(
		const QString &temp, const QString &target) {
#ifdef Q_OS_WIN
	const auto result = MoveFileExW(
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(temp).utf16()),
		reinterpret_cast<const wchar_t*>(
			QDir::toNativeSeparators(target).utf16()),
		MOVEFILE_REPLACE_EXISTING);
	return result != 0;
#else // Q_OS_WIN
	return ::rename(
		temp.toUtf8().constData(),
		target.toUtf8().constData())
		== 0;
#endif // Q_OS_WIN
}

[[nodiscard]] bool SyncDirectoryToDisk(const QString &path) {
#ifdef Q_OS_WIN
	return true;
#else // Q_OS_WIN
	const auto dir = QFileInfo(path).absolutePath().toUtf8();
	const auto fd = ::open(dir.constData(), O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		return false;
	}
	const auto result = (::fsync(fd) == 0);
	::close(fd);
	return result;
#endif // Q_OS_WIN
}

[[nodiscard]] bool SyncFile(QFile &file) {
	file.flush();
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

SecretChatLog::SecretChatLog(
	const QString &path,
	EncryptionKey key,
	const QByteArray &role)
: _path(path)
, _key(std::move(key))
, _macKey(DeriveKey(
	_key,
	"tprivate secret chat log frame mac v2 " + role))
, _anchorKey(DeriveKey(
	_key,
	"tprivate secret chat log anchor v2 " + role))
, _journalTag(kMacSize, char(0)) {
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
		LOG(("SecretChats Error: could not rebuild torn tail of "
			"'%1', "
			"dropping the batch.").arg(_path));
		return;
	}
	auto cleared = false;
	for (const auto &op : ops) {
		if (!WriteFrame(_file, op, _chain)) {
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
	if (_chain.seq > _journalSeq) {
		appendJournalEntry();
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
	_freshGeneration = false;
	readFloor();
	readJournal();
	if (_hadFloor
		&& _hadJournal
		&& (_floor.seq == _journalSeq)
		&& (_floor.mac != _journalMac)) {
		LOG(
			("SecretChats Error: history log '%1' anchor and "
				"journal "
			"disagree at %2, quarantining.").arg(
			_path).arg(
			_floor.seq));
		resetAnchor();
		_hadFloor = false;
		_hadJournal = false;
		if (!quarantineCurrent()) {
			_file.close();
			_opened = false;
			_detached = true;
			return std::nullopt;
		}
	} else if (_hadJournal
		&& (!_hadFloor || (_journalSeq > _floor.seq))) {
		_floor = { .seq = _journalSeq, .mac = _journalMac };
		_hadFloor = true;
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
	if (_hadFloor
		&& !_freshGeneration
		&& ((_chain.seq < _floor.seq)
			|| ((_chain.seq == _floor.seq)
				&& (_chain.prev != _floor.mac)))) {
		LOG(
			("SecretChats Error: history log '%1' truncated "
				"behind the "
			"anchor (floor %2, file %3), quarantining."
			).arg(
				_path
			).arg(
				_floor.seq
			).arg(_chain.seq));
		if (!quarantineCurrent()) {
			_file.close();
			_opened = false;
			_detached = true;
			return std::nullopt;
		}
		replayed = ReplayResult{ .frames = _chain.seq };
	}
	if (!_hadFloor
		&& !_freshGeneration
		&& (_chain.seq > 1)) {
		LOG(("SecretChats Error: history log '%1' lost its anchor, "
			"quarantining.").arg(_path));
		if (!quarantineCurrent()) {
			_file.close();
			_opened = false;
			_detached = true;
			return std::nullopt;
		}
		replayed = ReplayResult{ .frames = _chain.seq };
	}
	_frameCount = replayed->frames;
	_liveCount = replayed->liveCount();
	_opened = true;
	if (_freshGeneration
		|| !_hadFloor
		|| (_chain.seq > _floor.seq)) {
		if (!storeAnchor()) {
			LOG(
				("SecretChats Error: could not store the "
					"anchor of '%1'."
				).arg(_path));
		}
	}
	if (_tornTail && !_compacting) {
		_compacting = true;
		compact(std::move(*replayed));
		_compacting = false;
	}
	return replayed;
}

bool SecretChatLog::openFile() {
	if (!QFile::exists(_path) && QFile::exists(CompactPath(_path))) {
		File::Move(CompactPath(_path), _path);
	}
	const auto existed = QFile::exists(_path);
	const auto result = _file.open(_path, File::Mode::ReadAppend, _key);
	if (result == File::Result::Success) {
		_freshGeneration = !existed || (_file.size() == 0);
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
	if (existed) {
		QFile::remove(CorruptPath(_path));
		QFile::rename(_path, CorruptPath(_path));
	} else {
		QFile::remove(_path);
	}
	_freshGeneration = true;
	return _file.open(_path, File::Mode::ReadAppend, _key)
		== File::Result::Success;
}

auto SecretChatLog::replay() -> std::optional<ReplayResult> {
	if (!_file.seek(0)) {
		return std::nullopt;
	}
	auto result = ReplayResult();
	if (_file.size() == 0) {
		resetAnchor();
		auto chain = SecretChatLogChain{};
		if (!writeFormatFrame(_file, chain)) {
			return std::nullopt;
		}
		_chain = chain;
		_tornTail = false;
		result.frames = _chain.seq;
		return result;
	}
	auto index = base::flat_map<qint64, size_t>();
	auto body = QByteArray();
	const auto size = _file.size();
	auto torn = false;
	auto outcome = Outcome::Ok;
	auto chain = std::optional<SecretChatLogChain>();
	const auto rollbackToTail = [&](int64 frameStart) {
		return _file.seek(frameStart);
	};
	const auto failTamper
		= [&] {
		LOG(
			("SecretChats Error: history log '%1' failed the "
				"frame seal, "
			"quarantining.").arg(_path));
		outcome = Outcome::Tamper;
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
		if (!chain && (header.op != qint32(Type::Format))) {
			failTamper();
			break;
		}
		const auto type = static_cast<Type>(header.op);
		const auto known = (header.op >= qint32(Type::Append))
			&& (header.op <= qint32(Type::Clear));
		const auto emptyOp
			= (type == Type::Remove)
			|| (type == Type::Clear);
		const auto sane = (known || (type == Type::Format))
			&& (header.size >= 0)
			&& (header.size <= kMaxPayloadSize)
			&& (header.seq > 0)
			&& (header.reserved == 0)
			&& (emptyOp == !header.size)
			&& ((type != Type::Format) || !chain.has_value());
		const auto bodySize = sane ? BodySize(header.size) : 0;
		if (!sane) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			if (frameStart + kHeaderSize >= size) {
				torn = true;
				break;
			}
			failTamper();
			break;
		}
		if (frameStart + kHeaderSize + bodySize > size) {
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
		const auto first = !chain.has_value();
		auto storedChecksum = qint32();
		memcpy(
			&storedChecksum,
			body.constData() + header.size,
			sizeof(storedChecksum));
		auto storedMac
			= QByteArray(
			body.constData()
				+ header.size
				+ sizeof(storedChecksum),
			kMacSize);
		const auto atTail
			= (frameStart + kHeaderSize + bodySize == size);
		if (storedChecksum != FrameChecksum(header, payload)) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			if (atTail) {
				torn = true;
				break;
			}
			failTamper();
			break;
		}
		if (first) {
			auto version = qint32();
			if (header.size != sizeof(version) + kChainSaltSize) {
				failTamper();
				break;
			}
			memcpy(
				&version,
				payload.constData(),
				sizeof(version));
			if (version != kLogFormatVersion) {
				failTamper();
				break;
			}
			chain = SecretChatLogChain{
				.prev = HmacSha256(
					ConstSpan(_macKey),
					ConstSpan(
						payload.mid(
						sizeof(version),
						kChainSaltSize))),
				.seq = header.seq,
			};
		}
		if (storedMac != FrameMac(
			_macKey,
			*chain,
			header,
			body,
				header.size + sizeof(storedChecksum))) {
			failTamper();
			break;
		}
		if (!first && (header.seq != chain->seq + 1)) {
			failTamper();
			break;
		}
		chain->prev = storedMac;
		chain->seq = header.seq;
		++result.frames;
		switch (type) {
		case Type::Format:
			break;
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
	if (!chain) {
		outcome = Outcome::Tamper;
	}
	if (outcome != Outcome::Ok) {
		if (!quarantineCurrent()) {
			return std::nullopt;
		}
		result = ReplayResult{ .frames = _chain.seq };
		return result;
	}
	_chain = *chain;
	_tornTail = torn;
	return result;
}

bool SecretChatLog::restartFresh() {
	_file.close();
	QFile::remove(_path);
	QFile::remove(CompactPath(_path));
	resetAnchor();
	_freshGeneration = true;
	if (!openFile()) {
		_detached = true;
		return false;
	}
	auto chain = SecretChatLogChain{};
	if (!writeFormatFrame(_file, chain)) {
		_detached = true;
		return false;
	}
	_file.flush();
	if (!SyncPathToDisk(_path)) {
		LOG(
			("SecretChats Error: could not sync fresh log '%1' "
				"to disk."
			).arg(_path));
	}
	_chain = chain;
	_tornTail = false;
	return true;
}

bool SecretChatLog::quarantineCurrent() {
	// Windows can't rename an open file: release it first.
	_file.close();
	_opened = false;
	QFile::remove(CorruptPath(_path));
	if (QFile::exists(
		_path)
		&& !QFile::rename(
		_path,
		CorruptPath(
		_path))) {
		LOG(
			("SecretChats Error: could not quarantine '%1'.").arg(
			_path));
		return false;
	}
	return restartFresh();
}

bool SecretChatLog::writeFormatFrame(File &file, SecretChatLogChain &chain) {
	auto salt = QByteArray(kChainSaltSize, Qt::Uninitialized);
	{
		auto random = bytes::vector(kChainSaltSize);
		bytes::set_random(random);
		memcpy(salt.data(), random.data(), kChainSaltSize);
	}
	chain.prev = HmacSha256(ConstSpan(_macKey), ConstSpan(salt));
	auto payload = QByteArray();
	payload.reserve(sizeof(kLogFormatVersion) + kChainSaltSize);
	payload.append(
		reinterpret_cast<const char*>(&kLogFormatVersion),
		sizeof(kLogFormatVersion));
	payload.append(salt);
	return WriteFrame(
		file,
		{
			.type = SecretChatLogOp::Type::Format,
			.key = 0,
			.payload = payload
		},
		chain);
}

bool SecretChatLog::WriteFrame(
		File &file,
		const SecretChatLogOp &op,
		SecretChatLogChain &chain) {
	const auto emptyOp = (op.type == SecretChatLogOp::Type::Remove)
		|| (op.type == SecretChatLogOp::Type::Clear);
	if (op.payload.size() > kMaxPayloadSize
		|| (op.payload.isEmpty() != emptyOp)) {
		LOG(("SecretChats Error: bad history log frame (size %1, op "
			"%2)."
			).arg(
				op.payload.size()
			).arg(int(op.type)));
		return false;
	}
	const auto header = FrameHeader{
		.op = qint32(op.type),
		.size = qint32(op.payload.size()),
		.key = op.key,
		.seq = chain.seq + 1,
	};
	const auto checksum = FrameChecksum(header, op.payload);
	const auto bodySize = BodySize(header.size);
	const auto frameSize = kHeaderSize + bodySize;
	auto body = QByteArray();
	body.resize(bodySize);
	const auto payloadAndCrcSize = int(header.size) + sizeof(checksum);
	memcpy(body.data(), op.payload.constData(), header.size);
	memcpy(body.data() + header.size, &checksum, sizeof(checksum));
	if (const auto pad = bodySize - payloadAndCrcSize - kMacSize) {
		auto random = bytes::vector(pad);
		bytes::set_random(random);
		memcpy(
			body.data() + payloadAndCrcSize + kMacSize,
			random.data(),
			pad);
	}
	const auto mac = FrameMac(
		_macKey,
		chain,
		header,
		body,
		payloadAndCrcSize);
	memcpy(
		body.data() + header.size + sizeof(checksum),
		mac.constData(),
		kMacSize);
	chain.prev = mac;
	chain.seq = header.seq;
	auto frame = QByteArray();
	frame.reserve(frameSize);
	frame.append(reinterpret_cast<const char*>(&header), sizeof(header));
	frame.append(body);
	return file.write(bytes::make_detached_span(frame));
}

void SecretChatLog::applyToCounters(const SecretChatLogOp &op) {
	++_frameCount;
	switch (op.type) {
	case SecretChatLogOp::Type::Append:
		++_liveCount;
		break;
	case SecretChatLogOp::Type::Update:
	case SecretChatLogOp::Type::Format:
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
	QFile::remove(ready);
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
	auto chain = _chain;
	if (!writeFormatFrame(fresh, chain)) {
		fresh.close();
		QFile::remove(ready);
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
		if (!WriteFrame(fresh, op, chain)) {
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
	} else {
		SyncDirectoryToDisk(_path);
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

void SecretChatLog::readFloor() {
	_hadFloor = false;
	_floor = {};
	auto file = QFile(AnchorPath(_path));
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto data = file.readAll();
	if (data.size() != kAnchorBodySize + kMacSize) {
		return;
	}
	const auto tag = data.mid(kAnchorBodySize);
	if (tag != HmacSha256(
			ConstSpan(_anchorKey),
			ConstSpan(data.left(kAnchorBodySize)))) {
		LOG(
			("SecretChats Error: history log '%1' anchor "
				"damaged, ignoring."
			).arg(_path));
		return;
	}
	memcpy(&_floor.seq, data.constData(), sizeof(_floor.seq));
	_floor.mac = data.mid(sizeof(_floor.seq), kMacSize);
	_hadFloor = true;
}

void SecretChatLog::resetAnchor() {
	_hadFloor = false;
	_floor = {};
	QFile::remove(AnchorPath(_path));
	QFile::remove(JournalPath(_path));
	_hadJournal = false;
	_journalSeq = 0;
	_journalCount = 0;
	_journalTag = QByteArray(kMacSize, char(0));
}

void SecretChatLog::readJournal() {
	_hadJournal = false;
	_journalSeq = 0;
	_journalCount = 0;
	_journalMac = {};
	_journalTag = QByteArray(kMacSize, char(0));
	auto file = QFile(JournalPath(_path));
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	auto seq = int64();
	auto mac = QByteArray();
	while (true) {
		const auto entry = file.read(kJournalEntrySize);
		if (entry.size() != kJournalEntrySize) {
			break; // torn tail: the entries before it still stand
		}
		const auto body = entry.left(kAnchorBodySize);
		const auto tag = HmacSha256(
			ConstSpan(_journalTag),
			ConstSpan(body));
		if (entry.mid(kAnchorBodySize) != tag) {
			break;
		}
		memcpy(&seq, body.constData(), sizeof(seq));
		if (seq <= _journalSeq) {
			break;
		}
		mac = body.mid(sizeof(seq), kMacSize);
		_journalTag = tag;
		_journalSeq = seq;
		_journalMac = mac;
		++_journalCount;
	}
	if (_journalCount > 0) {
		_hadJournal = true;
	}
	if (_journalCount > kJournalMaxEntries) {
		compactJournal();
	}
}

void SecretChatLog::appendJournalEntry() {
	auto file = QFile(JournalPath(_path));
	if (!file.open(QIODevice::Append)) {
		LOG(
			("SecretChats Error: could not append to the journal "
				"of '%1'."
			).arg(_path));
		return;
	}
	auto entry = QByteArray();
	entry.resize(kJournalEntrySize);
	memcpy(entry.data(), &_chain.seq, sizeof(_chain.seq));
	memcpy(
		entry.data() + sizeof(_chain.seq),
		_chain.prev.constData(),
		kMacSize);
	const auto tag = HmacSha256(
		ConstSpan(_journalTag),
		ConstSpan(entry.left(kAnchorBodySize)));
	memcpy(entry.data() + kAnchorBodySize, tag.constData(), kMacSize);
	if (file.write(entry) != entry.size()) {
		LOG(("SecretChats Error: could not write the journal of '%1'."
			).arg(_path));
		return;
	}
	_journalTag = tag;
	_journalSeq = _chain.seq;
	_journalMac = _chain.prev;
	++_journalCount;
	_hadJournal = true;
}

void SecretChatLog::compactJournal() {
	const auto target = JournalPath(_path);
	const auto temp = target + QLatin1Char('t');
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			return;
		}
		auto entry = QByteArray();
		entry.resize(kJournalEntrySize);
		auto seq = _journalSeq;
		memcpy(entry.data(), &seq, sizeof(seq));
		memcpy(
			entry.data() + sizeof(seq),
			_journalMac.constData(),
			kMacSize);
		auto tag = QByteArray(kMacSize, char(0));
		const auto next = HmacSha256(
			ConstSpan(tag),
			ConstSpan(entry.left(kAnchorBodySize)));
		memcpy(
			entry.data() + kAnchorBodySize,
			next.constData(),
			kMacSize);
		if (file.write(entry) != entry.size() || !SyncFile(file)) {
			file.remove();
			return;
		}
		file.close();
	}
	QFile::remove(target);
	if (!QFile::rename(temp, target)) {
		QFile::remove(temp);
		return;
	}
	SyncDirectoryToDisk(_path);
	_journalTag = QByteArray(kMacSize, char(0));
	_journalCount = 1;
}

bool SecretChatLog::storeAnchor() {
	const auto target = AnchorPath(_path);
	const auto temp = target + QLatin1Char('t');
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			return false;
		}
		auto data = QByteArray();
		data.resize(kAnchorBodySize + kMacSize);
		memcpy(data.data(), &_chain.seq, sizeof(_chain.seq));
		memcpy(
			data.data() + sizeof(_chain.seq),
			_chain.prev.constData(),
			kMacSize);
		const auto tag = HmacSha256(
			ConstSpan(_anchorKey),
			ConstSpan(data.left(kAnchorBodySize)));
		memcpy(
			data.data() + kAnchorBodySize,
			tag.constData(),
			kMacSize);
		if (file.write(data) != data.size() || !SyncFile(file)) {
			file.remove();
			return false;
		}
		file.close();
	}
	if (!ReplaceFileAtomic(temp, target)) {
		QFile::remove(temp);
		return false;
	}
	SyncDirectoryToDisk(_path);
	_hadFloor = true;
	_floor = { .seq = _chain.seq, .mac = _chain.prev };
	return true;
}

} // namespace Storage::details
