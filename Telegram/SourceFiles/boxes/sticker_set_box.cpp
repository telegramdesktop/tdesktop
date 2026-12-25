/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_set_box.h"

#include "api/api_common.h"
#include "api/api_stickers_creator.h"
#include "api/api_toggling_media.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "boxes/premium_preview_box.h"
#include "boxes/share_box.h"
#include "boxes/sticker_creator_box.h"
#include "boxes/sticker_set_cover.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/stickers_list_widget.h"
#include "chat_helpers/stickers_lottie.h"
#include "chat_helpers/tabbed_panel.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/click_handler_types.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_peer_values.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "info/channel_statistics/boosts/giveaway/boost_badge.h" // InfiniteRadialAnimationWidget.
#include "inline_bots/inline_bot_result.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_animation.h"
#include "lottie/lottie_multi_player.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "media/clip/media_clip_reader.h"
#include "menu/menu_emoji_status.h"
#include "menu/menu_send.h"
#include "mtproto/sender.h"
#include "settings/sections/settings_premium.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/effects/animation_value_f.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/image/image.h"
#include "ui/image/image_location_factory.h"
#include "ui/text/custom_emoji_instance.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/menu/menu_multiline_action.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/gradient_round_button.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/cached_round_corners.h"
#include "ui/emoji_config.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_premium.h"
#include "styles/style_window.h"

#include <QtWidgets/QApplication>
#include <QtSvg/QSvgRenderer>

namespace {

constexpr auto kStickersPerRow = 5;
constexpr auto kEmojiPerRow = 8;
constexpr auto kMinRepaintDelay = crl::time(33);
constexpr auto kMinAfterScrollDelay = crl::time(33);
constexpr auto kGrayLockOpacity = 0.3;
constexpr auto kStickerMoveDuration = crl::time(200);

using Data::StickersSet;
using Data::StickersPack;
using SetFlag = Data::StickersSetFlag;
using TLStickerSet = MTPmessages_StickerSet;

[[nodiscard]] std::optional<QColor> ComputeImageColor(
		const style::icon &lockIcon,
		const QImage &frame,
		RectPart part) {
	if (frame.isNull()
		|| frame.format() != QImage::Format_ARGB32_Premultiplied) {
		return {};
	}
	auto sumRed = int64();
	auto sumGreen = int64();
	auto sumBlue = int64();
	auto sumAlpha = int64();
	const auto factor = style::DevicePixelRatio();
	const auto size = lockIcon.size() * factor;
	const auto width = std::min(frame.width(), size.width());
	const auto height = std::min(frame.height(), size.height());
	const auto radius = st::roundRadiusSmall;
	const auto skipX = (part == RectPart::TopLeft
		|| part == RectPart::Left
		|| part == RectPart::BottomLeft)
		? 0
		: (part == RectPart::Top
			|| part == RectPart::Center
			|| part == RectPart::Bottom)
		? (frame.width() - width) / 2
		: std::max(frame.width() - width - radius, 0);
	const auto skipY = (part == RectPart::TopLeft
		|| part == RectPart::Top
		|| part == RectPart::TopRight)
		? 0
		: (part == RectPart::Left
			|| part == RectPart::Center
			|| part == RectPart::Right)
		? (frame.height() - height) / 2
		: std::max(frame.height() - height - radius, 0);
	const auto perLine = frame.bytesPerLine();
	const auto addPerLine = perLine - (width * 4);
	auto bits = static_cast<const uchar*>(frame.bits())
		+ perLine * skipY
		+ sizeof(uint32) * skipX;
	for (auto y = 0; y != height; ++y) {
		for (auto x = 0; x != width; ++x) {
			sumBlue += int(*bits++);
			sumGreen += int(*bits++);
			sumRed += int(*bits++);
			sumAlpha += int(*bits++);
		}
		bits += addPerLine;
	}
	if (!sumAlpha) {
		return {};
	}
	return QColor(
		sumRed * 255 / sumAlpha,
		sumGreen * 255 / sumAlpha,
		sumBlue * 255 / sumAlpha,
		255);
}

[[nodiscard]] QColor ComputeLockColor(
		const style::icon &lockIcon,
		const QImage &frame,
		RectPart part) {
	const auto color = ComputeImageColor(lockIcon, frame, part);
	return color.value_or(st::windowSubTextFg->c);
}

void ValidatePremiumLockBg(
		const style::icon &lockIcon,
		QImage &image,
		const QImage &frame,
		RectPart part) {
	if (!image.isNull()) {
		return;
	}
	const auto factor = style::DevicePixelRatio();
	const auto size = lockIcon.size();
	image = QImage(
		size * factor,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(factor);
	auto p = QPainter(&image);
	const auto color = ComputeLockColor(lockIcon, frame, part);
	p.fillRect(
		Rect(size),
		anim::color(color, st::windowSubTextFg, kGrayLockOpacity));
	p.end();

	image = Images::Circle(std::move(image));
}

void ValidatePremiumStarFg(const style::icon &lockIcon, QImage &image) {
	if (!image.isNull()) {
		return;
	}
	const auto factor = style::DevicePixelRatio();
	const auto size = lockIcon.size();
	image = QImage(
		size * factor,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(factor);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	auto star = QSvgRenderer(u":/gui/icons/settings/star.svg"_q);
	const auto skip = size.width() / 5.;
	const auto outer = QRectF(Rect(size)) - Margins(skip);
	p.setBrush(st::premiumButtonFg);
	p.setPen(Qt::NoPen);
	star.render(&p, outer);
}

[[nodiscard]] TextForMimeData PrepareTextFromEmoji(
		not_null<DocumentData*> document) {
	const auto info = document->sticker();
	const auto text = info ? info->alt : QString();
	return {
		.expanded = text,
		.rich = {
			text,
			{
				EntityInText(
					EntityType::CustomEmoji,
					0,
					text.size(),
					Data::SerializeCustomEmojiId(document))
			},
		},
	};
}

void AddTextWithBadge(
		Ui::RoundButton *button,
		const QString &text,
		int count,
		const style::RoundButton &st,
		const style::color &badgeFg,
		const style::color &badgeBg) {
	if (!button) {
		return;
	}
	const auto countText = QString::number(count);
	const auto badgeFont = st::mainMenuBadgeFont;
	const auto badgePadding = st::dialogsUnreadPadding;
	const auto badgeHeight = st::mainMenuBadgeSize;
	const auto cap = badgeFont->metrics().capHeight();
	const auto badgeWidth = (count > 0)
		? std::max(
			badgeFont->width(countText) + 2 * badgePadding,
			badgeHeight)
		: 0;
	const auto skip = (count > 0) ? st::stickerSetBoxBadgeSkip : 0;
	const auto font = st.style.font;
	const auto textWidth = font->width(text);
	const auto baseline = st.textTop + font->ascent;
	const auto badgeTop = int(
		std::round(baseline - (badgeHeight + cap) / 2.));
	const auto content = Ui::CreateChild<Ui::RpWidget>(button);
	content->setAttribute(Qt::WA_TransparentForMouseEvents);
	content->resize(textWidth + skip + badgeWidth, st.height);
	content->show();
	base::install_event_filter(content, button, [=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Enter
			|| type == QEvent::Leave
			|| type == QEvent::MouseButtonPress
			|| type == QEvent::MouseButtonRelease) {
			content->update();
		}
		return base::EventFilterResult::Continue;
	});
	content->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(content);
		const auto active = button->isOver() || button->isDown();
		p.setFont(font);
		p.setPen(active ? st.textFgOver : st.textFg);
		p.drawText(QPointF(0., qreal(baseline)), text);
		if (badgeWidth > 0) {
			auto hq = PainterHighQualityEnabler(p);
			const auto rect = QRectF(
				textWidth + skip,
				badgeTop,
				badgeWidth,
				badgeHeight);
			const auto radius = rect.height() / 2.;
			p.setPen(Qt::NoPen);
			p.setBrush(badgeBg);
			p.drawRoundedRect(rect, radius, radius);
			p.setFont(badgeFont);
			p.setPen(badgeFg);
			const auto exact = badgeFont->metrics(
			).horizontalAdvance(countText);
			p.drawText(
				QPointF(
					rect.x() + (rect.width() - exact) / 2.,
					qreal(baseline)),
				countText);
		}
	}, content->lifetime());
	button->widthValue() | rpl::on_next([=](int width) {
		content->moveToLeft((width - content->width()) / 2, 0);
	}, content->lifetime());
}

void ChangeSetNameBox(
		not_null<Ui::GenericBox*> box,
		not_null<Data::Session*> owner,
		const StickerSetIdentifier &input,
		Fn<void(TLStickerSet)> done) {
	struct State final {
		rpl::variable<mtpRequestId> requestId = 0;
		Ui::RpWidget *saveButton = nullptr;
	};
	box->setTitle(tr::lng_stickers_box_edit_name_title());
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_stickers_box_edit_name_about(),
			st::boxLabel));
	const auto state = box->lifetime().make_state<State>();

	const auto wasName = [&] {
		const auto &sets = owner->stickers().sets();
		const auto it = sets.find(input.id);
		return (it == sets.end()) ? QString() : it->second->title;
	}();
	const auto field = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::editStickerSetNameField,
		tr::lng_stickers_context_edit_name(),
		wasName));
	field->selectAll();
	constexpr auto kMaxSetNameLength = 50;
	field->setMaxLength(kMaxSetNameLength);
	Ui::AddLengthLimitLabel(field, kMaxSetNameLength, {
		.customThreshold = kMaxSetNameLength + 1,
	});
	box->setFocusCallback([=] { field->setFocusFast(); });
	const auto close = crl::guard(box, [=] { box->closeBox(); });
	const auto save = [=, show = box->uiShow()] {
		if (state->requestId.current()) {
			return;
		}
		const auto text = field->getLastText().trimmed();
		if ((Ui::ComputeRealUnicodeCharactersCount(text) > kMaxSetNameLength)
			|| text.isEmpty()) {
			field->showError();
			return;
		}
		const auto buttonWidth = state->saveButton
			? state->saveButton->width()
			: 0;
		state->requestId = owner->session().api().request(
			MTPstickers_RenameStickerSet(
				Data::InputStickerSet(input),
				MTP_string(text))
		).done([=](const TLStickerSet &result) {
			result.match([&](const MTPDmessages_stickerSet &data) {
				owner->stickers().feedSetFull(data);
				owner->stickers().notifyUpdated(
					Data::StickersType::Stickers);
			}, [](const auto &) {
			});
			done(result);
			close();
		}).fail([=](const MTP::Error &error) {
			show->showToast(error.type());
			close();
		}).send();
		if (state->saveButton) {
			state->saveButton->resizeToWidth(buttonWidth);
		}
	};

	state->saveButton = box->addButton(
		rpl::conditional(
			state->requestId.value() | rpl::map(rpl::mappers::_1 > 0),
			rpl::single(QString()),
			tr::lng_box_done()),
		save);
	if (const auto saveButton = state->saveButton) {
		using namespace Info::Statistics;
		const auto loadingAnimation = InfiniteRadialAnimationWidget(
			saveButton,
			saveButton->height() / 2,
			&st::editStickerSetNameLoading);
		AddChildToWidgetCenter(saveButton, loadingAnimation);
		loadingAnimation->showOn(
			state->requestId.value() | rpl::map(rpl::mappers::_1 > 0));
	}
	box->addButton(tr::lng_cancel(), [=] {
		owner->session().api().request(state->requestId.current()).cancel();
		close();
	});
}

} // namespace

StickerPremiumMark::StickerPremiumMark(
	not_null<Main::Session*> session,
	const style::icon &lockIcon,
	RectPart part)
: _lockIcon(lockIcon)
, _part(part) {
	style::PaletteChanged(
	) | rpl::on_next([=] {
		_lockGray = QImage();
		_star = QImage();
	}, _lifetime);

	Data::AmPremiumValue(
		session
	) | rpl::on_next([=](bool premium) {
		_premium = premium;
	}, _lifetime);
}

