/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"
#include "base/object_ptr.h"
#include "base/required.h"
#include "base/timer.h"
#include "base/unique_qptr.h"
#include "chat_helpers/compose/compose_features.h"
#include "chat_helpers/field_characters_count_manager.h"
#include "chat_helpers/rich_paste_toast.h"
#include "data/data_drafts.h"
#include "dialogs/dialogs_key.h"
#include "history/view/controls/compose_controls_common.h"
#include "history/view/controls/history_view_compose_draft_writer.h"
#include "ui/effects/animations.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/round_rect.h"
#include "ui/rp_widget.h"

class History;
class DocumentData;
class SendFilesBox;
struct SendFilesComposerReply;
struct InlineBotQuery;

namespace style {
struct ComposeControls;
} // namespace style

namespace SendMenu {
struct Details;
} // namespace SendMenu

namespace ChatHelpers {
class TabbedPanel;
class TabbedSelector;
struct FileChosen;
struct PhotoChosen;
class Show;
enum class PauseReason;
class FieldAutocomplete;
} // namespace ChatHelpers

namespace Data {
struct Draft;
struct ComposeStash;
struct LocalDraftAddition;
class DraftKey;
class PhotoMedia;
class GroupCall;
struct WebPageDraft;
struct MessageReactionsTopPaid;
} // namespace Data

namespace InlineBots {
namespace Layout {
class ItemBase;
class Widget;
} // namespace Layout
class Result;
struct ResultSelected;
} // namespace InlineBots

namespace Ui {
class AbstractButton;
class SendButton;
class IconButton;
class RoundButton;
class EmojiButton;
class SendAsButton;
class SilentToggle;
class DropdownMenu;
struct PreparedBundle;
struct PreparedList;
struct SendStarButtonState;
class ReactionFlyAnimation;
class ChatStyle;
class BoxContent;
} // namespace Ui

namespace Ui::Emoji {
class SuggestionsController;
} // namespace Ui::Emoji

namespace Main {
class Session;
struct SendAsKey;
} // namespace Main

namespace Iv {
struct RichPage;
} // namespace Iv

namespace Webrtc {
enum class RecordAvailability : uchar;
} // namespace Webrtc

namespace Window {
class AbstractSectionWidget;
struct SectionShow;
class SessionController;
} // namespace Window

namespace Api {
enum class SendProgressType;
} // namespace Api

namespace HistoryView::Controls {
struct AgentChatState;
class AgentModelPill;
class RichDraftPreview;
class VoiceRecordBar;
class TTLButton;
class WebpageProcessor;
class CharactersLimitLabel;
class ComposeAiButton;
class ComposeAiRewrite;
class ComposeTooltipManager;
using AiTooltipManager = ComposeTooltipManager;
class StashHintManager;
} // namespace HistoryView::Controls

namespace HistoryView {

class BotMenuButton;
class FieldHeader;

enum class ComposeControlsMode {
	Normal,
	Scheduled,
};

extern const ChatHelpers::PauseReason kDefaultPanelsLevel;

struct ComposeControlsDescriptor {
	const style::ComposeControls *stOverride = nullptr;
	std::shared_ptr<ChatHelpers::Show> show;
	Fn<void(not_null<DocumentData*>)> unavailableEmojiPasted;
	Fn<void()> gifCaptionRequested;
	ComposeControlsMode mode = ComposeControlsMode::Normal;
	Fn<SendMenu::Details()> sendMenuDetails = nullptr;
	Window::SessionController *regularWindow = nullptr;
	Window::AbstractSectionWidget *section = nullptr;
	rpl::producer<ChatHelpers::FileChosen> stickerOrEmojiChosen;
	rpl::producer<QString> customPlaceholder;
	QWidget *panelsParent = nullptr;
	ChatHelpers::PauseReason panelsLevel = kDefaultPanelsLevel;
	QString voiceCustomCancelText;
	bool voiceLockFromBottom = false;
	ChatHelpers::ComposeFeatures features;
	rpl::producer<bool> scheduledToggleValue;
	Fn<SuggestOptions()> currentSuggest;
	Fn<void(QString)> processShortcut;
	Fn<bool(int)> moderateKeyActivateCallback;

