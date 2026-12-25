/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/star_gift_resale_box.h"

#include "api/api_premium.h"
#include "boxes/gift_market_filter_box.h"
#include "boxes/gift_market_unlisted_box.h"
#include "boxes/star_gift_box.h"
#include "boxes/star_gift_onchain_buy_box.h"
#include "boxes/star_gift_onchain_sale_box.h"
#include "boxes/transfer_gift_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/ui_integration.h"
#include "data/components/gift_auctions.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_user.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "menu/gift_resale_filter.h"
#include "settings/settings_common.h"
#include "settings/settings_credits_graphics.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "wallet/wallet_session.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_credits.h"
#include "styles/style_layers.h"
#include "styles/style_media_player.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QtWidgets/QApplication>

namespace Ui {
namespace {

constexpr auto kAttributeTypesCount = 3;
constexpr auto kResaleBoughtToastDuration = 4 * crl::time(1000);
constexpr auto kMarketGiftsPerPage = 50;
constexpr auto kMaxCollectionAlternatives = 10;

using Data::GiftAttributeId;
using Data::GiftAttributeIdType;
using Data::ResaleGiftsSort;
using Data::ResaleGiftsFilter;
using Data::ResaleGiftsDescriptor;
using Data::UnlistedGiftsFilter;
//using Data::MyGiftsDescriptor;

[[nodiscard]] Text::String ResaleTabText(
		QString text,
		const style::IconEmoji &icon) {
	auto result = Text::String();
	result.setMarkedText(
		st::semiboldTextStyle,
		TextWithEntities{ text }.append(icon),
		kMarkupTextOptions);
	return result;
}

[[nodiscard]] QString ElidedTabName(const QString &name) {
	const auto &padding = st::giftBoxTabPadding;
	const auto &arrows = st::giftMarketArrows;
	const auto available = st::boxWideWidth / 3
		- padding.left()
		- padding.right()
		- arrows.padding.left()
		- arrows.icon.width()
		- arrows.padding.right();
	return st::giftBoxTabStyle.font->elided(name, available);
}

struct KnownName {
	uint64 id = 0;
	QString name;
};

[[nodiscard]] QString CollectionName(
		uint64 id,
		const std::vector<GiftMarketFilterRow> &collections,
		const KnownName &known) {
	const auto i = ranges::find(collections, id, &GiftMarketFilterRow::id);
	return (i != end(collections))
		? i->name
		: (known.id == id)
		? known.name
		: QString();
}

[[nodiscard]] QString CollectionsTabText(
		const std::vector<uint64> &ids,
		const std::vector<GiftMarketFilterRow> &collections,
		const KnownName &known) {
	if (ids.empty()) {
		return tr::lng_gift_market_collection(tr::now);
	} else if (ids.size() == 1) {
		const auto name = CollectionName(ids.front(), collections, known);
		if (!name.isEmpty()) {
			return ElidedTabName(name);
		}
	}
	return tr::lng_gift_market_collections(
		tr::now,
		lt_count,
		int(ids.size()));
}

[[nodiscard]] auto MarketCollections(not_null<Main::Session*> session)
-> rpl::producer<std::vector<GiftMarketFilterRow>> {
	using Info::PeerGifts::GiftTypeStars;
	return Info::PeerGifts::GiftsStars(
		session,
		session->user()
	) | rpl::map([](const std::vector<GiftTypeStars> &list) {
		auto result = std::vector<GiftMarketFilterRow>();
		for (const auto &gift : list) {
			if (gift.resale) {
				result.push_back({
					.id = gift.info.id,
					.name = gift.info.resellTitle,
					.icon = Data::SingleCustomEmoji(gift.info.document),
					.price = CreditsAmount(gift.info.starsResellMin),
					.isNew = gift.info.isNew,
				});
			}
		}
		ranges::sort(result, [](
				const GiftMarketFilterRow &a,
				const GiftMarketFilterRow &b) {
			return (a.isNew != b.isNew) ? a.isNew : (a.id > b.id);
		});
		return result;
	});
}

void ShowCollectionsBox(
		std::shared_ptr<ChatHelpers::Show> show,
		rpl::producer<std::vector<GiftMarketFilterRow>> rows,
		std::vector<uint64> chosen,
		Fn<void(std::vector<uint64>)> apply) {
	const auto session = &show->session();
	const auto limit = session->appConfig().get<int>(
		u"stargifts_merged_resale_collections_limit"_q,
		5);
	show->showBox(Box(GiftMarketFilterBox, GiftMarketFilterArgs{
		.session = session,
		.title = tr::lng_gift_market_collections_title(),
		.placeholder = tr::lng_participant_filter(),
		.rows = std::move(rows),
		.chosen = std::move(chosen),
		.limit = limit,
		.limitError = tr::lng_gift_market_collections_limit(
			tr::now,
			lt_count,
			limit),
		.sortByPrice = true,
		.apply = std::move(apply),
	}));
}

[[nodiscard]] Text::String SortModeText(ResaleGiftsSort mode) {
	auto text = [&] {
		if (mode == ResaleGiftsSort::Number) {
			return Ui::Text::IconEmoji(&st::giftBoxResaleMiniNumber).append(
				tr::lng_gift_resale_number(tr::now));
		} else if (mode == ResaleGiftsSort::Price
			|| mode == ResaleGiftsSort::PriceDescending) {
			return Ui::Text::IconEmoji(&st::giftBoxResaleMiniPrice).append(
				tr::lng_gift_resale_price(tr::now));
		}
		return Ui::Text::IconEmoji(&st::giftBoxResaleMiniDate).append(
			tr::lng_gift_resale_date(tr::now));
	}();
	auto result = Text::String();
	result.setMarkedText(
		st::semiboldTextStyle,
		text,
		kMarkupTextOptions);
	return result;
}

void PrepareResaleAttributes(ResaleGiftsDescriptor &data, bool forCraft) {
	if (forCraft) {
		using namespace Data;
		const auto isRare = [](const UniqueGiftModelCount &entry) {
			return entry.model.rarityType() != UniqueGiftRarity::Default;
		};
		data.models.erase(
			ranges::remove_if(data.models, isRare),
			end(data.models));
	}
	ranges::stable_sort(
		data.models,
		ranges::greater(),
		&Data::UniqueGiftModelCount::count);
	ranges::stable_sort(
		data.backdrops,
		ranges::greater(),
		&Data::UniqueGiftBackdropCount::count);
	ranges::stable_sort(
		data.patterns,
		ranges::greater(),
		&Data::UniqueGiftPatternCount::count);
}

using MarketRows = std::optional<std::vector<GiftMarketFilterRow>>;

struct GiftMarketState {
	std::vector<uint64> giftIds;
	std::optional<uint64> hash;
	std::array<rpl::variable<MarketRows>, kAttributeTypesCount> rows;
	base::flat_map<uint64, GiftMarketFilterRow> backdrops;
	rpl::variable<std::vector<GiftMarketFilterRow>> *collections = nullptr;
	std::array<KnownName, kAttributeTypesCount> names;
	KnownName collection;
	std::array<
		std::optional<GiftMarketFilterRow>,
		kAttributeTypesCount> searched;
	Fn<void(ResaleGiftsFilter, GiftMarketSearch)> apply;
	Fn<void(
		const Data::UniqueGift&,
		GiftAttributeId,
		QString)> filterByAttribute;
	rpl::event_stream<> reloadFinished;
	rpl::variable<int> unlisted = 0;
	rpl::lifetime opening;
};

[[nodiscard]] bool SameGiftIds(
		std::vector<uint64> a,
		std::vector<uint64> b) {
	ranges::sort(a);
	ranges::sort(b);
	return (a == b);
}

[[nodiscard]] std::vector<uint64> ChosenAttributes(
		const ResaleGiftsFilter &filter,
		GiftAttributeIdType type) {
	auto result = std::vector<uint64>();
	for (const auto &id : filter.attributes) {
		if (id.type == type) {
			result.push_back(id.value);
		}
	}
	return result;
}

void RemoveAttributes(
		base::flat_set<GiftAttributeId> &list,
		std::initializer_list<GiftAttributeIdType> types) {
	for (auto i = begin(list); i != end(list);) {
		if (ranges::contains(types, i->type)) {
			i = list.erase(i);
		} else {
			++i;
		}
	}
}

template <typename Attribute>
[[nodiscard]] GiftMarketFilterRow DocumentAttributeRow(
		const Attribute &attribute) {
	return {
		.id = Data::IdFor(attribute).value,
		.name = attribute.name,
		.icon = Data::SingleCustomEmoji(attribute.document),
		.rarity = attribute.rarityValue,
	};
}

[[nodiscard]] GiftMarketFilterRow BackdropRow(
		const Data::UniqueGiftBackdrop &backdrop) {
	return {
		.id = Data::IdFor(backdrop).value,
		.name = backdrop.name,
		.centerColor = backdrop.centerColor,
		.edgeColor = backdrop.edgeColor,
		.rarity = backdrop.rarityValue,
	};
}

[[nodiscard]] GiftMarketFilterRow AttributeRow(
		const Data::UniqueGift &gift,
		GiftAttributeIdType type) {
	switch (type) {
	case GiftAttributeIdType::Model: {
		auto result = DocumentAttributeRow(gift.model);
		result.crafted = gift.crafted;
		return result;
	}
	case GiftAttributeIdType::Pattern:
		return DocumentAttributeRow(gift.pattern);
	case GiftAttributeIdType::Backdrop:
		return BackdropRow(gift.backdrop);
	}
	Unexpected("Type in AttributeRow.");
}

void UpdateMarketCatalogue(
		not_null<GiftMarketState*> market,
		ResaleGiftsDescriptor &slice) {
	PrepareResaleAttributes(slice, false);
	auto models = std::vector<GiftMarketFilterRow>();
	if (market->giftIds.size() == 1) {
		models.reserve(slice.models.size());
		for (const auto &entry : slice.models) {
			models.push_back(DocumentAttributeRow(entry.model));
			models.back().crafted = entry.crafted;
		}
	}
	auto backdrops = std::vector<GiftMarketFilterRow>();
	backdrops.reserve(slice.backdrops.size());
	for (const auto &entry : slice.backdrops) {
		auto row = BackdropRow(entry.backdrop);
		market->backdrops[row.id] = row;
		backdrops.push_back(std::move(row));
	}
	auto patterns = std::vector<GiftMarketFilterRow>();
	patterns.reserve(slice.patterns.size());
	for (const auto &entry : slice.patterns) {
		patterns.push_back(DocumentAttributeRow(entry.pattern));
	}
	market->hash = slice.attributesHash;
	market->rows[int(GiftAttributeIdType::Model)] = std::move(models);
	market->rows[int(GiftAttributeIdType::Backdrop)] = std::move(backdrops);
	market->rows[int(GiftAttributeIdType::Pattern)] = std::move(patterns);
}

[[nodiscard]] auto AttributePickerRows(
		not_null<const GiftMarketState*> market,
		const ResaleGiftsFilter &filter,
		GiftAttributeIdType type)
-> rpl::producer<std::vector<GiftMarketFilterRow>> {
	const auto &searched = market->searched[int(type)];
	auto chosen = std::vector<GiftMarketFilterRow>();
	for (const auto id : ChosenAttributes(filter, type)) {
		if (searched && searched->id == id) {
			chosen.push_back(*searched);
			if (!SameGiftIds(filter.giftIds, { market->collection.id })) {
				chosen.back().rarity = 0; // it belongs to the collection of that gift
			}
		} else if (type == GiftAttributeIdType::Backdrop) {
			const auto i = market->backdrops.find(id);
			if (i != end(market->backdrops)) {
				chosen.push_back(i->second);
				chosen.back().rarity = 0; // it differs between collections
			}
		}
	}
	return market->rows[int(type)].value(
	) | rpl::filter_optional(
	) | rpl::map([=](std::vector<GiftMarketFilterRow> rows) {
		for (const auto &row : chosen) {
			if (!ranges::contains(rows, row.id, &GiftMarketFilterRow::id)) {
				rows.push_back(row);
			}
		}
		return rows;
	});
}

struct UnlistedQuery {
	QStringList words;
	int number = 0;
};

[[nodiscard]] std::optional<UnlistedQuery> ParseUnlistedQuery(
		const QString &query) {
	const auto isDigit = [](QChar ch) { return ch.isDigit(); };
	const auto isLetter = [](QChar ch) { return ch.isLetter(); };
	const auto tokens = query.simplified().split(' ', Qt::SkipEmptyParts);
	auto result = UnlistedQuery();
	auto names = QStringList();
	for (const auto &token : tokens) {
		if (result.number) {
			return std::nullopt;
		} else if (ranges::none_of(token, isDigit)
			|| ranges::any_of(token, isLetter)) {
			names.push_back(token);
			continue;
		}
		const auto digits = token.mid(token.startsWith('#') ? 1 : 0);
		if (ranges::all_of(digits, isDigit)) {
			result.number = digits.toInt();
		}
		if (result.number <= 0) {
			return std::nullopt;
		}
	}
	result.words = Settings::SearchWords(names.join(' '));
	result.words.removeDuplicates();
	if (result.words.isEmpty() && !names.isEmpty()) {
		return std::nullopt;
	}
	return result;
}

[[nodiscard]] std::vector<uint64> CollectionsWithoutAttributes(
		not_null<Main::Session*> session,
		const std::vector<uint64> &ids) {
	auto result = std::vector<uint64>();
	for (const auto id : ids) {
		const auto lists = session->giftAuctions().attributes(id);
		if (!lists
			|| (lists->models.empty()
				&& lists->patterns.empty()
				&& lists->backdrops.empty())) {
			result.push_back(id);
		}
	}
	return result;
}

struct AttributeTerms {
	GiftAttributeId id;
	QStringList terms;
};

[[nodiscard]] std::vector<AttributeTerms> CollectAttributeTerms(
		const Data::UniqueGiftAttributes &lists) {
	auto result = std::vector<AttributeTerms>();
	const auto append = [&](const auto &list) {
		for (const auto &entry : list) {
			result.push_back({
				.id = Data::IdFor(entry),
				.terms = Settings::SearchWords(entry.name),
			});
		}
	};
	append(lists.models);
	append(lists.patterns);
	append(lists.backdrops);
	return result;
}

[[nodiscard]] base::flat_set<GiftAttributeId> MatchedAttributes(
		const std::vector<AttributeTerms> &attributes,
		const QString &word) {
	const auto words = QStringList{ word };
	auto result = base::flat_set<GiftAttributeId>();
	for (const auto &entry : attributes) {
		if (Settings::MatchesWords(entry.terms, words)) {
			result.emplace(entry.id);
		}
	}
	return result;
}

[[nodiscard]] std::vector<UnlistedGiftsFilter> NarrowUnlistedFilters(
		const std::vector<UnlistedGiftsFilter> &filters,
		const base::flat_set<GiftAttributeId> &matched) {
	const auto types = {
		GiftAttributeIdType::Model,
		GiftAttributeIdType::Pattern,
		GiftAttributeIdType::Backdrop,
	};
	auto result = std::vector<UnlistedGiftsFilter>();
	for (const auto &filter : filters) {
		for (const auto type : types) {
			const auto restricted = ranges::contains(
				filter.attributes,
				type,
				&GiftAttributeId::type);
			auto narrowed = filter;
			RemoveAttributes(narrowed.attributes, { type });
			const auto others = narrowed.attributes.size();
			for (const auto &id : matched) {
				if (id.type == type
					&& (!restricted || filter.attributes.contains(id))) {
					narrowed.attributes.emplace(id);
				}
			}
			if (narrowed.attributes.size() > others
				&& !ranges::contains(result, narrowed)) {
				result.push_back(std::move(narrowed));
			}
		}
	}
	return result;
}

[[nodiscard]] std::vector<UnlistedGiftsFilter> UnlistedGiftsFilters(
		not_null<Main::Session*> session,
		not_null<const GiftMarketState*> market,
		const ResaleGiftsFilter &filter,
		const UnlistedQuery &query) {
	if (query.words.isEmpty()) {
		return { UnlistedGiftsFilter{
			.giftIds = filter.giftIds,
			.attributes = filter.attributes,
			.number = query.number,
		} };
	}
	const auto number = QString::number(query.number);
	auto result = std::vector<UnlistedGiftsFilter>();
	for (const auto id : filter.giftIds) {
		const auto attributes = CollectAttributeTerms(
			*session->giftAuctions().attributes(id));
		const auto title = Settings::SearchWords(CollectionName(
			id,
			market->collections->current(),
			market->collection));
		if (query.number
			&& (Settings::MatchesWords(title, { number })
				|| !MatchedAttributes(attributes, number).empty())) {
			return {};
		}
		auto narrowed = std::vector<UnlistedGiftsFilter>{ {
			.giftIds = { id },
			.attributes = filter.attributes,
			.number = query.number,
		} };
		for (const auto &word : query.words) {
			const auto matched = MatchedAttributes(attributes, word);
			if (!matched.empty()) {
				narrowed = NarrowUnlistedFilters(narrowed, matched);
			} else if (title.isEmpty()) {
				return {};
			} else if (!Settings::MatchesWords(title, { word })) {
				narrowed.clear();
			}
			if (narrowed.empty()) {
				break;
			} else if (narrowed.size() > kMaxCollectionAlternatives) {
				return {};
			}
		}
		for (auto &entry : narrowed) {
			const auto i = ranges::find(
				result,
				entry.attributes,
				&UnlistedGiftsFilter::attributes);
			if (i != end(result)) {
				i->giftIds.push_back(id);
			} else {
				result.push_back(std::move(entry));
			}
		}
	}
	return result;
}

void OpenUnlistedGifts(
		not_null<Window::SessionController*> window,
		not_null<GiftMarketState*> market,
		ResaleGiftsFilter filter) {
	struct Pending : base::has_weak_ptr {
		int count = 0;
	};
	market->opening.destroy();

	const auto session = &window->session();
	const auto unavailable = [=] {
		window->showToast(
			tr::lng_gift_market_unlisted_unavailable(tr::now));
	};
	const auto query = ParseUnlistedQuery(filter.query);
	if (!query || filter.giftIds.empty()) {
		unavailable();
		return;
	}
	const auto missing = [=] {
		return query->words.isEmpty()
			? std::vector<uint64>()
			: CollectionsWithoutAttributes(session, filter.giftIds);
	};
	const auto open = crl::guard(window, [=] {
		if (window->window().locked() || !missing().empty()) {
			return;
		}
		auto filters = UnlistedGiftsFilters(session, market, filter, *query);
		if (filters.empty()) {
			unavailable();
			return;
		}
		market->opening = ShowUnlistedGiftsBox(
			window,
			std::move(filters),
			market->filterByAttribute);
	});
	const auto ids = missing();
	if (ids.empty()) {
		open();
		return;
	}
	const auto pending = market->opening.make_state<Pending>();
	pending->count = int(ids.size());
	const auto ready = crl::guard(pending, [=] {
		if (!--pending->count) {
			open();
		}
	});
	for (const auto id : ids) {
		session->giftAuctions().requestAttributes(id, ready);
	}
}

[[nodiscard]] object_ptr<RpWidget> MakeResaleTabs(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<const ResaleGiftsDescriptor*> data,
		const ResaleGiftsOptions &options,
		not_null<rpl::variable<ResaleGiftsFilter>*> filter,
		GiftMarketState *marketState) {
	auto widget = object_ptr<RpWidget>((QWidget*)nullptr);
	const auto raw = widget.data();

	struct Button {
		QRect geometry;
		Text::String text;
		GiftAttributeIdType type = GiftAttributeIdType::Model;
	};
	struct State {
		rpl::variable<int> fullWidth;
		std::vector<Button> buttons;
		base::unique_qptr<Ui::PopupMenu> menu;
		int dragx = 0;
		int pressx = 0;
		float64 dragscroll = 0.;
		float64 scroll = 0.;
		int scrollMax = 0;
		int selected = -1;
		int pressed = -1;
	};
	const auto state = raw->lifetime().make_state<State>();
	const auto market = (marketState != nullptr);

	const auto forCraft = options.filter.forCraft;
	const auto tonShown = options.tonShown;
	const auto starsShown = options.starsShown;
	const auto fragmentShown = options.fragmentShown;
	const auto wrapName = [=](QString name, int count) {
		auto result = tr::marked(name);
		if (!forCraft) {
			result.append(' ').append(tr::bold(
				Lang::FormatCountDecimal(count)));
		}
		return result;
	};

	const auto scroll = [=] {
		return QPoint(int(base::SafeRound(state->scroll)), 0);
	};

	const auto setSelected = [=](int index) {
		const auto was = (state->selected >= 0);
		const auto now = (index >= 0);
		state->selected = index;
		if (was != now) {
			raw->setCursor(now ? style::cur_pointer : style::cur_default);
		}
	};
	const auto showCollections = [=] {
		ShowCollectionsBox(
			show,
			marketState->collections->value(),
			filter->current().giftIds,
			crl::guard(raw, [=](std::vector<uint64> ids) {
				marketState->apply(
					GiftMarketFilterWithCollections(
						filter->current(),
						std::move(ids)),
					GiftMarketSearch::Keep);
			}));
	};
	const auto showAttributes = [=](GiftAttributeIdType type) {
		const auto &current = filter->current();
		const auto giftIds = current.giftIds;
		const auto model = (type == GiftAttributeIdType::Model);
		if (model && giftIds.size() != 1) {
			return;
		}
		const auto backdrop = (type == GiftAttributeIdType::Backdrop);
		show->showBox(Box(GiftMarketFilterBox, GiftMarketFilterArgs{
			.session = &show->session(),
			.title = (model
				? tr::lng_gift_market_models_title()
				: backdrop
				? tr::lng_gift_market_backdrops_title()
				: tr::lng_gift_market_symbols_title()),
			.placeholder = (model
				? tr::lng_gift_market_search_models()
				: backdrop
				? tr::lng_gift_market_search_backdrops()
				: tr::lng_gift_market_search_symbols()),
			.rows = AttributePickerRows(marketState, current, type),
			.chosen = ChosenAttributes(current, type),
			.sortByPrice = model,
			.floorsGiftId = model ? giftIds.front() : 0,
			.apply = crl::guard(raw, [=](std::vector<uint64> ids) {
				auto now = filter->current();
				if (!backdrop && !SameGiftIds(now.giftIds, giftIds)) {
					return;
				}
				RemoveAttributes(now.attributes, { type });
				for (const auto id : ids) {
					now.attributes.emplace(GiftAttributeId{
						.value = id,
						.type = type,
					});
				}
				marketState->apply(std::move(now), GiftMarketSearch::Keep);
			}),
		}));
	};
	const auto showMenu = [=](int index) {
		if (state->menu) {
			return;
		} else if (market && index == 1) {
			showCollections();
			return;
		} else if (market && index > 1) {
			showAttributes(state->buttons[index].type);
			return;
		}
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			raw,
			st::giftBoxResaleFilter);
		const auto menu = state->menu.get();
		const auto modify = [=](Fn<void(ResaleGiftsFilter&)> modifier) {
			auto now = filter->current();
			modifier(now);
			*filter = now;
		};
		const auto actionWithIcon = [=](
				QString text,
				Fn<void()> callback,
				not_null<const style::icon*> icon,
				bool checked = false) {
			auto action = base::make_unique_q<Ui::GiftResaleFilterAction>(
				menu->menu(),
				menu->st().menu,
				TextWithEntities{ text },
				Ui::Text::MarkedContext(),
				QString(),
				icon);
			action->setChecked(checked);
			action->setActionTriggered(std::move(callback));
			menu->addAction(std::move(action));
		};
		auto context = Core::TextContext({ .session = &show->session() });
		context.customEmojiFactory = [original = context.customEmojiFactory](
				QStringView data,
				const Ui::Text::MarkedContext &context) {
			return Ui::GiftResaleColorEmoji::Owns(data)
				? std::make_unique<Ui::GiftResaleColorEmoji>(data)
				: original(data, context);
		};
		const auto actionWithEmoji = [=](
				TextWithEntities text,
				Fn<void()> callback,
				QString data,
				bool checked) {
			auto action = base::make_unique_q<Ui::GiftResaleFilterAction>(
				menu->menu(),
				menu->st().menu,
				std::move(text),
				context,
				data,
				nullptr);
			action->setChecked(checked);
			action->setActionTriggered(std::move(callback));
			menu->addAction(std::move(action));
		};
		const auto actionWithDocument = [=](
				TextWithEntities text,
				Fn<void()> callback,
				DocumentId id,
				bool checked) {
			actionWithEmoji(
				std::move(text),
				std::move(callback),
				Data::SerializeCustomEmojiId(id),
				checked);
		};
		const auto actionWithColor = [=](
				TextWithEntities text,
				Fn<void()> callback,
				const QColor &color,
				bool checked) {
			actionWithEmoji(
				std::move(text),
				std::move(callback),
				Ui::GiftResaleColorEmoji::DataFor(color),
				checked);
		};
		if (!index) {
			const auto current = filter->current();
			const auto sortBy = [=](ResaleGiftsSort value) {
				return [=] {
					modify([&](ResaleGiftsFilter &filter) {
						filter.sort = value;
					});
				};
			};
			if (market) {
				const auto selected
					= (current.sort == ResaleGiftsSort::PriceDescending)
					? ResaleGiftsSort::Price
					: current.sort;
				const auto addKey = [&](
						ResaleGiftsSort key,
						const QString &text) {
					const auto reverse = (key == ResaleGiftsSort::Price)
						&& (current.sort == key);
					menu->addAction(
						text,
						sortBy(reverse
							? ResaleGiftsSort::PriceDescending
							: key),
						(key == selected
							? &st::mediaPlayerMenuCheck
							: nullptr));
				};
				addKey(
					ResaleGiftsSort::Date,
					tr::lng_gift_resale_date(tr::now));
				addKey(
					ResaleGiftsSort::Price,
					tr::lng_gift_resale_price(tr::now));
				addKey(
					ResaleGiftsSort::Number,
					tr::lng_gift_resale_number(tr::now));
			} else {
				const auto addSort = [&](
						QString text,
						ResaleGiftsSort value,
						not_null<const style::icon*> icon) {
					actionWithIcon(
						text,
						sortBy(value),
						icon,
						current.sort == value);
				};
				addSort(
					tr::lng_gift_resale_sort_price(tr::now),
					ResaleGiftsSort::Price,
					&st::menuIconOrderPrice);
				addSort(
					tr::lng_gift_resale_sort_date(tr::now),
					ResaleGiftsSort::Date,
					&st::menuIconOrderDate);
				addSort(
					tr::lng_gift_resale_sort_number(tr::now),
					ResaleGiftsSort::Number,
					&st::menuIconOrderNumber);
			}
			if (tonShown || starsShown || fragmentShown) {
				menu->addSeparator();
			}
			if (tonShown) {
				actionWithIcon(tr::lng_gift_resale_for_grams(tr::now), [=] {
					modify([&](ResaleGiftsFilter &filter) {
						filter.tonOnly = !filter.tonOnly;
					});
				}, &st::menuIconGrams, current.tonOnly);
			}
			if (starsShown) {
				actionWithIcon(tr::lng_gift_resale_for_stars(tr::now), [=] {
					modify([&](ResaleGiftsFilter &filter) {
						filter.starsOnly = !filter.starsOnly;
					});
				}, &st::menuIconStar, current.starsOnly);
			}
			if (fragmentShown) {
				const auto text = tr::lng_gift_resale_from_fragment(tr::now);
				actionWithIcon(text, [=] {
					modify([&](ResaleGiftsFilter &filter) {
						filter.fragmentOnly = !filter.fragmentOnly;
					});
				}, &st::menuIconFragment, current.fragmentOnly);
			}
		} else {
			const auto now = filter->current().attributes;
			const auto type = state->buttons[index].type;
			const auto has = ranges::contains(
				now,
				type,
				&GiftAttributeId::type);
			if (has) {
				actionWithIcon(tr::lng_gift_resale_filter_all(tr::now), [=] {
					modify([&](ResaleGiftsFilter &filter) {
						RemoveAttributes(filter.attributes, { type });
					});
				}, &st::menuIconSelect);
			}
			const auto toggle = [=](GiftAttributeId id) {
				modify([&](ResaleGiftsFilter &filter) {
					auto &list = filter.attributes;
					if (ranges::contains(list, id)) {
						list.remove(id);
					} else {
						list.emplace(id);
					}
				});
			};
			const auto checked = [=](GiftAttributeId id) {
				return !has || ranges::contains(now, id);
			};
			if (type == GiftAttributeIdType::Model) {
				for (const auto &entry : data->models) {
					const auto id = IdFor(entry.model);
					const auto text = wrapName(
						entry.model.name,
						entry.count);
					actionWithDocument(text, [=] {
						toggle(id);
					}, id.value, checked(id));
				}
			} else if (type == GiftAttributeIdType::Backdrop) {
				for (const auto &entry : data->backdrops) {
					const auto id = IdFor(entry.backdrop);
					const auto text = wrapName(
						entry.backdrop.name,
						entry.count);
					actionWithColor(text, [=] {
						toggle(id);
					}, entry.backdrop.centerColor, checked(id));
				}
			} else if (type == GiftAttributeIdType::Pattern) {
				for (const auto &entry : data->patterns) {
					const auto id = IdFor(entry.pattern);
					const auto text = wrapName(
						entry.pattern.name,
						entry.count);
					actionWithDocument(text, [=] {
						toggle(id);
					}, id.value, checked(id));
				}
			}
		}
		if (market) {
			const auto chip = state->buttons[index].geometry;
			const auto anchor = QPoint(chip.x(), chip.y() + chip.height());
			menu->popup(raw->mapToGlobal(anchor - scroll()));
		} else {
			menu->popup(QCursor::pos());
		}
	};