void StickerPremiumMark::paint(
		QPainter &p,
		const QImage &frame,
		QImage &backCache,
		QPoint position,
		QSize singleSize,
		int outerWidth) {
	validateLock(frame, backCache);
	const auto &bg = frame.isNull() ? _lockGray : backCache;
	const auto factor = style::DevicePixelRatio();
	const auto radius = st::roundRadiusSmall;
	const auto shiftX = (_part == RectPart::Center)
		? (singleSize.width() - (bg.width() / factor)) / 2
		: (singleSize.width() - (bg.width() / factor) - radius);
	const auto shiftY = (_part == RectPart::Center)
		? (singleSize.height() - (bg.height() / factor)) / 2
		: (singleSize.height() - (bg.height() / factor) - radius);
	const auto point = position + QPoint(shiftX, shiftY);
	p.drawImage(point, bg);
	if (_premium && _part != RectPart::Center) {
		validateStar();
		p.drawImage(point, _star);
	} else {
		_lockIcon.paint(p, point, outerWidth);
	}
}

void StickerPremiumMark::validateLock(
		const QImage &frame,
		QImage &backCache) {
	auto &image = frame.isNull() ? _lockGray : backCache;
	ValidatePremiumLockBg(_lockIcon, image, frame, _part);
}

void StickerPremiumMark::validateStar() {
	ValidatePremiumStarFg(_lockIcon, _star);
}

class StickerSetBox::Inner final : public Ui::RpWidget {
public:
	Inner(
		QWidget *parent,
		std::shared_ptr<ChatHelpers::Show> show,
		const StickerSetIdentifier &set,
		Data::StickersType type);

	[[nodiscard]] bool loaded() const;
	[[nodiscard]] bool notInstalled() const;
	[[nodiscard]] bool premiumEmojiSet() const;
	[[nodiscard]] bool official() const;
	[[nodiscard]] rpl::producer<TextWithEntities> title() const;
	[[nodiscard]] QString shortName() const;
	[[nodiscard]] bool isEmojiSet() const;
	[[nodiscard]] uint64 setId() const;
	[[nodiscard]] StickerSetIdentifier setIdentifier() const;
	[[nodiscard]] int count() const {
		return int(_pack.size());
	}

	// Hit testing yields an index into _elements, which skips the premium
	// stickers an account that cannot get premium must not see. _pack keeps
	// them, so the two are not the same index space and a visible position
	// must never be used to look into _pack.
	[[nodiscard]] DocumentData *elementDocument(int index) const {
		return (index >= 0 && index < int(_elements.size()))
			? _elements[index].document.get()
			: nullptr;
	}

	void install();
	void showPreviewForDocument(DocumentId documentId);
	[[nodiscard]] rpl::producer<uint64> setInstalled() const;
	[[nodiscard]] rpl::producer<uint64> setArchived() const;
	[[nodiscard]] rpl::producer<> updateControls() const;

	void setReorderState(bool enabled);
	[[nodiscard]] bool reorderState() const {
		return _dragging.enabled;
	}

	[[nodiscard]] rpl::producer<Error> errors() const;

	void archiveStickers();

	[[nodiscard]] Data::StickersType setType() const;

	[[nodiscard]] bool amSetCreator() const {
		return _amSetCreator;
	}

	void applySet(const TLStickerSet &set);
	void chooseCover() { _cover.chooseImage(); }
	void setOuterContainer(
		QPointer<QWidget> container,
		Fn<int()> boxTop);

	~Inner();

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Element {
		not_null<DocumentData*> document;
		std::shared_ptr<Data::DocumentMedia> documentMedia;
		Lottie::Animation *lottie = nullptr;
		Media::Clip::ReaderPointer webm;
		Ui::Text::CustomEmoji *emoji = nullptr;
		Ui::Animations::Simple overAnimation;

		mutable QImage premiumLock;
	};

	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override;

	[[nodiscard]] Ui::MessageSendingAnimationFrom messageSentAnimationInfo(
		int index,
		not_null<DocumentData*> document) const;
	[[nodiscard]] QSize boundingBoxSize() const;

	void paintSticker(
		QPainter &p,
		int index,
		QPoint position,
		bool paused,
		crl::time now) const;
	void shakeTransform(
		QPainter &p,
		int index,
		QPoint position,
		crl::time now) const;
	void setupLottie(int index);
	void setupWebm(int index);
	void clipCallback(
		Media::Clip::Notification notification,
		not_null<DocumentData*> document,
		int index);
	void setupEmoji(int index);
	[[nodiscard]] not_null<Ui::Text::CustomEmoji*> resolveCustomEmoji(
		not_null<DocumentData*> document);
	void customEmojiRepaint();

	void updateSelected();
	void setSelected(int selected);
	void startOverAnimation(int index, float64 from, float64 to);
	[[nodiscard]] int stickerFromGlobalPos(const QPoint &p) const;

	[[nodiscard]] bool hasAddCell() const;
	[[nodiscard]] int totalCellsCount() const;
	[[nodiscard]] QRect addCellRect() const;
	[[nodiscard]] bool addCellFromGlobalPos(const QPoint &p) const;
	void setAddCellHovered(bool hovered);
	void paintAddCell(QPainter &p) const;
	void showAddMenu(QPoint globalPos);
	void startAddExistingStickerFlow();
	void startCreateNewStickerFlow();
	void startAddExistingEmojiFlow();
	void startCreateNewEmojiFlow();
	void startAdaptStickerToEmojiFlow();
	void adaptGifToSet(not_null<DocumentData*> document);
	void handleChosenGifs(not_null<ChatHelpers::TabbedPanel*> panel);
	[[nodiscard]] ChatHelpers::TabbedPanel *createPickerPanel(
		ChatHelpers::TabbedSelector::Mode mode,
		uint64 excludeSetId);

	void installDone(const MTPmessages_StickerSetInstallResult &result);

	void requestReorder(not_null<DocumentData*> document, int index);
	void fillDeleteStickerBox(not_null<Ui::GenericBox*> box, int index);

	void chosen(
		int index,
		not_null<DocumentData*> sticker,
		Api::SendOptions options);

	[[nodiscard]] QPoint posFromIndex(int index) const;
	[[nodiscard]] bool isDraggedAnimating() const;

	not_null<Lottie::MultiPlayer*> getLottiePlayer();

	void showPreview();
	void showPreviewAt(QPoint globalPos);

	void updateItems();
	void repaintItems(crl::time now = 0);

	const std::shared_ptr<ChatHelpers::Show> _show;
	const not_null<Main::Session*> _session;

	MTP::Sender _api;
	std::vector<Element> _elements;
	std::unique_ptr<Lottie::MultiPlayer> _lottiePlayer;

	base::flat_map<
		not_null<DocumentData*>,
		std::unique_ptr<Ui::Text::CustomEmoji>> _customEmoji;
	bool _repaintScheduled = false;

	StickersPack _pack;
	base::flat_map<EmojiPtr, StickersPack> _emoji;
	bool _loaded = false;
	uint64 _setId = 0;
	uint64 _setAccessHash = 0;
	uint64 _setHash = 0;
	DocumentId _setThumbnailDocumentId = 0;
	QString _setTitle;
	QString _setShortName;
	int _setCount = 0;
	Data::StickersSetFlags _setFlags;
	int _rowsCount = 0;
	int _perRow = 0;
	QSize _singleSize;
	TimeId _setInstallDate = 0;
	StickerType _setThumbnailType = StickerType::Webp;
	ImageWithLocation _setThumbnail;
	bool _amSetCreator = false;

	struct {
		bool enabled = false;
		int index = -1;
		int lastSelected = -1;
		QPoint point;
	} _dragging;
	Ui::Animations::Basic _shakeAnimation;
	std::deque<Fn<void()>> _reorderRequests;
	std::optional<MTP::Sender> _apiReorder;

	struct ShiftAnimation final {
		Ui::Animations::Simple animation;
		Ui::Animations::Simple yAnimation;
		int shift = 0;
	};
	base::flat_map<int, ShiftAnimation> _shiftAnimations;

	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;
	mutable StickerPremiumMark _premiumMark;

	int _visibleTop = 0;
	int _visibleBottom = 0;
	crl::time _lastScrolledAt = 0;
	crl::time _lastUpdatedAt = 0;
	base::Timer _updateItemsTimer;

	StickerSetIdentifier _input;
	StickerSetCover _cover;
	QMargins _padding;

	mtpRequestId _installRequest = 0;

	int _selected = -1;
	bool _addCellHovered = false;
	bool _addCellPressed = false;

	base::Timer _previewTimer;
	int _previewShown = -1;
	DocumentId _previewDocumentId = 0;
	bool _previewLocked = false;

	base::unique_qptr<Ui::PopupMenu> _menu;
	base::unique_qptr<ChatHelpers::TabbedPanel> _pickerPanel;
	QPointer<QWidget> _outerContainer;
	Fn<int()> _pickerBoxTop;

	rpl::event_stream<uint64> _setInstalled;
	rpl::event_stream<uint64> _setArchived;
	rpl::event_stream<> _updateControls;
	rpl::event_stream<Error> _errors;

};

StickerSetBox::StickerSetBox(
	QWidget *parent,
	std::shared_ptr<ChatHelpers::Show> show,
	const StickerSetIdentifier &set,
	Data::StickersType type,
	DocumentId previewDocumentId)
: _show(std::move(show))
, _session(&_show->session())
, _set(set)
, _type(type)
, _previewDocumentId(previewDocumentId) {
}

StickerSetBox::StickerSetBox(
	QWidget *parent,
	std::shared_ptr<ChatHelpers::Show> show,
	not_null<Data::StickersSet*> set,
	bool startEditing)
: StickerSetBox(parent, std::move(show), set->identifier(), set->type()) {
	_startEditing = startEditing;
}

base::weak_qptr<Ui::BoxContent> StickerSetBox::Show(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document,
		DocumentId previewDocumentId) {
	if (const auto sticker = document->sticker()) {
		if (sticker->set) {
			auto box = Box<StickerSetBox>(
				show,
				sticker->set,
				sticker->setType,
				previewDocumentId);
			const auto result = base::make_weak(box.data());
			show->showBox(std::move(box));
			return result;
		}
	}
	return nullptr;
}

void StickerSetBox::prepare() {
	setStyle(st::stickerSetBox);
	setTitle(tr::lng_contacts_loading());

	_inner = setInnerWidget(
		object_ptr<Inner>(this, _show, _set, _type),
		st::stickersScroll);
	_inner->setOuterContainer(getDelegate()->outerContainer(), [=] {
		const auto layer = parentWidget();
		const auto container = getDelegate()->outerContainer();
		return (layer && container)
			? container->mapFromGlobal(layer->mapToGlobal(QPoint())).y()
			: 0;
	});
	if (const auto previewId = base::take(_previewDocumentId)) {
		_inner->showPreviewForDocument(previewId);
	}
	_session->data().stickers().updated(
		_type
	) | rpl::on_next([=] {
		updateButtons();
	}, lifetime());

	setDimensions(
		st::boxWideWidth,
		(_type == Data::StickersType::Emoji
			? st::emojiSetMaxHeight
			: st::stickersMaxHeight));

	updateTitleAndButtons();

	_inner->updateControls(
	) | rpl::on_next([=] {
		updateTitleAndButtons();
	}, lifetime());

	_inner->setInstalled(
	) | rpl::on_next([=](uint64 setId) {
		if (_inner->setType() == Data::StickersType::Masks) {
			showToast({
				.text = { tr::lng_masks_installed(tr::now) },
				.iconLottie = u"toast/contact_check"_q,
				.iconLottieSize = st::toastLottieIconSize,
			});
		} else if (_inner->setType() == Data::StickersType::Emoji) {
			auto &stickers = _session->data().stickers();
			stickers.notifyEmojiSetInstalled(setId);
		} else if (_inner->setType() == Data::StickersType::Stickers) {
			auto &stickers = _session->data().stickers();
			stickers.notifyStickerSetInstalled(setId);
		}
		closeBox();
	}, lifetime());

	_inner->errors(
	) | rpl::on_next([=](Error error) {
		handleError(error);
	}, lifetime());

	_inner->setArchived(
	) | rpl::on_next([=](uint64 setId) {
		const auto type = _inner->setType();
		showToast((type == Data::StickersType::Masks)
			? tr::lng_masks_has_been_archived(tr::now)
			: tr::lng_stickers_has_been_archived(tr::now));
		_session->data().stickers().archiveLocally(setId);

		closeBox();
	}, lifetime());

	boxClosing(
	) | rpl::on_next([show = _show] {
		if (const auto window = show->resolveWindow()) {
			window->widget()->hideMediaPreview();
		}
	}, lifetime());
}

