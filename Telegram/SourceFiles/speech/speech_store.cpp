/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_store.h"

#include "base/platform/base_platform_file_utilities.h"
#include "data/data_auto_download.h"
#include "data/data_file_origin.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "speech/speech_catalog.h"
#include "storage/file_download.h"
#include "ui/image/image_location.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>

#include <zlib.h>

namespace Speech {
namespace {

constexpr auto kStallTimeout = crl::time(120) * 1000;
constexpr auto kStallCheck = crl::time(5) * 1000;
constexpr auto kLanguageIdentifierCheck = crl::time(3600) * 1000;
constexpr auto kChunkSize = 64 * 1024;
constexpr auto kMaxSidecarSize = qint64(64) * 1024;

[[nodiscard]] QString IdSuffix() {
	return u".id"_q;
}

[[nodiscard]] QString StagingSuffix() {
	return u".new"_q;
}

[[nodiscard]] QString ListName() {
	return u"list"_q;
}

[[nodiscard]] QString VadKey() {
	return u"silero-vad"_q;
}

[[nodiscard]] QString LanguageIdentifierKey() {
	return u"tinylid"_q;
}

[[nodiscard]] QString ParagraphsKey() {
	return u"tinypar"_q;
}

[[nodiscard]] QString VadName() {
	return u"silero_vad.onnx"_q;
}

[[nodiscard]] QString LanguageIdentifierName() {
	return u"tinylid.bin"_q;
}

[[nodiscard]] QString ParagraphsName() {
	return u"tinypar.tpar"_q;
}

[[nodiscard]] bool IsPayloadName(const QString &name) {
	return (name == VadName())
		|| (name == LanguageIdentifierName())
		|| (name == ParagraphsName())
		|| name.endsWith(u".tzf"_q);
}

[[nodiscard]] bool IsTemporaryName(const QString &name) {
	return name.endsWith(u".download"_q)
		|| name.endsWith(u".part"_q)
		|| name.endsWith(StagingSuffix());
}

[[nodiscard]] QString PayloadName(const Entry &entry) {
	switch (entry.kind) {
	case EntryKind::Vad: return VadName();
	case EntryKind::LanguageIdentifier: return LanguageIdentifierName();
	case EntryKind::Paragraphs: return ParagraphsName();
	case EntryKind::Recognizer: break;
	}
	return ModelFileName(entry.codes);
}

[[nodiscard]] QString SpareName(const std::vector<QString> &codes) {
	// The guide's "en-ca.tzf" names both ["en-ca"] and ["en", "ca"].
	return QStringList(begin(codes), end(codes)).join(u'+') + u"+.tzf"_q;
}

[[nodiscard]] bool Clash(const Entry &a, const Entry &b) {
	return (a.key == b.key) != (a.document.id == b.document.id);
}

[[nodiscard]] QString TemporaryPath(
		uint64 id,
		uint64 serial,
		const QString &suffix) {
	return Folder()
		+ QString::number(id)
		+ u'-'
		+ QString::number(serial)
		+ suffix;
}

template <typename Installed>
[[nodiscard]] auto FindInstalled(Installed &installed, const QString &key) {
	return ranges::find_if(installed, [&](const InstalledEntry &entry) {
		return (SetKey(entry.codes) == key);
	});
}

template <typename Downloads, typename Done>
[[nodiscard]] auto Take(Downloads &downloads, Done done) {
	auto result = std::vector<FnMut<void(bool)>>();
	for (auto i = begin(downloads); i != end(downloads);) {
		if (!done(i->second)) {
			++i;
			continue;
		}
		for (auto &waiter : i->second.waiters) {
			result.push_back(std::move(waiter));
		}
		i = downloads.erase(i);
	}
	return result;
}

[[nodiscard]] QStringList Entries() {
	return QDir(Folder()).entryList(QDir::Files | QDir::Hidden);
}

[[nodiscard]] bool Describes(const QString &name, const QString &key) {
	const auto kind = KindOf(key);
	const auto stem = name.endsWith(u".tzf"_q) ? name.chopped(4) : QString();
	const auto spare = stem.endsWith(u'+');
	const auto joined = (spare ? stem.chopped(1) : stem).toLower();
	const auto parsed = [&](QChar separator) {
		auto codes = joined.split(separator);
		codes.sort();
		return codes.join(u',');
	};
	return (kind != EntryKind::Recognizer)
		? (name == PayloadName({ .kind = kind }))
		: (!joined.isEmpty()
			&& ((parsed(u'+') == key) || (!spare && parsed(u'-') == key)));
}

[[nodiscard]] std::optional<InstalledEntry> ParseSidecar(
		const QString &name,
		const QByteArray &bytes) {
	const auto fields = QString::fromUtf8(bytes).split(u' ');
	if (fields.size() != 4 || fields[3] != name) {
		return std::nullopt;
	}
	auto idOk = false;
	auto sizeOk = false;
	const auto id = fields[0].toULongLong(&idOk);
	const auto size = fields[1].toLongLong(&sizeOk);
	const auto codes = fields[2].split(u',');
	auto result = InstalledEntry{
		.codes = std::vector<QString>(codes.begin(), codes.end()),
		.fileName = name,
		.document = { .id = id, .size = size },
	};
	if (!idOk || !id || !sizeOk || size <= 0 || size > kMaxDocumentSize
		|| !ranges::all_of(codes, IsSafeCode)
		|| !Describes(name, SetKey(result.codes))) {
		return std::nullopt;
	}
	return result;
}

[[nodiscard]] bool WriteSidecar(const QString &name, const Entry &entry) {
	const auto &codes = entry.codes;
	const auto line = QString::number(entry.document.id)
		+ u' '
		+ QString::number(entry.document.size)
		+ u' '
		+ QStringList(begin(codes), end(codes)).join(u',')
		+ u' '
		+ name;
	return WriteMetadata(Folder() + name + IdSuffix(), line.toUtf8());
}

[[nodiscard]] bool Write(QFile &output, const char *data, qint64 size) {
	return (output.pos() + size <= kMaxDocumentSize)
		&& (output.write(data, size) == size);
}

[[nodiscard]] bool Copy(QFile &input, QFile &output) {
	auto buffer = QByteArray(kChunkSize, Qt::Uninitialized);
	while (true) {
		const auto read = input.read(buffer.data(), buffer.size());
		if (read <= 0) {
			return !read;
		} else if (!Write(output, buffer.constData(), read)) {
			return false;
		}
	}
}

[[nodiscard]] bool Inflate(QFile &input, QFile &output) {
	auto stream = z_stream();
	if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
		return false;
	}
	const auto guard = gsl::finally([&] {
		inflateEnd(&stream);
	});
	auto in = QByteArray(kChunkSize, Qt::Uninitialized);
	auto out = QByteArray(kChunkSize, Qt::Uninitialized);
	auto status = Z_OK;
	auto full = false;
	while (true) {
		if (!stream.avail_in && !full) {
			const auto read = input.read(in.data(), in.size());
			if (read <= 0) {
				return !read && (status == Z_STREAM_END);
			}
			stream.next_in = reinterpret_cast<Bytef*>(in.data());
			stream.avail_in = uInt(read);
		}
		if (status == Z_STREAM_END && inflateReset(&stream) != Z_OK) {
			return false;
		}
		stream.next_out = reinterpret_cast<Bytef*>(out.data());
		stream.avail_out = uInt(out.size());
		status = inflate(&stream, Z_NO_FLUSH);
		if (status == Z_BUF_ERROR && !stream.avail_in) {
			status = Z_OK;
		} else if (status != Z_OK && status != Z_STREAM_END) {
			return false;
		}
		const auto produced = qint64(out.size() - stream.avail_out);
		if (!Write(output, out.constData(), produced)) {
			return false;
		}
		full = (status != Z_STREAM_END) && !stream.avail_out;
	}
}

[[nodiscard]] bool Unpack(const QString &from, const QString &to, int64 size) {
	auto input = QFile(from);
	auto output = QFile(to);
	auto result = input.open(QIODevice::ReadOnly)
		&& (input.size() == size)
		&& output.open(QIODevice::WriteOnly);
	if (result) {
		const auto gzipped = (input.peek(2) == QByteArray("\x1f\x8b", 2));
		result = (gzipped ? Inflate(input, output) : Copy(input, output))
			&& (output.pos() > 0);
		base::Platform::FlushFileData(output);
		result = result && (output.error() == QFileDevice::NoError);
		output.close();
	}
	input.close();
	QFile::remove(from);
	if (!result) {
		QFile::remove(to);
	}
	return result;
}

[[nodiscard]] std::optional<QByteArray> ReadFile(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return std::nullopt;
	} else if (file.size() > kMaxDocumentSize) {
		return QByteArray();
	}
	auto result = file.readAll();
	return (result.size() == file.size())
		? std::make_optional(std::move(result))
		: std::nullopt;
}

