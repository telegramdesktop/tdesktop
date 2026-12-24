/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_read_metrics.h"
#include "base/object_ptr.h"
#include "base/timer.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "data/data_messages.h"
#include "data/data_types.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

class HistoryItem;
class PeerData;

namespace Api {
enum class NewsFeedType : uchar;
class NewsFeed;
struct NewsFeedPage;
struct NewsForYouSettings;
} // namespace Api

namespace HistoryView {
class ReadMetricsTracker;
} // namespace HistoryView

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class ElasticScroll;
class PopupMenu;
} // namespace Ui

namespace Ui::Controls {
struct SwipeContextData;
struct SwipeHandlerFinishData;
} // namespace Ui::Controls

namespace Window {
class SessionController;
} // namespace Window

namespace Dialogs::Ui {
using namespace ::Ui;
class NewsRow;
} // namespace Dialogs::Ui

namespace Dialogs {

class NewsAd;
class NewsHiddenCard;
class NewsInterestsBlock;
class NewsSettingsBlock;
class NewsTranslationBlock;
class NewsTranslator;

class NewsList final : public Ui::RpWidget {
public:
	NewsList(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Api::NewsFeedType type,
		int topSkip);
	~NewsList();

	void start();
	void park();
	[[nodiscard]] bool attach(
		not_null<Window::SessionController*> controller);
	void search(const QString &query);
	void retryLoading();
	void checkActivation();
	void setExpanded(bool expanded);
	void save(Fn<Fn<void()>()> startVisit);

