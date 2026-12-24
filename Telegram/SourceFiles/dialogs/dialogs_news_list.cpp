/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_list.h"

#include "api/api_feed_events.h"
#include "api/api_news_feed.h"
#include "api/api_news_hidden_channels.h"
#include "api/api_news_interests.h"
#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "boxes/transfer_gift_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/components/sponsored_messages.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_groups.h"
#include "data/data_peer.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "dialogs/ui/chat_search_empty.h"
#include "dialogs/ui/dialogs_news_row.h"
#include "dialogs/dialogs_news_ad.h"
#include "dialogs/dialogs_news_hidden_card.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_translate.h"
#include "dialogs/dialogs_quick_action.h"
#include "history/view/history_view_context_menu.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_read_metrics_tracker.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "mtproto/mtproto_response.h"
#include "settings/sections/settings_news.h"
#include "spellcheck/platform/platform_language.h"
#include "ui/boxes/choose_language_box.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/swipe_handler.h"
#include "ui/controls/swipe_handler_data.h"
#include "ui/toast/toast.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/painter.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

namespace Dialogs {
namespace {

constexpr auto kKeepMediaScreens = 2;
constexpr auto kLoadAheadHalfScreens = 9;
constexpr auto kPortionHalfScreens = 7;
constexpr auto kAdScreensBetween = 2;
constexpr auto kTranslateRecognizeLimit = 10;
constexpr auto kTranslateProcessLimit = 100;
constexpr auto kTranslateOfferRows = 3;
constexpr auto kCollapseDelay = crl::time(3000);
constexpr auto kCollapseDuration = crl::time(150);
constexpr auto kDontTranslateToastDuration = 4 * crl::time(1000);

[[nodiscard]] bool IsNewsPost(not_null<HistoryItem*> item) {
	return item->isRegular()
		&& !item->isService()
		&& item->history()->peer->isBroadcast();
}

[[nodiscard]] bool IsLivePost(not_null<HistoryItem*> item) {
	const auto channel = item->history()->peer->asChannel();
	return channel
		&& channel->amParticipant()
		&& !item->isSponsored()
		&& IsNewsPost(item);
}

[[nodiscard]] bool InAddedSources(
		not_null<History*> history,
		const std::optional<Api::NewsAddedSources> &sources) {
	const auto channel = history->peer->asChannel();
	if (channel && channel->inNews()) {
		return true;
	} else if (!sources
		|| (sources->excludeArchive
			&& (!history->folderKnown() || history->folder()))) {
		return false;
	}
	return sources->filterIds.empty()
		|| ranges::any_of(sources->filterIds, [&](FilterId id) {
			return history->inChatList(id);
		});
}

[[nodiscard]] bool HasPublicLink(not_null<HistoryItem*> item) {
	const auto channel = item->history()->peer->asChannel();
	return channel
		&& channel->isBroadcast()
		&& channel->hasUsername()
		&& item->hasDirectLink()
		&& !IsAnchoredEphemeral(item);
}

[[nodiscard]] bool AllowsForward(not_null<HistoryItem*> item) {
	if (!item->allowsForward() || IsAnchoredEphemeral(item)) {
		return false;
	}
	const auto group = item->history()->owner().groups().find(item);
	return !group
		|| ranges::all_of(group->items, &HistoryItem::allowsForward);
}

[[nodiscard]] bool IsReadPosition(const Data::MessagePosition &position) {
	return IsServerMsgId(position.fullId.msg) && (position.date > 0);
}

[[nodiscard]] bool IsUncovered(const std::unique_ptr<Ui::NewsRow> &row) {
	return !row->covered();
}

[[nodiscard]] int HalfScreens(int count, int viewport) {
	return count * viewport / 2;
}

[[nodiscard]] int MinRowHeight() {
	return Ui::NewsRowHeaderHeight()
		+ st::newsRowPadding.top()
		+ st::newsRowPadding.bottom();
}

[[nodiscard]] int SavePadding(bool shown) {
	return shown
		? (st::newsInterestsSaveHeight + 2 * st::newsInterestsSaveBottom)
		: 0;
}

[[nodiscard]] int64 DivideRoundUp(int64 value, int64 divider) {
	return (value + divider - 1) / divider;
}

[[nodiscard]] Api::FeedEvent RatingEvent(
		not_null<Ui::NewsRow*> row,
		Api::FeedAction action) {
	return {
		.peer = row->history()->peer,
		.msgId = row->openItem()->id,
		.action = action,
	};
}

} // namespace

struct NewsList::Ads {
	struct Entry {
		Data::SponsoredMessage data;
		base::unique_qptr<NewsAd> widget;
		int postsAfter = 0;
		int slot = -1;
		std::optional<int> keptGap;
		bool first = false;
	};

	[[nodiscard]] bool fresh() const {
		return list.empty() && (removedSlot < 0);
	}

	std::vector<Entry> list;
	int rows = 0;
	int shown = 0;
	int postsEnd = 0;
	int lastSlot = -1;
	int lastRow = 0;
	int lastBottom = 0;
	int removedSlot = -1;
	int viewport = 0;
	int visibleFrom = 0;
	int visibleTill = 0;
	bool loading = false;
	bool finished = false;
};

NewsList::NewsList(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	Api::NewsFeedType type,
	int topSkip)
: RpWidget(parent)
, _session(&controller->session())
, _controller(controller)
, _type(type)
, _topSkip(topSkip)
, _timeTimer([=] { update(); }) {
	setMouseTracking(true);

	Lang::Updated(
	) | rpl::on_next([=] {
		invalidateRows();
	}, lifetime());

	_session->data().sessionDataAboutToBeCleared(
	) | rpl::on_next([=] {
		clearData();
	}, lifetime());
}

NewsList::~NewsList() {
	dropPendingRead();
	releaseDislikes();
}

void NewsList::start() {
	if (_parked) {
		removeForbidden();
	}
	const auto parked = base::take(_parked);
	_returned = _feed && (_type == Api::NewsFeedType::ForYou);
	if (_feed && !parked) {
		return;
	} else if (worthKeeping()) {
		_session->api().newsInterests().reload();
		_session->api().newsSettings().reload();
		auto retried = false;
		for (auto &ads : _ads) {
			if (!ads.fresh()) {
				ads.finished = false;
			} else if (ads.finished && !retried) {
				ads.finished = false;
				retried = true;
			}
		}
		_autoLoad = true;
		refreshShownPeers();
		queueTranslate();
		return;
	} else if (_feed) {
		clearData();
		_autoLoad = true;
	}
	installFeed(std::make_unique<Api::NewsFeed>(
		_session,
		_type,
		_query));
	checkPreload();
}

void NewsList::park() {
	if (!_anchor.row) {
		_anchor = findAnchor(true);
	}
	_parked = true;
	_returned = false;
	_tabSelected = [] { return false; };
	_menu = nullptr;
	setSelected(nullptr);
	setPressed(nullptr);
	_swipe = Swipe();
	setController(nullptr);
	confirmHidden(0, 0);
	removeBlock();
	if (_interestsState == InterestsState::Shown
		|| _interestsState == InterestsState::Skipped) {
		_interestsState = InterestsState::Pending;
	}
	if (_interestsFailed) {
		_interestsAnswered = false;
	}
	_offerClosed = false;
	_offerChoosing = false;
	refreshShownPeers();
}

bool NewsList::attach(not_null<Window::SessionController*> controller) {
	removeForbidden();
	if (!worthKeeping()) {
		return false;
	}
	setController(controller);
	mutate([&] {
		decideInterests();
		if (offerAllowed() && hasOfferItem(offerTarget())) {
			showOffer();
		} else if (_interestsState == InterestsState::None) {
			startOffer();
		}
	});
	return true;
}

void NewsList::setController(Window::SessionController *controller) {
	_controller = controller;
	for (const auto &ads : _ads) {
		for (const auto &entry : ads.list) {
			if (const auto widget = entry.widget.get()) {
				widget->setController(controller);
			}
		}
	}
	setEnabled(controller != nullptr);
}

bool NewsList::hasPosts() const {
	return ranges::any_of(_rows, IsUncovered);
}

bool NewsList::worthKeeping() const {
	return _feed && (hasPosts() || (!_receivedPage && _feed->loading()));
}

void NewsList::removeForbidden() {
	for (auto i = 0; i < int(_rows.size());) {
		const auto channel = _rows[i]->history()->peer->asChannel();
		if (channel && channel->isForbidden()) {
			removePeer(channel);
		} else {
			++i;
		}
	}
}

void NewsList::installFeed(std::unique_ptr<Api::NewsFeed> feed) {
	_feed = std::move(feed);
	_readMetrics = std::make_unique<HistoryView::ReadMetricsTracker>(
		_session,
		[=](not_null<HistoryItem*> item) {
			return readMetricTag(item);
		});
	Core::App().inAppKeyPressed(
	) | rpl::on_next([=] {
		registerReadMetricsActivity();
	}, _dataLifetime);
	_feed->pages(
	) | rpl::on_next([=](const Api::NewsFeedPage &page) {
		if (!_pendingFeed) {
			applyPage(page);
		}
	}, _dataLifetime);
	subscribeToUpdates();
	if (_type == Api::NewsFeedType::ForYou && !_query.isEmpty()) {
		_interestsState = InterestsState::Skipped;
	} else if (_type == Api::NewsFeedType::ForYou) {
		using Status = Api::NewsInterestsStatus;
		auto &interests = _session->api().newsInterests();
		interests.reload();
		interests.statusValue(
		) | rpl::filter(
			rpl::mappers::_1 != Status::Loading
		) | rpl::on_next([=](Status status) {
			_interestsAnswered = true;
			_interestsFailed = (status == Status::Failed);
			decideInterests();
		}, _dataLifetime);
		setupTranslator();
	}
	if (_query.isEmpty()) {
		requestAds(_ads.emplace_back());
	}
}

void NewsList::reload() {
	if (!_feed) {
		return;
	}
	_pendingFeed = std::make_unique<Api::NewsFeed>(
		_session,
		_type,
		_query);
	_pendingFeed->pages(
	) | rpl::on_next([=](const Api::NewsFeedPage &page) {
		applyReloaded(page);
	}, _dataLifetime);
	dropPendingRead();
	_receivedPage = false;
	_issuedLimit = 0;
	retryLoading();
}

void NewsList::applyReloaded(const Api::NewsFeedPage &page) {
	if (!page.units && !_pendingFeed->full()) {
		return;
	}
	auto feed = base::take(_pendingFeed);
	const auto limit = _issuedLimit;
	resetData();
	_scrollToRequests.fire(0);
	installFeed(std::move(feed));
	_issuedLimit = limit;
	applyPage(page);
}

void NewsList::search(const QString &query) {
	Expects(_type == Api::NewsFeedType::ForYou);

	if (_feed && _query == query) {
		retryLoading();
		return;
	}
	clearData();
	_query = query;
	_autoLoad = true;
	if (!_query.isEmpty()) {
		start();
	}
}

void NewsList::retryLoading() {
	_returned = _returned && window()->isActiveWindow();
	_autoLoad = true;
	checkPreload();
}

void NewsList::checkActivation() {
	queueReadMetrics();
	queueAdsCheck();
	const auto forYou = (_type == Api::NewsFeedType::ForYou);
	if ((forYou && !_unseen.current()) || _readCheckQueued) {
		return;
	}
	_readCheckQueued = true;
	// Slide animations show the list only to grab its snapshot.
	crl::on_main(this, [=] {
		_readCheckQueued = false;
		if (forYou) {
			checkUnseen();
			return;
		} else if (!_feed || _mutating) {
			return;
		} else if (!_anchor.row) {
			markSeen();
			checkSourcesShown();
		}
		readSeen();
	});
}

void NewsList::setExpanded(bool expanded) {
	if (_expanded == expanded) {
		return;
	}
	mutate([&] {
		_expanded = expanded;
		if (!expanded && _anchor.row) {
			_anchor.shift = std::max(_anchor.shift, _topSkip);
		}
	});
}

rpl::producer<int> NewsList::scrollToRequests() const {
	return _scrollToRequests.events();
}

rpl::producer<bool> NewsList::protectedShownValue() const {
	using Peers = base::flat_set<not_null<PeerData*>>;
	return _shownPeers.value(
	) | rpl::map([](const Peers &peers) -> rpl::producer<bool> {
		if (peers.empty()) {
			return rpl::single(false);
		}
		auto restricted = std::vector<rpl::producer<bool>>();
		restricted.reserve(peers.size());
		for (const auto &peer : peers) {
			restricted.push_back(Data::AllowsForwardingValue(peer)
				| rpl::map(!rpl::mappers::_1));
		}
		return rpl::combine(
			std::move(restricted)
		) | rpl::map([](const std::vector<bool> &values) {
			return ranges::contains(values, true);
		});
	}) | rpl::flatten_latest() | rpl::distinct_until_changed();
}

rpl::producer<std::optional<int>> NewsList::saveStateValue() const {
	return _save.value();
}

void NewsList::subscribeToUpdates() {
	const auto session = _session;
	const auto owner = &session->data();

	owner->newItemAdded(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		addLiveItem(item);
	}, _dataLifetime);

