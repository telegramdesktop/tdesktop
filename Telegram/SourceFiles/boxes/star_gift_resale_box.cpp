/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/star_gift_resale_box.h"

#include "api/api_premium.h"
#include "boxes/gift_market_filter_box.h"
#include "boxes/star_gift_box.h"
#include "boxes/star_gift_onchain_buy_box.h"
#include "boxes/star_gift_onchain_sale_box.h"
#include "boxes/transfer_gift_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_star_gift.h"
#include "data/data_user.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "menu/gift_resale_filter.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "wallet/wallet_session.h"
#include "window/window_session_controller.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_credits.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtWidgets/QApplication>

namespace Ui {
namespace {

constexpr auto kFiltersCount = 4;
constexpr auto kResaleBoughtToastDuration = 4 * crl::time(1000);

using Data::GiftAttributeId;
using Data::GiftAttributeIdType;
using Data::ResaleGiftsSort;
using Data::ResaleGiftsFilter;
using Data::ResaleGiftsDescriptor;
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

[[nodiscard]] QString CollectionsTabText(
		const std::vector<uint64> &ids,
		const std::vector<GiftMarketFilterRow> &collections) {
	if (ids.empty()) {
		return tr::lng_gift_market_collection(tr::now);
	} else if (ids.size() == 1) {
		const auto i = ranges::find(
			collections,
			ids.front(),
			&GiftMarketFilterRow::id);
		if (i != end(collections)) {
			const auto &padding = st::giftBoxTabPadding;
			const auto &arrows = st::giftMarketArrows;
			const auto available = st::boxWideWidth / 3
				- padding.left()
				- padding.right()
				- arrows.padding.left()
				- arrows.icon.width()
				- arrows.padding.right();
			return st::giftBoxTabStyle.font->elided(i->name, available);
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
					.stars = gift.info.starsResellMin,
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
		.rows = std::move(rows),
		.chosen = std::move(chosen),
		.limit = limit,
		.limitError = tr::lng_gift_market_collections_limit(
			tr::now,
			lt_count,
			limit),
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

[[nodiscard]] object_ptr<RpWidget> MakeResaleTabs(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<const ResaleGiftsDescriptor*> data,
		const ResaleGiftsOptions &options,
		not_null<rpl::variable<ResaleGiftsFilter>*> filter,
		Fn<void(std::vector<uint64>)> applyCollections) {
	auto widget = object_ptr<RpWidget>((QWidget*)nullptr);
	const auto raw = widget.data();

	struct Button {
		QRect geometry;
		Text::String text;
	};
	struct State {
		rpl::variable<std::vector<GiftMarketFilterRow>> collections;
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
	const auto market = (applyCollections != nullptr);
	if (market) {
		state->collections = MarketCollections(&show->session());
	}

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

	static constexpr auto IndexToType = [](int index) {
		Expects(index > 0 && index < 4);

		return (index == 1)
			? GiftAttributeIdType::Model
			: (index == 2)
			? GiftAttributeIdType::Backdrop
			: GiftAttributeIdType::Pattern;
	};

	const auto setSelected = [=](int index) {
		const auto was = (state->selected >= 0);
		const auto now = (index >= 0);
		state->selected = index;
		if (was != now) {
			raw->setCursor(now ? style::cur_pointer : style::cur_default);
		}
	};
	const auto showMenu = [=](int index) {
		if (state->menu) {
			return;
		} else if (market && index == 1) {
			ShowCollectionsBox(
				show,
				state->collections.value(),
				filter->current().giftIds,
				applyCollections);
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
			const auto addSort = [&](
					QString text,
					ResaleGiftsSort value,
					not_null<const style::icon*> icon) {
				actionWithIcon(text, [=] {
					modify([&](ResaleGiftsFilter &filter) {
						filter.sort = value;
					});
				}, icon, current.sort == value);
			};
			if (market) {
				addSort(
					tr::lng_gift_market_sort_newest(tr::now),
					ResaleGiftsSort::Date,
					&st::menuIconOrderDate);
				addSort(
					tr::lng_gift_market_sort_price_asc(tr::now),
					ResaleGiftsSort::Price,
					&st::menuIconOrderPrice);
				addSort(
					tr::lng_gift_market_sort_price_desc(tr::now),
					ResaleGiftsSort::PriceDescending,
					&st::menuIconOrderPrice);
				addSort(
					tr::lng_gift_market_sort_number(tr::now),
					ResaleGiftsSort::Number,
					&st::menuIconOrderNumber);
			} else {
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
			const auto type = IndexToType(index);
			const auto has = ranges::contains(
				now,
				type,
				&GiftAttributeId::type);
			if (has) {
				actionWithIcon(tr::lng_gift_resale_filter_all(tr::now), [=] {
					modify([&](ResaleGiftsFilter &filter) {
						auto &list = filter.attributes;
						for (auto i = begin(list); i != end(list);) {
							if (i->type == type) {
								i = list.erase(i);
							} else {
								++i;
							}
						}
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

		state->buttons.resize(market ? 2 : kFiltersCount);
		const auto &list = fields.attributes;
		const auto setForIndex = [&](int i, auto many, auto one) {
			const auto type = IndexToType(i);
			const auto count = ranges::count(
				list,
				type,
				&GiftAttributeId::type);
			state->buttons[i].text = ResaleTabText(
				((count > 0)
					? many(tr::now, lt_count, count)
					: one(tr::now)),
				st::giftBoxResaleTabsDropdown);
		};
		state->buttons[0].text = SortModeText(fields.sort);
		if (market) {
			state->buttons[1].text = ResaleTabText(
				CollectionsTabText(
					fields.giftIds,
					state->collections.current()),
				st::giftMarketArrows);
		} else {
			setForIndex(
				1,
				tr::lng_gift_resale_models,
				tr::lng_gift_resale_model);
			setForIndex(
				2,
				tr::lng_gift_resale_backdrops,
				tr::lng_gift_resale_backdrop);
			setForIndex(
				3,
				tr::lng_gift_resale_symbols,
				tr::lng_gift_resale_symbol);
		}

		const auto padding = st::giftBoxTabPadding;
		for (auto i = 0, c = int(state->buttons.size()); i != c; ++i) {
			auto &button = state->buttons[i];
			const auto width = button.text.maxWidth();
			const auto height = st::giftBoxTabStyle.font->height;
			const auto r = QRect(0, 0, width, height).marginsAdded(padding);
			const auto geometry = QRect(QPoint(x, y), r.size());
			if (i == state->selected && button.geometry != geometry) {
				setSelected(-1);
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
	rpl::merge(
		filter->value(
		) | rpl::map([](ResaleGiftsFilter value) {
			value.query = QString();
			return value;
		}) | rpl::distinct_until_changed() | rpl::to_empty,
		state->collections.changes() | rpl::to_empty
	) | rpl::on_next(refreshButtons, raw->lifetime());

	rpl::combine(
		raw->widthValue(),
		state->fullWidth.value()
	) | rpl::on_next([=](int outer, int inner) {
		state->scrollMax = std::max(0, inner - outer);
	}, raw->lifetime());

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
			const auto position = me->pos() + scroll();
			auto selected = -1;
			for (auto i = 0, c = int(state->buttons.size()); i != c; ++i) {
				if (state->buttons[i].geometry.contains(position)) {
					selected = i;
					break;
				}
			}
			setSelected(selected);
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
			state->pressed = state->selected;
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
			if (!dragx && pressed >= 0 && state->selected == pressed) {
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
			(descriptor.count
				? tr::lng_gift_resale_count(
					tr::now,
					lt_count,
					descriptor.count)
				: tr::lng_gift_resale_count_none(tr::now)),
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
			countLabel->setText(count
				? tr::lng_gift_resale_count(
					tr::now,
					lt_count,
					count)
				: tr::lng_gift_resale_count_none(tr::now));
		});
}

} // namespace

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
	Fn<void(std::vector<uint64>)> applyCollections;
	Fn<bool(
		std::shared_ptr<Data::UniqueGift>,
		StartOnchainCraftDeposit)> bought;
	Fn<void(int)> countChanged;
	Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused;
};

void AddResaleList(ResaleListArgs &&args) {
	const auto window = args.window;
	const auto peer = args.peer;
	const auto container = args.container;
	const auto &options = args.options;
	const auto load = std::move(args.load);
	const auto applyCollections = std::move(args.applyCollections);
	const auto market = (applyCollections != nullptr);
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
		bool loaded = false;
	};
	const auto state = container->lifetime().make_state<State>();
	const auto filter = args.filter ? args.filter : &state->filter;
	*filter = options.filter;
	state->data = std::move(args.preloaded).value_or(
		ResaleGiftsDescriptor());
	state->loaded = preloaded;
	PrepareResaleAttributes(state->data, forCraft);

	auto tabs = MakeResaleTabs(
		window->uiShow(),
		&state->data,
		options,
		filter,
		applyCollections);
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
	const auto reload = [=](ResaleGiftsFilter value) {
		state->data.offset = QString();
		if (market) {
			state->loaded = false;
			state->data.list.clear();
			state->updated.fire({});
		}
		state->loading = load(
			value,
			QString()
		) | rpl::on_next_done([=](ResaleGiftsDescriptor &&slice) {
			state->loading.destroy();
			state->loaded = true;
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
		}, [=] {
			state->loading.destroy();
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
	auto customHandler = Fn<void(Descriptor)>();
	if (bought) {
		using StarGift = Info::PeerGifts::GiftTypeStars;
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
	}

	auto gifts = rpl::single(
		rpl::empty
	) | rpl::then(
		state->updated.events() | rpl::type_erased
	) | rpl::map([=] {
		auto result = GiftsDescriptor();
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
	const auto wrap = container->add(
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
	wrap->entity()->setTryMakeSimilarLines(true);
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

void AddGiftMarketList(
		not_null<Window::SessionController*> window,
		not_null<VerticalLayout*> container,
		not_null<rpl::variable<ResaleGiftsFilter>*> filter,
		Fn<void(std::vector<uint64>)> applyCollections) {
	const auto session = &window->session();
	const auto self = session->user();
	auto options = LookupResaleGiftsOptions(self, false);
	options.filter.sort = ResaleGiftsSort::Date;
	options.fragmentShown = false;
	AddResaleList({
		.window = window,
		.peer = self,
		.container = container,
		.options = std::move(options),
		.load = [=](ResaleGiftsFilter value, QString offset) {
			return Api::ResaleGiftsMergedSlice(session, value, offset);
		},
		.filter = filter,
		.applyCollections = std::move(applyCollections),
	});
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