[[nodiscard]] LoadedModels Load(
		const QString &model,
		const QString &vad,
		const QString &paragraphs) {
	const auto modelBytes = ReadFile(model);
	const auto vadBytes = vad.isEmpty()
		? std::make_optional(QByteArray())
		: ReadFile(vad);
	if (!modelBytes || !vadBytes) {
		LOG(("Speech Error: could not read '%1'.").arg(model));
		return { .error = LoadError::Unavailable };
	} else if (vad.isEmpty()) {
		return LoadLanguageIdentifier(*modelBytes);
	}
	const auto paragraphsBytes = paragraphs.isEmpty()
		? std::make_optional(QByteArray())
		: ReadFile(paragraphs);
	auto result = LoadRecognizer(
		*modelBytes,
		*vadBytes,
		paragraphsBytes.value_or(QByteArray()));
	if (!paragraphsBytes && result.recognizer) {
		LOG(("Speech Error: could not read '%1'.").arg(paragraphs));
		result.error = LoadError::Unavailable;
	}
	return result;
}

void Discard(std::unique_ptr<FileLoader> loader, const QString &path) {
	if (loader) {
		loader->lifetime().destroy();
		if (!loader->finished()) {
			loader->cancel();
		}
		loader = nullptr;
	}
	QFile::remove(path);
}

} // namespace