	rpl::producer<bool> suggestPostToggleShown;
	rpl::producer<bool> suggestPostToggleActive;
	rpl::producer<bool> botKeyboardShownToggleShown;
	rpl::producer<bool> botKeyboardHideToggleShown;
	rpl::producer<bool> botCommandStartShownExtraGuard;
	rpl::producer<Controls::AgentChatState> agentChat;
};

class ComposeControls final {
public:
	using FileChosen = ChatHelpers::FileChosen;
	using PhotoChosen = ChatHelpers::PhotoChosen;
	using InlineChosen = InlineBots::ResultSelected;

	using MessageToEdit = Controls::MessageToEdit;
	using VoiceToSend = Controls::VoiceToSend;
	using SendActionUpdate = Controls::SendActionUpdate;
	using SetHistoryArgs = Controls::SetHistoryArgs;
	using ReplyNextRequest = Controls::ReplyNextRequest;
	using FieldHistoryAction = Ui::InputField::HistoryAction;
	using Mode = ComposeControlsMode;
	using ToggleCommentsState = Controls::ToggleCommentsState;
	using SendStarButtonEffect = Controls::SendStarButtonEffect;

	ComposeControls(
		not_null<Ui::RpWidget*> parent,
		ComposeControlsDescriptor descriptor);
	~ComposeControls();

	[[nodiscard]] Main::Session &session() const;
	void setHistory(SetHistoryArgs &&args);
	void updateFeatures(ChatHelpers::ComposeFeatures features);
	void updateTopicRootId(MsgId topicRootId);
	void updateShortcutId(BusinessShortcutId shortcutId);
	void setCurrentDialogsEntryState(Dialogs::EntryState state);
	[[nodiscard]] PeerData *sendAsPeer() const;

	void finishAnimating();

	void move(int x, int y);
	void resizeToWidth(int width);
	void setAutocompleteBoundingRect(QRect rect);
	[[nodiscard]] rpl::producer<int> height() const;
	[[nodiscard]] int heightCurrent() const;
	[[nodiscard]] int fieldHeightCurrent() const;
	[[nodiscard]] bool fieldHeaderShownCurrent() const;
	void setFieldMaxHeight(int height);

	void setupCommentsShownNewDot();
	void setToggleCommentsButton(rpl::producer<ToggleCommentsState> state);
	[[nodiscard]] rpl::producer<> commentsShownToggles() const;
	void setStarsReactionCounter(
		rpl::producer<Ui::SendStarButtonState> count,
		rpl::producer<SendStarButtonEffect> effects);
	using StarReactionTop = Data::MessageReactionsTopPaid;
	void setStarsReactionTop(
		rpl::producer<std::vector<StarReactionTop>> top);
	struct StarReactionIncrement {
		int count = 0;
		bool fromBox = false;
	};
	[[nodiscard]] auto starsReactionIncrements() const
		-> rpl::producer<StarReactionIncrement>;