	const auto refreshButtons = [=] {
		const auto &fields = filter->current();
		auto x = st::giftBoxResaleTabsMargin.left();
		auto y = st::giftBoxResaleTabsMargin.top();

		const auto modelHidden = market && (fields.giftIds.size() != 1);
		auto index = market ? 2 : 1;
		const auto buttonsCount = index + (modelHidden ? 2 : 3);
		if (int(state->buttons.size()) != buttonsCount) {
			setSelected(-1);
			state->pressed = -1;
			state->buttons.resize(buttonsCount);
		}
		state->buttons[0].text = SortModeText(fields.sort);
		if (market) {
			state->buttons[1].text = ResaleTabText(
				CollectionsTabText(
					fields.giftIds,
					marketState->collections->current(),
					marketState->collection),
				st::giftMarketArrows);
		}
		const auto addAttribute = [&](
				GiftAttributeIdType type,
				auto many,
				auto one) {
			if (modelHidden && type == GiftAttributeIdType::Model) {
				return;
			}
			const auto &list = fields.attributes;
			const auto count = int(ranges::count(
				list,
				type,
				&GiftAttributeId::type));
			auto name = QString();
			if (market && count == 1) {
				const auto id = ranges::find(
					list,
					type,
					&GiftAttributeId::type)->value;
				auto &known = marketState->names[int(type)];
				const auto &rows = marketState->rows[int(type)].current();
				if (rows) {
					const auto i = ranges::find(
						*rows,
						id,
						&GiftMarketFilterRow::id);
					if (i != end(*rows)) {
						known = { .id = id, .name = i->name };
					}
				}
				if (known.id == id) {
					name = ElidedTabName(known.name);
				}
			}
			auto &button = state->buttons[index++];
			button.type = type;
			button.text = ResaleTabText(
				(!name.isEmpty()
					? name
					: (count > 0)
					? many(tr::now, lt_count, count)
					: one(tr::now)),
				(market
					? st::giftMarketArrows
					: st::giftBoxResaleTabsDropdown));
		};
		addAttribute(
			GiftAttributeIdType::Model,
			tr::lng_gift_resale_models,
			tr::lng_gift_resale_model);
		addAttribute(
			GiftAttributeIdType::Backdrop,
			tr::lng_gift_resale_backdrops,
			tr::lng_gift_resale_backdrop);
		addAttribute(
			GiftAttributeIdType::Pattern,
			tr::lng_gift_resale_symbols,
			tr::lng_gift_resale_symbol);

		const auto padding = st::giftBoxTabPadding;
		for (auto i = 0, c = int(state->buttons.size()); i != c; ++i) {
			auto &button = state->buttons[i];
			const auto width = button.text.maxWidth();
			const auto height = st::giftBoxTabStyle.font->height;
			const auto r = QRect(0, 0, width, height).marginsAdded(padding);
			const auto geometry = QRect(QPoint(x, y), r.size());
			if (button.geometry != geometry) {
				if (i == state->selected) {
					setSelected(-1);
				}
				if (i == state->pressed) {
					state->pressed = -1;
				}
			}
			button.geometry = geometry;
			x += r.width() + st::giftBoxResaleTabSkip;
		}
		state->fullWidth = x
			- st::giftBoxTabSkip
			+ st::giftBoxTabsMargin.right();
		const auto height = state->buttons.empty()
			? 0
			: (y
				+ state->buttons.back().geometry.height()
				+ st::giftBoxTabsMargin.bottom());
		raw->resize(raw->width(), height);
		raw->update();
	};
	filter->value(
	) | rpl::map([](ResaleGiftsFilter value) {
		value.query = QString();
		return value;
	}) | rpl::distinct_until_changed(
	) | rpl::to_empty | rpl::on_next(refreshButtons, raw->lifetime());
	if (market) {
		marketState->collections->changes(
		) | rpl::to_empty | rpl::on_next(refreshButtons, raw->lifetime());
		for (const auto &rows : marketState->rows) {
			rows.changes(
			) | rpl::to_empty | rpl::on_next(refreshButtons, raw->lifetime());
		}
	}

