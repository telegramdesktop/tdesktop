/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_model_rules.h"
#include "speech/speech_routing.h"

#include "tests/test_named_checks.hpp"

#include <QtCore/QStringList>

#include <range/v3/algorithm/contains.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace {

using namespace Speech;
using Test::NamedChecks::Check;
using Test::NamedChecks::FirstFailure;

[[nodiscard]] ListedEntry Listed(
		std::vector<QString> codes,
		uint64 id,
		int version,
		int64 size = 1000) {
	return {
		.codes = std::move(codes),
		.document = { .id = id, .size = size },
		.version = version,
	};
}

[[nodiscard]] InstalledEntry Installed(
		std::vector<QString> codes,
		uint64 id,
		QString fileName,
		std::vector<QString> fileCodes = {},
		int64 size = 1000) {
	return {
		.codes = std::move(codes),
		.fileCodes = std::move(fileCodes),
		.fileName = std::move(fileName),
		.document = { .id = id, .size = size },
	};
}

[[nodiscard]] std::vector<ListedEntry> GuideList() {
	return {
		Listed({ u"tinylid"_q }, 1, 1),
		Listed({ u"silero-vad"_q }, 2, 1),
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 3, 2),
		Listed({ u"en"_q, u"ru"_q, u"uz"_q }, 4, 2),
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 5, 3),
		Listed({ u"id"_q }, 6, 2),
		Listed({ u"id"_q, u"ms"_q }, 7, 2),
	};
}

[[nodiscard]] std::vector<ListedEntry> Reversed(
		std::vector<ListedEntry> list) {
	std::reverse(begin(list), end(list));
	return list;
}

[[nodiscard]] const Model &ModelAt(const ModelList &list, int index) {
	static const auto missing = Model();
	return (index >= 0 && index < int(list.models.size()))
		? list.models[index]
		: missing;
}

[[nodiscard]] QString Join(const std::vector<QString> &codes) {
	return QStringList(begin(codes), end(codes)).join(u',');
}

[[nodiscard]] QString Keys(const ModelList &list) {
	auto result = QStringList();
	for (const auto &model : list.models) {
		result.push_back(model.key);
	}
	return result.join(u" | "_q);
}

[[nodiscard]] QString FileNames(const ModelList &list) {
	auto result = QStringList();
	for (const auto &model : list.models) {
		result.push_back(model.fileName);
	}
	return result.join(u" | "_q);
}

[[nodiscard]] QString Rows(const ModelList &list) {
	auto result = QStringList();
	for (const auto &row : list.rows) {
		result.push_back(row.base + u':' + QString::number(row.model));
	}
	return result.join(u' ');
}

[[nodiscard]] QString Routes(const ModelList &list) {
	auto result = QStringList();
	for (const auto &[base, model] : list.routes) {
		result.push_back(base + u':' + QString::number(model));
	}
	return result.join(u' ');
}

[[nodiscard]] QString Superseded(const ModelList &list) {
	auto result = QStringList();
	for (const auto &entry : list.entries) {
		if (entry.superseded) {
			result.push_back(QString::number(entry.document.id));
		}
	}
	return result.join(u' ');
}

[[nodiscard]] QString KindName(EntryKind kind) {
	switch (kind) {
	case EntryKind::Recognizer: return u"recognizer"_q;
	case EntryKind::Vad: return u"vad"_q;
	case EntryKind::LanguageIdentifier: return u"lid"_q;
	case EntryKind::Paragraphs: return u"par"_q;
	}
	return QString();
}

[[nodiscard]] QString Entries(const ModelList &list) {
	auto result = QStringList();
	for (const auto &entry : list.entries) {
		result.push_back(u"%1/%2/%3"_q
			.arg(entry.key, KindName(entry.kind))
			.arg(entry.document.id));
	}
	return result.join(u' ');
}

[[nodiscard]] QString DescribeEntry(const ModelList &list, int index) {
	if (index < 0 || index >= int(list.entries.size())) {
		return u"none"_q;
	}
	const auto &entry = list.entries[index];
	return u"%1 doc=%2 v%3"_q
		.arg(entry.key)
		.arg(entry.document.id)
		.arg(entry.version);
}

[[nodiscard]] QString Describe(const ModelList &list, int index) {
	if (index < 0 || index >= int(list.models.size())) {
		return u"none"_q;
	}
	const auto &model = list.models[index];
	return u"%1 [%2] [%3] [%4] %5 doc=%6 size=%7 installed=%8 v%9 %10"_q
		.arg(
			model.key,
			Join(model.codes),
			Join(model.effectiveCodes),
			Join(model.bases),
			model.fileName)
		.arg(model.document.id)
		.arg(model.document.size)
		.arg(model.installedId)
		.arg(model.version)
		.arg(model.listed ? u"listed"_q : u"local"_q);
}

[[nodiscard]] QString Expect(
		const char *what,
		const QString &got,
		const QString &expected) {
	return (got == expected)
		? QString()
		: u"%1: got \"%2\", expected \"%3\""_q.arg(
			QString::fromLatin1(what),
			got,
			expected);
}

[[nodiscard]] QString ExpectNumber(const char *what, int got, int expected) {
	return Expect(what, QString::number(got), QString::number(expected));
}

[[nodiscard]] QString ExpectTrue(const char *what, bool condition) {
	return condition
		? QString()
		: u"%1: expected true"_q.arg(QString::fromLatin1(what));
}

[[nodiscard]] QString CheckEnRuUzSuperseded() {
	const auto list = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 3, 1),
		Listed({ u"en"_q, u"ru"_q, u"uz"_q }, 4, 1),
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 5, 1),
	}, {});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"en,ru,uk | uz-cyrl,uz-latin-russian,uz-latn"_q),
		Expect("superseded", Superseded(list), u"4"_q),
		Expect("rows", Rows(list), u"en:0 ru:0 uk:0 uz:1"_q),
	});
}

[[nodiscard]] QString CheckIdSuperseded() {
	const auto entries = std::vector<ListedEntry>{
		Listed({ u"id"_q }, 6, 1),
		Listed({ u"id"_q, u"ms"_q }, 7, 1),
	};
	const auto forward = BuildModelList(entries, {});
	const auto backward = BuildModelList(Reversed(entries), {});
	return FirstFailure({
		Expect("forward models", Keys(forward), u"id,ms"_q),
		Expect("forward superseded", Superseded(forward), u"6"_q),
		Expect("backward models", Keys(backward), u"id,ms"_q),
		Expect("backward superseded", Superseded(backward), u"6"_q),
	});
}

[[nodiscard]] QString CheckGuideList() {
	const auto list = BuildModelList(GuideList(), {});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"en,ru,uk | uz-cyrl,uz-latin-russian,uz-latn | id,ms"_q),
		Expect(
			"files",
			FileNames(list),
			u"en-ru-uk.tzf | uz-Latn+uz-Latin-Russian+uz-Cyrl.tzf"
			" | id-ms.tzf"_q),
		Expect("rows", Rows(list), u"en:0 ru:0 uk:0 uz:1 id:2 ms:2"_q),
		Expect(
			"routes",
			Routes(list),
			u"en:0 id:2 ms:2 ru:0 uk:0 uz:1"_q),
		Expect("superseded", Superseded(list), u"4 6"_q),
		Expect(
			"vad",
			DescribeEntry(list, list.vad),
			u"silero-vad doc=2 v1"_q),
		Expect(
			"lid",
			DescribeEntry(list, list.languageIdentifier),
			u"tinylid doc=1 v1"_q),
		Expect(
			"uzbek",
			Describe(list, 1),
			u"uz-cyrl,uz-latin-russian,uz-latn"
			" [uz-Latn,uz-Latin-Russian,uz-Cyrl]"
			" [uz-Latn,uz-Latin-Russian,uz-Cyrl] [uz]"
			" uz-Latn+uz-Latin-Russian+uz-Cyrl.tzf"
			" doc=5 size=1000 installed=0 v3 listed"_q),
	});
}

