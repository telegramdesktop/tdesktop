/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/choose_filter_box.h"

#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/random.h"
#include "boxes/filters/edit_filter_box.h"
#include "boxes/premium_limits_box.h"
#include "core/application.h" // primaryWindow
#include "core/ui_integration.h"
#include "data/data_channel.h"
#include "data/data_chat_filters.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "ui/text/text_utilities.h" // tr::bold
#include "ui/toast/toast.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/popup_menu.h"
#include "ui/empty_userpic.h"
#include "ui/filter_icons.h"
#include "ui/filter_title_icon.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_media_player.h" // mediaPlayerMenuCheck
#include "styles/style_menu_icons.h"

namespace {

[[nodiscard]] QImage Icon(
		const Data::ChatFilter &f,
		const Ui::FilterEmojiIconPaint &paintEmoji) {
	constexpr auto kScale = 0.75;
	const auto icon = Ui::LookupFilterIcon(Ui::ComputeFilterIcon(f)).normal;
	const auto originalWidth = icon->width();
	const auto originalHeight = icon->height();

	const auto scaledWidth = int(originalWidth * kScale);
	const auto scaledHeight = int(originalHeight * kScale);

	auto image = QImage(
		scaledWidth * style::DevicePixelRatio(),
		scaledHeight * style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(style::DevicePixelRatio());
	image.fill(Qt::transparent);

	{
		auto p = QPainter(&image);
		auto hq = PainterHighQualityEnabler(p);

		const auto x = int((scaledWidth - originalWidth * kScale) / 2);
		const auto y = int((scaledHeight - originalHeight * kScale) / 2);

		const auto rect = QRect(x, y, scaledWidth, scaledHeight);
		const auto color = st::dialogsUnreadBgMuted->c;
		if (!paintEmoji || !paintEmoji(p, rect, color)) {
			p.scale(kScale, kScale);
			icon->paint(p, x, y, scaledWidth, color);
		}
		if (const auto color = f.colorIndex()) {
			p.resetTransform();
			const auto circleSize = scaledWidth / 3.;
			const auto r = QRectF(
				x + scaledWidth - circleSize,
				y + scaledHeight - circleSize - circleSize / 3.,
				circleSize,
				circleSize);
			p.setPen(Qt::NoPen);
			p.setCompositionMode(QPainter::CompositionMode_Clear);
			p.setBrush(Qt::transparent);
			p.drawEllipse(r + Margins(st::lineWidth * 1.5));
			p.setCompositionMode(QPainter::CompositionMode_SourceOver);
			p.setBrush(Ui::EmptyUserpic::UserpicColor(*color).color2);
			p.drawEllipse(r);
		}
	}

	return image;
}

class FilterAction : public Ui::Menu::Action {
public:
	using Ui::Menu::Action::Action;

	void setFolder(
			not_null<Main::Session*> session,
			const Data::ChatFilter &filter) {
		_titleIconLifetime.destroy();
		const auto title = filter.title();
		const auto isStatic = title.isStatic;
		const auto titleIcon = Ui::ResolveFilterTitleIcon(
			session,
			filter,
			title,
			this,
			_titleIconLifetime,
			[=] { setFolder(session, filter); });
		setMarkedText(
			Ui::FilterTitleWithoutIcon(title.text, titleIcon),
			QString(),
			Core::TextContext({
				.session = session,
				.repaint = [=] { update(); },
				.customEmojiLoopLimit = isStatic ? -1 : 0,
			}));
		const auto paintEmoji = Ui::MakeFilterEmojiIcon(
			this,
			titleIcon,
			isStatic,
			[] { return On(PowerSaving::kEmojiChat); });
		_icon = Icon(filter, nullptr);
		_renderIcon = nullptr;
		if (paintEmoji) {
			_renderIcon = [=] {
				return Icon(filter, paintEmoji);
			};
		}
	}

protected:
	void paintEvent(QPaintEvent *event) override {
		Ui::Menu::Action::paintEvent(event);
		if (!_icon.isNull()) {
			const auto size = _icon.size() / style::DevicePixelRatio();
			const auto image = _renderIcon
				? _renderIcon()
				: _icon;
			auto p = QPainter(this);
			p.drawImage(
				width()
					- size.width()
					- st::menuWithIcons.itemPadding.right(),
				(height() - size.height()) / 2,
				image);
		}
	}

private:
	QImage _icon;
	Fn<QImage()> _renderIcon;
	rpl::lifetime _titleIconLifetime;

};

Data::ChatFilter ChangedFilter(
		const Data::ChatFilter &filter,
		const base::flat_set<not_null<History*>> &histories,
		bool add) {
	auto always = base::duplicate(filter.always());
	auto pinned = filter.pinned();
	auto never = base::duplicate(filter.never());
	for (const auto &history : histories) {
		(add ? never : always).remove(history);
	}
	if (!add) {
		std::erase_if(pinned, [&](History *history) {
			return histories.contains(history);
		});
	}
	const auto result = Data::ChatFilter(
		filter.id(),
		filter.title(),
		filter.iconEmoji(),
		filter.colorIndex(),
		filter.flags(),
		std::move(always),
		pinned,
		std::move(never));
	always = base::duplicate(result.always());
	never = base::duplicate(result.never());
	for (const auto &history : histories) {
		if (result.contains(history) != add) {
			(add ? always : never).insert(history);
		}
	}
	return Data::ChatFilter(
		filter.id(),
		filter.title(),
		filter.iconEmoji(),
		filter.colorIndex(),
		filter.flags(),
		std::move(always),
		std::move(pinned),
		std::move(never));
}

MTPmessages_UpdateDialogFilter UpdateRequest(const Data::ChatFilter &filter) {
	return MTPmessages_UpdateDialogFilter(
		MTP_flags(MTPmessages_UpdateDialogFilter::Flag::f_filter),
		MTP_int(filter.id()),
		filter.tl());
}

void SaveFilterChange(
		not_null<Main::Session*> session,
		const Data::ChatFilter &was,
		const Data::ChatFilter &filter,
		bool add,
		const QString &chat) {
	session->data().chatsFilters().set(filter);
	const auto name = filter.title();
	const auto failed = [=](const QString &error) {
		LOG(("API Error: failed to %1 a dialog to a folder. %2")
			.arg(add ? u"add"_q : u"remove"_q)
			.arg(error));
		// Revert filter on fail.
		auto &filters = session->data().chatsFilters();
		const auto &list = filters.list();
		const auto i = ranges::find(list, filter.id(), &Data::ChatFilter::id);
		if (i != end(list)
			&& *i == filter
			&& i->pinned() == filter.pinned()) {
			filters.set(was);
		}
	};
	session->api().request(
		UpdateRequest(filter)
	).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			return failed(u"UPDATE_REJECTED"_q);
		}
		const auto account = not_null(&session->account());
		if (const auto controller = Core::App().windowFor(account)) {
			const auto isStatic = name.isStatic;
			controller->showToast({
				.text = (add
					? tr::lng_filters_toast_add
					: tr::lng_filters_toast_remove)(
						tr::now,
						lt_chat,
						tr::bold(chat),
						lt_folder,
						Ui::Text::Wrapped(name.text, EntityType::Bold),
						tr::marked),
				.textContext = Core::TextContext({
					.session = session,
					.customEmojiLoopLimit = isStatic ? -1 : 0,
				}),
			});
		}
	}).fail([=](const MTP::Error &error) { failed(error.type()); }).send();
}

