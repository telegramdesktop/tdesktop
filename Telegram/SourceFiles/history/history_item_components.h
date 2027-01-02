/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_cloud_file.h"
#include "data/data_file_origin.h"
#include "data/data_poll.h"
#include "history/history_item.h"
#include "spellcheck/spellcheck_types.h" // LanguageId.
#include "ui/chat/message_bubble.h"
#include "ui/effects/animations.h"
#include "ui/effects/ripple_animation.h"
#include "ui/empty_userpic.h"

#include <memory>

class QPainter;

struct WebPageData;
struct TodoListItem;
class DocumentData;
class PhotoData;
class ChannelData;
class VoiceSeekClickHandler;
class ReplyKeyboard;

namespace Ui {
struct ChatPaintContext;
class ChatStyle;
struct PeerUserpicView;
struct VoiceOnceParticles;
} // namespace Ui

namespace Ui::Paint {
class Blobs;
} // namespace Ui::Paint

namespace Ui::Text {
struct GeometryDescriptor;
} // namespace Ui::Text

namespace Data {
class Session;
class Story;
class SavedSublist;
struct UnavailableReason;
} // namespace Data

namespace Media::Player {
class RoundPainter;
} // namespace Media::Player

namespace Images {
struct CornersMaskRef;
} // namespace Images

namespace Iv {
struct RichPage;
struct RichQuote;
} // namespace Iv

namespace HistoryView {
class Element;
class Document;
class TranscribeButton;
} // namespace HistoryView

namespace style {
struct BotKeyboardButton;
} // namespace style

extern const char kOptionFastButtonsMode[];
[[nodiscard]] bool FastButtonsMode();

enum class SuggestionActions : uchar {
	None,
	Decline,
	AcceptAndDecline,
	GiftOfferActions,
	NoForwardsRequest,
};

struct HistoryMessageVia : RuntimeComponent<HistoryMessageVia, HistoryItem> {
	void create(not_null<Data::Session*> owner, UserId userId);
	void create(const QString &botUsername);
	void resize(int32 availw) const;

	UserData *bot = nullptr;
	QString username;
	mutable QString text;
	mutable int width = 0;
	mutable int maxWidth = 0;
	ClickHandlerPtr link;
};

struct HistoryMessageGuestChat
: RuntimeComponent<HistoryMessageGuestChat, HistoryItem> {
	void create(not_null<Data::Session*> owner, PeerId visitorId);
	void resize(int32 availw) const;

	PeerData *visitor = nullptr;
	mutable QString text;
	mutable int width = 0;
	mutable int maxWidth = 0;
	ClickHandlerPtr link;
};

struct HistoryMessageViews
: RuntimeComponent<HistoryMessageViews, HistoryItem> {
	static constexpr auto kMaxRecentRepliers = 3;

	struct Part {
		QString text;
		int textWidth = 0;
		int count = -1;
	};
	std::vector<PeerId> recentRepliers;
	Part views;
	Part replies;
	Part repliesSmall;
	ChannelId commentsMegagroupId = 0;
	MsgId commentsRootId = 0;
	MsgId commentsInboxReadTillId = 0;
	MsgId commentsMaxId = 0;
	int forwardsCount = 0;
};

struct HistoryMessageSigned
: RuntimeComponent<HistoryMessageSigned, HistoryItem> {
	QString author;
	UserData *viaBusinessBot = nullptr;
	bool isAnonymousRank = false;
};

struct HistoryMessageFromRank
: RuntimeComponent<HistoryMessageFromRank, HistoryItem> {
	QString rank;
};

struct HistoryMessageEdited
: RuntimeComponent<HistoryMessageEdited, HistoryItem> {
	TimeId date = 0;
};

struct HistoryMessageMediaForInstantView
: RuntimeComponent<HistoryMessageMediaForInstantView, HistoryItem> {
	using Item = std::variant<PhotoData*, DocumentData*>;

	QString url;
	base::flat_set<not_null<DocumentData*>> documents;
	base::flat_set<not_null<PhotoData*>> photos;
	std::vector<Item> items;
	std::vector<TextWithEntities> captions;
};