	owner->itemIdChanged(
	) | rpl::on_next([=](const Data::Session::IdChange &change) {
		_seenItems.remove(FullMsgId(change.newId.peer, change.oldId));
		if (const auto item = owner->message(change.newId)) {
			refreshItemId(item);
		}
	}, _dataLifetime);

	owner->itemViewRefreshRequest(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		scheduleRefresh(item);
	}, _dataLifetime);

	owner->itemDataChanges(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		scheduleRefresh(item);
	}, _dataLifetime);

	owner->itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		removeItem(item);
	}, _dataLifetime);

	using PeerFlag = Data::PeerUpdate::Flag;
	session->changes().peerUpdates(
		PeerFlag::Name | PeerFlag::Photo | PeerFlag::UnavailableReason
	) | rpl::filter([](const Data::PeerUpdate &update) {
		return update.peer->isBroadcast();
	}) | rpl::on_next([=](const Data::PeerUpdate &change) {
		if (change.flags & PeerFlag::UnavailableReason) {
			refreshPeer(change.peer);
		} else {
			update();
		}
	}, _dataLifetime);

	if (_type == Api::NewsFeedType::Added) {
		auto &mark = session->api().newsReadMark();
		mark.readTillChanges(
		) | rpl::on_next([=] {
			checkActivation();
		}, _dataLifetime);

		mark.existingPostsLoaded(
		) | rpl::on_next([=](const HistoryItemsList &items) {
			addLiveItems(items);
		}, _dataLifetime);
	} else if (_query.isEmpty()) {
		owner->historyAccessLost(
		) | rpl::on_next([=](not_null<History*> history) {
			removePeer(history->peer);
		}, _dataLifetime);

		session->changes().realtimeMessageUpdates(
			Data::MessageUpdate::Flag::Edited
		) | rpl::on_next([=](const Data::MessageUpdate &update) {
			if (update.item->Has<HistoryServiceClearHistory>()) {
				removeItem(update.item);
			}
		}, _dataLifetime);
	}
}

void NewsList::setupTranslator() {
	const auto session = _session;
	const auto available = [=](not_null<HistoryItem*> item) {
		const auto i = _byItem.find(item);
		return (i != end(_byItem))
			&& !i->second->covered()
			&& Ui::NewsItemAvailable(item);
	};
	const auto visible = [=](not_null<HistoryItem*> item) {
		const auto i = _byItem.find(item);
		if (i == end(_byItem)) {
			return false;
		}
		const auto top = i->second->top();
		return (top < _visibleBottom)
			&& (top + i->second->height() > _visibleTop);
	};
	const auto refresh = [=](FullMsgId id) {
		if (const auto item = session->data().message(id)) {
			scheduleRefresh(item);
		}
	};
	_translator = std::make_unique<NewsTranslator>(
		session,
		available,
		visible,
		refresh,
		[=] { queueTranslate(); });
	auto &settings = session->api().newsSettings();
	settings.reload();
	auto effective = rpl::combine(
		settings.forYouValue(),
		Data::AmPremiumValue(session),
		session->appConfig().value()
	) | rpl::map([=](
			const std::optional<Api::NewsForYouSettings> &value,
			bool premium,
			rpl::empty_value) {
		const auto allowed = premium
			|| session->appConfig().get<bool>(
				u"feed_translations_mode_nopremium"_q,
				false);
		return allowed ? value : std::nullopt;
	});
	rpl::duplicate(
		effective
	) | rpl::map([](const std::optional<Api::NewsForYouSettings> &value) {
		return value.value_or(Api::NewsForYouSettings());
	}) | rpl::distinct_until_changed(
	) | rpl::on_next([=](const Api::NewsForYouSettings &value) {
		_translator->setRules(value);
		if (!_rows.empty()) {
			invalidateRows();
		}
	}, _dataLifetime);
	rpl::combine(
		std::move(effective),
		settings.translationOfferAnsweredValue()
	) | rpl::on_next([=](
			const std::optional<Api::NewsForYouSettings> &value,
			bool answered) {
		updateOffer(value, answered);
	}, _dataLifetime);
}

void NewsList::queueTranslate() {
	if (_translateQueued) {
		return;
	}
	_translateQueued = true;
	crl::on_main(this, [=] {
		_translateQueued = false;
		translateSome();
	});
}

void NewsList::translateSome() {
	const auto collecting = collectingOffer();
	if (_parked
		|| !_translator
		|| (!_translator->enabled() && !collecting)) {
		return;
	}
	const auto target = collecting ? offerTarget() : QString();
	auto recognized = 0;
	const auto process = [&](not_null<HistoryItem*> item) {
		if (recognized < kTranslateRecognizeLimit
			&& _translator->process(item)) {
			++recognized;
			if (collecting) {
				noteOffer(item, target);
			}
		}
	};
	for (auto i = findRow(_visibleTop); i != end(_rows); ++i) {
		const auto row = i->get();
		if (row->top() >= _visibleBottom) {
			break;
		}
		for (const auto &item : row->items()) {
			process(item);
		}
	}
	for (auto taken = 0; _translator->hasMisses(); ++taken) {
		if (taken == kTranslateProcessLimit
			|| recognized >= kTranslateRecognizeLimit) {
			queueTranslate();
			break;
		} else if (const auto item = _translator->takeMiss()) {
			process(item);
		}
	}
	_translator->flush();
	checkOffer();
}

void NewsList::applyPage(const Api::NewsFeedPage &page) {
	const auto owner = &_session->data();
	const auto forYou = (_type == Api::NewsFeedType::ForYou);
	const auto above = page.refresh && (hasPosts() || !_hidden.empty());
	const auto rowsWere = int(_rows.size());
	const auto first = !_receivedPage;
	_receivedPage = true;
	_autoLoad = page.refresh || (!forYou && page.advanced);
	if (above && !page.ids.empty() && !_anchor.row) {
		_anchor = findAnchor(true);
	}
	mutate([&] {
		const auto count = int(page.ids.size());
		for (auto index = 0; index != count; ++index) {
			if (index == page.interests && !page.refresh) {
				holdInterests();
			}
			if (const auto item = owner->message(page.ids[index])) {
				const auto position = item->position();
				if (!_rawOldest
					|| Api::NewsFeedBefore(position, _rawOldest)) {
					_rawOldest = position;
				}
				addItem(item);
				if (forYou) {
					const auto recommendation = page.recommendationId
						? std::make_optional(Api::Recommendation{
							.id = *page.recommendationId,
							.rank = page.ranks[index],
						})
						: std::nullopt;
					if (recommendation) {
						_itemRecommendations.emplace(item, *recommendation);
					}
					const auto i = _byItem.find(item);
					if (i != end(_byItem)) {
						_rowRecommendations.emplace(i->second, recommendation);
					}
				}
			}
		}
		if (page.interests == count && !page.refresh) {
			holdInterests();
		}
		const auto added = int(_rows.size()) - rowsWere;
		if (_translator && !rowsWere) {
			_offerRows = std::min(added, kTranslateOfferRows);
		}
		if (forYou && added > 0) {
			_autoLoad = true;
		}
		if (page.refresh && added > 0) {
			_feed->resumeAfterPrepend();
			if (above) {
				moveAbove(added);
			}
		} else if (_query.isEmpty() && added > 0) {
			_sampleRows = added;
			_sampleUnits = std::min(_issuedLimit, page.units);
		}
		if (_rawOldest || _feed->full()) {
			for (const auto &item : base::take(_pendingLive)) {
				addLiveItem(item);
			}
		}
	});
	if (first && !forYou) {
		decideSources();
	}
}

void NewsList::moveAbove(int added) {
	std::rotate(begin(_rows), end(_rows) - added, end(_rows));
	_offerRows += added;
	if (!_blockAfter && _interestsState != InterestsState::None) {
		_blockAfter = _rows[added - 1].get();
	}
	_unseen = _unseen.current() + added;
	_ads.insert(begin(_ads), Ads{ .rows = added });
	_adsReach = 0;
	_bottomPadding = std::max(_bottomPadding, viewportHeight());
}

void NewsList::holdInterests() {
	if (_interestsState != InterestsState::None) {
		return;
	}
	_interestsState = InterestsState::Pending;
	_blockAfter = _rows.empty() ? nullptr : _rows.back().get();
	decideInterests();
}

void NewsList::decideInterests() {
	if (!_controller
		|| _interestsState != InterestsState::Pending
		|| !_interestsAnswered) {
		return;
	}
	const auto &interests = _session->api().newsInterests();
	if (_interestsFailed
		|| interests.categories().empty()
		|| !interests.selected().empty()) {
		_interestsState = InterestsState::Skipped;
		startOffer();
		return;
	}
	_interestsState = InterestsState::Shown;
	_offerClosed = true;
	_offerChoosing = false;
	mutate([&] {
		auto block = object_ptr<NewsInterestsBlock>(this, _controller);
		auto state = block->chosenCountValue(
		) | rpl::map([](int count) {
			return count ? std::make_optional(count) : std::optional<int>();
		});
		setBlock(std::move(block), std::move(state));
	});
}

