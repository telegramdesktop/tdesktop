/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/settings_builder.h"

#include "api/api_user_privacy.h"
#include "apiwrap.h"
#include "boxes/edit_privacy_box.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_privacy_security.h"
#include "settings/settings_common.h"
#include "settings/settings_common_session.h"
#include "settings/settings_sidebar_button.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_settings.h"

namespace Settings {

PreviewRow AbstractSectionFactory::buildPreview(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		const QString &controlId,
		Fn<void(Type)> showOther) const {
	const auto &registry = Builder::SearchRegistry::Instance();
	const auto builder = registry.builder(this);
	return builder
		? builder->buildPreview(
			container,
			controller,
			controlId,
			std::move(showOther))
		: PreviewRow();
}

} // namespace Settings

namespace Settings::Builder {
namespace {

not_null<Ui::SettingsButton*> AddPreviewAction(
		not_null<Ui::VerticalLayout*> container,
		const HighlightEntry &entry) {
	const auto original = entry.previewButton.data();
	const auto button = AddButtonWithIcon(
		container,
		rpl::single(entry.previewActionTitle),
		st::settingsButtonNoIcon,
		{});
	button->setClickedCallback(crl::guard(original, [=] {
		original->clicked(Qt::NoModifier, Qt::LeftButton);
	}));
	QObject::connect(
		original,
		&QObject::destroyed,
		button.get(),
		&QObject::deleteLater);
	return button;
}

void AddPreviewValue(
		not_null<Ui::SettingsButton*> button,
		rpl::producer<QString> value) {
	const auto &st = button->st();
	const auto height = st.rightLabel.style.font->height;
	auto padding = st.padding;
	padding.setBottom(padding.bottom() + height);
	button->setPaddingOverride(padding);
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		button.get(),
		st.rightLabel);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	rpl::combine(
		button->sizeValue(),
		std::move(value)
	) | rpl::on_next([=, &st](QSize size, const QString &text) {
		label->setText(text);
		const auto width = size.width()
			- st.padding.left()
			- st.padding.right();
		label->resizeToWidth(std::max(width, 1));
		label->moveToLeft(
			st.padding.left(),
			size.height() - padding.bottom());
	}, label->lifetime());
}

[[nodiscard]] QString ResolveTitle(rpl::producer<QString> title) {
	auto result = QString();
	auto lifetime = rpl::lifetime();
	std::move(title).start(
		[&](QString value) { result = std::move(value); },
		[](auto&&) {},
		[] {},
		lifetime);
	return result;
}

} // namespace

BuildHelper::BuildHelper(
	SectionMeta &&meta,
	FnMut<void(SectionBuilder&)> method)
: build(Build([this](SectionBuilder &builder) { _method(builder); }))
, _meta(std::move(meta))
, _method(std::move(method)) {
	Expects(_method != nullptr);

	SearchRegistry::Instance().add(&_meta, this);
}

PreviewRow BuildHelper::buildPreview(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		const QString &controlId,
		Fn<void(Type)> showOther) const {
	if (controlId.isEmpty()
		|| !ranges::contains(
			index(&controller->session()),
			controlId,
			&SearchEntry::id)) {
		return {};
	}
	return BuildPreview(
		container,
		controller,
		controlId,
		title(),
		std::move(showOther),
		[=](SectionBuilder &builder) { _method(builder); });
}

PreviewRow BuildHelper::BuildPreview(
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		const QString &controlId,
		QString sectionTitle,
		Fn<void(Type)> showOther,
		FnMut<void(SectionBuilder&)> method) {
	auto &lifetime = container->lifetime();
	const auto highlights = lifetime.make_state<HighlightRegistry>(controlId);
	auto content = object_ptr<Ui::VerticalLayout>(container);
	auto wrapper = object_ptr<Ui::OverrideMargins>(
		container,
		std::move(content));
	const auto inner = container->add(std::move(wrapper))->entity();
	auto context = WidgetContext{
		.container = static_cast<Ui::VerticalLayout*>(inner),
		.controller = controller,
		.showOther = std::move(showOther),
		.isPaused = Window::PausedIn(
			controller,
			Window::GifPauseReason::Layer),
		.highlights = highlights,
	};
	auto builder = SectionBuilder(std::move(context));
	method(builder);
	for (const auto &[id, entry] : *highlights) {
		const auto widget = dynamic_cast<Ui::RpWidget*>(entry.widget.data());
		if (widget
			&& widget->isVisibleTo(container)
			&& !dynamic_cast<Ui::FlatLabel*>(widget)) {
			return {
				(entry.previewButton
					? AddPreviewAction(container, entry).get()
					: widget),
				(entry.previewTitle.isEmpty()
					? sectionTitle
					: entry.previewTitle),
			};
		}
	}
	return {};
}