	bool focus();
	[[nodiscard]] bool focused() const;
	[[nodiscard]] rpl::producer<bool> focusedValue() const;
	[[nodiscard]] rpl::producer<bool> tabbedPanelShownValue() const;
	[[nodiscard]] bool overlaps(const QRect &globalRect) const;
	[[nodiscard]] rpl::producer<> cancelRequests() const;
	[[nodiscard]] rpl::producer<> replyCancelled() const;
	[[nodiscard]] rpl::producer<> replyCancelledExternal() const;
	[[nodiscard]] rpl::producer<Api::SendOptions> sendRequests() const;
	[[nodiscard]] rpl::producer<> replyToForwardRequests() const;
	[[nodiscard]] rpl::producer<VoiceToSend> sendVoiceRequests() const;
	[[nodiscard]] rpl::producer<QString> sendCommandRequests() const;
	[[nodiscard]] bool showEphemeralScheduleError(const QString &text) const;
	[[nodiscard]] rpl::producer<MessageToEdit> editRequests() const;
	[[nodiscard]] rpl::producer<std::optional<bool>> attachRequests() const;
	void setSendAsFileConfirmed(
		Fn<void(
			std::shared_ptr<Ui::PreparedBundle>,
			Api::SendOptions)> confirmed,
		Fn<void(not_null<SendFilesBox*>, Fn<void()>)> setupBox = nullptr);
	void setSendAsFileReplyTo(Fn<SendFilesComposerReply()> replyTo);
	void closeSendAsFileBox(bool restoreText = true);
	void processChosenSticker(FileChosen &&chosen);
	void clearFieldAfterStickerSend();
	[[nodiscard]] rpl::producer<FileChosen> fileChosen() const;
	[[nodiscard]] rpl::producer<PhotoChosen> photoChosen() const;
	[[nodiscard]] rpl::producer<FullReplyTo> jumpToItemRequests() const;
	[[nodiscard]] rpl::producer<InlineChosen> inlineResultChosen() const;
	[[nodiscard]] rpl::producer<SendActionUpdate> sendActionUpdates() const;
	[[nodiscard]] rpl::producer<not_null<QEvent*>> viewportEvents() const;
	[[nodiscard]] rpl::producer<> likeToggled() const;
	[[nodiscard]] auto scrollKeyEvents() const
	-> rpl::producer<not_null<QKeyEvent*>>;
	[[nodiscard]] auto editLastMessageRequests() const
	-> rpl::producer<not_null<QKeyEvent*>>;
	[[nodiscard]] auto replyNextRequests() const
	-> rpl::producer<ReplyNextRequest>;
	[[nodiscard]] rpl::producer<> focusRequests() const;
	[[nodiscard]] rpl::producer<> showScheduledRequests() const;
	[[nodiscard]] rpl::producer<> suggestPostToggleClicks() const;
	[[nodiscard]] rpl::producer<> botKeyboardToggleClicks() const;
	[[nodiscard]] rpl::producer<Api::SendOptions> scrollToMaxRequests() const;

	using MimeDataHook = Fn<bool(
		not_null<const QMimeData*> data,
		Ui::InputField::MimeAction action)>;
	void setMimeDataHook(MimeDataHook hook);
	void setPasteToastParent(not_null<QWidget*> parent);
	bool confirmMediaEdit(Ui::PreparedList &list);

	bool pushTabbedSelectorToThirdSection(
		not_null<Data::Thread*> thread,
		const Window::SectionShow &params);
	bool returnTabbedSelector();

	[[nodiscard]] bool isEditingMessage() const;
	[[nodiscard]] FullMsgId editMsgId() const;
	[[nodiscard]] rpl::producer<FullMsgId> editMsgIdValue() const;
	[[nodiscard]] bool readyToForward() const;
	[[nodiscard]] const HistoryItemsList &forwardItems() const;
	[[nodiscard]] FullReplyTo replyingToMessage() const;
	[[nodiscard]] FullReplyTo draftReplyingToMessage() const;
	[[nodiscard]] rpl::producer<FullReplyTo> replyingToMessageValue() const;
	void replyToMessageExternal(FullReplyTo id);
	void cancelReplyMessageExternal();
	[[nodiscard]] FullReplyTo replyingToMessageExternal() const;
	[[nodiscard]] rpl::producer<FullReplyTo> replyingToMessageExternalValue() const;

	void showForGrab();
	void showStarted();
	void showFinished();
	void raisePanels();

	void editMessage(FullMsgId id, const TextSelection &selection);
	void cancelEditMessage();
	void maybeCancelEditMessage(); // Confirm if changed and cancel.

	void replyToMessage(FullReplyTo id);
	void cancelReplyMessage();

	void updateForwarding();
	void cancelForward();

	bool handleCancelRequest();
	[[nodiscard]] bool fieldTextEmpty() const;
	void tryProcessKeyInput(not_null<QKeyEvent*> e);

