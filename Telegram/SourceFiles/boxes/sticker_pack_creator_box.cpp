/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_pack_creator_box.h"

#include "api/api_stickers_creator.h"
#include "base/timer.h"
#include "boxes/stacked_box_actions.h"
#include "boxes/sticker_creator_box.h"
#include "boxes/sticker_pack_picker.h"
#include "boxes/sticker_set_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/button_busy.h"
#include "ui/effects/animations.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"

#include "styles/style_boxes.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_sticker_pack_creator_box.h"
#include "styles/style_widgets.h"

#include <QtCore/QMimeData>
#include <QtCore/QRegularExpression>
#include <QtGui/QClipboard>
#include <QtGui/QDragEnterEvent>
#include <QtWidgets/QApplication>

namespace {

constexpr auto kTitleLimit = 64;
constexpr auto kLinkLimit = 64;
constexpr auto kTileDuration = crl::time(240);
constexpr auto kAddTileHoverDuration = crl::time(150);
constexpr auto kDragScrollInterval = crl::time(16);

using ExistingSticker = not_null<DocumentData*>;
using DraftSticker = std::variant<Api::PreparedSticker, ExistingSticker>;

struct DraftEntry {
	DraftSticker sticker;
	std::optional<MTPInputStickerSetItem> uploaded;
};

template <typename Item>
void MoveSticker(std::vector<Item> &items, int from, int to) {
	const auto first = begin(items);
	if (from < to) {
		std::rotate(first + from, first + from + 1, first + to + 1);
	} else {
		std::rotate(first + to, first + from, first + from + 1);
	}
}

bool CanImportMedia(const QMimeData *data) {
	if (!data) {
		return false;
	}
	return data->hasImage()
		|| ranges::any_of(data->urls(), &QUrl::isLocalFile);
}

class DraftTile final : public Ui::AbstractButton {
public:
	DraftTile(
		QWidget *parent,
		QImage image,
		QString emoji,
		DocumentData *existing = nullptr);
	void animateIn();
	void setEmptyBoard(bool empty);
	void setDropTarget(bool target);
	void setDragHandlers(Fn<void(QPoint, QPoint)> moved, Fn<void()> done);
	void animatePositionFrom(QPoint position);

protected:
	void paintEvent(QPaintEvent *e) override;
	void onStateChanged(State was, StateChangeSource source) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	void paintEmptyBoard(QPainter &p, QRectF bounds, float64 hover);

	const QImage _image;
	const std::shared_ptr<Data::DocumentMedia> _media;
	const QString _emoji;
	Ui::Animations::Simple _appear;
	Ui::Animations::Simple _hover;
	Ui::Animations::Simple _position;
	Fn<void(QPoint, QPoint)> _dragMoved;
	Fn<void()> _dragDone;
	QPoint _pressGlobal;
	QPoint _pressLocal;
	bool _dragging = false;
	bool _dropTarget = false;
	bool _emptyBoard = false;

};

DraftTile::DraftTile(
	QWidget *parent,
	QImage image,
	QString emoji,
	DocumentData *existing)
: AbstractButton(parent)
, _image(std::move(image))
, _media(existing ? existing->createMediaView() : nullptr)
, _emoji(std::move(emoji)) {
	if (_media) {
		_media->checkStickerSmall();
		existing->session().downloaderTaskFinished(
		) | rpl::on_next([=] { update(); }, lifetime());
	}
	setFocusPolicy(Qt::StrongFocus);
	setPointerCursor(true);
	setIsMenuButton(true);
	setAccessibleName(_emoji.isEmpty()
		? tr::lng_attach_photo_or_video(tr::now)
		: _emoji);
}

void DraftTile::animateIn() {
	_appear.start(
		[=] { update(); },
		0.,
		1.,
		kTileDuration,
		anim::easeOutCubic);
}

void DraftTile::setEmptyBoard(bool empty) {
	if (_emptyBoard != empty) {
		_emptyBoard = empty;
		update();
	}
}

void DraftTile::setDropTarget(bool target) {
	if (_dropTarget != target) {
		_dropTarget = target;
		update();
	}
}

void DraftTile::setDragHandlers(
		Fn<void(QPoint, QPoint)> moved,
		Fn<void()> done) {
	_dragMoved = std::move(moved);
	_dragDone = std::move(done);
	setCursor(Qt::OpenHandCursor);
}

void DraftTile::animatePositionFrom(QPoint position) {
	_position.stop();
	const auto target = pos();
	if (position == target) {
		return;
	}
	move(position);
	_position.start(
		[=](float64 progress) {
			const auto offset = (target - position) * progress;
			move(position + offset);
		},
		0.,
		1.,
		kTileDuration,
		anim::easeOutCubic);
}

void DraftTile::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressGlobal = e->globalPosition().toPoint();
		_pressLocal = e->position().toPoint();
	}
	AbstractButton::mousePressEvent(e);
}

