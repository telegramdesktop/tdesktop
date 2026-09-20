/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "chat_helpers/field_characters_count_manager.h"
#include "chat_helpers/rich_paste_toast.h"
#include "data/data_report.h"
#include "history/view/controls/history_view_bot_menu_button.h"
#include "history/view/controls/history_view_compose_media_edit_manager.h"
#include "history/view/history_view_corner_buttons.h"
#include "history/history.h"
#include "history/history_drag_area.h"
#include "history/history_item_helpers.h"
#include "history/history_view_highlight_manager.h"
#include "history/history_view_top_toast.h"
#include "mtproto/sender.h"
#include "tgw/tgw_scroll.h"
#include "ui/effects/message_sending_history.h"
#include "ui/widgets/fields/input_field.h"
#include "window/section_widget.h"
#include "window/window_session_controller.h"

class QPainter;

enum class SendMediaType;
class MessageLinksParser;
struct InlineBotQuery;
class SendFilesBox;

namespace MTP {
class Error;
} // namespace MTP

namespace Data {
class ForumTopic;
class PhotoMedia;
struct DrawToReplyRequest;
struct SendError;
struct ComposeStash;
struct LocalDraftAddition;
} // namespace Data

namespace SendMenu {
struct Action;
struct Details;
} // namespace SendMenu

namespace Api {
struct MessageToSend;
struct SendOptions;
struct SendAction;
} // namespace Api

namespace InlineBots {
namespace Layout {
class Widget;
} // namespace Layout
struct ResultSelected;
} // namespace InlineBots

namespace Iv {
struct RichPage;
} // namespace Iv

namespace Support {
class Autocomplete;
struct Contact;
} // namespace Support

namespace Ui {
class InnerDropdown;
class DropdownMenu;
class PlainShadow;
class IconButton;
class EmojiButton;
class RpWidget;
class SendButton;
class SilentToggle;
class FlatButton;
class RoundButton;
class PinnedBar;
class GroupCallBar;
class RequestsBar;
struct PreparedList;
struct PreparedBundle;
class SendFilesWay;
class SendAsButton;
class SpoilerAnimation;
class ChooseThemeController;
class ElasticScroll;
struct ChatPaintHighlight;
class ChatStyle;
struct MessageSendingReveal;
template <typename Widget>
class SlideWrap;
} // namespace Ui

namespace Ui::Emoji {
class SuggestionsController;
} // namespace Ui::Emoji

namespace Webrtc {
enum class RecordAvailability : uchar;
} // namespace Webrtc

namespace ChatHelpers {
class TabbedPanel;
class TabbedSelector;
class FieldAutocomplete;
struct FileChosen;
} // namespace ChatHelpers

namespace HistoryView {
class StickerToast;
class PaidReactionToast;
class SelfForwardsTagger;
class TopBarWidget;
class PaysStatus;
class ContactStatus;
class BusinessBotStatus;
class ChannelBarButton;
class Element;
class PinnedTracker;
class TranslateBar;
class ComposeSearch;
class SubsectionTabs;
class PullToNextChannel;
struct SelectedQuote;
class SuggestOptionsBar;
enum class SuggestMode;
} // namespace HistoryView

namespace HistoryView::Controls {
class RecordLock;
class VoiceRecordBar;
class ForwardPanel;
class TTLButton;
class WebpageProcessor;
class CharactersLimitLabel;
class PhotoEditSpoilerManager;
class ComposeAiButton;
class ComposeAiRewrite;
class ComposeTooltipManager;
class RichDraftPreview;
class StashManager;
class StashHintManager;
using AiTooltipManager = ComposeTooltipManager;
struct VoiceToSend;
} // namespace HistoryView::Controls

class BotKeyboard;
class HistoryInner;

