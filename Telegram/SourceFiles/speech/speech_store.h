/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/weak_ptr.h"
#include "speech/speech_model_rules.h"
#include "speech/speech_native.h"

class FileLoader;

namespace Data {
struct UpdatedFileReferences;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Speech {

class Catalog;

struct Progress {
	int64 ready = 0;
	int64 total = 0;

	friend inline bool operator==(Progress, Progress) = default;
};

[[nodiscard]] bool AutoDownload(not_null<Main::Session*> session);
[[nodiscard]] QString ListPath();
[[nodiscard]] bool PrepareFolder();
[[nodiscard]] bool WriteMetadata(const QString &path, const QByteArray &bytes);

class Store final : public base::has_weak_ptr {
public:
	explicit Store(not_null<Catalog*> catalog);
	~Store();

	void start();

	[[nodiscard]] const std::vector<InstalledEntry> &installed() const;
	[[nodiscard]] rpl::producer<> installedChanges() const;

	[[nodiscard]] bool downloaded(const QString &key) const;
	[[nodiscard]] bool updateAvailable(const QString &key) const;
	[[nodiscard]] bool usable(not_null<Main::Session*> session) const;
	[[nodiscard]] Progress progress(const QString &key) const;
	[[nodiscard]] rpl::producer<Progress> progressValue(
		const QString &key) const;

	void acquireRecognizer(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(std::shared_ptr<const tinyasr_models>)> done);
	void acquireLanguageIdentifier(
		not_null<Main::Session*> session,
		FnMut<void(std::shared_ptr<const TinylidModel>)> done);
	void download(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(bool ok)> done);
	void update(
		not_null<Main::Session*> session,
		const QString &key,
		FnMut<void(bool ok)> done);
	void cancel(const QString &key);
	void deleteAll(FnMut<void(bool ok)> done);
	void refreshReference(
		uint64 documentId,
		FnMut<void(const Data::UpdatedFileReferences&)> done);

private:
	struct Ids {
		uint64 model = 0;
		uint64 vad = 0;
		uint64 paragraphs = 0;

		friend inline bool operator==(Ids, Ids) = default;
	};
	struct Owner {
		std::shared_ptr<const tinyasr_models> recognizer;
		std::shared_ptr<const TinylidModel> languageIdentifier;
		Ids ids;
	};
	using ReferencesHandler = FnMut<void(const Data::UpdatedFileReferences&)>;
	struct Loader {
		Entry entry;
		std::unique_ptr<FileLoader> loader;
		not_null<Main::Session*> session;
		QString path;
		int64 ready = 0;
		crl::time progressAt = 0;
		uint64 serial = 0;
		std::vector<ReferencesHandler> references;
	};
	struct Part {
		QString key;
		uint64 id = 0;
		int64 size = 0;
		bool finished = false;
	};
	struct Download {
		not_null<Main::Session*> session;
		std::vector<Part> parts;
		std::vector<FnMut<void(bool)>> waiters;
		crl::time askedAt = 0;
		bool asking = false;
	};
	using Waiters = std::vector<FnMut<void(Owner)>>;
	struct Pending {
		base::flat_map<QString, Download> downloads;
		base::flat_map<QString, Waiters> loads;
	};

	[[nodiscard]] Main::Session *source() const;
	[[nodiscard]] const InstalledEntry *installedEntry(
		const QString &key) const;
	[[nodiscard]] Ids installedIds(const QString &key) const;
	[[nodiscard]] std::optional<std::vector<Entry>> wanted(
		const QString &key,
		bool update) const;

	void scan();
	void acquire(
		not_null<Main::Session*> session,
		QString key,
		FnMut<void(Owner)> done);
	void request(
		not_null<Main::Session*> session,
		QString key,
		bool update,
		FnMut<void(bool)> done);
	void startDownload(
		const QString &key,
		const std::vector<Entry> &entries,
		FnMut<void(bool)> done);
	[[nodiscard]] bool clashes(const Entry &entry) const;
	void startLoader(not_null<Main::Session*> session, const Entry &entry);
	[[nodiscard]] Loader *lookup(uint64 id, uint64 serial);
	void progressed(uint64 id, uint64 serial, int64 ready);
	void transferred(uint64 id, uint64 serial);
	void unpacked(uint64 id, uint64 serial, uint64 generation, bool ok);
	void failed(uint64 id, uint64 serial);
	void settle(const QString &key, uint64 id, bool ok, bool changed);
	void askList();
	void answered(bool fresh);
	[[nodiscard]] bool finalize(const Entry &entry, const QString &part);
	void publish(
		bool changed,
		std::vector<FnMut<void(bool)>> waiters,
		bool ok);

	void load(const QString &key, FnMut<void(Owner)> done);
	void startLoad(const QString &key, Waiters waiters);
	void loaded(
		uint64 generation,
		const QString &key,
		Ids ids,
		LoadedModels result);
	void remove(const QString &key);
	void refreshOwners();

	void checkLanguageIdentifier();
	void armStalls();
	void checkStalls();
	void watch(not_null<Main::Session*> session);
	void sessionGone(not_null<Main::Session*> session);
	[[nodiscard]] Pending reset();
	void fail(Pending pending);

	const not_null<Catalog*> _catalog;
	std::vector<InstalledEntry> _installed;
	base::flat_map<QString, Owner> _owners;
	base::flat_map<uint64, Loader> _loaders;
	base::flat_map<QString, Download> _downloads;
	base::flat_map<QString, Waiters> _loads;
	base::flat_map<not_null<Main::Session*>, rpl::lifetime> _watched;
	base::Timer _stallTimer;
	crl::time _lidAskedAt = 0;
	uint64 _lidChecked = 0;
	uint64 _generation = 0;
	uint64 _serial = 0;
	bool _reasking = false;
	rpl::event_stream<> _installedChanges;
	rpl::event_stream<> _progressChanges;
	rpl::lifetime _lifetime;

};

} // namespace Speech
