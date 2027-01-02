/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"
#include "boxes/video_editor_hint.h"
#include "data/data_msg_id.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/chat/attach/attach_send_files_way.h"
#include "ui/layers/box_content.h"

namespace style {
struct ComposeControls;
} // namespace style

namespace Ui::Text {
struct MarkedContext;
} // namespace Ui::Text

namespace Window {
class SessionController;
} // namespace Window

namespace Api {
struct SendOptions;
enum class SendType;
} // namespace Api

namespace ChatHelpers {
class TabbedPanel;
class Show;
class FieldAutocomplete;
} // namespace ChatHelpers

namespace Ui {
class Checkbox;
class RoundButton;
class InputField;
struct GroupMediaLayout;
struct PreparedBundle;
class EmojiButton;
class AlbumPreview;
class VerticalLayout;
class FlatLabel;
class PopupMenu;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace SendMenu {
struct Details;
struct Action;
} // namespace SendMenu

namespace HistoryView::Controls {
class CharactersLimitLabel;
class ComposeAiButton;
} // namespace HistoryView::Controls

namespace SendFiles {
class ReplyPillHeader;
} // namespace SendFiles

enum class SendFilesAllow {
	OnlyOne = (1 << 0),
	Photos = (1 << 1),
	Videos = (1 << 2),
	Music = (1 << 3),
	Files = (1 << 4),
	Stickers = (1 << 5),
	Gifs = (1 << 6),
	EmojiWithoutPremium = (1 << 7),
	Texts = (1 << 8),
	Voice = (1 << 9),
};
inline constexpr bool is_flag_type(SendFilesAllow) { return true; }
using SendFilesLimits = base::flags<SendFilesAllow>;

using SendFilesCheck = Fn<bool(
	const Ui::PreparedFile &file,
	bool compress,
	bool silent)>;

[[nodiscard]] SendFilesLimits DefaultLimitsForPeer(not_null<PeerData*> peer);
[[nodiscard]] SendFilesCheck DefaultCheckForPeer(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);
[[nodiscard]] SendFilesCheck DefaultCheckForPeer(
	std::shared_ptr<ChatHelpers::Show> show,
	not_null<PeerData*> peer);
void RenameFileBox(
	not_null<Ui::GenericBox*> box,
	const QString &currentName,
	bool allowExtensionEdit,
	Fn<void(QString)> apply);

using SendFilesConfirmed = Fn<void(
	std::shared_ptr<Ui::PreparedBundle>,
	Api::SendOptions,
	FullReplyTo)>;

struct SendFilesComposerReply {
	FullMsgId explicitReply;
	FullMsgId sendReply;
};

struct SendFilesStashed {
	Ui::PreparedList list;
	TextWithTags caption;
	FullReplyTo replyTo;
	FullMsgId privateReplyId;
};
using SendFilesStash = Fn<void(SendFilesStashed &&)>;

struct SendFilesBoxDescriptor {
	std::shared_ptr<ChatHelpers::Show> show;
	Ui::PreparedList list;
	TextWithTags caption;
	not_null<PeerData*> toPeer;
	SendFilesLimits limits = {};
	SendFilesCheck check;
	Api::SendType sendType = {};
	Fn<SendMenu::Details()> sendMenuDetails = nullptr;
	const style::ComposeControls *stOverride = nullptr;
	SendFilesConfirmed confirmed;
	Fn<void()> cancelled;
	FullReplyTo replyTo;
};

class SendFilesBox : public Ui::BoxContent {
public:
	enum class SendLimit {
		One,
		Many
	};
	SendFilesBox(
		QWidget*,
		not_null<Window::SessionController*> controller,
		Ui::PreparedList &&list,
		const TextWithTags &caption,
		not_null<PeerData*> toPeer,
		Api::SendType sendType,
		SendMenu::Details sendMenuDetails);
	SendFilesBox(QWidget*, SendFilesBoxDescriptor &&descriptor);

	void setConfirmedCallback(
			SendFilesConfirmed callback,
			bool cancelQueuedIfPrivateReplyGone = false) {
		_confirmedCallback = std::move(callback);
		_cancelQueuedIfPrivateReplyGone = cancelQueuedIfPrivateReplyGone;
	}
	void setCancelledCallback(Fn<void()> callback) {
		_cancelledCallback = std::move(callback);
	}
	void setStashCallbacks(Fn<bool()> check, SendFilesStash stash) {
		_stashCheck = std::move(check);
		_stashCallback = std::move(stash);
	}
	void setReplyTo(FullReplyTo replyTo);
	[[nodiscard]] FullMsgId dismissedReplyId() const {
		return _dismissedReplyId;
	}
	void setComposerReplyTo(Fn<SendFilesComposerReply()> replyTo);
	void setStashedPrivateReplyId(FullMsgId id);
	void sendWithOptions(Api::SendOptions options);
	bool addFiles(Ui::PreparedList list);

