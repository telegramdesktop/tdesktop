/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_news.h"

#include "api/api_news_hidden_channels.h"
#include "api/api_news_interests.h"
#include "api/api_news_settings.h"
#include "apiwrap.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_section.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mtproto/mtproto_response.h"
#include "settings/sections/settings_news_hidden_channels.h"
#include "settings/settings_common_session.h"
#include "ui/boxes/choose_language_box.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_choose_date_time.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

[[nodiscard]] QString DraftTranslateTo(
		const Api::NewsForYouSettings &settings,
		const QString &fallback) {
	return settings.translateTo.isEmpty() ? fallback : settings.translateTo;
}

[[nodiscard]] std::optional<LanguageId> PickerLanguage(const QString &code) {
	for (const auto id : Ui::TranslationLanguages()) {
		if (id.twoLetterCode() == code) {
			return id;
		}
	}
	return std::nullopt;
}

[[nodiscard]] base::flat_set<QString> PickerCodes(
		const std::vector<LanguageId> &ids) {
	auto result = base::flat_set<QString>();
	for (const auto id : ids) {
		result.emplace(id.twoLetterCode());
	}
	return result;
}

template <typename Value>
[[nodiscard]] base::flat_set<Value> ApplyChanges(
		base::flat_set<Value> to,
		const base::flat_set<Value> &was,
		const base::flat_set<Value> &now) {
	for (const auto &value : was) {
		if (!now.contains(value)) {
			to.remove(value);
		}
	}
	for (const auto &value : now) {
		if (!was.contains(value)) {
			to.emplace(value);
		}
	}
	return to;
}

[[nodiscard]] base::flat_set<int> VisibleFolders(
		const base::flat_set<int> &ids,
		const std::vector<Data::ChatFilter> &list) {
	auto result = base::flat_set<int>();
	for (const auto &filter : list) {
		const auto id = filter.id();
		if (id && ids.contains(id)) {
			result.emplace(id);
		}
	}
	return result;
}

[[nodiscard]] base::flat_set<int> ReconcileFolders(
		const base::flat_set<int> &draft,
		const base::flat_set<int> &saved,
		const std::vector<Data::ChatFilter> &list) {
	auto result = saved;
	for (const auto &filter : list) {
		const auto id = filter.id();
		if (draft.contains(id) && Dialogs::NewsFolderShown(filter, saved)) {
			result.emplace(id);
		} else {
			result.remove(id);
		}
	}
	return result;
}

[[nodiscard]] TextWithEntities TranslateToLink(const QString &code) {
	return tr::link(tr::marked(
		Dialogs::NewsLanguageName(code)
	).append(Ui::Text::IconEmoji(&st::scheduleRepeatDropdownArrow)));
}

class News final : public Section<News> {
public:
	News(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~News();

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();
	void setupTranslation(not_null<Ui::VerticalLayout*> container);
	void applyForYou(const Api::NewsForYouSettings &value);
	void setupSources(not_null<Ui::VerticalLayout*> container);
	void setupFolders(not_null<Ui::VerticalLayout*> container);
	void applySources(const Api::NewsAddedSources &value);
	void chooseTranslateTo();
	void chooseSkip();
	void setupHiddenChannels(not_null<Ui::VerticalLayout*> container);
	void setupExpandedView(not_null<Ui::VerticalLayout*> container);
	void closeLater();
	void save();

	[[nodiscard]] Api::NewsForYouSettings chosenForYou() const;

	rpl::variable<base::flat_set<int>> _chosen;
	base::flat_set<int> _baseline;
	std::optional<Api::NewsForYouSettings> _forYou;
	QString _translateFallback;
	rpl::variable<bool> _translate;
	rpl::variable<QString> _translateTo;
	rpl::variable<base::flat_set<QString>> _skip;
	std::optional<Api::NewsAddedSources> _sources;
	rpl::variable<bool> _includeArchive;
	rpl::variable<base::flat_set<int>> _folders;
	rpl::variable<int> _hiddenChannels;
	Ui::SettingsButton *_expanded = nullptr;
	Fn<void()> _saved;

};

News::News(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	const auto news = dynamic_cast<Dialogs::NewsSection*>(
		controller->content()->firstSection());
	if (!news) {
		closeLater();
		return;
	}
	_saved = news->startSettingsVisit();
	setupContent();

	news->death(
	) | rpl::on_next([=] {
		closeLater();
	}, lifetime());
}

News::~News() {
	if (_saved && !Core::Quitting()) {
		save();
	}
}

void News::closeLater() {
	crl::on_main(this, [=] {
		if (controller()->content()->isAncestorOf(this)) {
			controller()->showBackFromStack();
		} else {
			controller()->hideSpecialLayer();
		}
	});
}

rpl::producer<QString> News::title() {
	return tr::lng_news_settings_title();
}

void News::setupContent() {
	using Status = Api::NewsInterestsStatus;

	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	const auto interests = &controller()->session().api().newsInterests();
	_baseline = interests->selected();
	_chosen = _baseline;
	interests->reload();

	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, tr::lng_news_interests());

