/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_gift_market.h"

#include "base/event_filter.h"
#include "base/timer.h"
#include "boxes/gift_market_filter_box.h"
#include "boxes/gift_market_recent.h"
#include "boxes/star_gift_resale_box.h"
#include "data/components/credits.h"
#include "data/data_user.h"
#include "info/channel_statistics/earn/earn_icons.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "main/main_session.h"
#include "settings/sections/settings_credits.h"
#include "settings/settings_common_session.h"
#include "ui/controls/chat_service_checkbox.h"
#include "ui/controls/ton_common.h"
#include "ui/delayed_activation.h"
#include "ui/effects/panel_animation.h"
#include "ui/text/custom_emoji_helper.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/abstract_button.h"
#include "ui/search_field_controller.h"
#include "ui/vertical_list.h"
#include "wallet/wallet_fiat.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "window/window_session_controller.h"

#include "styles/style_credits.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

#include <QtCore/QCoreApplication>

namespace Settings {
namespace {

void SetStarsOnly(
		Data::ResaleGiftsFilter &filter,
		bool starsOnly,
		bool bothOffered) {
	// The server omits some listings when neither flag is sent.
	filter.starsOnly = starsOnly || bothOffered;
	filter.tonOnly = !starsOnly && bothOffered;
}

class GiftMarket final : public Section<GiftMarket> {
public:
	GiftMarket(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;
	[[nodiscard]] rpl::producer<QString> subtitle() override;
	void setInnerFocus() override;

	[[nodiscard]] base::weak_qptr<Ui::RpWidget> createPinnedToTop(
		not_null<QWidget*> parent) override;
	[[nodiscard]] base::weak_qptr<Ui::RpWidget> createPinnedToBottom(
		not_null<Ui::RpWidget*> parent) override;
	bool paintOuter(
		not_null<QWidget*> outer,
		int maxVisibleHeight,
		QRect clip) override;

private:
	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override;
	void setQuery(const QString &query);
	void applyFilter(
		Data::ResaleGiftsFilter filter,
		Ui::GiftMarketSearch search);

	const not_null<Ui::VerticalLayout*> _container;
	rpl::variable<Data::ResaleGiftsFilter> _filter;
	rpl::variable<std::vector<Ui::GiftMarketFilterRow>> _collections;
	rpl::variable<QString> _subtitle;
	rpl::producer<> _reloadFinished;
	std::unique_ptr<Ui::SearchFieldController> _searchController;
	QPointer<Ui::InputField> _searchField;
	base::Timer _searchTimer;
	int _visibleTop = 0;
	int _visibleHeight = 0;
	bool _searchActive = true;
	base::unique_qptr<Ui::RpWidget> _searchRow;
	base::unique_qptr<Ui::Checkbox> _starsOnly;

};

GiftMarket::GiftMarket(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller)
, _container(Ui::CreateChild<Ui::VerticalLayout>(this))
, _subtitle(tr::lng_contacts_loading(tr::now))
, _searchTimer([=] { setQuery(_searchController->query().trimmed()); }) {
	_reloadFinished = Ui::AddGiftMarketList(
		controller,
		_container,
		&_filter,
		&_collections,
		crl::guard(this, [=](
				Data::ResaleGiftsFilter filter,
				Ui::GiftMarketSearch search) {
			if (search == Ui::GiftMarketSearch::Keep) {
				Ui::RememberGiftMarketCollections(
					&controller->session(),
					_filter.current().giftIds,
					filter.giftIds);
			}
			applyFilter(std::move(filter), search);
		}),
		crl::guard(this, [=](int count) {
			_subtitle = Ui::GiftResaleCountText(count);
		}));

	_filter.changes(
	) | rpl::on_next([=] {
		_subtitle = QString();
	}, lifetime());

	widthValue(
	) | rpl::on_next([=](int width) {
		_container->resizeToWidth(width);
	}, _container->lifetime());

	_container->heightValue(
	) | rpl::on_next([=](int height) {
		if (height < _visibleHeight) {
			RevealWidget(_container);
		}
		resize(width(), std::max(height, _visibleHeight));
		setChildVisibleTopBottom(
			_container,
			_visibleTop,
			_visibleTop + _visibleHeight);
	}, _container->lifetime());
}

rpl::producer<QString> GiftMarket::title() {
	return tr::lng_settings_gift_market();
}

rpl::producer<QString> GiftMarket::subtitle() {
	return _subtitle.value();
}

void GiftMarket::setInnerFocus() {
	if (_searchField && _searchActive) {
		_searchField->setFocus();
	} else {
		setFocus();
	}
}

void GiftMarket::setQuery(const QString &query) {
	auto filter = _filter.current();
	filter.query = query;
	_filter = std::move(filter);
}

void GiftMarket::applyFilter(
		Data::ResaleGiftsFilter filter,
		Ui::GiftMarketSearch search) {
	_searchTimer.cancel();
	_searchActive = false;
	if (search == Ui::GiftMarketSearch::Keep) {
		filter.query = _searchController->query().trimmed();
		_filter = std::move(filter);
		return;
	}
	filter.query = QString();
	_filter.force_assign(std::move(filter));
	if (_searchField) {
		_searchField->setText(QString());
	}
}

base::weak_qptr<Ui::RpWidget> GiftMarket::createPinnedToTop(
		not_null<QWidget*> parent) {
	const auto &st = st::infoLayerMediaSearch;
	_searchController = std::make_unique<Ui::SearchFieldController>(
		QString());
	_searchRow = Ui::CreateSearchFieldRow(parent, st);
	const auto row = _searchRow.get();
	const auto field = _searchController->createField(
		row,
		st.field).release();
	_searchField = field;
	field->setPlaceholder(tr::lng_gift_market_search());
	field->show();

	const auto cancel = Ui::CreateChild<Ui::CrossButton>(
		row,
		st.fieldCancel);
	cancel->setAccessibleName(tr::lng_sr_clear_search(tr::now));

	_searchController->queryChanges(
	) | rpl::on_next([=](const QString &query) {
		if (query.trimmed().isEmpty()) {
			_searchTimer.cancel();
			setQuery(QString());
		} else {
			_searchTimer.callOnce(AutoSearchTimeout);
		}
	}, row->lifetime());

	field->submits(
	) | rpl::on_next([=] {
		_searchTimer.cancel();
		setQuery(_searchController->query().trimmed());
	}, row->lifetime());

	field->focusedChanges(
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		_searchActive = true;
	}, row->lifetime());

