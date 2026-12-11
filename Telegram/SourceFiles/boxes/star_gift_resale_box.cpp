/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/star_gift_resale_box.h"

#include <ctime>
#include <chrono>

#include "base/timer.h"
#include "boxes/star_gift_box.h"
#include "boxes/star_gift_onchain_buy_box.h"
#include "boxes/star_gift_onchain_sale_box.h"
#include "boxes/transfer_gift_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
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
#include "window/window_controller.h"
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

namespace Market = Data::ExternalGiftMarket;

[[nodiscard]] Market::PreviewClock PreviewNow() {
	return {
		.unixSeconds = std::time(nullptr),
		.monotonicMilliseconds = std::chrono::duration_cast<
			std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count(),
	};
}

[[nodiscard]] Market::PreviewQuery PreviewQueryFor(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer,
		uint64 giftId,
		const ResaleGiftsFilter &filter) {
	return {
		.scope = { uint64(window->session().userId().bare), giftId },
		.session = reinterpret_cast<std::uintptr_t>(&window->session()),
		.recipientSession = reinterpret_cast<std::uintptr_t>(
			&peer->session()),
		.selfRecipient = peer->isSelf()
			&& window->window().sessionController() == window.get()
			&& !window->window().locked()
			&& !Core::App().passcodeLocked(),
		.forCraft = filter.forCraft,
		.starsOnly = filter.starsOnly,
		.tonOnly = filter.tonOnly,
		.fragmentOnly = filter.fragmentOnly,
		.attributesSelected = !filter.attributes.empty(),
		.sort = int(filter.sort),
	};
}

[[nodiscard]] Text::String ResaleTabText(QString text) {
	auto result = Text::String();
	result.setMarkedText(
		st::semiboldTextStyle,
		TextWithEntities{ text }.append(st::giftBoxResaleTabsDropdown),
		kMarkupTextOptions);
	return result;
}