class HistoryWidget final
	: public Window::AbstractSectionWidget
	, private HistoryView::CornerButtonsDelegate {
public:
	using FieldHistoryAction = Ui::InputField::HistoryAction;
	using RecordLock = HistoryView::Controls::RecordLock;
	using VoiceRecordBar = HistoryView::Controls::VoiceRecordBar;
	using ForwardPanel = HistoryView::Controls::ForwardPanel;

	HistoryWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	void historyLoaded();

	[[nodiscard]] bool preventsClose(Fn<void()> &&continueCallback) const;

	// When resizing the widget with top edge moved up or down and we
	// want to add this top movement to the scroll position, so inner
	// content will not move.
	void setGeometryWithTopMoved(const QRect &newGeometry, int topDelta);

	void windowShown();
	[[nodiscard]] bool markingMessagesRead() const;
	[[nodiscard]] bool markingContentsRead() const;
	[[nodiscard]] bool countingReads() const;
	bool skipItemRepaint();
	void checkActivation();

	void leaveToChildEvent(QEvent *e, QWidget *child) override;

	bool isItemCompletelyHidden(HistoryItem *item) const;
	void updateTopBarSelection(bool keepFocus = false);
	void updateTopBarChooseForReport();
	bool handleDrawToReplyRequest(Data::DrawToReplyRequest request);

	void loadMessages();
	void loadMessagesDown();
	void firstLoadMessages();

	// Whether the top / bottom edge is a genuine boundary (nothing more to
	// load there). Mirrors the early-return conditions in loadMessages() /
	// loadMessagesDown(); used to disable overscroll bounce on an edge that
	// can still page in content.
	[[nodiscard]] bool historyLoadedAtTop() const;
	[[nodiscard]] bool historyLoadedAtBottom() const;
	void delayedShowAt(MsgId showAtMsgId, const Window::SectionShow &params);

	bool updateReplaceMediaButton();
	void startMediaReplace();
	void updateFieldPlaceholder();

	bool confirmSendingFiles(const QStringList &files);
	bool confirmSendingFiles(not_null<const QMimeData*> data);

	void updateControlsVisibility();
	void updateControlsGeometry();

	History *history() const;
	PeerData *peer() const;
	void setMsgId(MsgId showAtMsgId, const Window::SectionShow &params = {});
	MsgId msgId() const;

	bool hasTopBarShadow() const {
		return peer() != nullptr;
	}
	void showAnimated(
		Window::SlideDirection direction,
		const Window::SectionSlideParams &params);
	void showFast();
	void finishAnimating();

	void doneShow();

	QPoint clampMousePosition(QPoint point);

	bool touchScroll(const QPoint &delta);

	void enqueueMessageHighlight(const HistoryView::SelectedQuote &quote);
	[[nodiscard]] Ui::ChatPaintHighlight itemHighlight(
		not_null<const HistoryItem*> item) const;

	MessageIdsList getSelectedItems() const;
	void itemEdited(not_null<HistoryItem*> item);

	void replyToMessage(FullReplyTo id);
	void replyToMessage(
		not_null<HistoryItem*> item,
		FullReplyTo fields = {});
	void editMessage(
		not_null<HistoryItem*> item,
		const TextSelection &selection);

	void fillSenderUserpicMenu(
		not_null<Ui::PopupMenu*> menu,
		not_null<PeerData*> peer);

	[[nodiscard]] FullReplyTo replyTo() const;
	[[nodiscard]] SuggestOptions suggestOptions(
		bool skipNoAdminCheck = false) const;
	bool lastForceReplyReplied(const FullMsgId &replyTo) const;
	bool lastForceReplyReplied() const;
	bool cancelReplyOrSuggest(bool lastKeyboardUsed = false);
	bool cancelReply(bool lastKeyboardUsed = false);
	bool cancelSuggestPost();
	void cancelEdit();
	void updateForwarding();

	void pushReplyReturn(not_null<HistoryItem*> item);
	[[nodiscard]] QVector<FullMsgId> replyReturns() const;
	void setReplyReturns(PeerId peer, QVector<FullMsgId> replyReturns);

	void escape();

	void sendBotCommand(const Bot::SendCommandRequest &request);
	void hideSingleUseKeyboard(FullMsgId replyToId);
	bool insertBotCommand(const QString &cmd);
	bool insertTextAtCursor(const QString &text);

	bool eventFilter(QObject *obj, QEvent *e) override;

	// With force=true the markup is updated even if it is
	// already shown for the passed history item.
	void updateBotKeyboard(History *h = nullptr, bool force = false);
	void botCallbackSent(not_null<HistoryItem*> item);

	void fastShowAtEnd(not_null<History*> history);
	bool applyDraft(
		FieldHistoryAction fieldHistoryAction = FieldHistoryAction::Clear);
	void showHistory(
		PeerId peerId,
		MsgId showAtMsgId,
		const Window::SectionShow &params = {});
	void setChooseReportMessagesDetails(
		Data::ReportInput reportInput,
		Fn<void(std::vector<MsgId>)> callback);
	void clearAllLoadRequests();
	void clearSupportPreloadRequest();
	void clearDelayedShowAtRequest();
	void clearDelayedShowAt();

	void toggleChooseChatTheme(
		not_null<PeerData*> peer,
		std::optional<bool> show = std::nullopt);
	[[nodiscard]] Ui::ChatTheme *customChatTheme() const;

	void applyCloudDraft(History *history);

	void activate();
	void setInnerFocus();
	[[nodiscard]] rpl::producer<> cancelRequests() const {
		return _cancelRequests.events();
	}
	bool searchInChatEmbedded(
		QString query,
		Dialogs::Key chat,
		PeerData *searchFrom = nullptr);

	void updateNotifyControls();

	bool contentOverlapped(const QRect &globalRect);

	QPixmap grabForShowAnimation(const Window::SectionSlideParams &params);

	void forwardSelected();
	void confirmDeleteSelected();
	void clearSelected();

	[[nodiscard]] SendMenu::Details sendMenuDetails() const override;
	bool processChosenSticker(ChatHelpers::FileChosen &&chosen) override;
	[[nodiscard]] SendMenu::Details saveMenuDetails() const;
	bool sendExistingDocument(
		not_null<DocumentData*> document,
		Api::MessageToSend messageToSend,
		std::optional<MsgId> localId = std::nullopt);
	bool sendExistingPhoto(
		not_null<PhotoData*> photo,
		Api::SendOptions options);

	void showInfoTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback);
	void showHiddenSenderTooltip(
		QRect globalArea,
		const TextWithEntities &text);
	void showPremiumStickerTooltip(
		not_null<const HistoryView::Element*> view);
	void showPremiumToast(not_null<DocumentData*> document);

	// Tabbed selector management.
	bool pushTabbedSelectorToThirdSection(
		not_null<Data::Thread*> thread,
		const Window::SectionShow &params) override;
	bool returnTabbedSelector() override;

	// Float player interface.
	bool floatPlayerHandleWheelEvent(QEvent *e) override;
	QRect floatPlayerAvailableRect() override;

	bool notify_switchInlineBotButtonReceived(const QString &query, UserData *samePeerBot, MsgId samePeerReplyTo);

	void tryProcessKeyInput(not_null<QKeyEvent*> e);

	~HistoryWidget();