[[nodiscard]] QString CheckGuideListReversed() {
	const auto list = BuildModelList(Reversed(GuideList()), {});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"id,ms | uz-cyrl,uz-latin-russian,uz-latn | en,ru,uk"_q),
		Expect("rows", Rows(list), u"id:0 ms:0 uz:1 en:2 ru:2 uk:2"_q),
		Expect(
			"routes",
			Routes(list),
			u"en:2 id:0 ms:0 ru:2 uk:2 uz:1"_q),
		Expect("superseded", Superseded(list), u"6 4"_q),
		Expect(
			"vad",
			DescribeEntry(list, list.vad),
			u"silero-vad doc=2 v1"_q),
		Expect(
			"lid",
			DescribeEntry(list, list.languageIdentifier),
			u"tinylid doc=1 v1"_q),
	});
}

[[nodiscard]] QString CheckOlderUzbekEitherOrder() {
	const auto entries = std::vector<ListedEntry>{
		Listed({ u"uz"_q }, 10, 2),
		Listed({ u"uz-cyrl"_q, u"uz-latin-russian"_q, u"uz-latn"_q }, 11, 3),
	};
	const auto forward = BuildModelList(entries, {});
	const auto backward = BuildModelList(Reversed(entries), {});
	return FirstFailure({
		Expect(
			"forward models",
			Keys(forward),
			u"uz-cyrl,uz-latin-russian,uz-latn"_q),
		Expect("forward superseded", Superseded(forward), u"10"_q),
		Expect("forward routes", Routes(forward), u"uz:0"_q),
		Expect(
			"backward models",
			Keys(backward),
			u"uz-cyrl,uz-latin-russian,uz-latn"_q),
		Expect("backward superseded", Superseded(backward), u"10"_q),
		Expect("backward routes", Routes(backward), u"uz:0"_q),
	});
}

[[nodiscard]] QString CheckEqualQualityNewerVersion() {
	const auto entries = std::vector<ListedEntry>{
		Listed({ u"uz-Latn"_q, u"uz-Cyrl"_q }, 20, 3),
		Listed({ u"uz-Cyrl"_q, u"uz-Arab"_q }, 21, 4),
	};
	const auto forward = BuildModelList(entries, {});
	const auto backward = BuildModelList(Reversed(entries), {});
	const auto unversioned = BuildModelList({
		Listed({ u"uz-Latn"_q, u"uz-Cyrl"_q }, 20, 3),
		Listed({ u"uz-Cyrl"_q, u"uz-Arab"_q }, 21, 3),
	}, {});
	return FirstFailure({
		Expect("forward models", Keys(forward), u"uz-arab,uz-cyrl"_q),
		Expect("forward superseded", Superseded(forward), u"20"_q),
		Expect("backward models", Keys(backward), u"uz-arab,uz-cyrl"_q),
		Expect("backward superseded", Superseded(backward), u"20"_q),
		Expect(
			"same version models",
			Keys(unversioned),
			u"uz-cyrl,uz-latn | uz-arab,uz-cyrl"_q),
		Expect("same version routes", Routes(unversioned), u"uz:0"_q),
		Expect("same version superseded", Superseded(unversioned), u""_q),
	});
}

[[nodiscard]] QString CheckNewerWithFewerVariants() {
	const auto list = BuildModelList({
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 30, 3),
		Listed({ u"uz"_q }, 31, 4),
	}, {});
	return FirstFailure({
		Expect("models", Keys(list), u"uz"_q),
		Expect("superseded", Superseded(list), u"30"_q),
		ExpectNumber("quality", Quality(ModelAt(list, 0), u"uz"_q), 2),
	});
}

[[nodiscard]] QString CheckCoalescedDuplicates() {
	const auto same = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 40, 2),
		Listed({ u"UK"_q, u"en"_q, u"RU"_q }, 41, 2),
	}, {});
	const auto newer = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 40, 2),
		Listed({ u"uk"_q, u"en"_q, u"ru"_q }, 41, 3),
	}, {});
	return FirstFailure({
		Expect(
			"same model",
			Describe(same, 0),
			u"en,ru,uk [en,ru,uk] [en,ru,uk] [en,ru,uk] en-ru-uk.tzf"
			" doc=40 size=1000 installed=0 v2 listed"_q),
		ExpectNumber("same count", int(same.models.size()), 1),
		Expect("same superseded", Superseded(same), u"41"_q),
		Expect(
			"newer model",
			Describe(newer, 0),
			u"en,ru,uk [uk,en,ru] [uk,en,ru] [uk,en,ru] uk-en-ru.tzf"
			" doc=41 size=1000 installed=0 v3 listed"_q),
		ExpectNumber("newer count", int(newer.models.size()), 1),
		Expect("newer superseded", Superseded(newer), u"40"_q),
	});
}

[[nodiscard]] QString CheckUzbekScores() {
	const auto guide = BuildModelList(GuideList(), {});
	const auto bare = BuildModelList({ Listed({ u"uz"_q }, 50, 2) }, {});
	return FirstFailure({
		ExpectNumber("three variants", Quality(ModelAt(guide, 1), u"uz"_q), 7),
		ExpectNumber("upper base", Quality(ModelAt(guide, 1), u"UZ"_q), 7),
		ExpectNumber("bare", Quality(ModelAt(bare, 0), u"uz"_q), 2),
		ExpectNumber("missing", Quality(ModelAt(guide, 0), u"uz"_q), 0),
		ExpectNumber("plain", Quality(ModelAt(guide, 0), u"en"_q), 2),
	});
}

[[nodiscard]] QString CheckEnglishRowFirstModel() {
	const auto guide = BuildModelList(GuideList(), {});
	const auto list = BuildModelList({
		Listed({ u"fa"_q, u"en"_q }, 60, 1),
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 61, 1),
	}, {});
	return FirstFailure({
		Expect("guide rows", Rows(guide), u"en:0 ru:0 uk:0 uz:1 id:2 ms:2"_q),
		Expect("models", Keys(list), u"en,fa | en,ru,uk"_q),
		Expect("rows", Rows(list), u"fa:0 en:0 ru:1 uk:1"_q),
	});
}

[[nodiscard]] QString CheckFirstRowBestRoute() {
	const auto list = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 70, 1),
		Listed({ u"en-US"_q, u"en-GB"_q, u"de"_q }, 71, 1),
	}, {});
	return FirstFailure({
		Expect("models", Keys(list), u"en,ru,uk | de,en-gb,en-us"_q),
		Expect("rows", Rows(list), u"en:0 ru:0 uk:0 de:1"_q),
		Expect("routes", Routes(list), u"de:1 en:1 ru:0 uk:0"_q),
	});
}

[[nodiscard]] QString CheckModelWithoutEnglish() {
	const auto list = BuildModelList({
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 80, 3),
		Listed({ u"fa"_q }, 81, 1),
	}, {});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"uz-cyrl,uz-latin-russian,uz-latn | fa"_q),
		Expect("rows", Rows(list), u"uz:0 fa:1"_q),
		Expect("routes", Routes(list), u"fa:1 uz:0"_q),
		ExpectTrue("no english", !list.routes.contains(u"en"_q)),
	});
}

