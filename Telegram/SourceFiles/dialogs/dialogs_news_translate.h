/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "mtproto/sender.h"
#include "spellcheck/spellcheck_types.h"

class HistoryItem;

namespace Api {
struct NewsForYouSettings;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace Dialogs {

struct NewsTranslation {
	TextWithEntities text;
	std::optional<LanguageId> from;
	bool pending = false;
};

class NewsTranslator final {
public:
	NewsTranslator(
		not_null<Main::Session*> session,
		Fn<bool(not_null<HistoryItem*>)> available,
		Fn<bool(not_null<HistoryItem*>)> visible,
		Fn<void(FullMsgId)> refresh,
		Fn<void()> missed);

	void setRules(const Api::NewsForYouSettings &settings);
	[[nodiscard]] bool enabled() const;
	[[nodiscard]] NewsTranslation lookup(not_null<HistoryItem*> item);
	void recognize(not_null<HistoryItem*> item);
	[[nodiscard]] std::optional<LanguageId> language(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] bool hasMisses() const;
	[[nodiscard]] HistoryItem *takeMiss();
	bool process(not_null<HistoryItem*> item);
	void flush();

private:
	struct Entry {
		TextWithEntities source;
		TimeId version = 0;
		std::optional<LanguageId> language;
		base::flat_map<QString, TextWithEntities> translations;
		int submitted = -1;
		int requested = -1;
		bool missed = false;
	};
	struct Sent {
		FullMsgId id;
		TextWithEntities source;
		TimeId version = 0;
	};

	[[nodiscard]] Entry *current(not_null<HistoryItem*> item);
	void miss(not_null<HistoryItem*> item, Entry &entry);
	void hold(FullMsgId id);
	void send();
	void request(QVector<MTPInputFeedPost> posts, std::vector<Sent> sent);
	void apply(
		int generation,
		const QString &to,
		const std::vector<Sent> &sent,
		const QVector<MTPTextWithEntities> &list);

	const not_null<Main::Session*> _session;
	const Fn<bool(not_null<HistoryItem*>)> _available;
	const Fn<bool(not_null<HistoryItem*>)> _visible;
	const Fn<void(FullMsgId)> _refresh;
	const Fn<void()> _missed;
	MTP::Sender _api;
	QString _to;
	std::vector<LanguageId> _skip;
	base::flat_map<FullMsgId, Entry> _entries;
	std::deque<FullMsgId> _misses;
	std::vector<FullMsgId> _held;
	mtpRequestId _requestId = 0;
	int _generation = 0;

};

} // namespace Dialogs