protected:
	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;

public:
	void synteticScrollToY(int y);

private:
	using TabbedPanel = ChatHelpers::TabbedPanel;
	using TabbedSelector = ChatHelpers::TabbedSelector;
	using VoiceToSend = HistoryView::Controls::VoiceToSend;
	enum ScrollChangeType {
		ScrollChangeNone,

		// When we toggle a pinned message.
		ScrollChangeAdd,

		// When loading a history part while scrolling down.
		ScrollChangeNoJumpToBottom,
	};
	struct ScrollChange {
		ScrollChangeType type;
		int value = 0;
	};
	struct ChooseMessagesForReport {
		Data::ReportInput reportInput;
		Fn<void(std::vector<MsgId>)> callback;
		bool active = false;
	};
	enum class TextUpdateEvent {
		SaveDraft = (1 << 0),
		SendTyping = (1 << 1),
	};
	using TextUpdateEvents = base::flags<TextUpdateEvent>;
	friend inline constexpr bool is_flag_type(TextUpdateEvent) { return true; };

	void cornerButtonsShowAtPosition(
		Data::MessagePosition position) override;
	Data::Thread *cornerButtonsThread() override;
	FullMsgId cornerButtonsCurrentId() override;
	bool cornerButtonsIgnoreVisibility() override;
	std::optional<bool> cornerButtonsDownShown() override;
	bool cornerButtonsUnreadMayBeShown() override;
	bool cornerButtonsHas(HistoryView::CornerButtonType type) override;

	[[nodiscard]] bool historyShown() const;
	[[nodiscard]] bool checkSendPayment(
		int messagesCount,
		Api::SendOptions options,
		Fn<void(int)> withPaymentApproved,
		Fn<void(int)> resendDisplaced = nullptr);

	void checkSuggestToGigagroup();
	void processReply(bool passive = false);
	void setReplyFieldsFromProcessing();

	void initTabbedSelector();
	void initVoiceRecordBar();
	void refreshTabbedPanel();
	void createTabbedPanel();
	void setTabbedPanel(std::unique_ptr<TabbedPanel> panel);
	void updateField();
	void fieldChanged();
	[[nodiscard]] bool suppressSendAction() const;
	void fieldFocused();
	void fieldResized();

	void initFieldAutocomplete();
	void cancelInlineBot();
	void saveDraft(bool delayed = false);
	void saveCloudDraft();
	void saveDraftDelayed();
	void saveDraftWithTextNow();
	void cancelPendingDraftSaves();
	void showMembersDropdown();
	void windowIsVisibleChanged();
	void saveFieldToHistoryLocalDraft();
	void fileChosen(ChatHelpers::FileChosen &&data);
	void setupSendMenu(
		not_null<Ui::RpWidget*> button,
		Fn<void(SendMenu::Action, SendMenu::Details)> action);

	void updateFieldSubmitSettings();
	bool clearMaybeSendStart();

	// Checks if we are too close to the top or to the bottom
	// in the scroll area and preloads history if needed.
	void preloadHistoryIfNeeded();

	void handleScroll();
	void updateHistoryItemsByTimer();

	[[nodiscard]] Dialogs::EntryState computeDialogsEntryState() const;
	void refreshTopBarActiveChat();

	void refreshJoinChannelText();
	void refreshGiftToChannelShown();
	void refreshDirectMessageShown();
	void requestMessageData(FullMsgId id);
	void messageDataReceived(FullMsgId id);

	[[nodiscard]] Api::SendAction prepareSendAction(
		Api::SendOptions options,
		std::optional<FullReplyTo> reply = std::nullopt);
	void sendTextWithTags(
		TextWithTags textWithTags,
		bool useWebPageDraft,
		Api::SendOptions options,
		Fn<void()> done,
		bool fromField = false);
	void sendRichDraft(
		std::shared_ptr<const Iv::RichPage> page,
		Api::SendOptions options,
		std::optional<TextWithEntities> summary = std::nullopt);
	void sendRichDraftWithoutFormatting(
		std::shared_ptr<const Iv::RichPage> page,
		Api::SendOptions options);
	void sendVoice(
		const VoiceToSend &data,
		std::optional<Api::SendAction> directRetry = std::nullopt);
	void sendWithTextOverride(
		TextWithEntities text,
		Api::SendOptions options,
		Fn<void()> done);
	void send(Api::SendOptions options, bool withAiStyle = true);
	[[nodiscard]] bool interceptSendWithAiStyle(Api::SendOptions options);
	void sendWithModifiers(Qt::KeyboardModifiers modifiers);
	void sendScheduled(Api::SendOptions initialOptions);
	[[nodiscard]] SendMenu::Details sendButtonMenuDetails() const;
	[[nodiscard]] SendMenu::Details sendButtonDefaultDetails() const;
	void handlePendingHistoryUpdate();
	void fullInfoUpdated();
	void toggleTabbedSelectorMode();
	void recountChatWidth();
	void handlePeerUpdate();
	bool updateCanSendMessage();
	void setMembersShowAreaActive(bool active);
	void handleHistoryChange(not_null<const History*> history);
	void showAboutTopPromotion();
	void unreadCountUpdated();
	void closeCurrent();

	[[nodiscard]] int computeMaxFieldHeight() const;
	void toggleMuteUnmute();
	void reportSelectedMessages();
	void showKeyboardHideButton();
	void toggleKeyboard(bool manual = true);
	void startBotCommand();
	void hidePinnedMessage();
	void cancelFieldAreaState();
	void setupSendFilesConfirmation(not_null<SendFilesBox*> box);
	void unblockUser();
	void sendBotStartCommand(bool commandOnly = false);
	void joinChannel();

	void supportInitAutocomplete();
	void supportInsertText(const QString &text);
	void supportShareContact(Support::Contact contact);

	[[nodiscard]] auto computeSendButtonType() const;

	void showFinished();
	void updateOverStates(QPoint pos);
	void clearOverStates();
	[[nodiscard]] bool canEditMediaPreview() const;
	void chooseAttach(std::optional<bool> overrideSendImagesAsPhotos = {});
	void sendButtonClicked();
	void stopStreamedDraft();
	void newItemAdded(not_null<HistoryItem*> item);
	void playIncomingInChatSound(not_null<HistoryItem*> item);
	void playOutgoingInChatSound(FullMsgId newId, MsgId oldId);
	void maybeMarkReactionsRead(not_null<HistoryItem*> item);

	bool canSendFiles(not_null<const QMimeData*> data) const;
	bool confirmSendingFiles(
		const QStringList &files,
		const QString &insertTextOnCancel);
	bool confirmSendingFiles(
		QImage &&image,
		QByteArray &&content,
		std::optional<bool> overrideSendImagesAsPhotos = std::nullopt,
		const QString &insertTextOnCancel = QString());
	bool confirmSendingFiles(
		not_null<const QMimeData*> data,
		std::optional<bool> overrideSendImagesAsPhotos,
		const QString &insertTextOnCancel = QString());
	bool confirmSendingFiles(
		Ui::PreparedList &&list,
		const QString &insertTextOnCancel = QString(),
		const TextWithTags *caption = nullptr);
	bool showSendingFilesError(const Ui::PreparedList &list) const;

	bool showSendMessageError(
		const TextWithTags &textWithTags,
		bool ignoreSlowmodeCountdown,
		Fn<void(int starsApproved)> withPaymentApproved = nullptr,
		Api::SendOptions options = {},
		bool ephemeral = false);
	bool showSendRichDraftError(
		bool ignoreSlowmodeCountdown,
		Fn<void(int starsApproved)> withPaymentApproved = nullptr,
		Api::SendOptions options = {},
		bool ephemeral = false);

	void sendingFilesConfirmed(
		std::shared_ptr<Ui::PreparedBundle> bundle,
		Api::SendOptions options,
		FullReplyTo reply);

	void sendBotCommand(
		const Bot::SendCommandRequest &request,
		Api::SendOptions options);

	void uploadFile(const QByteArray &fileContent, SendMediaType type);
	void itemRemoved(not_null<const HistoryItem*> item);

	// Updates position of controls around the message field,
	// like send button, emoji button and others.
	void moveFieldControls();
	void updateFieldSize();
	void initAiButton();
	void updateAiButtonVisibility();
	void updateAiButtonGeometry();
	void showAiComposeBox();
	void triggerAiApplyInPlace();
	void initSendAsFileButton();
	void sendTextAsFile(
		const QString &fileText,
		TextWithTags restoreText,
		int restorePosition,
		int restoreAnchor);
	void updateSendAsFileVisibility();
	void updateSendAsFileGeometry();
	void initExpandButton();
	void updateExpandButtonVisibility();
	void updateExpandButtonGeometry();
	[[nodiscard]] bool canShowRichEditor() const;
	void showRichEditor();
	void initDiscardRichDraftButton();
	void updateDiscardRichDraftVisibility();
	void updateDiscardRichDraftGeometry();
	[[nodiscard]] bool canSendAiComposeDirect() const;
	[[nodiscard]] bool canRewriteWithAiStyle() const;
	[[nodiscard]] auto createAiRewrite()
	-> std::unique_ptr<HistoryView::Controls::ComposeAiRewrite>;

	[[nodiscard]] MsgId resolveReplyToTopicRootId();
	[[nodiscard]] Data::ForumTopic *resolveReplyToTopic();
	[[nodiscard]] bool canWriteMessage(bool ignoreSearch = false) const;
	[[nodiscard]] bool hasEnoughLinesForAi() const;
	[[nodiscard]] bool hasEnoughLinesForExpand() const;
	[[nodiscard]] bool textExceedsMaxSize() const;
	void orderWidgets();

	[[nodiscard]] InlineBotQuery parseInlineBotQuery() const;

	void clearInlineBot();
	void inlineBotChanged();

	// Look in the _field for the inline bot and query string.
	void updateInlineBotQuery();

	// Request to show results in the emoji panel.
	void applyInlineBotQuery(UserData *bot, const QString &query);

	[[nodiscard]] HistoryItem *lookupReplyNavItem(FullMsgId itemId) const;
	bool replyToPreviousMessage();
	bool replyToNextMessage();
	[[nodiscard]] bool showSlowmodeError();

	void hideChildWidgets();
	void hideSelectorControlsAnimated();
	int countMembersDropdownHeightMax() const;

	void updateReplyToName();
	[[nodiscard]] bool editingMessage() const {
		return _editMsgId != 0;
	}

	void setupShortcuts();
	void setupComposeStash();
	[[nodiscard]] bool canUseComposeStash() const;
	[[nodiscard]] bool hasStashableContent() const;
	[[nodiscard]] std::unique_ptr<Data::ComposeStash> takeComposeStash();
	void applyComposeStash(Data::ComposeStash &&stash);
	void setupGiftToChannelButton();
	void setupDirectMessageButton();

	void handlePeerMigration();

	void updateReplyEditTexts(bool force = false);
	void updateReplyEditText(not_null<HistoryItem*> item);

	void updatePinnedViewer();
	void setupTranslateBar();
	void setupPinnedTracker();
	void checkPinnedBarState();
	void clearHidingPinnedBar();
	[[nodiscard]] Ui::PinnedBar *visiblePinnedBar() const;
	void refreshPinnedBarButton(bool many, HistoryItem *item);
	void checkLastPinnedClickedIdReset(
		int wasScrollTop,
		int nowScrollTop);

	void checkMessagesTTL();
	void setupGroupCallBar();
	void setupRequestsBar();

	void checkSponsoredMessageBar();
	[[nodiscard]] bool checkSponsoredMessageBarVisibility() const;
	void requestSponsoredMessageBar();
	void createSponsoredMessageBar();

	void sendInlineResult(InlineBots::ResultSelected result);

	void drawField(QPainter &p, const QRect &rect);
	void paintEditHeader(
		QPainter &p,
		const QRect &rect,
		int left,
		int top) const;
	bool paintShowAnimationFrame();

	void updateMouseTracking();

	// destroys _history and _migrated unread bars
	void destroyUnreadBar();
	void destroyUnreadBarOnClose();
	void createUnreadBarIfBelowVisibleArea(int withScrollTop);
	[[nodiscard]] bool insideJumpToEndInsteadOfToUnread() const;
	void createUnreadBarAndResize();

	[[nodiscard]] TextWithEntities prepareTextForEditMsg() const;
	void saveEditMessage(Api::SendOptions options = {});

	void setupPreview();
	void editDraftOptions();
	void jumpToReply(FullReplyTo to);

	void messagesReceived(not_null<PeerData*> peer, const MTPmessages_Messages &messages, int requestId);
	void messagesFailed(const MTP::Error &error, int requestId);
	void addMessagesToFront(not_null<PeerData*> peer, const QVector<MTPMessage> &messages);
	void addMessagesToBack(not_null<PeerData*> peer, const QVector<MTPMessage> &messages);

	void updateSendRestriction();
	[[nodiscard]] Data::SendError computeSendRestriction() const;
	void updateHistoryGeometry(bool initial = false, bool loadedDown = false, const ScrollChange &change = { ScrollChangeNone, 0 });
	struct ListRevealHold;
	[[nodiscard]] bool holdListReveal();
	void scheduleListReveal(not_null<ListRevealHold*> hold);
	void finishListReveal(not_null<ListRevealHold*> hold);
	void resumeListReveal();
	bool updateListSize(const Tgw::ScrollSnapshot *restore = nullptr);
	void startItemRevealAnimations();
	void revealItemsCallback();
	void liftItemReveal(not_null<HistoryItem*> item, int lift);

	std::optional<Ui::MessageSendingReveal> startMessageSendingAnimation(
		not_null<HistoryItem*> item);

	// Does any of the shown histories has this flag set.
	bool hasPendingResizedItems() const;

	// Counts scrollTop for placing the scroll right at the unread
	// messages bar, choosing from _history and _migrated unreadBar.
	std::optional<int> unreadBarTop() const;
	int itemTopForHighlight(not_null<HistoryView::Element*> view) const;
	[[nodiscard]] HistoryView::Element *closestLoadedView(MsgId id) const;
	void scrollToCurrentVoiceMessage(FullMsgId fromId, FullMsgId toId);

	void writeDrafts();
	void writeDraftTexts();
	void writeDraftCursors();
	void setFieldText(
		const TextWithTags &textWithTags,
		TextUpdateEvents events = 0,
		FieldHistoryAction fieldHistoryAction = FieldHistoryAction::Clear);
	void clearFieldText(
		TextUpdateEvents events = 0,
		FieldHistoryAction fieldHistoryAction = FieldHistoryAction::Clear);
	void restoreFieldText(
		const TextWithTags &text,
		int anchor,
		int position,
		const QString &insertTextOnCancel);
	[[nodiscard]] int fieldHeight() const;
	[[nodiscard]] bool fieldOrDisabledShown() const;
	[[nodiscard]] bool fieldHasSendText() const;
	[[nodiscard]] bool hasSendableContent() const;
	[[nodiscard]] bool hideExtraButtons() const;

	void unregisterDraftSources();
	void registerDraftSource();
	void untrackThreadFieldVisibility();
	void trackThreadFieldVisibility();
	[[nodiscard]] Data::Draft *cloudDraft() const;
	[[nodiscard]] std::shared_ptr<const Iv::RichPage> shownRichMessage() const;
	[[nodiscard]] bool isComposeBoxOpen() const;
	[[nodiscard]] bool hasEditDraft() const;
	[[nodiscard]] bool bypassNormalDraftHandling() const;
	[[nodiscard]] bool localDraftHeld() const;
	void applyLocalDraftAddition(const Data::LocalDraftAddition &addition);
	[[nodiscard]] bool shouldShowRichDraftPreview() const;
	void clearRichDraft();
	void migrateFieldToRichEditor();
	void migrateSupportFieldToRichEditor();
	void offerRichPaste(not_null<const QMimeData*> data);
	void showRichEditorWithPaste(std::shared_ptr<QMimeData> data);

	void setHistory(History *history);
	void setEditMsgId(MsgId msgId);

	friend class HistoryInner;
	friend class Tgw::ListScroll;
	HistoryItem *getItemFromHistoryOrMigrated(MsgId genericMsgId) const;
	void animatedScrollToItem(MsgId msgId);
	void animatedScrollToY(
		int scrollTo,
		HistoryItem *attachTo = nullptr,
		Fn<std::optional<int>()> placement = nullptr);

	// when scroll position or scroll area size changed this method
	// updates the boundings of the visible area in HistoryInner
	[[nodiscard]] bool hasSavedScroll() const;
	void visibleAreaUpdated();
	int countInitialScrollTop();
	int countAutomaticScrollTop();
	void preloadHistoryByScroll();
	void checkReplyReturns();
	void scrollToAnimationCallback(FullMsgId attachToId, int relativeTo);

	[[nodiscard]] bool readyToForward() const;
	[[nodiscard]] bool hasSilentToggle() const;

	void checkSupportPreload(bool force = false);
	void handleSupportSwitch(not_null<History*> updated);

	[[nodiscard]] bool isRecording() const;
	[[nodiscard]] bool isSearching() const;
	void closeModesHidingComposer();
	[[nodiscard]] bool closeModesHidingReply();

	[[nodiscard]] bool isBotStart() const;
	[[nodiscard]] bool isBlocked() const;
	[[nodiscard]] bool isJoinChannel() const;
	[[nodiscard]] bool isMuteUnmute() const;
	[[nodiscard]] bool isReportMessages() const;
	bool updateCmdStartShown();
	void updateSendButtonType();
	[[nodiscard]] bool showRecordButton() const;
	[[nodiscard]] bool showStopButton() const;
	[[nodiscard]] bool showInlineBotCancel() const;
	void refreshSilentToggle();
	void setupFastButtonMode();

	[[nodiscard]] bool isChoosingTheme() const;

	void setupScheduledToggle();
	void refreshScheduledToggle();
	void refreshSendGiftToggle();
	void refreshSuggestPostToggle();
	void applySuggestOptions(
		SuggestOptions suggest,
		HistoryView::SuggestMode mode);
	void setupSendAsToggle();
	void refreshSendAsToggle();
	void refreshAttachBotsMenu();

	void injectSponsoredMessages() const;

	bool kbWasHidden() const;
	[[nodiscard]] bool forceReplyPending() const;

	void switchToSearch(QString query);

	void validateSubsectionTabs();

	void checkCharsCount();
	void checkCharsLimitation();

	MTP::Sender _api;
	FullReplyTo _replyTo;
	Ui::Text::String _replyToName;

	FullReplyTo _processingReplyTo;
	HistoryItem *_processingReplyItem = nullptr;

	std::shared_ptr<QMimeData> _pendingRichPaste;
	MsgId _editMsgId = 0;
	std::shared_ptr<Data::PhotoMedia> _photoEditMedia;
	bool _canReplaceMedia = false;
	bool _canAddMedia = false;
	HistoryView::MediaEditManager _mediaEditManager;

	HistoryItem *_replyEditMsg = nullptr;
	Ui::Text::String _replyEditMsgText;
	std::unique_ptr<Ui::SpoilerAnimation> _replySpoiler;
	mutable base::Timer _updateEditTimeLeftDisplay;

	std::unique_ptr<HistoryView::SuggestOptionsBar> _suggestOptions;

	object_ptr<Ui::IconButton> _fieldBarCancel;

	std::unique_ptr<Ui::RpWidget> _topBars;

	std::unique_ptr<HistoryView::TranslateBar> _translateBar;
	int _translateBarHeight = 0;

	std::unique_ptr<HistoryView::PinnedTracker> _pinnedTracker;
	std::unique_ptr<Ui::PinnedBar> _pinnedBar;
	std::unique_ptr<Ui::PinnedBar> _hidingPinnedBar;
	int _pinnedBarHeight = 0;
	FullMsgId _pinnedClickedId;
	std::optional<FullMsgId> _minPinnedId;
	bool _pinnedBarHasCustomButton = false;

	std::unique_ptr<Ui::GroupCallBar> _groupCallBar;
	int _groupCallBarHeight = 0;
	std::unique_ptr<Ui::RequestsBar> _requestsBar;
	int _requestsBarHeight = 0;

	base::unique_qptr<Ui::SlideWrap<Ui::RpWidget>> _sponsoredMessageBar;
	int _sponsoredMessageBarHeight = 0;

	bool _preserveScrollTop = false;
	bool _repaintFieldScheduled = false;
	bool _sentFromScheduledTip = false;

	mtpRequestId _saveEditMsgRequestId = 0;

	std::unique_ptr<HistoryView::Controls::WebpageProcessor> _preview;
	Fn<bool(QPainter &p, QRect to)> _previewDrawPreview;
	Ui::Text::String _previewTitle;
	Ui::Text::String _previewDescription;

	PeerData *_peer = nullptr;

	bool _canSendMessages = false;
	bool _canSendTexts = false;
	MsgId _showAtMsgId = ShowAtUnreadMsgId;
	base::flat_set<MsgId> _topicsRequested;
	Window::SectionShow _showAtMsgParams;
	bool _showAndMaybeSendStart = false;

	int _firstLoadRequest = 0; // Not real mtpRequestId.
	bool _firstLoadFromTheStart = false;
	int _preloadRequest = 0; // Not real mtpRequestId.
	int _preloadDownRequest = 0; // Not real mtpRequestId.

	MsgId _delayedShowAtMsgId = -1;
	Window::SectionShow _delayedShowAtMsgParams;
	int _delayedShowAtRequest = 0; // Not real mtpRequestId.

	History *_supportPreloadHistory = nullptr;
	int _supportPreloadRequest = 0; // Not real mtpRequestId.

	object_ptr<HistoryView::TopBarWidget> _topBar;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<HistoryInner> _list;
	base::weak_ptr<ListRevealHold> _listRevealHold;
	History *_migrated = nullptr;
	History *_history = nullptr;
	mutable base::weak_ptr<Data::ForumTopic> _creatingBotTopic;
	rpl::lifetime _historySponsoredPreloading;

	// Initial updateHistoryGeometry() was called.
	bool _historyInited = false;
	// If updateListSize() was called without updateHistoryGeometry().
	bool _updateHistoryGeometryRequired = false;

	int _lastScrollTop = 0; // gifs optimization
	crl::time _lastScrolled = 0;
	base::Timer _updateHistoryItems;

	crl::time _lastUserScrolled = 0;
	bool _synteticScrollEvent = false;
	Tgw::ScrollFlight _scrollToFlight;
	Ui::Animations::Simple _scrollToAnimation;

	HistoryView::CornerButtons _cornerButtons;
	std::unique_ptr<HistoryView::PullToNextChannel> _pullToNext;

	std::unique_ptr<ChatHelpers::FieldAutocomplete> _autocomplete;
	std::unique_ptr<Ui::Emoji::SuggestionsController> _emojiSuggestions;
	object_ptr<Support::Autocomplete> _supportAutocomplete;

	UserData *_inlineBot = nullptr;
	QString _inlineBotUsername;
	bool _inlineLookingUpBot = false;
	mtpRequestId _inlineBotResolveRequestId = 0;
	bool _isInlineBot = false;
	bool _threadFieldVisible = false;

	Webrtc::RecordAvailability _recordAvailability = {};

	std::unique_ptr<HistoryView::PaysStatus> _paysStatus;
	std::unique_ptr<HistoryView::ContactStatus> _contactStatus;
	std::unique_ptr<HistoryView::BusinessBotStatus> _businessBotStatus;

	const std::shared_ptr<Ui::SendButton> _send;
	rpl::event_stream<bool> _sendLockBadge;
	base::Timer _slowmodeLabelTimer;
	HistoryView::Controls::ComposeAiButton * const _aiButton = nullptr;
	Ui::IconButton * const _sendAsFile = nullptr;
	Ui::IconButton * const _expand = nullptr;
	Ui::IconButton * const _discardRichDraft = nullptr;
	object_ptr<Ui::FlatButton> _unblock;
	object_ptr<Ui::FlatButton> _botStart;
	object_ptr<HistoryView::ChannelBarButton> _joinChannel;
	object_ptr<HistoryView::ChannelBarButton> _muteUnmute;
	QPointer<Ui::IconButton> _giftToChannel;
	QPointer<Ui::IconButton> _directMessage;
	rpl::lifetime _directMessageLifetime;
	object_ptr<Ui::FlatButton> _reportMessages;
	std::unique_ptr<HistoryView::BotMenuButton> _botMenu;
	PeerId _botMenuPeer = 0;
	object_ptr<Ui::IconButton> _attachToggle;
	object_ptr<Ui::IconButton> _replaceMedia = { nullptr };
	object_ptr<Ui::SendAsButton> _sendAs = { nullptr };
	object_ptr<Ui::EmojiButton> _tabbedSelectorToggle;
	object_ptr<Ui::IconButton> _botKeyboardShow;
	object_ptr<Ui::IconButton> _botKeyboardHide;
	object_ptr<Ui::IconButton> _botCommandStart;
	object_ptr<Ui::IconButton> _toggleSuggestPost = { nullptr };
	object_ptr<Ui::IconButton> _giftToUser = { nullptr };
	object_ptr<Ui::SilentToggle> _silent = { nullptr };
	object_ptr<Ui::IconButton> _scheduled = { nullptr };
	std::unique_ptr<HistoryView::Controls::TTLButton> _ttlInfo;
	const std::unique_ptr<VoiceRecordBar> _voiceRecordBar;
	const std::unique_ptr<ForwardPanel> _forwardPanel;
	std::unique_ptr<HistoryView::ComposeSearch> _composeSearch;
	std::unique_ptr<HistoryView::SubsectionTabs> _subsectionTabs;
	rpl::lifetime _subsectionTabsLifetime;
	rpl::lifetime _subsectionCheckLifetime;
	rpl::lifetime _subsectionTopicsLifetime;
	std::unique_ptr<HistoryView::Controls::AiTooltipManager> _aiTooltipManager;
	std::unique_ptr<HistoryView::Controls::AiTooltipManager> _sendAsFileTooltipManager;
	std::unique_ptr<HistoryView::Controls::StashHintManager> _stashHintManager;
	std::shared_ptr<Ui::ChatStyle> _fieldChatStyle;
	bool _cmdStartShown = false;
	object_ptr<Ui::InputField> _field;
	std::unique_ptr<HistoryView::Controls::RichDraftPreview> _richDraftPreview;
	const std::unique_ptr<HistoryView::Controls::ComposeAiRewrite> _aiRewrite;
	base::unique_qptr<Ui::RpWidget> _fieldDisabled;
	std::unique_ptr<Ui::RpWidget> _sendRestriction;
	using CharactersLimitLabel = HistoryView::Controls::CharactersLimitLabel;
	base::unique_qptr<CharactersLimitLabel> _charsLimitation;
	QString _sendRestrictionKey;
	Ui::Animations::Simple _inMediaEditOver;
	bool _inDetails = false;
	bool _inMediaEdit = false;
	bool _inClickable = false;

	bool _kbShown = false;
	bool _fieldIsEmpty = true;
	HistoryItem *_kbReplyTo = nullptr;
	object_ptr<Ui::ScrollArea> _kbScroll;
	const not_null<BotKeyboard*> _keyboard;

	FieldCharsCountManager _fieldCharsCountManager;

	std::unique_ptr<Ui::ChooseThemeController> _chooseTheme;

	object_ptr<Ui::InnerDropdown> _membersDropdown = { nullptr };
	base::Timer _membersDropdownShowTimer;

	object_ptr<InlineBots::Layout::Widget> _inlineResults = { nullptr };
	std::unique_ptr<TabbedPanel> _tabbedPanel;
	std::unique_ptr<Ui::DropdownMenu> _attachBotsMenu;
	std::unique_ptr<HistoryView::Controls::StashManager> _stash;
	QPointer<SendFilesBox> _sendFilesBox;

	DragArea::Areas _attachDragAreas;

	bool _nonEmptySelection = false;

	TextUpdateEvents _textUpdateEvents = (TextUpdateEvents() | TextUpdateEvent::SaveDraft | TextUpdateEvent::SendTyping);

	QString _confirmSource;

	std::unique_ptr<Window::SlideAnimation> _showAnimation;

	HistoryView::ElementHighlighter _highlighter;

	crl::time _saveDraftStart = 0;
	bool _saveDraftText = false;
	bool _draftHeldByRecording = false;
	bool _draftHeldWithoutField = false;
	bool _pendingReplyPassive = false;
	FullReplyTo _replyAtFieldHold;
	base::Timer _saveDraftTimer;
	base::Timer _saveCloudDraftTimer;
	rpl::lifetime _threadFieldVisibleLifetime;

	HistoryView::InfoTooltip _topToast;
	HistoryView::AnchoredTooltip _hiddenSenderTooltip;
	std::unique_ptr<HistoryView::StickerToast> _stickerToast;
	std::unique_ptr<HistoryView::SelfForwardsTagger> _selfForwardsTagger;
	std::unique_ptr<ChooseMessagesForReport> _chooseForReport;

	std::unique_ptr<HistoryView::PaidReactionToast> _paidReactionToast;

	base::flat_set<not_null<HistoryItem*>> _itemRevealPending;
	base::flat_map<
		not_null<HistoryItem*>,
		Ui::ItemRevealAnimation> _itemRevealAnimations;
	int _itemsRevealHeight = 0;
	rpl::event_stream<> _itemsRevealHeightChanges;


	bool _sponsoredMessagesStateKnown = false;
	bool _justMarkingAsRead = false;
	ChatHelpers::RichPasteOfferThrottle _richPasteOfferThrottle;

	object_ptr<Ui::PlainShadow> _topShadow;
	bool _inGrab = false;

	int _topDelta = 0;

	SendPaymentHelper _sendPayment;
	base::has_weak_ptr _textSendGuard;

	rpl::event_stream<> _cancelRequests;
	// Last, so the handler ends before any members it uses are destroyed.
	rpl::lifetime _recordingStateLifetime;

};