[[nodiscard]] Text::String SortModeText(ResaleGiftsSort mode) {
	auto text = [&] {
		if (mode == ResaleGiftsSort::Number) {
			return Ui::Text::IconEmoji(&st::giftBoxResaleMiniNumber).append(
				tr::lng_gift_resale_number(tr::now));
		} else if (mode == ResaleGiftsSort::Price) {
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

struct ResaleTabs {
	rpl::producer<ResaleGiftsFilter> filter;
	object_ptr<RpWidget> widget;
};
[[nodiscard]] ResaleTabs MakeResaleTabs(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<const ResaleGiftsDescriptor*> data,
		rpl::producer<ResaleGiftsFilter> filter,
		const ResaleGiftsOptions &options) {
	auto widget = object_ptr<RpWidget>((QWidget*)nullptr);
	const auto raw = widget.data();

	struct Button {
		QRect geometry;
		Text::String text;
	};
	struct State {
		rpl::variable<ResaleGiftsFilter> filter;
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
	state->filter = std::move(filter);

	const auto forCraft = state->filter.current().forCraft;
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
		}
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			raw,
			st::giftBoxResaleFilter);
		const auto menu = state->menu.get();
		const auto modify = [=](Fn<void(ResaleGiftsFilter&)> modifier) {
			auto now = state->filter.current();
			modifier(now);
			state->filter = now;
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
			const auto sort = [=](ResaleGiftsSort value) {
				modify([&](ResaleGiftsFilter &filter) {
					filter.sort = value;
				});
			};
			const auto is = [&](ResaleGiftsSort value) {
				return state->filter.current().sort == value;
			};
			actionWithIcon(tr::lng_gift_resale_sort_price(tr::now), [=] {
				sort(ResaleGiftsSort::Price);
			}, &st::menuIconOrderPrice, is(ResaleGiftsSort::Price));
			actionWithIcon(tr::lng_gift_resale_sort_date(tr::now), [=] {
				sort(ResaleGiftsSort::Date);
			}, &st::menuIconOrderDate, is(ResaleGiftsSort::Date));
			actionWithIcon(tr::lng_gift_resale_sort_number(tr::now), [=] {
				sort(ResaleGiftsSort::Number);
			}, &st::menuIconOrderNumber, is(ResaleGiftsSort::Number));
			if (tonShown || starsShown || fragmentShown) {
				menu->addSeparator();
			}
			const auto current = state->filter.current();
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
			const auto now = state->filter.current().attributes;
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
		menu->popup(QCursor::pos());
	};

	state->filter.value(
	) | rpl::on_next([=](const ResaleGiftsFilter &fields) {
		auto x = st::giftBoxResaleTabsMargin.left();
		auto y = st::giftBoxResaleTabsMargin.top();

		setSelected(-1);
		state->buttons.resize(kFiltersCount);
		const auto &list = fields.attributes;
		const auto setForIndex = [&](int i, auto many, auto one) {
			const auto type = IndexToType(i);
			const auto count = ranges::count(
				list,
				type,
				&GiftAttributeId::type);
			state->buttons[i].text = ResaleTabText((count > 0)
				? many(tr::now, lt_count, count)
				: one(tr::now));
		};
		state->buttons[0].text = SortModeText(fields.sort);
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

		const auto padding = st::giftBoxTabPadding;
		for (auto &button : state->buttons) {
			const auto width = button.text.maxWidth();
			const auto height = st::giftBoxTabStyle.font->height;
			const auto r = QRect(0, 0, width, height).marginsAdded(padding);
			button.geometry = QRect(QPoint(x, y), r.size());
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
	}, raw->lifetime());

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
			for (auto i = 0, c = int(state->buttons.size()); i != c; ++i) {
				if (state->buttons[i].geometry.contains(position)) {
					setSelected(i);
					break;
				}
			}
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

	return {
		.filter = state->filter.value(),
		.widget = std::move(widget),
	};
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

	const auto withProvider = bool(
		options.getgemsSource || options.getgemsPreview);
	const auto nativeCount = [=](int count) {
		const auto text = count < 0
			? tr::lng_gift_getgems_native_unavailable(tr::now)
			: count
			? tr::lng_gift_resale_count(tr::now, lt_count, count)
			: tr::lng_gift_resale_count_none(tr::now);
		return withProvider
			? tr::lng_gift_getgems_native_label(tr::now) + u" · "_q + text
			: text;
	};
	const auto countLabel = titleWrap->add(
		object_ptr<Ui::FlatLabel>(
			titleWrap,
			nativeCount(options.nativeUnavailable ? -1 : descriptor.count),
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
		[=](int count) { countLabel->setText(nativeCount(count)); });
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

void AddResaleGiftsList(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer,
		not_null<VerticalLayout*> container,
		Data::ResaleGiftsDescriptor descriptor,
		const ResaleGiftsOptions &options,
		Fn<bool(std::shared_ptr<Data::UniqueGift>)> bought,
		Fn<void(int)> countChanged,
		Fn<bool(std::shared_ptr<Data::UniqueGift>)> refused) {
	const auto forCraft = options.filter.forCraft;
	struct State {
		rpl::event_stream<> updated;
		ResaleGiftsDescriptor data;
		rpl::variable<ResaleGiftsFilter> filter;
		rpl::variable<bool> empty = true;
		rpl::lifetime loading;
		OnchainBuyMemory onchainMemory;
		base::flat_set<QString> acceptedOnchainSlugs;
		int lastMinHeight = 0;
	};
	const auto state = container->lifetime().make_state<State>();
	state->filter = options.filter;
	state->data = std::move(descriptor);
	PrepareResaleAttributes(state->data, forCraft);

	auto tabs = MakeResaleTabs(
		window->uiShow(),
		&state->data,
		state->filter.value(),
		options);
	state->filter = std::move(tabs.filter);
	if (forCraft) {
		const auto skip = st::giftBoxResaleTabsMargin.top()
			- st::giftBoxTabsMargin.bottom();
		const auto wrap = container->add(object_ptr<PaddingWrap<>>(
			container,
			std::move(tabs.widget),
			QMargins(0, 0, 0, skip)));
		wrap->paintOn([=](QPainter &p) {
			p.fillRect(wrap->rect(), st::windowBgOver);
		});
	} else {
		container->add(std::move(tabs.widget));
	}

	// An external advert must never enter the native invoice or craft list.
	if (options.getgemsSource || options.getgemsPreview) {
		const auto openingQuery = PreviewQueryFor(
			window,
			peer,
			state->data.giftId,
			state->filter.current());
		if (Market::AllowedPreview(openingQuery)) {
			const auto weak = base::make_weak(window);
			const auto query = [=] {
				const auto strong = weak.get();
				if (!strong
					|| strong->window().sessionController() != strong
					|| strong->window().locked()
					|| Core::App().passcodeLocked()
					|| state->filter.current() != options.filter
					|| state->data.giftId != openingQuery.scope.collection
					|| reinterpret_cast<std::uintptr_t>(&strong->session())
						!= openingQuery.session
					|| uint64(strong->session().userId().bare)
						!= openingQuery.scope.account) {
					return Market::PreviewQuery{};
				}
				return openingQuery;
			};
			const auto coordinator = options.getgemsPreview
				? options.getgemsPreview
				: std::make_shared<Market::PreviewCoordinator>();
			const auto preview = container->add(
				object_ptr<VerticalLayout>(container));
			const auto closeHandle = [=] {
				auto closed = coordinator->takeClosedView();
				if (closed && options.getgemsSource.close) {
					options.getgemsSource.close(
						closed->scope,
						std::move(closed->handle));
				}
			};
			preview->lifetime().add([coordinator, closeHandle] {
				coordinator->cancel();
				closeHandle();
			});
			const auto label = preview->add(
				object_ptr<FlatLabel>(
					preview,
					tr::lng_gift_getgems_loading(),
					st::craftYourListEmpty),
				st::boxRowPadding);
			const auto rowsLayout = preview->add(
				object_ptr<VerticalLayout>(preview));
			const auto more = preview->add(
				object_ptr<RoundButton>(
					preview,
					tr::lng_gift_getgems_more(),
					st::defaultActiveButton),
				st::boxRowPadding);
			more->hide();
			const auto rowLabels = preview->lifetime().make_state<
				std::vector<not_null<FlatLabel*>>>();
			const auto invalidated = preview->lifetime().make_state<bool>(
				false);
			const auto sourceLifetime = preview->lifetime().make_state<
				rpl::lifetime>();
			const auto expiryTimer = preview->lifetime().make_state<
				base::Timer>();
			const auto clearRows = [=] {
				for (const auto &row : *rowLabels) {
					row->setText(QString());
					row->setAccessibleName(QString());
					row->setAccessibleDescription(QString());
					row->hide();
				}
				rowLabels->clear();
				more->hide();
			};
			const auto hide = [=] {
				if (std::exchange(*invalidated, true)) return;
				coordinator->cancel();
				expiryTimer->cancel();
				sourceLifetime->destroy();
				clearRows();
				label->setText(QString());
				preview->hide();
				closeHandle();
			};
			const auto refresh = [=] {
				if (*invalidated) return;
				const auto current = query();
				const auto now = PreviewNow();
				if (const auto catalog = coordinator->visible(current, now)) {
					const auto loading = coordinator->pending(current, now);
					const auto count = int(catalog->rows.size());
					const auto countText = tr::lng_gift_getgems_preview_count(
						tr::now,
						lt_count,
						count);
					const auto suffix = loading
						? tr::lng_gift_getgems_loading(tr::now)
						: coordinator->capped()
						? tr::lng_gift_getgems_capped(tr::now)
						: coordinator->complete()
						? (count
							? tr::lng_gift_getgems_complete(tr::now)
							: tr::lng_gift_getgems_empty(tr::now))
						: QString();
					label->setText(suffix.isEmpty()
						? countText
						: countText + u"\n"_q + suffix);
					for (auto i = rowLabels->size();
						i < catalog->rows.size();
						++i) {
						const auto &row = catalog->rows[i];
						const auto raw = rowsLayout->add(
							object_ptr<FlatLabel>(
								rowsLayout,
								tr::lng_gift_getgems_preview_row(
									lt_gift,
									rpl::single(QString::fromStdString(
										Market::DisplayIdentity(row.gift))),
									lt_price,
									rpl::single(QString::fromStdString(
										Market::DisplayNanoAmount(
											row.price)))),
								st::craftYourListEmpty),
							st::boxRowPadding);
						raw->setAccessibleDescription(
							QString::fromStdString(row.gift));
						rowLabels->push_back(raw);
					}
					more->setVisible(!loading
						&& coordinator->hasMore()
						&& bool(options.getgemsSource));
				} else if (!Market::AllowedPreview(current)) {
					hide();
				} else if (!coordinator->pending(current, now)) {
					clearRows();
					label->setText(tr::lng_gift_getgems_unavailable(tr::now));
					expiryTimer->cancel();
					sourceLifetime->destroy();
					closeHandle();
				}
			};
			const auto load = [=](Market::PreviewTicket ticket) {
				sourceLifetime->destroy();
				options.getgemsSource.load(
					ticket.query.scope,
					ticket.handle,
					ticket.continuation
				) | rpl::take(1) | rpl::on_next(
					crl::guard(
						preview,
						[=](std::optional<Market::CatalogWindow> result) {
							if (!result
								|| !coordinator->accept(
										ticket,
										query(),
										std::move(*result),
										PreviewNow())) {
								coordinator->fail(ticket);
							}
							refresh();
						}),
					*sourceLifetime);
			};
			more->setClickedCallback(crl::guard(preview, [=] {
				if (*invalidated || !options.getgemsSource) return;
				if (const auto ticket = coordinator->next(
						query(),
						PreviewNow())) {
					more->hide();
					load(*ticket);
				}
				refresh();
			}));
			state->filter.changes() | rpl::on_next(hide, preview->lifetime());
			window->window().sessionControllerValue() | rpl::on_next([=](
					Window::SessionController *current) {
				if (current != window.get()) {
					hide();
				}
			}, preview->lifetime());
			Core::App().passcodeLockValue() | rpl::on_next([=](bool locked) {
				if (locked) hide();
			}, preview->lifetime());
			QObject::connect(
				qApp,
				&QGuiApplication::applicationStateChanged,
				preview,
				[=](Qt::ApplicationState state) {
					if (state == Qt::ApplicationActive
						&& !preview->isHidden()) {
						refresh();
					}
				});
			if (!*invalidated) {
				expiryTimer->setCallback(refresh);
				expiryTimer->callEach(crl::time(250));
				if (options.getgemsPreview) {
					refresh();
				} else if (const auto ticket = coordinator->begin(
						query(),
						PreviewNow())) {
					load(*ticket);
				} else {
					hide();
				}
			}
		}
	}

	const auto session = &window->session();
	const auto refreshNative = [=](ResaleGiftsFilter value) {
		state->data.offset = QString();
		state->loading = ResaleGiftsSlice(
			session,
			state->data.giftId,
			value,
			QString()
		) | rpl::on_next([=](ResaleGiftsDescriptor &&slice) {
			state->loading.destroy();
			const auto valid = slice.giftId == state->data.giftId;
			if (valid) {
				PrepareResaleAttributes(slice, forCraft);
				state->data = std::move(slice);
			} else {
				state->data.list.clear();
				state->data.count = 0;
			}
			if (state->data.list.empty()) {
				state->data.offset.clear();
			}
			if (countChanged) {
				countChanged(!valid
					&& (options.getgemsSource || options.getgemsPreview)
					? -1
					: state->data.count);
			}
			state->updated.fire({});
		});
	};
	state->filter.changes(
	) | rpl::on_next(refreshNative, container->lifetime());
	if (options.retryNativeOnOpen) {
		refreshNative(state->filter.current());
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
		} else if (action == Action::Transfer
			|| !Data::UniqueGiftOnSale(*i->unique)) {
			state->data.list.erase(i);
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
					bought);
				return;
			}
			const auto done = crl::guard(container, [=](bool ok) {
				if (ok) {
					bought(unique);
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
		state->empty = result.list.empty();
		return result;
	});
	const auto loadMore = [=] {
		if (!state->data.offset.isEmpty()
			&& !state->loading) {
			state->loading = ResaleGiftsSlice(
				&peer->session(),
				state->data.giftId,
				state->filter.current(),
				state->data.offset
			) | rpl::on_next([=](ResaleGiftsDescriptor &&slice) {
				state->loading.destroy();
				state->data.offset = slice.list.empty()
					? QString()
					: slice.offset;
				state->data.list.insert(
					end(state->data.list),
					std::make_move_iterator(begin(slice.list)),
					std::make_move_iterator(end(slice.list)));
				state->updated.fire({});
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
					: (options.getgemsSource || options.getgemsPreview)
					? tr::lng_gift_getgems_native_empty()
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
		Fn<void()> finishRequesting,
		GetgemsPreviewSource getgemsSource) {
	const auto weak = base::make_weak(controller);
	const auto session = &controller->session();
	auto options = LookupResaleGiftsOptions(peer, false);
	const auto openingQuery = getgemsSource
		? PreviewQueryFor(controller, peer, giftId, options.filter)
		: Market::PreviewQuery{};
	if (Market::AllowedPreview(openingQuery)) {
		options.getgemsSource = std::move(getgemsSource);
	}
	auto lifetime = rpl::lifetime();
	const auto finish = [finishRequesting] {
		if (const auto onstack = finishRequesting) {
			onstack();
		}
	};
	if (!options.getgemsSource) {
		Data::ResaleGiftsSlice(
			session,
			giftId,
			options.filter
		) | rpl::on_next([=](ResaleGiftsDescriptor &&info) {
			finish();
			if (ShouldShowResaleGifts(options, info)) {
				info.title = title;
				if (const auto strong = weak.get()) {
					strong->show(Box(
						GiftResaleBox,
						strong,
						peer,
						std::move(info),
						options));
				}
			}
		}, lifetime);
		return lifetime;
	}
	struct Preflight {
		rpl::lifetime loading;
		base::Timer timer;
		Market::OpeningCompletion opening;
		Market::OpeningPhase nativePhase = Market::OpeningPhase::Pending;
		Market::OpeningPhase providerPhase = Market::OpeningPhase::Pending;
		std::optional<ResaleGiftsDescriptor> native;
		std::shared_ptr<Market::PreviewCoordinator> preview
			= std::make_shared<Market::PreviewCoordinator>();
	};
	const auto preflight = std::make_shared<Preflight>();
	const auto weakState = std::weak_ptr<Preflight>(preflight);
	const auto closePreview = [source = options.getgemsSource](
			const auto &preview) {
		preview->cancel();
		auto closed = preview->takeClosedView();
		if (source.close && closed) source.close(
			closed->scope,
			std::move(closed->handle));
	};
	lifetime.add([preflight, closePreview] {
		if (preflight->opening.finish()) {
			closePreview(preflight->preview);
		}
		preflight->timer.cancel();
		preflight->loading.destroy();
	});
	const auto query = [=] {
		const auto window = weak.get();
		if (!window
			|| window->window().sessionController() != window
			|| window->window().locked()
			|| Core::App().passcodeLocked()
			|| reinterpret_cast<std::uintptr_t>(&window->session())
				!= openingQuery.session
			|| uint64(window->session().userId().bare)
				!= openingQuery.scope.account) {
			return Market::PreviewQuery{};
		}
		return openingQuery;
	};
	const auto complete = [=](
			const std::shared_ptr<Preflight> &state,
			Market::OpeningAction action) {
		if (action == Market::OpeningAction::Wait
			|| !state->opening.finish()) return;
		auto withPreview = options;
		const auto keepPreview = state->providerPhase
			!= Market::OpeningPhase::Pending
			&& (action == Market::OpeningAction::Native
				|| action == Market::OpeningAction::Provider);
		if (keepPreview) withPreview.getgemsPreview = state->preview;
		else closePreview(state->preview);
		state->timer.cancel();
		state->loading.destroy();
		auto info = state->native
			? std::move(*state->native)
			: ResaleGiftsDescriptor{};
		if (action == Market::OpeningAction::Provider
			&& (!info.giftId
				|| state->nativePhase == Market::OpeningPhase::Pending)) {
			info.giftId = giftId;
			withPreview.nativeUnavailable = true;
			withPreview.retryNativeOnOpen = state->nativePhase
				== Market::OpeningPhase::Pending;
		}
		info.title = title;
		finish();
		if (const auto strong = weak.get();
				strong && Market::AllowedPreview(query())) {
			if (action == Market::OpeningAction::Native
				|| (action == Market::OpeningAction::Provider
					&& Market::ShouldOpenPreview(
						false,
						state->preview.get(),
						query(),
						PreviewNow()))) {
				strong->show(Box(
					GiftResaleBox,
					strong,
					peer,
					std::move(info),
					withPreview));
				return;
			}
		}
		if (keepPreview) closePreview(state->preview);
	};
	preflight->timer.setCallback([=] {
		if (const auto state = weakState.lock();
				state && !state->opening.finished()) {
			complete(state, Market::OpeningAction::Nothing);
		}
	});
	preflight->timer.callOnce(crl::time(5000));
	controller->window().sessionControllerValue(
	) | rpl::on_next([=](Window::SessionController *current) {
		if (current != controller.get()) {
			if (const auto state = weakState.lock()) complete(
				state,
				Market::OpeningAction::Nothing);
		}
	}, preflight->loading);
	Core::App().passcodeLockValue() | rpl::on_next([=](bool locked) {
		if (locked) {
			if (const auto state = weakState.lock()) complete(
				state,
				Market::OpeningAction::Nothing);
		}
	}, preflight->loading);
	if (preflight->opening.finished()) return lifetime;
	Data::ResaleGiftsSlice(
		session,
		giftId,
		options.filter
	) | rpl::take(1) | rpl::on_next([=](ResaleGiftsDescriptor &&info) {
		const auto state = weakState.lock();
		if (!state || state->opening.finished()) return;
		const auto bound = info.giftId == giftId;
		state->nativePhase = !bound ? Market::OpeningPhase::Failed
			: ShouldShowResaleGifts(options, info)
			? Market::OpeningPhase::Available
			: Market::OpeningPhase::Empty;
		if (bound) state->native = std::move(info);
		complete(state, state->opening.updateNative(state->nativePhase));
	}, preflight->loading);
	if (preflight->opening.finished()) return lifetime;
	if (const auto ticket = preflight->preview->begin(
			query(),
			PreviewNow())) {
		options.getgemsSource.load(
			ticket->query.scope,
			{},
			{}
		) | rpl::take(1) | rpl::on_next([=](
				std::optional<Market::CatalogWindow> result) {
			const auto state = weakState.lock();
			if (!state || state->opening.finished()) return;
			const auto current = query();
			const auto now = PreviewNow();
			if (!result
				|| !state->preview->accept(
					*ticket,
					current,
					std::move(*result),
					now)) {
				state->preview->fail(*ticket);
				state->providerPhase = Market::OpeningPhase::Failed;
			} else {
				state->providerPhase = Market::ShouldOpenPreview(
					false,
					state->preview.get(),
					current,
					now)
					? Market::OpeningPhase::Available
					: Market::OpeningPhase::Empty;
			}
			complete(
				state,
				state->opening.updateProvider(state->providerPhase));
		}, preflight->loading);
	} else {
		preflight->providerPhase = Market::OpeningPhase::Failed;
		complete(
			preflight,
			preflight->opening.updateProvider(preflight->providerPhase));
	}
	return lifetime;
}

} // namespace Ui