[[nodiscard]] QString CheckPruneRestartsAfterRemoval() {
	const auto list = BuildModelList({
		Listed({ u"en-US"_q, u"ru"_q }, 90, 1),
		Listed({ u"en-GB"_q, u"ru"_q }, 91, 1),
		Listed({ u"en"_q, u"en-US"_q, u"en-GB"_q }, 92, 1),
	}, {});
	return FirstFailure({
		Expect("models", Keys(list), u"en-gb,ru | en,en-gb,en-us"_q),
		Expect("rows", Rows(list), u"en:0 ru:0"_q),
		Expect("routes", Routes(list), u"en:1 ru:0"_q),
		Expect("superseded", Superseded(list), u"90"_q),
	});
}

[[nodiscard]] QString CheckCaseAndOrder() {
	return FirstFailure({
		Expect(
			"mixed case",
			SetKey({ u"EN"_q, u"ru"_q, u"Uk"_q }),
			u"en,ru,uk"_q),
		Expect(
			"reordered",
			SetKey({ u"uk"_q, u"en"_q, u"RU"_q }),
			u"en,ru,uk"_q),
		Expect("repeated", SetKey({ u"en"_q, u"EN"_q }), u"en"_q),
		Expect(
			"subtags",
			SetKey({ u"uz-Latn"_q, u"UZ-cyrl"_q }),
			u"uz-cyrl,uz-latn"_q),
		Expect(
			"base",
			BaseLanguage(u"UZ-Latin-Russian"_q),
			u"uz"_q),
		Expect("bare base", BaseLanguage(u"Fa"_q), u"fa"_q),
	});
}

[[nodiscard]] QString CheckIgnoredEntries() {
	const auto list = BuildModelList({
		Listed({}, 100, 1),
		Listed({ u"en"_q }, 0, 1),
		Listed({ u"en"_q }, 101, 1, 0),
		Listed({
			u""_q,
			u"../x"_q,
			u"a/b"_q,
			u"en "_q,
			u"ру"_q,
			u"-x"_q,
			u"x--y"_q,
			u"x-"_q,
			QString(65, u'a'),
		}, 102, 1),
		Listed({
			u"de"_q,
			u""_q,
			u"de/x"_q,
			u"DE"_q,
			u"fr"_q,
		}, 103, 1),
		Listed({ u"con"_q }, 104, 1),
		Listed({ u"es"_q }, 105, 1, kMaxDocumentSize + 1),
	}, {});
	return FirstFailure({
		Expect("entries", Entries(list), u"de,fr/recognizer/103"_q),
		Expect("models", Keys(list), u"de,fr"_q),
		Expect(
			"codes",
			list.entries.empty() ? QString() : Join(list.entries[0].codes),
			u"de,fr"_q),
	});
}

[[nodiscard]] QString CheckSingletonSpecials() {
	const auto list = BuildModelList({
		Listed({ u"TinyLid"_q }, 110, 1),
		Listed({ u"Silero-VAD"_q }, 111, 1),
		Listed({ u"tinylid"_q, u"en"_q }, 112, 1),
		Listed({ u"tinylid"_q }, 113, 2),
		Listed({ u"silero-vad"_q }, 114, 1),
		Listed({ u"TinyPar"_q }, 116, 2),
		Listed({ u"de"_q }, 117, 1),
		Listed({ u"tinypar"_q }, 118, 1),
	}, {});
	const auto installed = BuildModelList({}, {
		Installed({ u"silero-vad"_q }, 115, u"silero_vad.onnx"_q),
		Installed({ u"tinypar"_q }, 119, u"tinypar.tpar"_q),
	});
	return FirstFailure({
		Expect(
			"entries",
			Entries(list),
			u"tinylid/lid/110 silero-vad/vad/111 en,tinylid/recognizer/112"
			" tinylid/lid/113 silero-vad/vad/114 tinypar/par/116"
			" de/recognizer/117 tinypar/par/118"_q),
		Expect(
			"lid",
			DescribeEntry(list, list.languageIdentifier),
			u"tinylid doc=113 v2"_q),
		Expect(
			"vad",
			DescribeEntry(list, list.vad),
			u"silero-vad doc=111 v1"_q),
		Expect("superseded", Superseded(list), u"110 114 118"_q),
		Expect("models", Keys(list), u"en,tinylid | de"_q),
		Expect("rows", Rows(list), u"tinylid:0 en:0 de:1"_q),
		Expect("installed special", Keys(installed), u""_q),
	});
}

[[nodiscard]] QString CheckDefaultUzbekLatin() {
	const auto list = BuildModelList({
		Listed({ u"uz-Cyrl"_q, u"uz-Latin-Russian"_q, u"uz-Latn"_q }, 120, 3),
	}, {});
	const auto lower = BuildModelList({
		Listed({ u"uz-cyrl"_q, u"uz-latin-russian"_q, u"uz-latn"_q }, 121, 3),
	}, {});
	return FirstFailure({
		Expect(
			"variants",
			Join(Variants(ModelAt(list, 0), u"uz"_q)),
			u"uz-Cyrl,uz-Latin-Russian,uz-Latn"_q),
		Expect(
			"default",
			ChooseVariant(ModelAt(list, 0), u"uz"_q),
			u"uz-Latn"_q),
		Expect(
			"lower case",
			ChooseVariant(ModelAt(lower, 0), u"uz"_q),
			u"uz-latn"_q),
	});
}

[[nodiscard]] QString CheckDefaultFallbacks() {
	const auto serbian = BuildModelList({
		Listed({ u"sr-Latn"_q, u"sr-Cyrl"_q }, 130, 1),
	}, {});
	const auto noScript = BuildModelList({
		Listed({ u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 131, 1),
	}, {});
	const auto unknown = BuildModelList({
		Listed({ u"qaa-Foo"_q, u"qaa-Bar"_q }, 132, 1),
	}, {});
	const auto plain = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 133, 1),
	}, {});
	return FirstFailure({
		Expect(
			"likely script",
			ChooseVariant(ModelAt(serbian, 0), u"sr"_q),
			u"sr-Cyrl"_q),
		Expect(
			"first code",
			ChooseVariant(ModelAt(noScript, 0), u"uz"_q),
			u"uz-Latin-Russian"_q),
		Expect(
			"unknown language",
			ChooseVariant(ModelAt(unknown, 0), u"qaa"_q),
			u"qaa-Foo"_q),
		Expect("bare code", ChooseVariant(ModelAt(plain, 0), u"ru"_q), u"ru"_q),
		Expect(
			"missing base",
			ChooseVariant(ModelAt(plain, 0), u"DE"_q),
			u"de"_q),
	});
}

[[nodiscard]] QString CheckPickedVariant() {
	const auto list = BuildModelList({
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 140, 3),
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 141, 2),
	}, {});
	const auto &uzbek = ModelAt(list, 0);
	return FirstFailure({
		Expect(
			"upper case",
			ChooseVariant(uzbek, u"uz"_q, u"UZ-LATIN-RUSSIAN"_q),
			u"uz-Latin-Russian"_q),
		Expect(
			"lower case",
			ChooseVariant(uzbek, u"uz"_q, u"uz-cyrl"_q),
			u"uz-Cyrl"_q),
		Expect(
			"missing pick",
			ChooseVariant(uzbek, u"uz"_q, u"uz-Arab"_q),
			u"uz-Latn"_q),
		Expect(
			"other base pick",
			ChooseVariant(uzbek, u"uz"_q, u"ru"_q),
			u"uz-Latn"_q),
		Expect(
			"bare pick",
			ChooseVariant(ModelAt(list, 1), u"ru"_q, u"RU"_q),
			u"ru"_q),
	});
}