void NewsList::save(Fn<Fn<void()>()> startVisit) {
	if (!_save.current().has_value() || _blockSaving) {
		return;
	}
	const auto block = _block.data();
	const auto visit = startVisit();
	_blockSaving = true;
	if (const auto interests = dynamic_cast<NewsInterestsBlock*>(block)) {
		saveInterests(interests);
	} else if (const auto offer = dynamic_cast<NewsTranslationBlock*>(block)) {
		saveTranslation(offer, visit);
	} else if (const auto sources = dynamic_cast<NewsSourcesBlock*>(block)) {
		saveSources(std::nullopt, sources->chosen(), visit);
	}
}

void NewsList::saveInterests(not_null<NewsInterestsBlock*> block) {
	_session->api().newsInterests().save(
		block->chosen(),
		crl::guard(block, [=] { interestsSaved(); }),
		crl::guard(block, [=] { _blockSaving = false; }));
}

void NewsList::interestsSaved() {
	mutate([&] {
		removeBlock();
		_interestsState = InterestsState::Skipped;
	});
	_controller->showToast(Ui::Toast::Config{
		.text = tr::lng_news_interests_saved(tr::now, tr::marked),
		.icon = &st::toastCheckIcon,
	});
}

void NewsList::saveTranslation(
		not_null<NewsTranslationBlock*> block,
		Fn<void()> visit) {
	auto settings = Api::NewsForYouSettings{
		.translateTo = block->target(),
		.doNotTranslate = block->chosen(),
	};
	_session->api().newsSettings().saveForYou(
		std::move(settings),
		crl::guard(block, [=] {
			removeBlock();
			visit();
		}),
		crl::guard(block, [=](const MTP::Error &error) {
			_blockSaving = false;
			if (!MTP::IgnoreError(error)) {
				_controller->showToast(
					tr::lng_news_translate_offer_error(tr::now));
			}
		}),
		true);
}

void NewsList::setBlock(
		object_ptr<NewsSettingsBlock> block,
		rpl::producer<std::optional<int>> state) {
	mutate([&] {
		removeBlock();
		_block = std::move(block);
		const auto raw = _block.data();
		raw->events(
		) | rpl::filter([](not_null<QEvent*> e) {
			return (e->type() == QEvent::Enter);
		}) | rpl::on_next([=] {
			setSelected(nullptr);
		}, raw->lifetime());
		raw->layoutChanges(
		) | rpl::on_next([=] {
			mutate([] {});
		}, raw->lifetime());
		std::move(
			state
		) | rpl::on_next([=](std::optional<int> value) {
			setSaveState(value);
		}, raw->lifetime());
		raw->show();
	});
}

void NewsList::removeBlock() {
	mutate([&] {
		_block.destroy();
		_blockSaving = false;
		_save = std::nullopt;
	});
}

void NewsList::setSaveState(std::optional<int> state) {
	const auto was = _save.current().has_value();
	_save = state;
	if (was != state.has_value()) {
		mutate([] {});
	}
}

void NewsList::updateOffer(
		const std::optional<Api::NewsForYouSettings> &settings,
		bool answered) {
	const auto off = settings && settings->translateTo.isEmpty();
	const auto started = off && !_offerOff;
	_offerOff = off;
	_offerAnswered = answered;
	if (answered || !off) {
		if (!_blockSaving) {
			dismissOffer();
		}
	} else if (started) {
		startOffer();
	}
}

NewsTranslationBlock *NewsList::offerBlock() const {
	return dynamic_cast<NewsTranslationBlock*>(_block.data());
}

bool NewsList::offerAllowed() const {
	return _controller
		&& _offerOff
		&& !_offerAnswered
		&& !_offerClosed
		&& (_interestsState == InterestsState::None
			|| _interestsState == InterestsState::Skipped);
}

bool NewsList::collectingOffer() const {
	if (!offerAllowed()) {
		return false;
	}
	const auto block = offerBlock();
	return !block || !block->languagesShown();
}

QString NewsList::offerTarget() const {
	const auto block = offerBlock();
	return block
		? block->target()
		: Core::App().settings().translateTo().twoLetterCode();
}

QString NewsList::offerCode(
		not_null<HistoryItem*> item,
		const QString &target) const {
	const auto code = Api::NewsLanguageCode(
		_translator->language(item).value_or(LanguageId()));
	return (code != target) ? code : QString();
}

base::flat_map<QString, int> NewsList::offerLanguages(
		const QString &target) const {
	auto result = base::flat_map<QString, int>();
	for (const auto &row : _rows) {
		for (const auto &item : row->items()) {
			const auto code = offerCode(item, target);
			if (!code.isEmpty()) {
				++result[code];
			}
		}
	}
	return result;
}

void NewsList::noteOffer(
		not_null<HistoryItem*> item,
		const QString &target) {
	if (!_offerItem && !offerCode(item, target).isEmpty()) {
		_offerItem = item->fullId();
	}
}

void NewsList::recognizeOffer(
		not_null<HistoryItem*> item,
		const QString &target) {
	_translator->recognize(item);
	noteOffer(item, target);
}

bool NewsList::hasOfferItem(const QString &target) {
	if (!_offerItem) {
		return false;
	}
	const auto known = _session->data().message(_offerItem);
	if (known && !offerCode(known, target).isEmpty()) {
		return true;
	}
	_offerItem = FullMsgId();
	for (const auto &row : _rows) {
		for (const auto &item : row->items()) {
			noteOffer(item, target);
		}
	}
	return bool(_offerItem);
}

void NewsList::startOffer() {
	if (!collectingOffer()) {
		return;
	}
	const auto target = offerTarget();
	for (const auto &row : _rows) {
		for (const auto &item : row->items()) {
			recognizeOffer(item, target);
		}
	}
	queueTranslate();
}

void NewsList::checkOffer() {
	if (!offerAllowed() || _translator->hasMisses()) {
		return;
	}
	const auto block = offerBlock();
	if (block && block->languagesShown()) {
		return;
	} else if (!block || !_offerChoosing) {
		if (!hasOfferItem(offerTarget())) {
			dismissOffer();
		} else if (!block) {
			showOffer();
		}
		return;
	}
	const auto counts = offerLanguages(block->target());
	if (counts.empty()) {
		dismissOffer();
		return;
	}
	_offerChoosing = false;
	auto codes = counts | ranges::views::keys | ranges::to_vector;
	ranges::stable_sort(codes, ranges::greater(), [&](const QString &code) {
		return counts.find(code)->second;
	});
	mutate([&] {
		block->showLanguages(codes);
		setSaveState(0);
	});
}

void NewsList::showOffer() {
	auto block = object_ptr<NewsTranslationBlock>(this);
	const auto raw = block.data();
	raw->translateRequests(
	) | rpl::filter([=] {
		return !raw->languagesShown();
	}) | rpl::on_next([=] {
		_offerChoosing = true;
		startOffer();
	}, raw->lifetime());
	raw->notNowRequests(
	) | rpl::on_next([=] {
		_session->api().newsSettings().answerTranslationOffer();
	}, raw->lifetime());
	setBlock(std::move(block), rpl::never<std::optional<int>>());
}

void NewsList::dismissOffer() {
	_offerChoosing = false;
	if (offerBlock()) {
		_offerClosed = true;
		removeBlock();
	}
}

Ui::NewsRow *NewsList::addItem(not_null<HistoryItem*> item) {
	if (!IsNewsPost(item)) {
		return nullptr;
	}
	const auto known = _byItem.find(item);
	if (known != end(_byItem)) {
		const auto row = known->second;
		return addGroupMembers(row) ? row.get() : nullptr;
	}
	const auto groupId = item->groupId();
	const auto i = groupId ? _byGroup.find(groupId) : end(_byGroup);
	const auto row = (i != end(_byGroup)) ? i->second : createRow(item);
	addMember(row, item);
	if (groupId) {
		_byGroup.emplace(groupId, row);
		addGroupMembers(row);
	}
	return row.get();
}

bool NewsList::addGroupMembers(
		not_null<Ui::NewsRow*> row,
		const HistoryItem *removed) {
	if (!row->groupId()) {
		return false;
	}
	const auto &groups = row->history()->owner().groups();
	const auto group = groups.find(row->openItem());
	if (!group) {
		return false;
	}
	auto added = false;
	for (const auto &member : group->items) {
		if (member != removed
			&& !_byItem.contains(member)
			&& IsNewsPost(member)) {
			addMember(row, member);
			added = true;
		}
	}
	return added;
}

void NewsList::addMember(
		not_null<Ui::NewsRow*> row,
		not_null<HistoryItem*> item) {
	row->addItem(item);
	_byItem.emplace(item, row);
	if (collectingOffer()) {
		recognizeOffer(item, offerTarget());
	}
}

not_null<Ui::NewsRow*> NewsList::createRow(not_null<HistoryItem*> item) {
	const auto created = std::make_shared<Ui::NewsRow*>();
	_rows.push_back(std::make_unique<Ui::NewsRow>(item, [=] {
		repaintRow(*created);
	}));
	const auto result = _rows.back().get();
	*created = result;
	return result;
}

bool NewsList::admitLiveItem(not_null<HistoryItem*> item) {
	if (_type == Api::NewsFeedType::ForYou
		|| _byItem.contains(item)
		|| !IsLivePost(item)) {
		return false;
	} else if (_pendingFeed || (!_rawOldest && !_feed->full())) {
		if (!ranges::contains(_pendingLive, item)) {
			_pendingLive.push_back(item);
		}
		return false;
	}
	const auto groupId = item->groupId();
	if (groupId && _byGroup.contains(groupId)) {
		return true;
	} else if (!_feed->full()
		&& Api::NewsFeedBefore(item->position(), _rawOldest)) {
		return false;
	}
	const auto &settings = _session->api().newsSettings();
	return InAddedSources(item->history(), settings.sources());
}

void NewsList::addLiveItem(not_null<HistoryItem*> item) {
	if (!admitLiveItem(item)) {
		return;
	}
	mutate([&] {
		if (const auto row = addItem(item)) {
			placeRow(row);
		}
	});
}

void NewsList::addLiveItems(const HistoryItemsList &items) {
	const auto admits = [&](not_null<HistoryItem*> item) {
		return admitLiveItem(item);
	};
	if (!ranges::any_of(items, admits)) {
		return;
	}
	mutate([&] {
		for (const auto &item : items) {
			addLiveItem(item);
		}
	});
}

void NewsList::refreshItemId(not_null<HistoryItem*> item) {
	const auto i = _byItem.find(item);
	if (i == end(_byItem)) {
		addLiveItem(item);
		return;
	}
	const auto row = i->second;
	mutate([&] {
		row->invalidate();
		placeRow(row);
	});
}

