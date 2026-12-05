/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_news_hidden_channels.h"

#include "api/api_news_hidden_channels.h"
#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "boxes/peer_list_controllers.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/settings_common_session.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/search_field_controller.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

constexpr auto kPerPage = 50;
constexpr auto kSearchRequestDelay = crl::time(900);

[[nodiscard]] QString SubscribersStatus(not_null<ChannelData*> channel) {
	return tr::lng_chat_status_subscribers(
		tr::now,
		lt_count_decimal,
		channel->membersCount());
}

void ShowHistory(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer) {
	crl::on_main(window, [=] { window->showPeerHistory(peer); });
}

class HiddenChannelRow final : public PeerListRowWithMenu {
public:
	explicit HiddenChannelRow(not_null<ChannelData*> channel);

	void lazyInitialize(const style::PeerListItem &st) override;

};

class HiddenChannelsController final
	: public PeerListController
	, public base::has_weak_ptr {
public:
	HiddenChannelsController(
		not_null<Window::SessionController*> window,
		rpl::producer<QString> queries);
	~HiddenChannelsController();

	Main::Session &session() const override;
	void prepare() override;
	void rowClicked(not_null<PeerListRow*> row) override;
	void rowRightActionClicked(not_null<PeerListRow*> row) override;
	base::unique_qptr<Ui::PopupMenu> rowContextMenu(
		QWidget *parent,
		not_null<PeerListRow*> row) override;
	void loadMoreRows() override;

	[[nodiscard]] rpl::producer<std::optional<int>> totalValue() const;

private:
	void cancelRequest();
	void applyQuery(const QString &query);
	void reload();
	void applySlice(Api::NewsHiddenChannelsSlice &&slice);
	void applyUnhidden(not_null<PeerData*> peer, int generation);
	[[nodiscard]] std::unique_ptr<PeerListRow> createRow(
		not_null<ChannelData*> channel) const;

	const not_null<Window::SessionController*> _window;
	base::Timer _searchTimer;
	rpl::variable<std::optional<int>> _total;
	QString _query;
	QString _offset;
	mtpRequestId _requestId = 0;
	int _requestGeneration = 0;
	bool _allLoaded = false;

};

class HiddenChannels final : public Section<HiddenChannels> {
public:
	HiddenChannels(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;
	[[nodiscard]] rpl::producer<QString> titleBadge() override;
	void setInnerFocus() override;

	[[nodiscard]] base::weak_qptr<Ui::RpWidget> createPinnedToTop(
		not_null<QWidget*> parent) override;

private:
	void setupContent();

	void visibleTopBottomUpdated(int visibleTop, int visibleBottom) override;

	const not_null<Ui::VerticalLayout*> _container;
	std::unique_ptr<Ui::SearchFieldController> _searchController;
	QPointer<Ui::InputField> _searchField;
	rpl::variable<QString> _query;
	rpl::variable<std::optional<int>> _total;

};

HiddenChannelRow::HiddenChannelRow(not_null<ChannelData*> channel)
: PeerListRowWithMenu(channel, st::settingsBlockedList.item.height) {
}

void HiddenChannelRow::lazyInitialize(const style::PeerListItem &st) {
	if (!isInitialized()) {
		const auto channel = peer()->asChannel();
		if (!channel->membersCountKnown()) {
			channel->session().api().requestFullPeer(channel);
		}
	}
	PeerListRowWithMenu::lazyInitialize(st);
}

HiddenChannelsController::HiddenChannelsController(
	not_null<Window::SessionController*> window,
	rpl::producer<QString> queries)
: _window(window)
, _searchTimer([=] { loadMoreRows(); }) {
	std::move(
		queries
	) | rpl::on_next([=](const QString &query) {
		applyQuery(query);
	}, lifetime());
}

HiddenChannelsController::~HiddenChannelsController() {
	cancelRequest();
}

Main::Session &HiddenChannelsController::session() const {
	return _window->session();
}

void HiddenChannelsController::prepare() {
	session().changes().peerUpdates(
		Data::PeerUpdate::Flag::Members
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		const auto channel = update.peer->asChannel();
		const auto row = delegate()->peerListFindRow(update.peer->id.value);
		if (channel && row && channel->membersCountKnown()) {
			row->setCustomStatus(SubscribersStatus(channel));
			delegate()->peerListUpdateRow(row);
		}
	}, lifetime());

	loadMoreRows();
}

void HiddenChannelsController::rowClicked(not_null<PeerListRow*> row) {
	ShowHistory(_window, row->peer());
}

void HiddenChannelsController::rowRightActionClicked(
		not_null<PeerListRow*> row) {
	delegate()->peerListShowRowMenu(row, true);
}

base::unique_qptr<Ui::PopupMenu> HiddenChannelsController::rowContextMenu(
		QWidget *parent,
		not_null<PeerListRow*> row) {
	const auto peer = row->peer();
	const auto window = _window;
	auto result = base::make_unique_q<Ui::PopupMenu>(
		parent,
		st::popupMenuWithIcons);
	result->addAction(
		tr::lng_news_hidden_channels_unhide(tr::now),
		[=] {
			const auto generation = _requestGeneration;
			Api::SetNewsChannelHidden(
				window->uiShow(),
				peer->asChannel(),
				false,
				crl::guard(this, [=] { applyUnhidden(peer, generation); }));
		},
		&st::menuIconShowInChat);
	result->addAction(
		tr::lng_context_open_channel(tr::now),
		[=] { ShowHistory(window, peer); },
		&st::menuIconViewReplies);
	return result;
}