	[[nodiscard]] rpl::producer<int> scrollToRequests() const;
	[[nodiscard]] rpl::producer<bool> protectedShownValue() const;
	[[nodiscard]] rpl::producer<std::optional<int>> saveStateValue() const;

protected:
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;
	int resizeGetHeight(int newWidth) override;
	void resizeEvent(QResizeEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	friend class NewsSection;

	struct Ads;
	struct Anchor {
		Ui::NewsRow *row = nullptr;
		int shift = 0;
		bool past = false;
	};
	struct Hidden {
		base::unique_qptr<NewsHiddenCard> card;
		uint64 dislike = 0;
		Ui::Animations::Simple collapse;
	};
	struct Swipe {
		Ui::NewsRow *row = nullptr;
		float64 shift = 0.;
		int side = 0;
	};
	enum class InterestsState : uchar {
		None,
		Pending,
		Shown,
		Skipped,
	};
	using Rows = std::vector<std::unique_ptr<Ui::NewsRow>>;

	void setController(Window::SessionController *controller);
	[[nodiscard]] bool hasPosts() const;
	[[nodiscard]] bool worthKeeping() const;
	void removeForbidden();
	void installFeed(std::unique_ptr<Api::NewsFeed> feed);
	void reload();
	void applyReloaded(const Api::NewsFeedPage &page);
	void subscribeToUpdates();
	void setupTranslator();
	void queueTranslate();
	void translateSome();
	void applyPage(const Api::NewsFeedPage &page);
	void moveAbove(int added);
	void holdInterests();
	void decideInterests();
	void saveInterests(not_null<NewsInterestsBlock*> block);
	void interestsSaved();
	void saveTranslation(
		not_null<NewsTranslationBlock*> block,
		Fn<void()> visit);
	void setBlock(
		object_ptr<NewsSettingsBlock> block,
		rpl::producer<std::optional<int>> state);
	void removeBlock();
	void setSaveState(std::optional<int> state);
	void updateOffer(
		const std::optional<Api::NewsForYouSettings> &settings,
		bool answered);
	[[nodiscard]] NewsTranslationBlock *offerBlock() const;
	[[nodiscard]] bool offerAllowed() const;
	[[nodiscard]] bool collectingOffer() const;
	[[nodiscard]] QString offerTarget() const;
	[[nodiscard]] QString offerCode(
		not_null<HistoryItem*> item,
		const QString &target) const;
	[[nodiscard]] base::flat_map<QString, int> offerLanguages(
		const QString &target) const;
	void noteOffer(not_null<HistoryItem*> item, const QString &target);
	void recognizeOffer(not_null<HistoryItem*> item, const QString &target);
	[[nodiscard]] bool hasOfferItem(const QString &target);
	void startOffer();
	void checkOffer();
	void showOffer();
	void dismissOffer();
	void decideSources();
	void answerSources(bool include);
	void saveSources(
		std::optional<bool> excludeArchive,
		std::optional<base::flat_set<int>> filterIds,
		Fn<void()> visit);
	void checkSourcesShown();
	void markSourcesShown();
	Ui::NewsRow *addItem(not_null<HistoryItem*> item);
	bool addGroupMembers(
		not_null<Ui::NewsRow*> row,
		const HistoryItem *removed = nullptr);
	void addMember(
		not_null<Ui::NewsRow*> row,
		not_null<HistoryItem*> item);
	[[nodiscard]] not_null<Ui::NewsRow*> createRow(
		not_null<HistoryItem*> item);

	[[nodiscard]] bool admitLiveItem(not_null<HistoryItem*> item);
	void addLiveItem(not_null<HistoryItem*> item);
	void addLiveItems(const HistoryItemsList &items);
	void refreshItemId(not_null<HistoryItem*> item);
	void removeItem(not_null<const HistoryItem*> item);
	void scheduleRefresh(not_null<const HistoryItem*> item);
	void applyRefresh();
	void refreshPeer(not_null<PeerData*> peer);
	void removePeer(
		not_null<PeerData*> peer,
		Ui::NewsRow *keep = nullptr);
	void invalidateRows();
	void placeRow(not_null<Ui::NewsRow*> row);
	void removeRow(not_null<Ui::NewsRow*> row);
	void clearData();
	void resetData();

	void requestAds(Ads &ads);
	[[nodiscard]] int placeAd(
		Ads *ads,
		int row,
		int posts,
		int top,
		int newWidth);
	void finishAds(Ads &ads, int bottom);
	void removeAd(not_null<NewsAd*> ad);
	void queueAdsCheck();
	void checkVisibleAds(Ads &ads);
	void checkAdsRefill(int reached = 0);

	[[nodiscard]] std::optional<Api::Recommendation> rowRecommendation(
		not_null<Ui::NewsRow*> row) const;
	[[nodiscard]] Api::Recommendation memberRecommendation(
		not_null<const HistoryItem*> item,
		const Api::Recommendation &row) const;

	[[nodiscard]] Api::ReadMetricTag readMetricTag(
		not_null<HistoryItem*> item) const;
	[[nodiscard]] Api::ReadMetricTag actionTag(
		not_null<HistoryItem*> item) const;
	void queueReadMetrics();
	void updateReadMetrics();
	void registerReadMetricsActivity();

	[[nodiscard]] bool ratesRows() const;
	void rateInteresting(not_null<Ui::NewsRow*> row);
	void hideNotInteresting(not_null<Ui::NewsRow*> row);
	void undoNotInteresting(not_null<Ui::NewsRow*> row);
	void addDoNotTranslate(const QString &code);
	void startCollapse(not_null<Ui::NewsRow*> row);
	void finishCollapse(not_null<Ui::NewsRow*> row);
	void releaseDislikes();
	void confirmHidden(int visibleTop, int visibleBottom);

	void setupSwipe(not_null<Ui::ElasticScroll*> scroll);
	[[nodiscard]] Ui::Controls::SwipeHandlerFinishData startSwipe(
		QPoint position);
	void updateSwipe(const Ui::Controls::SwipeContextData &data);
	void finishSwipe(FullMsgId acceptedId);
	void paintSwipe(QPainter &p, not_null<const Ui::NewsRow*> row) const;

	void mutate(Fn<void()> mutation);
	[[nodiscard]] Anchor findAnchor(bool always = false) const;
	void moveAnchorFrom(Rows::const_iterator i);
	void restoreAnchor();
	void refreshEmpty();

	[[nodiscard]] bool scrollSettling() const;
	void visibleAreaUpdated();
	void refreshShownPeers();
	void checkPreload();
	[[nodiscard]] int portionLimit(bool first = false) const;
	[[nodiscard]] int rowsBottom() const;
	void unloadDistantRows();
	void checkUnseen();
	void setUnseen(int count);
	[[nodiscard]] bool markingRead() const;
	void markSeen();
	void readSeen();
	void dropPendingRead();
	void scheduleTimeUpdate(TimeId now);
	[[nodiscard]] int viewportHeight() const;
	[[nodiscard]] int readingTop() const;
	[[nodiscard]] int readingHeight() const;

	[[nodiscard]] Rows::const_iterator findRow(int y) const;
	[[nodiscard]] Ui::NewsRow *rowAt(int y) const;
	void repaintRow(const Ui::NewsRow *row);
	void updateSelected(QPoint local);
	void setSelected(Ui::NewsRow *row);
	void setPressed(Ui::NewsRow *row);
	void open(not_null<Ui::NewsRow*> row);
	void continueTranslation(not_null<Ui::NewsRow*> row);
	void confirmUnsubscribe(not_null<ChannelData*> channel);

	const not_null<Main::Session*> _session;
	Window::SessionController *_controller = nullptr;
	const Api::NewsFeedType _type;
	const int _topSkip = 0;
	std::unique_ptr<Api::NewsFeed> _feed;
	std::unique_ptr<Api::NewsFeed> _pendingFeed;
	std::vector<Ads> _ads;
	std::unique_ptr<NewsTranslator> _translator;
	QString _query;
	Fn<bool()> _tabSelected;
	Rows _rows;
	base::flat_map<not_null<Ui::NewsRow*>, Hidden> _hidden;
	base::flat_map<
		not_null<const HistoryItem*>,
		not_null<Ui::NewsRow*>> _byItem;
	base::flat_map<MessageGroupId, not_null<Ui::NewsRow*>> _byGroup;
	base::flat_map<
		not_null<const HistoryItem*>,
		Api::Recommendation> _itemRecommendations;
	base::flat_map<
		not_null<Ui::NewsRow*>,
		std::optional<Api::Recommendation>> _rowRecommendations;
	base::flat_set<not_null<Ui::NewsRow*>> _heavyRows;
	base::flat_set<not_null<Ui::NewsRow*>> _dirtyRows;
	base::flat_set<FullMsgId> _seenItems;
	std::vector<not_null<HistoryItem*>> _pendingLive;
	std::unique_ptr<HistoryView::ReadMetricsTracker> _readMetrics;
	Data::MessagePosition _rawOldest;
	Ui::NewsRow *_selected = nullptr;
	Ui::NewsRow *_pressed = nullptr;
	Ui::NewsRow *_menuRow = nullptr;
	Swipe _swipe;
	Ui::NewsRow *_blockAfter = nullptr;
	FullMsgId _offerItem;
	Anchor _anchor;
	object_ptr<Ui::RpWidget> _empty = { nullptr };
	object_ptr<NewsSettingsBlock> _block = { nullptr };
	base::unique_qptr<Ui::PopupMenu> _menu;
	base::has_weak_ptr _menuGuard;
	QImage _lineCache;
	base::Timer _timeTimer;
	rpl::event_stream<int> _scrollToRequests;
	rpl::variable<base::flat_set<not_null<PeerData*>>> _shownPeers;
	rpl::variable<std::optional<int>> _save;
	rpl::variable<int> _unseen = 0;
	std::optional<int> _sourcesQuestion;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	int _adsReach = 0;
	int _bottomPadding = 0;
	int _offerRows = 0;
	int _issuedLimit = 0;
	int _sampleUnits = 0;
	int _sampleRows = 0;
	InterestsState _interestsState = InterestsState::None;
	bool _expanded = false;
	bool _mutating = false;
	bool _autoLoad = true;
	bool _trailingWheel = false;
	bool _correctingScroll = false;
	bool _shown = false;
	bool _parked = false;
	bool _returned = false;
	bool _adsCheckQueued = false;
	bool _receivedPage = false;
	bool _readCheckQueued = false;
	bool _readMetricsQueued = false;
	bool _translateQueued = false;
	bool _interestsAnswered = false;
	bool _interestsFailed = false;
	bool _blockSaving = false;
	bool _sourcesPruned = false;
	bool _offerOff = false;
	bool _offerAnswered = false;
	bool _offerClosed = false;
	bool _offerChoosing = false;
	rpl::lifetime _dataLifetime;

};

} // namespace Dialogs
