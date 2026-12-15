/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/gift_market_filter_box.h"

#include "api/api_premium.h"
#include "base/timer.h"
#include "base/unique_qptr.h"
#include "boxes/star_gift_preview_box.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "history/history_item_helpers.h"
#include "info/channel_statistics/earn/earn_icons.h"
#include "info/profile/info_profile_icon.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "ui/controls/ton_common.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/new_badges.h"
#include "ui/painter.h"

#include "styles/style_credits.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

namespace Ui {
namespace {

constexpr auto kFloorsBatchLimit = 100;
constexpr auto kFloorsDelay = crl::time(300);

enum class PriceOrder {
	Default,
	Descending,
	Ascending,
};

struct Entry {
	GiftMarketFilterRow row;
	base::unique_qptr<SettingsButton> button;
	not_null<CheckView*> check;
	FlatLabel *price = nullptr;
};

class StickerStill final : public DynamicImage {
public:
	StickerStill(not_null<DocumentData*> document, int size);

	std::shared_ptr<DynamicImage> clone() override;

	QImage image(int size) override;
	void subscribeToUpdates(Fn<void()> callback) override;

private:
	[[nodiscard]] bool prepare();

	const not_null<DocumentData*> _document;
	const int _size = 0;
	std::shared_ptr<Data::DocumentMedia> _media;
	QImage _image;
	rpl::lifetime _subscription;

};

[[nodiscard]] QImage PrepareStill(const QImage &source, int size) {
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	if (!source.isNull()) {
		auto scaled = source.scaled(
			result.size(),
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
		scaled.setDevicePixelRatio(ratio);
		const auto skip = QSizeF(result.size() - scaled.size()) / 2.;
		auto p = QPainter(&result);
		p.drawImage(
			QPointF(skip.width(), skip.height()) / ratio,
			scaled);
	}
	return result;
}

StickerStill::StickerStill(not_null<DocumentData*> document, int size)
: _document(document)
, _size(size) {
}

std::shared_ptr<DynamicImage> StickerStill::clone() {
	return std::make_shared<StickerStill>(_document, _size);
}

QImage StickerStill::image(int size) {
	return _image.isNull() ? PrepareStill(QImage(), size) : _image;
}

void StickerStill::subscribeToUpdates(Fn<void()> callback) {
	_subscription.destroy();
	if (!callback || !_image.isNull()) {
		_media = nullptr;
		return;
	}
	_media = _document->createMediaView();
	_media->goodThumbnailWanted();
	if (!prepare()) {
		_subscription = _document->session().downloaderTaskFinished(
		) | rpl::filter([=] {
			return prepare();
		}) | rpl::take(1) | rpl::on_next(callback);
	}
}

bool StickerStill::prepare() {
	const auto sticker = _media->getStickerLarge();
	const auto still = sticker ? sticker : _media->goodThumbnail();
	if (!still) {
		return false;
	}
	_image = PrepareStill(still->original(), _size);
	_media = nullptr;
	return true;
}

[[nodiscard]] bool Matches(const Entry &entry, const QString &query) {
	return entry.row.name.contains(query, Qt::CaseInsensitive);
}

[[nodiscard]] TextWithEntities PriceOrderText(
		const QString &text,
		PriceOrder order) {
	return tr::marked(text).append((order == PriceOrder::Descending)
		? st::giftMarketArrowDown
		: (order == PriceOrder::Ascending)
		? st::giftMarketArrowUp
		: st::giftMarketArrows);
}

[[nodiscard]] bool KnownPrice(CreditsAmount price) {
	return (price.value() > 0.);
}

void SortByPrice(
		std::vector<not_null<Entry*>> &list,
		PriceOrder order,
		not_null<Main::Session*> session) {
	if (order == PriceOrder::Default) {
		return;
	}
	const auto &config = session->appConfig();
	const auto tonRate = config.currencySellRate();
	const auto starsRate = config.starsSellRate() / 100.;
	const auto key = [&](CreditsAmount price) {
		const auto rate = price.ton() ? tonRate : starsRate;
		return std::make_tuple(price.value() * rate, price.ton(), price);
	};
	const auto descending = (order == PriceOrder::Descending);
	ranges::stable_sort(list, [&](not_null<Entry*> a, not_null<Entry*> b) {
		const auto x = a->row.price;
		const auto y = b->row.price;
		if (!KnownPrice(x) || !KnownPrice(y)) {
			return KnownPrice(x) && !KnownPrice(y);
		}
		return descending ? (key(y) < key(x)) : (key(x) < key(y));
	});
}

[[nodiscard]] Text::MarkedContext RowsContext(
		not_null<Main::Session*> session,
		Fn<void()> repaint) {
	auto result = Core::TextContext({
		.session = session,
		.repaint = std::move(repaint),
		.customEmojiLoopLimit = -1,
	});
	result.customEmojiFactory = [=, firstFrame = result.customEmojiFactory](
			QStringView data,
			const Text::MarkedContext &context)
	-> std::unique_ptr<Text::CustomEmoji> {
		const auto id = Data::ParseCustomEmojiData(data);
		const auto document = id
			? session->data().document(id).get()
			: nullptr;
		if (!document || document->emojiUsesTextColor()) {
			return firstFrame(data, context);
		}
		const auto size = Emoji::GetCustomSizeNormal();
		auto image = document->hasThumbnail()
			? MakeDocumentThumbnailFit(
				document,
				document->stickerSetOrigin())
			: std::make_shared<StickerStill>(document, size);
		return std::make_unique<CustomEmoji::DynamicImageEmoji>(
			data.toString(),
			std::move(image),
			context.repaint,
			QMargins(),
			size);
	};
	return result;
}

[[nodiscard]] not_null<CheckView*> AddButtonCheck(
		not_null<SettingsButton*> button,
		bool checked) {
	const auto widget = CreateChild<RpWidget>(button.get());
	widget->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto check = widget->lifetime().make_state<CheckView>(
		st::defaultCheck,
		checked,
		[=] { widget->update(); });
	const auto size = check->getSize();
	widget->resize(size);
	widget->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(widget);
		check->paint(p, 0, 0, size.width());
	}, widget->lifetime());
	button->heightValue() | rpl::on_next([=](int height) {
		widget->moveToLeft(
			button->st().iconLeft,
			(height - size.height()) / 2);
	}, widget->lifetime());
	return check;
}

void SetPriceText(not_null<FlatLabel*> label, CreditsAmount price) {
	auto helper = Text::CustomEmojiHelper();
	auto text = tr::marked();
	auto name = QString();
	if (KnownPrice(price)) {
		const auto nanos = price.whole() * kNanosInOne + price.nano();
		text = helper.paletteDependent(price.ton()
			? Earn::IconCurrencyEmoji()
			: Earn::IconCreditsEmoji());
		text.append(' ').append(price.ton()
			? FormatTonAmount(nanos).full
			: Lang::FormatCountDecimal(price.whole()));
		name = price.ton()
			? PrepareGramAmountText(nanos)
			: tr::lng_gift_stars_title(
				tr::now,
				lt_count_decimal,
				price.whole());
	}
	label->setMarkedText(text, helper.context());
	label->setAccessibleName(name);
	label->resizeToWidth(label->textMaxWidth());
}

[[nodiscard]] not_null<FlatLabel*> CreatePriceLabel(
		not_null<RpWidget*> parent,
		CreditsAmount price) {
	const auto result = CreateChild<FlatLabel>(
		parent.get(),
		st::giftMarketFilterPrice);
	result->setAttribute(Qt::WA_TransparentForMouseEvents);
	SetPriceText(result, price);
	return result;
}

[[nodiscard]] not_null<RpWidget*> CreateRarityBadge(
		not_null<RpWidget*> parent,
		int rarity) {
	const auto &st = st::defaultTableSmallButton;
	const auto &label = st::defaultTableValue;
	const auto attribute = Data::UniqueGiftAttribute{ .rarityValue = rarity };
	const auto type = attribute.rarityType();
	const auto special = (type != Data::UniqueGiftRarity::Default);
	const auto colors = special
		? Data::UniqueGiftRarityBadgeColors(type)
		: Data::UniqueGiftRarityColors{ st.textBg->c, st.textFg->c };
	const auto skip = -st.width / 2;
	const auto badge = CreateChild<PaddingWrap<FlatLabel>>(
		parent.get(),
		object_ptr<FlatLabel>(
			parent,
			Data::UniqueGiftAttributeText(attribute),
			label),
		QMargins(
			skip,
			st.textTop,
			skip,
			st.height - st.textTop - label.style.font->height));
	badge->entity()->setTextColorOverride(colors.fg);
	badge->setAttribute(Qt::WA_TransparentForMouseEvents);
	badge->paintRequest() | rpl::on_next([=, &st] {
		auto p = QPainter(badge);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(colors.bg);
		p.drawRoundedRect(badge->rect(), st.radius, st.radius);
	}, badge->lifetime());
	return badge;
}

[[nodiscard]] Text::ImageEmoji BackdropSwatch(QColor center, QColor edge) {
	const auto size = st::giftBoxResaleColorSize;
	const auto ratio = style::DevicePixelRatio();
	auto image = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		PaintGiftBackdrop(
			p,
			QRect(0, 0, size, size),
			st::roundRadiusSmall,
			center,
			edge);
	}
	const auto slot = Emoji::GetCustomSizeNormal();
	const auto skip = (slot - size) / 2;
	return {
		.image = std::move(image),
		.margin = QMargins(skip, skip, slot - size - skip, 0),
		.textColor = false,
	};
}