	auto text = interests->statusValue(
	) | rpl::map([](Status status) {
		return (status == Status::Loading)
			? tr::lng_contacts_loading()
			: tr::lng_news_interests_load_error();
	}) | rpl::flatten_latest();
	const auto label = content->add(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			content,
			object_ptr<Ui::FlatLabel>(
				content,
				std::move(text),
				st::boxLabel),
			st::boxRowPadding));
	const auto pills = content->add(
		object_ptr<Ui::SlideWrap<Dialogs::NewsInterestsSelector>>(
			content,
			object_ptr<Dialogs::NewsInterestsSelector>(
				content,
				controller(),
				Window::GifPauseReason::Layer,
				&_chosen),
			st::boxRowPadding));

	interests->changes(
	) | rpl::on_next([=] {
		auto updated = ApplyChanges(
			interests->selected(),
			_baseline,
			_chosen.current());
		_baseline = interests->selected();
		_chosen = std::move(updated);
	}, lifetime());

	rpl::combine(
		interests->statusValue(),
		rpl::single(rpl::empty) | rpl::then(interests->changes())
	) | rpl::on_next([=](Status status, rpl::empty_value) {
		const auto shown = (status != Status::Failed)
			&& !interests->categories().empty();
		pills->toggle(shown, anim::type::instant);
		label->toggle(!shown, anim::type::instant);
	}, lifetime());

	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_news_settings_interests_about());

	setupTranslation(content);
	setupSources(content);
	setupHiddenChannels(content);
	setupExpandedView(content);

	Ui::ResizeFitChild(this, content);
}

void News::setupTranslation(not_null<Ui::VerticalLayout*> container) {
	using ForYou = std::optional<Api::NewsForYouSettings>;

	const auto settings = &controller()->session().api().newsSettings();
	_translateFallback = Core::App().settings().translateTo().twoLetterCode();
	if (const auto &value = settings->forYou()) {
		applyForYou(*value);
	} else {
		settings->reload();
	}

	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	wrap->toggle(_forYou.has_value(), anim::type::instant);
	const auto content = wrap->entity();

	Ui::AddSkip(content);
	const auto title = content->add(
		object_ptr<Ui::FlatLabel>(
			content,
			tr::lng_news_settings_translate_to(
				lt_language,
				_translateTo.value() | rpl::map(TranslateToLink),
				tr::marked),
			st::defaultSubsectionTitle),
		st::defaultSubsectionTitlePadding);
	title->setClickHandlerFilter([=](const auto &...) {
		chooseTranslateTo();
		return false;
	});

	const auto translate = content->add(
		object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_news_settings_translate(),
			st::settingsButtonNoIcon)
	)->toggleOn(_translate.value());
	translate->toggledChanges(
	) | rpl::on_next([=](bool toggled) {
		_translate = toggled;
	}, translate->lifetime());
	Ui::AddSkip(content);

	const auto skip = content->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			content,
			object_ptr<Ui::VerticalLayout>(content)));
	skip->toggle(_translate.current(), anim::type::instant);
	skip->toggleOn(_translate.value());
	const auto languages = skip->entity();
	Ui::AddDivider(languages);
	Ui::AddSkip(languages);
	Ui::AddSubsectionTitle(languages, tr::lng_news_settings_translate_skip());
	languages->add(
		object_ptr<Dialogs::NewsLanguagesSelector>(
			languages,
			&_skip,
			[=] { chooseSkip(); }),
		st::boxRowPadding);
	Ui::AddSkip(languages);

	settings->forYouValue(
	) | rpl::filter([](const ForYou &value) {
		return value.has_value();
	}) | rpl::on_next([=](const ForYou &value) {
		applyForYou(*value);
		wrap->show(anim::type::normal);
	}, lifetime());
}

