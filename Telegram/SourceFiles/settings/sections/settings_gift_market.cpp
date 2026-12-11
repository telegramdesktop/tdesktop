/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_gift_market.h"

#include "base/timer.h"
#include "boxes/star_gift_resale_box.h"
#include "data/components/credits.h"
#include "info/channel_statistics/earn/earn_icons.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "main/main_session.h"
#include "settings/sections/settings_credits.h"
#include "settings/settings_common_session.h"
#include "ui/effects/panel_animation.h"
#include "ui/text/custom_emoji_helper.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/abstract_button.h"
#include "ui/search_field_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_credits.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

namespace Settings {
namespace {

class GiftMarket final : public Section<GiftMarket> {
public:
	GiftMarket(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;
	void setInnerFocus() override;

	[[nodiscard]] base::weak_qptr<Ui::RpWidget> createPinnedToTop(
		not_null<QWidget*> parent) override;
	bool paintOuter(
		not_null<QWidget*> outer,
		int maxVisibleHeight,
		QRect clip) override;

private:
	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override;

	const not_null<Ui::VerticalLayout*> _container;
	std::unique_ptr<Ui::SearchFieldController> _searchController;
	QPointer<Ui::RpWidget> _searchRow;
	QPointer<Ui::InputField> _searchField;
	base::Timer _searchTimer;
	rpl::variable<QString> _query;
	int _visibleHeight = 0;

};

GiftMarket::GiftMarket(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller)
, _container(Ui::CreateChild<Ui::VerticalLayout>(this))
, _searchTimer([=] { _query = _searchController->query().trimmed(); }) {
	Ui::AddGiftMarketList(controller, _container, _query.value());

	widthValue(
	) | rpl::on_next([=](int outer) {
		const auto inner = std::min(outer, st::boxWideWidth);
		_container->resizeToWidth(inner);
		_container->moveToLeft((outer - inner) / 2, 0, outer);
	}, _container->lifetime());

	_container->heightValue(
	) | rpl::on_next([=](int height) {
		if (height < _visibleHeight) {
			RevealWidget(_container);
		}
		resize(width(), std::max(height, _visibleHeight));
	}, _container->lifetime());
}

rpl::producer<QString> GiftMarket::title() {
	return tr::lng_settings_gift_market();
}

void GiftMarket::setInnerFocus() {
	if (_searchField) {
		_searchField->setFocus();
	} else {
		setFocus();
	}
}

base::weak_qptr<Ui::RpWidget> GiftMarket::createPinnedToTop(
		not_null<QWidget*> parent) {
	auto search = CreateSectionSearchRow(parent);
	_searchController = std::move(search.controller);
	const auto row = search.row;
	const auto field = search.field;
	_searchRow = row.get();
	_searchField = field;
	field->setPlaceholder(tr::lng_gift_market_search());

	_searchController->queryChanges(
	) | rpl::on_next([=](const QString &query) {
		if (query.trimmed().isEmpty()) {
			_searchTimer.cancel();
			_query = QString();
		} else {
			_searchTimer.callOnce(AutoSearchTimeout);
		}
	}, row->lifetime());

	row->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseButtonPress);
	}) | rpl::on_next([=] { field->setFocus(); }, row->lifetime());

	return base::make_weak(row);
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

	const auto credits = &navigation->session().credits();
	credits->load();
	credits->tonLoad();
	rpl::combine(
		credits->balanceValue(),
		credits->tonBalanceValue()
	) | rpl::on_next([=](CreditsAmount stars, CreditsAmount ton) {
		auto helper = Ui::Text::CustomEmojiHelper();
		auto starsText = helper.paletteDependent(
			Ui::Earn::IconCreditsEmoji());
		starsText.append(' ').append(
			Lang::FormatCreditsAmountToShort(stars).string);
		auto tonText = helper.paletteDependent(
			Ui::Earn::IconCurrencyEmoji());
		tonText.append(' ').append(Lang::FormatCreditsAmountDecimal(ton));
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
			show(CurrencyId()),
			&st::menuIconGrams);
		state->menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
		state->menu->popup(
			raw->mapToGlobal(QPoint(raw->width(), raw->height())));
	});

	return result;
}

} // namespace Settings