void StickerSetBox::addStickers() {
	_inner->install();
}

void StickerSetBox::copyStickersLink() {
	const auto part = _inner->isEmojiSet() ? u"addemoji"_q : u"addstickers"_q;
	const auto url = _session->createInternalLinkFull(
		part + '/' + _inner->shortName());
	TextUtilities::SetClipboardText(TextForMimeData::Simple(url));
}

void StickerSetBox::handleError(Error error) {
	const auto guard = gsl::finally(crl::guard(this, [=] {
		closeBox();
	}));

	switch (error) {
	case Error::NotFound:
		_show->showBox(
			Ui::MakeInformBox(tr::lng_stickers_not_found(tr::now)));
		break;
	default: Unexpected("Error in StickerSetBox::handleError.");
	}
}

void StickerSetBox::updateTitleAndButtons() {
	if (_inner->loaded()
		&& base::take(_startEditing)
		&& _inner->amSetCreator()) {
		_inner->setReorderState(true);
	}
	setTitle(_inner->title());
	updateButtons();
}

void StickerSetBox::updateButtons() {
	clearButtons();
	addTopButton(st::boxTitleClose, [=] { closeBox(); });
	if (_inner->reorderState()) {
		addButton(tr::lng_box_done(), [=] {
			_inner->setReorderState(false);
			updateButtons();
		})->setFullRadius(true);
	} else if (_inner->loaded()) {
		const auto type = _inner->setType();
		const auto share = [=] {
			const auto part = _inner->isEmojiSet()
				? u"addemoji"_q
				: u"addstickers"_q;
			FastShareLink(
				_show,
				_session->createInternalLinkFull(
					part + '/' + _inner->shortName()));
		};
		const auto copyLink = [=] {
			copyStickersLink();
			const auto text = (type == Data::StickersType::Emoji)
				? tr::lng_stickers_copied_emoji(tr::now)
				: tr::lng_stickers_copied(tr::now);
			showToast({
				.text = { text },
				.iconLottie = u"toast/voip_invite"_q,
				.iconLottieSize = st::toastLottieIconSize,
			});
		};
		const auto fillSetCreatorMenu = [&] {
			using Filler = Fn<void(not_null<Ui::PopupMenu*>)>;
			if (!_inner->amSetCreator()) {
				return Filler(nullptr);
			}
			const auto data = &_session->data();
			return Filler([=, show = _show, set = _set](
					not_null<Ui::PopupMenu*> menu) {
				const auto done = [inner = _inner](const TLStickerSet &set) {
					if (const auto raw = inner.data()) {
						raw->applySet(set);
					}
				};
				if (_inner->setType() != Data::StickersType::Emoji) {
					menu->addAction(
						tr::lng_sticker_cover_change(tr::now),
						[=] { _inner->chooseCover(); },
						&st::menuIconPhoto);
				}
				menu->addAction(
					tr::lng_stickers_context_edit_name(tr::now),
					[=] {
						show->showBox(Box(ChangeSetNameBox, data, set, done));
					},
					&st::menuIconEdit);
				menu->addAction(
					tr::lng_stickers_context_reorder(tr::now),
					[=] {
						_inner->setReorderState(true);
						updateButtons();
					},
					&st::menuIconReorder);
			});
		}();
		const auto fillSetCreatorFooter = [&] {
			using Filler = Fn<void(not_null<Ui::PopupMenu*>)>;
			if (!_inner->amSetCreator()) {
				return Filler(nullptr);
			}
			const auto data = &_session->data();
			const auto set = _inner->setIdentifier();
			const auto type = _inner->setType();
			return Filler([=, show = _show](not_null<Ui::PopupMenu*> menu) {
				const auto weak = base::weak_qptr<StickerSetBox>(this);
				const auto deleteEveryone = [=] {
					const auto confirm = [=](Fn<void()> close) {
						Api::DeleteStickerSet(
							&data->session(),
							set,
							type,
							[=] {
								if (const auto strong = weak.get()) {
									strong->closeBox();
								}
							},
							[=](const QString &error) {
								show->showToast(error);
							});
						close();
					};
					show->showBox(Ui::MakeConfirmBox({
						.text = tr::lng_stickers_delete_pack_sure(tr::now),
						.confirmed = confirm,
						.confirmText
							= tr::lng_stickers_remove_pack_confirm(),
						.confirmStyle = &st::attentionBoxButton,
					}));
				};
				const auto deleteSelf = [show, inner = _inner] {
					const auto raw = inner.data();
					if (!raw) {
						return;
					}
					auto box = ChatHelpers::MakeConfirmRemoveSetBox(
						&show->session(),
						st::boxLabel,
						raw->setId());
					if (box) {
						show->showBox(std::move(box));
					}
				};
				const auto deleteAction = menu->addAction(
					base::make_unique_q<Ui::Menu::Action>(
						menu->menu(),
						st::menuWithIconsAttention,
						tr::lng_stickers_context_delete_pack(tr::now),
						nullptr,
						&st::menuIconDeleteAttention,
						&st::menuIconDeleteAttention));
				const auto sub = menu->ensureSubmenu(
					deleteAction,
					st::popupMenuWithIcons);
				const auto addSub = Ui::Menu::CreateAddActionCallback(sub);
				addSub({
					.text = tr::lng_stickers_context_delete_pack_everyone(
						tr::now),
					.handler = deleteEveryone,
					.icon = &st::menuIconDeleteAttention,
					.isAttention = true,
				});
				sub->addAction(
					tr::lng_stickers_context_delete_pack_self(tr::now),
					deleteSelf,
					&st::menuIconRemove);
				menu->addSeparator(&st::expandedMenuSeparator);
				auto item = base::make_unique_q<Ui::Menu::MultilineAction>(
					menu->menu(),
					st::defaultMenu,
					st::historyHasCustomEmoji,
					QPoint(
						st::defaultMenu.itemPadding.left(),
						st::defaultMenu.itemPadding.top()),
					tr::lng_stickers_bot_more_options(
						tr::now,
						lt_bot,
						Ui::Text::Colorized(tr::bold(u"@stickers"_q)),
						Ui::Text::RichLangValue));
				item->clicks(
				) | rpl::on_next([] {
					UrlClickHandler::Open(u"https://t.me/stickers"_q);
				}, item->lifetime());
				menu->addAction(std::move(item));
			});
		}();
		if (_inner->notInstalled()) {
			if (!_session->premium()
				&& _session->premiumPossible()
				&& _inner->premiumEmojiSet()) {
				const auto &st = st::premiumPreviewDoubledLimitsBox;
				setStyle(st);
				auto button = CreateUnlockButton(
					this,
					tr::lng_premium_unlock_emoji());
				button->resizeToWidth(st::boxWideWidth
					- st.buttonPadding.left()
					- st.buttonPadding.left());
				button->setClickedCallback([=] {
					if (const auto window = _show->resolveWindow()) {
						Settings::ShowPremium(window, u"animated_emoji"_q);
					}
				});
				addButton(std::move(button));
			} else {
				const auto addText = ((type == Data::StickersType::Emoji)
					? tr::lng_stickers_add_emoji
					: (type == Data::StickersType::Masks)
					? tr::lng_stickers_add_masks
					: tr::lng_stickers_add_pack)(tr::now);
				const auto add = addButton(
					rpl::single(QString()),
					[=] { addStickers(); });
				add->setFullRadius(true);
				AddTextWithBadge(
					add.data(),
					addText,
					_inner->count(),
					st::stickerSetBox.button,
					st::activeButtonBg,
					st::activeButtonFg);
			}
		} else if (_inner->amSetCreator()) {
			auto editText = ((type == Data::StickersType::Emoji)
				? tr::lng_custom_emoji_edit_pack_button
				: (type == Data::StickersType::Masks)
				? tr::lng_masks_edit_pack_button
				: tr::lng_stickers_edit_pack_button)();
			addButton(std::move(editText), [=] {
				_inner->setReorderState(true);
				updateButtons();
			})->setFullRadius(true);
		} else if (_inner->official()) {
			addButton(
				tr::lng_about_done(),
				[=] { closeBox(); })->setFullRadius(true);
		} else {
			const auto removeText = ((type == Data::StickersType::Emoji)
				? tr::lng_custom_emoji_remove_pack_button
				: (type == Data::StickersType::Masks)
				? tr::lng_masks_remove_pack_button
				: tr::lng_stickers_remove_pack_button)(tr::now);
			const auto remove = addButton(rpl::single(QString()), [=] {
				const auto session = &_show->session();
				auto box = ChatHelpers::MakeConfirmRemoveSetBox(
					session,
					st::boxLabel,
					_inner->setId());
				if (box) {
					_show->showBox(std::move(box));
				}
			}, st::stickerSetBoxRemoveButton);
			remove->setFullRadius(true);
			AddTextWithBadge(
				remove.data(),
				removeText,
				_inner->count(),
				st::stickerSetBoxRemoveButton,
				st::activeButtonFg,
				st::attentionButtonFg);
		}
		if (!_inner->shortName().isEmpty()) {
			const auto installed = !_inner->notInstalled();
			const auto top = addTopButton(st::stickerSetBoxMenu);
			using MenuPointer = base::unique_qptr<Ui::PopupMenu>;
			const auto menu = top->lifetime().make_state<MenuPointer>();
			top->setClickedCallback([=] {
				*menu = base::make_unique_q<Ui::PopupMenu>(
					top,
					st::popupMenuWithIcons);
				const auto raw = menu->get();
				raw->addAction(
					((type == Data::StickersType::Emoji)
						? tr::lng_stickers_share_emoji
						: (type == Data::StickersType::Masks)
						? tr::lng_stickers_share_masks
						: tr::lng_stickers_share_pack)(tr::now),
					share,
					&st::menuIconShare);
				raw->addAction(
					tr::lng_context_copy_link(tr::now),
					copyLink,
					&st::menuIconCopy);
				if (fillSetCreatorMenu) {
					fillSetCreatorMenu(raw);
				}
				if (installed && type != Data::StickersType::Emoji) {
					raw->addAction(
						((type == Data::StickersType::Masks)
							? tr::lng_masks_archive_pack(tr::now)
							: tr::lng_stickers_archive_pack(tr::now)),
						[=] { _inner->archiveStickers(); },
						&st::menuIconArchive);
				}
				if (fillSetCreatorFooter) {
					fillSetCreatorFooter(raw);
				}
				raw->setForcedOrigin(
					Ui::PanelAnimation::Origin::TopRight);
				top->setForceRippled(true);
				raw->setDestroyedCallback([top] {
					crl::on_main(top, [top] {
						if (const auto strong = top.data()) {
							strong->setForceRippled(false);
						}
					});
				});
				const auto position = QPoint(
					top->width(),
					top->height() - st::lineWidth * 3);
				raw->popup(top->mapToGlobal(position));
				return true;
			});
		}
	}
	update();
}

void StickerSetBox::resizeEvent(QResizeEvent *e) {
	BoxContent::resizeEvent(e);
	_inner->resize(width(), _inner->height());
}