	const auto options = Ui::LookupResaleGiftsOptions(
		controller()->session().user(),
		false);
	const auto bothCurrencies = options.starsShown && options.tonShown;
	const auto currencyChosen = [
		starsOnly = options.filter.starsOnly,
		tonOnly = options.filter.tonOnly
	](const Data::ResaleGiftsFilter &filter) {
		return (filter.starsOnly != filter.tonOnly)
			&& (filter.starsOnly != starsOnly || filter.tonOnly != tonOnly);
	};
	const auto hasFilters = [=](const Data::ResaleGiftsFilter &filter) {
		return !filter.giftIds.empty()
			|| !filter.attributes.empty()
			|| currencyChosen(filter);
	};

	rpl::combine(
		_searchController->queryValue(),
		_filter.value() | rpl::map(hasFilters)
	) | rpl::on_next([=](const QString &query, bool filtered) {
		cancel->toggle(!query.isEmpty() || filtered, anim::type::normal);
	}, row->lifetime());

	_filter.changes(
	) | rpl::on_next([=](const Data::ResaleGiftsFilter &filter) {
		cancel->setLoadingAnimation(
			!filter.query.isEmpty() || hasFilters(filter));
	}, row->lifetime());

	std::move(
		_reloadFinished
	) | rpl::on_next([=] {
		cancel->setLoadingAnimation(false);
		_subtitle = QString();
	}, row->lifetime());

