/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "chat_helpers/compose/compose_show.h"
#include "dialogs/dialogs_key.h"
#include "mtproto/sender.h"
#include "settings/settings_type.h"
#include "window/window_adaptive.h"

#include <QtCore/QDate>
#include <QtCore/QPointer>

class PhotoData;
class MainWidget;
class MainWindow;

namespace Adaptive {
enum class WindowLayout;
} // namespace Adaptive

namespace Data {
struct StoriesContext;
struct DrawToReplyRequest;
struct ReportInput;
class SavedMessages;
enum class StorySourcesList : uchar;
} // namespace Data

namespace Dialogs {
struct SearchState;
} // namespace Dialogs

namespace ChatHelpers {
class TabbedSelector;
class EmojiInteractions;
struct FileChosen;
} // namespace ChatHelpers

namespace Main {
class Session;
} // namespace Main

namespace InlineBots {
class AttachWebView;
enum class PeerType : uint8;
using PeerTypes = base::flags<PeerType>;
} // namespace InlineBots

namespace Calls {
struct StartGroupCallArgs;
} // namespace Calls

namespace Passport {
struct FormRequest;
class FormController;
} // namespace Passport

namespace Ui {
class LayerWidget;
class ChatStyle;
enum class ChatSurface : uchar;
class ChatTheme;
struct ChatThemeKey;
struct ChatPaintContext;
struct ChatThemeBackground;
struct ChatThemeBackgroundData;
class MessageSendingAnimationController;
struct BoostCounters;
struct ChatPaintContextArgs;
struct PreparedList;
struct PreparedBundle;
} // namespace Ui

namespace Api {
struct SendOptions;
} // namespace Api

namespace Data {
struct CloudTheme;
enum class CloudThemeType;
class PhotoMedia;
class Thread;
class CommunityInfo;
class Forum;
class ForumTopic;
class SavedSublist;
class WallPaper;
} // namespace Data

namespace HistoryView {
class SubsectionTabs;
} // namespace HistoryView

namespace HistoryView::Reactions {
class CachedIconFactory;
} // namespace HistoryView::Reactions

namespace Settings {
class BuyStarsHandler;
struct HighlightArgs;
} // namespace Settings

namespace Window {

using GifPauseReason = ChatHelpers::PauseReason;
using GifPauseReasons = ChatHelpers::PauseReasons;

class SectionMemento;
class SectionWidget;
class Columns;
class Controller;
class FiltersMenu;
class ChatPreviewManager;
class ChatSwitchProcess;

struct PeerByLinkInfo;
struct SeparateId;

extern const char kOptionExternalMediaViewer[];

struct PeerThemeOverride {
	PeerData *peer = nullptr;
	std::shared_ptr<Ui::ChatTheme> theme;
	QString token;
};
bool operator==(const PeerThemeOverride &a, const PeerThemeOverride &b);
bool operator!=(const PeerThemeOverride &a, const PeerThemeOverride &b);

class DateClickHandler : public ClickHandler {
public:
	DateClickHandler(Dialogs::Key chat, QDate date);

	void setDate(QDate date);
	void onClick(ClickContext context) const override;

private:
	Dialogs::Key _chat;
	base::weak_ptr<Data::ForumTopic> _weak;
	QDate _date;

};

class ForumThreadClickHandler : public ClickHandler {
public:
	explicit ForumThreadClickHandler(not_null<HistoryItem*> item);

	void update(not_null<HistoryItem*> item);
	void onClick(ClickContext context) const override;

private:
	[[nodiscard]] base::weak_ptr<Data::Thread> resolveThread(
		not_null<HistoryItem*> item) const;

	base::weak_ptr<Data::Thread> _thread;

};

struct SectionShow {
	enum class Way {
		Forward,
		Backward,
		ClearStack,
	};

	struct OriginMessage {
		FullMsgId id;
	};
	using Origin = std::variant<v::null_t, OriginMessage>;

	SectionShow(
		Way way = Way::Forward,
		anim::type animated = anim::type::normal,
		anim::activation activation = anim::activation::normal)
	: way(way)
	, animated(animated)
	, activation(activation) {
	}
	SectionShow(
		anim::type animated,
		anim::activation activation = anim::activation::normal)
	: animated(animated)
	, activation(activation) {
	}