[[nodiscard]] uint64 VisibleWithoutFloor(
		const std::vector<Entry> &entries,
		const base::flat_map<uint64, CreditsAmount> &floors,
		VisibleRange visible) {
	auto result = (const Entry*)nullptr;
	for (const auto &entry : entries) {
		const auto button = entry.button.get();
		const auto top = button->y();
		if (button->isHidden()
			|| top >= visible.bottom
			|| top + button->height() <= visible.top
			|| floors.contains(entry.row.id)
			|| (result && result->button->y() < top)) {
			continue;
		}
		result = &entry;
	}
	return result ? result->row.id : 0;
}

[[nodiscard]] Entry CreateEntry(
		not_null<RpWidget*> parent,
		const GiftMarketFilterRow &row,
		const Text::MarkedContext &context,
		bool checked,
		bool withPrice) {
	const auto &st = st::giftMarketFilterRow;
	auto helper = Text::CustomEmojiHelper(context);
	auto text = row.centerColor.isValid()
		? helper.image(BackdropSwatch(row.centerColor, row.edgeColor))
		: row.icon;
	text.append(' ').append(row.name);
	auto button = base::make_unique_q<SettingsButton>(
		parent.get(),
		rpl::single(std::move(text)),
		st,
		helper.context());
	const auto raw = button.get();
	const auto check = AddButtonCheck(raw, checked);
	const auto price = withPrice
		? CreatePriceLabel(raw, row.price).get()
		: nullptr;
	auto badge = (RpWidget*)nullptr;
	auto badgeTop = st.padding.top() + st.style.font->ascent;
	if (row.isNew) {
		badge = NewBadge::CreateNewBadge(
			raw,
			tr::lng_premium_summary_new_badge()).get();
		badgeTop -= st::settingsPremiumNewBadge.style.font->ascent
			+ st::settingsPremiumNewBadgePadding.top();
	} else if (row.rarity) {
		badge = CreateRarityBadge(raw, row.rarity).get();
		badgeTop -= st::defaultTableSmallButton.style.font->ascent;
	}
	rpl::combine(
		raw->widthValue(),
		price ? price->widthValue() : rpl::single(0),
		badge ? badge->widthValue() : rpl::single(0)
	) | rpl::on_next([=, &st](int width, int priceWidth, int badgeWidth) {
		const auto space = st.style.font->spacew;
		auto padding = st.padding;
		if (priceWidth > 0) {
			price->moveToRight(
				st::settingsButtonRightSkip,
				st.padding.top(),
				width);
			padding.setRight(padding.right()
				+ st::settingsButtonRightSkip
				+ priceWidth);
		}
		if (badge) {
			padding.setRight(padding.right() + space + badgeWidth);
		}
		raw->setPaddingOverride(padding);
		if (badge) {
			const auto available = width - padding.left() - padding.right();
			const auto left = padding.left()
				+ std::min(raw->fullTextWidth(), available)
				+ space;
			badge->moveToLeft(left, badgeTop, width);
		}
	}, raw->lifetime());
	return {
		.row = row,
		.button = std::move(button),
		.check = check,
		.price = price,
	};
}

