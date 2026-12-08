/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_translate.h"

#include "api/api_news_settings.h"
#include "api/api_text_entities.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"
#include "spellcheck/platform/platform_language.h"

namespace Dialogs {
namespace {

constexpr auto kCountLimit = 20;
constexpr auto kLengthLimit = 32000;
constexpr auto kSpanMarkup = 7;
constexpr auto kLinkMarkup = 15;
constexpr auto kEntityMarkup = 62;

[[nodiscard]] TimeId Version(not_null<HistoryItem*> item) {
	const auto edited = item->Get<HistoryMessageEdited>();
	return edited ? edited->date : item->date();
}

// The server counts the text with its entities as markup.
[[nodiscard]] int Length(const TextWithEntities &text) {
	auto result = int(text.text.size());
	for (const auto &entity : text.entities) {
		switch (entity.type()) {
		case EntityType::Bold:
		case EntityType::Italic:
		case EntityType::Underline:
			result += kSpanMarkup;
			break;
		case EntityType::Url:
			result += kLinkMarkup + entity.length();
			break;
		case EntityType::CustomUrl:
			result += kLinkMarkup + int(entity.data().size());
			break;
		case EntityType::Colorized:
			break;
		default:
			result += kEntityMarkup;
			break;
		}
	}
	return result;
}

} // namespace

NewsTranslator::NewsTranslator(
	not_null<Main::Session*> session,
	Fn<bool(not_null<HistoryItem*>)> available,
	Fn<bool(not_null<HistoryItem*>)> visible,
	Fn<void(FullMsgId)> refresh,
	Fn<void()> missed)
: _session(session)
, _available(std::move(available))
, _visible(std::move(visible))
, _refresh(std::move(refresh))
, _missed(std::move(missed))
, _api(&session->mtp()) {
}

void NewsTranslator::setRules(const Api::NewsForYouSettings &settings) {
	++_generation;
	_api.request(base::take(_requestId)).cancel();
	_to = settings.translateTo;
	_skip.clear();
	_misses.clear();
	_held.clear();
	const auto skip = [&](const QString &code) {
		if (const auto id = Api::NewsLanguageId(code)) {
			_skip.push_back(*id);
		}
	};
	skip(_to);
	for (const auto &code : settings.doNotTranslate) {
		skip(code);
	}
}

bool NewsTranslator::enabled() const {
	return !_to.isEmpty();
}

NewsTranslation NewsTranslator::lookup(not_null<HistoryItem*> item) {
	const auto entry = _to.isEmpty() ? nullptr : current(item);
	if (!entry
		|| (entry->language && ranges::contains(_skip, *entry->language))) {
		return {};
	}
	const auto i = entry->translations.find(_to);
	if (i != end(entry->translations)) {
		return {
			.text = i->second,
			.from = i->second.empty() ? std::nullopt : entry->language,
		};
	}
	miss(item, *entry);
	return { .pending = (entry->requested == _generation) };
}

void NewsTranslator::recognize(not_null<HistoryItem*> item) {
	const auto entry = _available(item) ? current(item) : nullptr;
	if (entry && !entry->language) {
		miss(item, *entry);
	}
}

LanguageId NewsTranslator::language(not_null<HistoryItem*> item) const {
	const auto i = _entries.find(item->fullId());
	if (i == end(_entries)
		|| !i->second.language
		|| i->second.version != Version(item)
		|| i->second.source != item->originalText()
		|| !_available(item)) {
		return LanguageId();
	}
	return *i->second.language;
}

bool NewsTranslator::hasMisses() const {
	return !_misses.empty();
}

HistoryItem *NewsTranslator::takeMiss() {
	Expects(!_misses.empty());

	const auto id = _misses.front();
	_misses.pop_front();
	return _session->data().message(id);
}

bool NewsTranslator::process(not_null<HistoryItem*> item) {
	const auto i = _entries.find(item->fullId());
	if (i == end(_entries) || !i->second.missed) {
		return false;
	}
	auto &entry = i->second;
	entry.missed = false;
	if (entry.submitted != _generation
		|| entry.version != Version(item)
		|| entry.source != item->originalText()) {
		return false;
	} else if (!_available(item)) {
		entry.submitted = -1;
		return false;
	}
	const auto recognize = !entry.language;
	if (recognize) {
		entry.language = Platform::Language::Recognize(entry.source.text);
	}
	if (!_to.isEmpty() && !ranges::contains(_skip, *entry.language)) {
		hold(item->fullId());
	}
	return recognize;
}

void NewsTranslator::flush() {
	if (_requestId) {
		return;
	}
	const auto shown = [&](FullMsgId id) {
		const auto item = _session->data().message(id);
		return item && _available(item) && _visible(item);
	};
	if (_misses.empty() || ranges::any_of(_held, shown)) {
		send();
	}
}

NewsTranslator::Entry *NewsTranslator::current(not_null<HistoryItem*> item) {
	const auto &source = item->originalText();
	if (source.text.isEmpty() || Length(source) > kLengthLimit) {
		return nullptr;
	}
	const auto version = Version(item);
	auto &entry = _entries[item->fullId()];
	if (entry.version != version || entry.source != source) {
		entry = Entry{ .source = source, .version = version };
	}
	return &entry;
}

void NewsTranslator::miss(not_null<HistoryItem*> item, Entry &entry) {
	if (entry.submitted == _generation) {
		return;
	}
	entry.submitted = _generation;
	entry.missed = true;
	_misses.push_back(item->fullId());
	_missed();
}

void NewsTranslator::hold(FullMsgId id) {
	if (!ranges::contains(_held, id)) {
		_held.push_back(id);
	}
}

void NewsTranslator::send() {
	auto posts = QVector<MTPInputFeedPost>();
	auto sent = std::vector<Sent>();
	auto length = 0;
	std::stable_partition(begin(_held), end(_held), [&](FullMsgId id) {
		const auto item = _session->data().message(id);
		return item && _visible(item);
	});
	auto i = begin(_held);
	for (; i != end(_held); ++i) {
		const auto item = _session->data().message(*i);
		const auto j = _entries.find(*i);
		if (!item || j == end(_entries)) {
			continue;
		}
		auto &entry = j->second;
		if (entry.version != Version(item)
			|| entry.source != item->originalText()
			|| !entry.language
			|| ranges::contains(_skip, *entry.language)) {
			continue;
		} else if (!_available(item)) {
			entry.submitted = -1;
			continue;
		}
		const auto size = Length(entry.source);
		if (posts.size() == kCountLimit || length + size > kLengthLimit) {
			break;
		}
		entry.requested = _generation;
		posts.push_back(MTP_inputFeedPost(
			item->history()->peer->input(),
			MTP_int(item->id)));
		sent.push_back({
			.id = *i,
			.source = entry.source,
			.version = entry.version,
		});
		length += size;
		_refresh(*i);
	}
	_held.erase(begin(_held), i);
	request(std::move(posts), std::move(sent));
}

void NewsTranslator::request(
		QVector<MTPInputFeedPost> posts,
		std::vector<Sent> sent) {
	if (posts.empty()) {
		return;
	}
	const auto generation = _generation;
	const auto to = _to;
	_requestId = _api.request(MTPfeed_TranslatePosts(
		MTP_vector<MTPInputFeedPost>(std::move(posts)),
		MTP_string(to)
	)).done([=](const MTPmessages_TranslatedText &result) {
		_requestId = 0;
		apply(generation, to, sent, result.data().vresult().v);
		_missed();
	}).fail([=] {
		_requestId = 0;
		apply(generation, to, sent, {});
		_missed();
	}).send();
}

void NewsTranslator::apply(
		int generation,
		const QString &to,
		const std::vector<Sent> &sent,
		const QVector<MTPTextWithEntities> &list) {
	if (_generation != generation) {
		return;
	}
	for (auto i = 0, count = int(sent.size()); i != count; ++i) {
		const auto &post = sent[i];
		const auto j = _entries.find(post.id);
		if (j == end(_entries)
			|| j->second.version != post.version
			|| j->second.source != post.source) {
			continue;
		}
		auto &entry = j->second;
		entry.requested = -1;
		if (i < int(list.size())) {
			entry.translations[to] = Api::ParseTextWithEntities(
				_session,
				list[i]);
		}
		_refresh(post.id);
	}
}

} // namespace Dialogs