[[nodiscard]] QString CheckFileNames() {
	return FirstFailure({
		Expect(
			"plain",
			ModelFileName({ u"en"_q, u"ru"_q, u"uk"_q }),
			u"en-ru-uk.tzf"_q),
		Expect(
			"subtags",
			ModelFileName({
				u"uz-Latn"_q,
				u"uz-Latin-Russian"_q,
				u"uz-Cyrl"_q,
			}),
			u"uz-Latn+uz-Latin-Russian+uz-Cyrl.tzf"_q),
		Expect("lone region", ModelFileName({ u"en-US"_q }), u"en-US.tzf"_q),
		Expect(
			"mixed",
			ModelFileName({ u"en"_q, u"en-US"_q }),
			u"en+en-US.tzf"_q),
		Expect("empty", ModelFileName({}), u""_q),
	});
}

[[nodiscard]] QString CheckSafeFileNames() {
	const auto safe = {
		u"en-ru-uk.tzf"_q,
		u"uz-Latn+uz-Latin-Russian+uz-Cyrl.tzf"_q,
		u"silero_vad.onnx"_q,
		u"tinylid.bin"_q,
		u"console.tzf"_q,
	};
	const auto unsafe = {
		QString(),
		u".tzf"_q,
		u".."_q,
		u"../en.tzf"_q,
		u"a/b.tzf"_q,
		u"a\\b.tzf"_q,
		u"en.tzf."_q,
		u"en ru.tzf"_q,
		u"ру.tzf"_q,
		u"con.tzf"_q,
		u"LPT1"_q,
		u"Nul.bin"_q,
		QString(201, u'a'),
	};
	for (const auto &name : safe) {
		if (!IsSafeFileName(name)) {
			return u"rejected \"%1\""_q.arg(name);
		}
	}
	for (const auto &name : unsafe) {
		if (IsSafeFileName(name)) {
			return u"accepted \"%1\""_q.arg(name);
		}
	}
	return QString();
}

[[nodiscard]] QString CheckInstalledNameIdentity() {
	const auto listed = std::vector<ListedEntry>{
		Listed({ u"UK"_q, u"ru"_q, u"EN"_q }, 150, 2),
	};
	const auto fresh = BuildModelList(listed, {});
	const auto installed = BuildModelList(listed, {
		Installed({ u"en"_q, u"ru"_q, u"uk"_q }, 149, u"en-ru-uk.tzf"_q),
	});
	const auto escaped = BuildModelList(listed, {
		Installed({ u"en"_q, u"ru"_q, u"uk"_q }, 149, u"../en-ru-uk.tzf"_q),
	});
	const auto localEscaped = BuildModelList({}, {
		Installed({ u"fa"_q }, 151, u"../fa.tzf"_q),
	});
	return FirstFailure({
		Expect(
			"fresh",
			Describe(fresh, 0),
			u"en,ru,uk [UK,ru,EN] [UK,ru,EN] [uk,ru,en] UK-ru-EN.tzf"
			" doc=150 size=1000 installed=0 v2 listed"_q),
		Expect(
			"installed",
			Describe(installed, 0),
			u"en,ru,uk [UK,ru,EN] [UK,ru,EN] [uk,ru,en] en-ru-uk.tzf"
			" doc=150 size=1000 installed=149 v2 listed"_q),
		Expect(
			"escaped",
			Describe(escaped, 0),
			u"en,ru,uk [UK,ru,EN] [UK,ru,EN] [uk,ru,en] UK-ru-EN.tzf"
			" doc=150 size=1000 installed=0 v2 listed"_q),
		Expect("local escaped", Keys(localEscaped), u""_q),
	});
}

[[nodiscard]] QString CheckLocalOnlyModels() {
	const auto list = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 3, 2),
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 5, 3),
	}, {
		Installed({ u"fa"_q }, 160, u"fa.tzf"_q, {}, 900),
		Installed({ u"uz"_q }, 161, u"uz.tzf"_q),
		Installed({ u"en"_q, u"ru"_q, u"uz"_q }, 162, u"en-ru-uz.tzf"_q),
		Installed({ u"FA"_q }, 163, u"FA.tzf"_q),
	});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"en,ru,uk | uz-cyrl,uz-latin-russian,uz-latn | fa"_q),
		Expect(
			"local",
			Describe(list, 2),
			u"fa [fa] [fa] [fa] fa.tzf doc=160 size=900 installed=160"
			" v0 local"_q),
		Expect("rows", Rows(list), u"en:0 ru:0 uk:0 uz:1 fa:2"_q),
		Expect("superseded", Superseded(list), u""_q),
	});
}

[[nodiscard]] QString CheckLocalOfOutdatedRecord() {
	const auto list = BuildModelList({
		Listed({ u"uz"_q }, 170, 2),
		Listed({ u"uz-Latn"_q, u"uz-Latin-Russian"_q, u"uz-Cyrl"_q }, 171, 3),
	}, {
		Installed({ u"UZ"_q }, 170, u"uz.tzf"_q),
	});
	const auto richerOutdated = BuildModelList({
		Listed({ u"uz-Latn"_q, u"uz-Cyrl"_q }, 172, 2),
		Listed({ u"uz"_q }, 173, 3),
	}, {
		Installed(
			{ u"uz-Cyrl"_q, u"uz-Latn"_q },
			172,
			u"uz-Latn+uz-Cyrl.tzf"_q),
	});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"uz-cyrl,uz-latin-russian,uz-latn"_q),
		Expect("richer outdated models", Keys(richerOutdated), u"uz"_q),
		Expect(
			"richer outdated superseded",
			Superseded(richerOutdated),
			u"172"_q),
		Expect(
			"entries",
			Entries(list),
			u"uz/recognizer/170"
			" uz-cyrl,uz-latin-russian,uz-latn/recognizer/171"_q),
		Expect("superseded", Superseded(list), u"170"_q),
		Expect(
			"model",
			Describe(list, 0),
			u"uz-cyrl,uz-latin-russian,uz-latn"
			" [uz-Latn,uz-Latin-Russian,uz-Cyrl]"
			" [uz-Latn,uz-Latin-Russian,uz-Cyrl] [uz]"
			" uz-Latn+uz-Latin-Russian+uz-Cyrl.tzf"
			" doc=171 size=1000 installed=0 v3 listed"_q),
	});
}

[[nodiscard]] QString CheckFileCodesKeepIdentity() {
	const auto listed = std::vector<ListedEntry>{
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 180, 2, 30),
		Listed({ u"be"_q }, 181, 1),
	};
	const auto loaded = BuildModelList(listed, {
		Installed(
			{ u"uk"_q, u"EN"_q, u"ru"_q },
			180,
			u"en-ru-uk.tzf"_q,
			{ u"en"_q, u"ru"_q, u"uk"_q, u"be"_q },
			45),
	});
	const auto unloaded = BuildModelList(listed, {
		Installed(
			{ u"en"_q, u"ru"_q, u"uk"_q },
			180,
			u"en-ru-uk.tzf"_q,
			{},
			45),
	});
	return FirstFailure({
		Expect(
			"loaded model",
			Describe(loaded, 0),
			u"en,ru,uk [en,ru,uk] [en,ru,uk,be] [en,ru,uk,be]"
			" en-ru-uk.tzf doc=180 size=30 installed=180 v2 listed"_q),
		Expect("loaded models", Keys(loaded), u"en,ru,uk"_q),
		Expect("loaded rows", Rows(loaded), u"en:0 ru:0 uk:0 be:0"_q),
		Expect("loaded routes", Routes(loaded), u"be:0 en:0 ru:0 uk:0"_q),
		Expect("loaded superseded", Superseded(loaded), u"181"_q),
		Expect(
			"loaded key",
			SetKey(ModelAt(loaded, 0).codes),
			u"en,ru,uk"_q),
		Expect(
			"unloaded model",
			Describe(unloaded, 0),
			u"en,ru,uk [en,ru,uk] [en,ru,uk] [en,ru,uk]"
			" en-ru-uk.tzf doc=180 size=30 installed=180 v2 listed"_q),
		Expect("unloaded models", Keys(unloaded), u"en,ru,uk | be"_q),
	});
}