SectionBuildMethod BuildHelper::Build(Fn<void(SectionBuilder&)> method) {
	return [method = std::move(method)](
		not_null<Ui::VerticalLayout*> container,
		not_null<Window::SessionController*> controller,
		Fn<void(Type)> showOther,
		rpl::producer<> showFinished) {
		auto &lifetime = container->lifetime();
		const auto highlights = lifetime.make_state<HighlightRegistry>();
		const auto isPaused = Window::PausedIn(
			controller,
			Window::GifPauseReason::Layer);
		const auto inner = container->add(
			object_ptr<Ui::OverrideMargins>(
				container,
				object_ptr<Ui::VerticalLayout>(container)));
		auto context = WidgetContext{
			.container = static_cast<Ui::VerticalLayout*>(inner->entity()),
			.controller = controller,
			.showOther = std::move(showOther),
			.isPaused = isPaused,
			.highlights = highlights,
			.showFinished = rpl::duplicate(showFinished),
		};
		auto builder = SectionBuilder(std::move(context));
		method(builder);

		std::move(showFinished) | rpl::on_next([=] {
			for (const auto &[id, entry] : *highlights) {
				if (entry.widget) {
					controller->checkHighlightControl(
						id,
						entry.widget,
						base::duplicate(entry.args));
				}
			}
		}, lifetime);
	};
}

SearchRegistry &SearchRegistry::Instance() {
	static SearchRegistry instance;
	return instance;
}

void SearchRegistry::add(
		not_null<const SectionMeta*> meta,
		not_null<const BuildHelper*> builder) {
	_sections[meta->id] = meta;
	_builders[meta->id.get()] = builder;
	_indexers.push_back(builder);
}

const BuildHelper *SearchRegistry::builder(
		const AbstractSectionFactory *section) const {
	const auto it = _builders.find(section);
	return (it != _builders.end()) ? it->second : nullptr;
}

std::vector<SearchEntry> SearchRegistry::collectAll(
		not_null<Main::Session*> session) const {
	auto result = std::vector<SearchEntry>();
	for (const auto &[sectionId, meta] : _sections) {
		if (meta->parentId && meta->indexTitle) {
			result.push_back({
				.title = (*meta->title)(tr::now),
				.section = sectionId,
				.icon = { meta->icon },
			});
		}
	}
	for (const auto &builder : _indexers) {
		auto entries = builder->index(session);
		result.insert(result.end(), entries.begin(), entries.end());
	}
	return result;
}

QString SearchRegistry::sectionTitle(Type sectionId) const {
	const auto it = _sections.find(sectionId);
	return (it != _sections.end()) ? (*it->second->title)(tr::now) : QString();
}

QString SearchRegistry::sectionPath(Type sectionId, bool parentsOnly) const {
	auto parts = QStringList();
	auto current = sectionId;
	while (current) {
		if (const auto title = sectionTitle(current); !title.isEmpty()) {
			parts.prepend(title);
		}
		const auto it = _sections.find(current);
		current = (it != _sections.end()) ? it->second->parentId : nullptr;
	}
	if (parts.size() > 1 && parentsOnly) {
		parts.pop_back();
	}
	return parts.join(u" > "_q);
}

QString BuildHelper::title() const {
	return (*_meta.title)(tr::now);
}

std::vector<SearchEntry> BuildHelper::index(
		not_null<Main::Session*> session) const {
	auto entries = std::vector<SearchEntry>();
	auto builder = SectionBuilder(SearchContext{
		.sectionId = _meta.id,
		.session = session,
		.entries = &entries,
	});
	_method(builder);
	for (auto &entry : entries) {
		if (!entry.section) {
			entry.section = _meta.id;
		}
	}
	return entries;
}

