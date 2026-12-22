/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_sticker_packs.h"

#include "apiwrap.h"
#include "base/algorithm.h"
#include "base/unixtime.h"
#include "boxes/share_box.h"
#include "boxes/sticker_set_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/sticker_pack_undo.h"
#include "chat_helpers/stickers_list_widget.h"
#include "chat_helpers/stickers_lottie.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers_settings.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_animation.h"
#include "lottie/lottie_single_player.h"
#include "main/main_session.h"
#include "media/clip/media_clip_reader.h"
#include "settings/sections/settings_premium.h"
#include "settings/sections/settings_sticker_pack_selection.h"
#include "settings/sections/settings_sticker_pack_skeleton.h"
#include "settings/sections/settings_trending_sticker_pack_row.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/effects/round_checkbox.h"
#include "ui/image/image.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/wrap/vertical_layout_reorder.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"
#include "styles/style_dialogs_widget.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

namespace Settings {
namespace {

using Type = Data::StickersType;
using List = StickerPacksList;
using Flag = Data::StickersSetFlag;

struct Entry {
	uint64 id = 0;
	uint64 accessHash = 0;
	QString name;
	QString link;
	int count = 0;
	TimeId installDate = 0;
	DocumentData *cover = nullptr;
	Storage::Cache::Key thumbnailKey;
	DocumentId thumbnailId = 0;
	bool editable = false;
	bool installed = false;
	bool unread = false;

	friend bool operator==(const Entry &, const Entry &) = default;
};

QString PackLinkPath(not_null<Data::StickersSet*> set) {
	const auto prefix = (set->type() == Type::Emoji)
		? u"addemoji/"_q
		: u"addstickers/"_q;
	return prefix + set->shortName;
}

QString PackStatus(Type type, const Entry &entry) {
	if (!entry.link.isEmpty()) {
		return entry.link;
	}
	auto status = ((type == Type::Emoji)
		? tr::lng_custom_emoji_count
		: tr::lng_stickers_count)(tr::now, lt_count, entry.count);
	if (entry.installDate > 1) {
		const auto date = base::unixtime::parse(entry.installDate).date();
		status.append(u" \u00B7 "_q).append(langDayOfMonth(date));
	}
	return status;
}

class PackRow final : public Ui::SettingsButton {
public:
	PackRow(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Type type,
		const Entry &entry);

	void setAction(
		object_ptr<Ui::RpWidget> action,
		StickerPackSelection *selection = nullptr);
	void addEditButton(Fn<void()> edit);
	void bindSelection(not_null<StickerPackSelection*> selection);
	[[nodiscard]] Ui::AccessibilityState accessibilityState() const override;
	[[nodiscard]] QString accessibilityName() override;

protected:
	int resizeGetHeight(int width) override;
	void paintEvent(QPaintEvent *e) override;

private:
	[[nodiscard]] int availableWidth() const;
	void loadCover();
	void setPlayer(std::unique_ptr<Lottie::SinglePlayer> player);
	void readSetCover(not_null<Data::StickersSet*> set);

	const not_null<Window::SessionController*> _controller;
	const Type _type;
	const Entry _entry;
	const QString _status;
	Ui::Text::String _name;
	Ui::RpWidget *_action = nullptr;
	Ui::RoundButton *_edit = nullptr;
	std::unique_ptr<Ui::RoundCheckbox> _check;
	bool _selecting = false;
	std::shared_ptr<Ui::DynamicImage> _cover;
	QImage _setCover;
	std::unique_ptr<Lottie::SinglePlayer> _player;
	bool _requested = false;

};

class PackList final {
public:
	PackList(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		Type type,
		List list,
		StickerPackSelection *selection,
		Fn<void(not_null<Data::StickersSet*>)> choose);

	[[nodiscard]] rpl::producer<bool> hasPacks() const;

private:
	[[nodiscard]] Data::StickersSet *lookup(uint64 id) const;
	[[nodiscard]] Data::StickersSetsOrder order() const;
	[[nodiscard]] std::vector<Entry> entries() const;
	[[nodiscard]] bool reorderExistingRows(const std::vector<Entry> &data);
	void scheduleRefresh();
	void refresh();
	void refreshRecent();
	void confirmClearRecent();
	void updateFooter(int count);
	void loadArchived();
	void loadCreated();
	void setupArchiveAction(not_null<PackRow*> row, uint64 id);
	void setupSearch(not_null<Ui::VerticalLayout*> container);
	void loadTrending();
	void appendSets(
		Data::StickersSetsOrder &to,
		const QVector<MTPStickerSetCovered> &sets);
	void showPack(uint64 id, bool edit = false);
	void addPack(uint64 id);
	void installPack(not_null<Data::StickersSet*> set);
	void showMenu(
		not_null<Ui::RpWidget*> anchor,
		uint64 id,
		std::optional<QPoint> cursor = std::nullopt);
	void move(uint64 id, uint64 target);