[[nodiscard]] QString CheckNativeFileCodes() {
	const auto list = BuildModelList({
		Listed({ u"en"_q, u"uz"_q }, 190, 1),
	}, {
		Installed(
			{ u"en"_q, u"uz"_q },
			190,
			u"en-uz.tzf"_q,
			{ u"en"_q, u"uz_cyrillic"_q, u"EN"_q, QString() }),
	});
	return FirstFailure({
		Expect(
			"model",
			Describe(list, 0),
			u"en,uz [en,uz] [en,uz_cyrillic] [en,uz_cyrillic]"
			" en-uz.tzf doc=190 size=1000 installed=190 v1 listed"_q),
		Expect("rows", Rows(list), u"en:0 uz_cyrillic:0"_q),
	});
}

constexpr auto kStart = int64(1'700'000'000'000);
constexpr auto kMinute = int64(60'000);
constexpr auto kHour = int64(3'600'000);
constexpr auto kDay = int64(86'400'000);
constexpr auto kAppVersion = 7004006;
constexpr auto kLibraryVersion = 6;

[[nodiscard]] ListStamps Fetched(bool empty) {
	return {
		.fetchedAt = kStart,
		.appVersion = kAppVersion,
		.libraryVersion = kLibraryVersion,
		.empty = empty,
	};
}

[[nodiscard]] QString RefreshState(
		const ListStamps &stamps,
		int64 now,
		int32 appVersion = kAppVersion,
		int32 libraryVersion = kLibraryVersion) {
	const auto at = ListRefreshAt(stamps, appVersion, libraryVersion, now);
	return u"%1 %2"_q
		.arg(at - kStart)
		.arg((at <= now) ? u"due"_q : u"wait"_q);
}

[[nodiscard]] QString CheckDailyRefresh() {
	const auto stamps = Fetched(false);
	return FirstFailure({
		Expect(
			"before",
			RefreshState(stamps, kStart + kDay - 1),
			u"86400000 wait"_q),
		Expect(
			"at",
			RefreshState(stamps, kStart + kDay),
			u"86400000 due"_q),
		Expect(
			"fresh restart",
			RefreshState(stamps, kStart + kHour),
			u"86400000 wait"_q),
	});
}

[[nodiscard]] QString CheckEmptyRefresh() {
	const auto stamps = Fetched(true);
	return FirstFailure({
		Expect(
			"fresh empty restart",
			RefreshState(stamps, kStart + kHour / 2),
			u"3600000 wait"_q),
		Expect(
			"before",
			RefreshState(stamps, kStart + kHour - 1),
			u"3600000 wait"_q),
		Expect(
			"at",
			RefreshState(stamps, kStart + kHour),
			u"3600000 due"_q),
	});
}

[[nodiscard]] QString CheckVersionRefresh() {
	const auto stamps = Fetched(false);
	const auto now = kStart + kMinute;
	return FirstFailure({
		Expect(
			"same",
			RefreshState(stamps, now),
			u"86400000 wait"_q),
		Expect(
			"app",
			RefreshState(stamps, now, kAppVersion + 1),
			u"60000 due"_q),
		Expect(
			"library",
			RefreshState(stamps, now, kAppVersion, kLibraryVersion + 1),
			u"60000 due"_q),
	});
}

[[nodiscard]] QString CheckUnfetchedRefresh() {
	auto never = Fetched(false);
	never.fetchedAt = 0;
	auto damaged = Fetched(false);
	damaged.fetchedAt = std::numeric_limits<int64>::max();
	return FirstFailure({
		Expect("never", RefreshState(never, kStart), u"0 due"_q),
		Expect("damaged", RefreshState(damaged, kStart), u"0 due"_q),
	});
}

[[nodiscard]] RouteContext Context(
		std::vector<QString> candidates,
		std::vector<QString> downloaded = {},
		bool autoDownload = false,
		std::vector<QString> enabled = {}) {
	return {
		.candidates = std::move(candidates),
		.enabled = std::move(enabled),
		.downloaded = [=](const QString &key) {
			return ranges::contains(downloaded, key);
		},
		.autoDownload = autoDownload,
	};
}

[[nodiscard]] QString Text(const std::optional<Route> &route) {
	return route ? (route->key + u": "_q + Join(route->bases)) : u"none"_q;
}

[[nodiscard]] QString Start(
		const ModelList &list,
		const std::vector<QString> &candidates,
		const std::vector<QString> &enabled = {},
		const std::vector<QString> &downloaded = {}) {
	return Text(StartingRoute(
		list,
		Context(candidates, downloaded, false, enabled)));
}

[[nodiscard]] std::vector<ListedEntry> WithEnglishFarsi(
		std::vector<ListedEntry> list) {
	list.push_back(Listed({ u"en"_q, u"fa"_q }, 8, 1));
	return list;
}

[[nodiscard]] QString CheckKeyboardCandidates() {
	return FirstFailure({
		Expect(
			"normalized",
			Join(KeyboardCandidates({
				u"en_US"_q,
				u"ru-RU"_q,
				u"EN"_q,
				QString(),
				u"und"_q,
				u"und-Latn"_q,
				u"zh-Hans"_q,
				u"ru"_q,
			})),
			u"en,ru,zh"_q),
		Expect("empty", Join(KeyboardCandidates({})), u""_q),
	});
}

[[nodiscard]] QString CheckStartScores() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto variants = BuildModelList({
		Listed({ u"en"_q, u"ru"_q, u"uk"_q }, 70, 1),
		Listed({ u"en-US"_q, u"en-GB"_q, u"de"_q }, 71, 1),
	}, {});
	return FirstFailure({
		Expect(
			"models",
			Keys(list),
			u"en,ru,uk | uz-cyrl,uz-latin-russian,uz-latn | id,ms"
			" | en,fa"_q),
		Expect(
			"other candidate",
			Start(list, { u"en"_q, u"fa"_q }),
			u"en,fa: en,fa"_q),
		Expect(
			"other candidates",
			Start(list, { u"en"_q, u"uk"_q, u"ru"_q }),
			u"en,ru,uk: en,uk,ru"_q),
		Expect(
			"downloaded",
			Start(list, { u"en"_q }, {}, { u"en,fa"_q }),
			u"en,fa: en"_q),
		Expect(
			"candidate over downloaded",
			Start(list, { u"en"_q, u"ru"_q }, {}, { u"en,fa"_q }),
			u"en,ru,uk: en,ru"_q),
		Expect(
			"quality over candidates",
			Start(variants, { u"en"_q, u"ru"_q }),
			u"de,en-gb,en-us: en"_q),
	});
}