void ChangeFilterById(
		FilterId filterId,
		not_null<History*> history,
		bool add) {
	Expects(filterId != 0);

	const auto list = history->owner().chatsFilters().list();
	const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
	if (i != end(list)) {
		const auto was = *i;
		const auto filter = ChangedFilter(was, { history }, add);
		const auto chat = history->peer->isSelf()
			? tr::lng_saved_messages(tr::now)
			: history->peer->name();
		SaveFilterChange(&history->session(), was, filter, add, chat);
	}
}

void AddCreateFilterAction(
		not_null<Window::SessionController*> controller,
		not_null<Ui::PopupMenu*> menu,
		const base::flat_set<not_null<History*>> &chats,
		Fn<void()> done) {
	const auto weak = base::make_weak(controller);
	const auto &list = controller->session().data().chatsFilters().list();
	const auto limit = [session = &controller->session()] {
		return Data::PremiumLimits(session).dialogFiltersCurrent();
	};
	if ((list.size() - 1) < limit()) {
		const auto create = [=] {
			const auto strong = weak.get();
			if (!strong) {
				return;
			}
			const auto session = &strong->session();
			const auto &list = session->data().chatsFilters().list();
			if ((list.size() - 1) >= limit()) {
				return;
			}
			const auto chooseNextId = [&] {
				auto id = 2;
				while (ranges::contains(list, id, &Data::ChatFilter::id)) {
					++id;
				}
				return id;
			};
			const auto limits = Data::PremiumLimits(session);
			const auto max = limits.dialogFiltersChatsCurrent();
			if (chats.size() > max) {
				strong->show(Box(FilterChatsLimitBox, session, max, true));
				return;
			}
			auto filter = Data::ChatFilter({}, {}, {}, {}, {}, chats, {}, {});
			if (done) {
				done();
			}
			const auto saveAnd = [=](
					const Data::ChatFilter &filter,
					Fn<void(Data::ChatFilter)> next) {
				const auto updated = filter.withId(
					filter.id() ? filter.id() : chooseNextId());
				session->api().request(UpdateRequest(updated)).done([=] {
					if (next) {
						next(updated);
					}
					session->data().chatsFilters().reload();
				}).send();
			};
			const auto send = [=](const Data::ChatFilter &filter) {
				saveAnd(filter, nullptr);
			};
			strong->uiShow()->show(
				Box(EditFilterBox, strong, std::move(filter), send, saveAnd));
		};
		menu->addAction(
			tr::lng_filters_create(tr::now),
			create,
			&st::menuIconShowInFolder);
	}
}