	rpl::combine(
		raw->widthValue(),
		state->fullWidth.value()
	) | rpl::on_next([=](int outer, int inner) {
		state->scrollMax = std::max(0, inner - outer);
		state->scroll = std::min(state->scroll, state->scrollMax * 1.);
	}, raw->lifetime());

	const auto buttonAt = [=](QPoint position) {
		position += scroll();
		for (auto i = 0, c = int(state->buttons.size()); i != c; ++i) {
			if (state->buttons[i].geometry.contains(position)) {
				return i;
			}
		}
		return -1;
	};
	raw->setMouseTracking(true);
	raw->events() | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		switch (type) {
		case QEvent::Leave: setSelected(-1); break;
		case QEvent::MouseMove: {
			const auto me = static_cast<QMouseEvent*>(e.get());
			const auto mousex = me->pos().x();
			const auto drag = QApplication::startDragDistance();
			if (state->dragx > 0) {
				state->scroll = std::clamp(
					state->dragscroll + state->dragx - mousex,
					0.,
					state->scrollMax * 1.);
				raw->update();
				break;
			} else if (state->pressx > 0
				&& std::abs(state->pressx - mousex) > drag) {
				state->dragx = state->pressx;
				state->dragscroll = state->scroll;
			}
			setSelected(buttonAt(me->pos()));
		} break;
		case QEvent::Wheel: {
			const auto me = static_cast<QWheelEvent*>(e.get());
			state->scroll = std::clamp(
				state->scroll - ScrollDeltaF(me).x(),
				0.,
				state->scrollMax * 1.);
			raw->update();
		} break;
		case QEvent::MouseButtonPress: {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() != Qt::LeftButton) {
				break;
			}
			state->pressed = buttonAt(me->pos());
			state->pressx = me->pos().x();
		} break;
		case QEvent::MouseButtonRelease: {
			const auto me = static_cast<QMouseEvent*>(e.get());
			if (me->button() != Qt::LeftButton) {
				break;
			}
			const auto dragx = std::exchange(state->dragx, 0);
			const auto pressed = std::exchange(state->pressed, -1);
			state->pressx = 0;
			if (!dragx && pressed >= 0 && buttonAt(me->pos()) == pressed) {
				showMenu(pressed);
			}
		} break;
		}
	}, raw->lifetime());

	raw->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(raw);
		auto hq = PainterHighQualityEnabler(p);
		const auto padding = st::giftBoxTabPadding;
		const auto shift = -scroll();
		for (const auto &button : state->buttons) {
			const auto geometry = button.geometry.translated(shift);

			p.setBrush(st::giftBoxTabBgActive);
			p.setPen(Qt::NoPen);
			const auto radius = geometry.height() / 2.;
			p.drawRoundedRect(geometry, radius, radius);
			p.setPen(st::giftBoxTabFgActive);

			button.text.draw(p, {
				.position = geometry.marginsRemoved(padding).topLeft(),
				.availableWidth = button.text.maxWidth(),
			});
		}
		{
			const auto &icon = st::defaultEmojiSuggestions;
			const auto w = icon.fadeRight.width();
			const auto &c = st::boxDividerBg->c;
			const auto r = QRect(0, 0, w, raw->height());
			const auto s = std::abs(float64(shift.x()));
			constexpr auto kF = 0.5;
			const auto opacityRight = (state->scrollMax - s)
				/ (icon.fadeRight.width() * kF);
			p.setOpacity(std::clamp(std::abs(opacityRight), 0., 1.));
			icon.fadeRight.fill(p, r.translated(raw->width() -  w, 0), c);

			const auto opacityLeft = s / (icon.fadeLeft.width() * kF);
			p.setOpacity(std::clamp(std::abs(opacityLeft), 0., 1.));
			icon.fadeLeft.fill(p, r, c);
		}
	}, raw->lifetime());

	return widget;
}