[[nodiscard]] QString CheckStartTies() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto reversed = BuildModelList(
		Reversed(WithEnglishFarsi(GuideList())),
		{});
	return FirstFailure({
		Expect("forward", Start(list, { u"en"_q }), u"en,ru,uk: en"_q),
		Expect(
			"reversed models",
			Keys(reversed),
			u"en,fa | id,ms | uz-cyrl,uz-latin-russian,uz-latn"
			" | en,ru,uk"_q),
		Expect("reversed", Start(reversed, { u"en"_q }), u"en,fa: en"_q),
		Expect(
			"equal candidates",
			Start(list, { u"en"_q, u"ru"_q, u"fa"_q }),
			u"en,ru,uk: en,ru"_q),
		Expect(
			"reversed equal candidates",
			Start(reversed, { u"en"_q, u"ru"_q, u"fa"_q }),
			u"en,fa: en,fa"_q),
		Expect(
			"both downloaded",
			Start(list, { u"en"_q }, {}, { u"en,fa"_q, u"en,ru,uk"_q }),
			u"en,ru,uk: en"_q),
	});
}

[[nodiscard]] QString CheckStartManual() {
	const auto list = BuildModelList(GuideList(), {});
	return FirstFailure({
		Expect(
			"only russian",
			Start(list, { u"en"_q }, { u"ru"_q }),
			u"en,ru,uk: ru"_q),
		Expect(
			"enabled candidate first",
			Start(list, { u"en"_q, u"uz"_q }, { u"ru"_q, u"uz"_q }),
			u"uz-cyrl,uz-latin-russian,uz-latn: uz"_q),
		Expect(
			"first enabled",
			Start(list, { u"fr"_q }, { u"uk"_q, u"id"_q, u"ru"_q }),
			u"en,ru,uk: uk,ru"_q),
		Expect(
			"candidate in enabled order",
			Start(list, { u"ru"_q, u"uk"_q }, { u"uk"_q, u"en"_q, u"ru"_q }),
			u"en,ru,uk: ru,uk,en"_q),
	});
}

[[nodiscard]] QString CheckStartUnknown() {
	const auto list = BuildModelList(GuideList(), {});
	const auto specials = BuildModelList({
		Listed({ u"tinylid"_q }, 1, 1),
		Listed({ u"silero-vad"_q }, 2, 1),
	}, {});
	return FirstFailure({
		Expect(
			"first known",
			Start(list, { u"fr"_q, u"ru"_q, u"en"_q }),
			u"en,ru,uk: ru,en"_q),
		Expect("no candidates", Start(list, {}), u"en,ru,uk: en,ru,uk"_q),
		Expect(
			"first listed",
			Start(list, { u"fr"_q, u"de"_q }),
			u"en,ru,uk: en,ru,uk"_q),
		Expect(
			"first downloaded",
			Start(list, { u"fr"_q }, {}, { u"id,ms"_q }),
			u"id,ms: id,ms"_q),
		Expect("empty list", Start(BuildModelList({}, {}), {}), u"none"_q),
		Expect(
			"specials only",
			Start(specials, { u"en"_q }, { u"en"_q }),
			u"none"_q),
	});
}

[[nodiscard]] Route Current(QString key, std::vector<QString> bases) {
	return { .key = std::move(key), .bases = std::move(bases) };
}

[[nodiscard]] QString CheckSiblingRule() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto enRuUk = u"en,ru,uk"_q;
	const auto current = Current(enRuUk, { u"en"_q });
	const auto uk = u"uk"_q;
	return FirstFailure({
		Expect(
			"en,ru excludes uk",
			Text(RouteFor(
				list,
				Context({ u"en"_q, u"ru"_q }, { enRuUk }, true),
				Current(enRuUk, { u"en"_q, u"ru"_q }),
				uk)),
			u"none"_q),
		Expect(
			"en permits fa",
			Text(RouteFor(
				list,
				Context({ u"en"_q }, { u"en,fa"_q }),
				current,
				u"fa"_q)),
			u"en,fa: fa"_q),
		Expect(
			"en permits uk",
			Text(RouteFor(list, Context({ u"en"_q }, { enRuUk }), current, uk)),
			u"en,ru,uk: uk"_q),
		Expect(
			"candidate",
			Text(RouteFor(
				list,
				Context({ u"en"_q, u"ru"_q, uk }, { enRuUk }),
				current,
				uk)),
			u"en,ru,uk: uk"_q),
		Expect(
			"enabled by hand",
			Text(RouteFor(
				list,
				Context({ u"en"_q, u"ru"_q }, { enRuUk }, false, { uk }),
				current,
				uk)),
			u"en,ru,uk: uk"_q),
		Expect(
			"english",
			Text(RouteFor(
				list,
				Context({ u"ru"_q }, { enRuUk }),
				Current(enRuUk, { u"ru"_q }),
				u"en"_q)),
			u"en,ru,uk: en"_q),
	});
}

[[nodiscard]] QString CheckRouteForChoices() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto enRuUk = u"en,ru,uk"_q;
	const auto enFa = u"en,fa"_q;
	const auto english = std::vector{ u"en"_q };
	const auto start = StartingRoute(list, Context(english));
	const auto fromIndonesian = Current(u"id,ms"_q, { u"id"_q });
	const auto missingCurrent = Current(enRuUk, english);
	return FirstFailure({
		Expect(
			"current",
			Text(RouteFor(
				list,
				Context(english, { enRuUk, enFa }),
				Current(enFa, english),
				u"en"_q)),
			u"en,fa: en"_q),
		Expect(
			"first downloaded",
			Text(RouteFor(
				list,
				Context(english, { enFa }, true),
				fromIndonesian,
				u"en"_q)),
			u"en,fa: en"_q),
		Expect(
			"missing with auto-download",
			Text(RouteFor(
				list,
				Context(english, {}, true),
				fromIndonesian,
				u"ru"_q)),
			u"en,ru,uk: ru"_q),
		Expect(
			"missing without auto-download",
			Text(RouteFor(list, Context(english), fromIndonesian, u"ru"_q)),
			u"none"_q),
		Expect(
			"missing current without auto-download",
			Text(RouteFor(
				list,
				Context(english, { enFa }),
				missingCurrent,
				u"en"_q)),
			u"en,fa: en"_q),
		Expect(
			"missing current with auto-download",
			Text(RouteFor(
				list,
				Context(english, { enFa }, true),
				missingCurrent,
				u"en"_q)),
			u"en,ru,uk: en"_q),
		Expect(
			"unknown",
			Text(RouteFor(list, Context(english, {}, true), *start, u"fr"_q)),
			u"none"_q),
		Expect("start", Text(start), u"en,ru,uk: en"_q),
		Expect(
			"remembered",
			Text(RouteFor(list, Context(english, {}, true), *start, u"ru"_q)),
			u"en,ru,uk: ru"_q),
		Expect(
			"remembered unavailable",
			Text(RouteFor(list, Context(english), *start, u"ru"_q)),
			u"none"_q),
	});
}