StickerSetBox::Inner::Inner(
	QWidget *parent,
	std::shared_ptr<ChatHelpers::Show> show,
	const StickerSetIdentifier &set,
	Data::StickersType type)
: RpWidget(parent)
, _show(std::move(show))
, _session(&_show->session())
, _api(&_session->mtp())
, _setId(set.id)
, _setAccessHash(set.accessHash)
, _setShortName(set.shortName)
, _pathGradient(std::make_unique<Ui::PathShiftGradient>(
	st::windowBgRipple,
	st::windowBgOver,
	[=] { repaintItems(); }))
, _premiumMark(_session, st::stickersPremiumLock)
, _updateItemsTimer([=] { updateItems(); })
, _input(set)
, _cover(_show, set, [=](const TLStickerSet &result) { applySet(result); })
, _padding((type == Data::StickersType::Emoji)
	? st::emojiSetPadding
	: st::stickersPadding)
, _previewTimer([=] { showPreview(); }) {
	setAttribute(Qt::WA_OpaquePaintEvent);

	_api.request(MTPmessages_GetStickerSet(
		Data::InputStickerSet(_input),
		MTP_int(0) // hash
	)).done([=](const TLStickerSet &result) {
		applySet(result);
	}).fail([=] {
		_loaded = true;
		_errors.fire(Error::NotFound);
	}).send();

	_session->api().updateStickers();

	_session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		updateItems();
	}, lifetime());

	setMouseTracking(true);
}

void StickerSetBox::Inner::applySet(const TLStickerSet &set) {
	_pack.clear();
	_emoji.clear();
	_elements.clear();
	_selected = -1;
	setCursor(style::cur_default);
	const auto owner = &_session->data();
	const auto premiumPossible = _session->premiumPossible();
	set.match([&](const MTPDmessages_stickerSet &data) {
		const auto &documents = data.vdocuments().v;
		_pack.reserve(documents.size());
		_elements.reserve(documents.size());
		for (const auto &item : documents) {
			const auto document = owner->processDocument(item);
			const auto sticker = document->sticker();
			if (!sticker) {
				continue;
			}
			_pack.push_back(document);
			if (!document->isPremiumSticker() || premiumPossible) {
				_elements.push_back({
					document,
					document->createMediaView(),
				});
			}
		}
		for (const auto &pack : data.vpacks().v) {
			const auto &packData = pack.data();
			const auto emoji = Ui::Emoji::Find(qs(packData.vemoticon()));
			if (!emoji) {
				continue;
			}
			const auto &ids = packData.vdocuments().v;
			auto stickers = StickersPack();
			stickers.reserve(ids.size());
			for (const auto &id : ids) {
				const auto document = owner->document(id.v);
				if (document->sticker()) {
					stickers.push_back(document);
				}
			}
			_emoji[emoji->original()] = std::move(stickers);
		}

		const auto &setData = data.vset().data();
		_setTitle = owner->stickers().getSetTitle(setData);
		_setShortName = qs(setData.vshort_name());
		_setId = setData.vid().v;
		_setAccessHash = setData.vaccess_hash().v;
		_setHash = setData.vhash().v;
		_setCount = setData.vcount().v;
		_setFlags = Data::ParseStickersSetFlags(setData);
		_setInstallDate = setData.vinstalled_date().value_or(0);
		_setThumbnailDocumentId
			= setData.vthumb_document_id().value_or_empty();
		_amSetCreator = setData.is_creator();
		_setThumbnail = Data::PickStickersSetThumbnail(
			_session,
			setData,
			_setThumbnailType);
		const auto &sets = owner->stickers().sets();
		const auto it = sets.find(_setId);
		if (it != sets.cend()) {
			const auto set = it->second.get();
			const auto clientFlags = set->flags
				& (SetFlag::Featured
					| SetFlag::NotLoaded
					| SetFlag::Unread
					| SetFlag::Special
					| SetFlag::Installed);
			_setFlags |= clientFlags;
			set->flags = _setFlags;
			set->installDate = _setInstallDate;
			set->stickers = _pack;
			set->emoji = _emoji;
			set->setThumbnail(_setThumbnail, _setThumbnailType);
		}
	}, [&](const MTPDmessages_stickerSetNotModified &) {
		LOG(("API Error: Unexpected messages.stickerSetNotModified."));
	});

	if (_pack.isEmpty()) {
		_errors.fire(Error::NotFound);
		return;
	}
	_loaded = true;
	_perRow = isEmojiSet() ? kEmojiPerRow : kStickersPerRow;
	_singleSize = isEmojiSet() ? st::emojiSetSize : st::stickersSize;
	_rowsCount = (totalCellsCount() + _perRow - 1) / _perRow;

	resize(
		_padding.left() + _perRow * _singleSize.width(),
		_padding.top()
			+ _rowsCount * _singleSize.height()
			+ _padding.bottom());

	if (const auto previewId = base::take(_previewDocumentId)) {
		showPreviewForDocument(previewId);
	}
	updateSelected();
	_updateControls.fire({});
}

rpl::producer<uint64> StickerSetBox::Inner::setInstalled() const {
	return _setInstalled.events();
}

rpl::producer<uint64> StickerSetBox::Inner::setArchived() const {
	return _setArchived.events();
}

rpl::producer<> StickerSetBox::Inner::updateControls() const {
	return _updateControls.events();
}

rpl::producer<StickerSetBox::Error> StickerSetBox::Inner::errors() const {
	return _errors.events();
}

void StickerSetBox::Inner::setReorderState(bool enabled) {
	_dragging.enabled = enabled;
	if (enabled) {
		_shakeAnimation.init([=] { update(); });
		_shakeAnimation.start();
	} else {
		_shakeAnimation.stop();
		update();
	}
}

Data::StickersType StickerSetBox::Inner::setType() const {
	return (_setFlags & SetFlag::Emoji)
		? Data::StickersType::Emoji
		: (_setFlags & SetFlag::Masks)
		? Data::StickersType::Masks
		: Data::StickersType::Stickers;
}

void StickerSetBox::Inner::installDone(
		const MTPmessages_StickerSetInstallResult &result) {
	auto &stickers = _session->data().stickers();
	auto &sets = stickers.setsRef();
	const auto type = setType();

	const auto wasArchived = (_setFlags & SetFlag::Archived);
	if (wasArchived && type != Data::StickersType::Emoji) {
		auto &archived = (type == Data::StickersType::Masks)
			? stickers.archivedMaskSetsOrderRef()
			: stickers.archivedSetsOrderRef();
		const auto index = archived.indexOf(_setId);
		if (index >= 0) {
			archived.removeAt(index);
		}
	}
	_setInstallDate = base::unixtime::now();
	_setFlags &= ~SetFlag::Archived;
	_setFlags |= SetFlag::Installed;
	auto it = sets.find(_setId);
	const auto wasArchivedInCache = (it != sets.cend())
		? !!(it->second->flags & SetFlag::Archived)
		: !!wasArchived;
	if (it == sets.cend()) {
		it = sets.emplace(
			_setId,
			std::make_unique<StickersSet>(
				&_session->data(),
				_setId,
				_setAccessHash,
				_setHash,
				_setTitle,
				_setShortName,
				_setCount,
				_setFlags,
				_setInstallDate)).first;
	} else {
		it->second->flags = _setFlags;
		it->second->installDate = _setInstallDate;
	}
	if (wasArchivedInCache) {
		stickers.adjustArchivedCount(type, -1);
	}
	const auto set = it->second.get();
	set->thumbnailDocumentId = _setThumbnailDocumentId;
	set->setThumbnail(_setThumbnail, _setThumbnailType);
	set->stickers = _pack;
	set->emoji = _emoji;

	auto &order = (type == Data::StickersType::Emoji)
		? stickers.emojiSetsOrderRef()
		: (type == Data::StickersType::Masks)
		? stickers.maskSetsOrderRef()
		: stickers.setsOrderRef();
	const auto insertAtIndex = 0;
	const auto currentIndex = int(order.indexOf(_setId));
	if (currentIndex != insertAtIndex) {
		if (currentIndex > 0) {
			order.removeAt(currentIndex);
		}
		order.insert(insertAtIndex, _setId);
	}

	const auto customIt = sets.find(Data::Stickers::CustomSetId);
	if (customIt != sets.cend()) {
		const auto custom = customIt->second.get();
		for (const auto sticker : std::as_const(_pack)) {
			const auto removeIndex = custom->stickers.indexOf(sticker);
			if (removeIndex >= 0) {
				custom->stickers.removeAt(removeIndex);
			}
		}
		if (custom->stickers.isEmpty()) {
			sets.erase(customIt);
		}
	}

	if (result.type() == mtpc_messages_stickerSetInstallResultArchive) {
		stickers.applyArchivedResult(
			result.c_messages_stickerSetInstallResultArchive(),
			_show);
	} else {
		auto &storage = _session->local();
		if (wasArchived && type != Data::StickersType::Emoji) {
			if (type == Data::StickersType::Masks) {
				storage.writeArchivedMasks();
			} else {
				storage.writeArchivedStickers();
			}
		}
		if (type == Data::StickersType::Emoji) {
			storage.writeInstalledCustomEmoji();
		} else if (type == Data::StickersType::Masks) {
			storage.writeInstalledMasks();
		} else {
			storage.writeInstalledStickers();
		}
		stickers.notifyUpdated(type);
	}
	_setInstalled.fire_copy(_setId);
}

void StickerSetBox::Inner::mousePressEvent(QMouseEvent *e) {
	if (_previewLocked) {
		_previewLocked = false;
		_previewShown = -1;
		if (const auto window = _show->resolveWindow()) {
			window->widget()->hideMediaPreview();
		}
		return;
	}
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (addCellFromGlobalPos(e->globalPos())) {
		_addCellPressed = !_dragging.enabled;
		return;
	}
	const auto index = stickerFromGlobalPos(e->globalPos());
	if (!elementDocument(index)) {
		return;
	}
	if (_dragging.enabled) {
		_previewTimer.cancel();
		if (isDraggedAnimating()) {
			return;
		}
		_dragging.index = index;
		_dragging.point = mapFromGlobal(QCursor::pos()) - posFromIndex(index);
		return;
	}
	_previewTimer.callOnce(QApplication::startDragTime());
}

void StickerSetBox::Inner::mouseMoveEvent(QMouseEvent *e) {
	updateSelected();
	const auto draggedAnimating = isDraggedAnimating();
	if (_selected >= 0 && !draggedAnimating) {
		_dragging.lastSelected = _selected;
	}
	if (_dragging.index >= 0
		&& _dragging.index < _pack.size()
		&& _dragging.lastSelected >= 0
		&& !draggedAnimating) {
		for (auto i = 0; i < _elements.size(); ++i) {
			if (i == _dragging.index) {
				continue;
			}
			auto &entry = _shiftAnimations[i];
			const auto wasShift = entry.shift;
			if ((i >= _dragging.index) && (i <= _dragging.lastSelected)) {
				if (entry.shift == 0) {
					entry.shift = -1;
				} else if (entry.shift == 1) {
					entry.shift = 0;
				}
			} else if ((i < _dragging.index)
				&& (i >= _dragging.lastSelected)) {
				if (entry.shift == 0) {
					entry.shift = 1;
				} else if (entry.shift == -1) {
					entry.shift = 0;
				}
			}
			if ((i < std::min(_dragging.index, _dragging.lastSelected))
				|| (i > std::max(_dragging.index, _dragging.lastSelected))) {
				entry.shift = 0;
			}
			if (wasShift != entry.shift) {
				const auto fromPoint = posFromIndex(i + wasShift);
				const auto toPoint = posFromIndex(i + entry.shift);
				const auto toX = float64(toPoint.x());
				const auto toY = float64(toPoint.y());
				const auto ratio = [&] {
					const auto fromX = entry.animation.value(toX);
					const auto ratioX = std::min(toX, fromX)
						/ std::max(toX, fromX);
					const auto fromY = entry.yAnimation.value(toY);
					const auto ratioY = std::min(toY, fromY)
						/ std::max(toY, fromY);
					return (ratioX == 1.)
						? ratioY
						: (ratioY == 1.)
						? ratioX
						: std::max(ratioX, ratioY);
				}();
				if (!entry.animation.animating()) {
					entry.animation.stop();
					entry.animation.start(
						[=] { update(); },
						fromPoint.x(),
						toX,
						kStickerMoveDuration);
				} else {
					entry.animation.change(
						toX,
						kStickerMoveDuration * (1. - ratio),
						anim::linear);
				}
				if (!entry.yAnimation.animating()) {
					entry.yAnimation.stop();
					entry.yAnimation.start(
						[=] { update(); },
						fromPoint.y(),
						toY,
						kStickerMoveDuration);
				} else {
					entry.yAnimation.change(
						toY,
						kStickerMoveDuration * (1. - ratio),
						anim::linear);
				}
			}
		}
		update();
	}
	if (_previewShown >= 0 && !_previewLocked) {
		showPreviewAt(e->globalPos());
	}
}