struct HistoryMessageRichPageSource
: RuntimeComponent<HistoryMessageRichPageSource, HistoryItem> {
	std::shared_ptr<const Iv::RichPage> page;
	std::shared_ptr<const Iv::RichPage> fullPage;
	base::flat_map<QByteArray, HistoryMessageMarkupButton> buttonRecords;
	std::optional<Data::FileOriginCloudDraft> draftOrigin;
	uint64 fullPageVersion = 0;
	bool canEdit = false;
};

class HiddenSenderInfo {
public:
	HiddenSenderInfo(
		const QString &name,
		bool external,
		std::optional<uint8> colorIndex = {});

	QString name;
	QString firstName;
	QString lastName;
	uint8 colorIndex = 0;
	Ui::EmptyUserpic emptyUserpic;
	mutable Data::CloudImage customUserpic;

	[[nodiscard]] static ClickHandlerPtr ForwardClickHandler();

	[[nodiscard]] const Ui::Text::String &nameText() const;
	[[nodiscard]] bool paintCustomUserpic(
		QPainter &p,
		Ui::PeerUserpicView &view,
		int x,
		int y,
		int outerWidth,
		int size) const;

	inline bool operator==(const HiddenSenderInfo &other) const {
		return name == other.name;
	}
	inline bool operator!=(const HiddenSenderInfo &other) const {
		return !(*this == other);
	}

private:
	mutable Ui::Text::String _nameText;

};

struct HistoryMessageForwarded
: RuntimeComponent<HistoryMessageForwarded, HistoryItem> {
	void create(
		const HistoryMessageVia *via,
		not_null<const HistoryItem*> item) const;
	[[nodiscard]] TextWithEntities phrase(
		const HistoryMessageVia *via,
		TextWithEntities userpic = {}) const;
	[[nodiscard]] ClickHandlerPtr sourceLink() const;

	[[nodiscard]] bool forwardOfForward() const {
		return savedFromSender || savedFromHiddenSenderInfo;
	}

	TimeId originalDate = 0;
	PeerData *originalSender = nullptr;
	std::unique_ptr<HiddenSenderInfo> originalHiddenSenderInfo;
	QString originalPostAuthor;
	QString psaType;
	MsgId originalId = 0;
	mutable Ui::Text::String text = { 1 };

	PeerData *savedFromPeer = nullptr;
	MsgId savedFromMsgId = 0;
	TimeId savedFromDate = 0;

	PeerData *savedFromSender = nullptr;
	std::unique_ptr<HiddenSenderInfo> savedFromHiddenSenderInfo;

	bool savedFromOutgoing = false;
	bool imported = false;
	bool story = false;
};

struct HistoryMessageSavedMediaData
: RuntimeComponent<HistoryMessageSavedMediaData, HistoryItem> {
	TextWithEntities text;
	HistoryTranscription transcription;
	std::unique_ptr<Data::Media> media;
};

struct HistoryMessageSaved
: RuntimeComponent<HistoryMessageSaved, HistoryItem> {
	PeerId sublistPeerId = 0;

	// This can't change after the message is created, but is required
	// frequently in reactions, so we cache the value here.
	Data::SavedSublist *savedMessagesSublist = nullptr;
};

class ReplyToMessagePointer final {
public:
	ReplyToMessagePointer(HistoryItem *item = nullptr) : _data(item) {
	}
	ReplyToMessagePointer(ReplyToMessagePointer &&other)
	: _data(base::take(other._data)) {
	}
	ReplyToMessagePointer &operator=(ReplyToMessagePointer &&other) {
		_data = base::take(other._data);
		return *this;
	}
	ReplyToMessagePointer &operator=(HistoryItem *item) {
		_data = item;
		return *this;
	}

	[[nodiscard]] bool empty() const {
		return !_data;
	}
	[[nodiscard]] HistoryItem *get() const {
		return _data;
	}
	explicit operator bool() const {
		return !empty();
	}

	[[nodiscard]] HistoryItem *operator->() const {
		return _data;
	}
	[[nodiscard]] HistoryItem &operator*() const {
		return *_data;
	}

private:
	HistoryItem *_data = nullptr;

};

