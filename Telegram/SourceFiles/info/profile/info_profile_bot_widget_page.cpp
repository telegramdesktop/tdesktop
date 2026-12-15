/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_bot_widget_page.h"

#include "apiwrap.h"
#include "base/timer.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "info/profile/info_profile_badge.h"
#include "info/profile/info_profile_inner_widget.h"
#include "info/profile/info_profile_music_button.h"
#include "info/profile/info_profile_status_label.h"
#include "info/profile/info_profile_values.h"
#include "info/profile/info_profile_widget.h"
#include "info/info_controller.h"
#include "info/info_layer_widget.h"
#include "info/info_memento.h"
#include "info/info_wrap_widget.h"
#include "inline_bots/bot_attach_web_view.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "tgw/tgw_renderer.h"
#include "tgw/tgw_runtime.h"
#include "tgw/tgw_stopped_badge.h"
#include "tgw/tgw_theme.h"
#include "ui/image/image_prepare.h"
#include "ui/style/style_core_scale.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/cached_round_corners.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "wallet/wallet_panel.h"
#include "window/themes/window_theme.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_info.h"
#include "styles/style_info_profile_actions.h"
#include "styles/style_info_profile_top_bar.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_tgw.h"

#include <QtCore/QCoreApplication>

namespace Info::Profile {
namespace {

constexpr auto kPercent = 100;
// Leaves room for a late timer inside the 1000 ms bound.
constexpr auto kMaxOpenHold = crl::time(950);

[[nodiscard]] int CssCeil(int logical) {
	return int(std::ceil(Tgw::CssFromLogical(logical)));
}

[[nodiscard]] double ViewportCss(int logical) {
	const auto hundredths = int64(logical) * kPercent * kPercent
		/ style::Scale();
	return std::min(double(hundredths) / kPercent, Tgw::kPageMaxHeight);
}

[[nodiscard]] QPointF CssPoint(QPoint local) {
	return QPointF(local) * (double(kPercent) / style::Scale());
}

[[nodiscard]] bool PageAllowed(not_null<UserData*> bot) {
	return bot->computeUnavailableReason().isEmpty();
}

[[nodiscard]] bool WalletAvailable(
		not_null<UserData*> bot,
		const BotProfileWidget &widget) {
	return Tgw::PageContext(
		bot,
		widget.canQuery,
		widget.backgroundQuery).wallet;
}

[[nodiscard]] bool SnapshotCurrent(
		not_null<UserData*> bot,
		const BotProfileWidget &widget,
		bool wallet) {
	const auto now = bot->botProfileWidget();
	return now
		&& (now->revision == widget.revision)
		&& (WalletAvailable(bot, *now) == wallet)
		&& PageAllowed(bot);
}

[[nodiscard]] rpl::producer<> EligibilityChanges(
		not_null<UserData*> bot,
		bool wallet) {
	const auto session = &bot->session();
	auto result = rpl::merge(
		session->changes().peerUpdates(
			bot,
			(Data::PeerUpdate::Flag::BotProfileWidget
				| Data::PeerUpdate::Flag::UnavailableReason)
		) | rpl::to_empty,
		session->appConfig().ignoredRestrictionReasonsChanges(
		) | rpl::to_empty);
	if (!wallet) {
		return result;
	}
	return rpl::merge(
		std::move(result),
		Wallet::AvailableValue(session) | rpl::skip(1) | rpl::to_empty);
}

[[nodiscard]] bool MayStart(
		const std::shared_ptr<Main::SessionShow> &show,
		not_null<UserData*> bot,
		bool restart) {
	return PageAllowed(bot)
		&& !(restart && show->showFrozenError())
		&& Data::CanSendTexts(bot);
}

void SendStartCommand(
		std::shared_ptr<Ui::Show> show,
		not_null<UserData*> bot,
		Fn<void(bool)> finished) {
	const auto commandOnly = true;
	bot->session().api().sendBotStart(
		std::move(show),
		bot,
		nullptr,
		QString(),
		std::move(finished),
		commandOnly);
}

void PaintDocument(
		QPainter &p,
		QRect clip,
		const style::color &bg,
		QRect document,
		const QImage &picture) {
	p.fillRect(clip, bg);
	if (picture.isNull()) {
		return;
	}
	p.save();
	p.setClipRect(document.intersected(clip), Qt::IntersectClip);
	if (picture.devicePixelRatio() != style::DevicePixelRatio()) {
		p.setRenderHint(QPainter::SmoothPixmapTransform);
	}
	p.drawImage(QPoint(), picture);
	p.restore();
}

[[nodiscard]] QImage RoundedStrip(
		QRect strip,
		const style::color &bg,
		QRect document,
		const QImage &picture,
		gsl::span<const QImage, 4> corners) {
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		strip.size() * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	{
		auto p = QPainter(&result);
		p.translate(-strip.topLeft());
		PaintDocument(p, strip, bg, document, picture);
	}
	return Images::Round(
		std::move(result),
		corners,
		RectPart::TopLeft | RectPart::TopRight);
}

struct ChromeStyle {
	const style::InfoTopBar &bar;
	const style::IconButton &back;
	const style::IconButton &close;
	const style::IconButton &menu;
};

[[nodiscard]] ChromeStyle LookupChromeStyle(Wrap wrap) {
	const auto layer = (wrap == Wrap::Layer);
	return {
		.bar = (layer ? st::infoLayerTopBar : st::infoTopBar),
		.back = (layer
			? st::infoLayerTopBarBlackBack
			: st::infoTopBarBlackBack),
		.close = (layer
			? st::infoLayerTopBarBlackClose
			: st::infoTopBarBlackClose),
		.menu = (layer
			? st::infoLayerTopBarBlackMenu
			: st::infoTopBarBlackMenu),
	};
}

[[nodiscard]] QRect RippleBox(not_null<Ui::IconButton*> button) {
	const auto &st = button->st();
	return button->myrtlrect(QRect(
		st.rippleAreaPosition,
		QSize(st.rippleAreaSize, st.rippleAreaSize)));
}

[[nodiscard]] const BotProfileWidget *AllowedWidget(not_null<UserData*> bot) {
	const auto widget = bot->botProfileWidget();
	return (widget && PageAllowed(bot)) ? widget : nullptr;
}

[[nodiscard]] bool OpensWidgetPage(not_null<Info::Memento*> memento) {
	if (!memento->stackSize() || memento->hasDyingContent()) {
		return false;
	}
	const auto profile = dynamic_cast<Memento*>(memento->content().get());
	const auto bot = (profile
		&& !profile->topic()
		&& !profile->sublist()
		&& !profile->savedMessages()
		&& !profile->nativeProfile())
		? profile->peer()->asBot()
		: nullptr;
	return bot && AllowedWidget(bot);
}

} // namespace

std::optional<BotWidgetPageDescriptor> LookupBotWidgetPage(
		not_null<UserData*> bot) {
	const auto widget = AllowedWidget(bot);
	if (!widget) {
		return std::nullopt;
	}
	auto html = Tgw::UnpackPayload(widget->payload);
	if (html.isEmpty()) {
		return std::nullopt;
	}
	return BotWidgetPageDescriptor{
		.bot = bot,
		.widget = *widget,
		.html = std::move(html),
		.context = Tgw::PageContext(
			bot,
			widget->canQuery,
			widget->backgroundQuery),
	};
}

void WatchBotWidgetChanges(
		not_null<ContentWidget*> content,
		not_null<Controller*> controller,
		not_null<UserData*> user,
		const BotWidgetPageDescriptor *page) {
	struct State {
		std::optional<BotProfileWidget> widget;
		bool wallet = false;
		bool page = false;
		bool restricted = false;
		bool posted = false;
	};
	const auto shown = user->botProfileWidget();
	const auto state = content->lifetime().make_state<State>(State{
		.widget = page
			? std::make_optional(page->widget)
			: shown
			? std::make_optional(*shown)
			: std::nullopt,
		.wallet = page && page->context.wallet,
		.page = (page != nullptr),
		.restricted = !PageAllowed(user),
	});
	const auto changed = [=] {
		if (state->page) {
			return !SnapshotCurrent(user, *state->widget, state->wallet);
		}
		const auto now = user->botProfileWidget();
		if (!now) {
			return state->widget.has_value();
		}
		return !state->widget
			|| !now->sameDefinition(*state->widget)
			|| (state->restricted && PageAllowed(user));
	};
	const auto post = [=] {
		if (state->posted) {
			return;
		}
		state->posted = true;
		crl::on_main(content.get(), [=] {
			state->posted = false;
			if (changed()) {
				controller->wrapWidget()->refreshContent(content);
			}
		});
	};
	EligibilityChanges(
		user,
		page && page->widget.canQuery
	) | rpl::on_next(post, content->lifetime());
}

BotWidgetPage::BotWidgetPage(
	QWidget *parent,
	not_null<Controller*> controller,
	const BotWidgetPageDescriptor &descriptor)
: ContentWidget(parent, controller)
, _bot(descriptor.bot)
, _widget(descriptor.widget)
, _body(setInnerWidget(object_ptr<Ui::RpWidget>(this)))
, _backing(Ui::CreateChild<Ui::RpWidget>(this))
, _title(Ui::CreateChild<Ui::RpWidget>(this))
, _name(Ui::CreateChild<Ui::FlatLabel>(
	_title.get(),
	st::infoLayerTopBar.titleWithSubtitle))
, _status(Ui::CreateChild<Ui::FlatLabel>(
	_title.get(),
	st::infoLayerTopBar.subtitle))
, _warning(Ui::CreateChild<Ui::VerticalLayout>(this))
, _chromeTop(LookupChromeStyle(controller->wrap()).bar.height)
, _wallet(descriptor.context.wallet) {
	setScrollTopSkip(0);
	setupRuntime(descriptor);
	setupBody();
	setupChrome();
	setupGeometry();
}

BotWidgetPage::~BotWidgetPage() = default;

void BotWidgetPage::setupRuntime(const BotWidgetPageDescriptor &descriptor) {
	_runtime = std::make_unique<Tgw::Runtime>(Tgw::RuntimeDescriptor{
		.html = descriptor.html,
		.context = descriptor.context,
		.resize = [=] {
			documentChanged();
		},
		.repaint = [=] {
			documentChanged();
		},
		.heavyChanged = [] {},
		.page = Tgw::RuntimePage{
			.bot = descriptor.bot,
			.widget = _body,
			.preparing = [=] { return (_primed != nullptr); },
			.current = [=] {
				return SnapshotCurrent(_bot, _widget, _wallet);
			},
			.cursorChanged = [=] {
				updateCursor();
			},
		},
	});
}

void BotWidgetPage::setupBody() {
	_body->setMouseTracking(true);
	_body->paintRequest(
	) | rpl::on_next([=](QRect clip) {
		paintBody(clip);
	}, lifetime());
	base::install_event_filter(_body, [=](not_null<QEvent*> e) {
		return bodyEvent(e);
	}, lifetime());
	EligibilityChanges(
		_bot,
		_widget.canQuery
	) | rpl::on_next([=] {
		_runtime->grantsChanged();
		syncInput();
		updateCursor();
	}, lifetime());
}

void BotWidgetPage::setupChrome() {
	_backing->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto shadow = _backing->lifetime().make_state<Ui::BoxShadow>(
		st::infoProfileTopBarActionButtonShadow);
	_backing->paintRequest(
	) | rpl::on_next([=] {
		paintBacking(*shadow);
	}, _backing->lifetime());

	_name->setAttribute(Qt::WA_TransparentForMouseEvents);
	_status->setAttribute(Qt::WA_TransparentForMouseEvents);
	_badge = std::make_unique<Badge>(
		_title.get(),
		st::infoPeerBadge,
		&_bot->session(),
		BadgeContentForPeer(_bot),
		nullptr,
		nullptr,
		0,
		BadgeType::Scam | BadgeType::Fake);
	_badge->updated(
	) | rpl::on_next([=] {
		updateChromeGeometry();
	}, lifetime());
	NameValue(_bot) | rpl::on_next([=](const QString &name) {
		_name->setText(name);
		updateChromeGeometry();
	}, lifetime());
	const auto status = lifetime().make_state<StatusLabel>(_status, _bot);
	_bot->session().changes().peerFlagsValue(
		_bot,
		(Data::PeerUpdate::Flag::OnlineStatus
			| Data::PeerUpdate::Flag::Members
			| Data::PeerUpdate::Flag::FullInfo)
	) | rpl::on_next([=] {
		status->refresh();
	}, lifetime());
	_status->naturalWidthValue(
	) | rpl::on_next([=] {
		updateChromeGeometry();
	}, lifetime());
	routeWheels(_title);

	setupWarning();

	controller()->wrapValue(
	) | rpl::on_next([=] {
		refreshNavigation();
	}, lifetime());

	applyAction(chooseAction());
	_bot->session().changes().peerUpdates(
		_bot,
		(Data::PeerUpdate::Flag::BotProfileWidget
			| Data::PeerUpdate::Flag::IsBlocked
			| Data::PeerUpdate::Flag::FullInfo)
	) | rpl::on_next([=] {
		const auto action = chooseAction();
		if (_actionKind != action) {
			applyAction(action);
		}
	}, lifetime());

	sizeValue(
	) | rpl::on_next([=] {
		updateChromeGeometry();
	}, lifetime());
}

void BotWidgetPage::setupWarning() {
	AddUnofficialSecurityRiskWarning(_warning, _bot);
	_bot->session().changes().peerFlagsValue(
		_bot,
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::on_next([=] {
		warningChanged();
	}, lifetime());
	_warning->paintRequest(
	) | rpl::on_next([=] {
		if (_warningRequired
			&& !_warningPainted
			&& (_warning->height() > 0)) {
			_warningPainted = true;
			invalidateActions();
		}
	}, lifetime());
	rpl::combine(
		_warning->heightValue(),
		controller()->wrapValue()
	) | rpl::on_next([=](int height, Wrap wrap) {
		const auto top = LookupChromeStyle(wrap).bar.height + height;
		if (_chromeTop != top) {
			_chromeTop = top;
			refreshGeometry();
			if (stopped()) {
				_body->update();
			}
		}
	}, lifetime());
	routeWheels(_warning);
}

void BotWidgetPage::warningChanged() {
	const auto required = _bot->unofficialSecurityRisk();
	if (!required) {
		_warningPainted = false;
	} else if (!_warningRequired) {
		invalidateActions();
	}
	_warningRequired = required;
}

void BotWidgetPage::invalidateActions() {
	++_warningGeneration;
	if (_action) {
		_action->clearState();
	}
	if (const auto menu = _menu.get()) {
		crl::on_main(menu, [=] {
			menu->hideMenu(true);
		});
	}
}

void BotWidgetPage::refreshNavigation() {
	const auto wrap = controller()->wrap();
	const auto chrome = LookupChromeStyle(wrap);
	const auto layer = (wrap == Wrap::Layer);
	const auto side = (wrap == Wrap::Side);
	const auto back = (wrap == Wrap::Narrow)
		|| ((layer || side) && _backEnabled);
	const auto close = layer || (side && !back);
	const auto sync = [&](
			base::unique_qptr<Ui::IconButton> &button,
			const style::IconButton *st,
			const tr::phrase<> &name,
			Fn<void()> callback) {
		if (button ? (&button->st() == st) : !st) {
			return;
		}
		button = nullptr;
		if (!st) {
			return;
		}
		button = base::make_unique_q<Ui::IconButton>(this, *st);
		button->setAccessibleName(name(tr::now));
		button->setClickedCallback(std::move(callback));
		button->setMask(QRegion(RippleBox(button.get())));
		routeWheels(button.get());
		button->show();
	};
	sync(_back, back ? &chrome.back : nullptr, tr::lng_go_back, [=] {
		checkBeforeClose([=] {
			controller()->showBackFromStack();
		});
	});
	sync(_close, close ? &chrome.close : nullptr, tr::lng_sr_close_panel, [=] {
		const auto parent = controller()->parentController();
		if (controller()->wrap() == Wrap::Side) {
			parent->closeThirdSection();
		} else {
			parent->hideLayer();
			parent->hideSpecialLayer();
		}
	});
	sync(_menuToggle, &chrome.menu, tr::lng_profile_action_short_more, [=] {
		showMenu();
	});
	updateChromeGeometry();
}

void BotWidgetPage::applyAction(Action action) {
	_actionKind = action;
	_action = nullptr;
	if (action != Action::None) {
		_action = base::make_unique_q<Ui::RoundButton>(
			this,
			((action == Action::Restart)
				? tr::lng_restart_button()
				: (action == Action::Start)
				? tr::lng_bot_start()
				: tr::lng_profile_open_app()),
			st::infoOpenApp);
		_action->setFullRadius(true);
		_action->setClickedCallback([=] {
			actionClicked(action);
		});
		routeWheels(_action.get());
		_action->show();
	}
	const auto &margin = st::infoOpenAppMargin;
	const auto bottom = _action
		? (margin.top() + _action->height() + margin.bottom())
		: 0;
	updateChromeGeometry();
	if (_chromeBottom != bottom) {
		_chromeBottom = bottom;
		refreshGeometry();
		if (stopped()) {
			_body->update();
		}
	}
}

void BotWidgetPage::actionClicked(Action action) {
	if (!PageAllowed(_bot)) {
		return;
	}
	switch (action) {
	case Action::Restart:
	case Action::Start:
		startBot(action);
		break;
	case Action::OpenApp:
		_bot->session().attachWebView().open({
			.bot = _bot,
			.context = { .controller = controller()->parentController() },
			.source = InlineBots::WebViewSourceBotProfile(),
		});
		break;
	case Action::None:
		break;
	}
}

void BotWidgetPage::startBot(Action action) {
	if (_startPending || !disclosed() || !actionCurrent(action)) {
		return;
	}
	const auto bot = _bot;
	const auto restart = (action == Action::Restart);
	const auto show = Main::MakeSessionShow(
		controller()->parentController()->uiShow(),
		&bot->session());
	if (!MayStart(show, bot, restart)) {
		return;
	}
	_startPending = true;
	const auto finished = crl::guard(this, [=](bool sent) {
		if (!sent) {
			_startPending = false;
		}
	});
	if (!restart) {
		SendStartCommand(show, bot, finished);
		return;
	}
	const auto risk = bot->unofficialSecurityRisk();
	Window::PeerMenuUnblockUserWithBotRestart(show, bot, [=](bool target) {
		const auto covered = risk || !bot->unofficialSecurityRisk();
		if (target && covered && MayStart(show, bot, true)) {
			SendStartCommand(show, bot, finished);
		} else {
			finished(false);
		}
	});
}

bool BotWidgetPage::disclosed() const {
	return _bot->wasFullUpdated()
		&& (!_bot->unofficialSecurityRisk() || _warningPainted);
}

bool BotWidgetPage::actionCurrent(Action action) const {
	return (action == _actionKind)
		&& (action == chooseAction())
		&& SnapshotCurrent(_bot, _widget, _wallet);
}

void BotWidgetPage::showMenu() {
	if (_menu) {
		_menu->hideMenu(true);
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(
		window(),
		st::popupMenuExpandedSeparator);
	const auto addAction = Ui::Menu::CreateAddActionCallback(_menu);
	addAction(tr::lng_context_view_profile(tr::now), [=] {
		crl::on_main(this, [=] {
			showNativeProfile();
		});
	}, &st::menuIconProfile);
	const auto generation = _warningGeneration;
	fillPeerTopBarMenu(addAction, crl::guard(this, [=] {
		if (_warningGeneration == generation) {
			startBot(Action::Restart);
		}
	}));
	_menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	const auto extend = Ui::BoxShadow::ExtendFor(_menu->st().shadow);
	_menu->popup(Ui::PopupMenu::ConstrainToParentScreen(
		_menu,
		_menuToggle->mapToGlobal(QPoint(
			_menuToggle->width() + extend.right(),
			_menuToggle->height() + extend.top()))));
}

void BotWidgetPage::showNativeProfile() {
	auto memento = std::make_shared<Memento>(controller());
	memento->setNativeProfile(true);
	controller()->showSection(std::make_shared<Info::Memento>(
		std::vector<std::shared_ptr<ContentMemento>>(
			1,
			std::move(memento))));
}

void BotWidgetPage::updateChromeGeometry() {
	const auto &bar = LookupChromeStyle(controller()->wrap()).bar;
	const auto size = bar.back.rippleAreaSize;
	const auto top = bar.back.rippleAreaPosition.y();
	const auto skip = bar.back.rippleAreaPosition.x();
	const auto gap = st::infoProfileTopBarActionButtonsSpace;
	const auto place = [&](not_null<Ui::IconButton*> button, int left) {
		const auto position = button->st().rippleAreaPosition;
		button->moveToLeft(left - position.x(), top - position.y());
	};
	auto right = width() - skip;
	if (_close) {
		right -= size;
		place(_close.get(), right);
		right -= gap;
	}
	if (_menuToggle) {
		right -= size;
		place(_menuToggle.get(), right);
		right -= gap;
	}
	auto left = skip;
	if (_back) {
		place(_back.get(), left);
		left += size + gap;
	}
	_backing->setGeometry(0, 0, width(), bar.height);
	_warning->resizeToWidth(width());
	_warning->moveToLeft(0, bar.height);
	layoutTitle(
		QRect(left, top, right - left, size),
		bar.titleWithSubtitlePosition.x());
	if (_action) {
		const auto &margin = st::infoOpenAppMargin;
		const auto full = width() - margin.left() - margin.right();
		if (_action->width() != full) {
			_action->setFullWidth(full);
		}
		_action->moveToLeft(
			margin.left(),
			height() - margin.bottom() - _action->height());
	}
	_backing->update();
}

void BotWidgetPage::layoutTitle(QRect area, int inset) {
	const auto badge = _badge ? _badge->widget() : nullptr;
	const auto reserve = badge ? badge->width() : 0;
	const auto natural = std::max(
		_name->textMaxWidth() + reserve,
		_status->textMaxWidth());
	const auto pill = std::min(natural + 2 * inset, area.width());
	const auto available = pill - 2 * inset;
	if (available <= 0) {
		_title->hide();
		return;
	}
	_title->setGeometryToLeft(area.x(), area.y(), pill, area.height());
	_title->show();
	const auto nameHeight = _name->st().style.font->height;
	const auto statusHeight = _status->st().style.font->height;
	const auto top = (area.height() - nameHeight - statusHeight) / 2;
	_name->resizeToWidth(std::min(
		_name->textMaxWidth(),
		std::max(available - reserve, 0)));
	_name->moveToLeft(inset, top);
	if (_badge) {
		_badge->move(inset + _name->width(), top, top + nameHeight);
	}
	_status->resizeToWidth(std::min(_status->textMaxWidth(), available));
	_status->moveToLeft(inset, top + nameHeight);
}

void BotWidgetPage::paintBacking(const Ui::BoxShadow &shadow) {
	auto p = QPainter(_backing.get());
	auto hq = PainterHighQualityEnabler(p);
	const auto day = !Window::Theme::IsNightMode();
	const auto colors = ComputePillColors(std::nullopt);
	const auto paint = [&](QRect pill) {
		if (day) {
			shadow.paint(p, pill, pill.height() / 2);
		}
		PaintPillBackground(p, pill, colors);
	};
	const auto control = [&](Ui::IconButton *button) {
		if (button) {
			paint(RippleBox(button).translated(button->pos()));
		}
	};
	control(_back.get());
	if (!_title->isHidden()) {
		paint(_title->geometry());
	}
	control(_menuToggle.get());
	control(_close.get());
}

BotWidgetPage::Action BotWidgetPage::chooseAction() const {
	if (_bot->isBlocked()) {
		return Action::Restart;
	} else if (!_widget.canQuery) {
		return Action::Start;
	} else if (_bot->botInfo && _bot->botInfo->hasMainApp) {
		return Action::OpenApp;
	}
	return Action::None;
}

void BotWidgetPage::setupGeometry() {
	rpl::combine(
		_body->widthValue(),
		scrollHeightValue(),
		maxVisibleHeightValue()
	) | rpl::to_empty | rpl::on_next([=] {
		refreshGeometry();
	}, lifetime());

	scrollTopValue(
	) | rpl::on_next([=](int top) {
		scrolled(top);
	}, lifetime());

	rpl::merge(
		controller()->wrapValue() | rpl::to_empty,
		style::PaletteChanged()
	) | rpl::on_next([=] {
		refreshTheme();
	}, lifetime());
}

void BotWidgetPage::refreshTheme() {
	setPaintPadding(layerRounding()
		? style::margins(0, st::boxRadius, 0, 0)
		: style::margins());
	_runtime->setTheme(Tgw::ProfileTheme(controller()->listBackground()->c));
	_body->update();
	_backing->update();
}

void BotWidgetPage::refreshGeometry() {
	const auto width = _body->width();
	const auto viewport = viewportHeight();
	if (width <= 0 || viewport <= 0) {
		return;
	}
	_runtime->setViewportHeight(ViewportCss(viewport));
	if (_width != width) {
		_width = width;
		_runtime->setSize(width, Tgw::kPageMaxHeight);
	}
	_runtime->setSafeArea({
		.top = CssCeil(_chromeTop),
		.bottom = CssCeil(_chromeBottom),
	});
	if (!_geometryReady) {
		_geometryReady = true;
		_body->update();
		startPrimed();
	}
	resizeBody();
}

void BotWidgetPage::resizeBody() {
	const auto viewport = viewportHeight();
	if (!_geometryReady || viewport <= 0) {
		return;
	}
	const auto document = documentHeight();
	const auto height = std::min(
		std::max(document.value_or(0), viewport),
		Tgw::PageLogicalHeight(Tgw::kPageMaxHeight));
	if (_body->height() != height) {
		_body->resize(_body->width(), height);
	}
	if (document && _restoreTop) {
		const auto limit = std::max(height - scroll()->height(), 0);
		scrollTopRestore(std::min(*base::take(_restoreTop), limit));
	}
}

void BotWidgetPage::restoreScroll(int top) {
	_restoreTop = top;
	scrollTopRestore(top);
	resizeBody();
}

void BotWidgetPage::scrolled(int top) {
	if (layerRounding()) {
		const auto radius = st::boxRadius;
		_body->update(0, _scrollTop, _body->width(), radius);
		_body->update(0, top, _body->width(), radius);
	}
	_scrollTop = top;
	if (stopped()) {
		_body->update();
	}
}

void BotWidgetPage::documentChanged() {
	resizeBody();
	_body->update();
	syncInput();
	updateCursor();
	checkPrimed();
}

void BotWidgetPage::prime(Fn<void()> ready) {
	_primed = std::move(ready);
	startPrimed();
	checkPrimed();
}

void BotWidgetPage::startPrimed() {
	if (_primed && applyRenderTarget()) {
		_runtime->painted();
	}
}

void BotWidgetPage::checkPrimed() {
	if (!_primed) {
		return;
	}
	const auto core = _runtime->core();
	if ((core && core->frameBytes() > 0) || stopped()) {
		crl::on_main(this, _primed);
	} else if (core) {
		core->requestFrame();
	}
}

bool BotWidgetPage::applyRenderTarget() {
	if (!_geometryReady) {
		return false;
	}
	_runtime->setWindow(_body->window());
	_runtime->setCut(Images::CornersMaskRef(), false);
	return true;
}

void BotWidgetPage::routeWheels(not_null<Ui::RpWidget*> control) {
	control->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return (e->type() == QEvent::Wheel);
	}) | rpl::on_next([=](not_null<QEvent*> e) {
		QCoreApplication::sendEvent(scroll()->widget(), e);
		scroll()->viewportEvent(e);
	}, control->lifetime());
}

void BotWidgetPage::paintBody(QRect clip) {
	auto p = QPainter(_body.get());
	const auto ready = applyRenderTarget();
	const auto core = _runtime->core();
	const auto document = QRect(0, 0, _width, documentHeight().value_or(0));
	const auto picture = (core && !document.isEmpty())
		? core->frame(document.size())
		: QImage();
	const auto bg = controller()->listBackground();
	const auto strip = layerRounding()
		? QRect(0, scroll()->scrollTop(), _body->width(), st::boxRadius)
		: QRect();
	if (strip.intersects(clip)) {
		const auto ratio = style::DevicePixelRatio();
		if (_corners[0].isNull() || _corners[0].devicePixelRatio() != ratio) {
			_corners = Images::CornersMask(st::boxRadius);
		}
		p.setClipRegion(QRegion(clip).subtracted(strip));
		PaintDocument(p, clip, bg, document, picture);
		p.setClipping(false);
		p.drawImage(
			strip.topLeft(),
			RoundedStrip(strip, bg, document, picture, _corners));
	} else {
		PaintDocument(p, clip, bg, document, picture);
	}
	if (ready) {
		_runtime->painted();
	}
	if (stopped()) {
		const auto top = scroll()->scrollTop() + _chromeTop;
		const auto bottom = scroll()->scrollTop()
			+ scroll()->height()
			- _chromeBottom;
		Tgw::PaintStoppedBadge(
			p,
			QRect(0, top, _body->width(), bottom - top),
			st::tgwStoppedBadge,
			st::msgDateImgBg,
			Ui::CachedCornerPixmaps(Ui::DateCorners),
			st::msgDateImgFg);
	}
}

base::EventFilterResult BotWidgetPage::bodyEvent(not_null<QEvent*> e) {
	switch (e->type()) {
	case QEvent::Enter:
		_hovered = true;
		syncInput();
		updateCursor();
		break;
	case QEvent::Leave:
		pointerLeft();
		break;
	case QEvent::MouseMove:
		pointerMoved(static_cast<QMouseEvent*>(e.get()));
		break;
	case QEvent::MouseButtonPress:
	case QEvent::MouseButtonDblClick:
		return pointerPressed(static_cast<QMouseEvent*>(e.get()));
	case QEvent::MouseButtonRelease:
		return pointerReleased(static_cast<QMouseEvent*>(e.get()));
	case QEvent::Show:
		_primed = nullptr;
		break;
	case QEvent::Hide:
		cancelInput();
		break;
	default:
		break;
	}
	return base::EventFilterResult::Continue;
}

void BotWidgetPage::pointerMoved(not_null<QMouseEvent*> e) {
	syncInput();
	const auto core = _runtime->interactive();
	if (core && (_hovered || core->pressed())) {
		core->pointerMove(
			CssPoint(e->pos()),
			Tgw::DomModifiers(e->modifiers()));
	}
}

base::EventFilterResult BotWidgetPage::pointerPressed(
		not_null<QMouseEvent*> e) {
	if (e->button() != Qt::LeftButton) {
		return base::EventFilterResult::Continue;
	}
	syncInput();
	if (const auto core = _runtime->interactive()) {
		core->pointerPress(
			CssPoint(e->pos()),
			Tgw::DomModifiers(e->modifiers()));
		_pressed = core;
	}
	e->accept();
	return base::EventFilterResult::Cancel;
}

base::EventFilterResult BotWidgetPage::pointerReleased(
		not_null<QMouseEvent*> e) {
	if (e->button() != Qt::LeftButton) {
		return base::EventFilterResult::Continue;
	}
	syncInput();
	if (const auto pressed = base::take(_pressed).get()) {
		pressed->pointerRelease(
			CssPoint(e->pos()),
			Tgw::DomModifiers(e->modifiers()));
		if (!_hovered) {
			pressed->pointerLeave();
		}
	}
	e->accept();
	return base::EventFilterResult::Cancel;
}

void BotWidgetPage::pointerLeft() {
	_hovered = false;
	if (const auto entered = base::take(_entered).get()) {
		entered->pointerLeave();
	}
	updateCursor();
}

void BotWidgetPage::cancelInput() {
	if (const auto pressed = base::take(_pressed).get()) {
		pressed->resetInput();
	}
	pointerLeft();
}

void BotWidgetPage::updateCursor() {
	const auto core = _runtime->interactive();
	const auto hand = _hovered && core && core->handCursor();
	if (_handCursor != hand) {
		_handCursor = hand;
		_body->setCursor(hand ? style::cur_pointer : style::cur_default);
	}
}

void BotWidgetPage::syncInput() {
	const auto core = _runtime->interactive();
	const auto pressed = _pressed.get();
	if (pressed && pressed != core) {
		_pressed = nullptr;
		pressed->resetInput();
	}
	const auto entered = _entered.get();
	if (entered && entered != core) {
		_entered = nullptr;
		entered->pointerLeave();
	}
	if (core && _hovered && !_entered.get()) {
		_entered = core;
		core->pointerEnter();
	}
}

int BotWidgetPage::viewportHeight() const {
	const auto applied = maxVisibleHeight();
	return (applied > 0) ? applied : scroll()->height();
}

std::optional<int> BotWidgetPage::documentHeight() const {
	const auto core = _runtime->core();
	const auto css = core ? core->height() : std::nullopt;
	return css
		? std::make_optional(Tgw::PageLogicalHeight(*css))
		: std::nullopt;
}

bool BotWidgetPage::layerRounding() const {
	return (controller()->wrap() == Wrap::Layer);
}

bool BotWidgetPage::stopped() const {
	const auto state = _runtime->state();
	return (state == Tgw::Runtime::State::Stopped)
		|| (state == Tgw::Runtime::State::Failed);
}

bool BotWidgetPage::showInternal(not_null<ContentMemento*> memento) {
	if (!controller()->validateMementoPeer(memento)) {
		return false;
	}
	const auto profile = dynamic_cast<Memento*>(memento.get());
	if (!profile || profile->nativeProfile()) {
		return false;
	}
	restoreScroll(profile->scrollTop());
	return true;
}

void BotWidgetPage::setInternalState(
		const QRect &geometry,
		not_null<Memento*> memento) {
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreScroll(memento->scrollTop());
}

void BotWidgetPage::setIsStackBottom(bool isStackBottom) {
	ContentWidget::setIsStackBottom(isStackBottom);
	_backEnabled = !isStackBottom;
	refreshNavigation();
}

void BotWidgetPage::enableBackButton() {
	_backEnabled = true;
	refreshNavigation();
}

void BotWidgetPage::applyAdditionalScroll(int) {
	ContentWidget::applyAdditionalScroll(0);
}

rpl::producer<QString> BotWidgetPage::title() {
	return rpl::never<QString>();
}

std::shared_ptr<ContentMemento> BotWidgetPage::doCreateMemento() {
	auto result = std::make_shared<Memento>(controller());
	result->setScrollTop(_restoreTop.value_or(scrollTopSave()));
	return result;
}

bool ShowBotWidgetPageWhenReady(
		not_null<Window::SessionController*> controller,
		not_null<QWidget*> parent,
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params,
		QRect layer,
		QRect section,
		bool third,
		bool sectionAnimated) {
	const auto deadline = crl::now() + kMaxOpenHold;
	const auto info = dynamic_cast<Info::Memento*>(memento.get());
	if (!info
		|| anim::Disabled()
		|| (params.activation == anim::activation::background)
		|| !OpensWidgetPage(info)) {
		return false;
	}
	const auto layered = !third && info->opensLayer(layer);
	if (!layered && !sectionAnimated) {
		return false;
	}
	const auto size = layered
		? LayerWidget::MaxVisibleSize(layer.size())
		: section.size();
	const auto wrap = Ui::CreateChild<WrapWidget>(
		parent.get(),
		controller,
		(layered ? Wrap::Layer : third ? Wrap::Side : Wrap::Narrow),
		info);
	wrap->hide();
	wrap->updateGeometry(
		QRect(QPoint(), size),
		false,
		true,
		0,
		size.height());
	Ui::SendPendingMoveResizeEvents(wrap);
	const auto taken = wrap->lifetime().make_state<bool>(false);
	const auto show = [=] {
		if (!std::exchange(*taken, true)) {
			const auto moved = std::make_shared<MoveMemento>(
				object_ptr<WrapWidget>::fromRaw(wrap));
			controller->showSection(moved, params);
		}
	};
	const auto page = dynamic_cast<BotWidgetPage*>(wrap->content().get());
	if (page) {
		page->prime(crl::guard(wrap, show));
	}
	const auto left = deadline - crl::now();
	if (!page || left <= 0) {
		show();
	} else {
		wrap->lifetime().make_state<base::Timer>(show)->callOnce(
			left,
			Qt::PreciseTimer);
	}
	return true;
}

} // namespace Info::Profile