bool AutoDownload(not_null<Main::Session*> session) {
	using namespace Data::AutoDownload;
	return session->settings().autoDownload().bytesLimit(
		Source::User,
		Type::VoiceMessage) > 0;
}

QString ListPath() {
	return Folder() + ListName();
}

bool PrepareFolder() {
	return QDir().mkpath(Folder());
}

bool WriteMetadata(const QString &path, const QByteArray &bytes) {
	const auto staging = path + StagingSuffix();
	QFile::remove(staging);
	auto file = QFile(staging);
	auto ok = file.open(
		QIODevice::WriteOnly | QIODevice::NewOnly,
		QFileDevice::ReadOwner | QFileDevice::WriteOwner)
		&& (file.write(bytes) == bytes.size());
	if (ok) {
		base::Platform::FlushFileData(file);
		ok = (file.error() == QFileDevice::NoError);
	}
	file.close();
	ok = ok && base::Platform::RenameWithOverwrite(staging, path);
	if (!ok) {
		QFile::remove(staging);
	}
	return ok;
}

Store::Store(not_null<Catalog*> catalog)
: _catalog(catalog)
, _stallTimer([=] { checkStalls(); }) {
}

Store::~Store() {
	invalidate_weak_ptrs(this);
	for (auto &[id, loader] : _loaders) {
		Discard(std::move(loader.loader), loader.path);
	}
}

void Store::start() {
	scan();
	_catalog->updates() | rpl::on_next([=] {
		crl::on_main(this, [=] {
			checkLanguageIdentifier();
		});
	}, _lifetime);
}

const std::vector<InstalledEntry> &Store::installed() const {
	return _installed;
}

rpl::producer<> Store::installedChanges() const {
	return _installedChanges.events();
}

bool Store::downloaded(const QString &key) const {
	return installedIds(key).model != 0;
}

bool Store::updateAvailable(const QString &key) const {
	const auto entries = downloaded(key) ? wanted(key, true) : std::nullopt;
	return entries && !entries->empty();
}

bool Store::usable(not_null<Main::Session*> session) const {
	return _catalog->supported(session)
		&& (AutoDownload(session)
			|| ranges::any_of(_catalog->list().models, [&](
					const Model &model) {
				return downloaded(model.key);
			}));
}

Progress Store::progress(const QString &key) const {
	const auto i = _downloads.find(key);
	if (i == end(_downloads)) {
		return {};
	}
	auto result = Progress();
	for (const auto &part : i->second.parts) {
		const auto loader = _loaders.find(part.id);
		result.total += part.size;
		result.ready += part.finished
			? part.size
			: (loader != end(_loaders) && loader->second.entry.key == part.key)
			? loader->second.ready
			: 0;
	}
	return result;
}

rpl::producer<Progress> Store::progressValue(const QString &key) const {
	const auto weak = base::make_weak(this);
	return rpl::make_producer<Progress>([=](const auto &consumer) {
		const auto strong = weak.get();
		if (!strong) {
			consumer.put_done();
			return rpl::lifetime();
		}
		auto values = strong->_progressChanges.events_starting_with(
			{}
		) | rpl::map([=] {
			return strong->progress(key);
		});
		return std::move(values).start_existing(consumer);
	}) | rpl::distinct_until_changed();
}

void Store::acquireRecognizer(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(std::shared_ptr<const tinyasr_models>)> done) {
	const auto routable = (KindOf(key) == EntryKind::Recognizer)
		&& ranges::contains(_catalog->list().models, key, &Model::key);
	if (!routable) {
		done(nullptr);
		return;
	}
	acquire(session, key, [done = std::move(done)](Owner owner) mutable {
		done(std::move(owner.recognizer));
	});
}

