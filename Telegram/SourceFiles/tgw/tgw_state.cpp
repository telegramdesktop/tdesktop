/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_state.h"

#include "base/timer.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "mtproto/sender.h"
#include "tgw/tgw_media.h"
#include "tgw/tgw_runtime.h"

namespace Tgw {
namespace {

constexpr auto kDefaultPeriod = crl::time(30000);
constexpr auto kMinPeriodSeconds = 5;
constexpr auto kMaxPeriodSeconds = 3600;

using Carriers = base::flat_set<not_null<WidgetMedia*>>;
using Target = std::variant<uint64, UserId>;
using Wanted = base::flat_map<Target, std::vector<FullMsgId>>;

struct PolledWidget {
	std::optional<uint64> hash;
	crl::time period = kDefaultPeriod;
	crl::time nextDue = 0;
	mtpRequestId requestId = 0;
	FullMsgId carrier;
};

struct Poller {
	explicit Poller(not_null<Main::Session*> session);

	const not_null<Main::Session*> session;
	MTP::Sender api;
	base::Timer timer;
	base::flat_map<Target, PolledWidget> widgets;
};

struct Registry {
	base::flat_map<uint64, Carriers> carriers;
	base::flat_map<not_null<Main::Session*>, std::unique_ptr<Poller>> pollers;
	bool refreshPosted = false;
};

Poller::Poller(not_null<Main::Session*> session)
: session(session)
, api(&session->mtp())
, timer([] { WatchersChanged(); }) {
}

[[nodiscard]] Registry &States() {
	static auto result = Registry();
	return result;
}

void ApplyShared(
		not_null<Main::Session*> session,
		uint64 id,
		const WidgetStateEdit &edit) {
	const auto &carriers = States().carriers;
	const auto i = carriers.find(id);
	if (i == end(carriers)) {
		return;
	}
	auto changed = std::vector<not_null<HistoryItem*>>();
	for (const auto &media : i->second) {
		const auto item = media->parent();
		if (&item->history()->session() == session.get()
			&& media->applyState(edit)
			&& (item->media() == media.get())) {
			changed.push_back(item);
		}
	}
	Runtime::StateChanged(
		base::flat_set<not_null<HistoryItem*>>(begin(changed), end(changed)));
}

void ApplyPageState(not_null<UserData*> bot, const WidgetStateEdit &edit) {
	const auto current = bot->botProfileWidget();
	if (!current) {
		return;
	}
	auto widget = *current;
	if (ApplyStateEdit(
			edit,
			widget.chatData,
			widget.publicData,
			widget.publicDataHash)) {
		bot->setBotProfileWidget(std::move(widget));
	}
}

[[nodiscard]] UserData *CurrentPage(
		not_null<Main::Session*> session,
		UserId botId,
		int revision) {
	const auto bot = session->data().userLoaded(botId);
	const auto widget = bot ? bot->botProfileWidget() : nullptr;
	return (widget && widget->revision == revision) ? bot : nullptr;
}

[[nodiscard]] crl::time Period(int seconds) {
	return std::clamp(seconds, kMinPeriodSeconds, kMaxPeriodSeconds)
		* crl::time(1000);
}

[[nodiscard]] PolledWidget *Finish(
		not_null<Poller*> poller,
		const Target &target,
		mtpRequestId requestId) {
	const auto i = poller->widgets.find(target);
	if (i == end(poller->widgets) || i->second.requestId != requestId) {
		return nullptr;
	}
	i->second.requestId = 0;
	i->second.carrier = FullMsgId();
	return &i->second;
}

void Answered(
		not_null<Poller*> poller,
		const Target &target,
		mtpRequestId requestId,
		const MTPmessages_WidgetPublicData &result,
		std::optional<int> revision) {
	const auto widget = Finish(poller, target, requestId);
	if (!widget) {
		return;
	}
	const auto bot = revision
		? CurrentPage(poller->session, v::get<UserId>(target), *revision)
		: nullptr;
	if (revision && !bot) {
		WatchersChanged();
		return;
	}
	using NotModified = MTPDmessages_widgetPublicDataNotModified;
	const auto arrived = crl::now();
	const auto seconds = result.match([](const NotModified &data) {
		return data.vperiod().v;
	}, [&](const MTPDmessages_widgetPublicData &data) {
		widget->hash = data.vhash().v;
		const auto edit = WidgetStateEdit{
			.publicData = data.vdata().v,
			.publicDataHash = data.vhash().v,
		};
		if (bot) {
			ApplyPageState(bot, edit);
		} else {
			ApplyShared(poller->session, v::get<uint64>(target), edit);
		}
		return data.vperiod().v;
	});
	widget->period = Period(seconds);
	widget->nextDue = arrived + widget->period;
	WatchersChanged();
}

void Failed(
		not_null<Poller*> poller,
		const Target &target,
		mtpRequestId requestId,
		std::optional<int> revision) {
	const auto widget = Finish(poller, target, requestId);
	if (!widget) {
		return;
	} else if (!revision
		|| CurrentPage(poller->session, v::get<UserId>(target), *revision)) {
		widget->nextDue = crl::now() + widget->period;
	}
	WatchersChanged();
}

template <typename Request>
[[nodiscard]] mtpRequestId SendPoll(
		not_null<Poller*> poller,
		const Target &target,
		Request request,
		std::optional<int> revision) {
	return poller->api.request(std::move(request)).done([=](
			const MTPmessages_WidgetPublicData &result,
			mtpRequestId requestId) {
		Answered(poller, target, requestId, result, revision);
	}).fail([=](const MTP::Error &, mtpRequestId requestId) {
		Failed(poller, target, requestId, revision);
	}).send();
}

bool Send(
		not_null<Poller*> poller,
		const Target &target,
		PolledWidget &widget,
		const std::vector<FullMsgId> &carriers) {
	if (const auto botId = std::get_if<UserId>(&target)) {
		const auto bot = poller->session->data().userLoaded(*botId);
		const auto current = bot ? bot->botProfileWidget() : nullptr;
		if (!current) {
			return false;
		}
		const auto hash = widget.hash.value_or(
			current->publicDataHash.value_or(0));
		widget.requestId = SendPoll(
			poller,
			target,
			MTPbots_GetProfileWidgetPublicData(
				bot->inputUser(),
				MTP_long(hash)),
			current->revision);
		return true;
	}
	const auto carrier = carriers.front();
	const auto item = poller->session->data().message(carrier);
	const auto media = item
		? dynamic_cast<WidgetMedia*>(item->media())
		: nullptr;
	if (!media
		|| media->fields().widgetId != v::get<uint64>(target)
		|| !item->isRegular()) {
		return false;
	}
	const auto hash = widget.hash.value_or(
		media->fields().publicDataHash.value_or(0));
	widget.requestId = SendPoll(
		poller,
		target,
		MTPmessages_GetWidgetPublicData(
			item->history()->peer->input(),
			MTP_int(item->id),
			MTP_long(hash)),
		std::nullopt);
	widget.carrier = carrier;
	return true;
}

void Process(not_null<Poller*> poller, const Wanted &wanted) {
	for (auto &[target, widget] : poller->widgets) {
		const auto i = wanted.find(target);
		if (widget.requestId
			&& (i == end(wanted)
				|| (widget.carrier
					&& !ranges::contains(i->second, widget.carrier)))) {
			poller->api.request(base::take(widget.requestId)).cancel();
			widget.carrier = FullMsgId();
		}
	}
	const auto now = crl::now();
	auto earliest = crl::time(0);
	for (const auto &[target, carriers] : wanted) {
		auto &widget = poller->widgets.try_emplace(target, PolledWidget{
			.nextDue = now + kDefaultPeriod,
		}).first->second;
		if (widget.requestId) {
			continue;
		} else if (now >= widget.nextDue) {
			// A canceled or failed request never brings the next poll closer.
			widget.nextDue = now + widget.period;
			if (Send(poller, target, widget, carriers)) {
				continue;
			}
		}
		if (!earliest || widget.nextDue < earliest) {
			earliest = widget.nextDue;
		}
	}
	if (earliest) {
		poller->timer.callOnce(earliest - now);
	} else {
		poller->timer.cancel();
	}
}

void StartPoller(not_null<Main::Session*> session) {
	auto &pollers = States().pollers;
	if (pollers.contains(session)) {
		return;
	}
	pollers.emplace(session, std::make_unique<Poller>(session));
	session->lifetime().add([=] {
		States().pollers.remove(session);
	});
}

void Refresh() {
	auto &registry = States();
	registry.refreshPosted = false;
	auto wanted = base::flat_map<not_null<Main::Session*>, Wanted>();
	for (const auto &item : Runtime::WatchingOnScreen()) {
		const auto media = dynamic_cast<WidgetMedia*>(item->media());
		const auto id = media ? media->fields().widgetId : std::nullopt;
		if (id && item->isRegular()) {
			const auto session = &item->history()->session();
			wanted[session][*id].push_back(item->fullId());
		}
	}
	for (const auto &bot : Runtime::PagesOnScreen()) {
		wanted[&bot->session()].try_emplace(peerToUser(bot->id));
	}
	for (const auto &[session, groups] : wanted) {
		StartPoller(session);
	}
	for (const auto &[session, poller] : registry.pollers) {
		Process(poller.get(), wanted[session]);
	}
}

} // namespace

void RegisterCarrier(not_null<WidgetMedia*> media) {
	if (const auto id = media->fields().widgetId) {
		States().carriers[*id].emplace(media);
	}
}

void UnregisterCarrier(not_null<WidgetMedia*> media) {
	const auto id = media->fields().widgetId;
	if (!id) {
		return;
	}
	auto &carriers = States().carriers;
	const auto i = carriers.find(*id);
	if (i == end(carriers)) {
		return;
	}
	i->second.remove(media);
	if (i->second.empty()) {
		carriers.erase(i);
	}
}

void ApplyStateUpdate(
		not_null<Main::Session*> session,
		const MTPDupdateMessageWidgetData &data) {
	const auto item = session->data().message(
		peerFromMTP(data.vpeer()),
		data.vmsg_id().v);
	const auto media = item
		? dynamic_cast<WidgetMedia*>(item->media())
		: nullptr;
	if (!media) {
		return;
	}
	const auto chat = data.vchat_data();
	const auto shared = data.vpublic_data();
	const auto hash = data.vpublic_data_hash();
	const auto edit = WidgetStateEdit{
		.chatData = chat ? std::make_optional(chat->v) : std::nullopt,
		.publicData = shared ? std::make_optional(shared->v) : std::nullopt,
		.publicDataHash = hash ? std::make_optional(hash->v) : std::nullopt,
	};
	if (media->applyState(edit)) {
		Runtime::StateChanged({ media->parent() });
	}
}

void ApplyStateUpdate(
		not_null<Main::Session*> session,
		const MTPDupdateBotProfileWidgetData &data) {
	if (const auto bot = session->data().userLoaded(data.vbot_id())) {
		ApplyPageState(bot, { .chatData = data.vchat_data().v });
	}
}

void WatchersChanged() {
	auto &registry = States();
	if (registry.refreshPosted) {
		return;
	}
	registry.refreshPosted = true;
	crl::on_main([] {
		Refresh();
	});
}

} // namespace Tgw