[[nodiscard]] bool HiddenInCraftList(
		not_null<Main::Session*> session,
		const Data::UniqueGift &gift) {
	return (gift.ownerId == session->userPeerId())
		|| (LookupOwnOnchainGift(session, gift) != OwnOnchainGift::None);
}

void GiftResaleBox(
		not_null<GenericBox*> box,
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer,
		ResaleGiftsDescriptor descriptor,
		const ResaleGiftsOptions &options) {
	box->setWidth(st::boxWideWidth);

	const auto titleWrap = box->setPinnedToTopContent(
		object_ptr<Ui::VerticalLayout>(box.get()));

	titleWrap->add(object_ptr<Ui::FixedHeightWidget>(
		titleWrap,
		st::defaultVerticalListSkip));

	titleWrap->add(
		object_ptr<Ui::FlatLabel>(
			titleWrap,
			rpl::single(descriptor.title),
			st::boxTitle),
		QMargins(st::boxRowPadding.left(), 0, st::boxRowPadding.right(), 0));

	const auto countLabel = titleWrap->add(
		object_ptr<Ui::FlatLabel>(
			titleWrap,
			GiftResaleCountText(descriptor.count),
			st::defaultFlatLabel),
		QMargins(
			st::boxRowPadding.left(),
			0,
			st::boxRowPadding.right(),
			st::defaultVerticalListSkip));
	countLabel->setTextColorOverride(st::windowSubTextFg->c);

	const auto content = box->verticalLayout();
	content->paintRequest() | rpl::on_next([=](QRect clip) {
		QPainter(content).fillRect(clip, st::boxDividerBg);
	}, content->lifetime());

	struct State {
		int lastMinHeight = 0;
	};
	const auto state = content->lifetime().make_state<State>();

	box->addButton(tr::lng_create_group_back(), [=] { box->closeBox(); });

	box->heightValue() | rpl::on_next([=](int height) {
		if (height > state->lastMinHeight) {
			state->lastMinHeight = height;
			box->setMinHeight(height);
		}
	}, content->lifetime());

	AddResaleGiftsList(
		window,
		peer,
		content,
		std::move(descriptor),
		options,
		nullptr,
		[=](int count) {
			countLabel->setText(GiftResaleCountText(count));
		});
}

} // namespace

