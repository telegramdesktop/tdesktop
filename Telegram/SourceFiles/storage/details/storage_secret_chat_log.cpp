/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_log.h"

#include "base/crc32hash.h"
#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_log_batch.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <unordered_map>

#ifdef Q_OS_WIN
#include <io.h>
#include <windows.h>
#else // Q_OS_WIN
#include <fcntl.h>
#include <unistd.h>
#endif // Q_OS_WIN

namespace Storage::details {
namespace {

constexpr auto kBlockSize = int64(CtrState::kBlockSize);

constexpr auto kCompactThreshold = int64(128);

constexpr auto kLogFormatVersion = qint32(1);
constexpr auto kHeaderSize = int64(32);
constexpr auto kMacSize = int64(32);
constexpr auto kChainSaltSize = int64(32);
constexpr auto kAnchorBodySize = int64(8) + kMacSize; // seq + mac
constexpr auto kJournalEntrySize = kAnchorBodySize + kMacSize; // + tag
constexpr auto kJournalMaxEntries = 256;

constexpr auto kCatalogStep = int64(64);
constexpr auto kCatalogBodySize = int64(8)
	+ int64(8)
	+ kMacSize
	+ int64(8)
	+ int64(8)
	+ int64(8)
	+ int64(8);
constexpr auto kCatalogEntrySize = kCatalogBodySize + kMacSize;
constexpr auto kCatalogMaxEntries = int64(1) << 16;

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

[[nodiscard]] QString CatalogPath(const QString &path) {
	return path + 'i';
}

[[nodiscard]] QString CatalogTempPath(const QString &path) {
	return path + u"it"_q;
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

template <typename Entry>
void WipePayloads(std::vector<Entry> &entries) {
	for (auto &entry : entries) {
		SecretChats::WipeAndClear(entry.payload);
	}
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

[[nodiscard]] QByteArray JournalTag(
		const QByteArray &key,
		const QByteArray &prev,
		const QByteArray &body) {
	auto data = QByteArray();
	data.reserve(prev.size() + body.size());
	data.append(prev);
	data.append(body);
	return HmacSha256(ConstSpan(key), ConstSpan(data));
}

[[nodiscard]] bool SyncFile(QFile &file) {
	if (!file.flush()) {
		return false;
	}
#ifdef Q_OS_WIN
	const auto handle = HANDLE(_get_osfhandle(file.handle()));
	return handle != INVALID_HANDLE_VALUE
		&& FlushFileBuffers(
		handle) != 0;
#else // Q_OS_WIN
	return ::fsync(file.handle()) == 0;
#endif // Q_OS_WIN
}

} // namespace

int64 SecretChatLog::ReplayResult::liveCount() const {
	auto result = int64();
	for (const auto &entry : live) {
		if (!entry.payload.isEmpty()) {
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
, _catalogKey(DeriveKey(
	_key,
	"tprivate secret chat log catalog v2 " + role))
, _journalKey(DeriveKey(
	_key,
	"tprivate secret chat log journal v2 " + role))
, _journalTag(kMacSize, char(0)) {
}

SecretChatLog::~SecretChatLog() {
	close();
	SecretChats::WipeAndClear(_macKey);
	SecretChats::WipeAndClear(_anchorKey);
	SecretChats::WipeAndClear(_catalogKey);
	SecretChats::WipeAndClear(_journalKey);
	SecretChats::WipeAndClear(_journalTag);
	SecretChats::WipeAndClear(_journalMac);
	SecretChats::WipeAndClear(_catalogTag);
	SecretChats::WipeAndClear(_chain.prev);
	SecretChats::WipeAndClear(_synced.prev);
	SecretChats::WipeAndClear(_floor.mac);
	bytes::set_with_const(
		bytes::make_span(const_cast<bytes::vector &>(_key.data())),
		gsl::byte());
}

std::vector<QByteArray> SecretChatLog::readAll() {
	auto replayed = openAndReplay();
	if (!replayed) {
		return {};
	}
	auto result = std::vector<QByteArray>();
	result.reserve(replayed->live.size());
	for (const auto &entry : replayed->live) {
		if (!entry.payload.isEmpty()) {
			result.push_back(entry.payload);
		}
	}
	if (_autoCompact && (compactRequired() || _removedPending)) {
		compact(std::move(*replayed));
	}
	return result;
}

std::vector<SecretChatLogEntry> SecretChatLog::readAllEntries(
	bool *complete) {
	if (complete) {
		*complete = false;
		if (!_file.isOpen() && !QFile::exists(CorruptPath(_path))) {
			_detached = false;
		}
	}
	auto replayed = openAndReplay();
	if (!replayed) {
		return {};
	}
	if (complete) {
		*complete = !_freshGeneration
			&& !QFile::exists(
			CorruptPath(
			_path));
	}
	auto result = std::vector<SecretChatLogEntry>();
	if (_autoCompact && (compactRequired() || _removedPending)) {
		result.reserve(replayed->live.size());
		for (const auto &entry : replayed->live) {
			if (!entry.payload.isEmpty()) {
				result.push_back(entry);
			}
		}
		compact(std::move(*replayed), &result);
		return result;
	}
	result.reserve(replayed->live.size());
	for (auto &entry : replayed->live) {
		if (!entry.payload.isEmpty()) {
			result.push_back(std::move(entry));
		}
	}
	return result;
}

bool SecretChatLog::contains(qint64 key) {
	return ensureOpenedForWrite() && _liveSequences.contains(key);
}

std::optional<QByteArray> SecretChatLog::readAt(
		const SecretChatLogLocation &location,
		std::optional<qint64> expectedKey) {
	if (_detached || !location.valid()) {
		return std::nullopt;
	}
	if ((location.offset % kBlockSize) != 0) {
		return std::nullopt;
	}
	if (!_opened && !ensureOpenedForWrite()) {
		return std::nullopt;
	}
	auto payload = QByteArray();
	auto op = qint32();
	auto key = qint64();
	if (!readFrame(
		location.offset,
		location,
		&payload,
		nullptr,
		&op,
		&key)) {
		return std::nullopt;
	}
	using Type = SecretChatLogOp::Type;
	if (op == qint32(Type::AppendBatch)) {
		auto records = std::vector<SecretChatLogBatchEntry>();
		const auto wipe = gsl::finally([&] {
			SecretChats::WipeAndClear(payload);
			WipePayloads(records);
		});
		if (!expectedKey) {
			return std::nullopt;
		}
		const auto i = _liveSequences.find(*expectedKey);
		if (i == end(_liveSequences)
			|| i->second != location.seq
			|| !DecodeBatch(payload, &records)) {
			return std::nullopt;
		}
		for (auto j = records.rbegin(); j != records.rend(); ++j) {
			if (j->key == *expectedKey) {
				if (j->payload.isEmpty()) {
					return std::nullopt;
				}
				return std::move(j->payload);
			}
		}
		return std::nullopt;
	}
	if ((op != qint32(Type::Append) && op != qint32(Type::Update))
		|| (expectedKey.value_or(0) && key != *expectedKey)) {
		return std::nullopt;
	}
	return payload;
}

std::vector<SecretChatLogLocation> SecretChatLog::write(
		const std::vector<SecretChatLogOp> &ops,
		bool *ok) {
	auto locations = std::vector<SecretChatLogLocation>(ops.size());
	if (ok) {
		*ok = false;
	}
	if (!ensureOpenedForWrite()) {
		return locations;
	}
	if (_tornTail && !rebuildTornTail()) {
		LOG(("SecretChats Error: could not rebuild torn tail of "
			"'%1', "
			"dropping the batch.").arg(_path));
		return locations;
	}
	if (!_hadFloor && !storeAnchor()) {
		LOG(("SecretChats Error: could not store the anchor of '%1', "
			"dropping the batch.").arg(_path));
		return locations;
	}
	if (_floorStuck) {
		if (!storeAnchor()) {
			LOG(("SecretChats Error: could not raise the floor "
				"of '%1', "
				"dropping the batch.").arg(_path));
			return locations;
		}
		_floorStuck = false;
	}
	if (!_file.seek(_file.size())) {
		LOG(("SecretChats Error: could not seek to the end of '%1', "
			"dropping the batch.").arg(_path));
		return locations;
	}
	const auto chainAtEntry = _chain.seq;
	const auto syncedAtEntry = _synced.seq;
	const auto swapsAtEntry = _swapCount;
	auto cleared = false;
	auto compacted = true;
	auto appended = true;
	for (auto i = 0; i != int(ops.size()); ++i) {
		const auto &op = ops[i];
		if (!FrameOpValid(op)) {
			LOG(("SecretChats Error: bad history log op (size "
				"%1, type %2) "
				"dropped for '%3'.").arg(
					op.payload.size()
				).arg(
					int(op.type)
				).arg(_path));
			appended = false;
			continue;
		}
		const auto before = SecretChatLogLocation{
			.offset = _file.offset(),
			.seq = _chain.seq + 1,
			.mac = _chain.prev,
		};
		if ((_frameCount > 0)
			&& (_frameCount % kCatalogStep == 0)) {
			appendCatalogEntry({
				.offset = before.offset,
				.seq = before.seq,
				.mac = before.mac,
				.frames = _frameCount,
				.records = _recordCount,
				.live = _liveCount,
			});
		}
		if (!WriteFrame(_file, op, _chain)) {
			LOG(
				("SecretChats Error: could not append to "
					"history log '%1'."
				).arg(_path));
			appended = false;
			_tornTail = true;
			break;
		}
		const auto emptyOp
			= (op.type == SecretChatLogOp::Type::Remove)
			|| (op.type == SecretChatLogOp::Type::Clear);
		if (!emptyOp) {
			locations[i] = before;
		}
		applyToCounters(op);
		if (op.type == SecretChatLogOp::Type::Clear) {
			cleared = true;
		}
	}
	const auto flushed = _file.flush();
	const auto reachedDisk = flushed && _durable && SyncPathToDisk(_path);
	if (!flushed || (_durable && !reachedDisk)) {
		LOG(("SecretChats Error: could not sync log '%1' to disk."
			).arg(_path));
	}
	if (_durable && !reachedDisk) {
		_tornTail = true;
	} else if (!flushed) {
		_tornTail = true;
	} else if (reachedDisk && (syncedAtEntry == chainAtEntry)) {
		_synced = _chain;
	}
	if (reachedDisk
		&& (_chain.seq == _synced.seq)
		&& (_chain.seq > _journalSeq)
		&& !appendJournalEntry()
		&& !storeAnchor()) {
		_floorStuck = true;
	} else if (reachedDisk
		&& !_tornTail
		&& (_chain.seq > _journalSeq)
		&& (_chain.seq > _floor.seq)
		&& !storeAnchor()) {
		_floorStuck = true;
	}
	if (_tornTail) {
		(void)rebuildTornTail();
	} else if (cleared) {
		compacted = compactFromDisk(true);
	} else if (_autoCompact && (compactRequired() || _removedPending)) {
		compacted = compactFromDisk();
	}
	if (_swapCount != swapsAtEntry) {
		locations = resolveLocations(ops);
	}
	if (ok) {
		*ok = appended
			&& flushed
			&& (!_durable || reachedDisk)
			&& (!cleared || compacted);
	}
	return locations;
}

std::vector<SecretChatLogLocation> SecretChatLog::resolveLocations(
		const std::vector<SecretChatLogOp> &ops) {
	auto result = std::vector<SecretChatLogLocation>(ops.size());
	auto replayed = openAndReplay();
	if (!replayed) {
		return result;
	}
	const auto wipeReplay = gsl::finally([&] {
		WipePayloads(replayed->live);
	});
	auto index = std::unordered_map<qint64, const SecretChatLogEntry*>();
	index.reserve(replayed->live.size());
	for (const auto &entry : replayed->live) {
		if (!entry.payload.isEmpty()) {
			index.emplace(entry.key, &entry);
		}
	}
	const auto locate = [&](qint64 key, const QByteArray &payload) {
		const auto i = index.find(key);
		return (i != index.end() && i->second->payload == payload)
			? i->second->location
			: SecretChatLogLocation();
	};
	for (auto i = 0; i != int(ops.size()); ++i) {
		const auto &op = ops[i];
		if ((op.type == SecretChatLogOp::Type::Append)
			|| (op.type == SecretChatLogOp::Type::Update)) {
			result[i] = locate(op.key, op.payload);
		} else if (op.type == SecretChatLogOp::Type::AppendBatch) {
			auto batch = std::vector<SecretChatLogBatchEntry>();
			if (!DecodeBatch(op.payload, &batch)) {
				continue;
			}
			for (const auto &entry : batch) {
				const auto location = locate(
					entry.key,
					entry.payload);
				if (location.valid()) {
					result[i] = location;
					break;
				}
			}
		}
	}
	return result;
}

void SecretChatLog::setAutoCompact(bool enabled) {
	_autoCompact = enabled;
}

void SecretChatLog::setDurable(bool enabled) {
	_durable = enabled;
}

std::vector<SecretChatLogEntry> SecretChatLog::compactNow(
		bool force,
		bool *ok) {
	auto written = std::vector<SecretChatLogEntry>();
	if (ok) {
		*ok = false;
	}
	if (!ensureOpenedForWrite()) {
		return written;
	}
	const auto changed = _locationsChanged;
	if (!force && !changed && !compactRequired()) {
		if (ok) {
			*ok = true;
		}
		return written;
	}
	auto replayed = openAndReplay();
	if (!replayed) {
		return written;
	}
	const auto wipeReplay = gsl::finally([&] {
		WipePayloads(replayed->live);
	});
	if (force || replayed->records != replayed->liveCount()) {
		if (!compact(std::move(*replayed), &written)) {
			return written;
		}
	} else {
		written.reserve(replayed->live.size());
		for (auto &entry : replayed->live) {
			if (!entry.payload.isEmpty()) {
				written.push_back(std::move(entry));
			}
		}
	}
	_locationsChanged = false;
	if (ok) {
		*ok = true;
	}
	return written;
}

void SecretChatLog::close() {
	_file.close();
	_catalogFile.close();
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
	const auto wipeReplay = gsl::finally([&] {
		WipePayloads(replayed->live);
	});
	if (_autoCompact && (compactRequired() || _removedPending)) {
		compact(std::move(*replayed));
	}
	return _opened;
}

bool SecretChatLog::ensureOpenedForWrite() {
	if (_opened) {
		return true;
	}
	if (_detached) {
		return false;
	}
	readFloor();
	readJournal();
	if (_hadFloor
		&& _hadJournal
		&& (_floor.seq == _journalSeq)
		&& !EqualBytes(_floor.mac, _journalMac)) {
		return ensureOpened();
	} else if (_hadJournal
		&& (!_hadFloor || (_journalSeq > _floor.seq))) {
		_floor = { .seq = _journalSeq, .mac = _journalMac };
		_hadFloor = true;
	}
	if (!_file.isOpen() && !openFile()) {
		_detached = true;
		return false;
	}
	if (_file.size() == 0) {
		return ensureOpened();
	}
	if (!recoverTailFromCatalog()) {
		auto replayed = openAndReplay();
		if (!replayed) {
			return false;
		}
		WipePayloads(replayed->live);
		return true;
	}
	if (!checkFloor()) {
		return ensureOpened();
	}
	if (_hadFloor && (_floor.seq > _synced.seq)) {
		_synced = { .prev = _floor.mac, .seq = _floor.seq };
	}
	_opened = true;
	if (_freshGeneration
		|| !_hadFloor
		|| ((_chain.seq > _floor.seq)
			&& (_chain.seq <= _synced.seq))) {
		if (!storeAnchor()) {
			LOG(
				("SecretChats Error: could not store the "
					"anchor of '%1'."
				).arg(_path));
		}
	}
	return true;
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
		&& !EqualBytes(_floor.mac, _journalMac)) {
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
		&& !checkFloor()) {
		LOG(("SecretChats Error: history log '%1' truncated behind "
			"the "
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
		WipePayloads(replayed->live);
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
		WipePayloads(replayed->live);
		replayed = ReplayResult{ .frames = _chain.seq };
	}
	if (!_freshGeneration && _hadFloor && (_floor.seq > _synced.seq)) {
		_synced = { .prev = _floor.mac, .seq = _floor.seq };
	}
	_frameCount = replayed->frames;
	_recordCount = replayed->records;
	_liveCount = replayed->liveCount();
	_opened = true;
	if (_freshGeneration
		|| !_hadFloor
		|| ((_chain.seq > _floor.seq)
			&& (_chain.seq <= _synced.seq))) {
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

bool SecretChatLog::checkFloor() const {
	if (_freshGeneration) {
		return true;
	}
	if (_hadFloor
		&& ((_chain.seq < _floor.seq)
			|| ((_chain.seq == _floor.seq)
				&& !EqualBytes(_chain.prev, _floor.mac)))) {
		return false;
	}
	if (!_hadFloor && (_chain.seq > 1)) {
		return false;
	}
	return true;
}

bool SecretChatLog::openFile() {
	if (!QFile::exists(_path) && QFile::exists(CompactPath(_path))) {
#ifdef TDESKTOP_TEST_SECRET_LOG_RESTORE
		const auto move = std::exchange(_nextRestoreMove, File::Move);
#else
		const auto move = File::Move;
#endif
		if (!move(CompactPath(_path), _path)) {
			LOG(("SecretChats Error: could not restore the "
				"compacted "
				"history log '%1'.").arg(CompactPath(_path)));
			return false;
		}
	}
	const auto existed = QFile::exists(_path);
	const auto result = _file.open(_path, File::Mode::ReadAppend, _key);
	if (result == File::Result::Success) {
		_freshGeneration = (!existed || (_file.size() == 0))
			&& !_hadFloor
			&& !_hadJournal;
		return _file.seek(_file.size());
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
	return (_file.open(_path, File::Mode::ReadAppend, _key)
		== File::Result::Success)
		&& _file.seek(_file.size());
}

auto SecretChatLog::replay() -> std::optional<ReplayResult> {
	if (!_file.seek(0)) {
		return std::nullopt;
	}
	auto result = ReplayResult();
	_removedPending = false;
	if (_file.size() == 0) {
		if ((_hadFloor || _hadJournal) && !_freshGeneration) {
			_chain = {};
			_tornTail = false;
			return result;
		}
		resetAnchor();
		resetCatalog();
		_liveSequences.clear();
		auto chain = SecretChatLogChain{};
		if (!writeFormatFrame(_file, chain)) {
			return std::nullopt;
		}
		_chain = chain;
		_tornTail = false;
		if (!_file.flush() || !SyncPathToDisk(_path)) {
			LOG(("SecretChats Error: could not sync fresh log "
				"'%1' to disk."
				).arg(_path));
		} else {
			_synced = chain;
		}
		result.frames = _chain.seq;
		return result;
	}
	auto index = std::unordered_map<qint64, size_t>();
	auto body = QByteArray();
	const auto wipeBody = gsl::finally([&] {
		SecretChats::WipeAndClear(body);
	});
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
	auto frameIndex = int64(0);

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
		const auto failAt = [&](const char *check) {
			LOG(("SecretChats Error: history log '%1' "
				"frame %2 at %3 "
				"(op %4, size %5, seq %6) failed %7."
				).arg(_path)
				.arg(frameIndex)
				.arg(frameStart)
				.arg(header.op)
				.arg(header.size)
				.arg(header.seq)
				.arg(check));
			failTamper();
		};
		++frameIndex;
		if (!chain && (header.op != qint32(Type::Format))) {
			failAt("the leading format");
			break;
		}
		const auto type = static_cast<Type>(header.op);
		const auto known = (header.op >= qint32(Type::Append))
			&& (header.op <= qint32(Type::AppendBatch));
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
			torn = true;
			break;
		}
		if (frameStart + kHeaderSize + bodySize > size) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		SecretChats::WipeAndClear(body);
		body.resize(bodySize);
		if (_file.read(bytes::make_detached_span(body)) != bodySize) {
			if (!rollbackToTail(frameStart)) {
				return std::nullopt;
			}
			torn = true;
			break;
		}
		auto payload = QByteArray(body.constData(), header.size);
		const auto wipePayload = gsl::finally([&] {
			SecretChats::WipeAndClear(payload);
		});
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
			failAt("the checksum");
			break;
		}
		if (first) {
			auto version = qint32();
			if (header.size != sizeof(version) + kChainSaltSize) {
				failAt("the format size");
				break;
			}
			memcpy(
				&version,
				payload.constData(),
				sizeof(version));
			if (version != kLogFormatVersion) {
				failAt("the format version");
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
		if (!EqualBytes(
			storedMac,
			FrameMac(
			_macKey,
			*chain,
			header,
			body,
				header.size + sizeof(storedChecksum)))) {
			failAt("the chain mac");
			break;
		}
		if (!first && (header.seq != chain->seq + 1)) {
			failAt("the sequence");
			break;
		}
		const auto before = SecretChatLogLocation{
			.offset = frameStart,
			.seq = header.seq,
			.mac = chain->prev,
		};
		chain->prev = storedMac;
		chain->seq = header.seq;
		++result.frames;
		const auto applyRecord = [&](
				qint64 key,
				QByteArray data,
				const SecretChatLogLocation &location) {
			const auto i = index.find(key);
			if (i != end(index)) {
				SecretChats::WipeAndClear(
					result.live[i->second].payload);
				result.live[i->second].payload = std::move(
					data);
				result.live[i->second].location = location;
			} else {
				index.emplace(key, result.live.size());
				result.live.push_back({
					.key = key,
					.payload = std::move(data),
					.location = location,
				});
			}
		};
		switch (type) {
		case Type::Format:
			break;
		case Type::Append:
		case Type::Update:
			applyRecord(header.key, std::move(payload), before);
			++result.records;
			break;
		case Type::AppendBatch: {
			auto records = std::vector<SecretChatLogBatchEntry>();
			if (!DecodeBatch(payload, &records)) {
				LOG(("SecretChats Error: history log "
					"'%1' has an "
					"unreadable batch frame %2.").arg(
						_path
					).arg(header.seq));
				outcome = Outcome::Tamper;
				break;
			}
			for (auto &record : records) {
				applyRecord(
					record.key,
					std::move(record.payload),
					before);
				++result.records;
			}
		} break;
		case Type::Remove: {
			const auto i = index.find(header.key);
			if (i != end(index)) {
				if (!result.live[i->second].payload.isEmpty()) {
					_removedPending = true;
				}
				SecretChats::WipeAndClear(
					result.live[i->second].payload);
				result.live[i->second].location = {};
				index.erase(i);
			}
		} break;
		case Type::Clear:
			if (result.liveCount()) {
				_removedPending = true;
			}
			WipePayloads(result.live);
			result.live.clear();
			index.clear();
			break;
		}
		if (outcome != Outcome::Ok) {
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
		WipePayloads(result.live);
		result = ReplayResult{ .frames = _chain.seq };
		return result;
	}
	_liveSequences.clear();
	_liveSequences.reserve(index.size());
	for (const auto &entry : result.live) {
		if (!entry.payload.isEmpty()) {
			_liveSequences.emplace(entry.key, entry.location.seq);
		}
	}
	_chain = *chain;
	_tornTail = torn;
	return result;
}

bool SecretChatLog::readFrame(
		int64 offset,
		const SecretChatLogLocation &location,
		QByteArray *payload,
		SecretChatLogLocation *next,
		qint32 *op,
		qint64 *key) {
	if (!_file.seek(offset)) {
		return false;
	}
	auto header = FrameHeader();
	const auto headerBytes = bytes::object_as_span(&header);
	if (_file.read(headerBytes) != headerBytes.size()) {
		return false;
	}
	using Type = SecretChatLogOp::Type;
	const auto type = static_cast<Type>(header.op);
	const auto known = (header.op >= qint32(Type::Append))
		&& (header.op <= qint32(Type::AppendBatch));
	const auto emptyOp = (type == Type::Remove) || (type == Type::Clear);
	const auto sane = known
		&& (header.size >= 0)
		&& (header.size <= kMaxPayloadSize)
		&& (header.seq > 0)
		&& (header.reserved == 0)
		&& (emptyOp == !header.size)
		&& (header.seq == location.seq);
	if (!sane) {
		return false;
	}
	const auto bodySize = BodySize(header.size);
	if (offset + kHeaderSize + bodySize > _file.size()) {
		return false;
	}
	auto body = QByteArray();
	const auto wipeBody = gsl::finally([&] {
		SecretChats::WipeAndClear(body);
	});
	body.resize(bodySize);
	if (_file.read(bytes::make_detached_span(body)) != bodySize) {
		return false;
	}
	auto storedChecksum = qint32();
	memcpy(
		&storedChecksum,
		body.constData() + header.size,
		sizeof(storedChecksum));
	auto storedMac = QByteArray(
		body.constData() + header.size + sizeof(storedChecksum),
		kMacSize);
	if (storedChecksum != FrameChecksum(header, body.left(header.size))) {
		return false;
	}
	const auto chain = SecretChatLogChain{
		.prev = location.mac,
		.seq = location.seq - 1,
	};
	if (!EqualBytes(
		storedMac,
		FrameMac(
		_macKey,
		chain,
		header,
		body,
			header.size + sizeof(storedChecksum)))) {
		return false;
	}
	if (payload) {
		*payload = body.left(header.size);
	}
	if (next) {
		*next = {
			.offset = offset + kHeaderSize + bodySize,
			.seq = header.seq,
			.mac = storedMac,
		};
	}
	if (op) {
		*op = header.op;
	}
	if (key) {
		*key = header.key;
	}
	return true;
}

bool SecretChatLog::recoverTailFromCatalog() {
	auto entries = readCatalog();
	if (entries.empty()) {
		return false;
	}
	for (auto i = entries.rbegin(); i != entries.rend(); ++i) {
		const auto &entry = *i;
		const auto emptyLive = (entry.live == 0);
		if (!emptyLive
			|| entry.offset < 0
			|| entry.offset >= _file.size()) {
			continue;
		}
		const auto location = SecretChatLogLocation{
			.offset = entry.offset,
			.seq = entry.seq,
			.mac = entry.mac,
		};
		auto payload = QByteArray();
		const auto wipePayload = gsl::finally([&] {
			SecretChats::WipeAndClear(payload);
		});
		auto after = SecretChatLogLocation();
		auto op = qint32();
		auto key = qint64();
		if (!readFrame(
				entry.offset,
				location,
				&payload,
				&after,
				&op,
				&key)) {
			continue;
		}
		auto chain
			= SecretChatLogChain{
				.prev = after.mac,
				.seq = after.seq
			};
		auto frames = entry.frames + 1;
		auto records = entry.records;
		auto live = entry.live;
		auto removedPending = false;
		const auto liveBeforeEntry = live;
		auto liveSequences = std::unordered_map<qint64, int64>();
		using Type = SecretChatLogOp::Type;
		if (!ApplyCounters(
				static_cast<Type>(op),
				key,
				payload,
				location.seq,
				liveSequences,
				live,
				records)) {
			continue;
		}
		if (((op == qint32(Type::Remove)) || (op == qint32(Type::Clear)))
			&& (liveBeforeEntry > live)) {
			removedPending = true;
		}
		auto offset = after.offset;
		auto ok = true;
		while (offset < _file.size()) {
			auto next = SecretChatLogLocation();
			auto nextOp = qint32();
			auto nextKey = qint64();
			const auto before = SecretChatLogLocation{
				.offset = offset,
				.seq = chain.seq + 1,
				.mac = chain.prev,
			};
			if (!readFrame(
					offset,
					before,
					&payload,
					&next,
					&nextOp,
					&nextKey)) {
				ok = false;
				break;
			}
			chain = { .prev = next.mac, .seq = next.seq };
			offset = next.offset;
			++frames;
			const auto liveBefore = live;
			if (!ApplyCounters(
					static_cast<Type>(nextOp),
					nextKey,
					payload,
					before.seq,
					liveSequences,
					live,
					records)) {
				ok = false;
				break;
			}
			if (((nextOp == qint32(Type::Remove))
				|| (nextOp == qint32(Type::Clear)))
				&& (liveBefore > live)) {
				removedPending = true;
			}
		}
		if (!ok) {
			continue;
		}
		_chain = chain;
		_frameCount = frames;
		_liveCount = live;
		_recordCount = records;
		_liveSequences = std::move(liveSequences);
		_removedPending = removedPending;
		if (!_file.seek(_file.size())) {
			continue;
		}
		return true;
	}
	return false;
}

bool SecretChatLog::restartFresh() {
	_file.close();
	QFile::remove(_path);
	QFile::remove(CompactPath(_path));
	resetAnchor();
	resetCatalog();
	_locationsChanged = true;
	_freshGeneration = true;
	++_swapCount;
	_liveSequences.clear();
	if (!openFile()) {
		_detached = true;
		return false;
	}
	auto chain = SecretChatLogChain{};
	if (!writeFormatFrame(_file, chain)) {
		_detached = true;
		return false;
	}
	if (!_file.flush() || !SyncPathToDisk(_path)) {
		LOG(
			("SecretChats Error: could not sync fresh log '%1' "
				"to disk."
			).arg(_path));
	} else {
		_synced = chain;
	}
	_chain = chain;
	_tornTail = false;
	_floorStuck = false;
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
	if (!FrameOpValid(op)) {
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
	const auto wipeBody = gsl::finally([&] {
		SecretChats::WipeAndClear(body);
	});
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
	auto frame = QByteArray();
	frame.reserve(frameSize);
	const auto wipeFrame = gsl::finally([&] {
		SecretChats::WipeAndClear(frame);
	});
	frame.append(reinterpret_cast<const char*>(&header), sizeof(header));
	frame.append(body);
	if (!file.write(bytes::make_detached_span(frame))) {
		return false;
	}
	chain.prev = mac;
	chain.seq = header.seq;
	return true;
}

void SecretChatLog::applyToCounters(const SecretChatLogOp &op) {
	++_frameCount;
	const auto liveBefore = _liveCount;
	ApplyCounters(
		op.type,
		op.key,
		op.payload,
		_chain.seq,
		_liveSequences,
		_liveCount,
		_recordCount);
	if (((op.type == SecretChatLogOp::Type::Remove)
		|| (op.type == SecretChatLogOp::Type::Clear))
		&& (liveBefore > _liveCount)) {
		_removedPending = true;
	}
}

bool SecretChatLog::compactRequired() const {
	const auto stale = _recordCount - _liveCount;
	return stale >= std::max(_liveCount, kCompactThreshold);
}

bool SecretChatLog::compact(
		ReplayResult &&replayed,
		std::vector<SecretChatLogEntry> *written) {
	++_compactionAttempts;
	const auto packSize = std::clamp(_batchSize, 1, kMaxBatchRecords);
	auto pack = std::vector<SecretChatLogBatchEntry>();
	pack.reserve(packSize);
	auto packBytes = int64(kBatchHeaderSize);
	auto pending = std::vector<SecretChatLogEntry>();
	const auto wipeCompacted = gsl::finally([&] {
		WipePayloads(replayed.live);
		WipePayloads(pack);
		WipePayloads(pending);
	});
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
		return false;
	}
	auto chain = _chain;
	auto catalog = std::vector<CatalogEntry>();
	auto frames = int64(0);
	auto live = int64(0);
	const auto addCatalog = [&](int64 offset, int64 seq, QByteArray mac) {
		if (frames % kCatalogStep == 0) {
			catalog.push_back({
				.offset = offset,
				.seq = seq,
				.mac = std::move(mac),
				.frames = frames,
				.records = live,
				.live = live,
			});
		}
	};
	if (!writeFormatFrame(fresh, chain)) {
		fresh.close();
		QFile::remove(ready);
		return false;
	}
	++frames;
	const auto flushPack = [&] {
		const auto before = SecretChatLogLocation{
			.offset = fresh.offset(),
			.seq = chain.seq + 1,
			.mac = chain.prev,
		};
		addCatalog(before.offset, before.seq, before.mac);
		auto op = SecretChatLogOp{
			.type = SecretChatLogOp::Type::Append,
			.key = pack.front().key,
			.payload = pack.front().payload,
		};
		if (pack.size() > 1) {
			op.type = SecretChatLogOp::Type::AppendBatch;
			op.key = 0;
			op.payload = EncodeBatch(pack);
		}
		const auto wipeOp = gsl::finally([&] {
			SecretChats::WipeAndClear(op.payload);
		});
		if (!WriteFrame(fresh, op, chain)) {
			return false;
		}
		++frames;
		for (const auto &entry : pack) {
			++live;
			if (written) {
				pending.push_back({
					.key = entry.key,
					.payload = entry.payload,
					.location = before,
				});
			}
		}
		pack.clear();
		packBytes = int64(kBatchHeaderSize);
		return true;
	};
	for (const auto &entry : replayed.live) {
		if (entry.payload.isEmpty()) {
			continue;
		}
		const auto entryBytes = kBatchRecordSize
			+ int64(entry.payload.size());
		const auto overBytes = !pack.empty()
			&& (packBytes + entryBytes > int64(kMaxPayloadSize));
		if ((overBytes
			|| (int(
			pack.size()) == packSize))
			&& !flushPack()) {
			LOG(
				("SecretChats Error: could not write history "
					"log compaction "
				"'%1'.").arg(ready));
			fresh.close();
			QFile::remove(ready);
			return false;
		}
		pack.push_back(
			{ .key = entry.key, .payload = entry.payload });
		packBytes += entryBytes;
	}
	if (!pack.empty() && !flushPack()) {
		LOG(("SecretChats Error: could not write "
			"history log compaction "
			"'%1'.").arg(ready));
		fresh.close();
		QFile::remove(ready);
		return false;
	}
	if (!fresh.flush()) {
		LOG(("SecretChats Error: could not write history log "
			"compaction "
			"'%1'.").arg(ready));
		fresh.close();
		QFile::remove(ready);
		return false;
	}
	if (!SyncPathToDisk(ready)) {
		LOG(("SecretChats Error: could not sync log '%1' to disk."
			).arg(ready));
		fresh.close();
		QFile::remove(ready);
		return false;
	}
	fresh.close();
	_file.close();
	_opened = false;
	auto swapped = false;
	auto renameDurable = false;
	if (File::Move(ready, _path)) {
		swapped = true;
		++_swapCount;
		++_compactionSwaps;
		// Every new frame was fsynced before the swap.
		_synced = chain;
		if (written) {
			*written = std::move(pending);
		}
		_locationsChanged = true;
		const auto directorySynced = SyncDirectoryToDisk(_path);
		const auto catalogRewritten = rewriteCatalog(catalog);
		if (!catalogRewritten) {
			LOG(("SecretChats Error: could not rewrite the "
				"catalog of '%1'."
				).arg(_path));
		}
		renameDurable = directorySynced || catalogRewritten;
	} else {
		LOG(("SecretChats Error: could not swap history log '%1'."
			).arg(_path));
		_locationsChanged = true;
	}
	if (auto replayed = openAndReplay()) {
		WipePayloads(replayed->live);
	}
	if (!swapped) {
		QFile::remove(ready);
	}
	return renameDurable;
}

bool SecretChatLog::compactFromDisk(bool force) {
	auto replayed = openAndReplay();
	if (!replayed) {
		return false;
	}
	const auto wipeReplay = gsl::finally([&] {
		WipePayloads(replayed->live);
	});
	if (!force && (replayed->records == replayed->liveCount())) {
		return true;
	}
	return compact(std::move(*replayed));
}

bool SecretChatLog::rebuildTornTail() {
	_file.close();
	_opened = false;
	auto replayed = openAndReplay();
	if (!replayed) {
		return false;
	}
	const auto wipeReplay = gsl::finally([&] {
		WipePayloads(replayed->live);
	});
	if (_tornTail) {
		return false;
	}
	_compacting = true;
	_tornTail = !compact(std::move(*replayed));
	_compacting = false;
	return !_tornTail;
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
	if (!EqualBytes(
		tag,
		HmacSha256(
			ConstSpan(_anchorKey),
			ConstSpan(data.left(kAnchorBodySize))))) {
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
	_synced = {};
	QFile::remove(AnchorPath(_path));
	QFile::remove(JournalPath(_path));
	_hadJournal = false;
	_journalSeq = 0;
	_journalCount = 0;
	SecretChats::WipeAndClear(_journalTag);
	_journalTag = QByteArray(kMacSize, char(0));
}

void SecretChatLog::readJournal() {
	_hadJournal = false;
	_journalSeq = 0;
	_journalCount = 0;
	SecretChats::WipeAndClear(_journalMac);
	SecretChats::WipeAndClear(_journalTag);
	_journalTag = QByteArray(kMacSize, char(0));
	auto file = QFile(JournalPath(_path));
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	auto seq = int64();
	auto mac = QByteArray();
	auto tag = QByteArray();
	while (true) {
		const auto entry = file.read(kJournalEntrySize);
		if (entry.size() != kJournalEntrySize) {
			break; // torn tail: the entries before it still stand
		}
		const auto body = entry.left(kAnchorBodySize);
		SecretChats::WipeAndClear(tag);
		tag = JournalTag(_journalKey, _journalTag, body);
		if (!EqualBytes(entry.mid(kAnchorBodySize), tag)) {
			break;
		}
		memcpy(&seq, body.constData(), sizeof(seq));
		if (seq <= _journalSeq) {
			break;
		}
		SecretChats::WipeAndClear(mac);
		mac = body.mid(sizeof(seq), kMacSize);
		SecretChats::WipeAndClear(_journalTag);
		_journalTag = tag;
		_journalSeq = seq;
		SecretChats::WipeAndClear(_journalMac);
		_journalMac = mac;
		++_journalCount;
	}
	SecretChats::WipeAndClear(tag);
	SecretChats::WipeAndClear(mac);
	if (_journalCount > 0) {
		_hadJournal = true;
	}
	if (_journalCount > kJournalMaxEntries) {
		file.close();
		(void)compactJournal();
	}
}

bool SecretChatLog::appendJournalEntry() {
	auto file = QFile(JournalPath(_path));
	if (!file.open(QIODevice::Append)) {
		LOG(
			("SecretChats Error: could not append to the journal "
				"of '%1'."
			).arg(_path));
		return false;
	}
	auto entry = QByteArray();
	entry.resize(kJournalEntrySize);
	memcpy(entry.data(), &_chain.seq, sizeof(_chain.seq));
	memcpy(
		entry.data() + sizeof(_chain.seq),
		_chain.prev.constData(),
		kMacSize);
	const auto tag = JournalTag(
		_journalKey,
		_journalTag,
		entry.left(kAnchorBodySize));
	memcpy(entry.data() + kAnchorBodySize, tag.constData(), kMacSize);
	if (file.write(entry) != entry.size()) {
		LOG(("SecretChats Error: could not write the journal of '%1'."
			).arg(_path));
		return false;
	}
	SecretChats::WipeAndClear(_journalTag);
	_journalTag = tag;
	_journalSeq = _chain.seq;
	SecretChats::WipeAndClear(_journalMac);
	_journalMac = _chain.prev;
	++_journalCount;
	_hadJournal = true;
	return true;
}

bool SecretChatLog::compactJournal() {
	const auto target = JournalPath(_path);
	const auto temp = target + QLatin1Char('t');
	auto next = QByteArray();
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			return false;
		}
		auto entry = QByteArray();
		entry.resize(kJournalEntrySize);
		auto seq = _journalSeq;
		memcpy(entry.data(), &seq, sizeof(seq));
		memcpy(
			entry.data() + sizeof(seq),
			_journalMac.constData(),
			kMacSize);
		next = JournalTag(
			_journalKey,
			QByteArray(kMacSize, char(0)),
			entry.left(kAnchorBodySize));
		memcpy(
			entry.data() + kAnchorBodySize,
			next.constData(),
			kMacSize);
		if (file.write(entry) != entry.size() || !SyncFile(file)) {
			file.remove();
			return false;
		}
		file.close();
	}
	if (!ReplaceFileAtomic(temp, target)) {
		QFile::remove(temp);
		return false;
	}
	if (!SyncDirectoryToDisk(_path)) {
		LOG(("SecretChats Error: could not sync the journal "
			"directory "
			"of '%1'.").arg(_path));
		return false;
	}
	SecretChats::WipeAndClear(_journalTag);
	_journalTag = std::move(next);
	_journalCount = 1;
	return true;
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
	if (!SyncDirectoryToDisk(_path)) {
		LOG(("SecretChats Error: could not sync the anchor directory "
			"of '%1'.").arg(_path));
		return false;
	}
	_hadFloor = true;
	_floor = { .seq = _chain.seq, .mac = _chain.prev };
	return true;
}

void SecretChatLog::resetCatalog() {
	_catalogFile.close();
	SecretChats::WipeAndClear(_catalogTag);
	_catalogTag = QByteArray(kMacSize, char(0));
	_catalogCount = 0;
	QFile::remove(CatalogPath(_path));
	QFile::remove(CatalogTempPath(_path));
}

std::vector<SecretChatLog::CatalogEntry> SecretChatLog::readCatalog() {
	SecretChats::WipeAndClear(_catalogTag);
	_catalogTag = QByteArray(kMacSize, char(0));
	_catalogCount = 0;
	auto result = std::vector<CatalogEntry>();
	auto file = File();
	if (file.open(
			CatalogPath(_path),
			File::Mode::Read,
			_key) != File::Result::Success) {
		return result;
	}
	const auto size = file.size();
	if ((size % kCatalogEntrySize) != 0
		|| (size > kCatalogMaxEntries * kCatalogEntrySize)) {
		return result;
	}
	auto data = QByteArray();
	data.resize(size);
	if (size > 0
		&& file.read(bytes::make_detached_span(data)) != size) {
		return result;
	}
	auto offset = int64(0);
	while (offset + kCatalogEntrySize <= size) {
		const auto body = data.mid(offset, kCatalogBodySize);
		const auto storedTag = data.mid(
			offset + kCatalogBodySize,
			kMacSize);
		auto tagData = _catalogTag;
		tagData.append(body);
		const auto tag = HmacSha256(
			ConstSpan(_catalogKey),
			ConstSpan(tagData));
		if (!EqualBytes(tag, storedTag)) {
			break;
		}
		auto entry = CatalogEntry();
		memcpy(&entry.offset, body.constData(), sizeof(entry.offset));
		memcpy(&entry.seq, body.constData() + 8, sizeof(entry.seq));
		entry.mac = body.mid(16, kMacSize);
		memcpy(
			&entry.frames,
			body.constData() + 16 + kMacSize,
			sizeof(entry.frames));
		memcpy(
			&entry.records,
			body.constData() + 16 + kMacSize + 8,
			sizeof(entry.records));
		memcpy(
			&entry.live,
			body.constData() + 16 + kMacSize + 16,
			sizeof(entry.live));
		memcpy(
			&entry.reserved,
			body.constData() + 16 + kMacSize + 24,
			sizeof(entry.reserved));
		result.push_back(std::move(entry));
		SecretChats::WipeAndClear(_catalogTag);
		_catalogTag = tag;
		++_catalogCount;
		offset += kCatalogEntrySize;
	}
	return result;
}

bool SecretChatLog::openCatalogForAppend() {
	if (_catalogFile.isOpen()) {
		return true;
	}
	const auto entries = readCatalog();
	_catalogFile.close();
	if (!rewriteCatalog(entries)) {
		return false;
	}
	if (_catalogFile.open(
			CatalogPath(_path),
			File::Mode::ReadAppend,
			_key) != File::Result::Success) {
		return false;
	}
	return _catalogFile.seek(_catalogFile.size());
}

bool SecretChatLog::appendCatalogEntry(const CatalogEntry &entry) {
	if (!openCatalogForAppend()) {
		return false;
	}
	auto body = QByteArray();
	body.resize(kCatalogBodySize);
	memcpy(body.data(), &entry.offset, sizeof(entry.offset));
	memcpy(body.data() + 8, &entry.seq, sizeof(entry.seq));
	memcpy(body.data() + 16, entry.mac.constData(), kMacSize);
	memcpy(
		body.data() + 16 + kMacSize,
		&entry.frames,
		sizeof(entry.frames));
	memcpy(
		body.data() + 16 + kMacSize + 8,
		&entry.records,
		sizeof(entry.records));
	memcpy(
		body.data() + 16 + kMacSize + 16,
		&entry.live,
		sizeof(entry.live));
	memcpy(
		body.data() + 16 + kMacSize + 24,
		&entry.reserved,
		sizeof(entry.reserved));
	auto tagData = _catalogTag;
	tagData.append(body);
	const auto tag = HmacSha256(
		ConstSpan(
		_catalogKey),
		ConstSpan(
		tagData));
	auto data = body;
	data.append(tag);
	if (!_catalogFile.write(bytes::make_detached_span(data))) {
		return false;
	} else if (!_catalogFile.flush()) {
		return false;
	}
	SecretChats::WipeAndClear(_catalogTag);
	_catalogTag = tag;
	++_catalogCount;
	return true;
}

bool SecretChatLog::rewriteCatalog(
		const std::vector<CatalogEntry> &entries) {
	const auto target = CatalogPath(_path);
	const auto temp = CatalogTempPath(_path);
	QFile::remove(temp);
	auto file = File();
	if (file.open(
		temp,
		File::Mode::Write,
		_key) != File::Result::Success) {
		return false;
	}
	auto tag = QByteArray(kMacSize, char(0));
	for (const auto &entry : entries) {
		auto body = QByteArray();
		body.resize(kCatalogBodySize);
		memcpy(body.data(), &entry.offset, sizeof(entry.offset));
		memcpy(body.data() + 8, &entry.seq, sizeof(entry.seq));
		memcpy(body.data() + 16, entry.mac.constData(), kMacSize);
		memcpy(
			body.data() + 16 + kMacSize,
			&entry.frames,
			sizeof(entry.frames));
		memcpy(
			body.data() + 16 + kMacSize + 8,
			&entry.records,
			sizeof(entry.records));
		memcpy(
			body.data() + 16 + kMacSize + 16,
			&entry.live,
			sizeof(entry.live));
		memcpy(
			body.data() + 16 + kMacSize + 24,
			&entry.reserved,
			sizeof(entry.reserved));
		auto tagData = tag;
		tagData.append(body);
		const auto next = HmacSha256(
			ConstSpan(_catalogKey),
			ConstSpan(tagData));
		auto data = body;
		data.append(next);
		if (!file.write(bytes::make_detached_span(data))) {
			file.close();
			QFile::remove(temp);
			return false;
		}
		tag = next;
	}
	const auto flushed = file.flush();
	file.close();
	if (!flushed || !SyncPathToDisk(temp)) {
		QFile::remove(temp);
		return false;
	}
	_catalogFile.close();
	if (!File::Move(temp, target)) {
		QFile::remove(temp);
		return false;
	}
	if (!SyncDirectoryToDisk(_path)) {
		LOG(("SecretChats Error: could not sync the catalog "
			"directory "
			"of '%1'.").arg(_path));
		return false;
	}
	SecretChats::WipeAndClear(_catalogTag);
	_catalogTag = tag;
	_catalogCount = int64(entries.size());
	return true;
}

} // namespace Storage::details