	[[nodiscard]] SectionShow withWay(Way newWay) const {
		return SectionShow(newWay, animated, activation);
	}
	[[nodiscard]] SectionShow withThirdColumn() const {
		auto copy = *this;
		copy.thirdColumn = true;
		return copy;
	}
	[[nodiscard]] SectionShow withChildColumn() const {
		auto copy = *this;
		copy.childColumn = true;
		return copy;
	}
	[[nodiscard]] SectionShow withStoryBoostsRequired() const {
		auto copy = *this;
		copy.storyBoostsRequired = true;
		return copy;
	}

	MessageHighlightId highlight;
	int highlightPartOffsetHint = 0;
	int highlightTodoItemId = 0;
	std::optional<TimeId> videoTimestamp;
	Way way = Way::Forward;
	anim::type animated = anim::type::normal;
	anim::activation activation = anim::activation::normal;
	bool thirdColumn = false;
	bool childColumn = false;
	bool forbidLayer = false;
	bool forceTopicsList = false;
	bool preferCurrentWindow = false;
	bool reapplyLocalDraft = false;
	bool dropSameFromStack = false;
	bool allowDuplicateInStack = false;
	bool slideFromBottom = false;
	bool silentMissingMessage = false;
	bool fromNews = false;
	bool storyBoostsRequired = false;
	Origin origin;

};

[[nodiscard]] MessageHighlightId SearchHighlightId(const QString &query);

class SessionController;

class SessionNavigation : public base::has_weak_ptr {
public:
	explicit SessionNavigation(not_null<Main::Session*> session);
	virtual ~SessionNavigation();

	[[nodiscard]] Main::Session &session() const;

	bool showFrozenError();

	virtual void showSection(
		std::shared_ptr<SectionMemento> memento,
		const SectionShow &params = SectionShow()) = 0;
	virtual void showBackFromStack(
		const SectionShow &params = SectionShow()) = 0;
	virtual not_null<SessionController*> parentController() = 0;

	void showPeerByLink(const PeerByLinkInfo &info);
	void showPeerByLink(not_null<PeerData*> peer);

	void showRepliesForMessage(
		not_null<History*> history,
		MsgId rootId,
		MsgId commentId = 0,
		const SectionShow &params = SectionShow());
	void showTopic(
		not_null<Data::ForumTopic*> topic,
		MsgId itemId = 0,
		const SectionShow &params = SectionShow());
	void showSublist(
		not_null<Data::SavedSublist*> sublist,
		MsgId itemId = 0,
		const SectionShow &params = SectionShow());
	void showSecretChat(
		not_null<History*> history,
		MsgId itemId = 0,
		const SectionShow &params = SectionShow());
	void showThread(
		not_null<Data::Thread*> thread,
		MsgId itemId = 0,
		const SectionShow &params = SectionShow());

	void showPeerInfo(
		PeerId peerId,
		const SectionShow &params = SectionShow());
	void showPeerInfo(
		not_null<PeerData*> peer,
		const SectionShow &params = SectionShow());
	void showPeerInfo(
		not_null<Data::Thread*> thread,
		const SectionShow &params = SectionShow());

	virtual void showPeerHistory(
		PeerId peerId,
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId msgId = ShowAtUnreadMsgId) = 0;
	void showPeerHistory(
		not_null<PeerData*> peer,
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId msgId = ShowAtUnreadMsgId);
	void showPeerHistory(
		not_null<History*> history,
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId msgId = ShowAtUnreadMsgId);

	void clearSectionStack(
			const SectionShow &params = SectionShow::Way::ClearStack) {
		showPeerHistory(
			PeerId(0),
			params,
			ShowAtUnreadMsgId);
	}

	void showByInitialId(
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId msgId = ShowAtUnreadMsgId);

	void showSettings(
		Settings::Type type,
		const SectionShow &params = SectionShow());
	void showSettings(const SectionShow &params = SectionShow());

	void showPollResults(
		not_null<PollData*> poll,
		FullMsgId contextId,
		const SectionShow &params = SectionShow());

	void searchInChat(Dialogs::Key inChat, PeerData *searchFrom = nullptr);
	void searchMessages(
		const QString &query,
		Dialogs::Key inChat,
		PeerData *searchFrom = nullptr);

	void resolveBoostState(
		not_null<ChannelData*> channel,
		int boostsToLift = 0);