void HiddenChannelsController::loadMoreRows() {
	if (_requestId || _allLoaded || _searchTimer.isActive()) {
		return;
	}
	const auto generation = _requestGeneration;
	_requestId = Api::RequestNewsHiddenChannels(
		&session(),
		_query,
		_offset,
		kPerPage,
		crl::guard(this, [=](Api::NewsHiddenChannelsSlice &&slice) {
			if (generation == _requestGeneration) {
				applySlice(std::move(slice));
			}
		}),
		[=] { _requestId = 0; });
}

auto HiddenChannelsController::totalValue() const
-> rpl::producer<std::optional<int>> {
	return _total.value();
}

void HiddenChannelsController::cancelRequest() {
	session().api().request(base::take(_requestId)).cancel();
	++_requestGeneration;
}

void HiddenChannelsController::applyQuery(const QString &query) {
	_query = query;
	if (_query.isEmpty()) {
		_searchTimer.cancel();
	} else {
		_searchTimer.callOnce(kSearchRequestDelay);
	}
	reload();
}

void HiddenChannelsController::reload() {
	cancelRequest();
	while (delegate()->peerListFullRowsCount() > 0) {
		delegate()->peerListRemoveRow(
			delegate()->peerListRowAt(
				delegate()->peerListFullRowsCount() - 1));
	}
	_offset = QString();
	_allLoaded = false;
	_total = std::nullopt;
	delegate()->peerListRefreshRows();
	loadMoreRows();
}

void HiddenChannelsController::applySlice(
		Api::NewsHiddenChannelsSlice &&slice) {
	++_requestGeneration;
	_offset = std::move(slice.nextOffset);
	_allLoaded = _offset.isEmpty();
	_total = slice.total;
	for (const auto &channel : slice.channels) {
		delegate()->peerListAppendRow(createRow(channel));
	}
	_requestId = 0;
	delegate()->peerListRefreshRows();
}

void HiddenChannelsController::applyUnhidden(
		not_null<PeerData*> peer,
		int generation) {
	if (_requestId || generation != _requestGeneration) {
		reload();
		return;
	}
	const auto row = delegate()->peerListFindRow(peer->id.value);
	if (!row) {
		return;
	}
	delegate()->peerListRemoveRow(row);
	if (const auto total = _total.current()) {
		_total = *total - 1;
	}
	delegate()->peerListRefreshRows();
}

std::unique_ptr<PeerListRow> HiddenChannelsController::createRow(
		not_null<ChannelData*> channel) const {
	auto row = std::make_unique<HiddenChannelRow>(channel);
	if (channel->membersCountKnown()) {
		row->setCustomStatus(SubscribersStatus(channel));
	}
	return row;
}

HiddenChannels::HiddenChannels(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller)
, _container(Ui::CreateChild<Ui::VerticalLayout>(this)) {
	setupContent();
}

rpl::producer<QString> HiddenChannels::title() {
	return tr::lng_news_hidden_channels();
}

rpl::producer<QString> HiddenChannels::titleBadge() {
	return _total.value() | rpl::map([](std::optional<int> total) {
		return total ? QString::number(*total) : QString();
	});
}

void HiddenChannels::setInnerFocus() {
	if (_searchField) {
		_searchField->setFocus();
	} else {
		setFocus();
	}
}

base::weak_qptr<Ui::RpWidget> HiddenChannels::createPinnedToTop(
		not_null<QWidget*> parent) {
	auto search = CreateSectionSearchRow(parent);
	_searchController = std::move(search.controller);
	const auto row = search.row;
	const auto field = search.field;
	_searchField = field;

	_searchController->queryChanges(
	) | rpl::on_next([=](const QString &query) {
		_query = query.trimmed();
	}, row->lifetime());

	row->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseButtonPress);
	}) | rpl::on_next([=] { field->setFocus(); }, row->lifetime());

	return base::make_weak(row);
}

void HiddenChannels::setupContent() {
	struct State {
		std::unique_ptr<HiddenChannelsController> controller;
		std::unique_ptr<PeerListContentDelegateSimple> delegate;
	};

	Ui::AddSkip(_container);

	auto controller = std::make_unique<HiddenChannelsController>(
		this->controller(),
		_query.changes());
	controller->setStyleOverrides(&st::settingsBlockedList);
	_total = controller->totalValue();
	const auto content = _container->add(
		object_ptr<PeerListContent>(_container, controller.get()));

	const auto state = content->lifetime().make_state<State>();
	state->controller = std::move(controller);
	state->delegate = std::make_unique<PeerListContentDelegateSimple>();

	state->delegate->setContent(content);
	state->controller->setDelegate(state->delegate.get());

	auto emptyText = _total.value(
	) | rpl::map([](std::optional<int> total) {
		return total
			? tr::lng_search_tab_no_results()
			: tr::lng_contacts_loading();
	}) | rpl::flatten_latest();
	const auto empty = _container->add(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			_container,
			object_ptr<Ui::FlatLabel>(
				_container,
				std::move(emptyText),
				st::settingsSearchNoResults),
			st::settingsSearchNoResultsPadding),
		style::margins(),
		style::al_justify);
	empty->toggleOn(
		_total.value() | rpl::map([](std::optional<int> total) {
			return !total || !*total;
		}),
		anim::type::instant);

	Ui::AddDividerText(_container, tr::lng_news_hidden_channels_about());

	Ui::ResizeFitChild(this, _container);
}

void HiddenChannels::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	setChildVisibleTopBottom(_container, visibleTop, visibleBottom);
}

} // namespace

Type NewsHiddenChannelsId() {
	return HiddenChannels::Id();
}

} // namespace Settings