void DraftTile::mouseMoveEvent(QMouseEvent *e) {
	const auto global = e->globalPosition().toPoint();
	const auto distance = (global - _pressGlobal).manhattanLength();
	const auto threshold = QApplication::startDragDistance();
	const auto started = isDown() && distance >= threshold;
	const auto held = bool(e->buttons() & Qt::LeftButton);
	if (_dragMoved && !isDisabled() && held && (_dragging || started)) {
		if (!_dragging) {
			_dragging = true;
			_position.stop();
			clearState();
			setCursor(Qt::ClosedHandCursor);
		}
		_dragMoved(global, _pressLocal);
		e->accept();
	} else {
		AbstractButton::mouseMoveEvent(e);
	}
}

void DraftTile::mouseReleaseEvent(QMouseEvent *e) {
	if (_dragging && e->button() == Qt::LeftButton) {
		_dragging = false;
		setCursor(Qt::OpenHandCursor);
		e->accept();
		_dragDone();
	} else {
		AbstractButton::mouseReleaseEvent(e);
	}
}

void DraftTile::onStateChanged(State was, StateChangeSource source) {
	const auto over = isOver();
	if (bool(was & StateFlag::Over) == over) {
		update();
		return;
	}
	const auto target = over ? 1. : 0.;
	const auto addTile = _emoji.isEmpty();
	_hover.start(
		[=] { update(); },
		_hover.value(1. - target),
		target,
		addTile ? kAddTileHoverDuration : kTileDuration,
		addTile ? anim::sineInOut : anim::easeOutCubic);
}

void DraftTile::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto margins = st::stickerPackTileMargins;
	const auto bounds = QRectF(rect().marginsRemoved(margins));
	const auto progress = _appear.value(1.);
	const auto opacity = progress * (isDisabled() ? .5 : 1.);
	p.setOpacity(opacity);
	p.translate(0, (1. - progress) * st::stickerPackTileSlide);
	const auto hover = _hover.value(isOver() ? 1. : 0.);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgOver);
	const auto radius = st::stickerPackTileRadius;
	p.drawRoundedRect(bounds, radius, radius);
	if (_emptyBoard) {
		paintEmptyBoard(p, bounds, hover);
	}
	if (hover > 0. || hasFocus() || _dropTarget) {
		const auto border = (hasFocus() || _dropTarget) ? 1. : hover;
		p.setOpacity(opacity * border);
		p.setPen(st::windowActiveTextFg->p);
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(bounds, radius, radius);
		p.setPen(Qt::NoPen);
		p.setOpacity(opacity);
	}
	if (_emptyBoard) {
		return;
	}
	const auto thumbnail = _media ? _media->getStickerSmall() : nullptr;
	const auto image = thumbnail ? thumbnail->original() : _image;
	if (_emoji.isEmpty() || image.isNull()) {
		const auto &icon = _emoji.isEmpty()
			? st::stickerPackTileAdd
			: st::menuIconStickers;
		icon.paintInCenter(p, bounds.toRect());
		return;
	}
	const auto available = bounds.toRect().marginsRemoved(
		st::stickerPackTileImageMargins);
	const auto size = image.size().scaled(
		available.size(),
		Qt::KeepAspectRatio);
	auto target = Rect(size);
	target.moveCenter(rect::center(available));
	p.drawImage(target, image);
	p.setPen(st::windowFg);
	p.setFont(st::stickerPackTileEmoji);
	const auto emojiBounds = bounds.marginsRemoved(
		st::stickerPackTileEmojiMargins);
	const auto text = p.fontMetrics().elidedText(
		_emoji,
		Qt::ElideRight,
		emojiBounds.width());
	p.drawText(emojiBounds, style::al_bottom, text);
}

void DraftTile::paintEmptyBoard(QPainter &p, QRectF bounds, float64 hover) {
	const auto side = st::stickerPackEmptyCardSize;
	const auto center = QPointF(
		rect::center(bounds).x(),
		bounds.y() + st::stickerPackEmptyCardsTop);
	const auto card = Rect(QSizeF(side, side)).translated(
		-side / 2.,
		-side / 2.);
	const auto draw = [&](int direction) {
		p.save();
		const auto spread = st::stickerPackEmptyCardSpread
			+ st::stickerPackEmptyCardHoverSpread * hover;
		const auto offset = QPointF(
			direction * spread,
			direction
				? (side / 8.) * (1. - hover)
				: -st::stickerPackEmptyCenterLift * hover);
		p.translate(center + offset);
		p.rotate(direction * (12. + 9. * hover));
		const auto tint = anim::color(
			st::windowBg,
			st::windowActiveTextFg,
			direction ? .13 : .03);
		p.setBrush(tint);
		const auto radius = st::stickerPackTileRadius;
		p.drawRoundedRect(card, radius, radius);
		p.restore();
	};
	draw(-1);
	draw(1);
	draw(0);
	const auto lift = QPointF(0, st::stickerPackEmptyCenterLift * hover);
	const auto iconCenter = center - lift;
	st::stickerPackTileAdd.paintInCenter(p, card.translated(iconCenter));
	p.setPen(st::windowActiveTextFg);
	p.setFont(st::stickerPackEmptyTitle);
	const auto text = bounds.marginsRemoved(st::stickerPackEmptyTitleMargins);
	p.drawText(text, style::al_bottom, tr::lng_attach_photo_or_video(tr::now));
}

