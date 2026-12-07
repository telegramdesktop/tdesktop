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
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_groups.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_read_metrics_tracker.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "media/view/media_view_open_common.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

namespace HistoryView {
namespace {

constexpr auto kLinkLeaveTimeout = 10 * crl::time(1000);
constexpr auto kListenPauseTimeout = 60 * crl::time(1000);

using Duration = std::optional<crl::time>;
using ShownMedia = ::Media::View::ShownMedia;
using ShownMediaState = ::Media::View::ShownMediaState;
using TrackState = ::Media::Player::TrackState;

// Nothing from Saved, nor of a channel that will not open.
[[nodiscard]] bool Reported(
		not_null<HistoryItem*> item,
		not_null<ChannelData*> channel) {
	const auto place = item->history()->peer;
	return !place->isSelf()
		&& (channel == place
			|| (!channel->isForbidden()
				&& (channel->isPublic() || channel->amParticipant())));
}

[[nodiscard]] std::optional<Api::FeedEvent> VisitEvent(
		not_null<HistoryItem*> item,
		const Api::ReadMetricTag &tag,
		Api::FeedAction action,
		Api::FeedEventKind kind) {
	if (const auto group = item->history()->owner().groups().find(item)) {
		item = group->items.front();
	}
	const auto source = ReadSource(item);
	const auto peer = source
		? item->history()->owner().peer(source->peer)->asChannel()
		: nullptr;
	if (!peer || !Reported(item, peer)) {
		return std::nullopt;
	}
	return Api::FeedEvent{
		.peer = peer,
		.msgId = source->msg,
		.action = action,
		.kind = kind,
		.tag = tag,
	};
}

// A forward's header tapped where a mention would report: open_channel of
// the source channel and post, the place's surface, no slate. Nothing for
// the place's own channel.
[[nodiscard]] std::optional<Api::FeedEvent> ForwardHeaderEvent(
		not_null<HistoryItem*> item,
		const Api::ReadMetricTag &tag) {
	if (const auto group = item->history()->owner().groups().find(item)) {
		item = group->items.front();
	}
	const auto place = item->history()->peer;
	const auto from = item->originalSender();
	const auto channel = from ? from->asBroadcast() : nullptr;
	if (!ReadSource(item)
		|| !channel
		|| from == place
		|| !IsServerMsgId(item->originalId())
		|| !Reported(item, channel)) {
		return std::nullopt;
	}
	return Api::FeedEvent{
		.peer = from,
		.msgId = item->originalId(),
		.action = Api::FeedAction::OpenChannel,
		.tag = { .surface = tag.surface },
	};
}

[[nodiscard]] auto ContextItem(const QVariant &context)
-> std::optional<std::pair<not_null<HistoryItem*>, Api::ReadMetricTag>> {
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
	return std::make_pair(item, delegate->elementReadMetricTag(item));
}

[[nodiscard]] std::optional<Api::FeedEvent> ContextVisitEvent(
		const QVariant &context,
		Api::FeedAction action,
		Api::FeedEventKind kind) {
	const auto clicked = ContextItem(context);
	return clicked
		? VisitEvent(clicked->first, clicked->second, action, kind)
		: std::nullopt;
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

[[nodiscard]] rpl::producer<Duration> InAppReturnDuration(
		not_null<Window::SessionController*> window,
		not_null<PeerData*> peer) {
	return rpl::make_producer<Duration>([=](auto consumer) {
		struct State {
			base::Timer timeout;
			bool departed = false;
		};
		auto lifetime = rpl::lifetime();
		const auto state = lifetime.make_state<State>();
		const auto started = crl::now();
		state->timeout.setCallback([=] {
			consumer.put_next(std::nullopt);
		});
		state->timeout.callOnce(kLinkLeaveTimeout);
		// A destination in its own window (IV, a mini app, a story, a chat
		// window) leaves the main window, the app stays active.
		rpl::combine(
			window->activeChatValue(),
			window->window().layerShownValue(),
			Core::App().appDeactivatedValue(),
			window->widget()->windowActiveValue()
		) | rpl::on_next([=](
				Dialogs::Key chat,
				bool layer,
				bool away,
				bool active) {
			if (state->departed) {
				consumer.put_next(crl::now() - started);
			} else if (chat.peer() != peer || layer || away || !active) {
				state->departed = true;
				state->timeout.cancel();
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

[[nodiscard]] Api::FeedEventKind MediaKind(
		not_null<DocumentData*> document) {
	using Kind = Api::FeedEventKind;
	if (document->isVoiceMessage()) {
		return Kind::Voice;
	} else if (document->isVideoMessage()) {
		return Kind::Round;
	} else if (document->isAnimation()) {
		return Kind::Gif;
	} else if (document->isVideoFile()) {
		return Kind::Video;
	}
	return Kind::Document;
}

[[nodiscard]] ShownMedia ExpectedShown(
		not_null<HistoryItem*> item,
		PhotoId photoId,
		DocumentId documentId) {
	return {
		.sessionUniqueId = item->history()->session().uniqueId(),
		.itemId = item->fullId(),
		.photoId = photoId,
		.documentId = documentId,
	};
}

[[nodiscard]] bool Displayed(
		const ShownMediaState &state,
		const ShownMedia &media) {
	return (state.window == media) || (state.pip == media);
}

[[nodiscard]] rpl::producer<Duration> ViewerDuration(ShownMedia media) {
	const auto started = crl::now();
	return Core::App().mediaViewShownChanges(
	) | rpl::filter([=](const ShownMediaState &state) {
		return !Displayed(state, media);
	}) | rpl::map([=] {
		return Duration(crl::now() - started);
	});
}

[[nodiscard]] bool SameTrack(const AudioMsgId &a, const AudioMsgId &b) {
	return (a.audio() == b.audio()) && (a.contextId() == b.contextId());
}

[[nodiscard]] bool LiveTrack(const AudioMsgId &audio) {
	const auto state = ::Media::Player::instance()->getState(audio.type());
	return SameTrack(state.id, audio)
		&& !::Media::Player::IsStopped(state.state);
}

[[nodiscard]] rpl::producer<Duration> PlayedDuration(AudioMsgId audio) {
	return rpl::make_producer<Duration>([=](auto consumer) {
		using ::Media::Player::IsStopped;
		using ::Media::Player::State;
		struct Listening {
			base::Timer timeout;
			crl::time elapsed = 0;
			crl::time started = 0;
			bool playing = false;
			bool observed = false;
		};
		auto lifetime = rpl::lifetime();
		const auto state = lifetime.make_state<Listening>();
		const auto type = audio.type();
		const auto finish = [=] {
			if (base::take(state->playing)) {
				state->elapsed += crl::now() - state->started;
			}
			state->timeout.cancel();
			consumer.put_next(state->observed
				? Duration(state->elapsed)
				: std::nullopt);
		};
		const auto apply = [=](const TrackState &now) {
			if (!SameTrack(now.id, audio)
				|| (IsStopped(now.state) && now.state != State::Stopped)) {
				finish();
				return;
			}
			const auto playing = !IsStopped(now.state)
				&& ::Media::Player::instance()->isPlaying(type);
			if (state->playing == playing) {
				return;
			}
			state->playing = playing;
			if (playing) {
				state->started = crl::now();
				state->observed = true;
				state->timeout.cancel();
			} else {
				state->elapsed += crl::now() - state->started;
				state->timeout.callOnce(kListenPauseTimeout);
			}
		};
		state->timeout.setCallback(finish);
		state->timeout.callOnce(kListenPauseTimeout);
		const auto player = ::Media::Player::instance();
		player->updatedNotifier(
		) | rpl::filter([=](const TrackState &now) {
			return (now.id.type() == type);
		}) | rpl::on_next(apply, lifetime);
		player->stops(type) | rpl::on_next(finish, lifetime);
		apply(player->getState(type));
		return lifetime;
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
	const auto window = context.value<ClickHandlerContext>().sessionWindow;
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	auto place = window.get()
		? window.get()->activeChatCurrent().peer()
		: nullptr;
	if (!place) {
		place = event->peer;
	}
	return [=] {
		const auto strong = sender.get();
		const auto controller = window.get();
		if (!strong || !controller) {
			return;
		}
		strong->addTimed(*event, (kind == Api::FeedEventKind::External)
			? AppReturnDuration()
			: InAppReturnDuration(controller, place));
	};
}

ClickHandlerPtr VisitForwardHeaderLink(ClickHandlerPtr open) {
	return std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto clicked = ContextItem(context.other);
		const auto event = clicked
			? ForwardHeaderEvent(clicked->first, clicked->second)
			: std::nullopt;
		open->onClick(context);
		if (event) {
			event->peer->session().api().feedEvents().add(*event);
		}
	});
}

Iv::Instance::ShownCallback VisitIvShownCallback(const QVariant &context) {
	const auto event = ContextVisitEvent(
		context,
		Api::FeedAction::OpenIv,
		Api::FeedEventKind::None);
	if (!event) {
		return {};
	}
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	auto callback = [=](rpl::lifetime &window) {
		if (const auto strong = sender.get()) {
			strong->addTimed(*event, WindowCloseDuration(window));
		}
	};
	return { FullMsgId(event->peer->id, event->msgId), std::move(callback) };
}

void ReportVisitPostLinkCopy(
		not_null<ListWidget*> list,
		FullMsgId itemId) {
	auto &session = list->session();
	const auto item = session.data().message(itemId);
	if (!item
		|| !item->hasDirectLink()
		|| !item->history()->peer->isBroadcast()) {
		return; // The link copied is the place's, not the channel post's.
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

void OpenVisitPhoto(
		not_null<HistoryItem*> item,
		const Api::ReadMetricTag &tag,
		not_null<PhotoData*> photo,
		FnMut<void()> open) {
	const auto event = VisitEvent(
		item,
		tag,
		Api::FeedAction::OpenMedia,
		Api::FeedEventKind::Photo);
	if (!event) {
		open();
		return;
	}
	const auto expected = ExpectedShown(item, photo->id, DocumentId());
	const auto wasShown = Displayed(Core::App().mediaViewShown(), expected);
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	open();
	const auto strong = sender.get();
	if (strong
		&& !wasShown
		&& Displayed(Core::App().mediaViewShown(), expected)) {
		strong->addTimed(*event, ViewerDuration(expected));
	}
}

void OpenVisitDocument(
		not_null<HistoryItem*> item,
		const Api::ReadMetricTag &tag,
		not_null<DocumentData*> document,
		FnMut<void(Fn<void()> opened)> open) {
	const auto event = VisitEvent(
		item,
		tag,
		Api::FeedAction::OpenMedia,
		MediaKind(document));
	if (!event) {
		open(nullptr);
		return;
	}
	const auto expected = ExpectedShown(item, PhotoId(), document->id);
	const auto audio = AudioMsgId(document, item->fullId());
	const auto wasLive = LiveTrack(audio);
	const auto wasShown = Displayed(Core::App().mediaViewShown(), expected);
	const auto sender = base::make_weak(
		&event->peer->session().api().feedEvents());
	open([=] {
		if (const auto strong = sender.get()) {
			strong->add(*event);
		}
	});
	const auto strong = sender.get();
	if (!strong || wasLive) {
		// A click on the playing track (pause, viewer) is not a new open.
		return;
	} else if (LiveTrack(audio)) {
		strong->addTimed(*event, PlayedDuration(audio));
	} else if (!wasShown
		&& Displayed(Core::App().mediaViewShown(), expected)) {
		strong->addTimed(*event, ViewerDuration(expected));
	}
}

} // namespace HistoryView