void Store::acquireLanguageIdentifier(
		not_null<Main::Session*> session,
		FnMut<void(std::shared_ptr<const TinylidModel>)> done) {
	const auto now = crl::now();
	const auto age = QDateTime::currentMSecsSinceEpoch()
		- _catalog->fetchedAt();
	if (age >= kLanguageIdentifierCheck
		&& (!_lidAskedAt || now - _lidAskedAt >= kLanguageIdentifierCheck)) {
		_lidAskedAt = now;
		_catalog->refresh();
	}
	acquire(session, LanguageIdentifierKey(), [done = std::move(done)](
			Owner owner) mutable {
		done(std::move(owner.languageIdentifier));
	});
}

void Store::download(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(bool ok)> done) {
	request(session, key, false, std::move(done));
}

void Store::update(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(bool ok)> done) {
	request(session, key, true, std::move(done));
}

void Store::cancel(const QString &key) {
	auto download = _downloads.take(key);
	if (!download) {
		return;
	}
	const auto needed = [&](uint64 id) {
		return ranges::any_of(_downloads, [&](const auto &pair) {
			return ranges::any_of(pair.second.parts, [&](const Part &part) {
				return (part.id == id) && !part.finished;
			});
		});
	};
	for (const auto &part : download->parts) {
		if (part.finished || needed(part.id)) {
			continue;
		} else if (auto loader = _loaders.take(part.id)) {
			Discard(std::move(loader->loader), loader->path);
		}
	}
	publish(false, std::move(download->waiters), false);
}

void Store::deleteAll(FnMut<void(bool ok)> done) {
	auto pending = reset();
	_owners.clear();
	_installed.clear();
	const auto folder = Folder();
	auto ok = true;
	for (const auto &name : Entries()) {
		if (name.endsWith(IdSuffix())
			|| IsPayloadName(name)
			|| IsTemporaryName(name)) {
			ok = QFile::remove(folder + name) && ok;
		}
	}
	if (!ok) {
		LOG(("Speech Error: could not delete every model file."));
	}
	const auto weak = base::make_weak(this);
	_installedChanges.fire({});
	if (weak) {
		fail(std::move(pending));
	}
	done(ok);
}

void Store::refreshReference(
		uint64 documentId,
		FnMut<void(const Data::UpdatedFileReferences&)> done) {
	const auto loader = _loaders.find(documentId);
	auto allowed = false;
	for (auto &[key, download] : _downloads) {
		if (loader == end(_loaders)
			|| !ranges::contains(download.parts, documentId, &Part::id)) {
			continue;
		} else if (!download.askedAt) {
			download.askedAt = crl::now();
			download.asking = true;
		}
		allowed |= download.asking;
	}
	if (allowed) {
		loader->second.references.push_back(std::move(done));
		askList();
		return;
	}
	auto references = Data::UpdatedFileReferences();
	for (const auto &entry : _catalog->list().entries) {
		if (entry.document.id == documentId) {
			references.data.emplace(
				Data::DocumentFileLocationId{ documentId },
				entry.document.fileReference);
		}
	}
	done(references);
}

void Store::askList() {
	armStalls();
	if (std::exchange(_reasking, true)) {
		return;
	}
	_catalog->refreshReferences(crl::guard(this, [=](
			const Data::UpdatedFileReferences &references) {
		_reasking = false;
		auto handlers = std::vector<ReferencesHandler>();
		for (auto &[id, loader] : _loaders) {
			for (auto &handler : base::take(loader.references)) {
				handlers.push_back(std::move(handler));
			}
		}
		for (auto &handler : handlers) {
			handler(references);
		}
		answered(!references.data.empty());
	}));
}

Main::Session *Store::source() const {
	const auto result = _catalog->source();
	return (result && result->account().maybeSession() == result)
		? result
		: nullptr;
}

const InstalledEntry *Store::installedEntry(const QString &key) const {
	const auto i = FindInstalled(_installed, key);
	return (i != end(_installed)) ? &*i : nullptr;
}

Store::Ids Store::installedIds(const QString &key) const {
	const auto model = installedEntry(key);
	if (!model) {
		return {};
	} else if (KindOf(key) != EntryKind::Recognizer) {
		return { .model = model->document.id };
	}
	const auto vad = installedEntry(VadKey());
	if (!vad) {
		return {};
	}
	const auto paragraphs = installedEntry(ParagraphsKey());
	return {
		.model = model->document.id,
		.vad = vad->document.id,
		.paragraphs = paragraphs ? paragraphs->document.id : uint64(),
	};
}