class DraftBoard final : public Ui::RpWidget {
public:
	DraftBoard(
		QWidget *parent,
		Fn<void(DraftTile*, int)> action,
		Fn<void(int, int)> reordered,
		Fn<void(int)> scroll);
	void add(QImage image, QString emoji, DocumentData *existing = nullptr);
	void remove(int index);
	void move(int index, int to);
	void setEditingEnabled(bool enabled, bool canAdd);
	void setImportTarget(bool target);
	void focusAdd();

protected:
	int resizeGetHeight(int width) override;
	void visibleTopBottomUpdated(int top, int bottom) override;

private:
	void layoutTiles(int width);
	void dragTile(not_null<DraftTile*> tile, QPoint global, QPoint offset);
	void finishDrag();
	void updateDropTarget(DraftTile *tile);

	std::vector<DraftTile*> _tiles;
	const Fn<void(DraftTile*, int)> _action;
	const Fn<void(int, int)> _reordered;
	const Fn<void(int)> _scroll;
	const not_null<DraftTile*> _add;
	DraftTile *_dragged = nullptr;
	DraftTile *_target = nullptr;
	QPoint _dragOrigin;
	QPoint _dragGlobal;
	QPoint _dragOffset;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	int _scrollStep = 0;
	base::Timer _dragScroll;

};

DraftBoard::DraftBoard(
	QWidget *parent,
	Fn<void(DraftTile*, int)> action,
	Fn<void(int, int)> reordered,
	Fn<void(int)> scroll)
: RpWidget(parent)
, _action(std::move(action))
, _reordered(std::move(reordered))
, _scroll(std::move(scroll))
, _add(Ui::CreateChild<DraftTile>(this, QImage(), QString()))
, _dragScroll([=] {
	_scroll(_scrollStep);
	dragTile(_dragged, _dragGlobal, _dragOffset);
}) {
	_add->setClickedCallback([=] { _action(_add, -1); });
}

void DraftBoard::add(QImage image, QString emoji, DocumentData *existing) {
	const auto tile = Ui::CreateChild<DraftTile>(
		this,
		std::move(image),
		std::move(emoji),
		existing);
	_tiles.push_back(tile);
	tile->setClickedCallback([=] {
		const auto i = ranges::find(_tiles, tile);
		if (i != end(_tiles)) {
			_action(tile, int(i - begin(_tiles)));
		}
	});
	tile->setDragHandlers(
		[=](QPoint global, QPoint offset) { dragTile(tile, global, offset); },
		[=] { finishDrag(); });
	tile->show();
	tile->animateIn();
	resizeToWidth(width());
}

void DraftBoard::remove(int index) {
	const auto tile = _tiles[index];
	_tiles.erase(begin(_tiles) + index);
	tile->hide();
	tile->deleteLater();
	resizeToWidth(width());
}

void DraftBoard::move(int index, int to) {
	auto positions = std::vector<QPoint>();
	positions.reserve(_tiles.size());
	for (const auto tile : _tiles) {
		positions.push_back(tile->pos());
	}
	MoveSticker(_tiles, index, to);
	MoveSticker(positions, index, to);
	layoutTiles(width());
	for (auto i = 0; i != _tiles.size(); ++i) {
		_tiles[i]->animatePositionFrom(positions[i]);
	}
}

void DraftBoard::setEditingEnabled(bool enabled, bool canAdd) {
	_add->setDisabled(!canAdd);
	for (const auto tile : _tiles) {
		tile->setDisabled(!enabled);
	}
}

void DraftBoard::setImportTarget(bool target) {
	_add->setDropTarget(target);
}

void DraftBoard::visibleTopBottomUpdated(int top, int bottom) {
	_visibleTop = top;
	_visibleBottom = bottom;
}