class ReplyToStoryPointer final {
public:
	ReplyToStoryPointer(Data::Story *story = nullptr) : _data(story) {
	}
	ReplyToStoryPointer(ReplyToStoryPointer &&other)
	: _data(base::take(other._data)) {
	}
	ReplyToStoryPointer &operator=(ReplyToStoryPointer &&other) {
		_data = base::take(other._data);
		return *this;
	}
	ReplyToStoryPointer &operator=(Data::Story *item) {
		_data = item;
		return *this;
	}

	[[nodiscard]] bool empty() const {
		return !_data;
	}
	[[nodiscard]] Data::Story *get() const {
		return _data;
	}
	explicit operator bool() const {
		return !empty();
	}

	[[nodiscard]] Data::Story *operator->() const {
		return _data;
	}
	[[nodiscard]] Data::Story &operator*() const {
		return *_data;
	}

private:
	Data::Story *_data = nullptr;

};

struct ReplyFields {
	[[nodiscard]] ReplyFields clone(not_null<HistoryItem*> parent) const;
	[[nodiscard]] const TextWithEntities &displayQuote() const;
	[[nodiscard]] MessageHighlightId highlight() const;

	TextWithEntities quote;
	std::shared_ptr<const Iv::RichQuote> richQuote;
	std::unique_ptr<Data::Media> externalMedia;
	PeerId externalSenderId = 0;
	QString externalSenderName;
	QString externalPostAuthor;
	PeerId externalPeerId = 0;
	PeerId monoforumPeerId = 0;
	MsgId messageId = 0;
	MsgId topMessageId = 0;
	StoryId storyId = 0;
	int todoItemId = 0;
	QByteArray pollOption;
	uint32 quoteOffset : 30 = 0;
	uint32 manualQuote : 1 = 0;
	uint32 topicPost : 1 = 0;
	bool preferExternalSender = false;
};

[[nodiscard]] ReplyFields ReplyFieldsFromMTP(
	not_null<HistoryItem*> item,
	const MTPMessageReplyHeader &reply);

[[nodiscard]] FullReplyTo ReplyToFromMTP(
	not_null<History*> history,
	const MTPInputReplyTo &reply);

struct HistoryMessageReply
: RuntimeComponent<HistoryMessageReply, HistoryItem> {
	HistoryMessageReply();
	HistoryMessageReply(const HistoryMessageReply &other) = delete;
	HistoryMessageReply(HistoryMessageReply &&other) = delete;
	HistoryMessageReply &operator=(
		const HistoryMessageReply &other) = delete;
	HistoryMessageReply &operator=(HistoryMessageReply &&other);
	~HistoryMessageReply();

	void set(ReplyFields fields);

	void updateFields(
		not_null<HistoryItem*> holder,
		MsgId messageId,
		MsgId topMessageId,
		bool topicPost);
	void updateData(not_null<HistoryItem*> holder, bool force = false);

	void setInLogReplyTo(
		not_null<HistoryItem*> holder,
		not_null<HistoryItem*> message);

	// Must be called before destructor.
	void clearData(not_null<HistoryItem*> holder);

	[[nodiscard]] bool external() const;
	[[nodiscard]] bool displayAsExternal(
		not_null<HistoryItem*> holder) const;
	void itemRemoved(
		not_null<HistoryItem*> holder,
		not_null<HistoryItem*> removed);
	void storyRemoved(
		not_null<HistoryItem*> holder,
		not_null<Data::Story*> removed);

	[[nodiscard]] const ReplyFields &fields() const {
		return _fields;
	}
	[[nodiscard]] PeerId externalPeerId() const {
		return _fields.externalPeerId;
	}
	[[nodiscard]] MsgId messageId() const {
		return _fields.messageId;
	}
	[[nodiscard]] StoryId storyId() const {
		return _fields.storyId;
	}
	[[nodiscard]] MsgId topMessageId() const {
		return _fields.topMessageId;
	}
	[[nodiscard]] bool topicPost() const {
		return _fields.topicPost;
	}
	[[nodiscard]] bool manualQuote() const {
		return _fields.manualQuote;
	}
	[[nodiscard]] bool unavailable() const {
		return _unavailable;
	}
	[[nodiscard]] bool displaying() const {
		return _displaying;
	}
	[[nodiscard]] bool multiline() const {
		return _multiline;
	}

	[[nodiscard]] bool acquireResolve();

	void setTopMessageId(MsgId topMessageId);

	void refreshReplyToMedia();

	DocumentId replyToDocumentId = 0;
	WebPageId replyToWebPageId = 0;
	ReplyToMessagePointer resolvedMessage;
	ReplyToStoryPointer resolvedStory;

private:
	ReplyFields _fields;
	uint8 _unavailable : 1 = 0;
	uint8 _displaying : 1 = 0;
	uint8 _multiline : 1 = 0;
	uint8 _pendingResolve : 1 = 0;
	uint8 _requestedResolve : 1 = 0;

};