	[[nodiscard]] TextWithTags getTextWithAppliedMarkdown() const;
	[[nodiscard]] bool hasEmojiFromPack() const;
	[[nodiscard]] Data::WebPageDraft webPageDraft() const;
	[[nodiscard]] std::shared_ptr<const Iv::RichPage> shownRichMessage() const;
	void setText(const TextWithTags &text);
	void restoreText(const TextWithTags &text);
	void selectAllFieldText();
	void clear(bool keepReply = false, const TextWithTags *sent = nullptr);
	void hidePanelsAnimated();
	void clearListenState(
		const base::weak_ptr<Controls::ListenWrap> &preview);
	void applyDraftHeldByRecording();
	void discardVoiceRecording();

	void clearChosenStarsForMessage();
	[[nodiscard]] int chosenStarsForMessage() const;

	void hide();
	void show();

	[[nodiscard]] rpl::producer<bool> lockShowStarts() const;
	[[nodiscard]] bool isLockPresent() const;
	[[nodiscard]] bool isTTLButtonShown() const;
	[[nodiscard]] bool isRecording() const;
	[[nodiscard]] bool isRecordingActive() const;
	[[nodiscard]] bool isRecordingPressed() const;
	[[nodiscard]] rpl::producer<bool> recordingActiveValue() const;
	[[nodiscard]] rpl::producer<bool> hasSendTextValue() const;
	[[nodiscard]] rpl::producer<bool> fieldMenuShownValue() const;
	[[nodiscard]] Ui::RpWidget *likeAnimationTarget() const;
	[[nodiscard]] int fieldCharacterCount() const;

	[[nodiscard]] TextWithEntities prepareTextForEditMsg() const;
	[[nodiscard]] bool interceptSendWithAiStyle(
		Api::SendOptions options,
		Fn<bool()> showSendError,
		Fn<void(TextWithTags, Api::SendOptions)> send);
	void cancelSendWithAiStyle();
	void sendStashedWithoutAiStyle(FnMut<void()> send);

	void applyCloudDraft();
	void applyLocalDraftAddition(const Data::LocalDraftAddition &addition);
	bool applyReleasedDraft(not_null<Dialogs::Entry*> entry);
	bool applySentRichDraft();
	void applyDraft(
		FieldHistoryAction fieldHistoryAction = FieldHistoryAction::Clear);

	[[nodiscard]] Data::DraftKey composeStashKey() const;
	[[nodiscard]] bool canUseComposeStash() const;
	[[nodiscard]] bool hasStashableContent() const;
	[[nodiscard]] bool canSendTexts() const;
	[[nodiscard]] std::unique_ptr<Data::ComposeStash> takeComposeStash();
	void applyComposeStash(Data::ComposeStash &&stash);

	void saveFieldToHistoryLocalDraft(bool save = true);

	Fn<void()> restoreTextCallback(const QString &insertTextOnCancel);

	[[nodiscard]] Ui::InputField *fieldForMention() const;
	[[nodiscard]] auto fieldTabbed() const
	-> rpl::producer<not_null<Ui::InputField::TabbedRequest*>>;
	void insertTextToField(const QString &text);
	[[nodiscard]] QString fieldLastText() const;
	void undoFieldChange();

private:
	struct StarEffect;
	enum class TextUpdateEvent {
		SaveDraft = (1 << 0),
		SendTyping = (1 << 1),
	};
	enum class DraftType {
		Normal,
		Edit,
	};
	enum class SendRequestType {
		Text,
		Voice,
	};
	using TextUpdateEvents = base::flags<TextUpdateEvent>;
	friend inline constexpr bool is_flag_type(TextUpdateEvent) { return true; };