void News::setupHiddenChannels(not_null<Ui::VerticalLayout*> container) {
	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	const auto inner = wrap->entity();

	Ui::AddDivider(inner);
	Ui::AddSkip(inner);
	AddButtonWithLabel(
		inner,
		tr::lng_news_hidden_channels(),
		_hiddenChannels.value() | rpl::map([](int count) {
			return QString::number(count);
		}),
		st::settingsButtonNoIcon
	)->addClickHandler([=] { showOther(NewsHiddenChannelsId()); });
	Ui::AddSkip(inner);
	Ui::AddDividerText(inner, tr::lng_news_hidden_channels_about());

	wrap->toggleOn(_hiddenChannels.value() | rpl::map(rpl::mappers::_1 > 0));

	Api::RequestNewsHiddenChannels(
		&controller()->session(),
		QString(),
		QString(),
		1,
		crl::guard(this, [=](Api::NewsHiddenChannelsSlice &&slice) {
			_hiddenChannels = slice.total;
		}));
}

void News::setupExpandedView(not_null<Ui::VerticalLayout*> container) {
	const auto settings = &controller()->session().api().newsSettings();
	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	const auto content = wrap->entity();

	Ui::AddSkip(content);
	_expanded = content->add(
		object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_news_settings_expanded(),
			st::settingsButtonNoIcon)
	)->toggleOn(settings->expandedViewValue(
	) | rpl::map([](std::optional<bool> value) {
		return value.value_or(false);
	}));
	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_news_settings_expanded_about());

	wrap->toggleOn(settings->expandedViewValue(
	) | rpl::map([](std::optional<bool> value) {
		return value.has_value();
	}));
}

void News::applyForYou(const Api::NewsForYouSettings &value) {
	const auto was = std::exchange(_forYou, value);
	if (!was) {
		_translate = !value.translateTo.isEmpty();
		_translateTo = DraftTranslateTo(value, _translateFallback);
		_skip = value.doNotTranslate;
		return;
	}
	if (_translate.current() == !was->translateTo.isEmpty()) {
		_translate = !value.translateTo.isEmpty();
	}
	if (_translateTo.current() == DraftTranslateTo(*was, _translateFallback)) {
		_translateTo = DraftTranslateTo(value, _translateFallback);
	}
	_skip = ApplyChanges(
		value.doNotTranslate,
		was->doNotTranslate,
		_skip.current());
}

void News::setupSources(not_null<Ui::VerticalLayout*> container) {
	using Sources = std::optional<Api::NewsAddedSources>;

	const auto settings = &controller()->session().api().newsSettings();
	if (const auto &value = settings->sources()) {
		applySources(*value);
	} else {
		settings->reload();
	}

	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	wrap->toggle(_sources.has_value(), anim::type::instant);
	const auto content = wrap->entity();

	Ui::AddDivider(content);
	Ui::AddSkip(content);
	const auto archive = content->add(
		object_ptr<Ui::SettingsButton>(
			content,
			tr::lng_news_settings_archive(),
			st::settingsButtonNoIcon)
	)->toggleOn(_includeArchive.value());
	archive->toggledChanges(
	) | rpl::on_next([=](bool toggled) {
		_includeArchive = toggled;
	}, archive->lifetime());
	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_news_settings_archive_about());

	const auto filters = &controller()->session().data().chatsFilters();
	if (filters->loaded()) {
		setupFolders(content);
	} else {
		filters->changed(
		) | rpl::filter([=] {
			return filters->loaded();
		}) | rpl::take(1) | rpl::on_next([=] {
			setupFolders(content);
		}, lifetime());
		filters->load();
	}

	filters->changed(
	) | rpl::on_next([=] {
		if (_sources) {
			_folders = ReconcileFolders(
				_folders.current(),
				_sources->filterIds,
				filters->list());
		}
	}, lifetime());

	settings->sourcesValue(
	) | rpl::filter([](const Sources &value) {
		return value.has_value();
	}) | rpl::on_next([=](const Sources &value) {
		applySources(*value);
		wrap->show(anim::type::normal);
	}, lifetime());
}

void News::setupFolders(not_null<Ui::VerticalLayout*> container) {
	using Sources = std::optional<Api::NewsAddedSources>;

	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container)));
	const auto inner = wrap->entity();

	Ui::AddSkip(inner);
	Ui::AddSubsectionTitle(inner, tr::lng_news_settings_folders());
	const auto selector = inner->add(
		object_ptr<Dialogs::NewsFoldersSelector>(
			inner,
			controller(),
			Window::GifPauseReason::Layer,
			&_folders),
		st::boxRowPadding);
	Ui::AddSkip(inner);
	Ui::AddDividerText(inner, tr::lng_news_settings_folders_about());

	const auto settings = &controller()->session().api().newsSettings();
	const auto filters = &controller()->session().data().chatsFilters();
	rpl::combine(
		settings->sourcesValue(
		) | rpl::filter([](const Sources &value) {
			return value.has_value();
		}),
		rpl::single(rpl::empty) | rpl::then(filters->changed())
	) | rpl::on_next([=](const Sources &value, rpl::empty_value) {
		selector->refresh(value->filterIds);
		wrap->toggle(!selector->ids().empty(), anim::type::instant);
	}, lifetime());
}