	const not_null<Window::SessionController*> _controller;
	const not_null<Main::Session*> _session;
	const Type _type;
	const List _list;
	const Fn<void(not_null<Data::StickersSet*>)> _choose;
	StickerPackSelection * const _selection;
	Ui::VerticalLayout * const _recent;
	const not_null<Ui::VerticalLayout*> _rows;
	const not_null<Ui::VerticalLayout*> _footer;
	std::unique_ptr<Ui::VerticalLayoutReorder> _reorder;
	std::vector<Entry> _entries;
	std::optional<Entry> _recentEntry;
	MTP::Sender _api;
	const std::shared_ptr<base::flat_set<uint64>> _changing
		= std::make_shared<base::flat_set<uint64>>();
	Data::StickersSetsOrder _created;
	Data::StickersSetsOrder _newlyCreated;
	Data::StickersSetsOrder _archived;
	Data::StickersSetsOrder _olderFeatured;
	Data::StickersSetsOrder _searchResults;
	QString _query;
	QString _rowsQuery;
	base::Timer _searchDelay;
	int _featuredOffset = 0;
	uint64 _offset = 0;
	mtpRequestId _request = 0;
	Fn<void()> _revealPacks;
	bool _finished = false;
	bool _failed = false;
	bool _featuredEmojiLoading = false;
	bool _scheduled = false;
	bool _dragging = false;
	rpl::variable<bool> _hasPacks;
	rpl::lifetime _lifetime;

};

PackRow::PackRow(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	Type type,
	const Entry &entry)
: SettingsButton(parent, nullptr, st::settingsButton)
, _controller(controller)
, _type(type)
, _entry(entry)
, _status(PackStatus(type, entry))
, _name(st::stickersRowItem.nameStyle, entry.name) {
}

void PackRow::setAction(
		object_ptr<Ui::RpWidget> widget,
		StickerPackSelection *selection) {
	if (selection) {
		const auto wrap = Ui::CreateChild<Ui::FadeWrap<>>(
			this,
			std::move(widget));
		auto active = selection->activeValue();
		wrap->toggleOn(std::move(active) | rpl::map(std::logical_not<>()));
		_action = wrap;
	} else {
		_action = widget.release();
	}
	const auto action = _action;
	rpl::combine(sizeValue(), action->sizeValue()) | rpl::on_next([=] {
		action->moveToRight(
			st::settingsButtonNoIcon.padding.right(),
			(height() - action->height()) / 2);
	}, action->lifetime());
}

int PackRow::availableWidth() const {
	return width()
		- st::stickersRowItem.namePosition.x()
		- st::settingsButtonNoIcon.padding.right()
		- (_action ? _action->width() + st::stickersRemoveSkip : 0);
}

void PackRow::addEditButton(Fn<void()> edit) {
	_edit = Ui::CreateChild<Ui::RoundButton>(
		this,
		tr::lng_stickers_creator_badge(),
		st::stickersRowEdit);
	_edit->setFullRadius(true);
	_edit->setClickedCallback(std::move(edit));
	rpl::combine(widthValue(), _edit->widthValue()) | rpl::on_next([=] {
		const auto &st = st::stickersRowItem;
		const auto skip = st::stickersFeaturedUnreadSkip;
		const auto title = std::clamp(
			availableWidth() - _edit->width() - skip,
			0,
			_name.maxWidth());
		_edit->moveToLeft(
			st.namePosition.x() + title + skip,
			st.namePosition.y()
				+ (st.nameStyle.font->height - _edit->height()) / 2);
	}, _edit->lifetime());
}

void PackRow::bindSelection(not_null<StickerPackSelection*> selection) {
	using State = StickerPackSelection::RowState;
	selection->rowStateValue(_entry.id) | rpl::on_next([=](State state) {
		_selecting = (state != State::Normal);
		if (_edit) {
			_edit->setVisible(!_selecting);
		}
		if (!_selecting) {
			_check = nullptr;
		} else if (state == State::Checked && !_check) {
			_check = std::make_unique<Ui::RoundCheckbox>(
				st::sendBoxFileSelectCheck,
				[=] { update(); });
		}
		if (_check) {
			_check->setChecked(state == State::Checked);
		}
		accessibilityStateChanged({ .checkable = true, .checked = true });
		update();
	}, lifetime());
}

Ui::AccessibilityState PackRow::accessibilityState() const {
	auto result = SettingsButton::accessibilityState();
	result.checkable = _selecting;
	result.checked = _check && _check->checked();
	return result;
}

QString PackRow::accessibilityName() {
	return _entry.name + u", "_q + _status;
}

int PackRow::resizeGetHeight(int width) {
	return st::stickersRowItem.height;
}

QImage DecodeSetCover(StickerType type, const QByteArray &content) {
	if (type == StickerType::Webm) {
		auto info = Media::Clip::PrepareForSending({}, content);
		using Video = Ui::PreparedFileInformation::Video;
		return v::get<Video>(info.media).thumbnail;
	}
	return Lottie::ReadThumbnail(content);
}

void PackRow::setPlayer(std::unique_ptr<Lottie::SinglePlayer> player) {
	if (!player) {
		return;
	}
	_player = std::move(player);
	_player->updates() | rpl::on_next([=] { update(); }, lifetime());
	rpl::merge(
		_controller->uiShow()->pauseChanged(),
		PowerSaving::Changes()
	) | rpl::on_next([=] { update(); }, lifetime());
	update();
}

void PackRow::readSetCover(not_null<Data::StickersSet*> set) {
	const auto media = set->createThumbnailView();
	const auto type = set->thumbnailType();
	set->loadThumbnail();
	rpl::single(rpl::empty) | rpl::then(
		set->session().downloaderTaskFinished()
	) | rpl::filter([=] {
		return media->image() || !media->content().isEmpty();
	}) | rpl::take(1) | rpl::on_next([=] {
		if (const auto image = media->image()) {
			_setCover = image->original();
			update();
		} else if (type == StickerType::Tgs) {
			const auto size = Size(st::stickersRowItem.photoSize);
			auto player = ChatHelpers::LottieThumbnail(
				media.get(),
				nullptr,
				ChatHelpers::StickerLottieSize::SetsListThumbnail,
				size * style::DevicePixelRatio());
			setPlayer(std::move(player));
		} else {
			const auto weak = base::make_weak(this);
			const auto content = media->content();
			crl::async([=] {
				auto image = DecodeSetCover(type, content);
				crl::on_main(weak, [=, image = std::move(image)] {
					_setCover = image;
					update();
				});
			});
		}
	}, lifetime());
}

void PackRow::loadCover() {
	auto &session = _controller->session();
	auto &api = session.api();
	const auto &sets = session.data().stickers().sets();
	const auto i = sets.find(_entry.id);
	const auto hasThumbnail = i != sets.end() && i->second->hasThumbnail();
	if (hasThumbnail) {
		readSetCover(i->second.get());
	}
	const auto setDocument = [=](not_null<DocumentData*> document) {
		_cover = Ui::MakeDocumentThumbnailFit(
			document,
			Data::FileOriginStickerSet(_entry.id, _entry.accessHash));
		_cover->subscribeToUpdates([=] { update(); });
		update();
	};
	if (_entry.cover) {
		setDocument(_entry.cover);
	}
	if (_entry.thumbnailId && !hasThumbnail) {
		session.data().customEmojiManager().resolve(
			_entry.thumbnailId
		) | rpl::on_next([=](not_null<DocumentData*> document) {
			setDocument(document);
			if (!document->sticker()->isLottie()) {
				return;
			}
			const auto media = document->createMediaView();
			const auto origin = Data::FileOriginStickerSet(
				_entry.id,
				_entry.accessHash);
			media->automaticLoad(origin, nullptr);
			rpl::single(rpl::empty) | rpl::then(
				document->session().downloaderTaskFinished()
			) | rpl::filter([=] {
				return media->loaded();
			}) | rpl::take(1) | rpl::on_next([=] {
				auto player = ChatHelpers::LottieThumbnail(
					nullptr,
					media.get(),
					ChatHelpers::StickerLottieSize::SetsListThumbnail,
					Size(st::stickersRowItem.photoSize)
						* style::DevicePixelRatio());
				setPlayer(std::move(player));
			}, lifetime());
		}, lifetime());
	} else if (!_entry.cover && i != sets.end() && !hasThumbnail) {
		api.scheduleStickerSetRequest(_entry.id, _entry.accessHash);
		api.requestStickerSets();
	}
	if (_entry.unread) {
		api.readFeaturedSetDelayed(_entry.id);
	}
}

void PackRow::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto &st = st::stickersRowItem;
	const auto over = isOver() || isDown();
	paintBg(p, e->rect(), over);
	paintRipple(p, 0, 0);
	if (!_requested) {
		_requested = true;
		loadCover();
	}
	const auto rect = style::rtlrect(
		QRect(st.photoPosition, QSize(st.photoSize, st.photoSize)),
		width());
	const auto animated = _player && _player->ready();
	const auto image = animated
		? _player->frame()
		: !_setCover.isNull()
		? _setCover
		: _cover
		? _cover->image(st.photoSize)
		: QImage();
	if (!image.isNull()) {
		const auto size = image.size().scaled(
			rect.size(),
			Qt::KeepAspectRatio);
		auto target = QRect(QPoint(), size);
		target.moveCenter(rect::center(rect));
		auto hq = PainterHighQualityEnabler(p);
		p.drawImage(target, image);
		if (animated
			&& !PowerSaving::On(PowerSaving::kStickersPanel)
			&& !_controller->isGifPausedAtLeastFor(
				Window::GifPauseReason::Layer)) {
			_player->markFrameShown();
		}
	} else {
		((_type == Type::Emoji)
			? st::menuIconEmoji
			: st::menuIconStickers).paintInCenter(p, rect);
	}
	if (_check) {
		const auto size = st::sendBoxFileSelectCheck.size;
		const auto trailing = style::RightToLeft()
			? rect.x() - size / 4
			: rect.x() + rect.width() - 3 * size / 4;
		const auto bottom = rect.y() + rect.height() - 3 * size / 4;
		_check->paint(p, trailing, bottom, width());
	}
	const auto available = availableWidth();
	const auto editSkip = (_edit && !_selecting)
		? _edit->width() + st::stickersFeaturedUnreadSkip
		: 0;
	p.setPen(st.nameFg);
	_name.drawLeftElided(
		p,
		st.namePosition.x(),
		st.namePosition.y(),
		std::max(available - editSkip, 0),
		width());
	p.setPen(over ? st.statusFgOver : st.statusFg);
	p.setFont(st::contactsStatusFont);
	Ui::DrawTextLeft(
		p,
		st.statusPosition.x(),
		st.statusPosition.y(),
		width(),
		st::contactsStatusFont->elided(_status, std::max(available, 0)));
}

PackList::PackList(
	not_null<Ui::VerticalLayout*> container,
	not_null<Window::SessionController*> controller,
	Type type,
	List list,
	StickerPackSelection *selection,
	Fn<void(not_null<Data::StickersSet*>)> choose)
: _controller(controller)
, _session(&controller->session())
, _type(type)
, _list(list)
, _choose(std::move(choose))
, _selection(selection)
, _recent((list == List::Installed && type == Type::Stickers)
	? container->add(object_ptr<Ui::VerticalLayout>(container))
	: nullptr)
, _rows((list == List::Created
		|| list == List::Featured
		|| list == List::FeaturedEmoji
		|| (list == List::Archived && type == Type::Stickers))
	? AddPackRowsViewport(container)
	: container->add(object_ptr<Ui::VerticalLayout>(container)))
, _footer(container->add(object_ptr<Ui::VerticalLayout>(container)))
, _api(&_session->mtp()) {
	_session->data().stickers().updated(type) | rpl::on_next([=] {
		scheduleRefresh();
	}, _lifetime);
	if (_list == List::Featured) {
		setupSearch(container);
	} else if (_list == List::FeaturedEmoji) {
		_session->api().featuredEmojiLoadingValue(
		) | rpl::on_next([=](bool loading) {
			_featuredEmojiLoading = loading;
			scheduleRefresh();
		}, _lifetime);
	}
	if (_recent) {
		_session->data().stickers().recentUpdated(_type) | rpl::on_next([=] {
			scheduleRefresh();
		}, _lifetime);
	}
	if (_list == List::Created) {
		_session->data().stickers().setCreated(
		) | rpl::on_next([=](uint64 id) {
			const auto set = lookup(id);
			if (set && set->type() == _type) {
				_newlyCreated.push_front(id);
				scheduleRefresh();
			}
		}, _lifetime);
		loadCreated();
	} else if (_list == List::Archived) {
		loadArchived();
	} else if (_type == Type::Emoji) {
		_session->api().updateCustomEmoji();
	} else {
		_session->api().updateStickers();
	}
	refresh();
	if (_selection) {
		_selection->activeValue() | rpl::skip(1) | rpl::on_next(
			[=](bool active) {
				if (_reorder) {
					if (active) {
						_reorder->cancel();
					} else {
						_reorder->start();
					}
				}
			},
			_lifetime);
	}
}

rpl::producer<bool> PackList::hasPacks() const {
	return _hasPacks.value();
}

Data::StickersSet *PackList::lookup(uint64 id) const {
	const auto &sets = _session->data().stickers().sets();
	const auto i = sets.find(id);
	return (i != sets.end()) ? i->second.get() : nullptr;
}

Data::StickersSetsOrder PackList::order() const {
	const auto &stickers = _session->data().stickers();
	if (_list == List::Archived) {
		return _archived;
	} else if (_list == List::Created) {
		auto result = _newlyCreated;
		for (const auto id : ranges::views::reverse(_created)) {
			if (!_newlyCreated.contains(id)) {
				result.push_back(id);
			}
		}
		return result;
	} else if (_list == List::Installed) {
		return (_type == Type::Emoji)
			? stickers.emojiSetsOrder()
			: stickers.setsOrder();
	}
	if (_type == Type::Emoji) {
		return stickers.featuredEmojiSetsOrder();
	} else if (!_query.isEmpty()) {
		return _searchResults;
	}
	auto result = stickers.featuredSetsOrder();
	for (const auto id : _olderFeatured) {
		if (!result.contains(id)) {
			result.push_back(id);
		}
	}
	return result;
}

std::vector<Entry> PackList::entries() const {
	auto result = std::vector<Entry>();
	for (const auto id : order()) {
		const auto set = lookup(id);
		if (!set || set->type() != _type || (set->flags & Flag::Special)) {
			continue;
		}
		const auto featured = (_list == List::Featured)
			|| (_list == List::FeaturedEmoji);
		const auto archived = !!(set->flags & Flag::Archived);
		const auto installed = !archived && (set->flags & Flag::Installed);
		if ((_list == List::Created && !(set->flags & Flag::AmCreator))
			|| (_list == List::Archived && !archived && !installed)
			|| (_list == List::Installed && !installed)) {
			continue;
		}
		result.push_back({
			.id = id,
			.accessHash = set->accessHash,
			.name = set->title,
			.link = (_list == List::Created && !set->shortName.isEmpty())
				? _session->createInternalLink(PackLinkPath(set))
				: QString(),
			.count = set->count,
			.installDate = (_list == List::Installed) ? set->installDate : 0,
			.cover = featured
				? nullptr
				: set->lookupThumbnailDocument(),
			.thumbnailKey = featured
				? Storage::Cache::Key()
				: set->thumbnailLocation().file().cacheKey(),
			.thumbnailId = set->thumbnailDocumentId,
			.editable = (_list == List::Installed)
				&& (set->flags & Flag::AmCreator),
			.installed = (_list != List::Archived) && installed,
			.unread = featured && (set->flags & Flag::Unread),
		});
	}
	return result;
}

void PackList::scheduleRefresh() {
	if (_scheduled) {
		return;
	}
	_scheduled = true;
	Ui::PostponeCall(_rows.get(), [=] {
		_scheduled = false;
		refresh();
	});
}

bool PackList::reorderExistingRows(const std::vector<Entry> &data) {
	if (_list != List::Installed
		|| !std::is_permutation(
			begin(_entries),
			end(_entries),
			begin(data),
			end(data))) {
		return false;
	}
	if (_reorder) {
		_reorder->cancel();
	}
	const auto first = begin(_entries);
	const auto end = _entries.end();
	for (auto to = 0, size = int(data.size()); to != size; ++to) {
		if (_entries[to] == data[to]) {
			continue;
		}
		const auto i = std::find(first + to, end, data[to]);
		const auto from = int(i - first);
		_rows->reorderRows(from, to);
		base::reorder(_entries, from, to);
	}
	if (_reorder && (!_selection || !_selection->active())) {
		_reorder->start();
	}
	return true;
}

void PackList::refresh() {
	if (_dragging) {
		return;
	}
	auto data = entries();
	const auto count = int(data.size());
	refreshRecent();
	_hasPacks = (count > 0) || _recentEntry.has_value();
	if ((_entries != data || _rowsQuery != _query)
		&& !reorderExistingRows(data)) {
		_rowsQuery = _query;
		_reorder = nullptr;
		_rows->clear();
		_entries = std::move(data);
		for (const auto &entry : _entries) {
			const auto id = entry.id;
			if (_list == List::Featured || _list == List::FeaturedEmoji) {
				auto args = TrendingStickerPackRowArgs{
					.id = id,
					.title = entry.name,
					.query = _query,
					.count = entry.count,
					.emoji = (_type == Type::Emoji),
					.installed = entry.installed,
					.open = [=] { showPack(id); },
					.install = [=] { addPack(id); },
					.menu = [=](
							not_null<Ui::RpWidget*> anchor,
							std::optional<QPoint> cursor) {
						showMenu(anchor, id, cursor);
					},
				};
				_rows->add(
					CreateTrendingStickerPackRow(
						_rows,
						_controller,
						std::move(args)));
				continue;
			}
			auto widget = object_ptr<PackRow>(
				_rows,
				_controller,
				_type,
				entry);
			const auto row = widget.data();
			if (_list == List::Archived) {
				setupArchiveAction(row, id);
			} else if (_list == List::Created || entry.installed) {
				auto menu = object_ptr<Ui::IconButton>(
					row,
					st::stickerSetBoxMenu);
				menu->setAccessibleName(
					tr::lng_profile_action_short_more(tr::now));
				menu->setIsMenuButton(true);
				menu->setClickedCallback([=, anchor = menu.data()] {
					showMenu(anchor, id);
				});
				row->setAction(std::move(menu), _selection);
				if (entry.editable) {
					row->addEditButton([=] { showPack(id, true); });
				}
				if (_selection) {
					row->bindSelection(_selection);
				}
			} else {
				auto add = object_ptr<Ui::RoundButton>(
					row,
					tr::lng_stickers_featured_add(),
					st::stickersTrendingAdd);
				add->setFullRadius(true);
				add->setClickedCallback([=] { addPack(id); });
				row->setAction(std::move(add));
			}
			row->addClickHandler([=](Qt::MouseButton which) {
				if (_selection && _selection->active()) {
					if (which == Qt::LeftButton) {
						_selection->toggle(id);
					}
				} else if (which == Qt::RightButton) {
					showMenu(row, id, QCursor::pos());
				} else if (_choose) {
					if (const auto set = lookup(id)) {
						_choose(set);
					}
				} else if (!_dragging) {
					showPack(id);
				}
			});
			row->setAcceptBoth(true);
			_rows->add(std::move(widget));
		}
		if (_list == List::Installed && _entries.size() > 1) {
			_reorder = std::make_unique<Ui::VerticalLayoutReorder>(_rows);
			_reorder->updates() | rpl::on_next([=](
					Ui::VerticalLayoutReorder::Single update) {
				using State = Ui::VerticalLayoutReorder::State;
				if (update.state == State::Started) {
					_dragging = true;
				} else if (_dragging) {
					if (update.state == State::Applied) {
						const auto from = update.oldPosition;
						const auto to = update.newPosition;
						const auto id = _entries[from].id;
						const auto target = _entries[to].id;
						base::reorder(_entries, from, to);
						move(id, target);
					}
					Ui::PostponeCall(_rows.get(), [=] {
						_dragging = false;
						refresh();
					});
				}
			}, _rows->widgetAt(0)->lifetime());
			if (!_selection || !_selection->active()) {
				_reorder->start();
			}
		}
	}
	const auto searching = (_list == List::Featured)
		&& !_query.isEmpty()
		&& (_searchDelay.isActive() || _request);
	const auto loadingEmoji = _featuredEmojiLoading && !count;
	if ((searching || loadingEmoji) && !_revealPacks) {
		_revealPacks = ShowStickerPackSkeleton(
			_rows,
			loadingEmoji
				? PackPlaceholder::TrendingEmoji
				: PackPlaceholder::Search);
	}
	if (_revealPacks) {
		if (searching || loadingEmoji || _request) {
			_footer->clear();
			return;
		}
		base::take(_revealPacks)();
	}
	updateFooter(count);
}

void PackList::refreshRecent() {
	if (!_recent) {
		return;
	}
	constexpr auto kRecent = Data::Stickers::CloudRecentSetId;
	auto documents = base::flat_set<DocumentData*>();
	auto cover = (DocumentData*)nullptr;
	const auto add = [&](DocumentData *document) {
		documents.insert(document);
		if (!cover) {
			cover = document;
		}
	};
	const auto addSet = [&](uint64 id) {
		if (const auto set = lookup(id)) {
			for (const auto document : set->stickers) {
				add(document);
			}
		}
	};
	addSet(kRecent);
	for (const auto &recent : _session->data().stickers().getRecentPack()) {
		add(recent.first);
	}
	addSet(Data::Stickers::CustomSetId);

	auto entry = std::optional<Entry>();
	if (cover) {
		entry = Entry{
			.id = kRecent,
			.name = tr::lng_recent_stickers(tr::now),
			.count = int(documents.size()),
			.cover = cover,
		};
	}
	if (_recentEntry == entry) {
		return;
	}
	_recent->clear();
	_recentEntry = std::move(entry);
	if (!_recentEntry) {
		return;
	}
	const auto row = _recent->add(
		object_ptr<PackRow>(_recent, _controller, _type, *_recentEntry));
	auto clear = object_ptr<Ui::IconButton>(row, st::stickersRemove);
	clear->setAccessibleName(tr::lng_settings_clear_recent_stickers(tr::now));
	clear->setClickedCallback([=] { confirmClearRecent(); });
	row->setAction(std::move(clear), _selection);
}

void PackList::confirmClearRecent() {
	const auto session = _session;
	const auto show = _controller->uiShow();
	auto box = Ui::MakeConfirmBox({
		.text = tr::lng_settings_clear_recent_stickers_sure(),
		.confirmed = [=] {
			session->api().clearRecentStickers(false, [=] {
				show->showToast(Lang::Hard::ServerError());
			});
		},
		.confirmText = tr::lng_settings_clear_recent_stickers(),
		.confirmStyle = &st::attentionBoxButton,
	});
	_controller->show(std::move(box));
}

void PackList::updateFooter(int count) {
	_footer->clear();
	const auto archived = (_list == List::Archived);
	const auto created = (_list == List::Created);
	if (_request || _searchDelay.isActive()) {
		Ui::AddDividerText(_footer, tr::lng_contacts_loading());
	} else if (((archived || created) && !_finished)
		|| (_list == List::Featured
			&& (_failed || (_query.isEmpty() && !_finished)))) {
		const auto button = _footer->add(
			object_ptr<Ui::SettingsButton>(
				_footer,
				_failed
					? tr::lng_bot_download_retry()
					: tr::lng_stories_show_more(),
				st::settingsButtonActive));
		button->setClickedCallback([=] {
			if (created) {
				loadCreated();
			} else if (archived) {
				loadArchived();
			} else {
				loadTrending();
			}
		});
	} else if (!count && _list != List::Installed) {
		Ui::AddDividerText(
			_footer,
			_query.isEmpty()
				? tr::lng_settings_sticker_packs_empty()
				: tr::lng_search_messages_none());
	}
}

void PackList::setupSearch(not_null<Ui::VerticalLayout*> container) {
	const auto field = container->insert(
		0,
		object_ptr<Ui::InputField>(
			container,
			st::dialogsFilter,
			tr::lng_dlg_filter()),
		st::settingsStickerPackSearchMargins);
	const auto buttonWidth = st::dialogsCancelSearch.width;
	const auto margins = st::dialogsFilter.textMargins;
	field->setAdditionalMargins({
		buttonWidth - margins.left(),
		0,
		buttonWidth - margins.right(),
		0,
	});
	const auto icon = Ui::CreateChild<Ui::RpWidget>(field);
	icon->setAttribute(Qt::WA_TransparentForMouseEvents);
	icon->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(icon);
		st::dialogsSearchForNarrowFilters.icon.paintInCenter(p, icon->rect());
	}, icon->lifetime());

	const auto clear = Ui::CreateChild<Ui::CrossButton>(
		field,
		st::dialogsCancelSearch);
	clear->setAccessibleName(tr::lng_sr_clear_search(tr::now));
	clear->hide(anim::type::instant);
	clear->setClickedCallback([=] {
		field->setText(QString());
		field->setFocus();
	});
	field->sizeValue() | rpl::on_next([=](QSize size) {
		icon->resize(clear->width(), size.height());
		icon->moveToLeft(0, 0);
		clear->moveToRight(0, (size.height() - clear->height()) / 2);
	}, field->lifetime());

	_searchDelay.setCallback([=] { loadTrending(); });
	field->changes() | rpl::on_next([=] {
		const auto text = field->getLastText();
		clear->toggle(!text.isEmpty(), anim::type::normal);
		const auto query = text.trimmed();
		if (_query == query) {
			return;
		}
		_query = query;
		_searchResults.clear();
		_api.request(base::take(_request)).cancel();
		_searchDelay.cancel();
		_failed = false;
		if (!_query.isEmpty()) {
			_searchDelay.callOnce(300);
		}
		scheduleRefresh();
	}, _lifetime);
}

