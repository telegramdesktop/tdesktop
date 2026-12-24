/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "mtproto/sender.h"
#include "spellcheck/spellcheck_types.h"

class ApiWrap;

namespace Main {
class Session;
} // namespace Main

namespace Api {

struct NewsForYouSettings {
	QString translateTo;
	base::flat_set<QString> doNotTranslate;

	friend inline bool operator==(
		const NewsForYouSettings &,
		const NewsForYouSettings &) = default;
};

struct NewsAddedSources {
	base::flat_set<int> filterIds;
	bool excludeArchive = false;

	friend inline bool operator==(
		const NewsAddedSources &,
		const NewsAddedSources &) = default;
};

[[nodiscard]] QString NewsLanguageCode(LanguageId id);
[[nodiscard]] std::optional<LanguageId> NewsLanguageId(const QString &code);
[[nodiscard]] std::vector<LanguageId> NewsExcludedLanguages(
	const NewsForYouSettings &settings);
[[nodiscard]] bool NewsTranslatesChannels(not_null<Main::Session*> session);

class NewsSettings final {
public:
	explicit NewsSettings(not_null<ApiWrap*> api);

	void reload();
	void apply(const MTPFeedSettings &settings);
	void applyFeed(const MTPfeed_FeedMessages &result, int revision);
	void saveForYou(
		NewsForYouSettings settings,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail,
		bool forceReplaceExceptions = false);
	void addDoNotTranslate(
		const QString &code,
		Fn<void()> done,
		Fn<void()> fail);
	void saveSources(
		std::optional<bool> excludeArchive,
		std::optional<base::flat_set<int>> filterIds,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail);
	void saveSelectedTab(bool openAdded);
	void saveExpandedView(
		bool expanded,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail);
	void dropDeletedFolders(Fn<void()> kept);

	[[nodiscard]] const std::optional<NewsForYouSettings> &forYou() const;
	[[nodiscard]] auto forYouValue() const
	-> rpl::producer<std::optional<NewsForYouSettings>>;
	[[nodiscard]] const std::optional<NewsAddedSources> &sources() const;
	[[nodiscard]] auto sourcesValue() const
	-> rpl::producer<std::optional<NewsAddedSources>>;
	[[nodiscard]] bool openAdded() const;
	[[nodiscard]] std::optional<bool> expandedView() const;
	[[nodiscard]] rpl::producer<std::optional<bool>> expandedViewValue() const;
	[[nodiscard]] int nextSourcesRevision();

	void answerTranslationOffer();
	[[nodiscard]] rpl::producer<bool> translationOfferAnsweredValue() const;

private:
	void applyView(const MTPFeedSettings &settings);
	void saveDone(
		NewsForYouSettings parsed,
		const MTPFeedSettings &settings,
		mtpRequestId requestId,
		int revision);
	void saveFail(const MTP::Error &error);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	rpl::variable<std::optional<NewsForYouSettings>> _forYou;
	rpl::variable<std::optional<NewsAddedSources>> _sources;
	rpl::variable<std::optional<bool>> _expandedView;
	rpl::event_stream<> _translationOfferAnswers;
	base::Timer _refreshTimer;
	mtpRequestId _loadRequestId = 0;
	mtpRequestId _saveRequestId = 0;
	mtpRequestId _sourcesRequestId = 0;
	mtpRequestId _foldersRequestId = 0;
	int _revision = 0;
	int _sourcesIssued = 0;
	int _sourcesApplied = 0;
	int _sourcesSaveIndex = 0;
	int _sourcesSavedIndex = 0;
	bool _sourcesExcludeArchive = false;
	bool _openAdded = false;

	rpl::lifetime _lifetime;

};

} // namespace Api