	[[nodiscard]] rpl::producer<TextWithTags> takeTextWithTagsRequests() const;

	void showFinished() override;

	~SendFilesBox();

protected:
	void prepare() override;
	void setInnerFocus() override;

	void keyPressEvent(QKeyEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void hideEvent(QHideEvent *e) override;

private:
	using MenuAction = SendMenu::Action;
	using MenuDetails = SendMenu::Details;

	class Block final {
	public:
		Block(
			not_null<QWidget*> parent,
			const style::ComposeControls &st,
			not_null<std::vector<Ui::PreparedFile>*> items,
			int from,
			int till,
			const Ui::Text::MarkedContext &captionContext,
			Fn<bool()> gifPaused,
			Ui::SendFilesWay way);
		Block(Block &&other) = default;
		Block &operator=(Block &&other) = default;

		[[nodiscard]] int fromIndex() const;
		[[nodiscard]] int tillIndex() const;
		[[nodiscard]] bool isSingleFile() const;
		[[nodiscard]] object_ptr<Ui::RpWidget> takeWidget();

		[[nodiscard]] rpl::producer<int> itemDeleteRequest() const;
		[[nodiscard]] rpl::producer<int> itemReplaceRequest() const;
		[[nodiscard]] rpl::producer<int> itemModifyRequest() const;
		[[nodiscard]] rpl::producer<int> itemRenameRequest() const;
		[[nodiscard]] rpl::producer<int> itemSelectRequest() const;
		[[nodiscard]] rpl::producer<> orderUpdated() const;

		void setSendWay(Ui::SendFilesWay way);
		void toggleSpoilers(bool enabled);
		void setSelectionMode(bool enabled);
		void setSelected(int index, bool selected);
		void applyChanges();

		[[nodiscard]] QImage generatePriceTagBackground() const;
		[[nodiscard]] bool setSingleFileDisplayName(
			const QString &displayName);
		[[nodiscard]] bool setSingleFileCaption(
			int index,
			const TextWithTags &caption);

	private:
		base::unique_qptr<Ui::RpWidget> _preview;
		not_null<std::vector<Ui::PreparedFile>*> _items;
		int _from = 0;
		int _till = 0;
		bool _isAlbum = false;
		bool _isSingleMedia = false;

	};

	void initSendWay();
	void initPreview();
	[[nodiscard]] bool hasSendMenu(const MenuDetails &details) const;
	[[nodiscard]] bool hasSpoilerMenu() const;
	[[nodiscard]] bool allWithSpoilers();
	[[nodiscard]] bool checkWithWay(
		Ui::SendFilesWay way,
		bool silent = false) const;
	[[nodiscard]] bool checkWith(
		const Ui::PreparedList &added,
		Ui::SendFilesWay way,
		bool silent = false) const;
	void addMenuButton();
	void editSecretTtl();
	void applyBlockChanges();
	void toggleSpoilers(bool enabled);
	void setSendLargePhotos(bool enabled);
	void changePrice();

	[[nodiscard]] bool hasPrice() const;
	[[nodiscard]] uint64 tagPrice() const;
	[[nodiscard]] bool hasSendLargePhotosOption() const;
	[[nodiscard]] bool canMoveCaptionInCurrentSendWay() const;
	[[nodiscard]] bool canChangePrice() const;
	void refreshPriceTag();
	[[nodiscard]] QImage preparePriceTagBg(QSize size) const;

	void refreshButtons();
	void refreshControls(bool initial = false);
	void setupSendWayControls();
	void setupCaption();
	void setupCaptionAutocomplete();

	void setupEmojiPanel();
	void updateSendWayControls();
	void updateEmojiPanelGeometry();
	void emojiFilterForGeometry(not_null<QEvent*> event);

	void preparePreview();
	void generatePreviewFrom(int fromBlock);

	void send(Api::SendOptions options, bool ctrlShiftEnter = false);
	void stash();
	[[nodiscard]] Fn<void(Api::SendOptions)> sendCallback();
	void captionResized();
	void saveSendWaySettings(bool rememberAll);

	void setupDragArea();
	void refreshTitleText();
	void updateBoxSize();
	void updateControlsGeometry();
	void updateCaptionVisibility();

	bool addFiles(
		not_null<const QMimeData*> data,
		std::optional<bool> overrideSendImagesAsPhotos = std::nullopt);
	void applySendImagesAsPhotosOverride(const Ui::PreparedList &list);
	void addFile(Ui::PreparedFile &&file);
	void pushBlock(int from, int till);

	void openDialogToAddFileToAlbum();
	void refreshAllAfterChanges(int fromItem, Fn<void()> perform = nullptr);
	void removeFileWithUndo(int index);
	void unpackArchive(int index);
	[[nodiscard]] std::vector<int> archivableIndices(bool selectedOnly) const;
	[[nodiscard]] bool hasSelection() const;
	void toggleSelection(int index);
	void updateSelectionMode();
	[[nodiscard]] bool clearSelection();
	void archiveFiles(const std::vector<int> &indices);
	[[nodiscard]] bool canArchiveAll() const;
	[[nodiscard]] bool hasArchives() const;
	void unpackArchives();
	[[nodiscard]] bool setDisplayNameInSingleFilePreview(
		int fileIndex,
		const QString &displayName);
	[[nodiscard]] bool setCaptionInSingleFilePreview(
		int fileIndex,
		const TextWithTags &caption);

	void enqueueNextPrepare();
	void addPreparedAsyncFile(Ui::PreparedFile &&file);

	void checkCharsLimitation();
	void refreshMessagesCount();

	void requestToTakeTextWithTags();
	bool validateLength(const QString &text) const;
	[[nodiscard]] bool hasEphemeralCommand() const;

	[[nodiscard]] Fn<MenuDetails()> prepareSendMenuDetails(
		const SendFilesBoxDescriptor &descriptor);
	[[nodiscard]] auto prepareSendMenuCallback()
		-> Fn<void(MenuAction, MenuDetails)>;

	[[nodiscard]] TextWithTags fieldText() const;

	const std::shared_ptr<ChatHelpers::Show> _show;
	const style::ComposeControls &_st;
	const Api::SendType _sendType = Api::SendType();

	QString _titleText;
	rpl::variable<int> _titleHeight = 0;

	Ui::PreparedList _list;
	std::optional<int> _removingIndex;
	rpl::variable<int> _messagesCount;

	SendFilesLimits _limits = {};
	Fn<MenuDetails()> _sendMenuDetails;
	Fn<void(MenuAction, MenuDetails)> _sendMenuCallback;

	not_null<PeerData*> _toPeer;
	SendFilesCheck _check;
	SendFilesConfirmed _confirmedCallback;
	Fn<void()> _cancelledCallback;
	Fn<bool()> _stashCheck;
	SendFilesStash _stashCallback;
	rpl::variable<uint64> _price = 0;
	uint64 _priceOnHide = 0;
	TimeId _secretTtl = 0;
	std::unique_ptr<Ui::RpWidget> _priceTag;
	QImage _priceTagBg;
	bool _confirmed = false;
	bool _stashed = false;
	bool _textTaken = false;
	bool _invertCaption = false;
	bool _cancelQueuedIfPrivateReplyGone = false;

	const object_ptr<Ui::InputField> _caption;
	std::unique_ptr<ChatHelpers::FieldAutocomplete> _autocomplete;
	TextWithTags _prefilledCaptionText;
	object_ptr<Ui::EmojiButton> _emojiToggle = { nullptr };
	HistoryView::Controls::ComposeAiButton *_aiButton = nullptr;
	base::unique_qptr<ChatHelpers::TabbedPanel> _emojiPanel;
	base::unique_qptr<QObject> _emojiFilter;
	using CharactersLimitLabel = HistoryView::Controls::CharactersLimitLabel;
	base::unique_qptr<CharactersLimitLabel> _charsLimitation;

	object_ptr<Ui::Checkbox> _groupFiles = { nullptr };
	object_ptr<Ui::Checkbox> _sendImagesAsPhotos = { nullptr };
	object_ptr<Ui::Checkbox> _wayRemember = { nullptr };
	VideoEditorHint _videoEditorHint;
	object_ptr<Ui::FlatLabel> _hintLabel = { nullptr };
	rpl::variable<Ui::SendFilesWay> _sendWay = Ui::SendFilesWay();

	rpl::variable<int> _footerHeight = 0;
	rpl::lifetime _dimensionsLifetime;

	std::unique_ptr<SendFiles::ReplyPillHeader> _replyHeader;
	rpl::variable<int> _replyHeaderHeight = 0;
	FullReplyTo _replyTo;
	FullMsgId _dismissedReplyId;
	FullMsgId _privateReplyId;
	FullMsgId _closedPrivateReplyId;
	Fn<SendFilesComposerReply()> _composerReplyTo;
	bool _privateReplyHiding = false;
	bool _privateReplyFromStash = false;

	object_ptr<Ui::ScrollArea> _scroll;
	QPointer<Ui::VerticalLayout> _inner;
	std::deque<Block> _blocks;
	Fn<void()> _whenReadySend;
	std::optional<Ui::PreparedFile> _preparing;

	base::unique_qptr<Ui::PopupMenu> _menu;

	QPointer<Ui::RoundButton> _send;
	QPointer<Ui::RoundButton> _addFile;

	rpl::event_stream<TextWithTags> _textWithTagsRequests;

};