void DraftBoard::dragTile(
		not_null<DraftTile*> tile,
		QPoint global,
		QPoint offset) {
	if (!_dragged) {
		_dragged = tile;
		_dragOrigin = tile->pos();
		tile->raise();
	}
	_dragGlobal = global;
	_dragOffset = offset;
	const auto local = mapFromGlobal(global);
	tile->move(local - offset);

	const auto side = st::stickerPackTileSize;
	const auto columns = std::max(width() / side, 1);
	const auto margin = (width() - columns * side) / 2;
	const auto x = style::RightToLeft() ? width() - 1 - local.x() : local.x();
	const auto column = std::clamp((x - margin) / side, 0, columns - 1);
	const auto row = std::max(local.y() / side, 0);
	const auto last = int(_tiles.size()) - 1;
	const auto target = std::min(row * columns + column, last);
	updateDropTarget(_tiles[target] == tile ? nullptr : _tiles[target]);

	const auto edge = st::stickerPackDragScrollEdge;
	_scrollStep = (local.y() < _visibleTop + edge && _visibleTop > 0)
		? -st::stickerPackDragScrollStep
		: (local.y() >= _visibleBottom - edge && _visibleBottom < height())
		? st::stickerPackDragScrollStep
		: 0;
	if (!_scrollStep) {
		_dragScroll.cancel();
	} else if (!_dragScroll.isActive()) {
		_dragScroll.callEach(kDragScrollInterval);
	}
}

void DraftBoard::updateDropTarget(DraftTile *tile) {
	if (_target == tile) {
		return;
	}
	if (_target) {
		_target->setDropTarget(false);
	}
	_target = tile;
	if (_target) {
		_target->setDropTarget(true);
	}
}

void DraftBoard::finishDrag() {
	_dragScroll.cancel();
	const auto dragged = base::take(_dragged);
	const auto target = _target;
	updateDropTarget(nullptr);
	if (target) {
		const auto from = ranges::find(_tiles, dragged) - begin(_tiles);
		const auto to = ranges::find(_tiles, target) - begin(_tiles);
		_reordered(int(from), int(to));
	} else {
		const auto position = dragged->pos();
		dragged->move(_dragOrigin);
		dragged->animatePositionFrom(position);
	}
}

void DraftBoard::focusAdd() {
	_add->setFocus(Qt::TabFocusReason);
}

int DraftBoard::resizeGetHeight(int width) {
	layoutTiles(width);
	return _add->y() + _add->height();
}

void DraftBoard::layoutTiles(int width) {
	const auto empty = _tiles.empty();
	_add->setEmptyBoard(empty);
	if (empty) {
		_add->resize(width, st::stickerPackEmptyHeight);
		_add->move(0, st::stickerPackEmptyTopSkip);
		return;
	}
	const auto side = st::stickerPackTileSize;
	const auto columns = std::max(width / side, 1);
	const auto offset = (width - columns * side) / 2;
	const auto place = [&](not_null<DraftTile*> tile, int i) {
		tile->resize(side, side);
		tile->moveToLeft(offset + (i % columns) * side, (i / columns) * side);
	};
	for (auto i = 0; i != _tiles.size(); ++i) {
		if (_tiles[i] != _dragged) {
			place(_tiles[i], i);
		}
	}
	place(_add, int(_tiles.size()));
}

class PackDraft final : public QObject {
public:
	PackDraft(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<ChatHelpers::Show> show,
		Data::StickersType type);

private:
	bool eventFilter(QObject *watched, QEvent *e) override;
	void tileAction(not_null<DraftTile*> tile, int index);
	void append(DraftSticker sticker);
	[[nodiscard]] bool canAdd() const;
	bool importMedia(const QMimeData *data);
	void importFiles(QStringList files);
	void refreshDraft();
	void cancel();
	void publish();
	void uploadNext(size_t index = 0);
	void createSet();
	void created(const MTPmessages_StickerSet &result);
	void failed(QString error);
	void showLinkError(QString text);
	void setStatus(QString text);
	void setBusy(bool busy);
	[[nodiscard]] int limit() const;

	const not_null<Ui::GenericBox*> _box;
	const std::shared_ptr<ChatHelpers::Show> _show;
	const not_null<Main::Session*> _session;
	const Data::StickersType _type;
	MTP::Sender _api;
	mtpRequestId _lookupRequest = 0;
	std::vector<DraftEntry> _stickers;
	std::unique_ptr<Api::StickerUpload> _upload;
	QString _title;
	QString _shortName;
	bool _busy = false;
	bool _refreshedReferences = false;
	DraftBoard *_board = nullptr;
	Ui::InputField *_titleField = nullptr;
	Ui::InputField *_linkField = nullptr;
	Ui::SlideWrap<Ui::FlatLabel> *_linkError = nullptr;
	Ui::SlideWrap<Ui::FlatLabel> *_count = nullptr;
	Ui::SlideWrap<Ui::FlatLabel> *_status = nullptr;
	Ui::RoundButton *_publish = nullptr;
	Ui::RoundButton *_cancel = nullptr;

};

PackDraft::PackDraft(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<ChatHelpers::Show> show,
	Data::StickersType type)
