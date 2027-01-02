/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_set.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "boxes/peer_list_box.h"
#include "mtproto/sender.h"

class QPainter;
class History;

namespace style {
struct PeerListItem;
} // namespace style

namespace Api {
struct MessageMoneyRestriction;
} // namespace Api

namespace Data {
class Thread;
class CommunityInfo;
class Forum;
class ForumTopic;
class SavedSublist;
class SavedMessages;
} // namespace Data

namespace Ui {
struct OutlineSegment;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

[[nodiscard]] QBrush PeerListStoriesGradient(const style::PeerList &st);

struct PeerListStoriesCounts {
	int count = 0;
	int unread = 0;
	bool videoStream = false;

	friend inline bool operator==(
		const PeerListStoriesCounts &a,
		const PeerListStoriesCounts &b) = default;
};
[[nodiscard]] std::vector<Ui::OutlineSegment> PeerListStoriesSegments(
	PeerListStoriesCounts counts,
	const QBrush &unreadBrush);

class PeerListRowWithLink : public PeerListRow {
public:
	using PeerListRow::PeerListRow;

	void setActionLink(const QString &action);

	void lazyInitialize(const style::PeerListItem &st) override;

protected:
	QSize rightActionSize() const override;
	QMargins rightActionMargins() const override;
	void rightActionPaint(
		QPainter &p,
		int x,
		int y,
		int outerWidth,
		bool selected,
		bool actionSelected) override;

private:
	void refreshActionLink();

	QString _action;
	int _actionWidth = 0;

};

class PeerListRowWithMenu : public PeerListRow {
public:
	PeerListRowWithMenu(not_null<PeerData*> peer, int itemHeight);
	~PeerListRowWithMenu();

	QSize rightActionSize() const override;
	QMargins rightActionMargins() const override;
	void rightActionPaint(
		QPainter &p,
		int x,
		int y,
		int outerWidth,
		bool selected,
		bool actionSelected) override;
	void rightActionAddRipple(
		QPoint point,
		Fn<void()> updateCallback) override;
	void rightActionStopLastRipple() override;

private:
	std::unique_ptr<Ui::RippleAnimation> _actionRipple;
	int _itemHeight = 0;

};

class PeerListGlobalSearchController : public PeerListSearchController {
public:
	explicit PeerListGlobalSearchController(not_null<Main::Session*> session);

	void searchQuery(const QString &query) override;
	bool isLoading() override;
	bool loadMoreRows() override {
		return false;
	}

private:
	bool searchInCache();
	void searchOnServer();
	void searchDone(const MTPcontacts_Found &result, mtpRequestId requestId);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	base::Timer _timer;
	QString _query;
	mtpRequestId _requestId = 0;
	std::map<QString, MTPcontacts_Found> _cache;
	std::map<mtpRequestId, QString> _queries;

};

struct RecipientMoneyRestrictionError {
	TextWithEntities text;
};

[[nodiscard]] RecipientMoneyRestrictionError WriteMoneyRestrictionError(
	not_null<UserData*> user);

struct RestrictionBadgeCache {
	int paletteVersion = 0;
	int stars = 0;
	QImage badge;
};
void PaintRestrictionBadge(
	QPainter &p,
	not_null<const style::PeerListItem*> st,
	int stars,
	RestrictionBadgeCache &cache,
	int x,
	int y,
	int outerWidth,
	int size);

class RecipientRow : public PeerListRow {
public:
	explicit RecipientRow(
		not_null<PeerData*> peer,
		const style::PeerListItem *maybeLockedSt = nullptr,
		History *maybeHistory = nullptr);

	bool refreshLock(not_null<const style::PeerListItem*> maybeLockedSt);

	[[nodiscard]] static bool ShowLockedError(
		not_null<PeerListController*> controller,
		not_null<PeerListRow*> row,
		Fn<RecipientMoneyRestrictionError(not_null<UserData*>)> error);

	[[nodiscard]] History *maybeHistory() const {
		return _maybeHistory;
	}
	void paintUserpicOverlay(
		QPainter &p,
		const style::PeerListItem &st,
		int x,
		int y,
		int outerWidth) override;

	void preloadUserpic() override;

	[[nodiscard]] Api::MessageMoneyRestriction restriction() const;
	void setRestriction(Api::MessageMoneyRestriction restriction);

private:
	struct Restriction;

	History *_maybeHistory = nullptr;
	const style::PeerListItem *_maybeLockedSt = nullptr;
	std::shared_ptr<Restriction> _restriction;

};

void TrackMessageMoneyRestrictionsChanges(
	not_null<PeerListController*> controller,
	rpl::lifetime &lifetime);

class ChatsListBoxController : public PeerListController {
public:
	class Row : public RecipientRow {
	public:
		Row(
			not_null<History*> history,
			const style::PeerListItem *maybeLockedSt = nullptr);

		[[nodiscard]] not_null<History*> history() const {
			return maybeHistory();
		}

	};