void StickerSetBox::Inner::showPreviewAt(QPoint globalPos) {
	const auto index = stickerFromGlobalPos(globalPos);
	const auto document = elementDocument(index);
	if (document && index != _previewShown) {
		_previewShown = index;
		_show->showMediaPreview(
			Data::FileOriginStickerSet(_setId, _setAccessHash),
			document);
	}
}

void StickerSetBox::Inner::showPreviewForDocument(DocumentId documentId) {
	if (!_loaded) {
		_previewDocumentId = documentId;
		return;
	}
	const auto it = ranges::find_if(_elements, [&](const Element &element) {
		return (element.document->id == documentId);
	});
	if (it != end(_elements)) {
		const auto index = int(it - begin(_elements));
		if (index != _previewShown) {
			_previewShown = index;
			_previewLocked = true;
			_show->showMediaPreview(
				Data::FileOriginStickerSet(_setId, _setAccessHash),
				it->document);
		}
	}
}

void StickerSetBox::Inner::leaveEventHook(QEvent *e) {
	setSelected(-1);
	setAddCellHovered(false);
}

void StickerSetBox::Inner::requestReorder(
		not_null<DocumentData*> document,
		int index) {
	if (!_apiReorder) {
		_apiReorder.emplace(&_session->mtp());
	}
	_reorderRequests.emplace_back([document, index, this] {
		_apiReorder->request(
			MTPstickers_ChangeStickerPosition(
				document->mtpInput(),
				MTP_int(index))
		).done([this, document](const TLStickerSet &result) {
			result.match([&](const MTPDmessages_stickerSet &data) {
				document->owner().stickers().feedSetFull(data);
				document->owner().stickers().notifyUpdated(
					Data::StickersType::Stickers);
			}, [](const auto &) {
			});
			if (!_reorderRequests.empty()) {
				_reorderRequests.pop_front();
			}
			if (_reorderRequests.empty()) {
				// applySet(result); // Causes stickers blink.
			} else {
				_reorderRequests.front()();
			}
		}).fail([show = _show](const MTP::Error &error) {
			show->showToast(error.type());
		}).send();
	});
	if (_reorderRequests.size() == 1) {
		_reorderRequests.front()();
	}
}

void StickerSetBox::Inner::mouseReleaseEvent(QMouseEvent *e) {
	if (_dragging.index >= 0
		&& _dragging.lastSelected < 0
		&& !isDraggedAnimating()) {
		// A press without a following move leaves lastSelected == -1,
		// always so for mask sets, where updateSelected() forces it.
		// Reordering to -1 would rotate past _elements.begin().
		_dragging = {};
		_dragging.enabled = true;
		_shiftAnimations.clear();
		update();
	} else if (_dragging.index >= 0 && !isDraggedAnimating()) {
		const auto fromPos = mapFromGlobal(e->globalPos()) - _dragging.point;
		const auto toPos = posFromIndex(_dragging.lastSelected);
		const auto document = _elements[_dragging.index].document;
		const auto wasPosition = _dragging.index;
		const auto nowPosition = _dragging.lastSelected;

		// The visible positions index _elements, so they have to be
		// translated through the documents before _pack - which still holds
		// the skipped premium stickers - can be reordered, and before the
		// server is told where in the whole set the sticker went.
		const auto packIndex = [this](int visible) {
			const auto document = _elements[visible].document.get();
			return int(ranges::find(_pack, document) - _pack.begin());
		};
		const auto wasInPack = packIndex(wasPosition);
		const auto nowInPack = packIndex(nowPosition);
		const auto finish = [=, this] {
			requestReorder(document, nowInPack);
			base::reorder(_pack, wasInPack, nowInPack);
			base::reorder(_elements, wasPosition, nowPosition);
			_dragging = {};
			_dragging.enabled = true;
			_shiftAnimations.clear();
		};
		auto &entry = _shiftAnimations[_dragging.index];
		entry.animation.stop();
		entry.yAnimation.stop();
		entry.animation.start(
			[finish, toPos, this](float64 value) {
				const auto index = _dragging.index;
				if (value >= toPos.x()
					&& index >= 0
					&& !_shiftAnimations[index].yAnimation.animating()) {
					finish();
				}
				update();
			},
			fromPos.x(),
			toPos.x(),
			kStickerMoveDuration);
		entry.yAnimation.start(
			[finish, toPos, this](float64 value) {
				const auto index = _dragging.index;
				if (value >= toPos.y()
					&& index >= 0
					&& !_shiftAnimations[index].animation.animating()) {
					finish();
				}
				update();
			},
			fromPos.y(),
			toPos.y(),
			kStickerMoveDuration);
	}
	if (_previewShown >= 0) {
		if (_previewLocked) {
			_previewLocked = false;
			if (const auto window = _show->resolveWindow()) {
				window->widget()->hideMediaPreview();
			}
		}
		_previewShown = -1;
		return;
	}
	if (_addCellPressed) {
		_addCellPressed = false;
		if (addCellFromGlobalPos(e->globalPos())) {
			showAddMenu(e->globalPos());
		}
		return;
	}
	if (!_previewTimer.isActive()) {
		return;
	}
	_previewTimer.cancel();
	const auto index = stickerFromGlobalPos(e->globalPos());
	const auto document = elementDocument(index);
	if (!document) {
		return;
	}
	chosen(index, document, {});
}

void StickerSetBox::Inner::chosen(
		int index,
		not_null<DocumentData*> sticker,
		Api::SendOptions options) {
	const auto animation = options.scheduled
		? Ui::MessageSendingAnimationFrom()
		: messageSentAnimationInfo(index, sticker);
	options.fromStickerSet = true;
	_show->processChosenSticker({
		.document = sticker,
		.options = options,
		.messageSendingFrom = animation,
	});
}

auto StickerSetBox::Inner::messageSentAnimationInfo(
	int index,
	not_null<DocumentData*> document) const
-> Ui::MessageSendingAnimationFrom {
	if (elementDocument(index) != document) {
		return {};
	}
	const auto rect = QRect(posFromIndex(index), _singleSize);
	const auto size = ChatHelpers::ComputeStickerSize(
		document,
		boundingBoxSize());
	const auto innerPos = QPoint(
		(rect.width() - size.width()) / 2,
		(rect.height() - size.height()) / 2);
	return {
		.type = Ui::MessageSendingAnimationFrom::Type::Sticker,
		.localId = _session->data().nextLocalMessageId(),
		.globalStartGeometry = mapToGlobal(
			QRect(rect.topLeft() + innerPos, size)),
	};
}

void StickerSetBox::Inner::contextMenuEvent(QContextMenuEvent *e) {
	const auto index = stickerFromGlobalPos(e->globalPos());
	const auto chosenDocument = elementDocument(index);
	if (!chosenDocument || setType() == Data::StickersType::Masks) {
		return;
	}
	_previewTimer.cancel();
	_menu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	const auto details = _show->sendMenuDetails();
	if (amSetCreator()) {
		const auto emoji = (setType() == Data::StickersType::Emoji);
		const auto &element = _elements[index];
		const auto animatedBytes = (element.webm && element.documentMedia)
			? element.documentMedia->bytes()
			: QByteArray();
		const auto useBytes = !animatedBytes.isEmpty();
		const auto lottieBytes = (element.lottie && element.documentMedia)
			? element.documentMedia->bytes()
			: QByteArray();
		const auto useTgs = !lottieBytes.isEmpty();
		auto frame = QImage();
		if (!emoji && !useBytes && !useTgs) {
			if (element.lottie && element.lottie->ready()) {
				frame = element.lottie->frame();
			} else if (element.webm && element.webm->started()) {
				const auto size = ChatHelpers::ComputeStickerSize(
					chosenDocument,
					boundingBoxSize());
				frame = element.webm->current(
					{ .frame = size, .keepAlpha = true },
					crl::now());
			} else if (element.documentMedia
				&& element.documentMedia->getStickerSmall()) {
				frame = element.documentMedia->getStickerSmall()->original();
			}
		}
		_menu->addAction(
			tr::lng_sticker_cover_use(tr::now),
			[=] {
				if (emoji) {
					_cover.selectDocument(chosenDocument->id);
				} else if (useBytes) {
					_cover.useAnimated(animatedBytes);
				} else if (useTgs) {
					_cover.useTgs(lottieBytes, QSize(100, 100));
				} else {
					_cover.useImage(frame);
				}
			},
			&st::menuIconPhoto)->setEnabled(
				emoji || useBytes || useTgs || !frame.isNull());
	}
	if (setType() == Data::StickersType::Emoji) {
		EmojiStatusMenu::AddSetAsStatusAction(
			Ui::Menu::CreateAddActionCallback(_menu.get()),
			_show,
			chosenDocument,
			&st::menuIconEmoji);

		const auto text = PrepareTextFromEmoji(chosenDocument);
		if (!text.empty()) {
			_menu->addAction(tr::lng_mediaview_copy(tr::now), [=] {
				TextUtilities::SetClipboardText(text);
			}, &st::menuIconCopy);
		}
		if (!amSetCreator()) {
			Api::AddAddToEmojiSetAction(
				Ui::Menu::CreateAddActionCallback(_menu.get()),
				_show,
				chosenDocument);
		} else {
			const auto addAction = Ui::Menu::CreateAddActionCallback(
				_menu.get());
			addAction({
				.text = tr::lng_emoji_context_delete(tr::now),
				.handler = [index, this, show = _show] {
					show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
						fillDeleteStickerBox(box, index);
					}));
				},
				.icon = &st::menuIconDeleteAttention,
				.isAttention = true,
			});
		}
	} else if (details.type != SendMenu::Type::Disabled) {
		const auto document = chosenDocument;
		const auto send = crl::guard(this, [=](Api::SendOptions options) {
			chosen(index, document, options);
		});

		// In case we're adding items after FillSendMenu we have
		// to pass nullptr for showForEffect and attach selector later.
		// Otherwise added items widths won't be respected in menu geometry.
		SendMenu::FillSendMenu(
			_menu.get(),
			nullptr, // showForEffect
			details,
			SendMenu::DefaultCallback(_show, send));

		const auto show = _show;
		const auto toggleFavedSticker = [=] {
			Api::ToggleFavedSticker(
				show,
				document,
				Data::FileOriginStickerSet(Data::Stickers::FavedSetId, 0));
		};
		const auto isFaved = document->owner().stickers().isFaved(document);
		_menu->addAction(
			(isFaved
				? tr::lng_faved_stickers_remove
				: tr::lng_faved_stickers_add)(tr::now),
			toggleFavedSticker,
			(isFaved
				? &st::menuIconUnfave
				: &st::menuIconFave));
		if (!amSetCreator()) {
			Api::AddAddToStickerSetAction(
				Ui::Menu::CreateAddActionCallback(_menu.get()),
				_show,
				document);
		}
		if (amSetCreator()) {
			const auto addAction = Ui::Menu::CreateAddActionCallback(
				_menu.get());
			addAction({
				.text = tr::lng_stickers_context_delete(tr::now),
				.handler = [index, this, show = _show] {
					show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
						fillDeleteStickerBox(box, index);
					}));
				},
				.icon = &st::menuIconDeleteAttention,
				.isAttention = true,
			});
		}

		SendMenu::AttachSendMenuEffect(
			_menu.get(),
			_show,
			details,
			SendMenu::DefaultCallback(_show, send));
	}
	if (_menu->empty()) {
		_menu = nullptr;
	} else {
		_menu->popup(QCursor::pos());
	}
}

