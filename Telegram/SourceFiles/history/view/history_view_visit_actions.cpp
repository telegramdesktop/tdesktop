/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_visit_actions.h"

#include "api/api_feed_events.h"
#include "api/api_read_metrics.h"
#include "apiwrap.h"
#include "base/timer.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_list_widget.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace HistoryView {
namespace {

constexpr auto kLinkLeaveTimeout = 10 * crl::time(1000);

using Duration = std::optional<crl::time>;

[[nodiscard]] std::optional<Api::FeedEvent> VisitEvent(
		not_null<HistoryItem*> item,
		const Api::ReadMetricTag &tag,
		Api::FeedAction action,
		Api::FeedEventKind kind) {
	if (!IsServerMsgId(item->id)
		|| !tag.recommendation
		|| tag.surface != Api::EventSurface::Channel) {
		return std::nullopt;
	}
	return Api::FeedEvent{
		.peer = item->history()->peer,
		.msgId = item->id,
		.action = action,
		.kind = kind,
		.tag = tag,
	};
}

[[nodiscard]] std::optional<Api::FeedEvent> ContextVisitEvent(
		const QVariant &context,
		Api::FeedAction action,
		Api::FeedEventKind kind) {
	const auto my = context.value<ClickHandlerContext>();
	const auto window = my.sessionWindow.get();
	const auto delegate = my.elementDelegate
		? my.elementDelegate()
		: nullptr;
	if (!window || !delegate) {
		return std::nullopt;
	}
	const auto id = my.exactItemId ? my.exactItemId : my.itemId;
	const auto item = window->session().data().message(id);
	if (!item) {
		return std::nullopt;
	}
	return VisitEvent(
		item,
		delegate->elementReadMetricTag(item),
		action,
		kind);
}

[[nodiscard]] rpl::producer<Duration> AppReturnDuration() {
	return rpl::make_producer<Duration>([](auto consumer) {
		struct State {
			base::Timer timeout;
			bool initial = true;
			bool departed = false;
		};
		auto lifetime = rpl::lifetime();
		const auto state = lifetime.make_state<State>();
		const auto started = crl::now();
		state->timeout.setCallback([=] {
			consumer.put_next(std::nullopt);
		});
		state->timeout.callOnce(kLinkLeaveTimeout);
		Core::App().appDeactivatedValue(
		) | rpl::on_next([=](bool deactivated) {
			const auto initial = base::take(state->initial);
			if (deactivated && initial) {
				consumer.put_next(std::nullopt);
			} else if (deactivated) {
				state->departed = true;
				state->timeout.cancel();
			} else if (state->departed) {
				consumer.put_next(crl::now() - started);
			}
		}, lifetime);
		return lifetime;
	});
}

[[nodiscard]] rpl::producer<Duration> WindowCloseDuration(
		rpl::lifetime &window) {
	const auto started = crl::now();
	const auto closed = std::make_shared<rpl::event_stream<>>();
	window.add([=] {
		closed->fire({});
	});
	return closed->events() | rpl::map([=] {
		return Duration(crl::now() - started);
	});
}

} // namespace

Fn<void()> VisitLinkOpenedCallback(
		const QVariant &context,
		Api::FeedEventKind kind) {
	const auto event = ContextVisitEvent(
		context,
		Api::FeedAction::OpenLink,
		kind);
	if (!event) {
		return nullptr;
	}
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	return [=] {
		const auto strong = sender.get();
		if (!strong) {
			return;
		} else if (kind == Api::FeedEventKind::External) {
			strong->addTimed(*event, AppReturnDuration());
		} else {
			strong->add(*event);
		}
	};
}

Iv::Instance::ShownCallback VisitIvShownCallback(const QVariant &context) {
	const auto event = ContextVisitEvent(
		context,
		Api::FeedAction::OpenIv,
		Api::FeedEventKind::None);
	if (!event) {
		return nullptr;
	}
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	return [=](rpl::lifetime &window) {
		if (const auto strong = sender.get()) {
			strong->addTimed(*event, WindowCloseDuration(window));
		}
	};
}

void ReportVisitPostLinkCopy(
		not_null<ListWidget*> list,
		FullMsgId itemId) {
	auto &session = list->session();
	const auto item = session.data().message(itemId);
	if (!item || !item->hasDirectLink()) {
		return;
	}
	const auto event = VisitEvent(
		item,
		list->elementReadMetricTag(item),
		Api::FeedAction::Forward,
		Api::FeedEventKind::CopyLink);
	if (event) {
		session.api().feedEvents().add(*event);
	}
}

} // namespace HistoryView
