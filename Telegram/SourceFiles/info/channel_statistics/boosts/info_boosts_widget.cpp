/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/channel_statistics/boosts/info_boosts_widget.h"

#include "data/data_peer.h"
#include "info/channel_statistics/boosts/info_boosts_inner_widget.h"
#include "info/info_controller.h"
#include "info/info_memento.h"
#include "lang/lang_keys.h"
#include "ui/toast/toast.h"
#include "ui/ui_utility.h"

namespace Info::Boosts {

Memento::Memento(not_null<Controller*> controller)
: ContentMemento(controller->statisticsTag()) {
}

Memento::Memento(not_null<PeerData*> peer, bool storyBoostsRequired)
: ContentMemento(Info::Statistics::Tag{ peer, {}, {} })
, _storyBoostsRequired(storyBoostsRequired) {
}

Memento::~Memento() = default;

Section Memento::section() const {
	return Section(Section::Type::Boosts);
}

void Memento::setState(SavedState state) {
	_state = std::move(state);
}

Memento::SavedState Memento::state() {
	return base::take(_state);
}

bool Memento::takeStoryBoostsRequired() {
	return base::take(_storyBoostsRequired);
}

object_ptr<ContentWidget> Memento::createWidget(
		QWidget *parent,
		not_null<Controller*> controller,
		const QRect &geometry) {
	auto result = object_ptr<Widget>(parent, controller);
	result->setInternalState(geometry, this);
	return result;
}

Widget::Widget(
	QWidget *parent,
	not_null<Controller*> controller)
: ContentWidget(parent, controller)
, _inner(setInnerWidget(
	object_ptr<InnerWidget>(
		this,
		controller,
		controller->statisticsTag().peer))) {
	_inner->showRequests(
	) | rpl::on_next([=](InnerWidget::ShowRequest request) {
	}, _inner->lifetime());
	_inner->scrollToRequests(
	) | rpl::on_next([=](const Ui::ScrollToRequest &request) {
		scrollTo(request);
	}, _inner->lifetime());
}

not_null<PeerData*> Widget::peer() const {
	return _inner->peer();
}

bool Widget::showInternal(not_null<ContentMemento*> memento) {
	if (memento->statisticsTag().peer != peer()) {
		return false;
	}
	if (const auto boosts = dynamic_cast<Memento*>(memento.get())) {
		if (boosts->takeStoryBoostsRequired()) {
			_storyBoostsRequired = true;
			if (isVisible()) {
				showStoryBoostsRequired();
			}
		}
	}
	return true;
}

rpl::producer<QString> Widget::title() {
	return tr::lng_boosts_title();
}

void Widget::setInternalState(
		const QRect &geometry,
		not_null<Memento*> memento) {
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreState(memento);
}

rpl::producer<bool> Widget::desiredShadowVisibility() const {
	return rpl::single<bool>(true);
}

void Widget::showFinished() {
	_inner->showFinished();
	showStoryBoostsRequired();
}

void Widget::showStoryBoostsRequired() {
	if (base::take(_storyBoostsRequired)) {
		const auto text = peer()->isMegagroup()
			? tr::lng_story_boosts_required_group(tr::now)
			: tr::lng_story_boosts_required(tr::now);
		Ui::Toast::Show(this, text);
	}
}

std::shared_ptr<ContentMemento> Widget::doCreateMemento() {
	auto result = std::make_shared<Memento>(controller());
	saveState(result.get());
	return result;
}

void Widget::saveState(not_null<Memento*> memento) {
	memento->setScrollTop(scrollTopSave());
	_inner->saveState(memento);
}

void Widget::restoreState(not_null<Memento*> memento) {
	_storyBoostsRequired = memento->takeStoryBoostsRequired();
	_inner->restoreState(memento);
	scrollTopRestore(memento->scrollTop());
}

std::shared_ptr<Info::Memento> Make(not_null<PeerData*> peer) {
	return std::make_shared<Info::Memento>(
		std::vector<std::shared_ptr<ContentMemento>>(
			1,
			std::make_shared<Memento>(peer)));
}

std::shared_ptr<Info::Memento> Make(
		not_null<PeerData*> peer,
		Data::BoostStatus status) {
	auto memento = std::make_shared<Memento>(peer);
	memento->setState(std::move(status));
	return std::make_shared<Info::Memento>(
		std::vector<std::shared_ptr<ContentMemento>>(1, std::move(memento)));
}

std::shared_ptr<Info::Memento> MakeForStory(
		not_null<PeerData*> peer,
		Data::BoostStatus status) {
	auto memento = std::make_shared<Memento>(peer, true);
	memento->setState(std::move(status));
	return std::make_shared<Info::Memento>(
		std::vector<std::shared_ptr<ContentMemento>>(
			1,
			std::move(memento)));
}

} // namespace Info::Boosts