: QObject(box)
, _box(box)
, _show(std::move(show))
, _session(&_show->session())
, _type(type)
, _api(&_session->mtp()) {
	const auto emoji = (_type == Data::StickersType::Emoji);
	box->setTitle(emoji
		? tr::lng_sticker_pack_create_emoji()
		: tr::lng_sticker_pack_create());
	const auto &boxStyle = st::stickerPackCreatorBox;
	box->setStyle(boxStyle);
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::stickerPackBoxMaxHeight
		- boxStyle.buttonPadding.bottom());
	box->setCloseByOutsideClick(false);
	box->setCloseByEscape(false);

	auto title = object_ptr<Ui::InputField>(
		box,
		st::editStickerSetNameField,
		tr::lng_sticker_pack_name());
	_titleField = box->addRow(std::move(title), st::stickerPackNameMargins);
	_titleField->setMaxLength(kTitleLimit);
	auto link = object_ptr<Ui::InputField>(
		box,
		st::editStickerSetNameField,
		tr::lng_sticker_pack_link());
	_linkField = box->addRow(std::move(link));
	_linkField->setMaxLength(kLinkLimit);
	const auto import = [=](
			not_null<const QMimeData*> data,
			Ui::InputField::MimeAction action) {
		return (action == Ui::InputField::MimeAction::Check)
			? (canAdd() && CanImportMedia(data))
			: importMedia(data);
	};
	_titleField->setMimeDataHook(import);
	_linkField->setMimeDataHook(import);
	auto error = object_ptr<Ui::FlatLabel>(
		box,
		rpl::single(QString()),
		st::boxAttentionDividerLabel);
	auto errorWrap = object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
		box,
		std::move(error),
		st::stickerPackLinkErrorPadding);
	errorWrap->hide(anim::type::instant);
	_linkError = box->addRow(std::move(errorWrap));
	box->setFocusCallback([=] { _titleField->setFocusFast(); });

	Ui::AddSkip(box->verticalLayout());
	const auto subtitlePadding = st::defaultSubsectionTitlePadding
		+ st::stickerPackStatusPadding;
	auto countLabel = object_ptr<Ui::FlatLabel>(
		box,
		rpl::single(QString()),
		st::defaultSubsectionTitle);
	auto count = object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
		box,
		std::move(countLabel),
		subtitlePadding);
	count->hide(anim::type::instant);
	_count = box->verticalLayout()->add(std::move(count));

	auto board = object_ptr<DraftBoard>(
		box,
		[=](DraftTile *tile, int index) { tileAction(tile, index); },
		[=](int from, int to) {
			MoveSticker(_stickers, from, to);
			_board->move(from, to);
		},
		[=](int shift) { box->scrollToY(box->scrollTop() + shift); });
	_board = box->addRow(std::move(board), st::stickerPackBoardMargins);
	box->setAcceptDrops(true);
	box->installEventFilter(this);
	auto footer = object_ptr<Ui::VerticalLayout>(box);
	Ui::AddSkip(footer.data());
	auto statusLabel = object_ptr<Ui::FlatLabel>(
		footer.data(),
		rpl::single(QString()),
		st::defaultSubsectionTitle);
	auto status = object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
		footer.data(),
		std::move(statusLabel),
		subtitlePadding);
	status->hide(anim::type::instant);
	_status = footer->add(std::move(status));
	auto actions = Ui::StackedBoxActions(
		footer.data(),
		st::stickerPackActionMargins,
		st::stickerPackActionSkip);
	_publish = actions.add(tr::lng_sticker_pack_publish());
	_publish->setFocusPolicy(Qt::StrongFocus);
	_publish->setClickedCallback([=] { publish(); });

	_cancel = actions.add(tr::lng_cancel());
	_cancel->setFocusPolicy(Qt::StrongFocus);
	_cancel->setClickedCallback([=] { cancel(); });
	box->setPinnedToBottomContent(std::move(footer));
	_titleField->changes() | rpl::on_next([=] {
		refreshDraft();
	}, box->lifetime());
	_titleField->submits() | rpl::on_next([=] {
		_linkField->setFocusFast();
	}, box->lifetime());
	_linkField->changes() | rpl::on_next([=] {
		_linkError->hide(anim::type::normal);
	}, box->lifetime());
	_linkField->submits() | rpl::on_next([=] {
		if (_stickers.empty()) {
			_board->focusAdd();
		} else {
			publish();
		}
	}, box->lifetime());
	refreshDraft();
}

int PackDraft::limit() const {
	return (_type == Data::StickersType::Emoji)
		? Api::kEmojiInOwnedSetMax
		: Api::kStickersInOwnedSetMax;
}

