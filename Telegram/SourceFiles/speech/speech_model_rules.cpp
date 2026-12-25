/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_model_rules.h"

#include <QtCore/QLocale>
#include <QtCore/QStringList>
#include <QtCore/QStringView>

#include <range/v3/algorithm/all_of.hpp>
#include <range/v3/algorithm/any_of.hpp>
#include <range/v3/algorithm/contains.hpp>
#include <range/v3/algorithm/find_if.hpp>

#include <algorithm>
#include <array>
#include <limits>

namespace Speech {
namespace {

constexpr auto kMaxCodeLength = 64;
constexpr auto kMaxFileNameLength = 200;

struct Candidate {
	Model model;
	int entry = -1;
};

[[nodiscard]] bool IsAsciiLetterOrDigit(QChar ch) {
	const auto code = ch.unicode();
	return (code >= u'a' && code <= u'z')
		|| (code >= u'A' && code <= u'Z')
		|| (code >= u'0' && code <= u'9');
}

[[nodiscard]] bool IsDeviceName(const QString &stem) {
	const auto upper = stem.toUpper();
	if (upper.size() == 4 && upper.back().isDigit()) {
		const auto prefix = QStringView(upper).first(3);
		return (prefix == u"COM") || (prefix == u"LPT");
	}
	constexpr auto kNames = std::array<QStringView, 4>{
		u"CON",
		u"PRN",
		u"AUX",
		u"NUL",
	};
	return ranges::contains(kNames, QStringView(upper));
}

[[nodiscard]] bool HasSubtags(const QString &code) {
	return code.contains(u'-');
}

[[nodiscard]] const QString *FindCode(
		const std::vector<QString> &codes,
		const QString &code) {
	const auto i = ranges::find_if(codes, [&](const QString &existing) {
		return !existing.compare(code, Qt::CaseInsensitive);
	});
	return (i != end(codes)) ? &*i : nullptr;
}

template <typename Valid>
[[nodiscard]] std::vector<QString> UniqueCodes(
		const std::vector<QString> &codes,
		Valid valid) {
	auto result = std::vector<QString>();
	result.reserve(codes.size());
	for (const auto &code : codes) {
		if (valid(code) && !FindCode(result, code)) {
			result.push_back(code);
		}
	}
	return result;
}

[[nodiscard]] std::vector<QString> NormalizeCodes(
		const std::vector<QString> &codes) {
	return UniqueCodes(codes, IsSafeCode);
}

[[nodiscard]] QString JoinSorted(QStringList list) {
	list.sort();
	return list.join(u',');
}

[[nodiscard]] QString KeyOf(const std::vector<QString> &codes) {
	auto lowered = QStringList();
	lowered.reserve(codes.size());
	for (const auto &code : codes) {
		lowered.push_back(code.toLower());
	}
	return JoinSorted(std::move(lowered));
}

[[nodiscard]] std::vector<QString> BasesOf(
		const std::vector<QString> &codes) {
	auto result = std::vector<QString>();
	for (const auto &code : codes) {
		auto base = BaseLanguage(code);
		if (!ranges::contains(result, base)) {
			result.push_back(std::move(base));
		}
	}
	return result;
}

[[nodiscard]] QString BaseKeyOf(const std::vector<QString> &codes) {
	const auto bases = BasesOf(codes);
	return JoinSorted(QStringList(begin(bases), end(bases)));
}

[[nodiscard]] QString LikelyScript(const QString &base) {
	const auto language = QLocale::codeToLanguage(base);
	if (language == QLocale::AnyLanguage || language == QLocale::C) {
		return QString();
	}
	const auto locale = QLocale(language);
	return (locale.language() == language)
		? QLocale::scriptToCode(locale.script())
		: QString();
}

[[nodiscard]] std::vector<Entry> ReadEntries(
		const std::vector<ListedEntry> &listed) {
	auto result = std::vector<Entry>();
	result.reserve(listed.size());
	for (const auto &entry : listed) {
		auto codes = NormalizeCodes(entry.codes);
		auto key = KeyOf(codes);
		const auto kind = KindOf(key);
		if (codes.empty()
			|| codes.size() > kMaxModelCodes
			|| !entry.document.id
			|| entry.document.size <= 0
			|| entry.document.size > kMaxDocumentSize
			|| (kind == EntryKind::Recognizer
				&& !IsSafeFileName(ModelFileName(codes)))) {
			continue;
		}
		result.push_back({
			.key = std::move(key),
			.codes = std::move(codes),
			.document = entry.document,
			.version = entry.version,
			.kind = kind,
		});
	}
	return result;
}

[[nodiscard]] int PickSpecial(
		const std::vector<Entry> &entries,
		EntryKind kind) {
	auto result = -1;
	for (auto i = 0; i != int(entries.size()); ++i) {
		if (entries[i].kind == kind
			&& (result < 0 || entries[i].version > entries[result].version)) {
			result = i;
		}
	}
	return result;
}

[[nodiscard]] Candidate *FindCandidate(
		std::vector<Candidate> &candidates,
		const QString &key) {
	const auto i = ranges::find_if(candidates, [&](const Candidate &one) {
		return (one.model.key == key);
	});
	return (i != end(candidates)) ? &*i : nullptr;
}

[[nodiscard]] bool Outdated(
		const std::vector<Entry> &entries,
		const std::vector<QString> &baseKeys,
		int index) {
	for (auto i = 0; i != int(entries.size()); ++i) {
		if (entries[i].kind == EntryKind::Recognizer
			&& baseKeys[i] == baseKeys[index]
			&& entries[i].version > entries[index].version) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] std::vector<Candidate> ListedCandidates(
		const std::vector<Entry> &entries) {
	auto baseKeys = std::vector<QString>();
	baseKeys.reserve(entries.size());
	for (const auto &entry : entries) {
		baseKeys.push_back(BaseKeyOf(entry.codes));
	}
	auto result = std::vector<Candidate>();
	for (auto i = 0; i != int(entries.size()); ++i) {
		const auto &entry = entries[i];
		if (entry.kind != EntryKind::Recognizer
			|| Outdated(entries, baseKeys, i)
			|| FindCandidate(result, entry.key)) {
			continue;
		}
		result.push_back({
			.model = {
				.key = entry.key,
				.codes = entry.codes,
				.effectiveCodes = entry.codes,
				.bases = BasesOf(entry.codes),
				.fileName = ModelFileName(entry.codes),
				.document = entry.document,
				.version = entry.version,
				.listed = true,
			},
			.entry = i,
		});
	}
	return result;
}

void ApplyInstalled(Model &model, const InstalledEntry &installed) {
	model.fileName = installed.fileName;
	model.installedId = installed.document.id;
	auto fileCodes = UniqueCodes(installed.fileCodes, [](const QString &code) {
		return !code.isEmpty();
	});
	if (!fileCodes.empty()) {
		model.bases = BasesOf(fileCodes);
		model.effectiveCodes = std::move(fileCodes);
	}
}

void AddInstalled(
		std::vector<Candidate> &candidates,
		const std::vector<Entry> &entries,
		const std::vector<InstalledEntry> &installed) {
	for (const auto &file : installed) {
		auto codes = NormalizeCodes(file.codes);
		const auto key = KeyOf(codes);
		if (codes.empty()
			|| codes.size() > kMaxModelCodes
			|| !file.document.id
			|| !IsSafeFileName(file.fileName)
			|| KindOf(key) != EntryKind::Recognizer) {
			continue;
		}
		if (const auto candidate = FindCandidate(candidates, key)) {
			if (!candidate->model.installedId) {
				ApplyInstalled(candidate->model, file);
			}
		} else if (!ranges::contains(entries, key, &Entry::key)) {
			auto model = Model{
				.key = key,
				.codes = codes,
				.effectiveCodes = codes,
				.bases = BasesOf(codes),
				.document = file.document,
			};
			ApplyInstalled(model, file);
			candidates.push_back({ .model = std::move(model) });
		}
	}
}

[[nodiscard]] int BestOtherQuality(
		const std::vector<Candidate> &candidates,
		int index,
		const QString &base) {
	auto result = 0;
	for (auto i = 0; i != int(candidates.size()); ++i) {
		if (i != index) {
			result = std::max(result, Quality(candidates[i].model, base));
		}
	}
	return result;
}

[[nodiscard]] bool HeldBy(const Model &model, const Model &other) {
	return (other.bases.size() > model.bases.size())
		&& ranges::all_of(model.bases, [&](const QString &base) {
			return Quality(other, base) >= Quality(model, base);
		});
}

[[nodiscard]] bool Superseded(
		const std::vector<Candidate> &candidates,
		int index) {
	const auto &model = candidates[index].model;
	auto improved = false;
	for (const auto &base : model.bases) {
		const auto quality = Quality(model, base);
		const auto best = BestOtherQuality(candidates, index, base);
		if (best < quality) {
			return false;
		}
		improved |= (best > quality);
	}
	if (improved) {
		return true;
	}
	for (auto i = 0; i != int(candidates.size()); ++i) {
		if (i != index && HeldBy(model, candidates[i].model)) {
			return true;
		}
	}
	return false;
}

void Prune(std::vector<Candidate> &candidates) {
	auto i = 0;
	while (i != int(candidates.size())) {
		if (Superseded(candidates, i)) {
			candidates.erase(begin(candidates) + i);
			i = 0;
		} else {
			++i;
		}
	}
}

void FillLanguages(ModelList &list) {
	const auto &models = list.models;
	for (auto i = 0; i != int(models.size()); ++i) {
		for (const auto &base : models[i].bases) {
			if (!ranges::contains(list.rows, base, &LanguageRow::base)) {
				list.rows.push_back({ .base = base, .model = i });
			}
		}
	}
	for (const auto &row : list.rows) {
		auto route = row.model;
		auto best = Quality(models[route], row.base);
		for (auto i = row.model + 1; i != int(models.size()); ++i) {
			const auto quality = Quality(models[i], row.base);
			if (quality > best) {
				route = i;
				best = quality;
			}
		}
		list.routes.emplace(row.base, route);
	}
}

} // namespace

bool IsSafeCode(const QString &code) {
	if (code.isEmpty() || code.size() > kMaxCodeLength) {
		return false;
	}
	auto subtag = 0;
	for (const auto ch : code) {
		if (ch == u'-') {
			if (!subtag) {
				return false;
			}
			subtag = 0;
		} else if (IsAsciiLetterOrDigit(ch)) {
			++subtag;
		} else {
			return false;
		}
	}
	return (subtag > 0);
}

EntryKind KindOf(const QString &key) {
	if (key == u"tinylid"_q) {
		return EntryKind::LanguageIdentifier;
	} else if (key == u"silero-vad"_q) {
		return EntryKind::Vad;
	} else if (key == u"tinypar"_q) {
		return EntryKind::Paragraphs;
	}
	return EntryKind::Recognizer;
}

QString BaseLanguage(const QString &code) {
	const auto separator = code.indexOf(u'-');
	return ((separator < 0) ? code : code.left(separator)).toLower();
}

QString SetKey(const std::vector<QString> &codes) {
	return KeyOf(NormalizeCodes(codes));
}

QString ModelFileName(const std::vector<QString> &codes) {
	if (codes.empty()) {
		return QString();
	}
	const auto separator = ranges::any_of(codes, HasSubtags) ? u'+' : u'-';
	return QStringList(begin(codes), end(codes)).join(separator)
		+ u".tzf"_q;
}

bool IsSafeFileName(const QString &name) {
	if (name.isEmpty()
		|| name.size() > kMaxFileNameLength
		|| name.startsWith(u'.')
		|| name.endsWith(u'.')) {
		return false;
	}
	for (const auto ch : name) {
		if (!IsAsciiLetterOrDigit(ch) && !QStringView(u"._+-").contains(ch)) {
			return false;
		}
	}
	return !IsDeviceName(name.section(u'.', 0, 0));
}

ModelList BuildModelList(
		const std::vector<ListedEntry> &listed,
		const std::vector<InstalledEntry> &installed) {
	auto result = ModelList{ .entries = ReadEntries(listed) };
	auto candidates = ListedCandidates(result.entries);
	AddInstalled(candidates, result.entries, installed);
	Prune(candidates);

	result.vad = PickSpecial(result.entries, EntryKind::Vad);
	result.languageIdentifier = PickSpecial(
		result.entries,
		EntryKind::LanguageIdentifier);
	const auto paragraphs = PickSpecial(result.entries, EntryKind::Paragraphs);
	for (auto i = 0; i != int(result.entries.size()); ++i) {
		result.entries[i].superseded = (i != result.vad)
			&& (i != result.languageIdentifier)
			&& (i != paragraphs)
			&& !ranges::contains(candidates, i, &Candidate::entry);
	}
	result.models.reserve(candidates.size());
	for (auto &candidate : candidates) {
		result.models.push_back(std::move(candidate.model));
	}
	FillLanguages(result);
	return result;
}

std::vector<QString> Variants(const Model &model, const QString &base) {
	const auto lowered = base.toLower();
	auto result = std::vector<QString>();
	for (const auto &code : model.effectiveCodes) {
		if (BaseLanguage(code) == lowered) {
			result.push_back(code);
		}
	}
	return result;
}

int Quality(const Model &model, const QString &base) {
	const auto variants = Variants(model, base);
	return int(variants.size()) * 2
		+ (ranges::any_of(variants, HasSubtags) ? 1 : 0);
}

QString ChooseVariant(
		const Model &model,
		const QString &base,
		const QString &picked) {
	const auto lowered = base.toLower();
	const auto variants = Variants(model, lowered);
	if (variants.empty()) {
		return lowered;
	} else if (const auto chosen = FindCode(variants, picked)) {
		return *chosen;
	}
	const auto script = LikelyScript(lowered);
	if (!script.isEmpty()) {
		if (const auto usual = FindCode(variants, lowered + u'-' + script)) {
			return *usual;
		}
	}
	return variants.front();
}

int64 ListRefreshAt(
		const ListStamps &stamps,
		int32 appVersion,
		int32 libraryVersion,
		int64 now) {
	const auto interval = stamps.empty ? kEmptyListRefresh : kListRefresh;
	if (stamps.fetchedAt <= 0
		|| stamps.fetchedAt > std::numeric_limits<int64>::max() - interval
		|| stamps.appVersion != appVersion
		|| stamps.libraryVersion != libraryVersion) {
		return now;
	}
	return stamps.fetchedAt + interval;
}

} // namespace Speech
