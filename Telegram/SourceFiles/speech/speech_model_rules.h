/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "base/flat_map.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <vector>

namespace Speech {

constexpr auto kListRequestInterval = int64(60) * 1000;
constexpr auto kEmptyListRefresh = int64(3600) * 1000;
constexpr auto kListRefresh = int64(86400) * 1000;
constexpr auto kMaxModelCodes = 256;
constexpr auto kMaxDocumentSize = int64(512) * 1024 * 1024;

enum class EntryKind : uchar {
	Recognizer,
	Vad,
	LanguageIdentifier,
	Paragraphs,
};

struct Document {
	uint64 id = 0;
	uint64 accessHash = 0;
	QByteArray fileReference;
	int64 size = 0;
	int32 dcId = 0;
};

struct ListStamps {
	int64 fetchedAt = 0;
	int32 appVersion = 0;
	int32 libraryVersion = 0;
	bool empty = false;
};

struct ListedEntry {
	std::vector<QString> codes;
	Document document;
	int version = 0;
};

struct InstalledEntry {
	std::vector<QString> codes;
	std::vector<QString> fileCodes;
	QString fileName;
	Document document;
};

struct Entry {
	QString key;
	std::vector<QString> codes;
	Document document;
	int version = 0;
	EntryKind kind = EntryKind::Recognizer;
	bool superseded = false;
};

struct Model {
	QString key;
	std::vector<QString> codes;
	std::vector<QString> effectiveCodes;
	std::vector<QString> bases;
	QString fileName;
	Document document;
	uint64 installedId = 0;
	int version = 0;
	bool listed = false;
};

struct LanguageRow {
	QString base;
	int model = 0;
};

struct ModelList {
	std::vector<Entry> entries;
	std::vector<Model> models;
	std::vector<LanguageRow> rows;
	base::flat_map<QString, int> routes;
	int vad = -1;
	int languageIdentifier = -1;
};

[[nodiscard]] bool IsSafeCode(const QString &code);
[[nodiscard]] EntryKind KindOf(const QString &key);
[[nodiscard]] QString BaseLanguage(const QString &code);
[[nodiscard]] QString SetKey(const std::vector<QString> &codes);
[[nodiscard]] QString ModelFileName(const std::vector<QString> &codes);
[[nodiscard]] bool IsSafeFileName(const QString &name);

[[nodiscard]] ModelList BuildModelList(
	const std::vector<ListedEntry> &listed,
	const std::vector<InstalledEntry> &installed);

[[nodiscard]] std::vector<QString> Variants(
	const Model &model,
	const QString &base);
[[nodiscard]] int Quality(const Model &model, const QString &base);
[[nodiscard]] QString ChooseVariant(
	const Model &model,
	const QString &base,
	const QString &picked = QString());

[[nodiscard]] int64 ListRefreshAt(
	const ListStamps &stamps,
	int32 appVersion,
	int32 libraryVersion,
	int64 now);

} // namespace Speech
