/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_list.h"

#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "data/data_chat_filters.h"
#include "data/data_folder.h"
#include "data/data_session.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_section.h"
#include "dialogs/ui/dialogs_news_row.h"
#include "history/history.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "mtproto/mtproto_response.h"
#include "storage/storage_account.h"
#include "window/window_session_controller.h"

#include "styles/style_dialogs.h"

namespace Dialogs {
namespace {

constexpr auto kArchiveAskedPref = "news_sources_archive_asked"_cs;
constexpr auto kFoldersAskedPref = "news_sources_folders_asked"_cs;

[[nodiscard]] int CountBroadcasts(not_null<Data::Folder*> folder) {
	auto result = 0;
	for (const auto &row : folder->chatsList()->indexed()->all()) {
		const auto history = row->history();
		if (history && history->peer->isBroadcast()) {
			++result;
		}
	}
	return result;
}

} // namespace

void NewsList::decideSources() {
	const auto session = &_controller->session();
	const auto owner = &session->data();
	const auto &sources = session->api().newsSettings().sources();
	if (!sources) {
		return;
	}
	auto &filters = owner->chatsFilters();
	if (!filters.loaded()) {
		filters.changed(
		) | rpl::filter([=] {
			return owner->chatsFilters().loaded();
		}) | rpl::take(1) | rpl::on_next([=] {
			decideSources();
		}, _dataLifetime);
		filters.load();
		return;
	}
	if (!_sourcesPruned) {
		const auto missing = ranges::any_of(sources->filterIds, [&](int id) {
			return !ranges::contains(
				filters.list(),
				FilterId(id),
				&Data::ChatFilter::id);
		});
		if (missing) {
			_sourcesPruned = true;
			const auto guard = _dataLifetime.make_state<base::has_weak_ptr>();
			session->api().newsSettings().dropDeletedFolders(
				crl::guard(guard, [=] { decideSources(); }));
			return;
		}
	}
	const auto archiveAsked = session->local().readPref<bool>(
		kArchiveAskedPref);
	const auto foldersAsked = session->local().readPref<bool>(
		kFoldersAskedPref);
	if (archiveAsked && foldersAsked) {
		return;
	}
	auto archived = 0;
	if (!archiveAsked && !sources->excludeArchive) {
		auto folder = owner->folderLoaded(Data::Folder::kId);
		if (!folder && !owner->chatsListLoaded()) {
			folder = owner->folder(Data::Folder::kId);
		}
		if (folder && !folder->chatsList()->loaded()) {
			owner->chatsListLoadedEvents(
			) | rpl::filter([=](Data::Folder *loaded) {
				return (loaded == folder);
			}) | rpl::take(1) | rpl::on_next([=] {
				decideSources();
			}, _dataLifetime);
			session->api().requestDialogs(folder);
			return;
		} else if (folder) {
			archived = CountBroadcasts(folder);
		}
	}
	const auto offered = [](const Data::ChatFilter &filter) {
		return NewsFolderShown(filter, {});
	};
	if (!archived
		&& (foldersAsked
			|| !sources->filterIds.empty()
			|| ranges::none_of(filters.list(), offered))) {
		return;
	}
	_sourcesQuestion = archived;
	mutate([&] {
		auto block = object_ptr<NewsSourcesBlock>(
			this,
			_controller,
			archived,
			[=](bool include) { answerSources(include); });
		auto state = block->chosenCountValue(
		) | rpl::map([](int count) {
			return count ? std::make_optional(0) : std::optional<int>();
		});
		setBlock(std::move(block), std::move(state));
	});
}

void NewsList::answerSources(bool include) {
	if (_blockSaving) {
		return;
	}
	_blockSaving = true;
	const auto section = FindNewsSection(&_controller->session());
	saveSources(
		!include,
		std::nullopt,
		section ? section->startSettingsVisit() : nullptr);
}

void NewsList::saveSources(
		std::optional<bool> excludeArchive,
		std::optional<base::flat_set<int>> filterIds,
		Fn<void()> visit) {
	markSourcesShown();
	const auto block = _block.data();
	block->setEnabled(false);
	_controller->session().api().newsSettings().saveSources(
		excludeArchive,
		std::move(filterIds),
		std::move(visit),
		crl::guard(block, [=](const MTP::Error &error) {
			_blockSaving = false;
			block->setEnabled(true);
			MTP::ShowErrorFallback(_controller->uiShow(), error);
		}));
}

void NewsList::checkSourcesShown() {
	if (!_sourcesQuestion
		|| !isVisible()
		|| window()->isMinimized()
		|| (_tabSelected && !_tabSelected())) {
		return;
	}
	const auto block = _block.data();
	auto heading = block->rect().marginsRemoved(st::newsRowPadding);
	heading.setHeight(Ui::NewsRowHeaderHeight());
	const auto top = block->y() + heading.y();
	if (top < readingTop() || top + heading.height() > _visibleBottom) {
		return;
	}
	const auto global = QRect(
		block->mapToGlobal(heading.topLeft()),
		heading.size());
	if (!_controller->widget()->contentOverlapped(global)
		&& (!_controller->isLayerShown()
			|| block->visibleRegion().intersects(heading))) {
		markSourcesShown();
	}
}

void NewsList::markSourcesShown() {
	if (const auto archived = base::take(_sourcesQuestion)) {
		_controller->session().local().writePref<bool>(
			(*archived > 0) ? kArchiveAskedPref : kFoldersAskedPref,
			true);
	}
}

} // namespace Dialogs