struct HistoryMessageTranslation
: RuntimeComponent<HistoryMessageTranslation, HistoryItem> {
	TextWithEntities text;
	std::shared_ptr<const Iv::RichPage> richPage;
	LanguageId to;
	bool requested = false;
	bool failed = false;
	bool used = false;
};

struct HistoryMessageTranscription
: RuntimeComponent<HistoryMessageTranscription, HistoryItem> {
	QString text;
	std::vector<Data::TranscriptionUnit> units;
};

struct HistoryMessageReplyMarkup
: RuntimeComponent<HistoryMessageReplyMarkup, HistoryItem> {
	using Button = HistoryMessageMarkupButton;

	void createForwarded(const HistoryMessageReplyMarkup &original);
	void updateData(HistoryMessageMarkupData &&markup);
	void updateSuggestControls(SuggestionActions actions);

	[[nodiscard]] bool hiddenBy(Data::Media *media) const;

	HistoryMessageMarkupData data;
	std::unique_ptr<ReplyKeyboard> inlineKeyboard;

};

class ReplyMarkupClickHandler : public ClickHandler {
public:
	ReplyMarkupClickHandler(
		not_null<Data::Session*> owner,
		int row,
		int column,
		FullMsgId context);

	QString tooltip() const override;

	void setFullDisplayed(bool full) {
		_fullDisplayed = full;
	}

	QString dragText() const override;

	// Copy to clipboard support.
	QString copyToClipboardText() const override;
	QString copyToClipboardContextItemText() const override;

	// Finds the corresponding button in the items markup struct.
	// If the button is not found it returns nullptr.
	// Note: it is possible that we will point to the different button
	// than the one was used when constructing the handler, but not a big deal.
	const HistoryMessageMarkupButton *getButton() const;

	const HistoryMessageMarkupButton *getUrlButton() const;

	// We hold only FullMsgId, not HistoryItem*, because all click handlers
	// are activated async and the item may be already destroyed.
	void setMessageId(const FullMsgId &msgId) {
		_itemId = msgId;
	}

	void onClick(ClickContext context) const override;

private:
	const not_null<Data::Session*> _owner;
	FullMsgId _itemId;
	int _row = 0;
	int _column = 0;
	bool _fullDisplayed = true;

	// Returns the full text of the corresponding button.
	QString buttonText() const;

};

class ReplyKeyboard {
private:
	struct Button;

public:
	class Style {
	public:
		Style(const style::BotKeyboardButton &st) : _st(&st) {
		}

		virtual const style::TextStyle &textStyle() const = 0;

		int buttonSkip() const;
		int buttonPadding() const;
		int buttonHeight() const;
		[[nodiscard]] virtual Images::CornersMaskRef buttonRounding(
			Ui::BubbleRounding outer,
			RectParts sides) const = 0;

		virtual void repaint(not_null<const HistoryItem*> item) const = 0;
		virtual ~Style() {
		}