	cancel->setClickedCallback([=] {
		if (!cancel->toggled()) {
			return;
		}
		auto filter = _filter.current();
		if (!hasFilters(filter)
			|| (field->hasFocus() && !field->getLastText().isEmpty())) {
			field->setText(QString());
			return;
		}
		filter.giftIds.clear();
		filter.attributes.clear();
		if (currencyChosen(filter)) {
			SetStarsOnly(filter, false, bothCurrencies);
		}
		applyFilter(std::move(filter), Ui::GiftMarketSearch::Clear);
		setFocus();
	});

	row->widthValue(
	) | rpl::on_next([=, &st](int width) {
		const auto left = st.padding.left() + st.fieldIconSkip;
		field->setGeometryToLeft(
			left,
			st.padding.top(),
			width - left - cancel->width(),
			field->height());
		cancel->moveToRight(0, 0, width);
	}, row->lifetime());

	row->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseButtonPress);
	}) | rpl::on_next([=] { field->setFocus(); }, row->lifetime());

	Ui::SetupGiftMarketRecent({
		.session = &controller()->session(),
		.row = row,
		.field = field,
		.collections = _collections.value(),
		.search = [=](const QString &query) {
			_searchTimer.cancel();
			auto filter = _filter.current();
			filter.query = query;
			_filter.force_assign(std::move(filter));
		},
		.collection = [=](uint64 id) {
			_searchTimer.cancel();
			_searchActive = false;
			auto filter = Ui::GiftMarketFilterWithCollections(
				_filter.current(),
				{ id });
			filter.query = QString();
			_filter.force_assign(std::move(filter));
			setFocus();
			field->setText(QString());
		},
	});

	row->show();
	return base::make_weak(row);
}

base::weak_qptr<Ui::RpWidget> GiftMarket::createPinnedToBottom(
		not_null<Ui::RpWidget*> parent) {
	const auto self = controller()->session().user();
	const auto options = Ui::LookupResaleGiftsOptions(self, false);
	if (!options.starsShown) {
		return nullptr;
	}
	const auto starsOnly = [](const Data::ResaleGiftsFilter &filter) {
		return filter.starsOnly && !filter.tonOnly;
	};
	_starsOnly.reset(Ui::MakeChatServiceCheckbox(
		parent.get(),
		tr::lng_gift_market_stars_only(tr::now),
		st::giftMarketStarsOnly,
		st::giftMarketStarsOnlyCheck,
		starsOnly(_filter.current()),
		[] { return st::historyToDownBg->c; }).release());
	const auto checkbox = _starsOnly.get();

	_filter.changes(
	) | rpl::map(starsOnly) | rpl::on_next([=](bool checked) {
		checkbox->setChecked(
			checked,
			Ui::Checkbox::NotifyAboutChange::DontNotify);
	}, checkbox->lifetime());

	const auto tonShown = options.tonShown;
	checkbox->checkedChanges(
	) | rpl::on_next([=](bool checked) {
		auto filter = _filter.current();
		SetStarsOnly(filter, checked, tonShown);
		_filter = std::move(filter);
	}, checkbox->lifetime());

	parent->sizeValue(
	) | rpl::on_next([=](QSize size) {
		const auto &padding = st::giftBoxPadding;
		checkbox->resizeToNaturalWidth(
			std::max(size.width() - padding.left() - padding.right(), 0));
		checkbox->move(
			(size.width() - checkbox->width()) / 2,
			(size.height()
				- checkbox->height()
				- st::giftMarketStarsOnlyBottom));
	}, checkbox->lifetime());

	for (auto ancestor = parentWidget()
		; ancestor
		; ancestor = ancestor->parentWidget()) {
		if (const auto scroll = dynamic_cast<Ui::ScrollArea*>(ancestor)) {
			base::install_event_filter(checkbox, [=](not_null<QEvent*> e) {
				if (e->type() != QEvent::Wheel) {
					return base::EventFilterResult::Continue;
				}
				// The swipe back is handled in an event filter of the content.
				QCoreApplication::sendEvent(scroll->widget(), e);
				scroll->viewportEvent(e);
				return base::EventFilterResult::Cancel;
			});
			break;
		}
	}

	checkbox->show();
	Ui::AddSkip(
		_container,
		checkbox->height() + st::giftMarketStarsOnlyBottom);
	return nullptr; // A pinned widget would shrink the scroll area.
}