	ChatsListBoxController(not_null<Main::Session*> session);
	ChatsListBoxController(
		std::unique_ptr<PeerListSearchController> searchController);

	void prepare() override final;
	std::unique_ptr<PeerListRow> createSearchRow(
		not_null<PeerData*> peer) override final;

protected:
	virtual std::unique_ptr<Row> createRow(not_null<History*> history) = 0;
	virtual void prepareViewHook() = 0;
	virtual void updateRowHook(not_null<Row*> row) {
	}
	virtual QString emptyBoxText() const;

private:
	void rebuildRows();
	void checkForEmptyRows();
	bool appendRow(not_null<History*> history);

};

class PeerListStories final {
public:
	PeerListStories(
		not_null<PeerListController*> controller,
		not_null<Main::Session*> session);

	void prepare(not_null<PeerListDelegate*> delegate);

	void process(not_null<PeerListRow*> row);
	bool handleClick(not_null<PeerData*> peer);

private:
	using Counts = PeerListStoriesCounts;

	void updateColors();
	void updateFor(uint64 id, Counts counts);
	void applyForRow(
		not_null<PeerListRow*> row,
		Counts counts,
		bool force = false);

	const not_null<PeerListController*> _controller;
	const not_null<Main::Session*> _session;
	PeerListDelegate *_delegate = nullptr;

	QBrush _unreadBrush;
	base::flat_map<uint64, Counts> _counts;
	rpl::lifetime _lifetime;

};

class ContactsBoxController : public PeerListController {
public:
	explicit ContactsBoxController(not_null<Main::Session*> session);
	ContactsBoxController(
		not_null<Main::Session*> session,
		std::unique_ptr<PeerListSearchController> searchController);

	[[nodiscard]] Main::Session &session() const override;
	void prepare() override final;
	[[nodiscard]] std::unique_ptr<PeerListRow> createSearchRow(
		not_null<PeerData*> peer) override final;
	void rowClicked(not_null<PeerListRow*> row) override;
	bool trackSelectedList() override {
		return !_stories;
	}

	[[nodiscard]] QString accessibilityName() const override;

	enum class SortMode {
		Alphabet,
		Online,
	};
	void setSortMode(SortMode mode);
	void setSectionHeadersShown(bool shown);
	void setStoriesShown(bool shown);

protected:
	virtual std::unique_ptr<PeerListRow> createRow(not_null<UserData*> user);
	virtual void prepareViewHook() {
	}
	virtual void updateRowHook(not_null<PeerListRow*> row) {
	}

	void refreshContactRows();
	bool appendRow(not_null<UserData*> user);

private:
	void rebuildRows();
	void sort();
	void sortByOnline();
	void applySectionHeaders();
	void checkForEmptyRows();

	const not_null<Main::Session*> _session;
	SortMode _sortMode = SortMode::Alphabet;
	bool _sectionHeadersShown = false;
	base::Timer _sortByOnlineTimer;
	rpl::lifetime _sortByOnlineLifetime;

	std::unique_ptr<PeerListStories> _stories;

};

struct ChooseRecipientArgs {
	not_null<Main::Session*> session;
	FnMut<void(not_null<Data::Thread*>)> callback;
	Fn<bool(not_null<Data::Thread*>)> filter;