QString GiftResaleCountText(int count) {
	return count
		? tr::lng_gift_resale_count(tr::now, lt_count, count)
		: tr::lng_gift_resale_count_none(tr::now);
}

ResaleGiftsOptions LookupResaleGiftsOptions(
		not_null<PeerData*> recipient,
		bool forCraft) {
	using Mode = Main::GiftResaleFilterMode;
	const auto &config = recipient->session().appConfig();
	const auto ton = config.giftResaleTonFilter();
	const auto stars = config.giftResaleStarsFilter();
	return {
		.filter = {
			.forCraft = forCraft,
			.starsOnly = (stars == Mode::Default),
			.tonOnly = (ton == Mode::Default),
		},
		.tonShown = (ton != Mode::Hidden),
		.starsShown = (stars != Mode::Hidden),
		.fragmentShown = !forCraft
			&& recipient->isSelf()
			&& config.giftResaleFragmentEnabled(),
	};
}

bool ShouldShowResaleGifts(
		const ResaleGiftsOptions &options,
		const Data::ResaleGiftsDescriptor &first) {
	const auto &filter = options.filter;
	return first.giftId
		&& (first.count || (filter.tonOnly != filter.starsOnly));
}

namespace {

struct ResaleListArgs {
	not_null<Window::SessionController*> window;
	not_null<PeerData*> peer;
	not_null<VerticalLayout*> container;
	ResaleGiftsOptions options;
	std::optional<ResaleGiftsDescriptor> preloaded;
	Fn<rpl::producer<ResaleGiftsDescriptor>(
		ResaleGiftsFilter filter,
		QString offset)> load;
	rpl::variable<ResaleGiftsFilter> *filter = nullptr;
	GiftMarketState *market = nullptr;
	Fn<bool(
		std::shared_ptr<Data::UniqueGift>,
		StartOnchainCraftDeposit)> bought;
	Fn<void(int)> countChanged;
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused;
};

void ShowGiftMarketSentToast(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> to,
		const Data::UniqueGift &gift) {
	if (window->window().locked()) {
		return;
	}
	const auto recipientId = to->id;
	ShowToastWithAction(
		window->uiShow(),
		Toast::Config{
			.title = tr::lng_gift_market_sent_title(tr::now),
			.text = tr::marked(tr::lng_gift_market_sent_text(
				tr::now,
				lt_gift,
				Data::UniqueGiftName(gift),
				lt_user,
				to->name())),
			.icon = &st::giftMarketSentToastIcon,
			.duration = kResaleBoughtToastDuration,
		},
		tr::lng_gift_transfer_to_wallet_view(),
		crl::guard(window, [=] {
			window->showPeerHistory(
				recipientId,
				Window::SectionShow::Way::Forward);
		}));
}

[[nodiscard]] SlideWrap<> *AddMarketEmptyState(
		not_null<VerticalLayout*> container,
		rpl::producer<bool> empty) {
	const auto result = container->add(
		object_ptr<SlideWrap<VerticalLayout>>(
			container,
			object_ptr<VerticalLayout>(container)));
	const auto inner = result->entity();
	auto icon = Settings::CreateLottieIcon(
		inner,
		{
			.name = u"noresults"_q,
			.sizeOverride = st::normalBoxLottieSize,
		},
		st::settingsBlockedListIconPadding);
	inner->add(std::move(icon.widget));
	inner->add(
		object_ptr<FlatLabel>(
			inner,
			tr::lng_gift_market_no_matches(),
			st::giftBoxSubtitle),
		st::giftBoxSubtitleMargin,
		style::al_top);
	std::move(
		empty
	) | rpl::filter(
		rpl::mappers::_1
	) | rpl::on_next([animate = std::move(icon.animate)] {
		animate(anim::repeat::once);
	}, result->lifetime());
	result->hide(anim::type::instant);
	return result;
}

[[nodiscard]] rpl::producer<TextWithEntities> MarketUnlistedText(
		rpl::producer<int> count,
		rpl::producer<bool> empty) {
	return rpl::combine(
		std::move(count),
		std::move(empty)
	) | rpl::filter([](int count, bool empty) {
		return (count > 0);
	}) | rpl::map([](int count, bool empty) {
		const auto phrase = empty
			? tr::lng_gift_market_unlisted
			: tr::lng_gift_market_unlisted_more;
		return rpl::combine(
			phrase(
				lt_count_decimal,
				rpl::single(count * 1.),
				tr::marked),
			tr::lng_gift_market_unlisted_view(
				lt_arrow,
				rpl::single(Ui::Text::IconEmoji(&st::textMoreIconEmoji)),
				tr::marked));
	}) | rpl::flatten_latest(
	) | rpl::map([](TextWithEntities &&text, const TextWithEntities &view) {
		return text.append('\n').append(tr::link(view));
	});
}

void AddMarketUnlistedCaption(
		not_null<VerticalLayout*> container,
		not_null<GiftMarketState*> market,
		rpl::producer<bool> empty,
		Fn<void()> open) {
	const auto skip = st::defaultSubsectionTitlePadding.top();
	const auto wrap = container->add(
		object_ptr<SlideWrap<FlatLabel>>(
			container,
			object_ptr<FlatLabel>(
				container,
				MarketUnlistedText(
					market->unlisted.value(),
					std::move(empty)),
				st::giftListAbout),
			(st::boxRowPadding + QMargins(0, 0, 0, skip))),
		style::al_top);
	wrap->entity()->setTryMakeSimilarLines(true);
	wrap->entity()->overrideLinkClickHandler([=] {
		if (wrap->toggled()) {
			open();
		}
	});
	wrap->toggleOn(
		market->unlisted.value() | rpl::map(rpl::mappers::_1 > 0),
		anim::type::instant);
}

void AddResaleList(ResaleListArgs &&args) {
	const auto window = args.window;
	const auto peer = args.peer;
	const auto container = args.container;
	const auto &options = args.options;
	const auto load = std::move(args.load);
	const auto marketState = args.market;
	const auto market = (marketState != nullptr);
	const auto bought = std::move(args.bought);
	const auto countChanged = std::move(args.countChanged);
	const auto refused = std::move(args.refused);
	const auto preloaded = args.preloaded.has_value();
	const auto forCraft = options.filter.forCraft;
	struct State {
		rpl::event_stream<> updated;
		ResaleGiftsDescriptor data;
		rpl::variable<ResaleGiftsFilter> filter;
		rpl::variable<bool> empty = true;
		rpl::lifetime loading;
		OnchainBuyMemory onchainMemory;
		base::flat_set<QString> acceptedOnchainSlugs;
		int placeholders = 0;
		bool loaded = false;
	};
	const auto state = container->lifetime().make_state<State>();
	const auto filter = args.filter ? args.filter : &state->filter;
	*filter = options.filter;
	state->data = std::move(args.preloaded).value_or(
		ResaleGiftsDescriptor());
	state->loaded = preloaded;
	state->placeholders = market ? kMarketGiftsPerPage : 0;
	PrepareResaleAttributes(state->data, forCraft);

	auto tabs = MakeResaleTabs(
		window->uiShow(),
		&state->data,
		options,
		filter,
		marketState);
	if (forCraft) {
		const auto skip = st::giftBoxResaleTabsMargin.top()
			- st::giftBoxTabsMargin.bottom();
		const auto wrap = container->add(object_ptr<PaddingWrap<>>(
			container,
			std::move(tabs),
			QMargins(0, 0, 0, skip)));
		wrap->paintOn([=](QPainter &p) {
			p.fillRect(wrap->rect(), st::windowBgOver);
		});
	} else {
		container->add(std::move(tabs));
	}

	const auto session = &window->session();
	const auto clearMarket = [=] {
		if (market) {
			state->loaded = false;
			state->data.list.clear();
			state->updated.fire({});
			Settings::RevealWidget(container);
		}
	};
	const auto reload = [=](ResaleGiftsFilter value) {
		if (state->placeholders && state->loading) {
			Settings::RevealWidget(container);
		}
		state->data.offset = QString();
		if (market) {
			marketState->opening.destroy();
			marketState->unlisted = 0;
		}
		state->loading = load(
			value,
			QString()
		) | rpl::on_next_done([=](ResaleGiftsDescriptor &&slice) {
			state->loading.destroy();
			if (market) {
				marketState->reloadFinished.fire({});
			}
			if (!base::take(state->placeholders)) {
				clearMarket();
			}
			state->loaded = true;
			const auto unlisted = slice.unlistedCount;
			if (slice.giftId) {
				PrepareResaleAttributes(slice, forCraft);
				state->data = std::move(slice);
			} else {
				state->data.list = std::move(slice.list);
				state->data.offset = slice.offset;
				state->data.count = slice.count;
			}
			if (state->data.list.empty() && !market) {
				state->data.offset.clear();
			}
			if (countChanged) {
				countChanged(state->data.count);
			}
			state->updated.fire({});
			if (market) {
				marketState->unlisted = unlisted;
			}
		}, [=] {
			state->loading.destroy();
			if (market) {
				marketState->reloadFinished.fire({});
			}
			state->placeholders = 0;
			clearMarket();
		});
	};
	filter->changes() | rpl::on_next(reload, container->lifetime());
	if (!preloaded) {
		reload(filter->current());
	}

	session->data().giftUpdates(
	) | rpl::on_next([=](const Data::GiftUpdate &update) {
		using Action = Data::GiftUpdate::Action;
		const auto action = update.action;
		if (action != Action::Transfer && action != Action::ResaleChange) {
			return;
		}
		const auto i = ranges::find(
			state->data.list,
			update.slug,
			[](const Data::StarGift &gift) {
				return gift.unique ? gift.unique->slug : QString();
			});
		if (i == end(state->data.list)) {
			return;
		} else if (action == Action::Transfer || update.offSale) {
			state->data.list.erase(i);
			if (countChanged && state->data.count > 0) {
				countChanged(--state->data.count);
			}
		}
		state->updated.fire({});
	}, container->lifetime());

	if (forCraft) {
		session->wallet().transferWalletIdentityChanges(
		) | rpl::on_next([=] {
			state->updated.fire({});
		}, container->lifetime());
	}

	using Descriptor = Info::PeerGifts::GiftDescriptor;
	using StarGift = Info::PeerGifts::GiftTypeStars;
	auto customHandler = Fn<void(Descriptor)>();
	if (bought) {
		customHandler = crl::guard(container, [=](Descriptor descriptor) {
			Expects(v::is<StarGift>(descriptor));

			const auto unique = v::get<StarGift>(descriptor).info.unique;
			if (forCraft && !CanBuyResaleGiftByInvoice(*unique)) {
				const auto refusal = LookupOnchainBuyRefusal(session, *unique);
				if (refusal != OnchainBuyRefusal::None) {
					window->uiShow()->showToast(
						OnchainBuyRefusalText(refusal));
					return;
				} else if (refused && refused(unique)) {
					return;
				}
				ShowBuyOnchainGiftBox(
					window->uiShow(),
					unique,
					peer->session().user(),
					base::make_weak(&state->onchainMemory),
					crl::guard(container, [=] {
						state->acceptedOnchainSlugs.emplace(unique->slug);
						state->updated.fire({});
					}),
					OnchainBuyKind::Lot,
					[=](StartOnchainCraftDeposit start) {
						return bought(unique, std::move(start));
					});
				return;
			}
			const auto done = crl::guard(container, [=](bool ok) {
				if (ok) {
					bought(unique, nullptr);
				}
			});
			const auto to = peer->session().user();
			ShowBuyResaleGiftBox(window->uiShow(), unique, false, to, done);
		});
	} else if (market) {
		using Actions = Settings::UniqueGiftCoverActions;
		customHandler = [=](Descriptor descriptor) {
			Expects(v::is<StarGift>(descriptor));

			const auto &gift = v::get<StarGift>(descriptor);
			const auto unique = gift.info.unique;
			const auto filterByAttribute = marketState->filterByAttribute;
			auto actions = std::make_shared<Actions>();
			actions->filterByAttribute = [=](
					GiftAttributeId id,
					QString name) {
				filterByAttribute(*unique, id, name);
			};
			actions->sendAsGift = crl::guard(window, [=](
					Fn<void(not_null<PeerData*>, Fn<void()>)> buy) {
				ChooseStarGiftRecipient(window, [=](not_null<PeerData*> to) {
					const auto sent = crl::guard(window, [=] {
						ShowGiftMarketSentToast(window, to, *unique);
					});
					buy(to, to->isSelf() ? Fn<void()>() : sent);
				});
			});
			ShowResaleListingBox(window, gift, peer, std::move(actions));
		};
	}

	auto gifts = rpl::single(
		rpl::empty
	) | rpl::then(
		state->updated.events() | rpl::type_erased
	) | rpl::map([=] {
		auto result = GiftsDescriptor();
		result.placeholders = state->placeholders;
		const auto selfId = window->session().userPeerId();
		for (const auto &gift : state->data.list) {
			const auto mine = (gift.unique->ownerId == selfId);
			const auto onchain = Data::UniqueGiftOnchainPurchase(*gift.unique);
			if (forCraft
				&& (state->acceptedOnchainSlugs.contains(gift.unique->slug)
					|| HiddenInCraftList(session, *gift.unique))) {
				continue;
			}
			result.list.push_back(Info::PeerGifts::GiftTypeStars{
				.info = gift,
				.forceTon = onchain,
				.resale = true,
				.mine = mine,
				});
		}
		state->empty = state->loaded && result.list.empty();
		return result;
	});
	const auto loadMore = [=] {
		if (!state->data.offset.isEmpty()
			&& !state->loading) {
			state->loading = load(
				filter->current(),
				state->data.offset
			) | rpl::on_next_done([=](ResaleGiftsDescriptor &&slice) {
				state->loading.destroy();
				state->data.offset = (market || !slice.list.empty())
					? slice.offset
					: QString();
				state->data.list.insert(
					end(state->data.list),
					std::make_move_iterator(begin(slice.list)),
					std::make_move_iterator(end(slice.list)));
				state->updated.fire({});
				if (market) {
					marketState->unlisted = slice.unlistedCount;
				}
			}, [=] {
				state->loading.destroy();
				state->data.offset = QString();
			});
		}
	};
	container->add(MakeGiftsList({
		.window = window,
		.mode = forCraft ? GiftsListMode::CraftResale : GiftsListMode::Send,
		.peer = peer,
		.gifts = std::move(gifts),
		.loadMore = loadMore,
		.handler = customHandler,
	}));

	const auto skip = st::defaultSubsectionTitlePadding.top();
	const auto label = market ? nullptr : container->add(
		object_ptr<SlideWrap<FlatLabel>>(
			container,
			object_ptr<FlatLabel>(
				container,
				(forCraft
					? tr::lng_gift_craft_search_none()
					: tr::lng_gift_resale_search_none()),
				st::craftYourListEmpty),
			(st::boxRowPadding + QMargins(0, 0, 0, skip))),
		style::al_top);
	const auto wrap = market
		? AddMarketEmptyState(container, state->empty.value())
		: label;
	state->empty.value() | rpl::on_next([=](bool empty) {
		// Scroll doesn't jump up if we show before rows are cleared,
		// and we hide after rows are added.
		if (empty) {
			wrap->show(anim::type::instant);
		} else {
			crl::on_main(wrap, [=] {
				if (!state->empty.current()) {
					wrap->hide(anim::type::instant);
				}
			});
		}
	}, wrap->lifetime());
	if (market) {
		AddMarketUnlistedCaption(
			container,
			marketState,
			state->empty.value(),
			[=] {
				OpenUnlistedGifts(window, marketState, filter->current());
			});
	} else {
		label->entity()->setTryMakeSimilarLines(true);
	}
}

} // namespace

