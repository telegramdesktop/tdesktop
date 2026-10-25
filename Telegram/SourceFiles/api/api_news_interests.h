/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "data/data_types.h"
#include "mtproto/sender.h"

class ApiWrap;

namespace Main {
class Session;
} // namespace Main

namespace Api {

struct NewsInterestCategory {
	int id = 0;
	QString title;
	QString emoji;
	DocumentId emojiId = 0;

	friend inline bool operator==(
		const NewsInterestCategory &,
		const NewsInterestCategory &) = default;
};

enum class NewsInterestsStatus : uchar {
	Loading,
	Loaded,
	Failed,
};

class NewsInterests final {
public:
	explicit NewsInterests(not_null<ApiWrap*> api);

	void reload();
	void toggle(int id);
	void save(base::flat_set<int> ids, Fn<void()> done, Fn<void()> fail);
	void flush();
	[[nodiscard]] bool isQuitPrevent();

	[[nodiscard]] NewsInterestsStatus status() const;
	[[nodiscard]] rpl::producer<NewsInterestsStatus> statusValue() const;
	[[nodiscard]] const std::vector<NewsInterestCategory> &categories() const;
	[[nodiscard]] const base::flat_set<int> &selected() const;
	[[nodiscard]] rpl::producer<> changes() const;

private:
	struct SaveRequest {
		base::flat_set<int> ids;
		Fn<void()> done;
		Fn<void()> fail;
	};

	void loadDone(const MTPfeed_InterestCategories &result);
	void send();
	void sendDone();
	void sendFail(const MTP::Error &error);
	void showSaveError() const;
	void checkQuitPreventFinished();

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	std::vector<NewsInterestCategory> _categories;
	base::flat_set<int> _selected;
	std::vector<SaveRequest> _pendingSaves;
	base::Timer _saveTimer;
	rpl::variable<NewsInterestsStatus> _status
		= NewsInterestsStatus::Loading;
	rpl::event_stream<> _changes;
	mtpRequestId _loadRequestId = 0;
	mtpRequestId _saveRequestId = 0;
	int _version = 0;
	int _loadVersion = 0;
	bool _dirty = false;
	bool _sendAfter = false;

};

} // namespace Api
