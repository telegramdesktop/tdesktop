/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_catalog.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "core/version.h"
#include "data/data_file_origin.h"
#include "data/data_peer_values.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/facade.h"
#include "settings.h"
#include "speech/speech_native.h"
#include "speech/speech_store.h"
#include "spellcheck/spellcheck_types.h"
#include "ui/boxes/choose_language_box.h"

#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QLocale>

namespace Speech {
namespace {

constexpr auto kRecordFormat = quint32(4);
constexpr auto kMaxRecordSize = qint64(4 * 1024 * 1024);

[[nodiscard]] int64 WallNow() {
	return QDateTime::currentMSecsSinceEpoch();
}

[[nodiscard]] Main::Session *SelectedSource() {
	const auto account = Core::Quitting()
		? nullptr
		: Core::App().domain().maybeProductionAccount();
	return account ? account->maybeSession() : nullptr;
}

[[nodiscard]] QByteArray SerializeList(
		const MTPVector<MTPTranscriptionModel> &list) {
	auto buffer = mtpBuffer();
	list.write(buffer);
	return QByteArray(
		reinterpret_cast<const char*>(buffer.constData()),
		buffer.size() * sizeof(mtpPrime));
}

[[nodiscard]] std::optional<MTPVector<MTPTranscriptionModel>> ParseList(
		const QByteArray &bytes) {
	if (bytes.isEmpty() || (bytes.size() % sizeof(mtpPrime))) {
		return std::nullopt;
	}
	auto buffer = mtpBuffer();
	buffer.resize(bytes.size() / sizeof(mtpPrime));
	memcpy(buffer.data(), bytes.constData(), bytes.size());
	const mtpPrime *from = buffer.constData();
	const auto end = from + buffer.size();
	auto result = MTPVector<MTPTranscriptionModel>();
	if (!result.read(from, end) || from != end) {
		return std::nullopt;
	}
	return result;
}

[[nodiscard]] std::vector<ListedEntry> ListedEntries(
		const MTPVector<MTPTranscriptionModel> &list) {
	auto result = std::vector<ListedEntry>();
	result.reserve(list.v.size());
	for (const auto &model : list.v) {
		const auto &data = model.data();
		data.vdocument().match([&](const MTPDdocument &document) {
			auto codes = std::vector<QString>();
			codes.reserve(data.vlanguages().v.size());
			for (const auto &code : data.vlanguages().v) {
				codes.push_back(qs(code));
			}
			result.push_back({
				.codes = std::move(codes),
				.document = {
					.id = document.vid().v,
					.accessHash = document.vaccess_hash().v,
					.fileReference = document.vfile_reference().v,
					.size = int64(document.vsize().v),
					.dcId = document.vdc_id().v,
				},
				.version = data.vversion().v,
			});
		}, [](const MTPDdocumentEmpty &) {
		});
	}
	return result;
}

[[nodiscard]] crl::time FloodWait(const MTP::Error &error) {
	if (!MTP::IsFloodError(error)) {
		return 0;
	}
	const auto &type = error.type();
	const auto seconds = type.mid(type.lastIndexOf(u'_') + 1).toLongLong();
	return std::clamp(
		seconds,
		int64(0),
		int64(std::numeric_limits<int32>::max())) * 1000;
}

[[nodiscard]] bool IsAsciiLetters(const QString &value) {
	return ranges::all_of(value, [](QChar ch) {
		return (ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z');
	});
}

[[nodiscard]] bool IsAsciiDigits(const QString &value) {
	return ranges::all_of(value, [](QChar ch) {
		return (ch >= u'0' && ch <= u'9');
	});
}

[[nodiscard]] QString SystemSubtagName(const QString &subtag) {
	if (subtag.size() == 4 && IsAsciiLetters(subtag)) {
		const auto script = QLocale::codeToScript(subtag);
		return (script != QLocale::AnyScript)
			? QLocale::scriptToString(script)
			: QString();
	} else if ((subtag.size() == 2 && IsAsciiLetters(subtag))
		|| (subtag.size() == 3 && IsAsciiDigits(subtag))) {
		const auto territory = QLocale::codeToTerritory(subtag.toUpper());
		return (territory != QLocale::AnyTerritory)
			? QLocale::territoryToString(territory)
			: QString();
	}
	return QString();
}

[[nodiscard]] QString Capitalized(const QString &subtag) {
	return subtag.isEmpty()
		? subtag
		: (subtag.front().toUpper() + subtag.mid(1));
}

[[nodiscard]] QString VariantLabel(const QString &code) {
	if (!code.compare(u"uz-Latin-Russian"_q, Qt::CaseInsensitive)) {
		return tr::lng_dictation_variant_latin_russian(tr::now);
	}
	const auto subtags = code.split(u'-').mid(1);
	auto names = QStringList();
	for (const auto &subtag : subtags) {
		auto name = SystemSubtagName(subtag);
		if (name.isEmpty()) {
			break;
		}
		names.push_back(std::move(name));
	}
	if (names.size() != subtags.size()) {
		names.clear();
		for (const auto &subtag : subtags) {
			names.push_back(Capitalized(subtag));
		}
	}
	return names.join(u", "_q);
}

} // namespace

QString Folder() {
	return cWorkingDir() + u"tdata/speech/"_q;
}

QString LanguageName(const QString &base) {
	const auto code = BaseLanguage(base);
	const auto language = QLocale::codeToLanguage(code);
	if (language == QLocale::AnyLanguage || language == QLocale::C) {
		return code;
	}
	const auto id = LanguageId{ language };
	return (id.twoLetterCode() == code)
		? Ui::LanguageName(id)
		: Ui::LanguageNameLocal(id);
}

QString VariantName(const QString &code) {
	const auto language = LanguageName(code);
	if (!code.contains(u'-')) {
		return language;
	}
	return tr::lng_dictation_language_variant(
		tr::now,
		lt_language,
		language,
		lt_variant,
		VariantLabel(code));
}

Catalog::Catalog()
: _version(LibraryVersion())
, _store(std::make_unique<Store>(this))
, _timer([=] { check(); }) {
	_store->installedChanges() | rpl::on_next([=] {
		rebuild();
		_updates.fire({});
	}, _lifetime);
	if (_version > 0) {
		crl::on_main(this, [=] {
			start();
		});
	}
}

Catalog::~Catalog() = default;

Store &Catalog::store() const {
	return *_store;
}

bool Catalog::supported(not_null<Main::Session*> session) const {
	if (!_source || _empty) {
		return false;
	}
	const auto gate = session->appConfig().speechToText();
	return (gate == u"enabled"_q)
		|| (gate == u"premium"_q && session->premium());
}

rpl::producer<bool> Catalog::supportedValue(
		not_null<Main::Session*> session) const {
	const auto weak = base::make_weak(session);
	return rpl::make_producer<bool>([=](auto consumer) {
		auto result = rpl::lifetime();
		const auto strong = weak.get();
		if (!strong || strong->account().maybeSession() != strong) {
			consumer.put_next(false);
			consumer.put_done();
			return result;
		}
		struct State {
			rpl::lifetime sources;
			bool started = false;
		};
		const auto state = result.make_state<State>();
		strong->account().sessionChanges(
		) | rpl::on_next([=] {
			state->sources.destroy();
			consumer.put_next(false);
			consumer.put_done();
		}, result);
		rpl::merge(
			strong->appConfig().refreshed(),
			Data::AmPremiumValue(strong) | rpl::to_empty,
			_updates.events()
		) | rpl::on_next([=] {
			if (state->started) {
				consumer.put_next(supported(strong));
			}
		}, state->sources);
		state->started = true;
		consumer.put_next(supported(strong));
		return result;
	}) | rpl::distinct_until_changed();
}

const ModelList &Catalog::list() const {
	return _list;
}

rpl::producer<> Catalog::updates() const {
	return _updates.events();
}

Main::Session *Catalog::source() const {
	return _source;
}

int64 Catalog::fetchedAt() const {
	return _record.fetchedAt;
}

std::optional<Entry> Catalog::entry(const QString &key) const {
	const auto i = ranges::find_if(_list.entries, [&](const Entry &entry) {
		return !entry.superseded && (entry.key == key);
	});
	if (i == end(_list.entries)) {
		return std::nullopt;
	}
	return *i;
}

std::optional<Entry> Catalog::vad() const {
	if (_list.vad < 0) {
		return std::nullopt;
	}
	return _list.entries[_list.vad];
}

std::optional<Entry> Catalog::languageIdentifier() const {
	if (_list.languageIdentifier < 0) {
		return std::nullopt;
	}
	return _list.entries[_list.languageIdentifier];
}

std::optional<Model> Catalog::model(const QString &base) const {
	const auto i = _list.routes.find(BaseLanguage(base));
	if (i == end(_list.routes)) {
		return std::nullopt;
	}
	return _list.models[i->second];
}

std::vector<QString> Catalog::variants(const QString &base) const {
	const auto found = model(base);
	return found ? Variants(*found, base) : std::vector<QString>();
}

QString Catalog::chooseVariant(
		const QString &base,
		const QString &picked) const {
	const auto found = model(base);
	return found ? ChooseVariant(*found, base, picked) : BaseLanguage(base);
}

void Catalog::refresh() {
	if (_source && !_requestId && crl::now() >= _guardUntil) {
		_explicit = true;
		check();
	}
}

void Catalog::refreshReferences(
		FnMut<void(const Data::UpdatedFileReferences&)> done) {
	if (!_source) {
		done(Data::UpdatedFileReferences());
		return;
	}
	_waiters.push_back(std::move(done));
	check();
}

std::optional<Catalog::Record> Catalog::ParseRecord(const QByteArray &bytes) {
	auto stream = QDataStream(bytes);
	stream.setVersion(QDataStream::Qt_5_1);
	auto format = quint32();
	auto fetchedAt = qint64();
	auto appVersion = qint32();
	auto libraryVersion = qint32();
	auto serialized = QByteArray();
	stream >> format;
	if (format != kRecordFormat) {
		return std::nullopt;
	}
	stream >> fetchedAt >> appVersion >> libraryVersion >> serialized;
	auto list = ParseList(serialized);
	if (stream.status() != QDataStream::Ok
		|| !stream.atEnd()
		|| fetchedAt <= 0
		|| !list) {
		return std::nullopt;
	}
	return Record{
		.list = std::move(*list),
		.fetchedAt = fetchedAt,
		.appVersion = appVersion,
		.libraryVersion = libraryVersion,
	};
}

QByteArray Catalog::SerializeRecord(const Record &record) {
	auto result = QByteArray();
	auto stream = QDataStream(&result, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_5_1);
	stream
		<< kRecordFormat
		<< qint64(record.fetchedAt)
		<< qint32(record.appVersion)
		<< qint32(record.libraryVersion)
		<< SerializeList(record.list);
	return result;
}

void Catalog::start() {
	_store->start();
	load();

	Core::App().settings().proxy().connectionTypeChanges(
	) | rpl::on_next([=] {
		check();
	}, _lifetime);

	auto &domain = Core::App().domain();
	rpl::merge(
		domain.activeValue() | rpl::to_empty,
		domain.accountsChanges()
	) | rpl::on_next([=] {
		watchAccounts();
		selectSource();
	}, _lifetime);
}

void Catalog::load() {
	auto file = QFile(ListPath());
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto record = (file.size() <= kMaxRecordSize)
		? ParseRecord(file.readAll())
		: std::nullopt;
	if (record) {
		apply(*record);
	} else {
		LOG(("Speech Error: the model list cache is malformed."));
	}
}

void Catalog::write() const {
	const auto bytes = SerializeRecord(_record);
	if (bytes.size() > kMaxRecordSize
		|| !PrepareFolder()
		|| !WriteMetadata(ListPath(), bytes)) {
		LOG(("Speech Error: could not write the model list cache."));
	}
}

void Catalog::watchAccounts() {
	_accountsLifetime.destroy();
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		account->sessionChanges(
		) | rpl::on_next([=] {
			selectSource();
		}, _accountsLifetime);
	}
}

void Catalog::selectSource() {
	const auto session = SelectedSource();
	if (_source == session) {
		return;
	}
	_api.reset();
	_requestId = 0;
	_source = session;
	if (_source) {
		_api.emplace(&_source->mtp());
	}
	rebuild();
	auto waiters = _source ? std::vector<Waiter>() : base::take(_waiters);
	check();
	const auto weak = base::make_weak(this);
	for (auto &waiter : waiters) {
		waiter(Data::UpdatedFileReferences());
	}
	if (weak) {
		_updates.fire({});
	}
}

void Catalog::check() {
	if (Core::Quitting() || !_source || _requestId) {
		_timer.cancel();
		return;
	} else if (SelectedSource() != _source) {
		crl::on_main(this, [=] {
			selectSource();
		});
		return;
	}
	const auto wall = WallNow();
	const auto due = (_explicit || !_waiters.empty())
		? wall
		: ListRefreshAt({
			.fetchedAt = _record.fetchedAt,
			.appVersion = _record.appVersion,
			.libraryVersion = _record.libraryVersion,
			.empty = _empty,
		}, AppVersion, _version, wall);
	const auto delay = std::max(
		crl::time(due - wall),
		_guardUntil - crl::now());
	if (delay > 0) {
		_timer.callOnce(std::min(delay, crl::time(kListRefresh)));
	} else if (_source->mtp().dcstate() != MTP::ConnectedState) {
		_timer.callOnce(kListRequestInterval);
	} else {
		send();
	}
}

void Catalog::send() {
	_guardUntil = crl::now() + kListRequestInterval;
	_requestId = _api->request(MTPmessages_GetTranscriptionModels(
		MTP_int(_version)
	)).done([=](const MTPVector<MTPTranscriptionModel> &result) {
		_requestId = 0;
		received(result);
	}).fail([=](const MTP::Error &error) {
		_requestId = 0;
		failed(error);
	}).handleAllErrors().send();
}

void Catalog::received(const MTPVector<MTPTranscriptionModel> &list) {
	_explicit = false;
	apply({
		.list = list,
		.fetchedAt = WallNow(),
		.appVersion = AppVersion,
		.libraryVersion = _version,
	});
	write();
	rebuild();
	notify(true);
}

void Catalog::failed(const MTP::Error &error) {
	LOG(("Speech Error: model list request failed, %1 %2."
		).arg(error.code()
		).arg(error.type()));
	_explicit = false;
	if (!MTP::IsTemporaryError(error) && error.code() != 401) {
		received(MTP_vector<MTPTranscriptionModel>());
		return;
	} else if (MTP::IsFloodError(error)) {
		_guardUntil = std::max(_guardUntil, crl::now() + FloodWait(error));
	}
	notify(false);
}

void Catalog::apply(Record record) {
	_record = std::move(record);
	_entries = ListedEntries(_record.list);
}

void Catalog::rebuild() {
	_list = _source
		? BuildModelList(_entries, _store->installed())
		: ModelList();
	_empty = !ranges::contains(
		_list.entries,
		EntryKind::Recognizer,
		&Entry::kind);
}

void Catalog::notify(bool answered) {
	auto waiters = base::take(_waiters);
	const auto references = (answered && !waiters.empty())
		? Data::GetFileReferences(_record.list)
		: Data::UpdatedFileReferences();
	check();
	const auto weak = base::make_weak(this);
	for (auto &waiter : waiters) {
		waiter(references);
	}
	if (weak) {
		_updates.fire({});
	}
}

} // namespace Speech