	protected:
		virtual void paintButtonBg(
			QPainter &p,
			const Ui::ChatStyle *st,
			const QRect &rect,
			HistoryMessageMarkupButton::Color color,
			Ui::BubbleRounding rounding,
			float64 howMuchOver) const = 0;
		virtual void paintButtonStart(
			QPainter &p,
			const Ui::ChatStyle *st,
			HistoryMessageMarkupButton::Color color) const = 0;
		virtual void paintButtonIcon(
			QPainter &p,
			const Ui::ChatStyle *st,
			const QRect &rect,
			int outerWidth,
			HistoryMessageMarkupButton::Type type) const = 0;
		virtual void paintButtonLoading(
			QPainter &p,
			const Ui::ChatStyle *st,
			const QRect &rect,
			HistoryMessageMarkupButton::Color color,
			int outerWidth,
			Ui::BubbleRounding rounding) const = 0;
		virtual int minButtonWidth(
			HistoryMessageMarkupButton::Type type) const = 0;

	private:
		const style::BotKeyboardButton *_st;

		void paintButton(
			QPainter &p,
			const Ui::ChatStyle *st,
			int outerWidth,
			const ReplyKeyboard::Button &button,
			Ui::BubbleRounding rounding,
			bool paused) const;
		friend class ReplyKeyboard;

	};

	ReplyKeyboard(
		not_null<const HistoryItem*> item,
		std::unique_ptr<Style> &&s);
	ReplyKeyboard(const ReplyKeyboard &other) = delete;
	ReplyKeyboard &operator=(const ReplyKeyboard &other) = delete;

	bool isEnoughSpace(int width, const style::BotKeyboardButton &st) const;
	void setStyle(std::unique_ptr<Style> &&s);
	void resize(int width, int height);
	void resizeToWidth(int width);

	// what width and height will best fit this keyboard
	int naturalWidth() const;
	int naturalHeight() const;

	void paint(
		QPainter &p,
		const Ui::ChatStyle *st,
		Ui::BubbleRounding rounding,
		int outerWidth,
		const QRect &clip,
		bool paused) const;
	ClickHandlerPtr getLink(QPoint point) const;
	ClickHandlerPtr getLinkByIndex(int index) const;

	void clickHandlerActiveChanged(
		const ClickHandlerPtr &p,
		bool active);
	void clickHandlerPressedChanged(
		const ClickHandlerPtr &p,
		bool pressed,
		Ui::BubbleRounding rounding);

	void clearSelection();
	void updateMessageId();

private:
	friend class Style;
	struct Button {
		Button();
		Button(Button &&other);
		Button &operator=(Button &&other);
		~Button();

		Ui::Text::String text = { 1 };
		Ui::Text::String textWithoutIcon = { 1 };
		QRect rect;
		int characters = 0;
		float64 howMuchOver = 0.;
		HistoryMessageMarkupButton::Type type = {};
		HistoryMessageMarkupButton::Type iconType = {};
		HistoryMessageMarkupButton::Color color = {};
		bool fullDisplayed = true;
		std::shared_ptr<ReplyMarkupClickHandler> link;
		mutable std::unique_ptr<Ui::RippleAnimation> ripple;
		QSize rippleSize;
	};
	struct ButtonCoords {
		int i = 0;
		int j = 0;
	};

	[[nodiscard]] bool hasFastButtonMode() const;

	ButtonCoords findButtonCoordsByClickHandler(const ClickHandlerPtr &p);

	const not_null<const HistoryItem*> _item;
	int _width = 0;

	std::vector<std::vector<Button>> _rows;

	std::unique_ptr<Style> _st;

	ClickHandlerPtr _savedPressed;
	ClickHandlerPtr _savedActive;
	mutable QPoint _savedCoords;

};

// Special type of Component for the channel actions log.
struct HistoryMessageLogEntryOriginal
: RuntimeComponent<HistoryMessageLogEntryOriginal, HistoryItem> {
	HistoryMessageLogEntryOriginal();
	HistoryMessageLogEntryOriginal(HistoryMessageLogEntryOriginal &&other);
	HistoryMessageLogEntryOriginal &operator=(HistoryMessageLogEntryOriginal &&other);
	~HistoryMessageLogEntryOriginal();

	WebPageData *page = nullptr;

};

struct MessageFactcheck {
	TextWithEntities text;
	QString country;
	uint64 hash = 0;
	bool needCheck = false;

	[[nodiscard]] bool empty() const {
		return text.empty() && country.isEmpty() && !hash;
	}
	explicit operator bool() const {
		return !empty();
	}
};