std::optional<std::vector<Entry>> Store::wanted(
		const QString &key,
		bool update) const {
	auto result = std::vector<Entry>();
	const auto add = [&](
			std::optional<Entry> listed,
			const InstalledEntry *installed) {
		if (!listed) {
			return (installed != nullptr);
		} else if (!installed
			|| (update && installed->document.id != listed->document.id)) {
			result.push_back(std::move(*listed));
		}
		return true;
	};
	const auto recognizer = (KindOf(key) == EntryKind::Recognizer);
	const auto ok = add(_catalog->entry(key), installedEntry(key))
		&& (!recognizer || add(_catalog->vad(), installedEntry(VadKey())));
	if (ok && recognizer) {
		add(
			_catalog->entry(ParagraphsKey()),
			installedEntry(ParagraphsKey()));
	}
	return ok ? std::make_optional(std::move(result)) : std::nullopt;
}

void Store::scan() {
	const auto folder = Folder();
	const auto names = Entries();
	for (const auto &name : names) {
		const auto sidecar = name + IdSuffix();
		if (IsTemporaryName(name)) {
			QFile::remove(folder + name);
			continue;
		} else if (!IsPayloadName(name)) {
			continue;
		}
		auto file = QFile(folder + sidecar);
		const auto present = names.contains(sidecar);
		if (present && !file.open(QIODevice::ReadOnly)) {
			continue;
		}
		const auto bytes = present ? file.read(kMaxSidecarSize) : QByteArray();
		if (file.error() != QFileDevice::NoError) {
			continue;
		} else if (auto entry = ParseSidecar(name, bytes)) {
			_installed.push_back(std::move(*entry));
		} else {
			QFile::remove(folder + sidecar);
			QFile::remove(folder + name);
		}
	}
}

void Store::acquire(
		not_null<Main::Session*> session,
		QString key,
		FnMut<void(Owner)> done) {
	if (!_catalog->supported(session)) {
		done({});
		return;
	}
	const auto autoDownload = AutoDownload(session);
	if (downloaded(key)) {
		const auto lid = (KindOf(key) == EntryKind::LanguageIdentifier);
		const auto outdated = (autoDownload || lid)
			? wanted(key, true)
			: std::nullopt;
		if (outdated && !outdated->empty()) {
			startDownload(key, *outdated, nullptr);
		}
		load(key, std::move(done));
		return;
	}
	const auto entries = autoDownload
		? wanted(key, true)
		: _downloads.contains(key)
		? std::make_optional(std::vector<Entry>())
		: std::nullopt;
	if (!entries) {
		done({});
		return;
	}
	startDownload(key, *entries, crl::guard(this, [=, done = std::move(done)](
			bool ok) mutable {
		if (ok) {
			load(key, std::move(done));
		} else {
			done({});
		}
	}));
}

void Store::request(
		not_null<Main::Session*> session,
		QString key,
		bool update,
		FnMut<void(bool)> done) {
	const auto entries = _catalog->supported(session)
		? wanted(key, update)
		: std::nullopt;
	if (!entries) {
		done(false);
	} else if (entries->empty()) {
		done(true);
	} else {
		startDownload(key, *entries, std::move(done));
	}
}

void Store::startDownload(
		const QString &key,
		const std::vector<Entry> &entries,
		FnMut<void(bool)> done) {
	const auto paragraphs = ranges::find(
		entries,
		EntryKind::Paragraphs,
		&Entry::kind);
	if (paragraphs != end(entries) && entries.size() > 1) {
		auto required = entries;
		required.erase(begin(required) + (paragraphs - begin(entries)));
		const auto entry = *paragraphs;
		startDownload(key, required, [=, done = std::move(done)](
				bool ok) mutable {
			if (ok) {
				startDownload(ParagraphsKey(), { entry }, nullptr);
			}
			if (done) {
				done(ok);
			}
		});
		return;
	}
	const auto session = source();
	const auto conflicts = [&](const Entry &entry) {
		return clashes(entry) || ranges::any_of(entries, [&](
				const Entry &other) {
			return Clash(entry, other);
		});
	};
	auto i = _downloads.find(key);
	if (i != end(_downloads)) {
		const auto joins = ranges::all_of(entries, [&](const Entry &entry) {
			return ranges::any_of(i->second.parts, [&](const Part &part) {
				return (part.key == entry.key)
					&& (part.id == entry.document.id);
			});
		});
		if (!joins) {
			i = end(_downloads);
		}
	} else if (session
		&& !entries.empty()
		&& !ranges::any_of(entries, conflicts)
		&& PrepareFolder()) {
		i = _downloads.emplace(key, Download{ .session = session }).first;
		for (const auto &entry : entries) {
			i->second.parts.push_back({
				.key = entry.key,
				.id = entry.document.id,
				.size = entry.document.size,
			});
			startLoader(session, entry);
		}
		watch(session);
		crl::on_main(this, [=] {
			_progressChanges.fire({});
		});
	}
	if (i == end(_downloads)) {
		if (done) {
			done(false);
		}
	} else if (done) {
		i->second.waiters.push_back(std::move(done));
	}
}