	void resolveCollectible(
		PeerId ownerId,
		const QString &entity,
		Fn<void(QString)> fail = nullptr);
	void resolveConferenceCall(
		QString slug,
		FullMsgId contextId);
	void resolveConferenceCall(
		MsgId inviteMsgId,
		FullMsgId contextId);

	base::weak_ptr<Ui::Toast::Instance> showToast(
		Ui::Toast::Config &&config);
	base::weak_ptr<Ui::Toast::Instance> showToast(
		TextWithEntities &&text,
		crl::time duration = 0);
	base::weak_ptr<Ui::Toast::Instance> showToast(
		const QString &text,
		crl::time duration = 0);

	[[nodiscard]] virtual std::shared_ptr<ChatHelpers::Show> uiShow();

	bool forwardDroppedPost(
		not_null<Data::Thread*> thread,
		not_null<const QMimeData*> data);

protected:
	void fullInfoLoadedHook(not_null<PeerData*> peer);

private:
	void resolveContactToken(
		const QString &token,
		Fn<void(not_null<PeerData*>)> done);
	void cancelContactTokenResolve();
	void resolvePhone(
		const QString &phone,
		Fn<void(not_null<PeerData*>)> done);
	void resolveChatLink(
		const QString &slug,
		Fn<void(not_null<PeerData*> peer, TextWithEntities draft)> done);
	void resolveUsername(
		const QString &username,
		Fn<void(not_null<PeerData*>)> done,
		const QString &starref = QString());
	void resolveChannelById(
		ChannelId channelId,
		Fn<void(not_null<ChannelData*>)> done);
	void resolveConferenceCall(
		QString slug,
		MsgId inviteMsgId,
		FullMsgId contextId);

	void resolveDone(
		const MTPcontacts_ResolvedPeer &result,
		Fn<void(not_null<PeerData*>)> done);

	void showMessageByLinkResolved(
		not_null<HistoryItem*> item,
		const SectionShow &params);
	void showPeerByLinkResolved(
		not_null<PeerData*> peer,
		const PeerByLinkInfo &info);
	void loadAndShowBotTopic(
		not_null<History*> history,
		MsgId rootId,
		MsgId commentId,
		const SectionShow &params);
	void joinVoiceChatFromLink(
		not_null<PeerData*> peer,
		const PeerByLinkInfo &info);
	void openBotMenuApp(not_null<UserData*> bot);

	void applyBoost(
		not_null<ChannelData*> channel,
		Fn<void(Ui::BoostCounters)> done);
	void applyBoostsChecked(
		not_null<ChannelData*> channel,
		std::vector<int> slots,
		Fn<void(Ui::BoostCounters)> done);

	const not_null<Main::Session*> _session;

	MTP::Sender _api;

	mtpRequestId _resolveRequestId = 0;
	mtpRequestId _contactTokenRequestId = 0;
	QString _contactToken;
	Fn<void(not_null<PeerData*>)> _contactTokenDone;
	PeerData *_waitingDirectChannel = nullptr;
	UserData *_waitingBotMenuApp = nullptr;

	History *_showingRepliesHistory = nullptr;
	MsgId _showingRepliesRootId = 0;
	mtpRequestId _showingRepliesRequestId = 0;
	int _botTopicLoads = 0;

	ChannelData *_boostStateResolving = nullptr;
	int _boostsToLift = 0;

	QString _collectibleEntity;
	mtpRequestId _collectibleRequestId = 0;

	QString _conferenceCallSlug;
	MsgId _conferenceCallInviteMsgId;
	FullMsgId _conferenceCallResolveContextId;
	mtpRequestId _conferenceCallRequestId = 0;

};

class SessionController : public SessionNavigation {
public:
	SessionController(
		not_null<Main::Session*> session,
		not_null<Controller*> window);
	~SessionController();

	[[nodiscard]] Controller &window() const {
		return *_window;
	}
	[[nodiscard]] SeparateId windowId() const;
	[[nodiscard]] bool isPrimary() const;
	[[nodiscard]] not_null<::MainWindow*> widget() const;
	[[nodiscard]] rpl::producer<> imeCompositionStarts() const;
	[[nodiscard]] not_null<MainWidget*> content() const;
	[[nodiscard]] Adaptive &adaptive() const;
	[[nodiscard]] Columns &columns() const;
	[[nodiscard]] ChatHelpers::EmojiInteractions &emojiInteractions() const {
		return *_emojiInteractions;
	}