[[nodiscard]] QString CheckRouteAmong() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto enRuUk = u"en,ru,uk"_q;
	const auto enFa = u"en,fa"_q;
	const auto labels = std::vector{
		u"en"_q,
		u"ru"_q,
		u"uk"_q,
		u"fa"_q,
		u"id"_q,
		u"other"_q,
	};
	const auto english = Context({ u"en"_q }, { enRuUk });
	const auto onEnglish = Current(enRuUk, { u"en"_q });
	const auto among = [&](
			const RouteContext &context,
			const Route &current,
			std::vector<float> probabilities) {
		return Text(RouteAmong(list, context, current, labels, probabilities));
	};
	const auto farsi = [&](std::vector<QString> candidates, bool automatic) {
		return among(
			Context(std::move(candidates), { enRuUk }, automatic),
			onEnglish,
			{ .3f, 0.f, 0.f, .6f, 0.f, .1f });
	};
	const auto bilingual = Context(
		{ u"en"_q, u"ru"_q },
		{ enRuUk, enFa });
	const auto onBilingual = Current(enRuUk, { u"en"_q, u"ru"_q });
	return FirstFailure({
		Expect(
			"mass over top",
			among(bilingual, onBilingual, { .3f, .25f, 0.f, .35f, .05f, .05f }),
			u"en,ru,uk: en,ru"_q),
		Expect(
			"order by probability",
			among(bilingual, onBilingual, { .2f, .5f, 0.f, 0.f, 0.f, .3f }),
			u"en,ru,uk: ru,en"_q),
		Expect(
			"cutoff",
			among(english, onEnglish, { .5f, .1f, .09f, 0.f, 0.f, .31f }),
			u"en,ru,uk: en,ru"_q),
		Expect(
			"current appended",
			among(english, onEnglish, { .05f, .6f, .3f, 0.f, 0.f, .05f }),
			u"en,ru,uk: ru,uk,en"_q),
		Expect(
			"nothing above cutoff",
			among(english, onEnglish, { .09f, .09f, .09f, .09f, .09f, .55f }),
			u"none"_q),
		Expect(
			"tie in catalog order",
			among(
				Context({ u"ru"_q, u"fa"_q }, { enRuUk, enFa }),
				Current(enFa, { u"fa"_q }),
				{ 0.f, .4f, 0.f, .4f, 0.f, .2f }),
			u"en,ru,uk: ru"_q),
		Expect(
			"missing candidate",
			farsi({ u"en"_q, u"fa"_q }, true),
			u"en,fa: fa,en"_q),
		Expect(
			"missing candidate without auto-download",
			farsi({ u"en"_q, u"fa"_q }, false),
			u"en,ru,uk: en"_q),
		Expect(
			"missing other language",
			farsi({ u"en"_q }, true),
			u"en,ru,uk: en"_q),
	});
}

[[nodiscard]] QString CheckRestrictLanguages() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto enRuUk = u"en,ru,uk"_q;
	const auto labels = std::vector{
		u"en"_q,
		u"uk"_q,
		u"ru"_q,
		u"fa"_q,
		u"id"_q,
		u"de"_q,
		u"other"_q,
	};
	const auto current = Current(enRuUk, { u"en"_q, u"ru"_q });
	const auto restrict = [&](const RouteContext &context) {
		return Join(RestrictLanguages(list, context, current, labels));
	};
	return FirstFailure({
		Expect(
			"downloaded",
			restrict(Context({ u"en"_q, u"ru"_q }, { enRuUk })),
			u"en,ru"_q),
		Expect(
			"auto-download",
			restrict(Context({ u"en"_q, u"ru"_q }, { enRuUk }, true)),
			u"en,ru,fa,id"_q),
		Expect(
			"candidates first",
			restrict(Context({ u"de"_q, u"ru"_q }, { enRuUk })),
			u"de,ru,en"_q),
	});
}

[[nodiscard]] QString CheckRecordedRoute() {
	const auto list = BuildModelList(WithEnglishFarsi(GuideList()), {});
	const auto enRuUk = u"en,ru,uk"_q;
	const auto labels = std::vector{
		u"en"_q,
		u"ru"_q,
		u"fa"_q,
		u"fr"_q,
		u"other"_q,
		u"nospeech"_q,
	};
	const auto downloaded = [=](const QString &key) {
		return (key == enRuUk);
	};
	const auto recorded = [&](std::vector<float> probabilities) {
		return Text(RecordedRoute(list, downloaded, labels, probabilities));
	};
	const auto unsure = std::vector{ .3f, 0.f, .57f, 0.f, .13f, 0.f };
	const auto live = FinalVerdict(labels, unsure, 10000);
	const auto context = Context({}, { enRuUk }, true);
	const auto start = StartingRoute(list, context);
	return FirstFailure({
		Expect("no verdict", recorded({}), u"en,ru,uk: en,ru,uk"_q),
		Expect(
			"nospeech",
			recorded({ .05f, 0.f, 0.f, 0.f, .05f, .9f }),
			u"en,ru,uk: en,ru,uk"_q),
		Expect(
			"catch-all",
			recorded({ .05f, 0.f, 0.f, 0.f, .9f, .05f }),
			u"none"_q),
		Expect(
			"sure not installed",
			recorded({ .05f, 0.f, .9f, 0.f, .05f, 0.f }),
			u"en,fa: fa"_q),
		Expect(
			"sure unsupported",
			recorded({ .05f, 0.f, 0.f, .9f, .05f, 0.f }),
			u"none"_q),
		Expect(
			"unsure two bases",
			recorded({ .4f, .35f, 0.f, 0.f, .25f, 0.f }),
			u"en,ru,uk: en,ru"_q),
		ExpectTrue("live sure at 10 s", live.sure),
		Expect(
			"live route at 10 s",
			Text(RouteFor(list, context, *start, live.language)),
			u"en,fa: fa"_q),
		Expect("recorded unsure", recorded(unsure), u"en,ru,uk: en"_q),
	});
}

[[nodiscard]] std::vector<int16> Signal(
		std::initializer_list<std::pair<int, int>> parts) {
	auto result = std::vector<int16>();
	for (const auto &[frames, amplitude] : parts) {
		for (auto i = 0; i != frames * 480; ++i) {
			const auto phase = 2. * std::numbers::pi * 400. * i / 16000.;
			result.push_back(int16(std::lround(amplitude * std::sin(phase))));
		}
	}
	return result;
}

[[nodiscard]] int KeptFrames(const std::vector<int16> &signal) {
	const auto kept = SpeechOnly(signal);
	return (kept.size() % 480) ? -1 : int(kept.size() / 480);
}

[[nodiscard]] bool KeptFrom(const std::vector<int16> &signal, int frame) {
	const auto kept = SpeechOnly(signal);
	const auto offset = frame * 480;
	for (auto i = 0; i != int(kept.size()); ++i) {
		if (kept[i] != signal[offset + i] / 32768.f) {
			return false;
		}
	}
	return !kept.empty();
}

[[nodiscard]] QString CheckSpeechCut() {
	const auto loud = 16384;
	const auto quiet = Signal({ { 33, 0 }, { 33, loud }, { 33, 0 } });
	return FirstFailure({
		ExpectNumber("quiet tone quiet", KeptFrames(quiet), 47),
		ExpectTrue("margins in order", KeptFrom(quiet, 26)),
		ExpectNumber("silence", KeptFrames(Signal({ { 50, 0 } })), 0),
		ExpectNumber(
			"under a frame",
			int(SpeechOnly(std::vector<int16>(479, loud)).size()),
			0),
		ExpectNumber(
			"overlapping margins once",
			KeptFrames(Signal({
				{ 20, 0 },
				{ 5, loud },
				{ 10, 0 },
				{ 5, loud },
				{ 20, 0 },
			})),
			34),
		ExpectNumber(
			"margin at the start",
			KeptFrames(Signal({ { 10, loud }, { 30, 0 } })),
			17),
		ExpectNumber(
			"above the noise floor",
			KeptFrames(Signal({
				{ 40, 464 },
				{ 10, 1414 },
				{ 10, loud },
				{ 40, 464 },
			})),
			24),
	});
}

[[nodiscard]] std::vector<QString> Labels() {
	return { u"en"_q, u"ru"_q, u"other"_q };
}

[[nodiscard]] std::vector<float> Top(float probability) {
	const auto rest = (1.f - probability) / 2.f;
	return { probability, rest, rest };
}

[[nodiscard]] bool LiveSure(float probability, int speechMs) {
	return LiveVerdict(Labels(), Top(probability), speechMs).sure;
}

[[nodiscard]] bool FinalSure(float probability, int speechMs) {
	return FinalVerdict(Labels(), Top(probability), speechMs).sure;
}

