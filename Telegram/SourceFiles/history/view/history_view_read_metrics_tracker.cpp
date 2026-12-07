/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_read_metrics_tracker.h"

#include "api/api_read_metrics.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"

namespace HistoryView {
namespace {

constexpr auto kGracePeriod = crl::time(300);
constexpr auto kActivityTimeout = 15 * crl::time(1000);
constexpr auto kMaxTrackingDuration = 5 * 60 * crl::time(1000);
constexpr auto kMinReportThreshold = crl::time(300);

} // namespace

Api::EventSurface ChatReadSurface(not_null<PeerData*> peer) {
	if (peer->isBroadcast()) {
		return Api::EventSurface::Channel;
	} else if (peer->isSelf()) {
		return Api::EventSurface::Saved;
	} else if (peer->isBot()) {
		return Api::EventSurface::Bot;
	} else if (peer->isChat() || peer->isMegagroup()) {
		return Api::EventSurface::Group;
	}
	return Api::EventSurface::Chat;
}

std::optional<FullMsgId> ReadSource(not_null<HistoryItem*> item) {
	if (!item->isRegular() || item->isService()) {
		return std::nullopt;
	} else if (item->history()->peer->isBroadcast()) {
		return item->fullId();
	} else if (!item->Has<HistoryMessageForwarded>()) {
		// A message sent as a channel right in a group is no channel post.
		return std::nullopt;
	}
	const auto from = item->originalSender();
	const auto id = item->originalId();
	if (!from || !from->isBroadcast() || !IsServerMsgId(id)) {
		return std::nullopt;
	}
	return FullMsgId(from->id, id);
}

ReadMetricsTracker::ReadMetricsTracker(
	not_null<Main::Session*> session,
	TagResolver tag)
: _session(session)
, _tag(std::move(tag))
, _timer([=] { sync(crl::now()); }) {
	Core::App().appDeactivatedValue(
	) | rpl::on_next([=](bool deactivated) {
		const auto appActive = !deactivated;
		if (_appActive == appActive) {
			return;
		}
		_appActive = appActive;
		refreshPaused(crl::now());
	}, _lifetime);
	_session->api().readMetrics().flushRequests(
	) | rpl::on_next([=] {
		finalizeAll();
	}, _lifetime);
}

ReadMetricsTracker::~ReadMetricsTracker() {
	finalizeAll();
}

void ReadMetricsTracker::startBatch(int visibleTop, int visibleBottom) {
	_batchNow = crl::now();
	sync(_batchNow);
	_batchViewportHeight = visibleBottom - visibleTop;
	_batchVisibleTop = visibleTop;
	_batchVisibleBottom = visibleBottom;
	_batchVisible.clear();
}

void ReadMetricsTracker::push(
		not_null<HistoryItem*> item,
		int itemTop,
		int itemHeight) {
	const auto source = item->history()->peer->isSelf()
		? std::nullopt
		: ReadSource(item);
	if (!source) {
		return;
	}
	const auto top = std::max(itemTop, _batchVisibleTop) - itemTop;
	const auto bottom = std::min(
		itemTop + itemHeight,
		_batchVisibleBottom) - itemTop;

	// In view: half of the post on screen, or half of the screen.
	if (bottom <= top
		|| 2 * (bottom - top) < std::min(itemHeight, _batchViewportHeight)) {
		return;
	}
	_batchVisible[item->fullId()] = Seen{
		.top = top,
		.bottom = bottom,
		.baseHeight = itemHeight,
		.source = *source,
		.tag = _tag(item),
	};
}

void ReadMetricsTracker::endBatch() {
	_visible = base::take(_batchVisible);
	_viewportHeight = _batchViewportHeight;
	if (!_paused) {
		apply(_batchNow);
	}
	restartTimer();
}

void ReadMetricsTracker::apply(crl::time now) {
	for (auto &[id, tracked] : _tracked) {
		if (!tracked.exitStart && !_visible.contains(id)) {
			tracked.exitStart = now;
		}
	}
	for (auto i = _parked.begin(); i != _parked.end();) {
		if (_visible.contains(*i)) {
			++i;
		} else {
			i = _parked.erase(i); // It left: back in view is a new read.
		}
	}
	for (const auto &[id, seen] : _visible) {
		auto i = _tracked.find(id);
		if (i == end(_tracked)) {
			if (_parked.contains(id)) {
				continue;
			}
			i = _tracked.emplace(id, TrackedItem{
				.viewId = Api::NewRandomId(),
				.lastUpdate = now,
				.source = seen.source,
				.tag = seen.tag,
			}).first;
		} else if (i->second.exitStart) {
			// Back within the grace: the same read, the gap not counted.
			i->second.exitStart = 0;
			i->second.lastUpdate = now;
		}
		see(i->second, seen);
	}
}

void ReadMetricsTracker::see(TrackedItem &tracked, const Seen &seen) const {
	// Seen is the union of the ranges on screen, not their span.
	auto &ranges = tracked.seenRanges;
	auto top = seen.top;
	auto bottom = seen.bottom;
	if (top < bottom) {
		const auto from = ranges::find_if(ranges, [&](const auto &range) {
			return range.second >= top;
		});
		auto till = from;
		for (; till != end(ranges) && till->first <= bottom; ++till) {
			top = std::min(top, till->first);
			bottom = std::max(bottom, till->second);
		}
		ranges.insert(ranges.erase(from, till), { top, bottom });
	}
	accumulate_max(tracked.maxBaseHeight, seen.baseHeight);
	accumulate_max(tracked.maxViewportHeight, _viewportHeight);
}

void ReadMetricsTracker::registerActivity() {
	// Kept while paused too: the input that ends idle comes before the resume.
	const auto now = crl::now();
	if (activeUntil() < now) {
		sync(now); // The time before this input is not active.
	}
	_lastActivity = now;
	if (!_parked.empty() && !_paused) {
		// The parked posts still in view resume as new reads.
		_parked.clear();
		apply(now);
		restartTimer();
	}
}

void ReadMetricsTracker::setScreenActive(bool active) {
	if (_screenActive == active) {
		return;
	}
	_screenActive = active;
	refreshPaused(crl::now());
}

void ReadMetricsTracker::refreshTags() {
	const auto now = crl::now();
	sync(now);
	for (auto &[id, seen] : _visible) {
		if (const auto item = _session->data().message(id)) {
			seen.tag = _tag(item);
		}
	}
	// A read in view under the old tag ends, the next one has the new tag.
	for (auto it = _tracked.begin(); it != _tracked.end();) {
		const auto i = _visible.find(it->first);
		if (i == end(_visible) || i->second.tag == it->second.tag) {
			++it;
			continue;
		}
		finalize(it->second);
		it = _tracked.erase(it);
	}
	if (!_paused) {
		apply(now);
	}
	restartTimer();
}

void ReadMetricsTracker::sync(crl::time now) {
	if (_paused) {
		return;
	}
	const auto activeUntil = this->activeUntil();
	for (auto it = _tracked.begin(); it != _tracked.end();) {
		auto &tracked = it->second;
		if (tracked.exitStart) {
			if (now - tracked.exitStart >= kGracePeriod) {
				finalize(tracked);
				it = _tracked.erase(it);
				continue;
			}
		} else {
			// At the cap the read ends. The user active (input within 15 s):
			// the next read starts at once; idle: parked until the next input.
			auto from = tracked.lastUpdate;
			auto parked = false;
			while (true) {
				const auto till = std::min(
					now,
					from + kMaxTrackingDuration - tracked.totalInView);
				addElapsed(tracked, from, till, activeUntil);
				if (tracked.totalInView < kMaxTrackingDuration) {
					break;
				}
				finalize(tracked);
				if (activeUntil <= till) {
					parked = true;
					break;
				}
				const auto i = _visible.find(it->first);
				Assert(i != end(_visible));
				const auto &seen = i->second;
				tracked = TrackedItem{
					.viewId = Api::NewRandomId(),
					.source = seen.source,
					.tag = seen.tag,
				};
				see(tracked, seen);
				from = till;
			}
			if (parked) {
				_parked.emplace(it->first);
				it = _tracked.erase(it);
				continue;
			}
			tracked.lastUpdate = now;
		}
		++it;
	}
	restartTimer();
}

void ReadMetricsTracker::refreshPaused(crl::time now) {
	const auto paused = !_appActive || !_screenActive;
	if (_paused == paused) {
		return;
	} else if (paused) {
		// Leaving ends the reads; they are sent now, not after the return.
		finalizeAll();
		_parked.clear();
		_paused = true;
	} else {
		// The posts still in view start new reads.
		_paused = false;
		apply(now);
		restartTimer();
	}
}

void ReadMetricsTracker::restartTimer() {
	auto nearest = crl::time(0);
	if (!_paused) {
		for (const auto &[id, tracked] : _tracked) {
			const auto deadline = tracked.exitStart
				? (tracked.exitStart + kGracePeriod)
				: (tracked.lastUpdate
					+ kMaxTrackingDuration
					- tracked.totalInView);
			if (!nearest || deadline < nearest) {
				nearest = deadline;
			}
		}
	}
	if (!nearest) {
		_timer.cancel();
		return;
	}
	_timer.callOnce(std::max(nearest - crl::now(), crl::time(0)));
}

crl::time ReadMetricsTracker::activeUntil() const {
	return _lastActivity ? (_lastActivity + kActivityTimeout) : 0;
}

void ReadMetricsTracker::addElapsed(
		TrackedItem &tracked,
		crl::time from,
		crl::time till,
		crl::time activeUntil) const {
	if (till <= from) {
		return;
	}
	tracked.totalInView += (till - from);
	if (activeUntil > from) {
		tracked.activeInView += std::min(till, activeUntil) - from;
	}
}

void ReadMetricsTracker::finalize(const TrackedItem &tracked) {
	if (tracked.viewId == 0 || tracked.totalInView < kMinReportThreshold) {
		return;
	}
	const auto scaledHeight = tracked.maxBaseHeight * 1000.0;
	const auto heightKnown = (tracked.maxBaseHeight > 0)
		&& (tracked.maxViewportHeight > 0);
	const auto heightRatio = heightKnown
		? int(base::SafeRound(scaledHeight / tracked.maxViewportHeight))
		: 0;
	auto seenHeight = 0;
	for (const auto &[top, bottom] : tracked.seenRanges) {
		seenHeight += bottom - top;
	}
	const auto scaledSeen = seenHeight * 1000.0;
	const auto seenRange = (tracked.maxBaseHeight > 0)
		? std::clamp(
			int(base::SafeRound(scaledSeen / tracked.maxBaseHeight)),
			0,
			1000)
		: 0;
	const auto &source = tracked.source;
	_session->api().readMetrics().add(_session->data().peer(source.peer), {
		.msgId = source.msg,
		.viewId = tracked.viewId,
		.timeInViewMs = int(tracked.totalInView),
		.activeTimeInViewMs = int(tracked.activeInView),
		.heightToViewportRatioPermille = heightRatio,
		.seenRangeRatioPermille = seenRange,
		.tag = tracked.tag,
		.eventTime = base::unixtime::now(),
	});
}

void ReadMetricsTracker::finalizeAll() {
	sync(crl::now());
	for (const auto &[_, tracked] : _tracked) {
		finalize(tracked);
	}
	_tracked.clear();
	_timer.cancel();
	_session->api().readMetrics().send();
}

} // namespace HistoryView
