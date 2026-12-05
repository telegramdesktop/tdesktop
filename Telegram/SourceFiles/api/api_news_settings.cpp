/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_news_settings.h"

#include "api/api_news_feed.h"
#include "apiwrap.h"
#include "dialogs/dialogs_news_section.h"
#include "main/main_session.h"
#include "storage/storage_account.h"

namespace Api {
namespace {

constexpr auto kTranslationOfferAnswered
	= "news_translation_offer_answered"_cs;

[[nodiscard]] NewsForYouSettings ParseForYou(
		const MTPFeedSettings &settings) {
	const auto &data = settings.data();
	auto result = NewsForYouSettings{
		.translateTo = qs(data.vfor_you_translate_to_lang().value_or_empty()),
	};
	const auto codes = data.vfor_you_do_not_translate_langs().value_or_empty();
	for (const auto &code : codes) {
		result.doNotTranslate.emplace(qs(code));
	}
	return result;
}

[[nodiscard]] NewsAddedSources ParseSources(
		const MTPFeedSettings &settings) {
	const auto &data = settings.data();
	auto result = NewsAddedSources{
		.excludeArchive = data.is_exclude_archive(),
	};
	for (const auto &id : data.vfilter_ids().v) {
		result.filterIds.emplace(id.v);
	}
	return result;
}

[[nodiscard]] NewsAddedSources ParseSources(
		const MTPfeed_FeedMessages &result) {
	return result.match([](const auto &data) {
		return ParseSources(data.vsettings());
	});
}

} // namespace

QString NewsLanguageCode(LanguageId id) {
	const auto language = id.language();
	return (language > QLocale::C)
		? QLocale::languageToCode(language)
		: QString();
}

std::optional<LanguageId> NewsLanguageId(const QString &code) {
	const auto language = QLocale::codeToLanguage(code.section(u'-', 0, 0));
	if (language <= QLocale::C) {
		return std::nullopt;
	}
	return LanguageId{ language };
}

NewsSettings::NewsSettings(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance()) {
}

void NewsSettings::reload() {
	if (_loadRequestId || _saveRequestId) {
		return;
	}
	const auto revision = _revision;
	const auto sourcesRevision = nextSourcesRevision();
	_loadRequestId = _api.request(MTPfeed_GetSettings(
	)).done([=](const MTPFeedSettings &result) {
		_loadRequestId = 0;
		if (_revision == revision) {
			_forYou = ParseForYou(result);
		}
		if (sourcesRevision > _sourcesApplied) {
			_sourcesApplied = sourcesRevision;
			_sources = ParseSources(result);
		}
	}).fail([=](const MTP::Error &error) {
		_loadRequestId = 0;
		CloseNewsOnError(_session, error);
	}).send();
}

void NewsSettings::apply(const MTPFeedSettings &settings) {
	++_revision;
	_sourcesApplied = _sourcesIssued;
	_forYou = ParseForYou(settings);
	_sources = ParseSources(settings);
}

void NewsSettings::applyFeed(
		const MTPfeed_FeedMessages &result,
		int revision) {
	if (revision > _sourcesApplied) {
		_sourcesApplied = revision;
		_sources = ParseSources(result);
	}
}

void NewsSettings::saveForYou(
		NewsForYouSettings settings,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail,
		bool forceReplaceExceptions) {
	using Flag = MTPfeed_setForYouSettings::Flag;
	const auto &current = _forYou.current();
	const auto replaceExceptions = forceReplaceExceptions
		|| !current
		|| (current->doNotTranslate != settings.doNotTranslate);
	auto codes = QVector<MTPstring>();
	if (replaceExceptions) {
		codes.reserve(settings.doNotTranslate.size());
		for (const auto &code : settings.doNotTranslate) {
			codes.push_back(MTP_string(code));
		}
	}
	const auto flags = (settings.translateTo.isEmpty()
		? Flag()
		: Flag::f_translate_to_lang)
		| (replaceExceptions ? Flag::f_do_not_translate_langs : Flag());
	const auto translateTo = settings.translateTo;
	const auto revision = ++_revision;
	_forYou = std::move(settings);
	_saveRequestId = _api.request(MTPfeed_SetForYouSettings(
		MTP_flags(flags),
		MTP_string(translateTo),
		MTP_vector<MTPstring>(std::move(codes))
	)).done([=](const MTPFeedSettings &result, mtpRequestId requestId) {
		const auto latest = (_saveRequestId == requestId);
		if (latest) {
			_saveRequestId = 0;
		}
		auto parsed = ParseForYou(result);
		if (_revision == revision) {
			_forYou = std::move(parsed);
		} else if (latest && _forYou.current() != parsed) {
			_api.request(base::take(_loadRequestId)).cancel();
			reload();
		}
		answerTranslationOffer();
		if (done) {
			done();
		}
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if (_saveRequestId == requestId) {
			_saveRequestId = 0;
		}
		if (_revision == revision) {
			saveFail(error);
		}
		if (fail) {
			fail(error);
		}
	}).afterRequest(_saveRequestId).send();
}

void NewsSettings::saveSources(
		std::optional<bool> excludeArchive,
		std::optional<base::flat_set<int>> filterIds,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail) {
	using Flag = MTPDfeedSourcesSettings::Flag;
	const auto &current = _sources.current();
	const auto exclude = excludeArchive.value_or(_sourcesRequestId
		? _sourcesExcludeArchive
		: (current && current->excludeArchive));
	auto ids = QVector<MTPint>();
	if (filterIds) {
		ids.reserve(filterIds->size());
		for (const auto id : *filterIds) {
			ids.push_back(MTP_int(id));
		}
	}
	const auto flags = (exclude ? Flag::f_exclude_archive : Flag())
		| (filterIds ? Flag::f_filter_ids : Flag());
	const auto index = ++_sourcesSaveIndex;
	_sourcesExcludeArchive = exclude;
	_sourcesRequestId = _api.request(MTPfeed_GetFeed(
		MTP_flags(MTPfeed_getFeed::Flag::f_settings),
		MTP_int(0), // filter_id
		MTP_feedSourcesSettings(
			MTP_flags(flags),
			MTP_vector<MTPint>(std::move(ids))),
		MTPFeedPosition(),
		MTP_int(0), // add_offset
		MTP_int(1), // limit
		MTPFeedPosition(),
		MTPFeedPosition(),
		MTP_long(0)
	)).done([=](const MTPfeed_FeedMessages &result, mtpRequestId requestId) {
		if (_sourcesRequestId == requestId) {
			_sourcesRequestId = 0;
		}
		if (_sourcesSavedIndex < index) {
			_sourcesSavedIndex = index;
			_sourcesApplied = _sourcesIssued;
			_sources = ParseSources(result);
		}
		if (const auto section = Dialogs::FindNewsSection(_session)) {
			section->reloadAdded();
		}
		if (done) {
			done();
		}
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if (_sourcesRequestId == requestId) {
			_sourcesRequestId = 0;
		}
		if (!CloseNewsOnError(_session, error) && fail) {
			fail(error);
		}
	}).afterRequest(_sourcesRequestId).send();
}

const std::optional<NewsForYouSettings> &NewsSettings::forYou() const {
	return _forYou.current();
}

auto NewsSettings::forYouValue() const
-> rpl::producer<std::optional<NewsForYouSettings>> {
	return _forYou.value();
}

const std::optional<NewsAddedSources> &NewsSettings::sources() const {
	return _sources.current();
}

auto NewsSettings::sourcesValue() const
-> rpl::producer<std::optional<NewsAddedSources>> {
	return _sources.value();
}

int NewsSettings::nextSourcesRevision() {
	return ++_sourcesIssued;
}

void NewsSettings::answerTranslationOffer() {
	_session->local().writePref<bool>(kTranslationOfferAnswered, true);
	_translationOfferAnswers.fire({});
}

rpl::producer<bool> NewsSettings::translationOfferAnsweredValue() const {
	return rpl::single(rpl::empty) | rpl::then(
		_translationOfferAnswers.events()
	) | rpl::map([=] {
		return _session->local().readPref<bool>(kTranslationOfferAnswered);
	});
}

void NewsSettings::saveFail(const MTP::Error &error) {
	CloseNewsOnError(_session, error);
	_forYou = std::nullopt;
	_api.request(base::take(_loadRequestId)).cancel();
	reload();
}

} // namespace Api