void AddResaleGiftsList(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer,
		not_null<VerticalLayout*> container,
		Data::ResaleGiftsDescriptor descriptor,
		const ResaleGiftsOptions &options,
		Fn<bool(
			std::shared_ptr<Data::UniqueGift>,
			StartOnchainCraftDeposit)> bought,
		Fn<void(int)> countChanged,
		Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused) {
	const auto session = &window->session();
	const auto giftId = descriptor.giftId;
	AddResaleList({
		.window = window,
		.peer = peer,
		.container = container,
		.options = options,
		.preloaded = std::move(descriptor),
		.load = [=](ResaleGiftsFilter filter, QString offset) {
			return Data::ResaleGiftsSlice(session, giftId, filter, offset);
		},
		.bought = std::move(bought),
		.countChanged = std::move(countChanged),
		.refused = std::move(refused),
	});
}

ResaleGiftsFilter GiftMarketFilterWithCollections(
		ResaleGiftsFilter filter,
		std::vector<uint64> ids) {
	if (!SameGiftIds(filter.giftIds, ids)) {
		RemoveAttributes(filter.attributes, {
			GiftAttributeIdType::Model,
			GiftAttributeIdType::Pattern,
		});
	}
	filter.giftIds = std::move(ids);
	return filter;
}

void ShowResaleListingBox(
		not_null<Window::SessionController*> window,
		const Info::PeerGifts::GiftTypeStars &gift,
		not_null<PeerData*> recipient,
		std::shared_ptr<const Settings::UniqueGiftCoverActions> actions) {
	window->show(Box(
		Settings::GlobalStarGiftBox,
		window->uiShow(),
		gift.info,
		Settings::StarGiftResaleInfo{
			.recipientId = recipient->id,
			.forceTon = gift.forceTon,
		},
		Settings::CreditsEntryBoxStyleOverrides(),
		std::move(actions)));
}