void PackList::appendSets(
		Data::StickersSetsOrder &to,
		const QVector<MTPStickerSetCovered> &sets) {
	auto &stickers = _session->data().stickers();
	for (const auto &covered : sets) {
		const auto set = stickers.feedSet(covered);
		if (!to.contains(set->id)) {
			to.push_back(set->id);
		}
	}
}

void PackList::loadTrending() {
	if (_request) {
		return;
	}
	const auto failed = [=] {
		_request = 0;
		_failed = true;
		scheduleRefresh();
	};
	_failed = false;
	if (_query.isEmpty()) {
		constexpr auto kPage = 40;
		_request = _api.request(
			MTPmessages_GetOldFeaturedStickers(
				MTP_int(_featuredOffset),
				MTP_int(kPage),
				MTP_long(0)
			)).done([=](const MTPmessages_FeaturedStickers &result) {
			_request = 0;
			_finished = true;
			if (result.type() == mtpc_messages_featuredStickers) {
				const auto &data = result.c_messages_featuredStickers();
				const auto &sets = data.vsets().v;
				appendSets(_olderFeatured, sets);
				_featuredOffset += sets.size();
				_finished = (sets.size() < kPage);
			}
			scheduleRefresh();
		}).fail(failed).send();
	} else {
		_request = _api.request(
			MTPmessages_SearchStickerSets(
				MTP_flags(0),
				MTP_string(_query),
				MTP_long(0)
			)).done([=](const MTPmessages_FoundStickerSets &result) {
			_request = 0;
			if (result.type() == mtpc_messages_foundStickerSets) {
				appendSets(
					_searchResults,
					result.c_messages_foundStickerSets().vsets().v);
			}
			scheduleRefresh();
		}).fail(failed).send();
	}
	scheduleRefresh();
}