bool Store::clashes(const Entry &entry) const {
	return ranges::any_of(_loaders, [&](const auto &pair) {
		return Clash(entry, pair.second.entry);
	});
}

void Store::startLoader(
		not_null<Main::Session*> session,
		const Entry &entry) {
	const auto id = entry.document.id;
	if (_loaders.contains(id)) {
		return;
	}
	const auto serial = ++_serial;
	const auto path = TemporaryPath(id, serial, u".download"_q);
	const auto &document = entry.document;
	auto loader = CreateFileLoader(
		session,
		DownloadLocation{ StorageFileLocation(
			document.dcId,
			session->userId(),
			MTP_inputDocumentFileLocation(
				MTP_long(document.id),
				MTP_long(document.accessHash),
				MTP_bytes(document.fileReference),
				MTP_string())) },
		Data::FileOriginTranscriptionModels{ .documentId = id },
		path,
		document.size,
		document.size,
		UnknownFileLocation,
		LoadToFileOnly,
		LoadFromCloudOrLocal,
		false,
		0);
	const auto raw = loader.get();
	raw->updates() | rpl::on_next_error_done([=] {
		const auto ready = raw->currentOffset();
		crl::on_main(this, [=] {
			progressed(id, serial, ready);
		});
	}, [=](FileLoader::Error) {
		crl::on_main(this, [=] {
			failed(id, serial);
		});
	}, [=] {
		const auto cancelled = raw->cancelled();
		crl::on_main(this, [=] {
			if (cancelled) {
				failed(id, serial);
			} else {
				transferred(id, serial);
			}
		});
	}, raw->lifetime());
	_loaders.emplace(id, Loader{
		.entry = entry,
		.loader = std::move(loader),
		.session = session,
		.path = path,
		.progressAt = crl::now(),
		.serial = serial,
	});
	watch(session);
	armStalls();
	raw->start();
}

Store::Loader *Store::lookup(uint64 id, uint64 serial) {
	const auto i = _loaders.find(id);
	return (i != end(_loaders) && i->second.serial == serial)
		? &i->second
		: nullptr;
}

void Store::progressed(uint64 id, uint64 serial, int64 ready) {
	const auto loader = lookup(id, serial);
	if (!loader || ready <= loader->ready) {
		return;
	}
	loader->ready = std::min(ready, loader->entry.document.size);
	loader->progressAt = crl::now();
	_progressChanges.fire({});
}

void Store::transferred(uint64 id, uint64 serial) {
	const auto loader = lookup(id, serial);
	if (!loader || !loader->loader) {
		return;
	}
	loader->loader = nullptr;
	loader->ready = loader->entry.document.size;
	const auto from = loader->path;
	const auto to = TemporaryPath(id, serial, u".part"_q);
	const auto size = loader->entry.document.size;
	crl::async([=, generation = _generation, weak = base::make_weak(this)] {
		const auto ok = Unpack(from, to, size);
		crl::on_main(weak, [=] {
			unpacked(id, serial, generation, ok);
		});
	});
	_progressChanges.fire({});
}

void Store::unpacked(uint64 id, uint64 serial, uint64 generation, bool ok) {
	const auto part = TemporaryPath(id, serial, u".part"_q);
	if (generation != _generation || !lookup(id, serial)) {
		QFile::remove(part);
		return;
	}
	const auto entry = _loaders.take(id)->entry;
	const auto installed = ok && finalize(entry, part);
	if (!installed) {
		LOG(("Speech Error: could not install %1.").arg(id));
		QFile::remove(part);
	}
	settle(entry.key, id, installed, ok);
}

void Store::failed(uint64 id, uint64 serial) {
	const auto loader = lookup(id, serial);
	if (!loader) {
		return;
	}
	LOG(("Speech Error: download of %1 failed.").arg(id));
	const auto key = loader->entry.key;
	Discard(std::move(loader->loader), loader->path);
	_loaders.remove(id);
	settle(key, id, false, false);
}

void Store::settle(const QString &key, uint64 id, bool ok, bool changed) {
	auto reask = false;
	auto waiters = Take(_downloads, [&](Download &download) {
		const auto part = ranges::find_if(download.parts, [&](
				const Part &part) {
			return (part.key == key) && (part.id == id);
		});
		if (part == end(download.parts) || part->finished) {
			return false;
		} else if (ok) {
			part->finished = true;
		} else if (!download.askedAt) {
			download.askedAt = crl::now();
			download.asking = reask = true;
		}
		return ranges::all_of(download.parts, &Part::finished)
			|| (!ok && !download.asking);
	});
	refreshOwners();
	const auto weak = base::make_weak(this);
	publish(changed, std::move(waiters), ok);
	if (reask && weak) {
		askList();
	}
}