void PackDraft::refreshDraft() {
	const auto count = int(_stickers.size());
	const auto disabled = _busy
		|| !count
		|| _titleField->getLastText().trimmed().isEmpty();
	Ui::SetButtonBusy(_publish, disabled);
	_board->setEditingEnabled(!_busy, canAdd());
	if (count) {
		const auto &phrase = (_type == Data::StickersType::Emoji)
			? tr::lng_custom_emoji_count
			: tr::lng_stickers_count;
		_count->entity()->setText(phrase(tr::now, lt_count, count));
	}
	_count->toggle(count > 0, anim::type::instant);
	if (!_busy) {
		setStatus(QString());
	}
}

void PackDraft::tileAction(not_null<DraftTile*> tile, int index) {
	if (_busy || (index < 0 && !canAdd())) {
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(
		tile.get(),
		st::popupMenuWithIcons);
	if (index < 0) {
		const auto emoji = (_type == Data::StickersType::Emoji);
		const auto create = emoji
			? tr::lng_emoji_create_new
			: tr::lng_stickers_create_new;
		const auto select = emoji
			? tr::lng_emoji_add_existing
			: tr::lng_stickers_add_existing;
		menu->addAction(
			create(tr::now),
			[=] {
				const auto prepared = [=](Api::PreparedSticker sticker) {
					append(std::move(sticker));
				};
				auto done = crl::guard(this, prepared);
				Api::OpenPrepareStickerFlow(_show, _type, std::move(done));
			},
			&st::menuIconStickerCreate);
		menu->addAction(
			select(tr::now),
			[=] {
				auto done = crl::guard(this, [=](ExistingSticker document) {
					append(document);
				});
				ShowStickerPackPicker(_show, _type, std::move(done));
			},
			&st::menuIconStickerAdd);
	} else {
		menu->addAction(
			tr::lng_box_remove(tr::now),
			[=] {
				_stickers.erase(begin(_stickers) + index);
				_board->remove(index);
				refreshDraft();
			},
			&st::menuIconDelete);
	}
	menu->popup(tile->mapToGlobal(QPoint(0, tile->height())));
}

bool PackDraft::canAdd() const {
	return !_busy && _stickers.size() < limit();
}

void PackDraft::append(DraftSticker sticker) {
	if (!canAdd()) {
		return;
	}
	if (const auto existing = std::get_if<ExistingSticker>(&sticker)) {
		const auto document = *existing;
		const auto isSame = [&](const DraftEntry &entry) {
			const auto value = std::get_if<ExistingSticker>(&entry.sticker);
			return value && *value == document;
		};
		if (ranges::any_of(_stickers, isSame)) {
			_show->showToast(tr::lng_stickers_already_in_set(tr::now));
			return;
		}
		_board->add({}, Api::StickerEmojiOrDefault(document), document);
	} else {
		const auto &prepared = std::get<Api::PreparedSticker>(sticker);
		_board->add(prepared.preview, prepared.emoji);
	}
	_stickers.push_back({ .sticker = std::move(sticker) });
	refreshDraft();
}

bool PackDraft::importMedia(const QMimeData *data) {
	if (!canAdd() || !CanImportMedia(data)) {
		return false;
	}
	if (data->hasImage()) {
		auto image = qvariant_cast<QImage>(data->imageData());
		if (!image.isNull()) {
			const auto appendSticker = [=](Api::PreparedSticker sticker) {
				append(std::move(sticker));
			};
			auto prepared = crl::guard(this, appendSticker);
			Api::OpenPrepareStickerFlow(
				_show,
				_type,
				std::move(image),
				std::move(prepared));
			return true;
		}
	}
	auto files = QStringList();
	for (const auto &url : data->urls()) {
		if (url.isLocalFile()) {
			files.push_back(url.toLocalFile());
		}
	}
	if (files.isEmpty()) {
		return false;
	}
	importFiles(std::move(files));
	return true;
}

void PackDraft::importFiles(QStringList files) {
	if (files.isEmpty() || !canAdd()) {
		return;
	}
	auto path = files.takeFirst();
	const auto next = [=, files = std::move(files)] {
		if (!files.isEmpty() && canAdd()) {
			Ui::PostponeCall(this, [=] { importFiles(files); });
		}
	};
	auto prepared = crl::guard(this, [=](Api::PreparedSticker sticker) {
		append(std::move(sticker));
		next();
	});
	if (!Api::OpenPrepareStickerFlow(
			_show,
			_type,
			std::move(path),
			std::move(prepared))) {
		next();
	}
}

bool PackDraft::eventFilter(QObject *watched, QEvent *e) {
	const auto type = e->type();
	const auto dropping = type == QEvent::Drop;
	const auto dragging = type == QEvent::DragEnter
		|| type == QEvent::DragMove;
	if (type == QEvent::DragLeave) {
		_board->setImportTarget(false);
	} else if (dragging || dropping) {
		const auto drop = static_cast<QDropEvent*>(e);
		const auto accepted = dropping
			? importMedia(drop->mimeData())
			: (canAdd() && CanImportMedia(drop->mimeData()));
		_board->setImportTarget(accepted && dragging);
		if (accepted) {
			drop->setDropAction(Qt::CopyAction);
			drop->accept();
			return true;
		}
	} else if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
		const auto key = static_cast<QKeyEvent*>(e);
		if (key->matches(QKeySequence::Paste)) {
			const auto data = QApplication::clipboard()->mimeData();
			const auto accepted = (type == QEvent::KeyPress)
				? importMedia(data)
				: (canAdd() && CanImportMedia(data));
			if (accepted) {
				key->accept();
				return true;
			}
		}
	}
	return QObject::eventFilter(watched, e);
}