struct SelectedChatsDrag {
	FilterId source = 0;
	base::weak_ptr<Window::SessionController> controller;
	base::flat_set<not_null<History*>> histories;
	Fn<void()> done;
	QByteArray token;
};

std::weak_ptr<SelectedChatsDrag> ActiveChatsDrag;

[[nodiscard]] std::shared_ptr<SelectedChatsDrag> SelectedChatsFromMimeData(
		const QMimeData *data,
		not_null<Main::Session*> session) {
	const auto drag = ActiveChatsDrag.lock();
	return (drag
		&& drag->controller
		&& &drag->controller->session() == session
		&& data->data(u"application/x-telegram-dialogs"_q) == drag->token)
		? drag
		: nullptr;
}

bool ChangeSelectedChats(
		not_null<Window::SessionController*> controller,
		const base::flat_set<not_null<History*>> &histories,
		FilterId id,
		bool add,
		Fn<void()> done) {
	const auto session = &controller->session();
	const auto &list = session->data().chatsFilters().list();
	const auto i = ranges::find(list, id, &Data::ChatFilter::id);
	if (!id || i == end(list)) {
		return false;
	}
	const auto limits = Data::PremiumLimits(session);
	if (i - list.begin() > limits.dialogFiltersCurrent()) {
		controller->show(Box(FiltersLimitBox, session, std::nullopt));
		return false;
	}
	const auto limit = session->data().pinnedChatsLimit(id);
	const auto was = *i;
	auto change = base::flat_set<not_null<History*>>();
	for (const auto &history : histories) {
		if (was.contains(history) != add) {
			change.insert(history);
		}
	}
	if (change.empty()) {
		return false;
	}
	const auto filter = ChangedFilter(was, change, add);
	const auto &entries = add ? filter.always() : filter.never();
	if (entries.size() > limit) {
		controller->show(Box(FilterChatsLimitBox, session, limit, add));
		return false;
	}
	using Flag = Data::ChatFilter::Flag;
	constexpr auto kTypes = Flag::Contacts
		| Flag::NonContacts
		| Flag::Groups
		| Flag::Channels
		| Flag::Bots;
	const auto rules = filter.flags() & Flag::RulesMask;
	if (filter.always().empty() && !(rules & kTypes)) {
		controller->showToast(tr::lng_filters_empty(tr::now));
		return false;
	} else if (rules == (kTypes | Flag::NoArchived)
		&& filter.always().empty()
		&& filter.never().empty()) {
		controller->showToast(tr::lng_filters_default(tr::now));
		return false;
	}
	const auto chat = tr::lng_filters_chats_count(
		tr::now,
		lt_count,
		change.size());
	done();
	SaveFilterChange(session, was, filter, add, chat);
	return true;
}