[[nodiscard]] MessageFactcheck FromMTP(
	not_null<HistoryItem*> item,
	const tl::conditional<MTPFactCheck> &factcheck);
[[nodiscard]] MessageFactcheck FromMTP(
	not_null<Main::Session*> session,
	const tl::conditional<MTPFactCheck> &factcheck);

struct HistoryMessageFactcheck
: RuntimeComponent<HistoryMessageFactcheck, HistoryItem> {
	MessageFactcheck data;
	WebPageData *page = nullptr;
	bool requested = false;
};

struct HistoryMessageSuggestion
: RuntimeComponent<HistoryMessageSuggestion, HistoryItem> {
	std::shared_ptr<Data::UniqueGift> gift;
	CreditsAmount price;
	TimeId date = 0;
	mtpRequestId requestId = 0;
	bool accepted = false;
	bool rejected = false;
};

struct HistoryMessageRestrictions
: RuntimeComponent<HistoryMessageRestrictions, HistoryItem> {
	std::vector<Data::UnavailableReason> reasons;
};

struct HistoryServiceData
: RuntimeComponent<HistoryServiceData, HistoryItem> {
	std::vector<ClickHandlerPtr> textLinks;
};

struct HistoryServiceDependentData {
	PeerId peerId = 0;
	HistoryItem *msg = nullptr;
	ClickHandlerPtr lnk;
	MsgId msgId = 0;
	MsgId topId = 0;
	bool topicPost = false;
	bool pendingResolve = false;
	bool requestedResolve = false;
};

struct HistoryServicePinned
: RuntimeComponent<HistoryServicePinned, HistoryItem>
, HistoryServiceDependentData {
};

struct HistoryServiceClearHistory
: RuntimeComponent<HistoryServiceClearHistory, HistoryItem>
, HistoryServiceDependentData {
};

struct HistoryServiceTopicInfo
: RuntimeComponent<HistoryServiceTopicInfo, HistoryItem>
, HistoryServiceDependentData {
	QString title;
	DocumentId iconId = 0;
	bool closed = false;
	bool reopened = false;
	bool reiconed = false;
	bool renamed = false;
	bool hidden = false;
	bool unhidden = false;

	[[nodiscard]] bool created() const {
		return !closed
			&& !reopened
			&& !reiconed
			&& !renamed
			&& !hidden
			&& !unhidden;
	}
};

struct HistoryServiceTodoCompletions
: RuntimeComponent<HistoryServiceTodoCompletions, HistoryItem>
, HistoryServiceDependentData {
	std::vector<int> completed;
	std::vector<int> incompleted;
};

[[nodiscard]] TextWithEntities ComposeTodoTasksList(
	HistoryItem *itemWithList,
	const std::vector<int> &ids);

struct HistoryServiceTodoAppendTasks
: RuntimeComponent<HistoryServiceTodoAppendTasks, HistoryItem>
, HistoryServiceDependentData {
	std::vector<TodoListItem> list;
};

[[nodiscard]] TextWithEntities ComposeTodoTasksList(
	not_null<HistoryServiceTodoAppendTasks*> append);

struct HistoryServicePollAppendAnswer
: RuntimeComponent<HistoryServicePollAppendAnswer, HistoryItem>
, HistoryServiceDependentData {
	PollAnswer answer;
};

struct HistoryServicePollDeleteAnswer
: RuntimeComponent<HistoryServicePollDeleteAnswer, HistoryItem>
, HistoryServiceDependentData {
	PollAnswer answer;
};

struct HistoryServiceSuggestDecision
: RuntimeComponent<HistoryServiceSuggestDecision, HistoryItem>
, HistoryServiceDependentData {
	CreditsAmount price;
	TimeId date = 0;
	QString rejectComment;
	bool rejected = false;
	bool balanceTooLow = false;
};

enum class SuggestRefundType {
	None,
	User,
	Admin,
	Expired,
};

struct HistoryServiceSuggestFinish
: RuntimeComponent<HistoryServiceSuggestFinish, HistoryItem>
, HistoryServiceDependentData {
	CreditsAmount price;
	SuggestRefundType refundType = SuggestRefundType::None;
};