void News::applySources(const Api::NewsAddedSources &value) {
	const auto was = std::exchange(_sources, value);
	if (!was) {
		_includeArchive = !value.excludeArchive;
		_folders = value.filterIds;
		return;
	}
	if (_includeArchive.current() == !was->excludeArchive) {
		_includeArchive = !value.excludeArchive;
	}
	_folders = ApplyChanges(
		value.filterIds,
		was->filterIds,
		_folders.current());
}

void News::chooseTranslateTo() {
	auto selected = std::vector<LanguageId>();
	if (const auto id = PickerLanguage(_translateTo.current())) {
		selected.push_back(*id);
	}
	controller()->show(Box(
		Ui::ChooseLanguageBox,
		tr::lng_languages(),
		crl::guard(this, [=](std::vector<LanguageId> ids) {
			Expects(!ids.empty());

			_translateTo = ids.front().twoLetterCode();
		}),
		std::move(selected),
		false,
		nullptr));
}

void News::chooseSkip() {
	auto selected = std::vector<LanguageId>();
	for (const auto &code : _skip.current()) {
		if (const auto id = PickerLanguage(code)) {
			selected.push_back(*id);
		}
	}
	const auto was = PickerCodes(selected);
	controller()->show(Box(
		Ui::ChooseLanguageBox,
		tr::lng_translate_settings_choose(),
		crl::guard(this, [=](std::vector<LanguageId> ids) {
			_skip = ApplyChanges(_skip.current(), was, PickerCodes(ids));
		}),
		std::move(selected),
		true,
		nullptr));
}

Api::NewsForYouSettings News::chosenForYou() const {
	return {
		.translateTo = (_translate.current()
			? _translateTo.current()
			: QString()),
		.doNotTranslate = _skip.current(),
	};
}

void News::save() {
	auto &api = controller()->session().api();
	auto &interests = api.newsInterests();
	const auto chosen = _chosen.current();
	const auto forYou = chosenForYou();
	const auto saveInterests = (chosen != interests.selected());
	const auto saveForYou = _forYou && (forYou != *_forYou);
	const auto &filters = controller()->session().data().chatsFilters();
	const auto excludeArchive = !_includeArchive.current();
	const auto folders = VisibleFolders(_folders.current(), filters.list());
	const auto saveArchive = _sources
		&& (excludeArchive != _sources->excludeArchive);
	const auto saveFolders = _sources
		&& (folders != VisibleFolders(_sources->filterIds, filters.list()));
	const auto saveSources = saveArchive || saveFolders;
	const auto expanded = _expanded->toggled();
	const auto expandedWas = api.newsSettings().expandedView();
	const auto saveExpanded = expandedWas && (expanded != *expandedWas);
	const auto count = int(saveInterests)
		+ int(saveForYou)
		+ int(saveSources)
		+ int(saveExpanded);
	if (!count) {
		return;
	}
	const auto left = std::make_shared<int>(count);
	const auto done = [=, saved = std::move(_saved)] {
		if (!--*left) {
			saved();
		}
	};
	const auto show = controller()->uiShow();
	const auto forYouFailed = [=](const MTP::Error &error) {
		if (!MTP::IgnoreError(error)) {
			show->showToast(tr::lng_news_translate_offer_error(tr::now));
		}
	};
	const auto failed = [=](const MTP::Error &error) {
		MTP::ShowErrorFallback(show, error);
	};
	if (saveExpanded) {
		api.newsSettings().saveExpandedView(expanded, done, failed);
	}
	if (saveInterests) {
		interests.save(chosen, done, nullptr);
	}
	if (saveForYou) {
		api.newsSettings().saveForYou(forYou, done, forYouFailed);
	}
	if (saveSources) {
		api.newsSettings().saveSources(
			saveArchive ? std::make_optional(excludeArchive) : std::nullopt,
			saveFolders ? std::make_optional(folders) : std::nullopt,
			done,
			failed);
	}
}

} // namespace

Type NewsId() {
	return News::Id();
}

} // namespace Settings