void PackList::loadCreated() {
	if (_request || _finished) {
		return;
	}
	if (_created.empty()) {
		_revealPacks = ShowStickerPackSkeleton(
			_rows,
			PackPlaceholder::Created);
	}
	_failed = false;
	_request = _api.request(
		MTPmessages_GetMyStickers(
			MTP_long(_offset),
			MTP_int(30)
		)).done([=](const MTPmessages_MyStickers &result) {
		_request = 0;
		const auto size = _created.size();
		appendSets(_created, result.data().vsets().v);
		_finished = (_created.size() == size)
			|| (_created.size() >= result.data().vcount().v);
		if (!_finished) {
			_offset = _created.back();
		}
		scheduleRefresh();
	}).fail([=] {
		_request = 0;
		_failed = true;
		scheduleRefresh();
	}).send();
	scheduleRefresh();
}

void PackList::loadArchived() {
	if (_request || _finished) {
		return;
	}
	if (_archived.empty() && _type == Type::Stickers) {
		_revealPacks = ShowStickerPackSkeleton(
			_rows,
			PackPlaceholder::Archived);
	}
	using RequestFlag = MTPmessages_GetArchivedStickers::Flag;
	const auto flags = (_type == Type::Emoji)
		? RequestFlag::f_emojis
		: RequestFlag(0);
	constexpr auto kPage = 30;
	_failed = false;
	_request = _api.request(
		MTPmessages_GetArchivedStickers(
			MTP_flags(flags),
			MTP_long(_offset),
			MTP_int(kPage)
		)).done([=](const MTPmessages_ArchivedStickers &result) {
		_request = 0;
		const auto &sets = result.data().vsets().v;
		const auto count = result.data().vcount().v;
		auto &stickers = _session->data().stickers();
		const auto previous = _offset;
		for (const auto &item : sets) {
			const auto set = stickers.feedSet(item);
			_offset = set->id;
			if (!_archived.contains(set->id)) {
				_archived.push_back(set->id);
			}
		}
		stickers.setArchivedCount(_type, count);
		const auto archived = ranges::count_if(_archived, [=](uint64 id) {
			const auto set = lookup(id);
			return set && (set->flags & Flag::Archived);
		});
		_finished = sets.empty()
			|| (_offset == previous)
			|| (archived >= count);
		scheduleRefresh();
	}).fail([=] {
		_request = 0;
		_failed = true;
		scheduleRefresh();
	}).send();
	scheduleRefresh();
}