void NewsList::removeItem(not_null<const HistoryItem*> item) {
	_pendingLive.erase(
		ranges::remove(_pendingLive, item),
		end(_pendingLive));
	_itemRecommendations.remove(item);
	const auto i = _byItem.find(item);
	if (i == end(_byItem)) {
		return;
	}
	const auto row = i->second;
	_byItem.erase(i);
	_seenItems.remove(item->fullId());
	mutate([&] {
		addGroupMembers(row, item);
		row->removeItem(item);
		if (row->empty()) {
			removeRow(row);
		} else {
			placeRow(row);
		}
	});
	checkOffer();
}

void NewsList::scheduleRefresh(not_null<const HistoryItem*> item) {
	const auto i = _byItem.find(item);
	if (i == end(_byItem)) {
		return;
	} else if (_dirtyRows.empty()) {
		crl::on_main(this, [=] {
			applyRefresh();
		});
	}
	const auto row = i->second;
	// A paint can come before applyRefresh(), so drop restricted content now.
	row->revokeRestricted(item);
	_dirtyRows.emplace(row);
	if (row->groupId() && _type == Api::NewsFeedType::Added) {
		// WHY: an album row may miss a member until applyRefresh(), so revoke
		// the queued read now and let readSeen() wait; keep the retry backoff,
		// as views and reactions refresh albums often.
		_session->api().newsReadMark().revokePending();
	}
}

void NewsList::applyRefresh() {
	if (_dirtyRows.empty()) {
		return;
	}
	const auto collecting = collectingOffer();
	const auto target = collecting ? offerTarget() : QString();
	mutate([&] {
		for (const auto &row : base::take(_dirtyRows)) {
			const auto grown = addGroupMembers(row);
			row->invalidate();
			if (grown) {
				placeRow(row);
			}
			if (collecting) {
				for (const auto &item : row->items()) {
					recognizeOffer(item, target);
				}
			}
		}
	});
}

void NewsList::refreshPeer(not_null<PeerData*> peer) {
	const auto collecting = collectingOffer();
	const auto target = collecting ? offerTarget() : QString();
	mutate([&] {
		for (const auto &row : _rows) {
			if (row->history()->peer == peer) {
				row->invalidate();
				if (collecting) {
					for (const auto &item : row->items()) {
						recognizeOffer(item, target);
					}
				}
			}
		}
	});
	checkOffer();
}

void NewsList::removePeer(not_null<PeerData*> peer, Ui::NewsRow *keep) {
	const auto matches = [&](const std::unique_ptr<Ui::NewsRow> &row) {
		return (row.get() != keep) && (row->history()->peer == peer);
	};
	if (!ranges::any_of(_rows, matches)) {
		return;
	}
	mutate([&] {
		for (auto i = int(_rows.size()) - 1; i >= 0; --i) {
			if (!matches(_rows[i])) {
				continue;
			}
			const auto row = _rows[i].get();
			for (const auto &item : row->items()) {
				_byItem.remove(item);
				_seenItems.remove(item->fullId());
			}
			removeRow(row);
		}
	});
}

void NewsList::invalidateRows() {
	mutate([&] {
		for (const auto &row : _rows) {
			row->invalidate();
		}
	});
}

void NewsList::placeRow(not_null<Ui::NewsRow*> row) {
	if (_type == Api::NewsFeedType::ForYou) {
		return;
	}
	const auto from = ranges::find(
		_rows,
		row.get(),
		&std::unique_ptr<Ui::NewsRow>::get);
	Assert(from != end(_rows));
	const auto position = row->position();
	const auto older = [&](const std::unique_ptr<Ui::NewsRow> &other) {
		return other->position() < position;
	};
	const auto after = std::next(from);
	const auto up = std::find_if(begin(_rows), from, older);
	const auto down = (up != from)
		? after
		: std::find_if(after, end(_rows), older);
	if (up == from && down == after) {
		return;
	}
	moveAnchorFrom(from);
	if (up != from) {
		std::rotate(up, from, after);
	} else {
		std::rotate(from, after, down);
	}
}

void NewsList::removeRow(not_null<Ui::NewsRow*> row) {
	const auto i = ranges::find(
		_rows,
		row.get(),
		&std::unique_ptr<Ui::NewsRow>::get);
	Assert(i != end(_rows));
	moveAnchorFrom(i);
	if (const auto groupId = row->groupId()) {
		const auto j = _byGroup.find(groupId);
		if (j != end(_byGroup) && j->second == row) {
			_byGroup.erase(j);
		}
	}
	_heavyRows.remove(row);
	_dirtyRows.remove(row);
	_rowRecommendations.remove(row);
	if (_selected == row) {
		_selected = nullptr;
	}
	if (_pressed == row) {
		_pressed = nullptr;
	}
	if (_menuRow == row) {
		_menuRow = nullptr;
	}
	if (_swipe.row == row) {
		_swipe.row = nullptr;
	}
	if (_blockAfter == row) {
		_blockAfter = (i == begin(_rows)) ? nullptr : std::prev(i)->get();
	}
	const auto index = int(i - begin(_rows));
	if (index < _offerRows) {
		--_offerRows;
	}
	if (index >= int(_rows.size()) - _sampleRows) {
		--_sampleRows;
	}
	auto till = 0;
	for (auto j = begin(_ads); j != end(_ads); ++j) {
		till += j->rows;
		if (index < till) {
			if (!--j->rows) {
				_ads.erase(j);
			}
			break;
		}
	}
	if (const auto hidden = _hidden.take(row)) {
		_session->api().feedEvents().release(hidden->dislike);
	}
	_rows.erase(i);
	if (index < _unseen.current()) {
		setUnseen(_unseen.current() - 1);
	}
}

void NewsList::clearData() {
	resetData();
	_pendingLive.clear();
	refreshShownPeers();
	refreshEmpty();
	resizeToWidth(width());
	update();
}

void NewsList::resetData() {
	_menu = nullptr;
	_menuRow = nullptr;
	dropPendingRead();
	_dataLifetime.destroy();
	_feed = nullptr;
	_pendingFeed = nullptr;
	_returned = false;
	_ads.clear();
	_translator = nullptr;
	_adsReach = 0;
	_readMetrics = nullptr;
	_readMetricsQueued = false;
	_timeTimer.cancel();
	releaseDislikes();
	_hidden.clear();
	_dirtyRows.clear();
	_heavyRows.clear();
	_seenItems.clear();
	_rowRecommendations.clear();
	_itemRecommendations.clear();
	_byGroup.clear();
	_byItem.clear();
	_selected = nullptr;
	_pressed = nullptr;
	_swipe.row = nullptr;
	_block.destroy();
	_blockAfter = nullptr;
	_interestsState = InterestsState::None;
	_interestsAnswered = false;
	_interestsFailed = false;
	_blockSaving = false;
	_save = std::nullopt;
	_bottomPadding = 0;
	_unseen = 0;
	_offerRows = 0;
	_offerItem = FullMsgId();
	_offerOff = false;
	_offerAnswered = false;
	_offerClosed = false;
	_offerChoosing = false;
	_sourcesQuestion = std::nullopt;
	_anchor = Anchor();
	_rawOldest = Data::MessagePosition();
	_receivedPage = false;
	_issuedLimit = 0;
	_sampleUnits = 0;
	_sampleRows = 0;
	_rows.clear();
}

void NewsList::requestAds(Ads &ads) {
	if (_feed->adsLoading()) {
		return;
	}
	ads.loading = true;
	_feed->requestAds([=](Data::SponsoredForNews &&batch) {
		const auto i = ranges::find(_ads, true, &Ads::loading);
		if (i != end(_ads)) {
			i->loading = false;
			if (!batch.list.empty()) {
				mutate([&] {
					auto first = i->fresh();
					for (auto &ad : batch.list) {
						i->list.push_back({
							.data = std::move(ad),
							.postsAfter = (first
								? batch.firstAfter
								: batch.postsBetween),
							.first = first,
						});
						first = false;
					}
				});
			} else if (_type == Api::NewsFeedType::Added && !i->list.empty()) {
				mutate([&] {
					_ads.clear();
				});
			} else {
				i->finished = true;
			}
		}
		checkAdsRefill();
	});
}

int NewsList::placeAd(
		Ads *ads,
		int row,
		int posts,
		int top,
		int newWidth) {
	if (!ads || !ads->postsEnd) {
		return top;
	} else if (ads->removedSlot == posts && ads->lastSlot < posts) {
		ads->lastSlot = posts;
		ads->lastRow = row;
		ads->lastBottom = top;
	}
	if (ads->shown == int(ads->list.size())) {
		return top;
	}
	auto &entry = ads->list[ads->shown];
	const auto gap = top - ads->lastBottom;
	const auto spaced = (gap >= kAdScreensBetween * ads->viewport);
	const auto kept = (ads->lastSlot >= 0)
		&& !spaced
		&& (posts == entry.slot)
		&& entry.widget
		&& !entry.widget->isHidden()
		&& ((entry.widget->expanded() != _expanded)
			|| (entry.keptGap == gap));
	const auto counted = (ads->lastSlot < 0)
		? (posts >= entry.postsAfter)
		: ((posts - ads->lastSlot >= entry.postsAfter)
			&& (ads->viewport > 0)
			&& (spaced || kept));
	const auto reused = (_type == Api::NewsFeedType::ForYou)
		&& (entry.slot >= 0);
	const auto closes = entry.first && (ads == &_ads.back());
	const auto fits = (reused || counted)
		&& (posts >= entry.slot)
		&& (entry.slot >= 0 || ads->removedSlot <= ads->lastSlot)
		&& (closes || row < ads->postsEnd);
	const auto ending = closes
		&& (row >= ads->postsEnd)
		&& _feed->full();
	const auto showsAd = [](const Ads &below) {
		const auto widget = below.list.empty()
			? nullptr
			: below.list.front().widget.get();
		return widget && !widget->isHidden();
	};
	if (!fits && !ending) {
		return top;
	} else if (entry.slot < 0
		&& ads->lastSlot >= 0
		&& std::any_of(ads + 1, _ads.data() + _ads.size(), showsAd)) {
		auto left = kAdScreensBetween * ads->viewport;
		for (auto i = row; i < ads->postsEnd && left > 0; ++i) {
			left -= _rows[i]->resizeGetHeight(
				newWidth,
				_expanded,
				_translator.get());
		}
		if (left > 0) {
			return top;
		}
	}
	if (!entry.widget) {
		entry.widget = base::make_unique_q<NewsAd>(
			this,
			_controller,
			std::move(entry.data));
		const auto raw = entry.widget.get();
		raw->events(
		) | rpl::filter([](not_null<QEvent*> e) {
			return (e->type() == QEvent::Enter);
		}) | rpl::on_next([=] {
			setSelected(nullptr);
		}, raw->lifetime());
		raw->removeRequests(
		) | rpl::on_next([=] {
			removeAd(raw);
		}, raw->lifetime());
	}
	if (ads->shown > 0) {
		ads->list[ads->shown - 1].widget->setSeparator(true);
	}
	const auto widget = entry.widget.get();
	widget->setExpanded(_expanded);
	widget->resizeToWidth(newWidth);
	widget->moveToLeft(0, top, newWidth);
	widget->show();
	entry.slot = posts;
	entry.keptGap = kept ? std::make_optional(gap) : std::nullopt;
	if (ads->removedSlot <= posts) {
		ads->removedSlot = -1;
	}
	ads->lastSlot = posts;
	ads->lastRow = row;
	ads->lastBottom = top + widget->height();
	++ads->shown;
	return ads->lastBottom;
}