void StickerSetBox::Inner::fillDeleteStickerBox(
		not_null<Ui::GenericBox*> box,
		int index) {
	Expects(index >= 0 && index < int(_elements.size()));
	const auto document = _elements[index].document;
	const auto weak = base::make_weak(this);
	const auto show = _show;
	const auto type = setType();
	const auto isEmoji = (type == Data::StickersType::Emoji);

	const auto container = box->verticalLayout();
	Ui::AddSkip(container);
	Ui::AddSkip(container);
	const auto line = container->add(object_ptr<Ui::RpWidget>(container));
	line->resize(line->width(), _singleSize.height());

	const auto sticker = Ui::CreateChild<Ui::RpWidget>(line);
	auto &lifetime = sticker->lifetime();
	struct State final {
		rpl::variable<mtpRequestId> requestId = 0;
		Ui::RpWidget *saveButton = nullptr;
	};
	const auto state = lifetime.make_state<State>();
	sticker->resize(_singleSize);
	{
		const auto animation = lifetime.make_state<Ui::Animations::Basic>();
		animation->init([=] { sticker->update(); });
		animation->start();
	}
	sticker->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(sticker);
		if ([[maybe_unused]] const auto strong = weak.get()) {
			const auto paused = On(PowerSaving::kStickersPanel)
				|| show->paused(ChatHelpers::PauseReason::Layer);
			paintSticker(p, index, QPoint(), paused, crl::now());
			if (_lottiePlayer && !paused) {
				_lottiePlayer->markFrameShown();
			}
		}
	}, sticker->lifetime());
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		line,
		isEmoji
			? tr::lng_emoji_context_delete()
			: tr::lng_stickers_context_delete(),
		box->getDelegate()->style().title);
	line->widthValue(
	) | rpl::on_next([=](int width) {
		sticker->moveToLeft(st::boxRowPadding.left(), 0);
		const auto skip = st::defaultBoxCheckbox.textPosition.x();
		label->resizeToWidth(width
			- rect::right(sticker)
			- skip
			- st::boxRowPadding.right());
		label->moveToLeft(
			rect::right(sticker) + skip,
			((sticker->height() - label->height()) / 2));
	}, label->lifetime());

	sticker->setAttribute(Qt::WA_TransparentForMouseEvents);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);

	Ui::AddSkip(container);
	Ui::AddSkip(container);

	box->addRow(
		object_ptr<Ui::FlatLabel>(
			container,
			isEmoji
				? tr::lng_emoji_context_delete_sure()
				: tr::lng_stickers_context_delete_sure(),
			st::boxLabel));
	const auto save = [=] {
		if (state->requestId.current()) {
			return;
		}
		const auto weakBox = base::make_weak(box);
		const auto buttonWidth = state->saveButton
			? state->saveButton->width()
			: 0;
		state->requestId = document->session().api().request(
			MTPstickers_RemoveStickerFromSet(document->mtpInput())
		).done([=](const TLStickerSet &result) {
			result.match([&](const MTPDmessages_stickerSet &data) {
				document->owner().stickers().feedSetFull(data);
				document->owner().stickers().notifyUpdated(type);
			}, [](const auto &) {
			});
			if ([[maybe_unused]] const auto strong = weak.get()) {
				applySet(result);
			}
			if (const auto strongBox = weakBox.get()) {
				strongBox->closeBox();
			}
		}).fail([=](const MTP::Error &error) {
			if (const auto strongBox = weakBox.get()) {
				strongBox->uiShow()->showToast(error.type());
			}
		}).send();
		if (state->saveButton) {
			state->saveButton->resizeToWidth(buttonWidth);
		}
	};
	state->saveButton = box->addButton(
		rpl::conditional(
			state->requestId.value() | rpl::map(rpl::mappers::_1 > 0),
			rpl::single(QString()),
			tr::lng_selected_delete()),
		save,
		st::attentionBoxButton);
	if (const auto saveButton = state->saveButton) {
		using namespace Info::Statistics;
		const auto loadingAnimation = InfiniteRadialAnimationWidget(
			saveButton,
			saveButton->height() / 2,
			&st::editStickerSetNameLoading);
		AddChildToWidgetCenter(saveButton, loadingAnimation);
		loadingAnimation->showOn(
			state->requestId.value() | rpl::map(rpl::mappers::_1 > 0));
	}
	box->addButton(tr::lng_close(), [=] {
		document->session().api().request(
			state->requestId.current()).cancel();
		box->closeBox();
	});
}

void StickerSetBox::Inner::updateSelected() {
	const auto cursor = QCursor::pos();
	const auto onAddCell = addCellFromGlobalPos(cursor);
	const auto selected = onAddCell
		? -1
		: stickerFromGlobalPos(cursor);
	setSelected(setType() == Data::StickersType::Masks ? -1 : selected);
	setAddCellHovered(onAddCell);
}

void StickerSetBox::Inner::setAddCellHovered(bool hovered) {
	if (_addCellHovered == hovered) {
		return;
	}
	_addCellHovered = hovered;
	if (hasAddCell()) {
		setCursor((hovered && !_dragging.enabled)
			? style::cur_pointer
			: style::cur_default);
		const auto rect = addCellRect();
		rtlupdate(rect.x(), rect.y(), rect.width(), rect.height());
	}
}

void StickerSetBox::Inner::setSelected(int selected) {
	if (_selected != selected) {
		startOverAnimation(_selected, 1., 0.);
		_selected = selected;
		startOverAnimation(_selected, 0., 1.);
		setCursor((_selected < 0)
			? style::cur_default
			: _dragging.enabled
			? style::cur_sizeall
			: style::cur_pointer);
	}
}

void StickerSetBox::Inner::startOverAnimation(
		int index,
		float64 from,
		float64 to) {
	if (index < 0 || index >= _elements.size()) {
		return;
	}
	_elements[index].overAnimation.start([=] {
		rtlupdate(QRect(posFromIndex(index), _singleSize));
	}, from, to, st::emojiPanDuration);
}

void StickerSetBox::Inner::showPreview() {
	_previewShown = -1;
	showPreviewAt(QCursor::pos());
}

QPoint StickerSetBox::Inner::posFromIndex(int index) const {
	return {
		_padding.left() + (index % _perRow) * _singleSize.width(),
		_padding.top() + (index / _perRow) * _singleSize.height(),
	};
}

bool StickerSetBox::Inner::isDraggedAnimating() const {
	if (_dragging.index < 0) {
		return false;
	}
	const auto it = _shiftAnimations.find(_dragging.index);
	return (it == _shiftAnimations.end())
		? false
		: (it->second.animation.animating()
			|| it->second.yAnimation.animating());
}

not_null<Lottie::MultiPlayer*> StickerSetBox::Inner::getLottiePlayer() {
	if (!_lottiePlayer) {
		_lottiePlayer = std::make_unique<Lottie::MultiPlayer>(
			Lottie::Quality::Default,
			Lottie::MakeFrameRenderer());
		_lottiePlayer->updates(
		) | rpl::on_next([=] {
			updateItems();
		}, lifetime());
	}
	return _lottiePlayer.get();
}

int StickerSetBox::Inner::stickerFromGlobalPos(const QPoint &p) const {
	const auto local = style::rtlpoint(mapFromGlobal(p), width());
	const auto row = (local.y() >= _padding.top())
		? (local.y() - _padding.top()) / _singleSize.height()
		: -1;
	const auto column = (local.x() >= _padding.left())
		? (local.x() - _padding.left()) / _singleSize.width()
		: -1;
	if (row < 0 || column < 0 || column >= _perRow) {
		return -1;
	}
	const auto result = row * _perRow + column;
	// _elements, not _pack: premium stickers are skipped from _elements
	// when the account cannot buy premium, so _pack is the longer list
	// and only _elements is painted and indexed.
	return (result < _elements.size()) ? result : -1;
}

void StickerSetBox::Inner::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	_repaintScheduled = false;

	p.fillRect(e->rect(), st::boxBg);
	if (_elements.empty()) {
		return;
	}

	const auto from = e->rect().top() / _singleSize.height();
	const auto to = e->rect().bottom() / _singleSize.height() + 1;

	_pathGradient->startFrame(0, width(), width() / 2);

	const auto dragged = (_dragging.index >= 0)
		&& (_dragging.index < _elements.size());
	const auto indexUnderCursor = dragged
		? stickerFromGlobalPos(QCursor::pos())
		: -2;
	const auto lastIndex = (indexUnderCursor >= 0)
		? indexUnderCursor
		: _dragging.lastSelected;

	const auto now = crl::now();
	const auto paused = On(PowerSaving::kStickersPanel)
		|| _show->paused(ChatHelpers::PauseReason::Layer);
	for (auto i = from; i < to; ++i) {
		for (auto j = 0; j < _perRow; ++j) {
			const auto index = i * _perRow + j;
			if (index >= _elements.size()) {
				break;
			}

			if (lastIndex >= 0) {
				if (_dragging.index == index) {
					continue;
				}
				const auto it = _shiftAnimations.find(index);
				if (it != _shiftAnimations.end()) {
					const auto &entry = it->second;
					const auto toPos = posFromIndex(index + entry.shift);
					const auto pos = QPoint(
						entry.animation.value(toPos.x()),
						entry.yAnimation.value(toPos.y()));
					paintSticker(p, index, pos, paused, now);
					continue;
				}
			}
			paintSticker(p, index, posFromIndex(index), paused, now);
		}
	}
	if (dragged) {
		const auto pos = isDraggedAnimating()
			? QPoint(
				_shiftAnimations[_dragging.index].animation.value(0),
				_shiftAnimations[_dragging.index].yAnimation.value(0))
			: (mapFromGlobal(QCursor::pos()) - _dragging.point);
		paintSticker(p, _dragging.index, pos, paused, now);
	}

	if (hasAddCell()) {
		paintAddCell(p);
	}

	if (_lottiePlayer && !paused) {
		_lottiePlayer->markFrameShown();
	}
}

bool StickerSetBox::Inner::isEmojiSet() const {
	return (_setFlags & Data::StickersSetFlag::Emoji);
}

uint64 StickerSetBox::Inner::setId() const {
	return _setId;
}

StickerSetIdentifier StickerSetBox::Inner::setIdentifier() const {
	return { .id = _setId, .accessHash = _setAccessHash };
}

QSize StickerSetBox::Inner::boundingBoxSize() const {
	if (isEmojiSet()) {
		using namespace Data;
		const auto size = FrameSizeFromTag(CustomEmojiSizeTag::Large)
			/ style::DevicePixelRatio();
		return Size(size);
	}
	return QSize(
		_singleSize.width() - st::roundRadiusSmall * 2,
		_singleSize.height() - st::roundRadiusSmall * 2);
}