void PackList::setupArchiveAction(not_null<PackRow*> row, uint64 id) {
	auto wrapper = object_ptr<Ui::RpWidget>(row);
	const auto action = wrapper.data();
	const auto add = Ui::CreateChild<Ui::RoundButton>(
		action,
		tr::lng_stickers_featured_add(),
		st::stickersTrendingAdd);
	add->setFullRadius(true);
	add->setClickedCallback([=] { addPack(id); });
	const auto remove = Ui::CreateChild<Ui::RoundButton>(
		action,
		tr::lng_box_remove(),
		st::stickersTrendingInstalled);
	remove->setFullRadius(true);
	remove->setClickedCallback([=] {
		ChatHelpers::RemoveStickerPacksWithUndo(_session, { id }, true);
	});

	auto installed = rpl::single() | rpl::then(
		_session->data().stickers().updated(_type)
	) | rpl::map([=] {
		const auto set = lookup(id);
		return set
			&& (set->flags & Flag::Installed)
			&& !(set->flags & Flag::Archived);
	}) | rpl::distinct_until_changed();
	rpl::combine(
		std::move(installed),
		add->sizeValue(),
		remove->sizeValue()
	) | rpl::on_next([=](bool installed, QSize addSize, QSize removeSize) {
		add->setVisible(!installed);
		remove->setVisible(installed);
		action->resize(installed ? removeSize : addSize);
	}, action->lifetime());
	row->setAction(std::move(wrapper));
}