void NewsList::finishAds(Ads &ads, int bottom) {
	const auto count = int(ads.list.size());
	for (auto i = ads.shown; i != count; ++i) {
		const auto widget = ads.list[i].widget.get();
		if (!widget || widget->isHidden()) {
			break;
		}
		widget->hide();
		widget->unloadHeavyPart();
	}
	if (ads.shown > 0) {
		const auto widget = ads.list[ads.shown - 1].widget.get();
		widget->setSeparator(bottom > widget->y() + widget->height());
	}
}

void NewsList::removeAd(not_null<NewsAd*> ad) {
	mutate([&] {
		for (auto &ads : _ads) {
			auto &list = ads.list;
			const auto i = ranges::find(list, ad.get(), [](
					const Ads::Entry &entry) {
				return entry.widget.get();
			});
			if (i == end(list)) {
				continue;
			}
			const auto index = int(i - begin(list));
			if (index + 1 == ads.shown) {
				ads.removedSlot = std::max(ads.removedSlot, i->slot);
			}
			if (index < ads.shown) {
				--ads.shown;
			}
			list.erase(i);
			return;
		}
	});
}

void NewsList::queueAdsCheck() {
	if (_ads.empty() || _adsCheckQueued) {
		return;
	}
	_adsCheckQueued = true;
	// As in checkActivation(): a slide shows the list only for a snapshot.
	crl::on_main(this, [=] {
		_adsCheckQueued = false;
		for (auto &ads : _ads) {
			checkVisibleAds(ads);
		}
		checkAdsRefill();
	});
}

void NewsList::checkVisibleAds(Ads &ads) {
	const auto &list = ads.list;
	const auto from = int(ranges::upper_bound(
		begin(list),
		begin(list) + ads.shown,
		_visibleTop,
		ranges::less(),
		[](const Ads::Entry &entry) {
			return entry.widget->y() + entry.widget->height();
		}) - begin(list));
	const auto reading = isVisible()
		&& !window()->isMinimized()
		&& (!_tabSelected || _tabSelected())
		&& !_anchor.row;
	auto till = from;
	for (; till != ads.shown; ++till) {
		const auto widget = list[till].widget.get();
		const auto top = widget->y();
		if (top >= _visibleBottom) {
			break;
		} else if (reading
			&& top >= readingTop()
			&& top + widget->height() <= _visibleBottom) {
			const auto content = widget->rect().marginsRemoved(
				st::newsRowPadding);
			const auto global = QRect(
				widget->mapToGlobal(content.topLeft()),
				content.size());
			if (!_controller->widget()->contentOverlapped(global)
				&& (!_controller->isLayerShown()
					|| widget->visibleRegion().intersects(content))) {
				widget->markViewed();
			}
		}
	}
	const auto wasFrom = std::exchange(ads.visibleFrom, from);
	const auto wasTill = std::exchange(ads.visibleTill, till);
	for (auto i = wasFrom; i < std::min(wasTill, ads.shown); ++i) {
		if (i < from || i >= till) {
			list[i].widget->unloadHeavyPart();
		}
	}
}

void NewsList::checkAdsRefill(int reached) {
	if (_ads.empty()
		|| (_tabSelected && !_tabSelected())
		|| !isVisible()
		|| window()->isMinimized()) {
		return;
	}
	_adsReach = std::max(_adsReach, reached);
	if (_feed->adsLoading()) {
		return;
	}
	const auto reach = base::take(_adsReach);
	auto till = 0;
	for (auto &ads : _ads) {
		till += ads.rows;
		const auto above = (&ads != &_ads.back());
		const auto refill = (ads.lastSlot >= 0)
			&& (ads.shown == int(ads.list.size()))
			&& (reach > ads.lastRow)
			&& (!above || reach <= till)
			&& ((!above && !_feed->full()) || ads.lastRow < ads.postsEnd);
		if (!ads.finished && (ads.fresh() || refill)) {
			requestAds(ads);
			return;
		}
	}
}

std::optional<Api::Recommendation> NewsList::rowRecommendation(
		not_null<Ui::NewsRow*> row) const {
	const auto i = _rowRecommendations.find(row);
	if (i == end(_rowRecommendations)) {
		return std::nullopt;
	}
	return i->second;
}

Api::Recommendation NewsList::memberRecommendation(
		not_null<const HistoryItem*> item,
		const Api::Recommendation &row) const {
	const auto i = _itemRecommendations.find(item);
	return (i != end(_itemRecommendations) && i->second.id == row.id)
		? i->second
		: row;
}

Api::ReadMetricTag NewsList::readMetricTag(
		not_null<HistoryItem*> item) const {
	auto result = Api::ReadMetricTag{
		.recommendation = Api::Recommendation{
			.role = Api::RecommendationRole::Card,
		},
		.surface = ((_type == Api::NewsFeedType::Added)
			? Api::EventSurface::Added
			: _query.isEmpty()
			? Api::EventSurface::Feed
			: Api::EventSurface::Search),
	};
	const auto i = _byItem.find(item);
	if (i != end(_byItem)) {
		if (const auto recommendation = rowRecommendation(i->second)) {
			result.recommendation = memberRecommendation(
				item,
				*recommendation);
			result.recommendation->role = Api::RecommendationRole::Card;
		}
	}
	return result;
}

Api::ReadMetricTag NewsList::actionTag(not_null<HistoryItem*> item) const {
	auto result = readMetricTag(item);
	if (result.recommendation->id) {
		result.recommendation->role = Api::RecommendationRole::Preview;
	} else {
		result.recommendation = std::nullopt;
	}
	return result;
}

void NewsList::queueReadMetrics() {
	if (!_readMetrics || _readMetricsQueued) {
		return;
	}
	_readMetricsQueued = true;
	crl::on_main(this, [=] {
		_readMetricsQueued = false;
		updateReadMetrics();
	});
}

void NewsList::updateReadMetrics() {
	if (!_readMetrics) {
		return;
	} else if (!isVisible()) {
		_readMetrics->setScreenActive(false);
		return;
	}
	_readMetrics->setScreenActive(_controller->widget()->countingReads());
	confirmHidden(readingTop(), readingTop() + readingHeight());
	const auto top = readingTop(); // A collapse scrolls.
	const auto bottom = top + readingHeight();
	_readMetrics->startBatch(top, bottom);
	if (top < _visibleBottom) {
		for (auto i = findRow(top); i != end(_rows); ++i) {
			const auto row = i->get();
			if (row->top() >= bottom) {
				break;
			} else if (row->covered() || row->height() <= 0) {
				continue;
			}
			_readMetrics->push(row->openItem(), row->top(), row->height());
		}
	}
	_readMetrics->endBatch();
}

void NewsList::registerReadMetricsActivity() {
	if (_readMetrics) {
		_readMetrics->registerActivity();
	}
}

bool NewsList::ratesRows() const {
	return _controller
		&& (_type == Api::NewsFeedType::ForYou)
		&& _query.isEmpty();
}

void NewsList::rateInteresting(not_null<Ui::NewsRow*> row) {
	if (!ratesRows() || row->covered()) {
		return;
	}
	_session->api().feedEvents().add(
		RatingEvent(row, Api::FeedAction::LikePost));
	_controller->showToast(Ui::Toast::Config{
		.text = tr::lng_news_rated_interesting(tr::now, tr::marked),
		.icon = &st::toastCheckIcon,
	});
}

void NewsList::hideNotInteresting(not_null<Ui::NewsRow*> row) {
	if (!ratesRows() || row->covered()) {
		return;
	}
	const auto peer = row->history()->peer;
	auto &events = _session->api().feedEvents();
	const auto dislike = events.hold(RatingEvent(row, Api::FeedAction::HidePost));
	mutate([&] {
		auto card = base::make_unique_q<NewsHiddenCard>(this, peer);
		const auto raw = card.get();
		card->undoRequests(
		) | rpl::on_next([=] {
			undoNotInteresting(row);
		}, card->lifetime());
		card->confirmations(
		) | rpl::on_next([=](bool hideChannel) {
			_session->api().feedEvents().release(dislike);
			base::call_delayed(kCollapseDelay, raw, [=] {
				startCollapse(row);
			});
			if (hideChannel) {
				if (const auto channel = peer->asChannel()) {
					Api::SetNewsChannelHidden(
						_controller->uiShow(),
						channel,
						true);
				}
				removePeer(peer, row);
			}
		}, card->lifetime());
		card->events(
		) | rpl::filter([](not_null<QEvent*> e) {
			return (e->type() == QEvent::Enter);
		}) | rpl::on_next([=] {
			setSelected(nullptr);
		}, card->lifetime());
		_hidden.emplace(row, Hidden{
			.card = std::move(card),
			.dislike = dislike,
		});
		row->stopLastRipple();
		row->unloadHeavyPart();
		_heavyRows.remove(row);
		if (_selected == row) {
			setSelected(nullptr);
		}
		if (_pressed == row) {
			setPressed(nullptr);
		}
		if (_expanded && _anchor.row == row) {
			_anchor.shift = std::max(_anchor.shift, _topSkip);
		}
	});
	checkOffer();
}

void NewsList::undoNotInteresting(not_null<Ui::NewsRow*> row) {
	auto hidden = _hidden.take(row);
	if (!hidden) {
		return;
	}
	_session->api().feedEvents().drop(hidden->dislike);
	mutate([&] {
		hidden->card = nullptr;
		row->uncover();
	});
}

void NewsList::addDoNotTranslate(const QString &code) {
	const auto controller = _controller;
	const auto added = crl::guard(controller, [=] {
		ShowToastWithAction(
			controller->uiShow(),
			Ui::Toast::Config{
				.text = tr::lng_translate_dont_added(
					tr::now,
					lt_name,
					tr::bold(NewsLanguageName(code)),
					tr::marked),
				.duration = kDontTranslateToastDuration,
			},
			tr::lng_translate_settings(),
			crl::guard(controller, [=] {
				controller->showSettings(Settings::NewsId());
			}));
	});
	const auto failed = crl::guard(controller, [=] {
		controller->showToast(tr::lng_news_translate_offer_error(tr::now));
	});
	_session->api().newsSettings().addDoNotTranslate(
		code,
		added,
		failed);
}

void NewsList::startCollapse(not_null<Ui::NewsRow*> row) {
	const auto i = _hidden.find(row);
	if (i == end(_hidden) || i->second.collapse.animating()) {
		return;
	}
	const auto top = row->top();
	const auto bottom = top + row->height();
	// Not !isHidden(): Added and search results hide For You via an ancestor.
	if (!isVisible() || bottom <= _visibleTop || top >= _visibleBottom) {
		finishCollapse(row);
		return;
	}
	const auto step = [=] {
		const auto j = _hidden.find(row);
		if (j == end(_hidden)) {
			return;
		} else if (!isVisible() || !j->second.collapse.animating()) {
			finishCollapse(row);
		} else {
			mutate([] {});
		}
	};
	i->second.collapse.start(step, 1., 0., kCollapseDuration);
}

