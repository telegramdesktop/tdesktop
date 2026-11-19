/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_read_metrics.h"
#include "base/timer.h"

class PeerData;
class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace HistoryView {

[[nodiscard]] Api::EventSurface ChatReadSurface(not_null<PeerData*> peer);

// The channel post a read or an action is about: a channel's own post, or
// elsewhere the source of a forwarded channel post. Nothing for the rest.
[[nodiscard]] std::optional<FullMsgId> ReadSource(not_null<HistoryItem*> item);

class ReadMetricsTracker final {
public:
	using TagResolver = Fn<Api::ReadMetricTag(not_null<HistoryItem*>)>;

	ReadMetricsTracker(not_null<Main::Session*> session, TagResolver tag);
	~ReadMetricsTracker();

	void startBatch(int visibleTop, int visibleBottom);
	void push(not_null<HistoryItem*> item, int itemTop, int itemHeight);
	void endBatch();
	void registerActivity();
	void setScreenActive(bool active);
	void refreshTags();

private:
	// The part of a post on screen in the last batch.
	struct Seen {
		int top = 0;
		int bottom = 0;
		int baseHeight = 0;
		FullMsgId source;
		Api::ReadMetricTag tag;
	};
	struct TrackedItem {
		uint64 viewId = 0;
		crl::time lastUpdate = 0;
		crl::time exitStart = 0; // Out of view since, 0 while in view.
		crl::time totalInView = 0;
		crl::time activeInView = 0;
		std::vector<std::pair<int, int>> seenRanges; // Sorted, disjoint.
		int maxBaseHeight = 0;
		int maxViewportHeight = 0;
		FullMsgId source;
		Api::ReadMetricTag tag;
	};

	void sync(crl::time now);
	void apply(crl::time now);
	void see(TrackedItem &tracked, const Seen &seen) const;
	void refreshPaused(crl::time now);
	void restartTimer();
	[[nodiscard]] crl::time activeUntil() const;
	void addElapsed(
		TrackedItem &tracked,
		crl::time from,
		crl::time till,
		crl::time activeUntil) const;
	void finalize(const TrackedItem &tracked);
	void finalizeAll();

	const not_null<Main::Session*> _session;
	const TagResolver _tag;
	base::flat_map<FullMsgId, TrackedItem> _tracked;
	base::flat_map<FullMsgId, Seen> _visible;
	base::flat_set<FullMsgId> _parked; // Capped without input, in view.
	int _viewportHeight = 0;
	crl::time _batchNow = 0;
	int _batchViewportHeight = 0;
	int _batchVisibleTop = 0;
	int _batchVisibleBottom = 0;
	base::flat_map<FullMsgId, Seen> _batchVisible;
	crl::time _lastActivity = 0;
	bool _appActive = true;
	bool _screenActive = true;
	bool _paused = false;
	base::Timer _timer;
	rpl::lifetime _lifetime;

};

} // namespace HistoryView
