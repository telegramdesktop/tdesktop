/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "base/weak_ptr.h"
#include "mtproto/sender.h"
#include "speech/speech_model_rules.h"

namespace Data {
struct UpdatedFileReferences;
} // namespace Data

namespace Main {
class Session;
} // namespace Main

namespace Speech {

class Store;

[[nodiscard]] QString Folder();
[[nodiscard]] QString LanguageName(const QString &base);
[[nodiscard]] QString VariantName(const QString &code);

class Catalog final : public base::has_weak_ptr {
public:
	Catalog();
	~Catalog();

	[[nodiscard]] Store &store() const;

	[[nodiscard]] bool supported(not_null<Main::Session*> session) const;
	[[nodiscard]] rpl::producer<bool> supportedValue(
		not_null<Main::Session*> session) const;

	[[nodiscard]] const ModelList &list() const;
	[[nodiscard]] rpl::producer<> updates() const;
	[[nodiscard]] Main::Session *source() const;
	[[nodiscard]] int64 fetchedAt() const;

	[[nodiscard]] std::optional<Entry> entry(const QString &key) const;
	[[nodiscard]] std::optional<Entry> vad() const;
	[[nodiscard]] std::optional<Entry> languageIdentifier() const;
	[[nodiscard]] std::optional<Model> model(const QString &base) const;
	[[nodiscard]] std::vector<QString> variants(const QString &base) const;
	[[nodiscard]] QString chooseVariant(
		const QString &base,
		const QString &picked = QString()) const;

	void refresh();
	void refreshReferences(
		FnMut<void(const Data::UpdatedFileReferences&)> done);

private:
	struct Record {
		MTPVector<MTPTranscriptionModel> list;
		int64 fetchedAt = 0;
		int32 appVersion = 0;
		int32 libraryVersion = 0;
	};
	using Waiter = FnMut<void(const Data::UpdatedFileReferences&)>;

	[[nodiscard]] static std::optional<Record> ParseRecord(
		const QByteArray &bytes);
	[[nodiscard]] static QByteArray SerializeRecord(const Record &record);

	void start();
	void load();
	void write() const;
	void watchAccounts();
	void selectSource();
	void check();
	void send();
	void received(const MTPVector<MTPTranscriptionModel> &list);
	void failed(const MTP::Error &error);
	void apply(Record record);
	void rebuild();
	void notify(bool answered);

	const int32 _version = 0;
	const std::unique_ptr<Store> _store;
	Record _record;
	std::vector<ListedEntry> _entries;
	ModelList _list;
	Main::Session *_source = nullptr;
	std::optional<MTP::Sender> _api;
	mtpRequestId _requestId = 0;
	std::vector<Waiter> _waiters;
	base::Timer _timer;
	crl::time _guardUntil = 0;
	bool _empty = true;
	bool _explicit = false;
	rpl::event_stream<> _updates;
	rpl::lifetime _accountsLifetime;
	rpl::lifetime _lifetime;

};

} // namespace Speech
