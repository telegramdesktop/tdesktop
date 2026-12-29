/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_language.h"

#include "base/platform/base_platform_info.h"
#include "base/event_filter.h"
#include "boxes/language_box.h"
#include "boxes/language_list_loader.h"
#include "boxes/translate_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "platform/platform_translate_provider.h"
#include "settings/sections/settings_main.h"
#include "settings/settings_builder.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/search_field_controller.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_menu_icons.h"

namespace Settings {
namespace {

class Languages final : public AbstractSection {
public:
	Languages(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		not_null<Ui::ScrollArea*> scroll);

	[[nodiscard]] Type id() const override;
	[[nodiscard]] rpl::producer<QString> title() override;
	[[nodiscard]] base::weak_qptr<Ui::RpWidget> createPinnedToTop(
		not_null<QWidget*> parent) override;
	void setInnerFocus() override;

private:
	void scrollTo(Ui::ScrollToRequest request);

	const not_null<Ui::ScrollArea*> _scroll;
	Ui::SlideWrap<Ui::VerticalLayout> *_translation = nullptr;
	LanguageList *_list = nullptr;
	std::unique_ptr<Ui::SearchFieldController> _search;
	QPointer<Ui::InputField> _field;

};

struct Factory final : AbstractSectionFactory {
	object_ptr<AbstractSection> create(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		not_null<Ui::ScrollArea*> scroll,
		rpl::producer<Container> containerValue) const override;

};

object_ptr<AbstractSection> Factory::create(
		not_null<QWidget*> parent,
		not_null<Window::SessionController*> controller,
		not_null<Ui::ScrollArea*> scroll,
		rpl::producer<Container> containerValue) const {
	return object_ptr<Languages>(parent, controller, scroll);
}

Languages::Languages(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<Ui::ScrollArea*> scroll)
: AbstractSection(parent, controller)
, _scroll(scroll) {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	_translation = content->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			content,
			object_ptr<Ui::VerticalLayout>(content)));
	Ui::AddSkip(_translation->entity());
	const auto controls = SetupTranslationControls(
		_translation->entity(),
		controller,
		controller->window().uiShow());
	showFinishes() | rpl::take(1) | rpl::on_next([=] {
		controls.checkHighlight(&controller->window());
	}, lifetime());
	const auto rows = content->add(object_ptr<Ui::VerticalLayout>(content));
	Ui::ResizeFitChild(this, content);
	const auto ready = [=](not_null<LanguageList*> list) {
		_list = list;
		list->mustScrollTo() | rpl::on_next([=](Ui::ScrollToRequest request) {
			scrollTo(request);
		}, list->lifetime());
		if (_search) {
			list->filter(_search->query());
		}
	};
	LoadLanguageList(rows, scroll->heightValue(), ready);
}

Type Languages::id() const {
	return LanguageSectionId();
}

rpl::producer<QString> Languages::title() {
	return tr::lng_settings_language();
}

void Languages::scrollTo(Ui::ScrollToRequest request) {
	if (request.ymin >= 0) {
		const auto y = _list->mapTo(_scroll->widget(), QPoint()).y();
		_scroll->scrollToY(y + request.ymin, y + request.ymax);
	}
}

base::weak_qptr<Ui::RpWidget> Languages::createPinnedToTop(
		not_null<QWidget*> parent) {
	auto search = CreateSectionSearchRow(parent);
	_search = std::move(search.controller);
	_field = search.field.get();
	_field->customUpDown(true);
	_search->queryChanges() | rpl::on_next([=](const QString &query) {
		_translation->toggle(query.isEmpty(), anim::type::instant);
		if (_list) {
			_list->filter(query);
		}
		_scroll->scrollToY(0);
	}, lifetime());
	_field->submits() | rpl::on_next([=] {
		if (_list) {
			_list->activateBySubmit();
		}
	}, lifetime());
	const auto navigate = [=](not_null<QEvent*> e) {
		if (_list && e->type() == QEvent::KeyPress) {
			const auto key = static_cast<QKeyEvent*>(e.get())->key();
			if (key == Qt::Key_Up
				|| key == Qt::Key_Down
				|| key == Qt::Key_PageUp
				|| key == Qt::Key_PageDown) {
				scrollTo(_list->navigate(key, _scroll->height()));
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	};
	base::install_event_filter(search.field, navigate, lifetime());
	return base::make_weak(search.row.get());
}

void Languages::setInnerFocus() {
	if (_field) {
		_field->setFocus();
	}
}

} // namespace

Type LanguageSectionId() {
	static const auto result = std::make_shared<Factory>();
	return result;
}

namespace {

void IndexControls(Builder::SectionBuilder &builder) {
	builder.addControl({
		.id = u"language/show-button"_q,
		.title = tr::lng_translate_settings_show(),
	});
	builder.addControl({
		.id = u"language/translate-chats"_q,
		.title = tr::lng_translate_settings_chat(),
	});
	const auto &settings = Core::App().settings();
	const auto buttonEnabled = Ui::TranslateButtonEnabled(builder.session());
	if (buttonEnabled || settings.translateChatEnabled()) {
		builder.addControl({
			.id = u"language/do-not-translate"_q,
			.title = tr::lng_translate_settings_choose(),
		});
	}
	if (buttonEnabled && Platform::IsTranslateProviderAvailable()) {
		builder.addControl({
			.id = u"language/platform"_q,
			.title = Platform::IsMac()
				? tr::lng_translate_settings_use_platform_mac()
				: tr::lng_translate_settings_use_platform_linux(),
		});
	}
}

const auto kMeta = Builder::BuildHelper(
	{
		.id = LanguageSectionId(),
		.parentId = MainId(),
		.title = &tr::lng_settings_language,
		.icon = &st::menuIconTranslate,
		.indexTitle = false,
	},
	IndexControls);

} // namespace
} // namespace Settings