	void setConnectingBottomSkip(int skip);
	rpl::producer<int> connectingBottomSkipValue() const;

	using FileChosen = ChatHelpers::FileChosen;
	void stickerOrEmojiChosen(FileChosen chosen);
	[[nodiscard]] rpl::producer<FileChosen> stickerOrEmojiChosen() const;

	base::weak_qptr<Ui::BoxContent> show(
		object_ptr<Ui::BoxContent> content,
		Ui::LayerOptions options = Ui::LayerOption::KeepOther,
		anim::type animated = anim::type::normal);
	void hideLayer(anim::type animated = anim::type::normal);

	[[nodiscard]] auto sendingAnimation() const
	-> Ui::MessageSendingAnimationController &;
	[[nodiscard]] auto tabbedSelector() const
	-> not_null<ChatHelpers::TabbedSelector*>;
	void takeTabbedSelectorOwnershipFrom(not_null<QWidget*> parent);
	[[nodiscard]] bool hasTabbedSelectorOwnership() const;

	// This is needed for History TopBar updating when searchInChat
	// is changed in the Dialogs::Widget of the current window.
	rpl::producer<Dialogs::Key> searchInChatValue() const {
		return _searchInChat.value();
	}
	void setSearchInChat(Dialogs::Key value) {
		_searchInChat = value;
	}
	bool uniqueChatsInSearchResults(const Dialogs::SearchState &state) const;

	void openFolder(not_null<Data::Folder*> folder);
	void closeFolder();
	const rpl::variable<Data::Folder*> &openedFolder() const;

	void showForum(
		not_null<Data::Forum*> forum,
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId showAtMsgId = ShowAtUnreadMsgId);
	void closeForum();
	const rpl::variable<Data::Forum*> &shownForum() const;

	void openCommunity(not_null<Data::CommunityInfo*> info);
	void closeCommunity();
	const rpl::variable<Data::CommunityInfo*> &openedCommunity() const;

	void openNews();
	void closeNews();

	void setActiveChatEntry(Dialogs::RowDescriptor row);
	void setActiveChatEntry(Dialogs::Key key);
	Dialogs::RowDescriptor activeChatEntryCurrent() const;
	Dialogs::Key activeChatCurrent() const;
	rpl::producer<Dialogs::RowDescriptor> activeChatEntryChanges() const;
	rpl::producer<Dialogs::Key> activeChatChanges() const;
	rpl::producer<Dialogs::RowDescriptor> activeChatEntryValue() const;
	rpl::producer<Dialogs::Key> activeChatValue() const;
	bool jumpToChatListEntry(Dialogs::RowDescriptor row);

	void setDialogsEntryState(Dialogs::EntryState state);
	[[nodiscard]] Dialogs::EntryState dialogsEntryStateCurrent() const;
	bool switchInlineQuery(
		Dialogs::EntryState to,
		not_null<UserData*> bot,
		const QString &query);
	bool switchInlineQuery(
		not_null<Data::Thread*> thread,
		not_null<UserData*> bot,
		const QString &query);

	[[nodiscard]] Dialogs::RowDescriptor resolveChatNext(
		Dialogs::RowDescriptor from = {}) const;
	[[nodiscard]] Dialogs::RowDescriptor resolveChatPrevious(
		Dialogs::RowDescriptor from = {}) const;

	void showEditPeerBox(PeerData *peer);

	[[nodiscard]] rpl::lifetime pauseGifs(GifPauseReason reason);
	void setRoundPlayingGifsPaused(bool paused);
	rpl::producer<> gifPauseLevelChanged() const {
		return _gifPauseLevelChanged.events();
	}
	void notifyGifPauseLevelChanged() {
		_gifPauseLevelChanged.fire({});
	}
	bool isGifPausedAtLeastFor(GifPauseReason reason) const;
	void floatPlayerAreaUpdated();

	struct ColumnLayout {
		int bodyWidth = 0;
		int dialogsWidth = 0;
		int chatWidth = 0;
		int thirdWidth = 0;
		Adaptive::WindowLayout windowLayout = Adaptive::WindowLayout();
	};
	[[nodiscard]] ColumnLayout computeColumnLayout() const;
	int dialogsSmallColumnWidth() const;
	void updateColumnLayout() const;
	bool canShowThirdSection() const;
	bool canShowThirdSectionWithoutResize() const;
	bool takeThirdSectionFromLayer();
	void resizeForThirdSection();
	void closeThirdSection();

