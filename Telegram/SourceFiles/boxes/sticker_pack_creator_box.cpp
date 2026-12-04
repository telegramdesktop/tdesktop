/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/sticker_pack_creator_box.h"

#include "api/api_stickers_creator.h"
#include "boxes/sticker_creator_box.h"
#include "boxes/sticker_set_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/effects/animations.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_boxes.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_sticker_pack_creator_box.h"
#include "styles/style_widgets.h"

#include <QtCore/QRegularExpression>

namespace {

constexpr auto kTitleLimit = 64;
constexpr auto kLinkLimit = 64;
constexpr auto kTileDuration = crl::time(240);

class DraftTile final : public Ui::AbstractButton {
public:
	DraftTile(QWidget *parent, QImage image, QString emoji);
	void animateIn();
	void setEmptyBoard(bool empty);

protected:
	void paintEvent(QPaintEvent *e) override;
	void onStateChanged(State was, StateChangeSource source) override;

private:
	void paintEmptyBoard(Painter &p, QRectF bounds, float64 hover);

	const QImage _image;
	const QString _emoji;
	Ui::Animations::Simple _appear;
	Ui::Animations::Simple _hover;
	bool _emptyBoard = false;

};

DraftTile::DraftTile(QWidget *parent, QImage image, QString emoji)
: AbstractButton(parent)
, _image(std::move(image))
, _emoji(std::move(emoji)) {
	setFocusPolicy(Qt::StrongFocus);
	setPointerCursor(true);
	setIsMenuButton(!_emoji.isEmpty());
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

void DraftTile::onStateChanged(State was, StateChangeSource source) {
	const auto target = isOver() ? 1. : 0.;
	_hover.start(
		[=] { update(); },
		_hover.value(1. - target),
		target,
		kTileDuration);
}

void DraftTile::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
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
	if (hover > 0. || hasFocus()) {
		p.setOpacity(opacity * (hasFocus() ? 1. : hover));
		p.setPen(st::windowActiveTextFg->p);
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(bounds, radius, radius);
		p.setPen(Qt::NoPen);
		p.setOpacity(opacity);
	}
	if (_emptyBoard) {
		return;
	}
	if (_emoji.isEmpty() || _image.isNull()) {
		const auto &icon = _emoji.isEmpty()
			? st::stickerPackTileAdd
			: st::menuIconStickers;
		icon.paintInCenter(p, bounds.toRect());
		return;
	}
	const auto available = bounds.toRect().marginsRemoved(
		st::stickerPackTileImageMargins);
	const auto size = _image.size().scaled(
		available.size(),
		Qt::KeepAspectRatio);
	auto target = Rect(size);
	target.moveCenter(rect::center(available));
	p.drawImage(target, _image);
	p.setPen(st::windowFg);
	p.setFont(st::stickerPackTileEmoji);
	const auto text = p.fontMetrics().elidedText(
		_emoji,
		Qt::ElideRight,
		bounds.width());
	const auto emojiBounds = bounds.marginsRemoved(
		st::stickerPackTileEmojiMargins);
	p.drawText(emojiBounds, style::al_bottom, text);
}

void DraftTile::paintEmptyBoard(Painter &p, QRectF bounds, float64 hover) {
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
	DraftBoard(QWidget *parent, Fn<void(DraftTile*, int)> action);
	void add(const Api::PreparedSticker &sticker);
	void remove(int index);
	void move(int index, int to);
	void setAcceptsStickers(bool accepts);
	void focusAdd();

protected:
	int resizeGetHeight(int width) override;

private:
	void layoutTiles(int width);

	std::vector<DraftTile*> _tiles;
	const Fn<void(DraftTile*, int)> _action;
	const not_null<DraftTile*> _add;

};

DraftBoard::DraftBoard(QWidget *parent, Fn<void(DraftTile*, int)> action)
: RpWidget(parent)
, _action(std::move(action))
, _add(Ui::CreateChild<DraftTile>(this, QImage(), QString())) {
	_add->setClickedCallback([=] { _action(_add, -1); });
}

void DraftBoard::add(const Api::PreparedSticker &sticker) {
	const auto tile = Ui::CreateChild<DraftTile>(
		this,
		sticker.preview,
		sticker.emoji);
	_tiles.push_back(tile);
	tile->setClickedCallback([=] {
		const auto i = ranges::find(_tiles, tile);
		if (i != end(_tiles)) {
			_action(tile, int(i - begin(_tiles)));
		}
	});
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
	ranges::swap(_tiles[index], _tiles[to]);
	layoutTiles(width());
	_tiles[to]->animateIn();
}

void DraftBoard::setAcceptsStickers(bool accepts) {
	_add->setDisabled(!accepts);
}

void DraftBoard::focusAdd() {
	_add->setFocus(Qt::TabFocusReason);
}

int DraftBoard::resizeGetHeight(int width) {
	layoutTiles(width);
	if (_tiles.empty()) {
		return st::stickerPackEmptyHeight;
	}
	const auto columns = std::max(width / st::stickerPackTileSize, 1);
	const auto rows = int(_tiles.size()) / columns + 1;
	return rows * st::stickerPackTileSize;
}

void DraftBoard::layoutTiles(int width) {
	const auto empty = _tiles.empty();
	_add->setEmptyBoard(empty);
	if (empty) {
		_add->resize(width, st::stickerPackEmptyHeight);
		_add->move(0, 0);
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
		place(_tiles[i], i);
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
	void tileAction(not_null<DraftTile*> tile, int index);
	void refreshDraft();
	void cancel();
	void publish();
	void uploadNext();
	void createSet();
	void created(const MTPmessages_StickerSet &result);
	void failed(QString error);
	void showLinkError(QString text);
	void setBusy(bool busy);
	[[nodiscard]] int limit() const;

	const not_null<Ui::GenericBox*> _box;
	const std::shared_ptr<ChatHelpers::Show> _show;
	const not_null<Main::Session*> _session;
	const Data::StickersType _type;
	MTP::Sender _api;
	mtpRequestId _lookupRequest = 0;
	std::vector<Api::PreparedSticker> _stickers;
	QVector<MTPInputStickerSetItem> _uploaded;
	std::unique_ptr<Api::StickerUpload> _upload;
	QString _title;
	QString _shortName;
	bool _busy = false;
	DraftBoard *_board = nullptr;
	Ui::InputField *_titleField = nullptr;
	Ui::InputField *_linkField = nullptr;
	Ui::SlideWrap<Ui::FlatLabel> *_linkError = nullptr;
	Ui::FlatLabel *_status = nullptr;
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
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::stickerPackBoxMaxHeight);
	box->setCloseByOutsideClick(false);
	box->setCloseByEscape(false);

	auto title = object_ptr<Ui::InputField>(
		box,
		st::editStickerSetNameField,
		tr::lng_sticker_pack_name());
	_titleField = box->addRow(std::move(title));
	_titleField->setMaxLength(kTitleLimit);
	auto link = object_ptr<Ui::InputField>(
		box,
		st::editStickerSetNameField,
		tr::lng_sticker_pack_link());
	_linkField = box->addRow(std::move(link));
	_linkField->setMaxLength(kLinkLimit);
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

	auto board = object_ptr<DraftBoard>(
		box,
		[=](DraftTile *tile, int index) { tileAction(tile, index); });
	_board = box->addRow(std::move(board), st::stickerPackBoardMargins);
	auto footer = object_ptr<Ui::VerticalLayout>(box);
	auto status = object_ptr<Ui::FlatLabel>(
		footer.data(),
		rpl::single(QString()),
		st::boxDividerLabel);
	_status = footer->add(std::move(status), st::stickerPackStatusMargins);
	box->setPinnedToBottomContent(std::move(footer));
	_publish = box->addButton(tr::lng_sticker_pack_publish(), [=] {
		publish();
	});
	_cancel = box->addButton(tr::lng_cancel(), [=] { cancel(); });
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
	_publish->setDisabled(_busy
		|| !count
		|| _titleField->getLastText().trimmed().isEmpty());
	_board->setAcceptsStickers(!_busy && count < limit());
	if (!_busy) {
		_status->setText(count
			? tr::lng_stickers_count(tr::now, lt_count, count)
			: tr::lng_sticker_pack_empty(tr::now));
	}
}

void PackDraft::tileAction(not_null<DraftTile*> tile, int index) {
	if (_busy) {
		return;
	}
	if (index < 0) {
		if (_stickers.size() >= limit()) {
			return;
		}
		Api::OpenPrepareStickerFlow(
			_show,
			_type,
			crl::guard(this, [=](Api::PreparedSticker sticker) {
				_stickers.push_back(std::move(sticker));
				_board->add(_stickers.back());
				refreshDraft();
			}));
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(
		tile.get(),
		st::popupMenuWithIcons);
	const auto move = [=](int to) {
		std::swap(_stickers[index], _stickers[to]);
		_board->move(index, to);
	};
	if (index > 0) {
		menu->addAction(
			tr::lng_sticker_pack_move_earlier(tr::now),
			[=] { move(index - 1); });
	}
	if (index + 1 < _stickers.size()) {
		menu->addAction(
			tr::lng_sticker_pack_move_later(tr::now),
			[=] { move(index + 1); });
	}
	menu->addAction(
		tr::lng_box_remove(tr::now),
		[=] {
			_stickers.erase(begin(_stickers) + index);
			_board->remove(index);
			refreshDraft();
		},
		&st::menuIconDelete);
	menu->popup(tile->mapToGlobal(QPoint(0, tile->height())));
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
		_uploaded.clear();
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
	auto confirm = Ui::MakeConfirmBox({
		.text = tr::lng_sticker_pack_discard(),
		.confirmed = [=](Fn<void()> close) {
			close();
			if (draft) {
				draft->closeBox();
			}
		},
		.confirmText = tr::lng_story_discard_button(),
		.confirmStyle = &st::attentionBoxButton,
	});
	_show->showBox(std::move(confirm));
}

void PackDraft::setBusy(bool busy) {
	_busy = busy;
	_titleField->setEnabled(!busy);
	_linkField->setEnabled(!busy);
	_cancel->setDisabled(false);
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
		showLinkError(tr::lng_sticker_pack_invalid_link(tr::now));
		return;
	}
	_linkError->hide(anim::type::normal);
	setBusy(true);
	_status->setText(tr::lng_sticker_pack_preparing(tr::now));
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

void PackDraft::uploadNext() {
	const auto index = _uploaded.size();
	if (index == _stickers.size()) {
		createSet();
		return;
	}
	const auto &sticker = _stickers[index];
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
		_status->setText(text);
	};
	progress(0);
	_cancel->setDisabled(false);
	_upload->startDocument(
		[=](MTPInputDocument document) {
			const auto item = MTP_inputStickerSetItem(
				MTP_flags(0),
				document,
				MTP_string(_stickers[index].emoji),
				MTPMaskCoords(),
				MTPstring());
			_uploaded.push_back(item);
			uploadNext();
		},
		[=](QString error) { failed(std::move(error)); },
		progress);
}

void PackDraft::createSet() {
	_upload.reset();
	_cancel->setDisabled(true);
	_status->setText(tr::lng_sticker_pack_publishing(tr::now));
	using Flag = MTPstickers_CreateStickerSet::Flag;
	const auto flags = (_type == Data::StickersType::Emoji)
		? Flag::f_emojis
		: Flag(0);
	auto request = MTPstickers_CreateStickerSet(
		MTP_flags(flags),
		MTP_inputUserSelf(),
		MTP_string(_title),
		MTP_string(_shortName),
		MTPInputDocument(),
		MTP_vector<MTPInputStickerSetItem>(_uploaded),
		MTPstring());
	auto pending = _api.request(std::move(request));
	pending.done([=](const MTPmessages_StickerSet &result) {
		created(result);
	}).fail([=](const MTP::Error &error) {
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
	_uploaded.clear();
	setBusy(false);
	if (error == u"SHORT_NAME_OCCUPIED"_q
		|| error == u"PACK_SHORT_NAME_OCCUPIED"_q) {
		showLinkError(tr::lng_sticker_pack_taken(tr::now));
	} else if (error == u"SHORT_NAME_INVALID"_q
		|| error == u"PACK_SHORT_NAME_INVALID"_q) {
		showLinkError(tr::lng_sticker_pack_rejected_link(tr::now));
	} else {
		_status->setText(tr::lng_sticker_pack_publish_failed(tr::now));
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
