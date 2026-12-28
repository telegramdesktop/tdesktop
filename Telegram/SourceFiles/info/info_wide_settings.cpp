/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/info_wide_settings.h"

#include "data/data_user.h"
#include "info/settings/info_settings_widget.h"
#include "info/info_content_widget.h"
#include "info/info_memento.h"
#include "info/info_settings_transition.h"
#include "info/info_top_bar.h"
#include "main/main_session.h"
#include "settings/sections/settings_credits.h"
#include "settings/sections/settings_information.h"
#include "settings/sections/settings_main.h"
#include "settings/sections/settings_news.h"
#include "settings/sections/settings_notifications.h"
#include "settings/sections/settings_premium.h"
#include "settings/settings_search.h"
#include "ui/widgets/box_content_divider.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/focus_persister.h"
#include "ui/painter.h"
#include "ui/round_rect.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_window.h"

namespace Info {
namespace {

using Way = Window::SectionShow::Way;
constexpr auto kDividerTintOpacity = 0.6;

[[nodiscard]] bool IsMenu(const Section &section) {
	return (section.type() == Section::Type::Settings)
		&& (section.settingsType() == ::Settings::MainId());
}

[[nodiscard]] bool IsSearch(const Section &section) {
	return (section.type() == Section::Type::Settings)
		&& (section.settingsType() == ::Settings::Search::Id());
}

[[nodiscard]] int Padding(QSize parent) {
	return std::clamp(
		parent.height() / 24,
		st::infoLayerTopMinimal,
		st::infoLayerTopMaximal);
}

} // namespace

bool WideSettings::Fits(int width) {
	const auto columns = st::settingsSidebarMinWidth
		+ st::infoDesiredWidth
		+ 2 * st::infoLayerTopMaximal;
	return width >= std::max(
		columns,
		int(base::SafeRound(st::windowDefaultWidth * 1.5)));
}

::Settings::Type WideSettings::Root(not_null<WrapWidget*> content) {
	const auto section = content->hasStackHistory()
		? content->_historyStack.front().section->section()
		: content->controller()->section();
	return (section.type() == Section::Type::Settings)
		? section.settingsType()
		: nullptr;
}

bool WideSettings::Applies(not_null<WrapWidget*> content) {
	const auto root = Root(content);
	return root
		&& root != ::Settings::PremiumId()
		&& root != ::Settings::CreditsId()
		&& root != ::Settings::CurrencyId()
		&& root != ::Settings::NewsId();
}

const rpl::variable<::Settings::Type> *WideSettings::SelectionFor(
		not_null<WrapWidget*> wrap) {
	return wrap->_sidebarFor ? &wrap->_sidebarFor->_selection : nullptr;
}

bool WideSettings::MenuVisible(not_null<WrapWidget*> content) {
	const auto section = content->controller()->section();
	return IsMenu(section) || IsSearch(section);
}

WideSettings::WideSettings(not_null<WrapWidget*> content)
: _content(content) {
	auto &history = content->_historyStack;
	auto &session = content->session();
	auto search = std::shared_ptr<ContentMemento>();
	if (IsSearch(content->controller()->section())) {
		search = content->content()->createMemento();
		if (!history.empty()) {
			content->showBackFromStackInternal({ anim::type::instant });
		} else {
			auto root = Settings::Memento(
				session.user(),
				::Settings::MainId());
			content->showNewContent(
				&root,
				{ Way::ClearStack, anim::type::instant });
		}
		if (content->isVisible()) {
			content->showFast();
		}
	}
	auto menu = std::shared_ptr<ContentMemento>();
	if (IsMenu(content->controller()->section())) {
		menu = content->content()->createMemento();
		auto page = Settings::Memento(
			session.user(),
			(session.supportMode()
				? ::Settings::NotificationsId()
				: ::Settings::InformationId()));
		content->showNewContent(
			&page,
			{ Way::ClearStack, anim::type::instant });
		_defaultPage = content->content().get();
		if (content->isVisible()) {
			content->showFast();
		}
	} else if (!history.empty()
			&& IsMenu(history.front().section->section())) {
		menu = std::move(history.front().section);
		history.erase(history.begin());
		if (history.empty()) {
			refreshTop();
		}
	} else {
		menu = std::make_shared<Settings::Memento>(
			session.user(),
			::Settings::MainId());
	}
	_selection = rpl::single(rpl::empty) | rpl::then(
		content->contentChanged()
	) | rpl::map([=] {
		refreshDividers();
		const auto self = content->session().user();
		const auto profile = (content->controller()->storiesPeer() == self)
			|| ranges::any_of(content->_historyStack, [=](const auto &item) {
				return item.section->storiesPeer() == self;
			});
		return profile ? ::Settings::InformationId() : Root(content);
	});
	auto stack = std::vector{ std::move(menu) };
	if (search) {
		stack.push_back(std::move(search));
	}
	auto memento = Memento(std::move(stack));
	_sidebar = std::make_unique<WrapWidget>(
		content->parentWidget(),
		content->controller()->parentController(),
		Wrap::Layer,
		&memento,
		this);
	content->_settingsSidebar = _sidebar.get();
	if (content->isVisible()) {
		showFinished();
	}
}

WideSettings::~WideSettings() = default;

void WideSettings::showFinished() {
	Ui::FocusPersister persister(_content);
	_sidebar->showFast();
}

float64 WideSettings::ProfileTintOpacity(QWidget *parent) {
	const auto wrap = parent
		? dynamic_cast<WrapWidget*>(parent->parentWidget())
		: nullptr;
	return (wrap && wrap->_settingsSidebar) ? kDividerTintOpacity : 0.;
}

void WideSettings::refreshDividers() {
	_dividerTints.clear();
	const auto page = _content->content().get();
	for (const auto child : page->findChildren<QWidget*>()) {
		const auto divider = dynamic_cast<Ui::RpWidget*>(child);
		if (!divider) {
			continue;
		}
		if (const auto box = dynamic_cast<Ui::BoxContentDivider*>(divider)) {
			if (box->color() != st::boxDividerBg) {
				continue;
			}
		} else if (!dynamic_cast<Ui::PaddingWrap<>*>(divider->parentWidget())
			|| divider->accessibilityRole() != QAccessible::Role::Separator) {
			continue;
		}
		const auto tint = Ui::CreateChild<Ui::RpWidget>(divider);
		_dividerTints.emplace_back(tint);
		tint->setAttribute(Qt::WA_TransparentForMouseEvents);
		divider->sizeValue() | rpl::on_next([=](QSize size) {
			tint->resize(size);
		}, tint->lifetime());
		tint->paintOn([=](QPainter &p) {
			p.setOpacity(kDividerTintOpacity);
			p.fillRect(tint->rect(), st::boxBg);
		});
		tint->show();
	}
}

void WideSettings::refreshTop() {
	const auto custom = !_content->_topBar;
	if (custom) {
		_content->refreshContent(_content->content());
	} else {
		_content->setupTop();
		_content->finishShowContent();
	}
	if (_content->isVisible() && (custom || _content->animatingShow())) {
		_content->showFast();
	}
}

void WideSettings::collapse() {
	const auto search = searching()
		? _sidebar->content()->createMemento()
		: nullptr;
	auto menu = search
		? std::move(_sidebar->_historyStack.front().section)
		: _sidebar->content()->createMemento();
	if (_defaultPage) {
		_content->showNewContent(
			menu.get(),
			{ Way::ClearStack, anim::type::instant });
		if (_content->isVisible()) {
			_content->showFast();
		}
	} else {
		auto &history = _content->_historyStack;
		history.insert(
			history.begin(),
			WrapWidget::StackItem{ std::move(menu) });
		if (history.size() == 1) {
			refreshTop();
		}
	}
	if (search) {
		_content->showNewContent(search.get(), { anim::type::instant });
		_content->showFast();
	}
}

bool WideSettings::searching() const {
	return IsSearch(_sidebar->controller()->section());
}

bool WideSettings::IsMenuRequest(not_null<Window::SectionMemento*> memento) {
	const auto info = dynamic_cast<Memento*>(memento.get());
	return info
		&& (info->stackSize() == 1)
		&& IsMenu(info->content()->section());
}

bool WideSettings::navigate(
		not_null<Memento*> memento,
		const Window::SectionShow &params) {
	const auto section = memento->content()->section();
	if (IsSearch(section)) {
		if (!searching()) {
			_sidebar->showNewContent(
				memento->content(),
				params.withWay(Way::Forward));
			if (params.animated == anim::type::instant) {
				_sidebar->showFast();
			}
		}
		_sidebar->setInnerFocus();
		return true;
	}
	const auto fromSearch = searching();
	if (fromSearch) {
		_sidebar->showBackFromStackInternal({ anim::type::instant });
		_sidebar->showFast();
		if (IsMenu(section)) {
			return true;
		}
	}
	if (section.type() != Section::Type::Settings) {
		return _content->showInternal(memento, params);
	}
	const auto current = _content->controller()->section();
	_defaultPage.clear();
	if (!fromSearch
		&& !_content->hasStackHistory()
		&& current.type() == Section::Type::Settings
		&& current.settingsType() == section.settingsType()) {
		_content->setInnerFocus();
		return true;
	}
	const auto next = memento->takeStack().front();
	_content->checkBeforeClose(crl::guard(_sidebar.get(), [=] {
		_content->showNewContent(next.get(), params.withWay(Way::ClearStack));
		if (params.animated == anim::type::instant) {
			_content->showFast();
		}
	}));
	return true;
}

bool WideSettings::back() {
	return searching()
		? _sidebar->showBackFromStackInternal({})
		: _content->closeByBackButton();
}

int WideSettings::WidthFor(QSize parent) {
	return std::min(
		parent.width() - 2 * Padding(parent),
		st::settingsSidebarMaxWidth
			+ st::lineWidth
			+ st::settingsContentMaxWidth);
}

QRect WideSettings::layout(
		QSize parent,
		int width,
		SettingsTransition *transition) {
	const auto pad = Padding(parent);
	const auto fullHeight = parent.height() - 2 * pad;
	const auto fullWidth = WidthFor(parent);
	const auto sidebar = std::max(
		st::settingsSidebarMinWidth,
		fullWidth - st::lineWidth - st::settingsContentMaxWidth);
	const auto left = sidebar + st::lineWidth;
	const auto inset = st::settingsSheetInset;
	const auto height = transition
		? transition->heightFor(fullHeight)
		: fullHeight;
	const auto top = transition ? transition->topFor(pad) : pad;
	const auto contentHeight = fullHeight - st::boxRadius - 2 * inset;
	const auto pageHeight = transition
		? transition->contentHeightFor(contentHeight)
		: contentHeight;
	const auto offset = transition
		? transition->offset(width, fullWidth)
		: QPoint();
	const auto x = offset.x();
	const auto y = inset + offset.y();
	_sidebar->updateGeometry(
		{ x, y, sidebar, height - st::boxRadius - y },
		false,
		false,
		0,
		height - y);
	_content->updateGeometry(
		{ x + left, y, fullWidth - left - inset, pageHeight },
		false,
		false,
		0,
		pageHeight + st::boxRadius);
	return { (parent.width() - width) / 2, top, width, height };
}

void WideSettings::paint(QPainter &p, QRect rect) const {
	const auto hq = PainterHighQualityEnabler(p);
	const auto radius = st::boxRadius;
	p.setPen(Qt::NoPen);
	p.setBrush(st::boxDividerBg);
	p.drawRoundedRect(rect, radius, radius);
	const auto sheet = _content->geometry().adjusted(0, 0, 0, radius);
	const auto border = st::lineWidth;
	p.setBrush(st::shadowFg);
	p.drawRoundedRect(
		sheet.adjusted(-border, -border, border, border),
		radius + border,
		radius + border);
	p.setBrush(st::boxBg);
	p.drawRoundedRect(sheet, radius, radius);
	if (const auto rounding = _content->bottomSkipRounding()) {
		rounding->paint(p, sheet, RectPart::FullBottom);
	}
}

} // namespace Info