	void showPeer(not_null<PeerData*> peer, MsgId msgId = ShowAtUnreadMsgId);

	void startOrJoinGroupCall(not_null<PeerData*> peer);
	void startOrJoinGroupCall(
		not_null<PeerData*> peer,
		Calls::StartGroupCallArgs args);

	void showSection(
		std::shared_ptr<SectionMemento> memento,
		const SectionShow &params = SectionShow()) override;
	void showBackFromStack(
		const SectionShow &params = SectionShow()) override;

	using SessionNavigation::showPeerHistory;
	void showPeerHistory(
		PeerId peerId,
		const SectionShow &params = SectionShow::Way::ClearStack,
		MsgId msgId = ShowAtUnreadMsgId) override;

	void showMessage(
		not_null<const HistoryItem*> item,
		const SectionShow &params = SectionShow::Way::ClearStack);
	void cancelUploadLayer(not_null<HistoryItem*> item);

	void showLayer(
		std::unique_ptr<Ui::LayerWidget> &&layer,
		Ui::LayerOptions options,
		anim::type animated = anim::type::normal);

	void showSpecialLayer(
		object_ptr<Ui::LayerWidget> &&layer,
		anim::type animated = anim::type::normal);
	void hideSpecialLayer(
			anim::type animated = anim::type::normal) {
		showSpecialLayer(nullptr, animated);
	}
	void removeLayerBlackout();
	[[nodiscard]] bool isLayerShown() const;
	[[nodiscard]] rpl::producer<bool> boxShownValue() const;
	void registerActiveLayerSection(SectionWidget *section);
	void unregisterActiveLayerSection(SectionWidget *section);
	[[nodiscard]] SectionWidget *activeLayerSection() const;

	struct ShowCalendarDescriptor {
		Dialogs::Key chat;
		QDate date;
		bool mediaPhoto = false;
		bool mediaVideo = false;
		Fn<void(FullMsgId, Fn<void()>)> customJump;
	};
	void showCalendar(ShowCalendarDescriptor &&descriptor);

	void showAddContact();
	void showNewGroup();
	void showNewChannel();

	void showPassportForm(const Passport::FormRequest &request);
	void clearPassportForm();

	struct MessageContext {
		FullMsgId id;
		MsgId topicRootId;
		PeerId monoforumPeerId;
		bool showDrawButton = false;
	};
	void openPhoto(
		not_null<PhotoData*> photo,
		MessageContext message,
		const Data::StoriesContext *stories = nullptr);
	void openPhoto(not_null<PhotoData*> photo, not_null<PeerData*> peer);
	void openDocument(
		not_null<DocumentData*> document,
		bool showInMediaView,
		MessageContext message,
		const Data::StoriesContext *stories = nullptr,
		std::optional<TimeId> videoTimestampOverride = {},
		Fn<void()> opened = nullptr);
	bool openSharedStory(HistoryItem *item);
	bool openFakeItemStory(
		FullMsgId fakeItemId,
		const Data::StoriesContext *stories = nullptr);

	void showChooseReportMessages(
		not_null<PeerData*> peer,
		Data::ReportInput reportInput,
		Fn<void(std::vector<MsgId>)> done) const;
	void clearChooseReportMessages() const;

	void showInNewWindow(
		SeparateId id,
		MsgId msgId = ShowAtUnreadMsgId,
		const MessageHighlightId &highlight = {});

	void toggleChooseChatTheme(
		not_null<PeerData*> peer,
		std::optional<bool> show = std::nullopt);
	void finishChatThemeEdit(not_null<PeerData*> peer);

	[[nodiscard]] bool mainSectionShown() const {
		return _mainSectionShown.current();
	}
	[[nodiscard]] rpl::producer<bool> mainSectionShownChanges() const {
		return _mainSectionShown.changes();
	}
	void setMainSectionShown(bool value) {
		_mainSectionShown = value;
	}
	[[nodiscard]] rpl::producer<bool> mainWidgetShownValue() const {
		return _mainWidgetShown.value();
	}
	void setMainWidgetShownValue(rpl::producer<bool> shown) {
		_mainWidgetShown = std::move(shown);
	}