[[nodiscard]] not_null<History*> FilterTarget(not_null<History*> history) {
	if (const auto user = history->peer->secretChatUser()) {
		return history->owner().history(user);
	}
	return history;
}

[[nodiscard]] auto FilterTargets(
		const base::flat_set<not_null<History*>> &histories) {
	auto result = base::flat_set<not_null<History*>>();
	for (const auto &history : histories) {
		result.insert(FilterTarget(history));
	}
	return result;
}

} // namespace

ChooseFilterValidator::ChooseFilterValidator(not_null<History*> history)
: _history(FilterTarget(history)) {
}

bool ChooseFilterValidator::communityAddBlocked() const {
	const auto channel = _history->peer->asChannel();
	return channel
		&& channel->isCommunity()
		&& !channel->collapsedInDialogs();
}

bool ChooseFilterValidator::canAdd() const {
	if (communityAddBlocked()) {
		return false;
	}
	for (const auto &filter : _history->owner().chatsFilters().list()) {
		if (filter.id() && !filter.contains(_history)) {
			return true;
		}
	}
	return false;
}

bool ChooseFilterValidator::canAdd(FilterId filterId) const {
	Expects(filterId != 0);

	if (communityAddBlocked()) {
		return false;
	}
	const auto list = _history->owner().chatsFilters().list();
	const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
	if (i != end(list)) {
		return !i->contains(_history);
	}
	return false;
}

bool ChooseFilterValidator::canRemove(FilterId filterId) const {
	Expects(filterId != 0);

	const auto list = _history->owner().chatsFilters().list();
	const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
	if (i != end(list)) {
		return Data::CanRemoveFromChatFilter(*i, _history);
	}
	return false;
}

ChooseFilterValidator::LimitData ChooseFilterValidator::limitReached(
		FilterId filterId,
		bool always) const {
	Expects(filterId != 0);

	const auto list = _history->owner().chatsFilters().list();
	const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
	if (i == end(list)) {
		return {};
	}
	const auto limit = _history->owner().pinnedChatsLimit(filterId);
	const auto &chatsList = always ? i->always() : i->never();
	return {
		.reached = !ranges::contains(chatsList, _history)
			&& (chatsList.size() >= limit),
		.count = int(chatsList.size()),
	};
}

void ChooseFilterValidator::add(FilterId filterId) const {
	ChangeFilterById(filterId, _history, true);
}

void ChooseFilterValidator::remove(FilterId filterId) const {
	ChangeFilterById(filterId, _history, false);
}

