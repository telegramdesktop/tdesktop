/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_news_interests.h"

#include "api/api_news_feed.h"
#include "apiwrap.h"
#include "core/application.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller.h"

namespace Api {
namespace {

constexpr auto kSaveDelay = crl::time(3000);

[[nodiscard]] NewsInterestCategory ParseCategory(
		const MTPfeed_InterestCategory &category) {
	const auto &data = category.data();
	return {
		.id = data.vid().v,
		.title = qs(data.vtitle()),
		.emoji = qs(data.vemoji().value_or_empty()),
		.emojiId = DocumentId(data.vemoji_document_id().value_or_empty()),
	};
}

} // namespace

NewsInterests::NewsInterests(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance())
, _saveTimer([=] { flush(); }) {
}

void NewsInterests::reload() {
	_status = NewsInterestsStatus::Loading;
	if (_loadRequestId) {
		return;
	}
	_loadVersion = _version;
	_loadRequestId = _api.request(MTPfeed_GetInterestCategories(
		MTP_long(0) // hash
	)).done([=](const MTPfeed_InterestCategories &result) {
		_loadRequestId = 0;
		loadDone(result);
	}).fail([=](const MTP::Error &error) {
		_loadRequestId = 0;
		_status = NewsInterestsStatus::Failed;
		CloseNewsOnError(_session, error);
	}).afterRequest(_saveRequestId).send();
}

void NewsInterests::toggle(int id) {
	if (!_selected.remove(id)) {
		_selected.emplace(id);
	}
	++_version;
	_dirty = true;
	_saveTimer.callOnce(kSaveDelay);
	_changes.fire({});
}

void NewsInterests::save(
		base::flat_set<int> ids,
		Fn<void()> done,
		Fn<void()> fail) {
	_saveTimer.cancel();
	_sendAfter = false;
	_selected = ids;
	++_version;
	_dirty = true;
	_pendingSaves.push_back({
		.ids = std::move(ids),
		.done = std::move(done),
		.fail = std::move(fail),
	});
	if (!_saveRequestId) {
		send();
	}
	_changes.fire({});
}

void NewsInterests::flush() {
	if (!_dirty) {
		return;
	}
	_saveTimer.cancel();
	send();
}

bool NewsInterests::isQuitPrevent() {
	flush();
	if (!_saveRequestId) {
		return false;
	}
	LOG(("NewsInterests prevents quit, saving..."));
	return true;
}

NewsInterestsStatus NewsInterests::status() const {
	return _status.current();
}

rpl::producer<NewsInterestsStatus> NewsInterests::statusValue() const {
	return _status.value();
}

const std::vector<NewsInterestCategory> &NewsInterests::categories() const {
	return _categories;
}

const base::flat_set<int> &NewsInterests::selected() const {
	return _selected;
}

rpl::producer<> NewsInterests::changes() const {
	return _changes.events();
}

void NewsInterests::loadDone(const MTPfeed_InterestCategories &result) {
	auto changed = false;
	result.match([&](const MTPDfeed_interestCategories &data) {
		const auto &list = data.vcategories().v;
		auto categories = std::vector<NewsInterestCategory>();
		categories.reserve(list.size());
		for (const auto &category : list) {
			categories.push_back(ParseCategory(category));
		}
		if (_categories != categories) {
			_categories = std::move(categories);
			changed = true;
		}
		if (_version != _loadVersion || _dirty || _saveRequestId) {
			return;
		}
		auto selected = base::flat_set<int>();
		for (const auto &id : data.vselected().v) {
			if (ranges::contains(
					_categories,
					id.v,
					&NewsInterestCategory::id)) {
				selected.emplace(id.v);
			}
		}
		if (_selected != selected) {
			_selected = std::move(selected);
			changed = true;
		}
	}, [](const MTPDfeed_interestCategoriesNotModified &) {
	});
	if (changed) {
		_changes.fire({});
	}
	_status = NewsInterestsStatus::Loaded;
}

void NewsInterests::send() {
	if (_saveRequestId) {
		_sendAfter = true;
		return;
	}
	auto request = SaveRequest();
	if (_pendingSaves.empty()) {
		request.ids = _selected;
	} else {
		request = std::move(_pendingSaves.front());
		_pendingSaves.erase(begin(_pendingSaves));
	}
	_dirty = (_selected != request.ids);
	++_version;
	auto ids = QVector<MTPint>();
	ids.reserve(request.ids.size());
	for (const auto id : request.ids) {
		ids.push_back(MTP_int(id));
	}
	_saveRequestId = _api.request(MTPfeed_SetInterestCategories(
		MTP_vector<MTPint>(std::move(ids))
	)).done([=, done = std::move(request.done)] {
		sendDone();
		if (done) {
			done();
		}
	}).fail([=, fail = std::move(request.fail)](const MTP::Error &error) {
		sendFail(error);
		if (fail) {
			fail();
		}
	}).send();
}

void NewsInterests::sendDone() {
	_saveRequestId = 0;
	if (!_pendingSaves.empty() || (base::take(_sendAfter) && _dirty)) {
		send();
	}
	checkQuitPreventFinished();
}

void NewsInterests::sendFail(const MTP::Error &error) {
	const auto dropped = base::take(_pendingSaves);
	_saveRequestId = 0;
	_saveTimer.cancel();
	_dirty = false;
	_sendAfter = false;
	if (!CloseNewsOnError(_session, error) && !MTP::IgnoreError(error)) {
		showSaveError();
	}
	_api.request(base::take(_loadRequestId)).cancel();
	reload();
	checkQuitPreventFinished();
	for (const auto &request : dropped) {
		if (request.fail) {
			request.fail();
		}
	}
}

void NewsInterests::showSaveError() const {
	if (const auto window = Core::App().windowFor(
			Window::SeparateId(&_session->account()))) {
		if (const auto controller = window->sessionController()) {
			if (&controller->session() == _session) {
				controller->showToast(
					tr::lng_news_interests_save_error(tr::now));
			}
		}
	}
}

void NewsInterests::checkQuitPreventFinished() {
	if (!_saveRequestId) {
		if (Core::Quitting()) {
			LOG(("NewsInterests doesn't prevent quit any more."));
		}
		Core::App().quitPreventFinished();
	}
}

} // namespace Api