[[nodiscard]] QString CheckLiveThresholds() {
	const auto verdict = LiveVerdict(Labels(), Top(.9f), 1000);
	const auto other = std::vector{ u"en"_q, u"other"_q };
	const auto nospeech = std::vector{ u"en"_q, u"nospeech"_q };
	return FirstFailure({
		Expect("language", verdict.language, u"en"_q),
		ExpectTrue("sure", verdict.sure),
		ExpectTrue("under 1 s", !LiveSure(.99f, 999)),
		ExpectTrue("1 s at 85%", LiveSure(.85f, 1000)),
		ExpectTrue("1 s under 85%", !LiveSure(.84f, 1000)),
		ExpectTrue("under 2 s at 85%", LiveSure(.85f, 1999)),
		ExpectTrue("under 2 s under 85%", !LiveSure(.84f, 1999)),
		ExpectTrue("2 s at 75%", LiveSure(.75f, 2000)),
		ExpectTrue("2 s under 75%", !LiveSure(.74f, 2000)),
		ExpectTrue("under 5 s under 75%", !LiveSure(.74f, 4999)),
		ExpectTrue("5 s at 60%", LiveSure(.6f, 5000)),
		ExpectTrue("5 s under 60%", !LiveSure(.59f, 5000)),
		ExpectTrue("under 10 s under 60%", !LiveSure(.59f, 9999)),
		ExpectTrue("10 s at 50%", LiveSure(.5f, 10000)),
		ExpectTrue("10 s under 50%", !LiveSure(.49f, 10000)),
		ExpectTrue(
			"other",
			!LiveVerdict(other, { .05f, .95f }, 20000).sure),
		ExpectTrue(
			"nospeech",
			!LiveVerdict(nospeech, { .05f, .95f }, 20000).sure),
	});
}

[[nodiscard]] QString CheckFinalVerdict() {
	return FirstFailure({
		ExpectTrue("under 500 ms", !FinalCheckDue(499)),
		ExpectTrue("500 ms", FinalCheckDue(500)),
		ExpectTrue("500 ms at 60%", FinalSure(.6f, 500)),
		ExpectTrue("500 ms under 60%", !FinalSure(.59f, 500)),
		ExpectTrue("1 s at 60%", FinalSure(.6f, 1500)),
		ExpectTrue("1 s under 60%", !FinalSure(.59f, 1500)),
		ExpectTrue("10 s at 50%", FinalSure(.5f, 10000)),
		ExpectTrue("10 s under 50%", !FinalSure(.49f, 10000)),
	});
}

[[nodiscard]] QString CheckConfirmedSwitch() {
	const auto weaker = LiveVerdict(Labels(), Top(.79f), 5000);
	const auto stronger = LiveVerdict(Labels(), Top(.8f), 5000);
	return FirstFailure({
		ExpectTrue("79% sure", weaker.sure),
		ExpectTrue("79% after confirmed", !SwitchAllowed(weaker, true)),
		ExpectTrue("80% after confirmed", SwitchAllowed(stronger, true)),
		ExpectTrue("79% unconfirmed", SwitchAllowed(weaker, false)),
	});
}

[[nodiscard]] QString CheckStepAndPause() {
	return FirstFailure({
		ExpectTrue("under the first step", !LiveCheckDue(999, 0, 0)),
		ExpectTrue("first step", LiveCheckDue(1000, 0, 0)),
		ExpectTrue("growing", !LiveCheckDue(1500, 1000, 1000)),
		ExpectTrue("pause", LiveCheckDue(1500, 1450, 1000)),
		ExpectTrue("pause growth limit", LiveCheckDue(1599, 1500, 1000)),
		ExpectTrue("growth at the limit", !LiveCheckDue(1600, 1500, 1000)),
		ExpectTrue("new speech at the limit", LiveCheckDue(1100, 1050, 1000)),
		ExpectTrue("too little new speech", !LiveCheckDue(1099, 1050, 1000)),
		ExpectTrue("short pause", !LiveCheckDue(990, 985, 0)),
		ExpectTrue("next step", LiveCheckDue(2000, 1500, 1200)),
		ExpectTrue("step passed", !LiveCheckDue(2400, 2000, 2100)),
		ExpectTrue("after the steps", !LiveCheckDue(25000, 24000, 12000)),
		ExpectTrue("pause after the steps", LiveCheckDue(25000, 24950, 12000)),
	});
}

[[nodiscard]] std::vector<Check> Checks() {
	return {
		{ "supersede.en-ru-uz-beside-uz-and-en-ru-uk", CheckEnRuUzSuperseded },
		{ "supersede.id-beside-id-ms", CheckIdSuperseded },
		{ "supersede.guide-list", CheckGuideList },
		{ "supersede.guide-list-reversed", CheckGuideListReversed },
		{ "supersede.restart-after-removal", CheckPruneRestartsAfterRemoval },
		{ "version.older-uzbek-either-order", CheckOlderUzbekEitherOrder },
		{ "version.equal-quality-newer-wins", CheckEqualQualityNewerVersion },
		{ "version.newer-with-fewer-variants", CheckNewerWithFewerVariants },
		{ "version.coalesced-duplicates", CheckCoalescedDuplicates },
		{ "quality.uzbek-scores", CheckUzbekScores },
		{ "rows.english-first-model", CheckEnglishRowFirstModel },
		{ "rows.first-row-best-route", CheckFirstRowBestRoute },
		{ "rows.model-without-english", CheckModelWithoutEnglish },
		{ "codes.case-and-order", CheckCaseAndOrder },
		{ "codes.ignored-entries", CheckIgnoredEntries },
		{ "kinds.singleton-specials", CheckSingletonSpecials },
		{ "variants.default-uzbek-latin", CheckDefaultUzbekLatin },
		{ "variants.default-fallbacks", CheckDefaultFallbacks },
		{ "variants.picked-any-case", CheckPickedVariant },
		{ "files.model-names", CheckFileNames },
		{ "files.safe-names", CheckSafeFileNames },
		{ "files.installed-name-identity", CheckInstalledNameIdentity },
		{ "local.unlisted-models", CheckLocalOnlyModels },
		{ "local.outdated-record", CheckLocalOfOutdatedRecord },
		{ "local.file-codes-keep-identity", CheckFileCodesKeepIdentity },
		{ "local.native-file-codes", CheckNativeFileCodes },
		{ "refresh.daily", CheckDailyRefresh },
		{ "refresh.empty-hourly", CheckEmptyRefresh },
		{ "refresh.version-changes", CheckVersionRefresh },
		{ "refresh.unfetched", CheckUnfetchedRefresh },
		{ "route.keyboard-candidates", CheckKeyboardCandidates },
		{ "route.start-scores", CheckStartScores },
		{ "route.start-ties", CheckStartTies },
		{ "route.start-manual", CheckStartManual },
		{ "route.start-unknown", CheckStartUnknown },
		{ "route.sibling-rule", CheckSiblingRule },
		{ "route.for-choices", CheckRouteForChoices },
		{ "route.among", CheckRouteAmong },
		{ "route.restrict", CheckRestrictLanguages },
		{ "route.recorded", CheckRecordedRoute },
		{ "lid.speech-cut", CheckSpeechCut },
		{ "lid.live-thresholds", CheckLiveThresholds },
		{ "lid.final-verdict", CheckFinalVerdict },
		{ "lid.confirmed-switch", CheckConfirmedSwitch },
		{ "lid.step-and-pause", CheckStepAndPause },
	};
}

} // namespace

int main() {
	return Test::NamedChecks::Run(Checks());
}