void FillChooseFilterMenu(
		not_null<Window::SessionController*> controller,
		not_null<Ui::PopupMenu*> menu,
		not_null<History*> history) {
	const auto validator = ChooseFilterValidator(history);
	const auto &list = history->owner().chatsFilters().list();
	const auto showColors = history->owner().chatsFilters().tagsEnabled();
	const auto suppressClose = menu->lifetime().make_state<bool>(false);
	for (const auto &filter : list) {
		const auto id = filter.id();
		if (!id) {
			continue;
		}

		const auto contains = menu->lifetime().make_state<bool>(
			filter.contains(history));
		const auto title = filter.title();
		auto item = base::make_unique_q<FilterAction>(
			menu->menu(),
			menu->st().menu,
			Ui::Text::FixAmpersandInAction(title.text.text),
			nullptr,
			*contains ? &st::mediaPlayerMenuCheck : nullptr,
			*contains ? &st::mediaPlayerMenuCheck : nullptr);
		const auto raw = item.get();
		const auto refresh = [=] {
			raw->Ui::Menu::Action::setIcon(
				*contains ? &st::mediaPlayerMenuCheck : nullptr,
				*contains ? &st::mediaPlayerMenuCheck : nullptr);
			raw->setEnabled(*contains
				? validator.canRemove(id)
				: validator.canAdd());
		};
		item->setActionTriggered([=] {
			const auto toAdd = !*contains;
			const auto r = validator.limitReached(id, toAdd);
			if (r.reached) {
				menu->hideMenu();
				controller->show(Box(
					FilterChatsLimitBox,
					&controller->session(),
					r.count,
					toAdd));
				return;
			} else if (toAdd ? validator.canAdd(id) : validator.canRemove(id)) {
				*suppressClose = true;
				if (toAdd) {
					validator.add(id);
				} else {
					validator.remove(id);
				}
				*suppressClose = false;
				*contains = toAdd;
				refresh();
			}
			if (!base::IsShiftPressed() && !base::IsCtrlPressed()) {
				menu->hideMenu();
			}
		});
		item->setPreventClose(true);
		item->setFolder(
			&history->session(),
			showColors ? filter : filter.withColorIndex({}));
		const auto action = menu->addAction(std::move(item));
		action->setEnabled(*contains
			? validator.canRemove(id)
			: validator.canAdd());
	}

	AddCreateFilterAction(
		controller,
		menu,
		{ FilterTarget(history) },
		nullptr);

	history->owner().chatsFilters().changed(
	) | rpl::on_next([=] {
		if (*suppressClose) {
			return;
		}
		menu->hideMenu();
	}, menu->lifetime());
}

void FillSelectedChatsFilterMenu(
		not_null<Window::SessionController*> controller,
		not_null<Ui::PopupMenu*> menu,
		base::flat_set<not_null<History*>> histories,
		Fn<void()> done) {
	const auto session = &controller->session();
	auto &filters = session->data().chatsFilters();
	const auto selected = std::make_shared<decltype(histories)>(
		FilterTargets(histories));
	for (const auto &filter : filters.list()) {
		const auto id = filter.id();
		if (!id) {
			continue;
		}
		const auto all = ranges::all_of(*selected, [&](History *history) {
			return filter.contains(history);
		});
		const auto check = all ? &st::mediaPlayerMenuCheck : nullptr;
		const auto title = filter.titleText();
		auto item = base::make_unique_q<FilterAction>(
			menu->menu(),
			menu->st().menu,
			Ui::Text::FixAmpersandInAction(title.text),
			nullptr,
			check,
			check);
		item->setActionTriggered([=] {
			ChangeSelectedChats(controller, *selected, id, !all, done);
		});
		item->setFolder(
			session,
			filters.tagsEnabled() ? filter : filter.withColorIndex({}));
		menu->addAction(std::move(item));
	}
	AddCreateFilterAction(controller, menu, *selected, std::move(done));
	filters.changed() | rpl::on_next([=] {
		menu->hideMenu();
	}, menu->lifetime());
}