	[[nodiscard]] bool chatsForceDisplayWide() const {
		return _chatsForceDisplayWide.current();
	}
	[[nodiscard]] auto chatsForceDisplayWideChanges() const
	-> rpl::producer<bool> {
		return _chatsForceDisplayWide.changes();
	}
	void setChatsForceDisplayWide(bool value) {
		_chatsForceDisplayWide = value;
	}

	not_null<SessionController*> parentController() override {
		return this;
	}

	[[nodiscard]] int filtersWidth() const;
	[[nodiscard]] bool enoughSpaceForFilters() const;
	[[nodiscard]] rpl::producer<bool> enoughSpaceForFiltersValue() const;
	[[nodiscard]] rpl::producer<FilterId> activeChatsFilter() const;
	[[nodiscard]] FilterId activeChatsFilterCurrent() const;
	void setActiveChatsFilter(
		FilterId id,
		const SectionShow &params = SectionShow::Way::ClearStack);

	void toggleFiltersMenu(bool enabled);
	[[nodiscard]] rpl::producer<> filtersMenuChanged() const;

	[[nodiscard]] auto defaultChatTheme() const
	-> const std::shared_ptr<Ui::ChatTheme> & {
		return _defaultChatTheme;
	}
	[[nodiscard]] auto cachedChatThemeValue(
		const Data::CloudTheme &data,
		const Data::WallPaper &paper,
		Data::CloudThemeType type)
	-> rpl::producer<std::shared_ptr<Ui::ChatTheme>>;
	[[nodiscard]] bool chatThemeAlreadyCached(
		const Data::CloudTheme &data,
		const Data::WallPaper &paper,
		Data::CloudThemeType type);
	void setChatStyleTheme(
		const std::shared_ptr<Ui::ChatTheme> &theme,
		Ui::ChatSurface surface = {});
	[[nodiscard]] std::shared_ptr<Ui::ChatTheme> chatStyleTheme() const {
		return _chatStyleTheme.lock();
	}
	void clearCachedChatThemes();
	void pushLastUsedChatTheme(const std::shared_ptr<Ui::ChatTheme> &theme);
	[[nodiscard]] not_null<Ui::ChatTheme*> currentChatTheme() const;

	void overridePeerTheme(
		not_null<PeerData*> peer,
		std::shared_ptr<Ui::ChatTheme> theme,
		QString token);
	void clearPeerThemeOverride(not_null<PeerData*> peer);
	[[nodiscard]] auto peerThemeOverrideValue() const
		-> rpl::producer<PeerThemeOverride> {
		return _peerThemeOverride.value();
	}

	void openPeerStory(
		not_null<PeerData*> peer,
		StoryId storyId,
		Data::StoriesContext context,
		bool onlyLive = false);
	void openPeerStories(
		PeerId peerId,
		std::optional<Data::StorySourcesList> list = std::nullopt,
		bool onlyLive = false,
		bool afterReload = false);

	[[nodiscard]] Ui::ChatPaintContext preparePaintContext(
		Ui::ChatPaintContextArgs &&args,
		const Ui::ChatStyle *style = nullptr);
	[[nodiscard]] not_null<const Ui::ChatStyle*> chatStyle() const {
		return _chatStyle.get();
	}

	[[nodiscard]] QString authedName() const {
		return _authedName;
	}

	void setPremiumRef(const QString &ref);
	[[nodiscard]] QString premiumRef() const;

	bool showChatPreview(
		Dialogs::RowDescriptor row,
		Fn<void(bool shown)> callback = nullptr,
		QPointer<QWidget> parentOverride = nullptr,
		std::optional<QPoint> positionOverride = {});
	bool scheduleChatPreview(
		Dialogs::RowDescriptor row,
		Fn<void(bool shown)> callback = nullptr,
		QPointer<QWidget> parentOverride = nullptr,
		std::optional<QPoint> positionOverride = {});
	void cancelScheduledPreview();

	[[nodiscard]] bool contentOverlapped(QWidget *w, QPaintEvent *e) const;

	[[nodiscard]] std::shared_ptr<ChatHelpers::Show> uiShow() override;