SectionBuilder::SectionBuilder(BuildContext context)
: _context(std::move(context)) {
}

void SectionBuilder::add(FnMut<void(const BuildContext &ctx)> method) {
	Expects(method != nullptr);

	method(_context);
}

Ui::VerticalLayout *SectionBuilder::scope(
		FnMut<void()> method,
		rpl::producer<bool> shown,
		FnMut<void(ToggledScopePtr)> hook) {
	auto result = (Ui::VerticalLayout*)nullptr;
	v::match(_context, [&](WidgetContext &wctx) {
		const auto outer = wctx.container;
		const auto title = wctx.highlights
			? wctx.highlights->subsectionTitle
			: QString();
		const auto toggled = (shown || hook);
		const auto wrap = toggled
			? outer->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					outer,
					object_ptr<Ui::VerticalLayout>(outer)))
			: nullptr;
		const auto inner = wrap
			? wrap->entity()
			: outer->add(object_ptr<Ui::VerticalLayout>(outer));
		wctx.container = inner;
		method();
		if (shown) {
			wrap->toggleOn(std::move(shown));
			wrap->finishAnimating();
		}
		if (hook) {
			hook(wrap);
		}
		wctx.container = outer;
		if (wctx.highlights) {
			wctx.highlights->subsectionTitle = title;
		}
		result = inner;
	}, [&](const SearchContext &sctx) {
		method();
	});
	return result;
}

Ui::RpWidget *SectionBuilder::add(
		FnMut<WidgetToAdd(const WidgetContext &ctx)> widget,
		FnMut<SearchEntry()> search) {
	auto result = (Ui::RpWidget*)nullptr;
	add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			auto w = widget ? widget(wctx) : WidgetToAdd();
			if (!w) {
				return;
			}
			result = w.widget.data();
			wctx.container->add(std::move(w.widget), w.margin, w.align);

			auto entry = search ? search() : SearchEntry();
			if (entry && wctx.highlights) {
				wctx.highlights->push_back({
					std::move(entry.id),
					{ result, std::move(w.highlight) },
				});
			}
		}, [&](const SearchContext &sctx) {
			if (auto entry = search ? search() : SearchEntry()) {
				entry.section = sctx.sectionId;
				sctx.entries->push_back(std::move(entry));
			}
		});
	});
	return result;
}

Ui::RpWidget *SectionBuilder::addControl(ControlArgs &&args) {
	if (auto shown = base::take(args.shown)) {
		auto result = (Ui::RpWidget*)nullptr;
		scope([&] {
			result = addControl(std::move(args));
		}, std::move(shown));
		return result;
	}
	const auto widget = [&](const WidgetContext &ctx) {
		return WidgetToAdd{
			.widget = args.factory ? args.factory(ctx.container) : nullptr,
			.margin = args.margin,
			.align = args.align,
			.highlight = std::move(args.highlight),
		};
	};
	const auto search = [&] {
		return SearchEntry{
			.id = std::move(args.id),
			.title = ResolveTitle(std::move(args.title)),
			.keywords = std::move(args.keywords),
			.directSection = args.directSection,
			.icon = std::move(args.searchIcon),
			.checkIcon = args.searchCheckIcon,
		};
	};
	return add(widget, search);
}