void StickerSetBox::Inner::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	if (_visibleTop != visibleTop || _visibleBottom != visibleBottom) {
		_visibleTop = visibleTop;
		_visibleBottom = visibleBottom;
		_lastScrolledAt = crl::now();
		update();
	}
	const auto pauseInRows = [&](int fromRow, int tillRow) {
		Expects(fromRow <= tillRow);

		for (auto i = fromRow; i != tillRow; ++i) {
			for (auto j = 0; j != _perRow; ++j) {
				const auto index = i * _perRow + j;
				if (index >= _elements.size()) {
					break;
				}
				if (const auto lottie = _elements[index].lottie) {
					_lottiePlayer->pause(lottie);
				} else if (auto &webm = _elements[index].webm) {
					webm = nullptr;
				}
			}
		}
	};
	const auto rowsTop = _padding.top();
	const auto singleHeight = _singleSize.height();
	const auto rowsBottom = rowsTop + _rowsCount * singleHeight;
	if (visibleTop >= rowsTop + singleHeight && visibleTop < rowsBottom) {
		const auto pauseHeight = (visibleTop - rowsTop);
		const auto pauseRows = std::min(
			pauseHeight / singleHeight,
			_rowsCount);
		pauseInRows(0, pauseRows);
	}
	if (visibleBottom > rowsTop
		&& visibleBottom + singleHeight <= rowsBottom) {
		const auto pauseHeight = (rowsBottom - visibleBottom);
		const auto pauseRows = std::min(
			pauseHeight / singleHeight,
			_rowsCount);
		pauseInRows(_rowsCount - pauseRows, _rowsCount);
	}
}

void StickerSetBox::Inner::setupLottie(int index) {
	auto &element = _elements[index];

	element.lottie = ChatHelpers::LottieAnimationFromDocument(
		getLottiePlayer(),
		element.documentMedia.get(),
		ChatHelpers::StickerLottieSize::StickerSet,
		boundingBoxSize() * style::DevicePixelRatio());
}

void StickerSetBox::Inner::setupWebm(int index) {
	auto &element = _elements[index];

	const auto document = element.document;
	auto callback = [=](Media::Clip::Notification notification) {
		clipCallback(notification, document, index);
	};
	element.webm = Media::Clip::MakeReader(
		element.documentMedia->owner()->location(),
		element.documentMedia->bytes(),
		std::move(callback));
}

void StickerSetBox::Inner::clipCallback(
		Media::Clip::Notification notification,
		not_null<DocumentData*> document,
		int index) {
	const auto i = (index < _elements.size()
		&& _elements[index].document == document)
		? (_elements.begin() + index)
		: ranges::find(_elements, document, &Element::document);
	if (i == end(_elements)) {
		return;
	}
	using namespace Media::Clip;
	switch (notification) {
	case Notification::Reinit: {
		auto &webm = i->webm;
		if (webm->state() == State::Error) {
			webm.setBad();
		} else if (webm->ready() && !webm->started()) {
			const auto size = ChatHelpers::ComputeStickerSize(
				i->document,
				boundingBoxSize());
			webm->start({ .frame = size, .keepAlpha = true });
		}
	} break;

	case Notification::Repaint: break;
	}

	updateItems();
}

void StickerSetBox::Inner::setupEmoji(int index) {
	auto &element = _elements[index];
	element.emoji = resolveCustomEmoji(element.document);
}

not_null<Ui::Text::CustomEmoji*> StickerSetBox::Inner::resolveCustomEmoji(
		not_null<DocumentData*> document) {
	const auto i = _customEmoji.find(document);
	if (i != end(_customEmoji)) {
		return i->second.get();
	}
	auto emoji = document->session().data().customEmojiManager().create(
		document,
		[=] { customEmojiRepaint(); },
		Data::CustomEmojiManager::SizeTag::Large);
	const auto emplaced = _customEmoji.emplace(document, std::move(emoji));
	return emplaced.first->second.get();
}

void StickerSetBox::Inner::customEmojiRepaint() {
	if (_repaintScheduled) {
		return;
	}
	_repaintScheduled = true;
	update();
}

void StickerSetBox::Inner::shakeTransform(
		QPainter &p,
		int index,
		QPoint position,
		crl::time now) const {
	constexpr auto kShakeADuration = crl::time(400);
	constexpr auto kShakeXDuration = crl::time(kShakeADuration * 1.2);
	constexpr auto kShakeYDuration = kShakeADuration;
	const auto diff = ((index % 2) ? 0 : kShakeYDuration / 2)
		+ (now - _shakeAnimation.started());
	const auto pX = (diff % kShakeXDuration)
		/ float64(kShakeXDuration);
	const auto pY = (diff % kShakeYDuration)
		/ float64(kShakeYDuration);
	const auto pA = (diff % kShakeADuration)
		/ float64(kShakeADuration);

	constexpr auto kMaxA = 2.;
	constexpr auto kMaxTranslation = .5;
	constexpr auto kAStep = 1. / 5;
	constexpr auto kXStep = 1. / 5;
	constexpr auto kYStep = 1. / 4;

	// 0, -kMaxA, 0, kMaxA, 0.
	const auto angle = (pA < kAStep)
		? anim::interpolateF(0., -kMaxA, pA / kAStep)
		: (pA < kAStep * 2.)
		? anim::interpolateF(-kMaxA, 0, (pA - kAStep) / kAStep)
		: (pA < kAStep * 3.)
		? anim::interpolateF(0, kMaxA, (pA - kAStep * 2.) / kAStep)
		: (pA < kAStep * 4.)
		? anim::interpolateF(kMaxA, 0, (pA - kAStep * 3.) / kAStep)
		: anim::interpolateF(0, 0., (pA - kAStep * 4.) / kAStep);

	// 0, kMaxTranslation, 0, -kMaxTranslation, 0.
	const auto x = (pX < kXStep)
		? anim::interpolateF(0., kMaxTranslation, pX / kXStep)
		: (pX < kXStep * 2.)
		? anim::interpolateF(kMaxTranslation, 0, (pX - kXStep) / kXStep)
		: (pX < kXStep * 3.)
		? anim::interpolateF(0, -kMaxTranslation, (pX - kXStep * 2.) / kXStep)
		: (pX < kXStep * 4.)
		? anim::interpolateF(-kMaxTranslation, 0, (pX - kXStep * 3.) / kXStep)
		: anim::interpolateF(0, 0., (pX - kXStep * 4.) / kXStep);

	// 0, kMaxTranslation, -kMaxTranslation, 0.
	const auto y = (pY < kYStep)
		? anim::interpolateF(0., kMaxTranslation, pY / kYStep)
		: (pY < kYStep * 2.)
		? anim::interpolateF(kMaxTranslation, 0, (pY - kYStep) / kYStep)
		: (pY < kYStep * 3.)
		? anim::interpolateF(0, -kMaxTranslation, (pY - kYStep * 2.) / kYStep)
		: anim::interpolateF(-kMaxTranslation, 0, (pY - kYStep * 3) / kYStep);

	const auto center = position + QPoint(
		_singleSize.width() / 2,
		_singleSize.height() / 2);

	p.translate(center);
	p.rotate(angle);
	p.translate(-center);
	p.translate(x, y);
}

void StickerSetBox::Inner::paintSticker(
		QPainter &p,
		int index,
		QPoint position,
		bool paused,
		crl::time now) const {
	if (_dragging.index != index) {
		const auto over = _elements[index].overAnimation.value(
			(index == _selected) ? 1. : 0.);
		if (over) {
			p.setOpacity(over);
			Ui::FillRoundRect(
				p,
				style::rtlrect(QRect(position, _singleSize), width()),
				st::emojiPanHover,
				Ui::StickerHoverCorners);
			p.setOpacity(1);
		}
	}

	const auto hasShake = _shakeAnimation.animating();
	if (hasShake) {
		shakeTransform(p, index, position, now);
	}

	const auto &element = _elements[index];
	const auto document = element.document;
	const auto &media = element.documentMedia;
	const auto sticker = document->sticker();
	media->checkStickerSmall();

	if (sticker->setType == Data::StickersType::Emoji) {
		const_cast<Inner*>(this)->setupEmoji(index);
	} else if (media->loaded()) {
		if (sticker->isLottie() && !element.lottie) {
			const_cast<Inner*>(this)->setupLottie(index);
		} else if (sticker->isWebm()
			&& !element.webm
			&& !element.webm.isBad()) {
			const_cast<Inner*>(this)->setupWebm(index);
		}
	}

	const auto premium = document->isPremiumSticker();
	const auto size = ChatHelpers::ComputeStickerSize(
		document,
		boundingBoxSize());
	const auto innerPos = position + QPoint(
		(_singleSize.width() - size.width()) / 2,
		(_singleSize.height() - size.height()) / 2);
	auto lottieFrame = QImage();
	if (element.emoji) {
		element.emoji->paint(p, {
			.textColor = st::windowFg->c,
			.now = now,
			.position = innerPos,
			.paused = paused,
		});
	} else if (element.lottie && element.lottie->ready()) {
		lottieFrame = element.lottie->frame();
		p.drawImage(
			QRect(innerPos, lottieFrame.size() / style::DevicePixelRatio()),
			lottieFrame);

		_lottiePlayer->unpause(element.lottie);
	} else if (element.webm && element.webm->started()) {
		p.drawImage(
			innerPos,
			element.webm->current(
				{
					.frame = size,
					.keepAlpha = true,
				},
				paused ? 0 : now));
	} else if (const auto image = media->getStickerSmall()) {
		const auto pixmap = image->pix(size);
		Ui::DrawPixmapLeft(p, innerPos, width(), pixmap);
		if (premium) {
			lottieFrame = pixmap.toImage().convertToFormat(
				QImage::Format_ARGB32_Premultiplied);
		}
	} else {
		ChatHelpers::PaintStickerThumbnailPath(
			p,
			media.get(),
			QRect(innerPos, size),
			_pathGradient.get());
	}
	if (premium) {
		_premiumMark.paint(
			p,
			lottieFrame,
			element.premiumLock,
			position,
			_singleSize,
			width());
	}
	if (hasShake) {
		p.resetTransform();
	}
}

bool StickerSetBox::Inner::loaded() const {
	return _loaded && !_pack.isEmpty();
}

bool StickerSetBox::Inner::premiumEmojiSet() const {
	return (_setFlags & SetFlag::Emoji)
		&& !_pack.empty()
		&& _pack.front()->isPremiumEmoji();
}

bool StickerSetBox::Inner::notInstalled() const {
	if (!_loaded) {
		return false;
	}
	const auto &sets = _session->data().stickers().sets();
	const auto it = sets.find(_setId);
	if ((it == sets.cend())
		|| !(it->second->flags & SetFlag::Installed)
		|| (it->second->flags & SetFlag::Archived)) {
		return !_pack.empty();
	}
	return false;
}

bool StickerSetBox::Inner::official() const {
	return _loaded && _setShortName.isEmpty();
}

rpl::producer<TextWithEntities> StickerSetBox::Inner::title() const {
	if (!_loaded) {
		return tr::lng_contacts_loading(tr::marked);
	} else if (_pack.isEmpty()) {
		return tr::lng_attach_failed(tr::marked);
	}
	auto text = tr::marked(_setTitle);
	TextUtilities::ParseEntities(text, TextParseMentions);
	return rpl::single(text);
}

QString StickerSetBox::Inner::shortName() const {
	return _setShortName;
}

void StickerSetBox::Inner::install() {
	if (_installRequest) {
		return;
	}
	_installRequest = _api.request(MTPmessages_InstallStickerSet(
		Data::InputStickerSet(_input),
		MTP_bool(false)
	)).done([=](const MTPmessages_StickerSetInstallResult &result) {
		installDone(result);
	}).fail([=] {
		_errors.fire(Error::NotFound);
	}).send();
}

void StickerSetBox::Inner::archiveStickers() {
	_api.request(MTPmessages_InstallStickerSet(
		Data::InputStickerSet(_input),
		MTP_boolTrue()
	)).done([=](const MTPmessages_StickerSetInstallResult &result) {
		if (result.type() == mtpc_messages_stickerSetInstallResultSuccess) {
			_setArchived.fire_copy(_setId);
		}
	}).fail([=] {
		_show->showToast(Lang::Hard::ServerError());
	}).send();
}