	void saveSubsectionTabs(
		std::unique_ptr<HistoryView::SubsectionTabs> tabs);
	[[nodiscard]] auto restoreSubsectionTabsFor(
		not_null<Ui::RpWidget*> parent,
		not_null<Data::Thread*> thread)
		-> std::unique_ptr<HistoryView::SubsectionTabs>;
	void dropSubsectionTabs();

	void showStarsTopUp();
	void showStarGiftAuction(const QString &slug);
	void showStarGiftAuction(uint64 giftId);

	void showCloudPassword(const QString &highlightId = QString());

	void setHighlightControlId(const QString &id);
	[[nodiscard]] QString highlightControlId() const;
	[[nodiscard]] bool takeHighlightControlId(const QString &id);
	[[nodiscard]] bool takeStoryBoostsRequired();
	void checkHighlightControl(
		const QString &id,
		QWidget *widget,
		Settings::HighlightArgs &&args);
	void checkHighlightControl(const QString &id, QWidget *widget);

	[[nodiscard]] rpl::lifetime &lifetime() {
		return _lifetime;
	}

private:
	struct CachedThemeKey;
	struct CachedTheme;
	struct ChatEntryHistoryItem {
		Dialogs::RowDescriptor row;
		base::weak_ptr<Data::Thread> thread;
	};

	void init();
	void setupShortcuts();
	void setupScreenshotProtection();
	void checkOpenedFilter();
	void enableGifPauseReason(GifPauseReason reason);
	void disableGifPauseReason(GifPauseReason reason);
	void suggestArchiveAndMute();
	void activateFirstChatsFilter();
	void applyActiveChatsFilter(FilterId id);

	int minimalThreeColumnWidth() const;
	int countDialogsWidthFromRatio(int bodyWidth) const;
	int countThirdColumnWidthFromRatio(int bodyWidth) const;
	struct ShrinkResult {
		int dialogsWidth = 0;
		int thirdWidth = 0;
	};
	ShrinkResult shrinkDialogsAndThirdColumns(
		int dialogsWidth,
		int thirdWidth,
		int bodyWidth) const;

	void pushToChatEntryHistory(Dialogs::RowDescriptor row);
	bool chatEntryHistoryMove(int steps);
	void resetFakeUnreadWhileOpened();

	void checkInvitePeek();
	void setupPremiumToast();

	void pushDefaultChatBackground();
	void refreshDefaultChatBubbles();
	void cacheChatTheme(
		CachedThemeKey key,
		const Data::CloudTheme &data,
		const Data::WallPaper &paper,
		Data::CloudThemeType type);
	void cacheChatThemeDone(std::shared_ptr<Ui::ChatTheme> result);
	void updateCustomThemeBackground(CachedTheme &theme);
	[[nodiscard]] Ui::ChatThemeBackgroundData backgroundData(
		CachedTheme &theme,
		bool generateGradient = true) const;

	[[nodiscard]] bool skipNonPremiumLimitToast(bool download) const;
	void checkNonPremiumLimitToastDownload(DocumentId id);
	void checkNonPremiumLimitToastUpload(FullMsgId id);

	bool openFolderInDifferentWindow(not_null<Data::Folder*> folder);
	bool openCommunityInDifferentWindow(
		not_null<Data::CommunityInfo*> info);
	bool showForumInDifferentWindow(
		not_null<Data::Forum*> forum,
		const SectionShow &params,
		MsgId showAtMsgId);

	[[nodiscard]] bool openPhotoExternal(
		not_null<PhotoData*> photo,
		Data::FileOrigin origin,
		HistoryItem *item);
	void handleDrawToReplyRequest(Data::DrawToReplyRequest request);
	[[nodiscard]] Data::Thread *resolveDrawToReplyThread(
		const Data::DrawToReplyRequest &request) const;
	void showDrawToReplyFilesBox(
		not_null<Data::Thread*> thread,
		FullMsgId replyTo,
		Ui::PreparedList &&list);
	void sendDrawToReplyFiles(
		not_null<Data::Thread*> thread,
		FullMsgId replyTo,
		std::shared_ptr<Ui::PreparedBundle> bundle,
		Api::SendOptions options);

	const not_null<Controller*> _window;
	const std::unique_ptr<ChatHelpers::EmojiInteractions> _emojiInteractions;
	const std::unique_ptr<ChatPreviewManager> _chatPreviewManager;
	const bool _isPrimary = false;
	const bool _hasDialogs = false;