[[nodiscard]] not_null<SettingsButton*> CreateCraftedButton(
		not_null<RpWidget*> parent,
		rpl::producer<int> count) {
	const auto &st = st::giftMarketFilterRow;
	const auto &icon = st::menuIconCraft;
	const auto &details = st::defaultSubTextLabel;
	const auto result = CreateChild<SettingsButton>(
		parent,
		tr::lng_gift_market_select_crafted(),
		st);
	const auto slot = Emoji::GetCustomSizeNormal();
	auto padding = st.padding;
	padding.setLeft(padding.left() + slot + st.style.font->spacew);
	padding.setBottom(padding.bottom() + details.style.font->height);
	result->setPaddingOverride(padding);
	const auto floating = CreateChild<Info::Profile::FloatingIcon>(
		result,
		icon,
		QPoint());
	result->heightValue() | rpl::on_next([=, &st, &icon](int height) {
		floating->moveToLeft(
			st.padding.left() + (slot - icon.width()) / 2,
			(height - icon.height()) / 2);
	}, floating->lifetime());
	const auto label = CreateChild<FlatLabel>(result, details);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	rpl::combine(
		result->sizeValue(),
		tr::lng_gift_market_crafted_count(
			lt_count,
			std::move(count) | tr::to_count())
	) | rpl::on_next([=, &st, &details](QSize size, const QString &text) {
		const auto available = std::max(
			size.width() - padding.left() - padding.right(),
			0);
		label->setText(details.style.font->elided(text, available));
		label->moveToLeft(
			padding.left(),
			st.padding.top() + st.height,
			size.width());
	}, label->lifetime());
	return result;
}

} // namespace