void NewsList::finishCollapse(not_null<Ui::NewsRow*> row) {
	mutate([&] {
		_hidden.remove(row);
		row->setCoverHeight(0);
		setUnseen(_unseen.current());
	});
}

// Sends the held Not interested of every card, as the list goes.
void NewsList::releaseDislikes() {
	auto &events = _session->api().feedEvents();
	for (const auto &[row, hidden] : _hidden) {
		events.release(hidden.dislike);
	}
}

// A card outside the visible range is confirmed (§5: its toast closed):
// its Not interested is sent and the card goes with its Undo. A hidden list
// (a search over it) keeps its cards: their dislikes are held on disk.
void NewsList::confirmHidden(int visibleTop, int visibleBottom) {
	auto &events = _session->api().feedEvents();
	auto confirmed = std::vector<not_null<Ui::NewsRow*>>();
	for (const auto &[row, hidden] : _hidden) {
		if (row->top() >= visibleBottom
			|| row->top() + row->height() <= visibleTop) {
			events.release(hidden.dislike);
			confirmed.push_back(row);
		}
	}
	if (!confirmed.empty()) {
		mutate([&] {
			for (const auto &row : confirmed) {
				finishCollapse(row);
			}
		});
	}
}

void NewsList::setupSwipe(not_null<Ui::ElasticScroll*> scroll) {
	Ui::Controls::SetupSwipeHandler({
		.widget = this,
		.scroll = scroll,
		.update = [=](Ui::Controls::SwipeContextData data) {
			updateSwipe(data);
		},
		.init = [=](Ui::Controls::SwipeHandlerInitData data) {
			return startSwipe(data.cursorPosition);
		},
	});
}

Ui::Controls::SwipeHandlerFinishData NewsList::startSwipe(QPoint position) {
	// WHY: the handler animates a released row back with the next gesture's
	// data, so a new row could inherit its frames until the shift is drained.
	const auto row = (ratesRows() && !_swipe.shift)
		? rowAt(position.y())
		: nullptr;
	if (!row) {
		return {};
	}
	_swipe = Swipe{ .row = row };
	const auto acceptedId = row->openItem()->fullId();
	return {
		.callback = [=] { finishSwipe(acceptedId); },
		.updateBeforeFinish = true,
	};
}

void NewsList::updateSwipe(const Ui::Controls::SwipeContextData &data) {
	if (!_swipe.side && data.exactTranslation) {
		_swipe.side = ((data.exactTranslation < 0) == data.inverted) ? -1 : 1;
	}
	const auto shift = 2. * std::abs(data.exactTranslation) * _swipe.side;
	if (_swipe.shift == shift) {
		return;
	}
	_swipe.shift = shift;
	repaintRow(_swipe.row);
}

void NewsList::finishSwipe(FullMsgId acceptedId) {
	const auto row = _swipe.row;
	if (!row || !_swipe.side || row->openItem()->fullId() != acceptedId) {
		return;
	} else if (_swipe.side < 0) {
		hideNotInteresting(row);
	} else {
		rateInteresting(row);
	}
}

void NewsList::paintSwipe(
		QPainter &p,
		not_null<const Ui::NewsRow*> row) const {
	const auto top = row->top();
	const auto height = row->height();
	const auto shift = _swipe.shift;
	const auto left = (shift < 0);
	const auto strip = left
		? QRectF(width() + shift, top, -shift, height)
		: QRectF(0, top, shift, height);
	const auto block = st::newsSwipeActionWidth;
	const auto from = _expanded ? std::max(top, readingTop()) : top;
	const auto till = _expanded
		? std::min(top + height, _visibleBottom)
		: (top + height);
	p.save();
	p.setClipRect(strip, Qt::IntersectClip);
	p.fillRect(
		strip,
		left ? st::newsSwipeNotInterestedBg : st::newsSwipeInterestingBg);
	DrawQuickAction(
		p,
		QRect(left ? (width() - block) : 0, from, block, till - from),
		left ? st::newsSwipeNotInterestedIcon : st::newsSwipeInterestingIcon,
		(left
			? tr::lng_news_rate_not_interested(tr::now)
			: tr::lng_news_rate_interesting(tr::now)));
	p.restore();
}

void NewsList::mutate(Fn<void()> mutation) {
	if (_mutating || !_controller) { // A closed list waits for attach().
		mutation();
		return;
	}
	if (!_anchor.row) {
		_anchor = findAnchor(_unseen.current() > 0);
	}
	_mutating = true;
	mutation();
	refreshEmpty();
	resizeToWidth(width());
	update();
	restoreAnchor();
	_mutating = false;
	if (_feed && _type == Api::NewsFeedType::Added) {
		// Recheck queued reads before a finishing request can send them.
		readSeen();
	}
	visibleAreaUpdated();
}

NewsList::Anchor NewsList::findAnchor(bool always) const {
	if (_rows.empty() || (_visibleTop <= 0 && !always)) {
		return {};
	}
	const auto i = findRow(readingTop());
	const auto past = (i == end(_rows));
	if (past && !always) {
		return {};
	}
	const auto row = past ? _rows.back().get() : i->get();
	return {
		.row = row,
		.shift = row->top() - _visibleTop,
		.past = past,
	};
}

void NewsList::moveAnchorFrom(Rows::const_iterator i) {
	if (_anchor.row != i->get()) {
		return;
	} else if (_parked) {
		const auto after = std::find_if(
			std::next(i),
			_rows.cend(),
			IsUncovered);
		const auto before = std::find_if(
			std::make_reverse_iterator(i),
			_rows.crend(),
			IsUncovered);
		_anchor.row = (after != _rows.cend())
			? after->get()
			: (before != _rows.crend())
			? before->get()
			: nullptr;
		return;
	}
	const auto next = std::next(i);
	if (next == _rows.cend()) {
		_anchor = Anchor();
		return;
	}
	const auto row = next->get();
	_anchor = { .row = row, .shift = row->top() - _visibleTop };
}

void NewsList::restoreAnchor() {
	const auto row = _anchor.row;
	if (!row) {
		return;
	}
	auto top = row->top() - _anchor.shift;
	if (_type == Api::NewsFeedType::ForYou
		&& _query.isEmpty()
		&& !_anchor.past
		&& (_parked || !row->covered())) {
		const auto last = row->top() + std::max(row->height() - 1, 0);
		top = std::min({
			top,
			last - _topSkip,
			height() - viewportHeight(),
		});
	}
	_scrollToRequests.fire_copy(top);
	_anchor = Anchor();
}

void NewsList::refreshEmpty() {
	const auto forYou = (_type == Api::NewsFeedType::ForYou);
	const auto empty = _rows.empty()
		&& !_block
		&& (forYou ? _receivedPage : (_feed && _feed->full()));
	if (!empty) {
		_empty.destroy();
		return;
	} else if (_empty) {
		return;
	} else if (!forYou) {
		auto added = object_ptr<SearchEmpty>(
			this,
			SearchEmptyIcon::NoResults,
			tr::lng_news_empty(tr::marked));
		const auto raw = added.data();
		raw->setMinimalHeight(st::recentPeersEmptyHeightMin);
		raw->move(0, _topSkip);
		raw->events(
		) | rpl::filter([](not_null<QEvent*> e) {
			return (e->type() == QEvent::Show);
		}) | rpl::on_next([=] {
			raw->animate();
		}, raw->lifetime());
		_empty = std::move(added);
		_empty->show();
		return;
	}
	_empty = object_ptr<Ui::FlatLabel>(
		this,
		(_query.isEmpty()
			? tr::lng_news_for_you_empty()
			: tr::lng_news_search_empty()),
		st::dialogsEmptyLabel);
	_empty->heightValue(
	) | rpl::on_next([=](int height) {
		_empty->move(
			st::dialogsEmptySkip,
			_topSkip + (st::dialogsEmptyHeight - height) / 2);
	}, _empty->lifetime());
	_empty->show();
}

void NewsList::visibleTopBottomUpdated(int visibleTop, int visibleBottom) {
	const auto scrolled = (_visibleTop != visibleTop)
		&& !_mutating
		&& !_anchor.row;
	const auto scroll = (scrolled && !_ads.empty())
		? dynamic_cast<Ui::ElasticScroll*>(parentWidget())
		: nullptr;
	const auto topMax = scroll ? scroll->scrollTopMax() : 0;
	const auto scrolledDown = scroll
		&& !_correctingScroll
		&& (std::min(visibleTop, topMax) > std::min(_visibleTop, topMax))
		&& (_visibleBottom > _visibleTop);
	_visibleTop = visibleTop;
	_visibleBottom = visibleBottom;
	if (scrolled) {
		registerReadMetricsActivity();
	}
	if (scrolled && !scrollSettling() && !_correctingScroll) {
		_autoLoad = true;
	}
	if (scrolledDown) {
		const auto reached = findRow(_visibleBottom - 1);
		checkAdsRefill(int(reached - begin(_rows)) + 1);
	}
	const auto respaceAds = ranges::any_of(_ads, [&](const Ads &ads) {
		return !ads.list.empty() && (ads.viewport != viewportHeight());
	});
	if (respaceAds
		|| (scrolled
			&& _bottomPadding > SavePadding(_save.current().has_value()))) {
		mutate([] {});
	} else {
		visibleAreaUpdated();
	}
}

bool NewsList::scrollSettling() const {
	if (_type != Api::NewsFeedType::ForYou) {
		return false;
	} else if (_trailingWheel) {
		return true;
	}
	using Movement = Ui::ElasticScroll::Movement;
	const auto scroll = dynamic_cast<Ui::ElasticScroll*>(parentWidget());
	const auto movement = scroll ? scroll->movement() : Movement::None;
	return (movement == Movement::Momentum)
		|| (movement == Movement::Returning);
}

void NewsList::visibleAreaUpdated() {
	if (_mutating || _anchor.row) {
		return;
	}
	refreshShownPeers();
	checkPreload();
	unloadDistantRows();
	checkActivation();
	if (underMouse()) {
		updateSelected(mapFromGlobal(QCursor::pos()));
	}
}

void NewsList::refreshShownPeers() {
	auto peers = base::flat_set<not_null<PeerData*>>();
	if (!_parked && _visibleBottom > _visibleTop) {
		for (auto i = findRow(_visibleTop); i != end(_rows); ++i) {
			const auto row = i->get();
			if (row->top() >= _visibleBottom) {
				break;
			}
			peers.emplace(row->history()->peer);
		}
	}
	_shownPeers = std::move(peers);
}