void PackList::showPack(uint64 id, bool edit) {
	if (const auto set = lookup(id)) {
		_controller->show(
			Box<StickerSetBox>(_controller->uiShow(), set, edit));
	}
}

void PackList::addPack(uint64 id) {
	if (_session->data().stickers().undoRemoval(id)) {
		return;
	}
	const auto set = lookup(id);
	if (!set) {
		return;
	}
	if (_type == Type::Emoji
		&& !_session->premium()
		&& _session->premiumPossible()) {
		if (set->stickers.empty()) {
			showPack(id);
			return;
		} else if (set->stickers.front()->isPremiumEmoji()) {
			ShowPremium(_controller, u"animated_emoji"_q);
			return;
		}
	}
	installPack(set);
}

void PackList::installPack(not_null<Data::StickersSet*> set) {
	const auto id = set->id;
	const auto pending = _changing;
	if (!pending->emplace(id).second) {
		return;
	}
	const auto session = _session;
	const auto show = _controller->uiShow();
	const auto hash = set->accessHash;
	session->api().request(
		MTPmessages_InstallStickerSet(
			set->mtpInput(),
			MTP_boolFalse()
		)).done([=](const MTPmessages_StickerSetInstallResult &result) {
		pending->remove(id);
		auto &stickers = session->data().stickers();
		stickers.installLocally(id);
		const auto i = stickers.sets().find(id);
		if (i == stickers.sets().end() || i->second->stickers.empty()) {
			session->api().scheduleStickerSetRequest(id, hash);
			session->api().requestStickerSets();
		}
		using Archive = MTPDmessages_stickerSetInstallResultArchive;
		result.match([&](const Archive &d) {
			stickers.applyArchivedResult(d);
		}, [](const MTPDmessages_stickerSetInstallResultSuccess &) {
		});
	}).fail([=] {
		pending->remove(id);
		show->showToast(Lang::Hard::ServerError());
	}).send();
}