rpl::producer<> AddGiftMarketList(
		not_null<Window::SessionController*> window,
		not_null<VerticalLayout*> container,
		not_null<rpl::variable<ResaleGiftsFilter>*> filter,
		not_null<rpl::variable<std::vector<GiftMarketFilterRow>>*> collections,
		Fn<void(ResaleGiftsFilter, GiftMarketSearch)> apply,
		Fn<void(int)> countChanged) {
	const auto session = &window->session();
	const auto self = session->user();
	*collections = MarketCollections(session);
	auto options = LookupResaleGiftsOptions(self, false);
	options.fragmentShown = false;
	const auto market = container->lifetime().make_state<GiftMarketState>();
	market->collections = collections;
	market->apply = std::move(apply);
	market->filterByAttribute = crl::guard(container, [=](
			const Data::UniqueGift &gift,
			GiftAttributeId id,
			QString name) {
		const auto giftId = gift.initialGiftId;
		market->collection = { .id = giftId, .name = gift.title };
		market->names[int(id.type)] = { .id = id.value, .name = name };
		market->searched = {};
		const auto row = AttributeRow(gift, id.type);
		market->searched[int(id.type)] = row;
		if (id.type == GiftAttributeIdType::Backdrop) {
			market->backdrops[id.value] = row;
		}
		auto now = filter->current();
		now.giftIds = { giftId };
		now.attributes = { id };
		market->apply(std::move(now), GiftMarketSearch::Clear);
	});
	AddResaleList({
		.window = window,
		.peer = self,
		.container = container,
		.options = std::move(options),
		.load = [=](ResaleGiftsFilter value, QString offset) {
			if (!SameGiftIds(market->giftIds, value.giftIds)) {
				market->giftIds = value.giftIds;
				market->hash = std::nullopt;
				for (auto &rows : market->rows) {
					rows = std::nullopt;
				}
			}
			if (!value.giftIds.empty()) {
				value.attributesHash = market->hash.value_or(0);
			}
			return Api::ResaleGiftsMergedSlice(
				session,
				value,
				offset,
				kMarketGiftsPerPage
			) | rpl::map([=](ResaleGiftsDescriptor &&slice) {
				if (slice.attributesHash) {
					UpdateMarketCatalogue(market, slice);
				}
				return std::move(slice);
			});
		},
		.filter = filter,
		.market = market,
		.countChanged = std::move(countChanged),
	});
	return market->reloadFinished.events();
}