void NewsList::checkPreload() {
	const auto feed = _pendingFeed ? _pendingFeed.get() : _feed.get();
	if (_returned) {
		if (!_shown
			|| !isVisible()
			|| !_tabSelected()
			|| window()->isMinimized()
			|| !window()->isActiveWindow()
			|| readingHeight() <= 0) {
			return;
		}
		_returned = false;
		if (feed && feed->newDue() && hasPosts()) {
			_autoLoad = false;
			feed->requestNext(portionLimit(true), true);
			return;
		}
	}
	if (!_autoLoad || !feed || feed->full()) {
		return;
	} else if (feed->loading()) {
		_autoLoad = false;
		return;
	} else if (!_query.isEmpty()) {
		if (_visibleBottom >= height()) {
			_autoLoad = false;
			feed->requestNext();
		}
		return;
	} else if (readingHeight() <= 0
		|| (_tabSelected && !_tabSelected())
		|| (_issuedLimit > 0
			&& (!_shown || !isVisible() || window()->isMinimized()))) {
		return;
	}
	const auto ahead = HalfScreens(kLoadAheadHalfScreens, viewportHeight());
	if (_pendingFeed || rowsBottom() - _visibleBottom < ahead) {
		_issuedLimit = portionLimit();
		_autoLoad = false;
		feed->requestNext(_issuedLimit);
	}
}

int NewsList::portionLimit(bool first) const {
	if (_type == Api::NewsFeedType::Added) {
		// An Added row may hold a ten-message album, so ask for the maximum.
		return Api::kNewsFeedPerPageMax;
	}
	first = first || _rows.empty();
	auto measured = int64(0);
	if (!first
		&& _sampleUnits > 0
		&& _sampleRows > 0
		&& _sampleRows <= int(_rows.size())) {
		for (auto i = end(_rows) - _sampleRows; i != end(_rows); ++i) {
			measured += (*i)->height();
		}
	}
	const auto target = HalfScreens(kPortionHalfScreens, viewportHeight());
	const auto limit = first
		? DivideRoundUp(readingHeight() + target, MinRowHeight())
		: (measured > 0)
		? DivideRoundUp(int64(target) * _sampleUnits, measured)
		: int64(_issuedLimit);
	return int(std::clamp(limit, int64(1), int64(Api::kNewsFeedPerPageMax)));
}

int NewsList::rowsBottom() const {
	return _rows.empty()
		? 0
		: (_rows.back()->top() + _rows.back()->height());
}

void NewsList::unloadDistantRows() {
	const auto distance = kKeepMediaScreens * readingHeight();
	const auto from = _visibleTop - distance;
	const auto till = _visibleBottom + distance;
	for (auto i = begin(_heavyRows); i != end(_heavyRows);) {
		const auto row = *i;
		if (row->top() + row->height() > from && row->top() < till) {
			++i;
		} else {
			row->unloadHeavyPart();
			i = _heavyRows.erase(i);
		}
	}
}

void NewsList::checkUnseen() {
	if (!_shown
		|| !isVisible()
		|| !_tabSelected()
		|| window()->isMinimized()
		|| _anchor.row) {
		return;
	} else if (_visibleTop <= 0) {
		setUnseen(0);
		return;
	}
	const auto till = begin(_rows) + _unseen.current();
	for (auto i = findRow(readingTop()); i < till; ++i) {
		const auto row = i->get();
		if (row->top() + row->height() > _visibleBottom) {
			break;
		} else if (!row->covered() && row->top() >= readingTop()) {
			setUnseen(int(i - begin(_rows)));
			break;
		}
	}
}

void NewsList::setUnseen(int count) {
	for (; count > 0; --count) {
		const auto row = _rows[count - 1].get();
		if (!row->covered() || row->height() > 0) {
			break;
		}
	}
	_unseen = count;
}

bool NewsList::markingRead() const {
	return isVisible()
		&& (_visibleBottom > readingTop())
		&& _controller->widget()->markingAsRead()
		&& !_session->supportMode();
}

void NewsList::markSeen() {
	if (!markingRead()) {
		return;
	}
	for (auto i = findRow(readingTop()); i != end(_rows); ++i) {
		const auto row = i->get();
		if (row->top() + row->height() > _visibleBottom) {
			break;
		}
		for (const auto &item : row->items()) {
			if (IsReadPosition(item->position())) {
				_seenItems.emplace(item->fullId());
			}
		}
	}
}

void NewsList::readSeen() {
	for (const auto &row : _dirtyRows) {
		if (row->groupId()) {
			return;
		}
	}
	auto &mark = _session->api().newsReadMark();
	const auto till = mark.issuedTill();
	const auto covered = _feed->full()
		|| (_rawOldest && !Api::NewsFeedBefore(till, _rawOldest));
	if (!_receivedPage || !covered) {
		mark.dropPending();
		return;
	}
	auto barrier = Data::MessagePosition();
	const auto enumerate = [&](auto &&callback) {
		for (const auto &row : _rows) {
			for (const auto &item : row->items()) {
				const auto position = item->position();
				if (Api::NewsFeedBefore(till, position)
					&& IsReadPosition(position)
					&& (!barrier || Api::NewsFeedBefore(position, barrier))) {
					callback(position);
				}
			}
		}
	};
	enumerate([&](const Data::MessagePosition &position) {
		if (!_seenItems.contains(position.fullId)) {
			barrier = position;
		}
	});
	auto target = Data::MessagePosition();
	auto channels = base::flat_set<PeerId>();
	enumerate([&](const Data::MessagePosition &position) {
		if (Api::NewsFeedBefore(target, position)) {
			target = position;
		}
		channels.emplace(position.fullId.peer);
	});
	mark.read(target, channels);
}

void NewsList::dropPendingRead() {
	if (_feed && _type == Api::NewsFeedType::Added) {
		_session->api().newsReadMark().dropPending();
	}
}

void NewsList::scheduleTimeUpdate(TimeId now) {
	auto nearest = TimeId();
	for (auto i = findRow(_visibleTop); i != end(_rows); ++i) {
		const auto row = i->get();
		if (row->top() >= _visibleBottom) {
			break;
		} else if (row->covered()) {
			continue;
		}
		const auto changes = row->timeChanges(now);
		if (changes && (!nearest || changes < nearest)) {
			nearest = changes;
		}
	}
	if (nearest) {
		const auto delay = std::max(nearest - now, TimeId(1));
		_timeTimer.callOnce(delay * crl::time(1000));
	} else {
		_timeTimer.cancel();
	}
}

int NewsList::viewportHeight() const {
	const auto parent = parentWidget();
	return parent ? parent->height() : (_visibleBottom - _visibleTop);
}

int NewsList::readingTop() const {
	return std::min(_visibleTop + _topSkip, _visibleBottom);
}

int NewsList::readingHeight() const {
	return std::max(viewportHeight() - _topSkip, 0);
}

int NewsList::resizeGetHeight(int newWidth) {
	if (!_mutating && !_anchor.row && newWidth != width()) {
		_anchor = findAnchor();
	}
	auto top = _topSkip;
	auto walked = 0;
	auto posts = 0;
	const auto after = !offerBlock()
		? _blockAfter
		: (_offerRows > 0)
		? _rows[_offerRows - 1].get()
		: nullptr;
	const auto placeBlock = [&] {
		_block->resizeToWidth(newWidth);
		_block->moveToLeft(0, top, newWidth);
		top += _block->height();
	};
	auto adsTill = 0;
	for (auto &ads : _ads) {
		const auto from = adsTill;
		adsTill = (&ads == &_ads.back())
			? int(_rows.size())
			: (from + ads.rows);
		const auto none = rend(_rows) - from;
		const auto last = std::find_if(
			rend(_rows) - adsTill,
			none,
			[&](const auto &row) {
				return !row->covered() && !_hidden.contains(row.get());
			});
		const auto viewport = viewportHeight();
		if (ads.viewport != viewport || newWidth != width()) {
			for (auto &entry : ads.list) {
				entry.keptGap = std::nullopt;
			}
		}
		ads.shown = 0;
		ads.postsEnd = (last != none) ? int(rend(_rows) - last) : 0;
		ads.lastSlot = -1;
		ads.viewport = viewport;
	}
	const auto forYou = (_type == Api::NewsFeedType::ForYou);
	if (_block && !after && !forYou) {
		placeBlock();
	}
	auto current = _ads.empty() ? nullptr : _ads.data();
	adsTill = current ? current->rows : 0;
	top = placeAd(current, walked, posts, top, newWidth);
	if (_block && !after && forYou) {
		placeBlock();
	}
	for (const auto &row : _rows) {
		row->setTop(top);
		const auto hidden = _hidden.find(row.get());
		if (hidden != end(_hidden)) {
			const auto card = hidden->second.card.get();
			card->resizeToWidth(newWidth);
			const auto slot = anim::interpolate(
				0,
				card->height(),
				hidden->second.collapse.value(1.));
			card->setGeometryToLeft(0, top, newWidth, slot, newWidth);
			card->show();
			row->setCoverHeight(slot);
		}
		top += row->resizeGetHeight(newWidth, _expanded, _translator.get());
		++walked;
		if (!row->covered()) {
			++posts;
		}
		top = placeAd(current, walked, posts, top, newWidth);
		if (walked == adsTill) {
			++current;
			adsTill += current->rows;
			posts = 0;
			top = placeAd(current, walked, posts, top, newWidth);
		}
		if (_block && row.get() == after) {
			placeBlock();
		}
	}
	for (auto &ads : _ads) {
		finishAds(ads, top);
	}
	if (_block) {
		_block->setSeparator(top > _block->y() + _block->height());
	}
	if (_empty) {
		_bottomPadding = 0;
		if (!forYou) {
			_empty->resizeToWidth(newWidth);
			return _topSkip + _empty->height();
		}
		_empty->resizeToWidth(
			std::max(newWidth - 2 * st::dialogsEmptySkip, 0));
		return _topSkip + st::dialogsEmptyHeight;
	}
	const auto desiredTop = _anchor.row
		? (_anchor.row->top() - _anchor.shift)
		: _visibleTop;
	const auto needed = (desiredTop > 0)
		? std::max(desiredTop + viewportHeight() - top, 0)
		: 0;
	_bottomPadding = std::max(
		std::min(_bottomPadding, needed),
		SavePadding(_save.current().has_value()));
	return top + _bottomPadding;
}

void NewsList::resizeEvent(QResizeEvent *e) {
	if (!_mutating && _anchor.row) {
		restoreAnchor();
		visibleAreaUpdated();
	}
}

void NewsList::showEvent(QShowEvent *e) {
	_shown = true;
	for (const auto &row : _rows) {
		row->invalidateTime();
	}
	registerReadMetricsActivity();
	visibleAreaUpdated();
}

void NewsList::hideEvent(QHideEvent *e) {
	_shown = false;
	if (_readMetrics) {
		_readMetrics->setScreenActive(false);
	}
}