Ui::SettingsButton *SectionBuilder::addButton(ButtonArgs &&args) {
	const auto &st = args.st ? *args.st : st::settingsButton;
	const auto context = std::get_if<WidgetContext>(&_context);
	const auto preview = context
		&& !args.id.isEmpty()
		&& context->previewControlId() == args.id;
	const auto direct = args.onClick ? nullptr : args.targetSection;
	auto iconForSearch = IconDescriptor{ args.icon.icon };
	const auto factory = [&](not_null<Ui::VerticalLayout*> container) {
		const auto parent = args.container ? args.container : container.get();
		auto button = context->selection
			? object_ptr<SidebarButton>(
				parent,
				rpl::duplicate(args.title),
				args.icon.icon,
				args.targetSection
					? SidebarButton::Role::Section
					: SidebarButton::Role::Action,
				args.targetSection
					? context->selection->value() | rpl::map(
						rpl::mappers::_1 == args.targetSection
					) | rpl::distinct_until_changed()
					: rpl::producer<bool>(rpl::single(false)))
			: CreateButtonWithIcon(
				parent,
				rpl::duplicate(args.title),
				st,
				std::move(args.icon));
		if (button && args.onClick) {
			button->addClickHandler(std::move(args.onClick));
		} else if (button && direct) {
			button->addClickHandler([=, show = context->showOther] {
				show(direct);
			});
		}
		if (args.label && preview) {
			AddPreviewValue(button.data(), std::move(args.label));
		} else if (args.label) {
			CreateRightLabel(
				button.data(),
				std::move(args.label),
				st,
				rpl::duplicate(args.title));
		}
		if (args.toggled) {
			button->toggleOn(std::move(args.toggled));
		}
		return button;
	};
	return static_cast<Ui::SettingsButton*>(addControl({
		.factory = factory,
		.id = std::move(args.id),
		.title = rpl::duplicate(args.title),
		.highlight = std::move(args.highlight),
		.shown = std::move(args.shown),

		.keywords = std::move(args.keywords),
		.directSection = direct,
		.searchIcon = std::move(iconForSearch),
	}));
}

Ui::SettingsButton *SectionBuilder::addSectionButton(SectionArgs &&args) {
	const auto wctx = std::get_if<WidgetContext>(&_context);
	const auto showOther = wctx ? wctx->showOther : nullptr;
	const auto target = args.targetSection;
	return addButton({
		.title = std::move(args.title),
		.targetSection = target,
		.icon = std::move(args.icon),
		.onClick = [=] { showOther(target); },
		.keywords = std::move(args.keywords),
	});
}

void SectionBuilder::addDivider() {
	v::match(_context, [&](WidgetContext &ctx) {
		if (ctx.highlights) {
			ctx.highlights->subsectionTitle.clear();
		}
		if (ctx.selection) {
			Ui::AddSkip(ctx.container);
		} else {
			Ui::AddDivider(ctx.container);
		}
	}, [](const SearchContext &) {
	});
}

void SectionBuilder::addSkip() {
	v::match(_context, [&](const WidgetContext &ctx) {
		Ui::AddSkip(ctx.container);
	}, [](const SearchContext &) {
	});
}

void SectionBuilder::addSkip(int height) {
	v::match(_context, [&](const WidgetContext &ctx) {
		Ui::AddSkip(ctx.container, height);
	}, [](const SearchContext &) {
	});
}

void SectionBuilder::addDividerText(rpl::producer<QString> text) {
	v::match(_context, [&](const WidgetContext &ctx) {
		Ui::AddDividerText(ctx.container, std::move(text));
	}, [](const SearchContext &) {
	});
}

Ui::SettingsButton *SectionBuilder::addPremiumButton(PremiumButtonArgs &&args) {
	const auto result = addButton({
		.id = std::move(args.id),
		.title = std::move(args.title),
		.targetSection = std::move(args.targetSection),
		.label = std::move(args.label),
		.onClick = std::move(args.onClick),
		.keywords = std::move(args.keywords),
	});
	if (result) {
		AddPremiumStar(
			result,
			args.credits,
			v::get<WidgetContext>(_context).isPaused);
	}
	return result;
}