void ShowResaleGiftBoughtToast(
		std::shared_ptr<Main::SessionShow> show,
		not_null<PeerData*> to,
		const Data::UniqueGift &gift) {
	show->showToast({
		.title = to->isSelf() ? QString() : tr::lng_gift_sent_title(tr::now),
		.text = TextWithEntities{ (to->isSelf()
			? tr::lng_gift_sent_resale_done_self(
				tr::now,
				lt_gift,
				Data::UniqueGiftName(gift))
			: tr::lng_gift_sent_resale_done(
				tr::now,
				lt_user,
				to->shortName())),
		},
		.duration = kResaleBoughtToastDuration,
	});
}

rpl::lifetime ShowStarGiftResale(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		uint64 giftId,
		QString title,
		Fn<void()> finishRequesting) {
	const auto weak = base::make_weak(controller);
	const auto session = &controller->session();
	const auto options = LookupResaleGiftsOptions(peer, false);
	return Data::ResaleGiftsSlice(
		session,
		giftId,
		options.filter
	) | rpl::on_next([=](ResaleGiftsDescriptor &&info) {
		if (const auto onstack = finishRequesting) {
			onstack();
		}
		if (!ShouldShowResaleGifts(options, info)) {
			return;
		}
		info.title = title;
		if (const auto strong = weak.get()) {
			strong->show(Box(
				GiftResaleBox,
				strong,
				peer,
				std::move(info),
				options));
		}
	});
}

} // namespace Ui