void NewsList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto clip = e->rect();
	const auto till = clip.y() + clip.height();
	const auto bottom = rowsBottom();
	if (till > bottom) {
		const auto from = std::max(clip.y(), bottom);
		p.fillRect(clip.x(), from, clip.width(), till - from, st::dialogsBg);
	}
	const auto reserved = std::min(_topSkip, bottom);
	if (clip.y() < reserved) {
		const auto area = QRect(0, 0, width(), reserved);
		p.fillRect(clip.intersected(area), st::dialogsBg);
	}
	const auto contentBottom = height() - _bottomPadding;
	auto context = Ui::NewsRowPaintContext{
		.lineCache = &_lineCache,
		.chatStyle = _controller->chatStyle(),
		.now = crl::now(),
		.unixtime = base::unixtime::now(),
		.width = width(),
		.paused = _controller->isGifPausedAtLeastFor(
			Window::GifPauseReason::Any),
	};
	for (auto i = findRow(clip.y()); i != end(_rows); ++i) {
		const auto row = i->get();
		const auto top = row->top();
		if (top >= till) {
			break;
		} else if (row->covered()) {
			continue;
		}
		context.selected = _menuRow
			? (row == _menuRow)
			: _pressed
			? (row == _pressed)
			: (row == _selected);
		context.separator = (top + row->height() < contentBottom);
		const auto shift = (row == _swipe.row) ? _swipe.shift : 0.;
		context.clip = QRectF(clip).translated(-shift, -top).toAlignedRect();
		p.translate(shift, top);
		row->paint(p, context);
		p.translate(-shift, -top);
		if (shift) {
			paintSwipe(p, row);
		}
		_heavyRows.emplace(row);
	}
	scheduleTimeUpdate(context.unixtime);
}

NewsList::Rows::const_iterator NewsList::findRow(int y) const {
	return ranges::upper_bound(_rows, y, ranges::less(), [](
			const std::unique_ptr<Ui::NewsRow> &row) {
		return row->top() + row->height();
	});
}

Ui::NewsRow *NewsList::rowAt(int y) const {
	if (y < 0) {
		return nullptr;
	}
	const auto i = findRow(y);
	return (i != end(_rows) && (*i)->top() <= y && !(*i)->covered())
		? i->get()
		: nullptr;
}

void NewsList::repaintRow(const Ui::NewsRow *row) {
	if (row) {
		update(0, row->top(), width(), row->height());
	}
}

void NewsList::updateSelected(QPoint local) {
	setSelected(rowAt(local.y()));
	setCursor(_selected ? style::cur_pointer : style::cur_default);
}

void NewsList::setSelected(Ui::NewsRow *row) {
	if (_selected == row) {
		return;
	}
	repaintRow(_selected);
	_selected = row;
	repaintRow(_selected);
}

void NewsList::setPressed(Ui::NewsRow *row) {
	if (_pressed == row) {
		return;
	} else if (_pressed) {
		_pressed->stopLastRipple();
	}
	_pressed = row;
}

void NewsList::mouseMoveEvent(QMouseEvent *e) {
	registerReadMetricsActivity();
	updateSelected(e->pos());
}

void NewsList::mousePressEvent(QMouseEvent *e) {
	registerReadMetricsActivity();
	if (e->button() != Qt::LeftButton) {
		return;
	}
	updateSelected(e->pos());
	setPressed(_selected);
	if (const auto row = _pressed) {
		row->addRipple(
			e->pos() - QPoint(0, row->top()),
			QSize(width(), row->height()),
			[=] { repaintRow(row); });
	}
}

void NewsList::mouseReleaseEvent(QMouseEvent *e) {
	registerReadMetricsActivity();
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pressed = _pressed;
	setPressed(nullptr);
	updateSelected(e->pos());
	if (!pressed || pressed != _selected) {
		return;
	}
	const auto point = e->pos() - QPoint(0, pressed->top());
	if (pressed->revealsAt(point, width())) {
		mutate([&] {
			pressed->reveal();
		});
	} else {
		open(pressed);
	}
}

void NewsList::mouseDoubleClickEvent(QMouseEvent *e) {
	// The first click has opened or revealed the post, the second does not.
	registerReadMetricsActivity();
}

void NewsList::contextMenuEvent(QContextMenuEvent *e) {
	_menu = nullptr;

	if (e->reason() == QContextMenuEvent::Mouse) {
		updateSelected(e->pos());
	}
	const auto row = _selected;
	if (!row || row->covered()) {
		return;
	}
	const auto item = row->openItem();
	const auto rates = ratesRows();
	const auto copies = HasPublicLink(item);
	const auto forwards = AllowsForward(item);
	const auto channel = (_type == Api::NewsFeedType::Added)
		? item->history()->peer->asBroadcast()
		: nullptr;
	const auto unsubscribes = (channel != nullptr);
	if (!rates && !copies && !forwards && !unsubscribes) {
		return;
	}
	if (const auto pressed = _pressed) {
		setPressed(nullptr);
		repaintRow(pressed);
	}
	_menuRow = row;
	repaintRow(row);

	_menu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	if (rates) {
		_menu->addAction(tr::lng_news_rate_interesting(tr::now), [=] {
			if (_menuRow) {
				rateInteresting(_menuRow);
			}
		}, &st::menuIconLike);
		_menu->addAction(tr::lng_news_rate_not_interested(tr::now), [=] {
			if (_menuRow) {
				hideNotInteresting(_menuRow);
			}
		}, &st::menuIconDislike);
		const auto translatedFrom = row->translatedFrom();
		if (translatedFrom || copies || forwards) {
			_menu->addSeparator(&st::expandedMenuSeparator);
		}
		if (translatedFrom) {
			const auto code = Api::NewsLanguageCode(translatedFrom);
			_menu->addAction(
				Ui::TranslateMenuDont(tr::now, translatedFrom),
				crl::guard(this, [=] { addDoNotTranslate(code); }),
				&st::menuIconBlock);
		}
	}
	const auto controller = _controller;
	const auto itemId = item->fullId();
	if (copies) {
		const auto copy = crl::guard(this, [=] {
			const auto item = controller->session().data().message(itemId);
			if (item && HasPublicLink(item)) {
				HistoryView::CopyPostLink(
					controller,
					itemId,
					HistoryView::Context::History);
			}
		});
		_menu->addAction(
			tr::lng_context_copy_link(tr::now),
			copy,
			&st::menuIconLink);
	}
	if (forwards) {
		const auto forward = crl::guard(this, [=] {
			const auto owner = &controller->session().data();
			const auto item = owner->message(itemId);
			if (item && AllowsForward(item)) {
				Window::ShowForwardMessagesBox(
					controller,
					owner->itemOrItsGroup(item));
			}
		});
		_menu->addAction(
			tr::lng_context_forward_msg(tr::now),
			forward,
			&st::menuIconForward);
	}
	if (unsubscribes) {
		if (copies || forwards) {
			_menu->addSeparator(&st::expandedMenuSeparator);
		}
		Ui::Menu::CreateAddActionCallback(_menu)({
			.text = tr::lng_news_unsubscribe(tr::now),
			.handler = crl::guard(this, [=] { confirmUnsubscribe(channel); }),
			.icon = &st::menuIconLeaveAttention,
			.isAttention = true,
		});
	}
	const auto updateAfterMenuDestroyed = [=] {
		repaintRow(base::take(_menuRow));
		const auto position = mapFromGlobal(QCursor::pos());
		if (rect().contains(position)) {
			updateSelected(position);
		}
	};
	QObject::connect(
		_menu.get(),
		&QObject::destroyed,
		crl::guard(&_menuGuard, updateAfterMenuDestroyed));
	_menu->popup(e->globalPos());
	e->accept();
}

void NewsList::enterEventHook(QEnterEvent *e) {
	updateSelected(mapFromGlobal(QCursor::pos()));
}

void NewsList::leaveEventHook(QEvent *e) {
	setSelected(nullptr);
	setCursor(style::cur_default);
}

void NewsList::open(not_null<Ui::NewsRow*> row) {
	const auto item = row->openItem();
	const auto peerId = item->history()->peer->id;
	const auto msgId = item->id;
	_session->api().feedEvents().add({
		.peer = item->history()->peer,
		.msgId = msgId,
		.action = Api::FeedAction::OpenPost,
		.tag = actionTag(item),
	});
	auto &visit = _session->api().newsVisit();
	if (const auto recommendation = rowRecommendation(row)) {
		auto opened = base::flat_map<FullMsgId, int>();
		for (const auto &member : row->items()) {
			opened.emplace(
				member->fullId(),
				memberRecommendation(member, *recommendation).rank);
		}
		visit.start(
			peerId,
			recommendation->id,
			memberRecommendation(item, *recommendation).rank,
			std::move(opened));
	} else {
		visit.channelEntered(item->history()->peer);
	}
	continueTranslation(row);
	auto params = Window::SectionShow(Window::SectionShow::Way::ClearStack);
	params.fromNews = true;
	_controller->showPeerHistory(peerId, params, msgId);
}

void NewsList::continueTranslation(not_null<Ui::NewsRow*> row) {
	const auto session = &_controller->session();
	const auto history = row->openItem()->history();
	const auto &settings = session->api().newsSettings().forYou();
	const auto to = (settings && Api::NewsTranslatesChannels(session))
		? Api::NewsLanguageId(settings->translateTo)
		: std::nullopt;
	if (!to) {
		history->finishNewsTranslation();
		return;
	}
	history->startNewsTranslation(
		*to,
		Api::NewsExcludedLanguages(*settings));
	for (const auto &item : row->items()) {
		if (item->isOnlyEmojiAndSpaces()) {
			continue;
		}
		auto known = _translator
			? _translator->lookup(item)
			: NewsTranslation();
		if (history->newsTranslateTo()) {
			const auto listed = (known.from || !_translator)
				? known.from
				: _translator->language(item);
			const auto from = listed
				? *listed
				: Platform::Language::Recognize(item->originalText().text);
			if (!history->offerNewsTranslation(from)) {
				continue;
			}
		}
		const auto shown = history->translatedTo();
		if (shown == *to && !known.text.empty() && !item->richPage()) {
			item->translationShowRequiresRequest(shown);
			item->translationDone(shown, std::move(known.text));
		}
		const auto stored = item->translation();
		if (shown && stored && stored->to == shown && !stored->text.empty()) {
			item->translationShowRequiresRequest(shown);
			session->data().requestItemTextRefresh(item);
		}
	}
}

void NewsList::confirmUnsubscribe(not_null<ChannelData*> channel) {
	const auto removed = crl::guard(this, [=] { removePeer(channel); });
	const auto show = _controller->uiShow();
	const auto failed = [=](const MTP::Error &error) {
		MTP::ShowErrorFallback(show, error);
	};
	const auto requestId = std::make_shared<mtpRequestId>(0);
	_controller->show(Ui::MakeConfirmBox({
		.text = tr::lng_news_unsubscribe_sure(
			tr::now,
			lt_channel,
			tr::bold(channel->name()),
			tr::marked),
		.confirmed = [=](Fn<void()> close) {
			const auto leave = [=] {
				channel->session().api().leaveChannel(
					channel,
					removed,
					failed);
			};
			if (channel->amCreator()) {
				Window::LeaveAsCreator(show, channel, requestId, leave);
			} else {
				leave();
			}
			close();
		},
		.confirmText = tr::lng_news_unsubscribe(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

} // namespace Dialogs