	using MoneyRestrictionError = RecipientMoneyRestrictionError;
	Fn<MoneyRestrictionError(not_null<UserData*>)> moneyRestrictionError;
	Fn<bool(not_null<PeerData*>)> secretChatFilter;
};

class ChooseRecipientBoxController
	: public ChatsListBoxController
	, public base::has_weak_ptr {
public:
	ChooseRecipientBoxController(
		not_null<Main::Session*> session,
		FnMut<void(not_null<Data::Thread*>)> callback,
		Fn<bool(not_null<Data::Thread*>)> filter = nullptr);
	explicit ChooseRecipientBoxController(ChooseRecipientArgs &&args);

	Main::Session &session() const override;
	void rowClicked(not_null<PeerListRow*> row) override;

	QString savedMessagesChatStatus() const override;

	[[nodiscard]] QString accessibilityName() const override;

protected:
	void prepareViewHook() override;
	std::unique_ptr<Row> createRow(not_null<History*> history) override;

	bool showLockedError(not_null<PeerListRow*> row);

private:
	const not_null<Main::Session*> _session;
	FnMut<void(not_null<Data::Thread*>)> _callback;
	Fn<bool(not_null<Data::Thread*>)> _filter;
	Fn<RecipientMoneyRestrictionError(
		not_null<UserData*>)> _moneyRestrictionError;
	Fn<bool(not_null<PeerData*>)> _secretChatFilter;

};

class ChooseTopicSearchController
	: public PeerListSearchController
	, public base::has_weak_ptr {
public:
	explicit ChooseTopicSearchController(not_null<Data::Forum*> forum);

	void searchQuery(const QString &query) override;
	bool isLoading() override;
	bool loadMoreRows() override;

private:
	void searchOnServer();
	void searchDone(const MTPcontacts_Found &result, mtpRequestId requestId);

	const not_null<Data::Forum*> _forum;
	MTP::Sender _api;
	base::Timer _timer;
	QString _query;
	mtpRequestId _requestId = 0;
	TimeId _offsetDate = 0;
	MsgId _offsetId = 0;
	MsgId _offsetTopicId = 0;
	bool _allLoaded = false;

};

class ChooseTopicBoxController final
	: public PeerListController
	, public base::has_weak_ptr {
public:
	ChooseTopicBoxController(
		not_null<Data::Forum*> forum,
		FnMut<void(not_null<Data::Thread*>)> callback,
		Fn<bool(not_null<Data::Thread*>)> filter = nullptr);

	Main::Session &session() const override;
	void rowClicked(not_null<PeerListRow*> row) override;

	void prepare() override;
	void loadMoreRows() override;
	std::unique_ptr<PeerListRow> createSearchRow(PeerListRowId id) override;

	[[nodiscard]] QString accessibilityName() const override;

	[[nodiscard]] static std::unique_ptr<PeerListRow> MakeRow(
		not_null<Data::ForumTopic*> topic);

private:
	class Row final : public PeerListRow {
	public:
		explicit Row(not_null<Data::ForumTopic*> topic);

		[[nodiscard]] not_null<Data::ForumTopic*> topic() const {
			return _topic;
		}

		QString generateName() override;
		QString generateShortName() override;
		PaintRoundImageCallback generatePaintUserpicCallback(
			bool forceRound) override;

		auto generateNameFirstLetters() const
			-> const base::flat_set<QChar> & override;
		auto generateNameWords() const
			-> const base::flat_set<QString> & override;

	private:
		const not_null<Data::ForumTopic*> _topic;

	};

	class AllMessagesRow final : public PeerListRow {
	public:
		explicit AllMessagesRow(bool userCreatesTopics);

		QString generateName() override;
		QString generateShortName() override;
		PaintRoundImageCallback generatePaintUserpicCallback(
			bool forceRound) override;

		auto generateNameFirstLetters() const
			-> const base::flat_set<QChar> & override;
		auto generateNameWords() const
			-> const base::flat_set<QString> & override;

	private:
		[[nodiscard]] QString name() const;

		base::flat_set<QChar> _nameFirstLetters;
		base::flat_set<QString> _nameWords;
		bool _userCreatesTopics = false;

	};

	void refreshRows(bool initial = false);
	[[nodiscard]] std::unique_ptr<Row> createRow(
		not_null<Data::ForumTopic*> topic);

	const not_null<Data::Forum*> _forum;
	FnMut<void(not_null<Data::Thread*>)> _callback;
	Fn<bool(not_null<Data::Thread*>)> _filter;

};

class ChooseSublistBoxController final
	: public PeerListController
	, public base::has_weak_ptr {
public:
	ChooseSublistBoxController(
		not_null<Data::SavedMessages*> monoforum,
		FnMut<void(not_null<Data::SavedSublist*>)> callback,
		Fn<bool(not_null<Data::SavedSublist*>)> filter = nullptr);

	Main::Session &session() const override;
	void rowClicked(not_null<PeerListRow*> row) override;

	void prepare() override;
	void loadMoreRows() override;
	std::unique_ptr<PeerListRow> createSearchRow(PeerListRowId id) override;

	[[nodiscard]] QString accessibilityName() const override;

private:
	void refreshRows(bool initial = false);
	[[nodiscard]] std::unique_ptr<PeerListRow> createRow(
		not_null<Data::SavedSublist*> sublist);

	const not_null<Data::SavedMessages*> _monoforum;
	FnMut<void(not_null<Data::SavedSublist*>)> _callback;
	Fn<bool(not_null<Data::SavedSublist*>)> _filter;

};

[[nodiscard]] Data::CommunityInfo *JoinedCommunityChats(
	not_null<PeerData*> peer);

class ChooseCommunityChatBoxController final
	: public PeerListController
	, public base::has_weak_ptr {
public:
	ChooseCommunityChatBoxController(
		not_null<Data::CommunityInfo*> community,
		FnMut<void(not_null<Data::Thread*>)> callback,
		Fn<bool(not_null<Data::Thread*>)> filter = nullptr);

	Main::Session &session() const override;
	void rowClicked(not_null<PeerListRow*> row) override;

	void prepare() override;
	std::unique_ptr<PeerListRow> createSearchRow(PeerListRowId id) override;

private:
	void refreshRows(bool initial = false);
	[[nodiscard]] std::unique_ptr<PeerListRow> createRow(
		not_null<History*> history);

	const not_null<Data::CommunityInfo*> _community;
	FnMut<void(not_null<Data::Thread*>)> _callback;
	Fn<bool(not_null<Data::Thread*>)> _filter;

};