void Store::answered(bool fresh) {
	const auto &entries = _catalog->list().entries;
	const auto restart = [&](const Download &download) {
		return ranges::all_of(download.parts, [&](const Part &part) {
			if (part.finished) {
				return true;
			}
			const auto offered = ranges::find_if(entries, [&](
					const Entry &entry) {
				return !entry.superseded
					&& (entry.key == part.key)
					&& (entry.document.id == part.id);
			});
			if (!fresh || offered == end(entries) || clashes(*offered)) {
				return false;
			}
			startLoader(download.session, *offered);
			return true;
		});
	};
	auto waiters = Take(_downloads, [&](Download &download) {
		return base::take(download.asking) && !restart(download);
	});
	publish(false, std::move(waiters), false);
}

bool Store::finalize(const Entry &entry, const QString &part) {
	const auto folder = Folder();
	const auto i = FindInstalled(_installed, entry.key);
	const auto taken = [&](const QString &name) {
		return ranges::any_of(_installed, [&](const InstalledEntry &installed) {
			return !installed.fileName.compare(name, Qt::CaseInsensitive);
		});
	};
	const auto added = (i == end(_installed))
		&& (entry.kind == EntryKind::Recognizer);
	auto name = (i != end(_installed)) ? i->fileName : PayloadName(entry);
	if (added && taken(name)) {
		name = SpareName(entry.codes);
		if (taken(name)) {
			return false;
		}
	}
	const auto path = folder + name;
	const auto sidecar = path + IdSuffix();
	if (QFile::exists(sidecar)
		&& ((added && QFile::exists(path)) || !QFile::remove(sidecar))) {
		return false;
	} else if (i != end(_installed)) {
		_installed.erase(i);
	}
	if (!base::Platform::RenameWithOverwrite(part, path)
		|| !WriteSidecar(name, entry)) {
		QFile::remove(path);
		return false;
	}
	_installed.push_back({
		.codes = entry.codes,
		.fileName = name,
		.document = { .id = entry.document.id, .size = entry.document.size },
	});
	return true;
}

void Store::publish(
		bool changed,
		std::vector<FnMut<void(bool)>> waiters,
		bool ok) {
	const auto weak = base::make_weak(this);
	if (changed) {
		_installedChanges.fire({});
	}
	if (weak) {
		_progressChanges.fire({});
	}
	for (auto &waiter : waiters) {
		waiter(ok);
	}
}

void Store::load(const QString &key, FnMut<void(Owner)> done) {
	const auto ids = installedIds(key);
	const auto i = _owners.find(key);
	if (!ids.model) {
		done({});
	} else if (i != end(_owners)) {
		auto owner = i->second;
		if (owner.ids != ids && !_downloads.contains(key)) {
			startLoad(key, {});
		}
		done(std::move(owner));
	} else {
		auto waiters = Waiters();
		waiters.push_back(std::move(done));
		startLoad(key, std::move(waiters));
	}
}

void Store::startLoad(const QString &key, Waiters waiters) {
	const auto i = _loads.find(key);
	if (i != end(_loads)) {
		for (auto &waiter : waiters) {
			i->second.push_back(std::move(waiter));
		}
		return;
	}
	const auto ids = installedIds(key);
	const auto folder = Folder();
	const auto model = folder + installedEntry(key)->fileName;
	const auto vad = (KindOf(key) == EntryKind::LanguageIdentifier)
		? QString()
		: (folder + installedEntry(VadKey())->fileName);
	const auto paragraphs = ids.paragraphs
		? (folder + ParagraphsName())
		: QString();
	_loads.emplace(key, std::move(waiters));
	crl::async([=, generation = _generation, weak = base::make_weak(this)] {
		auto result = Load(model, vad, paragraphs);
		crl::on_main(weak, [=, result = std::move(result)]() mutable {
			loaded(generation, key, ids, std::move(result));
		});
	});
}