bool FillChooseFilterWithAdminedGroupsMenu(
		not_null<Window::SessionController*> controller,
		not_null<Ui::PopupMenu*> menu,
		not_null<UserData*> user,
		std::shared_ptr<rpl::event_stream<>> listUpdates,
		std::vector<not_null<PeerData*>> common,
		std::shared_ptr<std::vector<PeerId>> collectCommon) {
	const auto weak = base::make_weak(controller);
	const auto session = &controller->session();
	const auto &list = session->data().chatsFilters().list();
	const auto showColors = session->data().chatsFilters().tagsEnabled();
	auto added = 0;
	for (const auto &filter : list) {
		const auto id = filter.id();
		if (!id) {
			continue;
		}
		auto canRestrictList = std::vector<not_null<PeerData*>>();
		const auto maybeAppend = [&](not_null<History*> chat) {
			const auto channel = chat->peer->asChannel();
			if (channel && channel->canRestrictParticipant(user)) {
				if (channel->isGroupAdmin(user) && !channel->amCreator()) {
					return;
				}
				canRestrictList.push_back(chat->peer);
			}
		};
		for (const auto &chat : filter.always()) {
			maybeAppend(chat);
		}
		for (const auto &chat : filter.pinned()) {
			maybeAppend(chat);
		}
		if (canRestrictList.empty()) {
			continue;
		}

		const auto checked = std::make_shared<bool>(false);

		const auto contains = false;
		const auto title = filter.title();
		auto item = base::make_unique_q<FilterAction>(
			menu->menu(),
			menu->st().menu,
			Ui::Text::FixAmpersandInAction(title.text.text),
			nullptr,
			contains ? &st::mediaPlayerMenuCheck : nullptr,
			contains ? &st::mediaPlayerMenuCheck : nullptr);
		const auto triggered = [=, raw = item.get()] {
			*checked = !*checked;
			if (*checked) {
				for (const auto &peer : canRestrictList) {
					if (ranges::contains(common, peer)) {
						collectCommon->push_back(peer->id);
					}
				}
			} else {
				for (const auto &peer : canRestrictList) {
					if (const auto i = ranges::find(*collectCommon, peer->id);
							i != collectCommon->end()) {
						collectCommon->erase(i);
					}
				}
			}
			raw->Ui::Menu::Action::setIcon(
				*checked ? &st::mediaPlayerMenuCheck : nullptr,
				*checked ? &st::mediaPlayerMenuCheck : nullptr);
			listUpdates->fire({});
		};
		item->setActionTriggered([=] {
			triggered();

			auto groups = session->settings().moderateCommonGroups();
			if (*checked && !ranges::contains(groups, id)) {
				groups.push_back(id);
			} else if (!*checked) {
				groups.erase(ranges::remove(groups, id), groups.end());
			}
			session->settings().setModerateCommonGroups(groups);
			session->saveSettingsDelayed();
		});
		if (ranges::contains(
				session->settings().moderateCommonGroups(),
				id)) {
			triggered();
		}
		item->setPreventClose(true);
		item->setFolder(
			session,
			showColors ? filter : filter.withColorIndex({}));
		menu->addAction(std::move(item));
		added++;
	}

	session->data().chatsFilters().changed(
	) | rpl::on_next([=] {
		menu->hideMenu();
	}, menu->lifetime());

	return added;
}

History *HistoryFromMimeData(
		const QMimeData *mime,
		not_null<Main::Session*> session) {
	const auto mimeFormat = u"application/x-telegram-dialog"_q;
	if (mime->hasFormat(mimeFormat)) {
		auto peerId = int64(-1);
		auto isTestMode = false;
		auto stream = QDataStream(mime->data(mimeFormat));
		stream >> peerId;
		stream >> isTestMode;
		if (isTestMode != session->isTestMode()) {
			return nullptr;
		}
		return session->data().historyLoaded(PeerId(peerId));
	}
	if (mime->hasText()) {
		auto text = mime->text().trimmed();
		if (text.startsWith('@')) {
			text = text.mid(1);
		} else if (text.startsWith(u"https://t.me/"_q)) {
			text = text.mid(13);
		} else {
			return nullptr;
		}
		if (const auto peer = session->data().peerByUsername(text)) {
			return session->data().historyLoaded(peer->id);
		}
	}
	return nullptr;
}