	void init();
	void initField();
	void initFieldAutocomplete();
	void initTabbedSelector();
	void initSendButton();
	void initSendAsButton(
		not_null<PeerData*> peer,
		std::shared_ptr<Data::GroupCall> videoStream);
	void initWebpageProcess();
	void initForwardProcess();
	void initWriteRestriction();
	void initVoiceRecordBar();
	void initKeyHandler();
	void initLikeButton();
	void initEditStarsButton();
	void initAiButton();
	void updateControlsParents();
	void updateSubmitSettings();
	void updateSendButtonType();
	void updateSendLockBadge();
	[[nodiscard]] bool showMessagesTTL(bool hideExtra) const;
	void updateMessagesTTLShown();
	bool updateSendAsButton(std::shared_ptr<Data::GroupCall> videoStream);
	void updateAttachBotsMenu();
	void updateHeight();
	void updateWrappingVisibility();
	void refreshSendGiftToggle();
	void updateControlsVisibility();
	void updateControlsGeometry(QSize size);
	void updateAiButtonVisibility();
	void initSendAsFileButton();
	void fireSendTextAsFile(const QString &fileText, bool fromPaste = false);
	[[nodiscard]] bool checkLargeTextPaste(
		not_null<const QMimeData*> data,
		Ui::InputField::MimeAction action);
	void updateSendAsFileVisibility();
	void initExpandButton();
	void updateExpandButtonVisibility();
	[[nodiscard]] bool canShowRichEditor() const;
	void showRichEditor();
	void showRichEditorWithPaste(std::shared_ptr<QMimeData> data);
	void offerRichPaste(not_null<const QMimeData*> data);
	void initDiscardRichDraftButton();
	void updateDiscardRichDraftVisibility();
	void setupSendMenu(
		not_null<Ui::RpWidget*> button,
		Fn<void(Api::SendOptions)> send);
	bool updateReplaceMediaButton();
	void startMediaReplace();
	void updateOuterGeometry(QRect rect);
	void paintBackground(QPainter &p, QRect full, QRect clip);

	[[nodiscard]] auto baseSendButtonType() const;
	[[nodiscard]] auto computeSendButtonType() const;
	[[nodiscard]] bool sendButtonSends() const;
	[[nodiscard]] bool submitSends() const;
	[[nodiscard]] SendMenu::Details sendMenuDetails() const;
	[[nodiscard]] SendMenu::Details saveMenuDetails() const;
	[[nodiscard]] SendMenu::Details sendButtonMenuDetails() const;
	[[nodiscard]] bool canReplyToForward() const;
	[[nodiscard]] Api::SendOptions adjustedSupportSendOptions(
		Qt::KeyboardModifiers modifiers) const;

	[[nodiscard]] auto sendContentRequests(
		SendRequestType requestType = SendRequestType::Text) const;
	void editStarsFrom(int selected = 0);

	void orderControls();
	void updateFieldPlaceholder();
	void updateSilentBroadcast();
	void editMessage(
		not_null<HistoryItem*> item,
		const TextWithTags &editData);

	void escape();
	void fieldChanged();
	[[nodiscard]] bool suppressSendAction() const;
	void toggleTabbedSelectorMode();
	void createTabbedPanel();
	void setTabbedPanel(std::unique_ptr<ChatHelpers::TabbedPanel> panel);
	void showAiComposeBox();
	void triggerAiApplyInPlace();
	[[nodiscard]] bool canSendAiComposeDirect() const;
	[[nodiscard]] bool canRewriteWithAiStyle() const;
	[[nodiscard]] auto createAiRewrite()
	-> std::unique_ptr<Controls::ComposeAiRewrite>;
	void cancelAiRewriteIfMoved(
		MsgId topicRootId,
		const Dialogs::EntryState &state);

	[[nodiscard]] bool showRecordButton() const;
	[[nodiscard]] bool showEditStarsButton() const;
	[[nodiscard]] bool showStopButton() const;
	[[nodiscard]] int shownStarsPerMessage() const;
	bool updateBotCommandShown();
	bool refreshBotMenuButton();
	bool updateLikeShown();
	[[nodiscard]] bool hasVisibleSendText() const;
	[[nodiscard]] bool hasSendableContent() const;
	[[nodiscard]] bool hideExtraButtons() const;
	[[nodiscard]] bool hasEnoughLinesForAi() const;
	[[nodiscard]] bool hasEnoughLinesForExpand() const;
	[[nodiscard]] bool textExceedsMaxSize() const;

	void cancelInlineBot();
	void stopStreamedDraft();
	void clearInlineBot();
	void inlineBotChanged();

	[[nodiscard]] bool hasSilentBroadcastToggle() const;
	[[nodiscard]] bool editStarsButtonShown() const;
	void startStarsSendEffect();
	void setupStarsSendEffectsCanvas();
	void startStarsEffect(SendStarButtonEffect event);
	void setupStarsEffectsCanvas();