void GiftMarketFilterBox(
		not_null<GenericBox*> box,
		GiftMarketFilterArgs &&args) {
	struct State {
		std::vector<Entry> entries;
		std::vector<uint64> draft;
		std::vector<uint64> shown;
		std::vector<uint64> shownCrafted;
		rpl::variable<int> craftedCount = 0;
		QString query;
		rpl::variable<PriceOrder> order;
		base::flat_map<uint64, CreditsAmount> floors;
		VisibleRange visible;
		rpl::lifetime floorsRequest;
		base::Timer floorsTimer;
		bool floorsSingles = false;
	};
	const auto state = box->lifetime().make_state<State>();
	const auto session = args.session;
	const auto limit = args.limit;
	const auto limitError = args.limitError;
	const auto sortByPrice = args.sortByPrice;
	const auto floorsGiftId = args.floorsGiftId;
	const auto apply = std::move(args.apply);
	state->draft = std::move(args.chosen);
	if (int(state->draft.size()) > limit) {
		state->draft.resize(std::max(limit, 0));
	}

	box->setStyle(st::giftBox);
	box->setWidth(st::boxWideWidth);
	box->setMinHeight(st::boxMaxListHeight);
	box->setMaxHeight(st::boxMaxListHeight);
	box->setTitle(std::move(args.title));

	auto owned = object_ptr<RoundButton>(
		box,
		tr::lng_gift_market_filter_reset(),
		st::giftMarketFilterReset);
	const auto reset = owned.data();
	box->addTopButton(std::move(owned));

	const auto top = box->setPinnedToTopContent(
		object_ptr<VerticalLayout>(box));
	const auto field = top->add(
		object_ptr<InputField>(
			top,
			st::dialogsFilter,
			std::move(args.placeholder)),
		st::giftMarketFilterSearchMargins);
	field->setAdditionalMargins({
		(st::giftMarketFilterSearchFieldLeft
			- st::dialogsFilter.textMargins.left()),
		0,
		0,
		0,
	});
	const auto icon = CreateChild<RpWidget>(field);
	icon->setAttribute(Qt::WA_TransparentForMouseEvents);
	icon->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(icon);
		const auto &search = st::giftMarketFilterSearchIcon;
		search.paint(
			p,
			st::giftMarketFilterSearchIconLeft,
			(icon->height() - search.height()) / 2,
			icon->width());
	}, icon->lifetime());
	field->heightValue() | rpl::on_next([=](int height) {
		icon->setGeometry(0, 0, st::giftMarketFilterSearchFieldLeft, height);
	}, icon->lifetime());

	const auto selectAll = box->addRow(
		object_ptr<SettingsButton>(
			box,
			tr::lng_gift_resale_filter_all(),
			st::settingsButton),
		QMargins());
	const auto selectAllCheck = AddButtonCheck(selectAll, false);

	const auto container = box->addRow(
		object_ptr<VisibleRangeWidget>(box),
		QMargins());
	const auto context = RowsContext(
		session,
		[=] { container->update(); });
	const auto crafted = CreateCraftedButton(
		container,
		state->craftedCount.value());
	crafted->hide();
	const auto craftedCheck = AddButtonCheck(crafted, false);

	const auto scheduleFloor = [=] {
		if (state->floorsSingles
			&& !state->floorsRequest
			&& !state->floorsTimer.isActive()) {
			state->floorsTimer.callOnce(kFloorsDelay);
		}
	};
	const auto refresh = [=] {
		const auto &draft = state->draft;
		const auto &query = state->query;
		auto visible = std::vector<not_null<Entry*>>();
		for (const auto id : draft) {
			const auto i = ranges::find(
				state->entries,
				id,
				[](const Entry &entry) { return entry.row.id; });
			if (i != end(state->entries) && Matches(*i, query)) {
				visible.push_back(&*i);
			}
		}
		auto rest = std::vector<not_null<Entry*>>();
		auto craftedTotal = 0;
		auto craftedChecked = 0;
		for (auto &entry : state->entries) {
			const auto matches = Matches(entry, query);
			const auto checked = ranges::contains(draft, entry.row.id);
			entry.button->setVisible(matches);
			entry.check->setChecked(checked, anim::type::normal);
			if (matches && entry.row.crafted) {
				++craftedTotal;
				if (checked) {
					++craftedChecked;
				}
			}
			if (matches && !checked) {
				rest.push_back(&entry);
			}
		}
		SortByPrice(rest, state->order.current(), session);
		selectAllCheck->setChecked(
			!visible.empty() && rest.empty(),
			anim::type::normal);
		state->craftedCount = craftedTotal;
		crafted->setVisible(craftedTotal > 0);
		craftedCheck->setChecked(
			(craftedTotal > 0) && (craftedChecked == craftedTotal),
			anim::type::normal);
		crafted->moveToLeft(0, 0);
		visible.insert(end(visible), begin(rest), end(rest));
		state->shown.clear();
		state->shownCrafted.clear();
		auto top = (craftedTotal > 0) ? crafted->height() : 0;
		for (const auto &entry : visible) {
			entry->button->moveToLeft(0, top);
			top += entry->button->height();
			state->shown.push_back(entry->row.id);
			if (entry->row.crafted) {
				state->shownCrafted.push_back(entry->row.id);
			}
		}
		container->resize(container->width(), top);
		const auto visibleTop = box->scrollTop() - container->y();
		container->setVisibleTopBottom(
			visibleTop,
			visibleTop + box->scrollHeight());
		reset->setVisible(!draft.empty());
		scheduleFloor();
	};
	const auto toggle = [=](uint64 id) {
		auto &draft = state->draft;
		const auto i = ranges::find(draft, id);
		if (i != end(draft)) {
			draft.erase(i);
		} else if (int(draft.size()) < limit) {
			draft.push_back(id);
		} else {
			box->showToast(limitError);
			return;
		}
		refresh();
	};
	const auto installFloors = [=] {
		auto changed = false;
		for (auto &entry : state->entries) {
			const auto i = state->floors.find(entry.row.id);
			if (i != end(state->floors) && entry.row.price != i->second) {
				entry.row.price = i->second;
				SetPriceText(entry.price, i->second);
				changed = true;
			}
		}
		return changed;
	};
	const auto rebuild = [=](const std::vector<GiftMarketFilterRow> &rows) {
		state->draft.erase(ranges::remove_if(state->draft, [&](uint64 id) {
			return !ranges::contains(rows, id, &GiftMarketFilterRow::id);
		}), end(state->draft));
		state->entries.clear();
		state->entries.reserve(rows.size());
		for (const auto &row : rows) {
			state->entries.push_back(CreateEntry(
				container,
				row,
				context,
				ranges::contains(state->draft, row.id),
				sortByPrice));
			const auto button = state->entries.back().button.get();
			button->resizeToWidth(container->width());
			button->setClickedCallback([=, id = row.id] {
				toggle(id);
			});
		}
		installFloors();
		refresh();
	};

	container->widthValue() | rpl::on_next([=](int width) {
		crafted->resizeToWidth(width);
		for (const auto &entry : state->entries) {
			entry.button->resizeToWidth(width);
		}
	}, container->lifetime());

	field->changes() | rpl::on_next([=] {
		state->query = field->getLastText().trimmed();
		refresh();
	}, field->lifetime());

	if (sortByPrice) {
		const auto price = CreateChild<AbstractButton>(selectAll);
		price->setAccessibleName(tr::lng_gift_resale_price(tr::now));
		const auto priceLabel = CreateChild<FlatLabel>(
			price,
			rpl::combine(
				tr::lng_gift_resale_price(),
				state->order.value()
			) | rpl::map([](const QString &text, PriceOrder order) {
				return PriceOrderText(text, order);
			}),
			st::giftMarketFilterSort);
		priceLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
		rpl::combine(
			selectAll->sizeValue(),
			priceLabel->widthValue()
		) | rpl::on_next([=](QSize size, int labelWidth) {
			const auto &st = st::settingsButton;
			const auto skip = st::settingsButtonRightSkip;
			price->resize(labelWidth + 2 * skip, size.height());
			price->moveToRight(0, 0, size.width());
			priceLabel->moveToLeft(skip, st.padding.top(), price->width());
			auto padding = st.padding;
			padding.setRight(padding.right() + skip + labelWidth);
			selectAll->setPaddingOverride(padding);
		}, price->lifetime());
		price->setClickedCallback([=] {
			const auto now = state->order.current();
			state->order = (now == PriceOrder::Default)
				? PriceOrder::Descending
				: (now == PriceOrder::Descending)
				? PriceOrder::Ascending
				: PriceOrder::Default;
			refresh();
		});
	}

	const auto toggleAll = [=](const std::vector<uint64> &shown) {
		auto &draft = state->draft;
		const auto missing = int(ranges::count_if(shown, [&](uint64 id) {
			return !ranges::contains(draft, id);
		}));
		if (shown.empty()) {
			return;
		} else if (!missing) {
			draft.erase(ranges::remove_if(draft, [&](uint64 id) {
				return ranges::contains(shown, id);
			}), end(draft));
		} else if (int(draft.size()) + missing > limit) {
			box->showToast(limitError);
			return;
		} else {
			for (const auto id : shown) {
				if (!ranges::contains(draft, id)) {
					draft.push_back(id);
				}
			}
		}
		refresh();
	};
	selectAll->setClickedCallback([=] {
		toggleAll(state->shown);
	});
	crafted->setClickedCallback([=] {
		toggleAll(state->shownCrafted);
	});

	reset->setClickedCallback([=] {
		state->draft.clear();
		refresh();
	});

	if (floorsGiftId) {
		const auto floorsFilter = Data::ResaleGiftsFilter{
			.giftIds = { floorsGiftId },
			.sort = Data::ResaleGiftsSort::Price,
		};
		const auto applyFloors = [=](const Data::ResaleGiftsDescriptor &slice) {
			for (const auto &gift : slice.list) {
				state->floors.emplace(
					Data::IdFor(gift.unique->model).value,
					Data::UniqueGiftResaleAsked(*gift.unique));
			}
			if (installFloors()
				&& state->order.current() != PriceOrder::Default) {
				refresh();
			}
		};
		const auto floorsDone = [=] {
			state->floorsRequest.destroy();
			scheduleFloor();
		};
		state->floorsTimer.setCallback([=] {
			const auto id = VisibleWithoutFloor(
				state->entries,
				state->floors,
				state->visible);
			if (!id) {
				return;
			}
			auto filter = floorsFilter;
			filter.attributes.emplace(Data::GiftAttributeId{
				.value = id,
				.type = Data::GiftAttributeIdType::Model,
			});
			state->floorsRequest = Api::ResaleGiftsMergedSlice(
				session,
				std::move(filter),
				QString(),
				1
			) | rpl::on_next_done(applyFloors, [=] {
				state->floors.emplace(id, CreditsAmount());
				floorsDone();
			});
		});
		state->floorsRequest = Api::ResaleGiftsMergedSlice(
			session,
			floorsFilter,
			QString(),
			kFloorsBatchLimit
		) | rpl::on_next_done([=](const Data::ResaleGiftsDescriptor &slice) {
			state->floorsSingles = !slice.offset.isEmpty();
			applyFloors(slice);
		}, floorsDone);
		container->visibleRange() | rpl::on_next([=](VisibleRange range) {
			state->visible = range;
			scheduleFloor();
		}, container->lifetime());
	}

	refresh();
	std::move(args.rows) | rpl::on_next(rebuild, box->lifetime());

	box->addButton(tr::lng_gift_market_filter_show(), [=] {
		apply(state->draft);
		box->closeBox();
	});

	box->setFocusCallback([=] {
		field->setFocusFast();
	});
}

} // namespace Ui