void StickerSetBox::Inner::updateItems() {
	const auto now = crl::now();

	const auto delay = std::max(
		_lastScrolledAt + kMinAfterScrollDelay - now,
		_lastUpdatedAt + kMinRepaintDelay - now);
	if (delay <= 0) {
		repaintItems(now);
	} else if (!_updateItemsTimer.isActive()
		|| _updateItemsTimer.remainingTime() > kMinRepaintDelay) {
		_updateItemsTimer.callOnce(std::max(delay, kMinRepaintDelay));
	}
}

void StickerSetBox::Inner::repaintItems(crl::time now) {
	_lastUpdatedAt = now ? now : crl::now();
	update();
}

bool StickerSetBox::Inner::hasAddCell() const {
	if (!_loaded || !_amSetCreator || _pack.isEmpty()) {
		return false;
	}
	const auto type = setType();
	if (type == Data::StickersType::Emoji) {
		return (_pack.size() < Api::kEmojiInOwnedSetMax);
	} else if (type == Data::StickersType::Stickers) {
		return (_pack.size() < Api::kStickersInOwnedSetMax);
	}
	return false;
}

int StickerSetBox::Inner::totalCellsCount() const {
	return _pack.size() + (hasAddCell() ? 1 : 0);
}

QRect StickerSetBox::Inner::addCellRect() const {
	return QRect(posFromIndex(_pack.size()), _singleSize);
}

bool StickerSetBox::Inner::addCellFromGlobalPos(const QPoint &p) const {
	if (!hasAddCell()) {
		return false;
	}
	const auto local = style::rtlpoint(mapFromGlobal(p), width());
	return addCellRect().contains(local);
}

void StickerSetBox::Inner::paintAddCell(QPainter &p) const {
	const auto rect = style::rtlrect(addCellRect(), width());
	const auto center = rect::center(rect);
	const auto bgRadius = isEmojiSet()
		? st::emojiSetAddCellBgRadius
		: st::stickersAddCellBgRadius;
	const auto plusSize = isEmojiSet()
		? st::emojiSetAddCellPlusSize
		: st::stickersAddCellPlusSize;
	const auto inner = QRect(
		center - QPoint(bgRadius, bgRadius),
		Size(bgRadius * 2));

	auto hq = PainterHighQualityEnabler(p);
	const auto base = st::windowSubTextFg->c;
	const auto bgAlpha = (_addCellHovered && !_dragging.enabled)
		? 0.22
		: 0.12;
	p.setPen(Qt::NoPen);
	p.setBrush(anim::with_alpha(base, bgAlpha));
	p.drawEllipse(inner);

	const auto plusHalf = plusSize / 2;
	const auto thickness = st::stickersAddCellPlusThickness;
	const auto horizontal = QRectF(
		center.x() - plusHalf,
		center.y() - thickness / 2.,
		plusHalf * 2,
		thickness);
	const auto vertical = QRectF(
		center.x() - thickness / 2.,
		center.y() - plusHalf,
		thickness,
		plusHalf * 2);
	const auto radius = thickness / 2.;
	p.setBrush(base);
	p.drawRoundedRect(horizontal, radius, radius);
	p.drawRoundedRect(vertical, radius, radius);
}

void StickerSetBox::Inner::showAddMenu(QPoint globalPos) {
	if (_dragging.enabled) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	if (setType() == Data::StickersType::Emoji) {
		_menu->addAction(
			tr::lng_emoji_create_new(tr::now),
			crl::guard(this, [=] { startCreateNewEmojiFlow(); }),
			&st::menuIconStickerCreate);
		_menu->addAction(
			tr::lng_emoji_add_existing(tr::now),
			crl::guard(this, [=] { startAddExistingEmojiFlow(); }),
			&st::menuIconEmoji);
		_menu->addAction(
			tr::lng_emoji_adapt_sticker(tr::now),
			crl::guard(this, [=] { startAdaptStickerToEmojiFlow(); }),
			&st::menuIconStickerAdd);
	} else {
		_menu->addAction(
			tr::lng_stickers_create_new(tr::now),
			crl::guard(this, [=] { startCreateNewStickerFlow(); }),
			&st::menuIconStickerCreate);
		_menu->addAction(
			tr::lng_stickers_add_existing(tr::now),
			crl::guard(this, [=] { startAddExistingStickerFlow(); }),
			&st::menuIconStickerAdd);
	}
	_menu->popup(globalPos);
}

void StickerSetBox::Inner::setOuterContainer(
		QPointer<QWidget> container,
		Fn<int()> boxTop) {
	_outerContainer = std::move(container);
	_pickerBoxTop = std::move(boxTop);
}

ChatHelpers::TabbedPanel *StickerSetBox::Inner::createPickerPanel(
		ChatHelpers::TabbedSelector::Mode mode,
		uint64 excludeSetId) {
	if (!_outerContainer) {
		return nullptr;
	}
	const auto container = _outerContainer.data();
	using Selector = ChatHelpers::TabbedSelector;
	_pickerPanel = base::make_unique_q<ChatHelpers::TabbedPanel>(
		container,
		ChatHelpers::TabbedPanelDescriptor{
			.ownedSelector = object_ptr<Selector>(
				nullptr,
				ChatHelpers::TabbedSelectorDescriptor{
					.show = _show,
					.st = st::defaultComposeControls.tabbed,
					.level = Window::GifPauseReason::Layer,
					.mode = mode,
					.excludeStickerSetId = excludeSetId,
				}),
		});
	const auto panel = _pickerPanel.get();
	panel->selector()->setCurrentPeer(_session->user().get());
	panel->setDesiredHeightValues(
		1.,
		st::emojiPanMinHeight / 2,
		st::emojiPanMinHeight);
	panel->setDropDown(true);
	panel->setShowAnimationOrigin(Ui::PanelAnimation::Origin::TopLeft);
	panel->hide();

	const auto reposition = [=] {
		const auto size = container->size();
		const auto margins = st::emojiPanMargins;
		const auto panelWidth = st::emojiPanWidth
			+ margins.left()
			+ margins.right();
		const auto boxTop = _pickerBoxTop ? _pickerBoxTop() : 0;
		const auto top = std::max(
			0,
			boxTop - margins.top() - st::stickersAddPanelSkip);
		const auto right = (size.width() + panelWidth) / 2;
		panel->moveTopRight(top, right);
	};
	base::install_event_filter(panel, container, [=](
			not_null<QEvent*> event) {
		const auto type = event->type();
		if (type == QEvent::Move || type == QEvent::Resize) {
			crl::on_main(panel, reposition);
		}
		return base::EventFilterResult::Continue;
	});
	reposition();
	return panel;
}

void StickerSetBox::Inner::startAddExistingStickerFlow() {
	if (!hasAddCell()) {
		return;
	}
	const auto panel = createPickerPanel(
		ChatHelpers::TabbedSelector::Mode::StickersAndGifs,
		_setId);
	if (!panel) {
		return;
	}
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto session = _session;
	const auto show = _show;
	panel->selector()->fileChosen(
	) | rpl::filter([](const ChatHelpers::FileChosen &chosen) {
		return chosen.document->sticker() != nullptr;
	}) | rpl::on_next([=, this](const ChatHelpers::FileChosen &chosen) {
		const auto document = chosen.document;
		if (_pickerPanel) {
			_pickerPanel->hideAnimated();
		}
		const auto emoji = Api::StickerEmojiOrDefault(document);
		Api::AddExistingStickerToSet(
			session,
			identifier,
			document,
			emoji,
			crl::guard(this, [=, this](TLStickerSet result) {
				applySet(result);
				show->showToast(
					tr::lng_stickers_create_added(tr::now));
			}),
			crl::guard(this, [=](QString error) {
				show->showToast(error.isEmpty()
					? tr::lng_attach_failed(tr::now)
					: error);
			}));
	}, panel->lifetime());
	handleChosenGifs(panel);
	panel->showAnimated();
}

void StickerSetBox::Inner::startAddExistingEmojiFlow() {
	if (!hasAddCell()) {
		return;
	}
	const auto panel = createPickerPanel(
		ChatHelpers::TabbedSelector::Mode::CustomEmojiAndGifs,
		0);
	if (!panel) {
		return;
	}
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto session = _session;
	const auto show = _show;
	panel->selector()->customEmojiChosen(
	) | rpl::on_next([=, this](const ChatHelpers::FileChosen &chosen) {
		const auto document = chosen.document;
		if (_pickerPanel) {
			_pickerPanel->hideAnimated();
		}
		const auto emoji = Api::StickerEmojiOrDefault(document);
		Api::AddExistingStickerToSet(
			session,
			identifier,
			document,
			emoji,
			crl::guard(this, [=, this](TLStickerSet result) {
				applySet(result);
				show->showToast(tr::lng_emoji_added(tr::now));
			}),
			crl::guard(this, [=](QString error) {
				show->showToast(error.isEmpty()
					? tr::lng_attach_failed(tr::now)
					: error);
			}));
	}, panel->lifetime());
	handleChosenGifs(panel);
	panel->showAnimated();
}

void StickerSetBox::Inner::handleChosenGifs(
		not_null<ChatHelpers::TabbedPanel*> panel) {
	panel->selector()->fileChosen(
	) | rpl::filter([](const ChatHelpers::FileChosen &chosen) {
		return chosen.document->sticker() == nullptr;
	}) | rpl::on_next([=, this](const ChatHelpers::FileChosen &chosen) {
		adaptGifToSet(chosen.document);
	}, panel->lifetime());

	panel->selector()->inlineResultChosen(
	) | rpl::on_next([=, this](const ChatHelpers::InlineChosen &chosen) {
		if (const auto document = chosen.result->document()) {
			adaptGifToSet(document);
		} else {
			_show->showToast(tr::lng_attach_failed(tr::now));
		}
	}, panel->lifetime());
}

void StickerSetBox::Inner::adaptGifToSet(not_null<DocumentData*> document) {
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto accepted = Api::AdaptGifToSet(
		_show,
		identifier,
		document,
		setType(),
		crl::guard(this, [=, this](TLStickerSet result) {
			applySet(result);
		}));
	if (accepted && _pickerPanel) {
		_pickerPanel->hideAnimated();
	}
}

void StickerSetBox::Inner::startCreateNewStickerFlow() {
	if (!hasAddCell()) {
		return;
	}
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto onDone = crl::guard(this, [=, this](TLStickerSet result) {
		applySet(result);
	});
	Api::OpenCreateStickerFlow(_show, identifier, onDone);
}

void StickerSetBox::Inner::startCreateNewEmojiFlow() {
	if (!hasAddCell()) {
		return;
	}
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto onDone = crl::guard(this, [=, this](TLStickerSet result) {
		applySet(result);
	});
	Api::OpenCreateEmojiFlow(_show, identifier, onDone);
}

void StickerSetBox::Inner::startAdaptStickerToEmojiFlow() {
	if (!hasAddCell()) {
		return;
	}
	const auto panel = createPickerPanel(
		ChatHelpers::TabbedSelector::Mode::StickersOnly,
		0);
	if (!panel) {
		return;
	}
	const auto identifier = StickerSetIdentifier{
		.id = _setId,
		.accessHash = _setAccessHash,
		.shortName = _setShortName,
	};
	const auto show = _show;
	panel->selector()->fileChosen(
	) | rpl::on_next([=, this](const ChatHelpers::FileChosen &chosen) {
		const auto accepted = Api::AdaptStickerToEmoji(
			show,
			identifier,
			chosen.document,
			crl::guard(this, [=, this](TLStickerSet result) {
				applySet(result);
			}));
		if (accepted && _pickerPanel) {
			_pickerPanel->hideAnimated();
		}
	}, panel->lifetime());
	panel->showAnimated();
}

StickerSetBox::Inner::~Inner() = default;

void ShowRenameStickerSet(
		std::shared_ptr<ChatHelpers::Show> show,
		const StickerSetIdentifier &set) {
	show->showBox(
		Box(
			ChangeSetNameBox,
			&show->session().data(),
			set,
			[](MTPmessages_StickerSet) {}));
}