	// Look in the _field for the inline bot and query string.
	[[nodiscard]] InlineBotQuery parseInlineBotQuery() const;
	void updateInlineBotQuery();

	// Request to show results in the emoji panel.
	void applyInlineBotQuery(UserData *bot, const QString &query);

	[[nodiscard]] Data::DraftKey draftKey(
		DraftType type = DraftType::Normal) const;
	[[nodiscard]] Data::DraftKey draftKeyCurrent() const;
	void saveDraft(bool delayed = false);
	void saveDraftDelayed();
	void saveDraftWithTextNow();
	void saveCloudDraft();
	void cancelPendingDraftSaves();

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
		const QString &insertTextOnCancel,
		TextUpdateEvents events);

	[[nodiscard]] Controls::DraftBinding draftBinding() const;
	void unregisterDraftSources();
	void registerDraftSource();
	void untrackThreadFieldVisibility();
	void trackThreadFieldVisibility();
	void updateFieldVisibility();
	void updateFieldDisabled();
	void changeFocusedControl();

	void checkCharsLimitation();
	[[nodiscard]] Data::Draft *cloudDraft() const;
	[[nodiscard]] bool isComposeBoxOpen() const;
	[[nodiscard]] bool hasRichDraftThreadScope() const;
	[[nodiscard]] bool isShortcutComposeEligible() const;
	[[nodiscard]] bool isWelcomeComposeEligible() const;
	[[nodiscard]] bool bypassNormalDraftHandling() const;
	[[nodiscard]] bool localDraftHeld(Data::DraftKey key) const;
	[[nodiscard]] bool hasEditDraft() const;
	[[nodiscard]] bool shouldShowRichDraftPreview() const;
	void clearRichDraft();
	[[nodiscard]] bool fieldDisabledShown() const;
	[[nodiscard]] int composeFieldHeight() const;
	void migrateFieldToRichEditor();
	void migrateScheduledFieldToRichEditor();
	void migrateShortcutFieldToRichEditor(
		BusinessShortcutId expectedShortcutId);
	void migrateWelcomeFieldToRichEditor();

	const style::ComposeControls &_st;
	ChatHelpers::ComposeFeatures _features;
	const not_null<Ui::RpWidget*> _parent;
	const not_null<QWidget*> _panelsParent;
	const std::shared_ptr<ChatHelpers::Show> _show;
	const not_null<Main::Session*> _session;

	Window::SessionController * const _regularWindow = nullptr;
	std::unique_ptr<ChatHelpers::TabbedSelector> _ownedSelector;
	const not_null<ChatHelpers::TabbedSelector*> _selector;
	rpl::event_stream<ChatHelpers::FileChosen> _stickerOrEmojiChosen;

	History *_history = nullptr;
	MsgId _topicRootId = 0;
	PeerId _monoforumPeerId = 0;
	BusinessShortcutId _shortcutId = 0;
	Fn<bool()> _showSlowmodeError;
	Fn<bool()> _showScheduleSendError;
	Fn<Api::SendAction()> _sendActionFactory;
	Fn<void(TextWithEntities, Api::SendOptions, Fn<void()>)> _sendWithText;
	rpl::variable<int> _slowmodeSecondsLeft;
	rpl::variable<bool> _sendDisabledBySlowmode;
	rpl::variable<bool> _liked;
	rpl::variable<Controls::WriteRestriction> _writeRestriction;
	rpl::variable<bool> _canSendTexts = true;
	rpl::variable<bool> _hidden;
	Mode _mode = Mode::Normal;

	const std::unique_ptr<Ui::RpWidget> _wrap;
	std::unique_ptr<Ui::RpWidget> _writeRestricted;
	rpl::event_stream<FullReplyTo> _jumpToItemRequests;

	std::optional<Ui::RoundRect> _backgroundRect;