bool GiftMarket::paintOuter(
		not_null<QWidget*> outer,
		int maxVisibleHeight,
		QRect clip) {
	auto p = QPainter(outer.get());
	p.fillRect(clip, st::boxDividerBg);
	if (_searchRow) {
		p.fillRect(clip.intersected(_searchRow->geometry()), st::windowBg);
	}
	return true;
}

void GiftMarket::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	_visibleTop = visibleTop;
	_visibleHeight = visibleBottom - visibleTop;
	setChildVisibleTopBottom(_container, visibleTop, visibleBottom);
}

} // namespace

Type GiftMarketId() {
	return GiftMarket::Id();
}

base::unique_qptr<Ui::RpWidget> CreateGiftMarketBalance(
		not_null<QWidget*> parent,
		not_null<Window::SessionNavigation*> navigation,
		int height) {
	struct State {
		Ui::Text::String stars;
		Ui::Text::String ton;
		base::unique_qptr<Ui::PopupMenu> menu;
	};
	auto result = base::make_unique_q<Ui::AbstractButton>(parent);
	const auto raw = result.get();
	const auto state = raw->lifetime().make_state<State>();
	raw->setAccessibleName(tr::lng_credits_summary_balance(tr::now));
	raw->setIsMenuButton(true);

	const auto session = &navigation->session();
	const auto credits = &session->credits();
	const auto wallet = &session->wallet();
	credits->load();
	wallet->ensureLoaded();
	rpl::combine(
		credits->balanceValue(),
		wallet->balanceNanoValue()
	) | rpl::on_next([=](CreditsAmount stars, int64 nano) {
		auto helper = Ui::Text::CustomEmojiHelper();
		auto starsText = helper.paletteDependent(
			Ui::Earn::IconCreditsEmoji());
		starsText.append(' ').append(
			Lang::FormatCreditsAmountToShort(stars).string);
		const auto tonAmount = Ui::FormatTonAmount(nano).wholeString
			+ ((nano % Ui::kNanosInOne)
				? Wallet::GramMinorPart(nano)
				: QString());
		auto tonText = helper.paletteDependent(
			Ui::Earn::IconCurrencyEmoji());
		tonText.append(' ').append(tonAmount);
		const auto context = helper.context([=] { raw->update(); });
		state->stars.setMarkedText(
			st::semiboldTextStyle,
			starsText,
			kMarkupTextOptions,
			context);
		state->ton.setMarkedText(
			st::semiboldTextStyle,
			tonText,
			kMarkupTextOptions,
			context);
		raw->resize(
			(std::max(state->stars.maxWidth(), state->ton.maxWidth())
				+ 2 * st::creditsHistoryRightSkip),
			height);
		raw->update();
	}, raw->lifetime());

	raw->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(raw);
		p.setPen(st::boxTextFg);
		const auto right = raw->width() - st::creditsHistoryRightSkip;
		const auto paint = [&](const Ui::Text::String &text, int top) {
			const auto width = text.maxWidth();
			text.draw(p, {
				.position = QPoint(right - width, top),
				.availableWidth = width,
			});
		};
		const auto starsHeight = state->stars.minHeight();
		const auto top = (raw->height()
			- starsHeight
			- state->ton.minHeight()) / 2;
		paint(state->stars, top);
		paint(state->ton, top + starsHeight);
	}, raw->lifetime());

	raw->setClickedCallback([=] {
		const auto show = [=](Type type) {
			return [=] {
				crl::on_main(navigation, [=] {
					navigation->showSettings(type);
				});
			};
		};
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			raw,
			st::popupMenuWithIcons);
		state->menu->addAction(
			tr::lng_settings_credits(tr::now),
			show(CreditsId()),
			&st::menuIconStar);
		state->menu->addAction(
			tr::lng_gift_market_my_money(tr::now),
			[=] {
				Ui::PreventDelayedActivation();
				Wallet::ShowWallet(session);
			},
			&st::menuIconGrams);
		state->menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
		state->menu->popup(
			raw->mapToGlobal(QPoint(raw->width(), raw->height())));
	});

	return result;
}

} // namespace Settings