void PackDraft::cancel() {
	if (_busy) {
		if (!_upload && !_lookupRequest) {
			return;
		}
		if (const auto id = base::take(_lookupRequest)) {
			_api.request(id).cancel();
		}
		_upload.reset();
		setBusy(false);
		return;
	}
	if (_stickers.empty()
		&& _titleField->getLastText().isEmpty()
		&& _linkField->getLastText().isEmpty()) {
		_box->closeBox();
		return;
	}
	const auto draft = base::make_weak(_box.get());
	auto confirm = Box([=](not_null<Ui::GenericBox*> box) {
		box->setCloseByOutsideClick(false);
		auto args = Ui::ConfirmBoxArgs{
			.text = tr::lng_sticker_pack_discard(),
			.confirmed = [=](Fn<void()> close) {
				close();
				if (draft) {
					draft->closeBox();
				}
			},
			.confirmText = tr::lng_story_discard_button(),
			.confirmStyle = &st::attentionBoxButton,
		};
		Ui::ConfirmBox(box, std::move(args));
	});
	_show->showBox(std::move(confirm));
}

void PackDraft::setBusy(bool busy) {
	_busy = busy;
	_titleField->setEnabled(!busy);
	_linkField->setEnabled(!busy);
	Ui::SetButtonBusy(_cancel, false);
	refreshDraft();
}

void PackDraft::publish() {
	if (_busy || _stickers.empty()) {
		return;
	}
	_title = _titleField->getLastText().trimmed();
	_shortName = _linkField->getLastText().trimmed();
	if (_title.isEmpty()) {
		_titleField->showError();
		return;
	}
	static const auto pattern = QRegularExpression(
		u"\\A[A-Za-z][A-Za-z0-9_]{0,63}\\z"_q);
	if (!_shortName.isEmpty()
		&& (!pattern.match(_shortName).hasMatch()
			|| _shortName.contains(u"__"_q))) {
		static const auto badSymbols = QRegularExpression(u"[^A-Za-z0-9_]"_q);
		showLinkError(badSymbols.match(_shortName).hasMatch()
			? tr::lng_create_channel_link_bad_symbols(tr::now)
			: tr::lng_create_channel_link_invalid(tr::now));
		return;
	}
	_linkError->hide(anim::type::normal);
	_refreshedReferences = false;
	setBusy(true);
	setStatus(tr::lng_sticker_pack_preparing(tr::now));
	if (!_shortName.isEmpty()) {
		auto request = MTPstickers_CheckShortName(MTP_string(_shortName));
		auto pending = _api.request(std::move(request));
		_lookupRequest = pending.done([=](const MTPBool &available) {
			_lookupRequest = 0;
			if (mtpIsTrue(available)) {
				uploadNext();
			} else {
				failed(u"SHORT_NAME_OCCUPIED"_q);
			}
		}).fail([=](const MTP::Error &error) {
			_lookupRequest = 0;
			failed(error.type());
		}).handleFloodErrors().send();
		return;
	}
	auto request = MTPstickers_SuggestShortName(MTP_string(_title));
	auto pending = _api.request(std::move(request));
	_lookupRequest = pending.done(
		[=](const MTPstickers_SuggestedShortName &result) {
			_lookupRequest = 0;
			_shortName = qs(result.data().vshort_name());
			uploadNext();
		}).fail([=](const MTP::Error &error) {
			_lookupRequest = 0;
			failed(error.type());
		}).handleFloodErrors().send();
}

void PackDraft::uploadNext(size_t index) {
	while (index < _stickers.size()) {
		const auto &entry = _stickers[index];
		if (!entry.uploaded
			&& std::holds_alternative<Api::PreparedSticker>(entry.sticker)) {
			break;
		}
		++index;
	}
	if (index == _stickers.size()) {
		createSet();
		return;
	}
	const auto &sticker = std::get<Api::PreparedSticker>(
		_stickers[index].sticker);
	_upload = std::make_unique<Api::StickerUpload>(
		_session,
		StickerSetIdentifier(),
		sticker.bytes,
		sticker.dimensions,
		sticker.emoji,
		_type,
		sticker.videoDuration);
	const auto progress = [=](int percent) {
		const auto text = tr::lng_sticker_pack_uploading(
			tr::now,
			lt_index,
			QString::number(index + 1),
			lt_total,
			QString::number(_stickers.size()),
			lt_percent,
			QString::number(percent));
		setStatus(text);
	};
	progress(0);
	Ui::SetButtonBusy(_cancel, false);
	_upload->startDocument(
		[=, emoji = sticker.emoji](MTPInputDocument document) {
			_stickers[index].uploaded = Api::MakeStickerSetItem(
				document,
				emoji);
			uploadNext(index + 1);
		},
		[=](QString error) { failed(std::move(error)); },
		progress);
}