	const std::shared_ptr<Ui::SendButton> _send;
	rpl::event_stream<bool> _sendLockBadge;
	Controls::ComposeAiButton * const _aiButton = nullptr;
	Ui::IconButton * const _sendAsFile = nullptr;
	Ui::IconButton * const _expand = nullptr;
	Ui::IconButton * const _discardRichDraft = nullptr;
	Ui::IconButton *_editStars = nullptr;
	Ui::IconButton *_like = nullptr;
	rpl::variable<int> _minStarsCount;
	std::optional<int> _chosenStarsCount;
	Ui::IconButton *_commentsShown = nullptr;
	rpl::variable<bool> _commentsShownHidden;
	Ui::RpWidget *_commentsShownNewDot = nullptr;
	Ui::IconButton *_attachToggle = nullptr;
	Ui::AbstractButton *_starsReaction = nullptr;
	std::vector<std::unique_ptr<Ui::ReactionFlyAnimation>> _starSendEffects;
	std::unique_ptr<Ui::RpWidget> _starSendEffectsCanvas;
	std::vector<std::unique_ptr<StarEffect>> _starEffects;
	std::unique_ptr<Ui::RpWidget> _starEffectsCanvas;
	std::unique_ptr<Ui::IconButton> _replaceMedia;
	const not_null<Ui::EmojiButton*> _tabbedSelectorToggle;
	rpl::variable<QString> _fieldCustomPlaceholder;
	QPointer<QWidget> _pasteToastParent;
	ChatHelpers::RichPasteOfferThrottle _richPasteOfferThrottle;
	std::shared_ptr<QMimeData> _pendingRichPaste;
	const not_null<Ui::InputField*> _field;
	std::unique_ptr<Controls::RichDraftPreview> _richDraftPreview;
	const std::unique_ptr<Controls::ComposeAiRewrite> _aiRewrite;
	base::unique_qptr<Ui::RpWidget> _fieldDisabled;
	Ui::IconButton * const _botCommandStart = nullptr;
	std::unique_ptr<BotMenuButton> _botMenu;
	PeerId _botMenuPeer = 0;
	std::unique_ptr<Ui::SendAsButton> _sendAs;
	rpl::variable<bool> _videoStreamAdmin;
	std::unique_ptr<Ui::SilentToggle> _silent;
	std::unique_ptr<Controls::TTLButton> _ttlInfo;
	base::unique_qptr<Controls::CharactersLimitLabel> _charsLimitation;
	FieldCharsCountManager _fieldCharsCountManager;
	base::unique_qptr<Ui::IconButton> _scheduled;
	base::unique_qptr<Ui::IconButton> _giftToUser;
	base::unique_qptr<Ui::IconButton> _toggleSuggestPost;
	bool _suggestPostActive = false;
	base::unique_qptr<Ui::IconButton> _botKeyboardShow;
	base::unique_qptr<Ui::IconButton> _botKeyboardHide;
	base::unique_qptr<Controls::AgentModelPill> _agentPill;
	QPointer<Ui::BoxContent> _agentConnectBox;
	rpl::variable<bool> _botCommandStartExtraGuard = true;

	std::unique_ptr<InlineBots::Layout::Widget> _inlineResults;
	std::unique_ptr<ChatHelpers::TabbedPanel> _tabbedPanel;
	std::unique_ptr<ChatHelpers::FieldAutocomplete> _autocomplete;
	std::unique_ptr<Ui::Emoji::SuggestionsController> _emojiSuggestions;

	friend class FieldHeader;
	const std::unique_ptr<FieldHeader> _header;
	const std::unique_ptr<Controls::VoiceRecordBar> _voiceRecordBar;
	std::unique_ptr<Controls::AiTooltipManager> _aiTooltipManager;
	std::unique_ptr<Controls::AiTooltipManager> _sendAsFileTooltipManager;
	std::unique_ptr<Controls::StashHintManager> _stashHintManager;
	std::unique_ptr<Ui::DropdownMenu> _attachBotsMenu;
	std::shared_ptr<Ui::ChatStyle> _chatStyle;

	const Fn<SendMenu::Details()> _sendMenuDetails;
	const Fn<SuggestOptions()> _currentSuggest;
	const Fn<void(QString)> _processShortcut;
	const Fn<bool(int)> _moderateKeyActivateCallback;
	const Fn<void(not_null<DocumentData*>)> _unavailableEmojiPasted;
	const Fn<void()> _gifCaptionRequested;