Ui::SettingsButton *SectionBuilder::addPrivacyButton(PrivacyButtonArgs &&args) {
	const auto context = std::get_if<WidgetContext>(&_context);
	if (context
		&& !context->previewControlId().isEmpty()
		&& context->previewControlId() != args.id) {
		return nullptr;
	}
	const auto controller = this->controller();
	const auto session = this->session();

	const auto button = addButton({
		.id = args.id,
		.title = rpl::duplicate(args.title),
		.st = &st::settingsButtonNoIcon,
		.label = context
			? PrivacyButtonLabel(session, args.key)
			: nullptr,
		.keywords = args.keywords,
	});
	if (button) {
		const auto id = args.id;
		const auto premium = args.premium;
		const auto shower = Ui::CreateChild<rpl::lifetime>(button);
		const auto factory = args.controllerFactory;
		button->addClickHandler([=, key = args.key] {
			*shower = session->api().userPrivacy().value(
				key
			) | rpl::take(
				1
			) | rpl::on_next(crl::guard(controller, [=](
					const Api::UserPrivacy::Rule &value) {
				controller->show(Box<EditPrivacyBox>(
					controller,
					factory(),
					value));
			}));
		});
		if (premium) {
			AddPrivacyPremiumStar(
				button,
				session,
				std::move(args.title),
				st::settingsButtonNoIcon.padding);
		}
	}
	return button;
}

Ui::Checkbox *SectionBuilder::addCheckbox(CheckboxArgs &&args) {
	const auto factory = [&](not_null<Ui::VerticalLayout*> container) {
		return object_ptr<Ui::Checkbox>(
			container,
			ResolveTitle(rpl::duplicate(args.title)),
			args.checked,
			st::settingsCheckbox);
	};
	return static_cast<Ui::Checkbox*>(addControl({
		.factory = factory,
		.id = std::move(args.id),
		.title = rpl::duplicate(args.title),
		.margin = st::settingsCheckboxPadding,
		.highlight = std::move(args.highlight),
		.shown = std::move(args.shown),
		.keywords = std::move(args.keywords),
		.searchCheckIcon = (args.checked
			? SearchEntryCheckIcon::Checked
			: SearchEntryCheckIcon::Unchecked),
	}));
}

void SectionBuilder::addSubsectionTitle(SubsectionTitleArgs &&args) {
	v::match(_context, [&](WidgetContext &ctx) {
		const auto title = AddSubsectionTitle(
			ctx.container,
			rpl::duplicate(args.title));
		if (!ctx.previewControlId().isEmpty()) {
			ctx.highlights->subsectionTitle = title->accessibilityName();
		}
		if (!args.id.isEmpty()
			&& ctx.highlights
			&& ctx.previewControlId().isEmpty()) {
			ctx.highlights->push_back({
				args.id,
				{ title.get(), SubsectionTitleHighlight() },
			});
		}
	}, [&](const SearchContext &ctx) {
		if (!args.id.isEmpty()) {
			ctx.entries->push_back({
				.id = std::move(args.id),
				.title = ResolveTitle(std::move(args.title)),
				.keywords = std::move(args.keywords),
				.section = ctx.sectionId,
				.icon = std::move(args.icon),
			});
		}
	});
}

void SectionBuilder::addSubsectionTitle(rpl::producer<QString> text) {
	addSubsectionTitle({ .title = std::move(text) });
}

Ui::VerticalLayout *SectionBuilder::container() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return ctx.container.get();
	}, [](const SearchContext &) -> Ui::VerticalLayout* {
		return nullptr;
	});
}

bool SectionBuilder::needsControlData(QStringView id) const {
	const auto ctx = std::get_if<WidgetContext>(&_context);
	return ctx
		&& (ctx->previewControlId().isEmpty()
			|| ctx->previewControlId() == id);
}

Window::SessionController *SectionBuilder::controller() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return ctx.controller.get();
	}, [](const SearchContext &) -> Window::SessionController* {
		return nullptr;
	});
}

not_null<Main::Session*> SectionBuilder::session() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return &ctx.controller->session();
	}, [](const SearchContext &ctx) {
		return ctx.session.get();
	});
}

Fn<void(Type)> SectionBuilder::showOther() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return ctx.showOther;
	}, [](const SearchContext &) -> Fn<void(Type)> {
		return nullptr;
	});
}

rpl::producer<> SectionBuilder::showFinishes() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return rpl::duplicate(ctx.showFinished);
	}, [](const SearchContext &) { return rpl::producer<>(); });
}

HighlightRegistry *SectionBuilder::highlights() const {
	return v::match(_context, [](const WidgetContext &ctx) {
		return ctx.highlights;
	}, [](const SearchContext &) -> HighlightRegistry* {
		return nullptr;
	});
}

} // namespace Settings::Builder