void PackDraft::createSet() {
	_upload.reset();
	Ui::SetButtonBusy(_cancel, true);
	setStatus(tr::lng_sticker_pack_publishing(tr::now));
	using Flag = MTPstickers_CreateStickerSet::Flag;
	const auto flags = (_type == Data::StickersType::Emoji)
		? Flag::f_emojis
		: Flag(0);
	auto existing = std::vector<ExistingSticker>();
	auto items = QVector<MTPInputStickerSetItem>();
	items.reserve(_stickers.size());
	for (const auto &entry : _stickers) {
		if (const auto document = std::get_if<ExistingSticker>(
				&entry.sticker)) {
			existing.push_back(*document);
			auto item = Api::MakeStickerSetItem(
				(*document)->mtpInput(),
				Api::StickerEmojiOrDefault(*document));
			items.push_back(std::move(item));
		} else {
			items.push_back(*entry.uploaded);
		}
	}
	auto request = MTPstickers_CreateStickerSet(
		MTP_flags(flags),
		MTP_inputUserSelf(),
		MTP_string(_title),
		MTP_string(_shortName),
		MTPInputDocument(),
		MTP_vector<MTPInputStickerSetItem>(std::move(items)),
		MTPstring());
	auto pending = _api.request(std::move(request));
	pending.done([=](const MTPmessages_StickerSet &result) {
		created(result);
	}).fail([=, existing = std::move(existing)](const MTP::Error &error) {
		if (error.code() == 400
			&& error.type().startsWith(u"FILE_REFERENCE_"_q)) {
			auto indexed = false;
			const auto index = error.type()
				.section(u'_', 2, 2)
				.toUInt(&indexed);
			if (indexed && index < _stickers.size()) {
				_stickers[index].uploaded.reset();
			} else {
				for (auto &entry : _stickers) {
					entry.uploaded.reset();
				}
			}
			if (!std::exchange(_refreshedReferences, true)) {
				const auto retry = crl::guard(this, [=] { uploadNext(); });
				if (!Api::RefreshStickerFileReferences(existing, retry)) {
					uploadNext();
				}
				return;
			}
		}
		failed(error.type());
	}).handleFloodErrors().send();
}

void PackDraft::created(const MTPmessages_StickerSet &result) {
	if (result.type() != mtpc_messages_stickerSet) {
		failed(QString());
		return;
	}
	const auto &data = result.c_messages_stickerSet();
	auto &stickers = _session->data().stickers();
	const auto set = stickers.feedSetFull(data);
	stickers.notifySetCreated(set->id);
	if (set->flags & Data::StickersSetFlag::Installed) {
		stickers.installLocally(set->id);
	}
	const auto show = _show;
	_box->closeBox();
	show->showBox(Box<StickerSetBox>(show, set));
	show->showToast(tr::lng_sticker_pack_created(tr::now));
}

void PackDraft::failed(QString error) {
	_upload.reset();
	setBusy(false);
	if (error == u"SHORT_NAME_OCCUPIED"_q
		|| error == u"PACK_SHORT_NAME_OCCUPIED"_q) {
		showLinkError(tr::lng_create_channel_link_occupied(tr::now));
	} else if (error == u"SHORT_NAME_INVALID"_q
		|| error == u"PACK_SHORT_NAME_INVALID"_q) {
		showLinkError(tr::lng_create_channel_link_invalid(tr::now));
	} else {
		setStatus(tr::lng_sticker_pack_publish_failed(tr::now));
	}
}

void PackDraft::setStatus(QString text) {
	if (!text.isEmpty()) {
		_status->entity()->setText(text);
		_status->show(anim::type::instant);
	} else {
		_status->hide(anim::type::instant);
	}
}

void PackDraft::showLinkError(QString text) {
	_linkError->entity()->setText(text);
	_linkError->show(anim::type::normal);
	_linkField->showError();
}

}

void ShowStickerPackCreator(
		std::shared_ptr<ChatHelpers::Show> show,
		Data::StickersType type) {
	auto box = Box([=](not_null<Ui::GenericBox*> box) {
		Ui::CreateChild<PackDraft>(box, show, type);
	});
	show->showBox(std::move(box));
}