	rpl::event_stream<Api::SendOptions> _sendCustomRequests;
	rpl::event_stream<> _replyToForwardRequests;
	rpl::event_stream<Qt::KeyboardModifiers> _fieldSubmits;
	rpl::event_stream<Api::SendOptions> _scrollToMaxRequests;
	rpl::event_stream<> _cancelRequests;
	rpl::event_stream<> _replyCancelledExternally;
	rpl::event_stream<FileChosen> _fileChosen;
	rpl::event_stream<PhotoChosen> _photoChosen;
	rpl::event_stream<InlineChosen> _inlineResultChosen;
	rpl::event_stream<SendActionUpdate> _sendActionUpdates;
	rpl::event_stream<QString> _sendCommandRequests;
	rpl::event_stream<not_null<QKeyEvent*>> _scrollKeyEvents;
	rpl::event_stream<not_null<QKeyEvent*>> _editLastMessageRequests;
	rpl::event_stream<std::optional<bool>> _attachRequests;
	Fn<void(std::shared_ptr<Ui::PreparedBundle>, Api::SendOptions)> _sendAsFileConfirmed;
	Fn<SendFilesComposerReply()> _sendAsFileReplyTo;
	QPointer<SendFilesBox> _sendAsFileBox;
	Fn<void(not_null<SendFilesBox*>, Fn<void()>)> _sendAsFileSetupBox;
	rpl::event_stream<> _likeToggled;
	rpl::event_stream<ReplyNextRequest> _replyNextRequests;
	rpl::event_stream<> _replyCancelled;
	rpl::event_stream<> _focusRequests;
	rpl::event_stream<> _showScheduledRequests;
	rpl::event_stream<> _suggestPostToggleClicks;
	rpl::event_stream<> _botKeyboardToggleClicks;
	rpl::event_stream<> _commentsShownToggles;
	rpl::event_stream<StarReactionIncrement> _starsReactionIncrements;
	rpl::variable<std::vector<StarReactionTop>> _starsReactionTop;
	rpl::variable<bool> _recording;
	rpl::variable<bool> _hasSendText;

	TextUpdateEvents _textUpdateEvents = TextUpdateEvents()
		| TextUpdateEvent::SaveDraft
		| TextUpdateEvent::SendTyping;
	Dialogs::EntryState _currentDialogsEntryState;

	crl::time _saveDraftStart = 0;
	bool _saveDraftText = false;
	Data::DraftKey _draftHeldByRecording = Data::DraftKey::None();
	Data::DraftKey _draftHeldWithoutField = Data::DraftKey::None();
	FullReplyTo _replyAtFieldHold;
	Controls::DraftWriter _draftWriter;
	base::Timer _saveDraftTimer;
	base::Timer _saveCloudDraftTimer;

	UserData *_inlineBot = nullptr;
	QString _inlineBotUsername;
	bool _inlineLookingUpBot = false;
	mtpRequestId _inlineBotResolveRequestId = 0;
	bool _isInlineBot = false;
	bool _botCommandShown = false;
	bool _likeShown = false;
	Webrtc::RecordAvailability _recordAvailability = {};

	FullMsgId _editingId;
	std::shared_ptr<Data::PhotoMedia> _photoEditMedia;
	bool _canReplaceMedia = false;
	bool _canAddMedia = false;

	std::unique_ptr<Controls::WebpageProcessor> _preview;
	bool _previewShown = false;
	bool _threadFieldVisible = false;

	rpl::lifetime _historyLifetime;
	rpl::lifetime _sessionLifetime;
	rpl::lifetime _threadFieldVisibleLifetime;
	rpl::lifetime _uploaderSubscriptions;
	// Last, so the handler ends before any members it uses are destroyed.
	rpl::lifetime _recordingStateLifetime;

};

[[nodiscard]] rpl::producer<int> SlowmodeSecondsLeft(
	not_null<PeerData*> peer);
[[nodiscard]] rpl::producer<bool> SendDisabledBySlowmode(
	not_null<PeerData*> peer);

} // namespace HistoryView