struct HistoryServiceNoForwardsRequest
: RuntimeComponent<HistoryServiceNoForwardsRequest, HistoryItem> {
	TimeId expiresAt = 0;
	mtpRequestId requestId = 0;
	bool expired = false;
	bool actionTaken = false;
};

struct HistoryServiceNoForwardsToggle
: RuntimeComponent<HistoryServiceNoForwardsToggle, HistoryItem> {
};

struct HistoryServiceCommunityAdded
: RuntimeComponent<HistoryServiceCommunityAdded, HistoryItem> {
	ChannelId communityId = 0;
	ChannelData *community = nullptr;
	rpl::lifetime lifetime;
};

struct HistoryServiceJoinedViaCommunity
: RuntimeComponent<HistoryServiceJoinedViaCommunity, HistoryItem> {
	ChannelId communityId = 0;
	ChannelData *community = nullptr;
	rpl::lifetime lifetime;
};

struct HistoryServiceGameScore
: RuntimeComponent<HistoryServiceGameScore, HistoryItem>
, HistoryServiceDependentData {
	int score = 0;
};

struct HistoryServicePayment
: RuntimeComponent<HistoryServicePayment, HistoryItem>
, HistoryServiceDependentData {
	QString slug;
	TextWithEntities amount;
	ClickHandlerPtr invoiceLink;
	bool recurringInit = false;
	bool recurringUsed = false;
	bool isCreditsCurrency = false;
};

struct HistoryServiceSameBackground
: RuntimeComponent<HistoryServiceSameBackground, HistoryItem>
, HistoryServiceDependentData {
};

struct HistoryServiceGiveawayResults
: RuntimeComponent<HistoryServiceGiveawayResults, HistoryItem>
, HistoryServiceDependentData {
};

struct HistoryServiceCustomLink
: RuntimeComponent<HistoryServiceCustomLink, HistoryItem> {
	ClickHandlerPtr link;
};

struct HistoryServicePaymentRefund
: RuntimeComponent<HistoryServicePaymentRefund, HistoryItem> {
	ClickHandlerPtr link;
	PeerData *peer = nullptr;
	QString transactionId;
	QString currency;
	uint64 amount = 0;
};

struct HistoryServiceGramTransfer
: RuntimeComponent<HistoryServiceGramTransfer, HistoryItem> {
	[[nodiscard]] QString commentText() const;

	int64 amount = 0;
	QString peerAddress;
	QString transactionId;
	QString comment;
	QString onrampProvider;
	QString failReason;
	bool commentEncrypted = false;
};

struct HistoryServiceTonConnectRequest
: RuntimeComponent<HistoryServiceTonConnectRequest, HistoryItem> {
	uint64 sessionId = 0;
	QString topic;
	QString dappName;
	TextWithEntities notificationText;
	rpl::lifetime lifetime;
	TimeId expires = 0;
	bool accepted = false;
	bool declined = false;
};

struct HistoryServiceGiftOnchainOffer
: RuntimeComponent<HistoryServiceGiftOnchainOffer, HistoryItem> {
	ClickHandlerPtr originalOfferLink;
	std::shared_ptr<Data::UniqueGift> gift;
	QString address;
	uint64 offerId = 0;
	int64 amount = 0;
	std::optional<int64> buyerRefund;
	std::optional<int64> fine;
	TimeId expiresAt = 0;
	int feeBps = 0;
	int limitedCount = 0;
	int limitedLeft = 0;
	bool accepted : 1 = false;
	bool declined : 1 = false;
	bool cancelled : 1 = false;
	bool expired : 1 = false;
	bool settled : 1 = false;
	bool buyer : 1 = false;
	bool cancelling : 1 = false;
	bool withdrawing : 1 = false;
};

enum class HistorySelfDestructType {
	Photo,
	Video,
};

struct TimeToLiveSingleView {
	friend inline auto operator<=>(
		TimeToLiveSingleView,
		TimeToLiveSingleView) = default;
	friend inline bool operator==(
		TimeToLiveSingleView,
		TimeToLiveSingleView) = default;
};

