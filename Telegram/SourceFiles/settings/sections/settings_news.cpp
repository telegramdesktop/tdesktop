/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_news.h"

#include "api/api_news_interests.h"
#include "apiwrap.h"
#include "core/application.h"
#include "dialogs/dialogs_news_interests.h"
#include "dialogs/dialogs_news_section.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"

namespace Settings {
namespace {

class News final : public Section<News> {
public:
	News(
		QWidget *parent,
		not_null<Window::SessionController*> controller);
	~News();

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();
	void closeLater();
	void save();

	rpl::variable<base::flat_set<int>> _chosen;
	base::flat_set<int> _baseline;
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
		const auto &chosen = _chosen.current();
		auto updated = interests->selected();
		for (const auto id : _baseline) {
			if (!chosen.contains(id)) {
				updated.remove(id);
			}
		}
		for (const auto id : chosen) {
			if (!_baseline.contains(id)) {
				updated.emplace(id);
			}
		}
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

	Ui::ResizeFitChild(this, content);
}

void News::save() {
	auto &interests = controller()->session().api().newsInterests();
	if (_chosen.current() != interests.selected()) {
		interests.save(_chosen.current(), std::move(_saved), nullptr);
	}
}

} // namespace

Type NewsId() {
	return News::Id();
}

} // namespace Settings