void Store::loaded(
		uint64 generation,
		const QString &key,
		Ids ids,
		LoadedModels result) {
	if (generation != _generation) {
		return;
	}
	auto waiters = _loads.take(key).value_or(Waiters());
	auto owner = Owner();
	auto changed = false;
	auto refresh = false;
	auto current = installedIds(key);
	if (current.model && result.error == LoadError::None) {
		const auto actual = Ids{
			.model = ids.model,
			.vad = ids.vad,
			.paragraphs = result.paragraphs ? ids.paragraphs : uint64(),
		};
		if (ids.paragraphs && !result.paragraphs && current == ids) {
			remove(ParagraphsKey());
			current.paragraphs = 0;
			changed = refresh = true;
		}
		owner = {
			.recognizer = std::move(result.recognizer),
			.languageIdentifier = std::move(result.languageIdentifier),
			.ids = actual,
		};
		_owners[key] = owner;
		refresh |= (current != actual);
		const auto i = FindInstalled(_installed, key);
		if (current == actual
			&& !result.codes.empty()
			&& i->fileCodes != result.codes) {
			i->fileCodes = std::move(result.codes);
			changed = true;
		}
	} else if (current.model && current != ids) {
		startLoad(key, std::move(waiters));
		return;
	} else if (current.model && result.recognizer) {
		owner.recognizer = std::move(result.recognizer);
	} else if (current.model && result.error != LoadError::Unavailable) {
		remove((result.error == LoadError::Vad) ? VadKey() : key);
		changed = refresh = true;
	}
	if (refresh) {
		refreshOwners();
	}
	if (changed) {
		_installedChanges.fire({});
	}
	for (auto &waiter : waiters) {
		waiter(owner);
	}
}

void Store::remove(const QString &key) {
	const auto i = FindInstalled(_installed, key);
	if (i == end(_installed)) {
		return;
	}
	LOG(("Speech Error: deleting '%1'.").arg(i->fileName));
	const auto path = Folder() + i->fileName;
	QFile::remove(path + IdSuffix());
	QFile::remove(path);
	_installed.erase(i);
}

void Store::refreshOwners() {
	auto reload = std::vector<QString>();
	for (auto i = begin(_owners); i != end(_owners);) {
		const auto ids = installedIds(i->first);
		if (!ids.model) {
			i = _owners.erase(i);
			continue;
		} else if (ids != i->second.ids && !_downloads.contains(i->first)) {
			reload.push_back(i->first);
		}
		++i;
	}
	for (const auto &key : reload) {
		startLoad(key, {});
	}
}

void Store::checkLanguageIdentifier() {
	const auto key = LanguageIdentifierKey();
	const auto session = source();
	const auto outdated = (session
		&& _catalog->supported(session)
		&& downloaded(key)
		&& !_downloads.contains(key))
		? wanted(key, true)
		: std::nullopt;
	if (!outdated
		|| outdated->empty()
		|| outdated->front().document.id == _lidChecked) {
		return;
	}
	_lidChecked = outdated->front().document.id;
	startDownload(key, *outdated, nullptr);
}

void Store::armStalls() {
	if (!_stallTimer.isActive()) {
		_stallTimer.callEach(kStallCheck);
	}
}

void Store::checkStalls() {
	const auto now = crl::now();
	auto stalled = std::vector<std::pair<uint64, uint64>>();
	for (const auto &[id, loader] : _loaders) {
		if (loader.loader && now - loader.progressAt >= kStallTimeout) {
			stalled.emplace_back(id, loader.serial);
		}
	}
	const auto rows = _downloads.size();
	auto waiters = Take(_downloads, [&](const Download &download) {
		return download.asking && (now - download.askedAt >= kStallTimeout);
	});
	const auto asking = ranges::any_of(_downloads, [](const auto &pair) {
		return pair.second.asking;
	});
	if (_loaders.empty() && !asking) {
		_stallTimer.cancel();
	}
	const auto weak = base::make_weak(this);
	if (_downloads.size() != rows) {
		LOG(("Speech Error: the model list did not arrive in time."));
		publish(false, std::move(waiters), false);
	}
	for (const auto &[id, serial] : stalled) {
		if (!weak) {
			return;
		}
		LOG(("Speech Error: download of %1 stalled.").arg(id));
		failed(id, serial);
	}
}

void Store::watch(not_null<Main::Session*> session) {
	if (_watched.contains(session)) {
		return;
	}
	session->account().sessionChanges(
	) | rpl::on_next([=] {
		sessionGone(session);
	}, _watched[session]);
}

void Store::sessionGone(not_null<Main::Session*> session) {
	_watched.remove(session);
	const auto owned = ranges::any_of(_loaders, [&](const auto &pair) {
		return (pair.second.session == session);
	}) || ranges::any_of(_downloads, [&](const auto &pair) {
		return (pair.second.session == session);
	});
	if (owned) {
		fail(reset());
	}
}

Store::Pending Store::reset() {
	++_generation;
	_stallTimer.cancel();
	for (auto &[id, loader] : base::take(_loaders)) {
		Discard(std::move(loader.loader), loader.path);
	}
	return {
		.downloads = base::take(_downloads),
		.loads = base::take(_loads),
	};
}

void Store::fail(Pending pending) {
	_progressChanges.fire({});
	for (auto &[key, download] : pending.downloads) {
		for (auto &waiter : download.waiters) {
			waiter(false);
		}
	}
	for (auto &[key, waiters] : pending.loads) {
		for (auto &waiter : waiters) {
			waiter({});
		}
	}
}

} // namespace Speech