struct HistoryServiceSelfDestruct
: RuntimeComponent<HistoryServiceSelfDestruct, HistoryItem> {
	using Type = HistorySelfDestructType;

	Type type = Type::Photo;
	std::variant<TimeId, TimeToLiveSingleView> timeToLive = TimeId();
	std::variant<TimeId, TimeToLiveSingleView> destructAt = TimeId();
};

struct HistoryServiceOngoingCall
: RuntimeComponent<HistoryServiceOngoingCall, HistoryItem> {
	CallId id = 0;
	ClickHandlerPtr link;
	rpl::lifetime lifetime;
};

struct HistoryServiceChatThemeChange
: RuntimeComponent<HistoryServiceChatThemeChange, HistoryItem> {
	ClickHandlerPtr link;
};

struct HistoryServiceTTLChange
: RuntimeComponent<HistoryServiceTTLChange, HistoryItem> {
	ClickHandlerPtr link;
};

class FileClickHandler;
struct HistoryDocumentThumbed
: RuntimeComponent<HistoryDocumentThumbed, HistoryView::Document> {
	std::shared_ptr<FileClickHandler> linksavel;
	std::shared_ptr<FileClickHandler> linkopenwithl;
	std::shared_ptr<FileClickHandler> linkcancell;
	mutable QImage thumbnail;
	mutable QString link;
	mutable int linkw = 0;
	mutable Ui::BubbleRounding rounding;
	mutable bool blurred : 1 = false;
};

struct HistoryDocumentCaptioned
: RuntimeComponent<HistoryDocumentCaptioned, HistoryView::Document> {
	HistoryDocumentCaptioned();

	Ui::Text::String caption;
};

struct HistoryDocumentNamed
: RuntimeComponent<HistoryDocumentNamed, HistoryView::Document> {
	Ui::Text::String name;
};

struct HistoryDocumentVoicePlayback {
	HistoryDocumentVoicePlayback(const HistoryView::Document *that);
	~HistoryDocumentVoicePlayback();

	int32 position = 0;
	anim::value progress;
	Ui::Animations::Basic progressAnimation;

	std::unique_ptr<Ui::Paint::Blobs> blobs;
	crl::time blobsLastUpdate = 0;
	QRect blobsRect;
	int waveformWidth = 0;
};

class HistoryDocumentVoice
: public RuntimeComponent<HistoryDocumentVoice, HistoryView::Document> {
	// We don't use float64 because components should align to pointer even on 32bit systems.
	static constexpr float64 kFloatToIntMultiplier = 65536.;

public:
	HistoryDocumentVoice &operator=(HistoryDocumentVoice &&other);
	~HistoryDocumentVoice();

	void ensurePlayback(const HistoryView::Document *interfaces) const;
	void checkPlaybackFinished() const;

	mutable std::unique_ptr<HistoryDocumentVoicePlayback> playback;
	std::shared_ptr<VoiceSeekClickHandler> seekl;
	mutable int lastDurationMs = 0;

	[[nodiscard]] bool seeking() const;
	void startSeeking();
	void stopSeeking();
	[[nodiscard]] float64 seekingStart() const;
	void setSeekingStart(float64 seekingStart) const;
	[[nodiscard]] float64 seekingCurrent() const;
	void setSeekingCurrent(float64 seekingCurrent);

	std::unique_ptr<HistoryView::TranscribeButton> transcribe;
	Ui::Text::String transcribeText;
	bool transcribeCollapsed = false;
	mutable int transcribeLayoutWidth = 0;
	mutable int transcribeHeight = 0;
	mutable int transcribeShowMoreWidth = 0;
	mutable QString transcribeQuery;
	mutable Ui::Text::String transcribeExcerpt;
	mutable int transcribeExcerptFrom = 0;
	std::unique_ptr<Media::Player::RoundPainter> round;

	mutable std::unique_ptr<Ui::VoiceOnceParticles> once;

private:
	bool _seeking = false;

	mutable int _seekingStart = 0;
	mutable int _seekingCurrent = 0;

};

struct HistoryMessageSchedulePeriod
: RuntimeComponent<HistoryMessageSchedulePeriod, HistoryItem> {
	TimeId schedulePeriod = 0;
};
