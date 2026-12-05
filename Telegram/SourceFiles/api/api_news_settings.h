/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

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

[[nodiscard]] QString NewsLanguageCode(LanguageId id);
[[nodiscard]] std::optional<LanguageId> NewsLanguageId(const QString &code);

class NewsSettings final {
public:
	explicit NewsSettings(not_null<ApiWrap*> api);

	void reload();
	void apply(const MTPFeedSettings &settings);
	void saveForYou(
		NewsForYouSettings settings,
		Fn<void()> done,
		Fn<void(const MTP::Error &)> fail,
		bool forceReplaceExceptions = false);

	[[nodiscard]] const std::optional<NewsForYouSettings> &forYou() const;
	[[nodiscard]] auto forYouValue() const
	-> rpl::producer<std::optional<NewsForYouSettings>>;

	void answerTranslationOffer();
	[[nodiscard]] rpl::producer<bool> translationOfferAnsweredValue() const;

private:
	void saveFail(const MTP::Error &error);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	rpl::variable<std::optional<NewsForYouSettings>> _forYou;
	rpl::event_stream<> _translationOfferAnswers;
	mtpRequestId _loadRequestId = 0;
	mtpRequestId _saveRequestId = 0;
	int _revision = 0;

};

} // namespace Api