void PackList::showMenu(
		not_null<Ui::RpWidget*> anchor,
		uint64 id,
		std::optional<QPoint> cursor) {
	const auto set = lookup(id);
	if (!set) {
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(
		anchor,
		st::popupMenuWithIcons);
	if (_list == List::Created) {
		menu->addAction(
			tr::lng_stickers_context_edit_name(tr::now),
			[show = _controller->uiShow(), input = set->identifier()] {
				ShowRenameStickerSet(show, input);
			},
			&st::menuIconEdit);
	}
	if (!set->shortName.isEmpty()) {
		const auto link = _session->createInternalLinkFull(PackLinkPath(set));
		menu->addAction(
			tr::lng_context_copy_link(tr::now),
			[=] {
				TextUtilities::SetClipboardText({ link });
				_controller->showToast(tr::lng_stickers_copied(tr::now));
			},
			&st::menuIconCopy);
		menu->addAction(
			tr::lng_chat_link_share(tr::now),
			[=] { FastShareLink(_controller, link); },
			&st::menuIconShare);
	}
	if ((set->flags & Flag::Installed) && !(set->flags & Flag::Archived)) {
		if (_list == List::Installed) {
			if (_selection) {
				menu->addAction(
					tr::lng_context_select_msg(tr::now),
					[=] { _selection->toggle(id); },
					&st::menuIconSelect);
			}
			const auto i = ranges::find(_entries, id, &Entry::id);
			if (i != _entries.end() && i != begin(_entries)) {
				const auto target = (i - 1)->id;
				menu->addAction(
					tr::lng_link_move_up(tr::now),
					[=] { move(id, target); },
					&st::menuIconReorder);
			}

		}
		menu->addAction(
			tr::lng_archived_add(tr::now),
			[=] {
				ChatHelpers::RemoveStickerPacksWithUndo(
					_session,
					{ id },
					true);
			},
			&st::menuIconArchive);
		if (!(set->flags & Flag::Official)) {
			menu->addAction(
				tr::lng_box_remove(tr::now),
				[=] {
					auto box = ChatHelpers::MakeConfirmRemoveSetBox(
						_session,
						st::boxLabel,
						id);
					if (box) {
						_controller->show(std::move(box));
					}
				},
				&st::menuIconRemove);
		}
	}
	if (menu->empty()) {
		delete menu;
	} else if (cursor) {
		menu->popup(*cursor);
	} else {
		const auto extend = Ui::BoxShadow::ExtendFor(menu->st().shadow);
		const auto corner = QPoint(
			anchor->width() + extend.right(),
			anchor->height());
		using Origin = Ui::PanelAnimation::Origin;
		menu->setForcedOrigin(style::RightToLeft()
			? Origin::TopLeft
			: Origin::TopRight);
		const auto position = Ui::PopupMenu::ConstrainToParentScreen(
			menu,
			anchor->mapToGlobal(corner));
		menu->popup(position);
	}
}

void PackList::move(uint64 id, uint64 target) {
	auto order = this->order();
	const auto from = order.indexOf(id);
	const auto to = order.indexOf(target);
	if (from < 0 || to < 0 || from == to) {
		return;
	}
	order.move(from, to);
	if (_type == Type::Stickers && Data::DynamicPackOrder()) {
		Data::SetDynamicPackOrder(false);
		_controller->showToast(
			tr::lng_settings_dynamic_pack_order_off(tr::now));
	}
	_session->api().saveStickerSets(order, {}, _type);
}

}

rpl::producer<bool> AddStickerPacks(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		Data::StickersType type,
		StickerPacksList list,
		StickerPackSelection *selection,
		Fn<void(not_null<Data::StickersSet*>)> choose) {
	const auto host = container->add(
		object_ptr<Ui::VerticalLayout>(container));
	return host->lifetime().make_state<PackList>(
		host,
		controller,
		type,
		list,
		selection,
		std::move(choose))->hasPacks();
}

} // namespace Settings