rpl::lifetime PrepareSelectedChatsDrag(
		not_null<Window::SessionController*> controller,
		FilterId source,
		not_null<QMimeData*> data,
		base::flat_set<not_null<History*>> histories,
		Fn<void()> done) {
	auto drag = std::make_shared<SelectedChatsDrag>();
	drag->source = source;
	drag->controller = base::make_weak(controller);
	drag->histories = FilterTargets(histories);
	drag->done = std::move(done);
	drag->token = QByteArray::number(base::RandomValue<uint64>());
	data->setData(u"application/x-telegram-dialogs"_q, drag->token);
	ActiveChatsDrag = drag;
	return rpl::lifetime([drag] {});
}

void SetupFilterDragAndDrop(
		not_null<Ui::RpWidget*> outer,
		not_null<Main::Session*> session,
		Fn<std::optional<FilterId>(QPoint)> filterIdAtPosition,
		Fn<FilterId()> activeFilterId,
		Fn<void(FilterId)> selectByFilterId) {
	const auto hasAction = [=](not_null<QDropEvent*> drop, bool perform) {
		const auto mimeData = drop->mimeData();
		const auto filterId = filterIdAtPosition(
			outer->mapToGlobal(drop->position().toPoint()));
		if (!filterId) {
			selectByFilterId(-1);
			return false;
		}
		const auto id = *filterId;
		if (const auto drag = SelectedChatsFromMimeData(mimeData, session)) {
			const auto target = id ? id : drag->source;
			const auto add = (id != 0);
			if (!target || (!add && activeFilterId() != target)) {
				selectByFilterId(-1);
				return false;
			} else if (perform) {
				selectByFilterId(-1);
				return ChangeSelectedChats(
					drag->controller.get(),
					drag->histories,
					target,
					add,
					drag->done);
			}
			const auto &list = session->data().chatsFilters().list();
			const auto i = ranges::find(list, target, &Data::ChatFilter::id);
			const auto changes = [&](not_null<History*> history) {
				return i->contains(history) != add;
			};
			if (i != end(list) && ranges::any_of(drag->histories, changes)) {
				selectByFilterId(target);
				return true;
			}
		} else if (const auto h = HistoryFromMimeData(mimeData, session)) {
			auto v = ChooseFilterValidator(h);
			if (id) {
				if (v.canAdd(id)) {
					if (!v.limitReached(id, true).reached) {
						if (perform) {
							v.add(id);
						}
						selectByFilterId(perform ? FilterId(-1) : id);
						return true;
					}
				}
			} else {
				if (const auto active = activeFilterId();
						active && v.canRemove(active)) {
					if (perform) {
						v.remove(active);
					}
					selectByFilterId(perform ? FilterId(-1) : active);
					return true;
				}
			}
		}
		selectByFilterId(-1);
		return false;
	};
	outer->setAcceptDrops(true);
	outer->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return e->type() == QEvent::DragEnter
			|| e->type() == QEvent::DragMove
			|| e->type() == QEvent::DragLeave
			|| e->type() == QEvent::Drop;
	}) | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::DragEnter) {
			const auto de = static_cast<QDragEnterEvent*>(e.get());
			if (hasAction(de, false)
				|| SelectedChatsFromMimeData(de->mimeData(), session)) {
				de->acceptProposedAction();
			} else {
				de->ignore();
			}
		} else if (e->type() == QEvent::DragMove) {
			const auto dm = static_cast<QDragMoveEvent*>(e.get());
			if (hasAction(dm, false)) {
				dm->acceptProposedAction();
			} else {
				dm->ignore();
			}
		} else if (e->type() == QEvent::DragLeave) {
			selectByFilterId(-1);
		} else if (e->type() == QEvent::Drop) {
			const auto drop = static_cast<QDropEvent*>(e.get());
			if (hasAction(drop, true)) {
				drop->acceptProposedAction();
			} else {
				drop->ignore();
			}
		}
	}, outer->lifetime());
}