	mutable std::shared_ptr<ChatHelpers::Show> _cachedShow;

	QString _authedName;

	using SendingAnimation = Ui::MessageSendingAnimationController;
	const std::unique_ptr<SendingAnimation> _sendingAnimation;

	std::unique_ptr<Passport::FormController> _passportForm;
	rpl::variable<bool> _mainWidgetShown = false;
	std::unique_ptr<FiltersMenu> _filters;

	base::flat_map<GifPauseReason, int> _gifPauseCounts;
	GifPauseReasons _gifPauseReasons = 0;
	rpl::event_stream<> _gifPauseLevelChanged;
	rpl::lifetime _roundPlayingPause;

	// Depends on _gifPause*.
	const std::unique_ptr<ChatHelpers::TabbedSelector> _tabbedSelector;

	rpl::variable<Dialogs::Key> _searchInChat;
	rpl::variable<Dialogs::RowDescriptor> _activeChatEntry;
	rpl::lifetime _activeHistoryLifetime;
	rpl::variable<bool> _mainSectionShown = false;
	rpl::variable<bool> _chatsForceDisplayWide = false;
	std::deque<ChatEntryHistoryItem> _chatEntryHistory;
	int _chatEntryHistoryPosition = -1;
	bool _filtersActivated = false;
	bool _extendingForThirdSection = false;

	rpl::variable<Dialogs::EntryState> _dialogsEntryState;
	// A topic or sublist can be freed without a destroyed() event.
	base::weak_ptr<Data::Thread> _dialogsEntryThread;

	base::Timer _invitePeekTimer;

	rpl::variable<FilterId> _activeChatsFilter;

	rpl::variable<int> _connectingBottomSkip;

	rpl::event_stream<ChatHelpers::FileChosen> _stickerOrEmojiChosen;
	QPointer<SectionWidget> _activeLayerSection;
	bool _storyBoostsRequired = false;

	PeerData *_showEditPeer = nullptr;
	rpl::variable<Data::Folder*> _openedFolder;
	rpl::variable<Data::Forum*> _shownForum;
	rpl::lifetime _shownForumLifetime;
	rpl::variable<Data::CommunityInfo*> _openedCommunity;
	rpl::lifetime _openedCommunityLifetime;

	rpl::event_stream<> _filtersMenuChanged;

	const std::shared_ptr<Ui::ChatTheme> _defaultChatTheme;
	std::vector<QColor> _defaultChatThemeBubblesColors;
	base::flat_map<CachedThemeKey, CachedTheme> _customChatThemes;
	rpl::event_stream<std::shared_ptr<Ui::ChatTheme>> _cachedThemesStream;
	rpl::event_stream<> _giftSymbolLoaded;
	const std::unique_ptr<Ui::ChatStyle> _chatStyle;
	std::weak_ptr<Ui::ChatTheme> _chatStyleTheme;
	std::deque<std::shared_ptr<Ui::ChatTheme>> _lastUsedCustomChatThemes;
	rpl::variable<PeerThemeOverride> _peerThemeOverride;

	std::unique_ptr<ChatSwitchProcess> _chatSwitchProcess;

	DocumentId _pendingOpenDocumentId = 0;
	struct PendingOpenPhoto {
		PhotoData *data = nullptr;
		std::shared_ptr<Data::PhotoMedia> media;
		QString filepath;
	} _pendingOpenPhoto;

	base::has_weak_ptr _storyOpenGuard;

	QString _premiumRef;
	std::unique_ptr<HistoryView::SubsectionTabs> _savedSubsectionTabs;
	rpl::lifetime _savedSubsectionTabsLifetime;

	std::unique_ptr<Settings::BuyStarsHandler> _buyStars;
	rpl::lifetime _starGiftAuctionLifetime;
	rpl::lifetime _showCloudPasswordLifetime;

	rpl::lifetime _lifetime;

};

void ActivateWindow(not_null<SessionController*> controller);

[[nodiscard]] bool IsPaused(
	not_null<SessionController*> controller,
	GifPauseReason level);
[[nodiscard]] Fn<bool()> PausedIn(
	not_null<SessionController*> controller,
	GifPauseReason level);

bool CheckAndJumpToNearChatsFilter(
	not_null<SessionController*> controller,
	bool isNext,
	bool jump);

} // namespace Window
