/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_external_gift_market_preview.h"

namespace Data::ExternalGiftMarket {

struct RecoveryTicket {
	RecoveryQuery query;
	std::uint64_t generation = 0;
	std::string continuation;
	std::shared_ptr<const ReadTicketIdentity> identity;
	bool operator==(const RecoveryTicket &) const = default;

	[[nodiscard]] RecoveryReadRequest readRequest() const {
		return { continuation };
	}
};

struct ClosedRecoveryContinuation {
	Scope scope;
	std::string continuation;
};

enum class RecoveryPhase { Loading, Partial, Complete, Limited, Unavailable };

struct RecoveryPresentation {
	std::vector<RecoveryItem> items;
	RecoveryPhase phase = RecoveryPhase::Loading;
};

class RecoveryCoordinator final {
public:
	RecoveryCoordinator() = default;
	RecoveryCoordinator(const RecoveryCoordinator &) = delete;
	RecoveryCoordinator &operator=(const RecoveryCoordinator &) = delete;
	RecoveryCoordinator(RecoveryCoordinator &&) = delete;
	RecoveryCoordinator &operator=(RecoveryCoordinator &&) = delete;

	[[nodiscard]] std::optional<RecoveryTicket> begin(RecoveryQuery query,
			PreviewClock now) {
		cancel();
		if (_closed
			|| !AllowedRecovery(query)
			|| !validClock(now)
			|| _generation == std::numeric_limits<std::uint64_t>::max()) {
			return std::nullopt;
		}
		_query = query;
		_scan = std::make_shared<const RecoveryScanIdentity>();
		_started = _last = now;
		return startRequest(now);
	}

	[[nodiscard]] std::optional<RecoveryTicket> next(
			const RecoveryQuery &current,
			PreviewClock now) {
		if (!check(current, now)
			|| _pending
			|| _view.phase != RecoveryPhase::Partial
			|| _continuation.empty()) {
			return std::nullopt;
		}
		if (_generation == std::numeric_limits<std::uint64_t>::max()) {
			limit();
			return std::nullopt;
		}
		return startRequest(now);
	}

	[[nodiscard]] bool accept(const RecoveryTicket &ticket,
			const RecoveryQuery &current,
			RecoveryPage page, PreviewClock now) {
		if (!_pending
			|| *_pending != ticket
			|| !check(current, now)
			|| !_pending) {
			return false;
		}
		if (page.scope != current.scope
			|| !validPage(page)
			|| (!page.continuation.empty()
				&& std::ranges::find(_seenContinuations, page.continuation)
					!= _seenContinuations.end())
			|| (!_view.items.empty()
				&& !page.items.empty()
				&& _view.items.back().order >= page.items.front().order)) {
			unavailable();
			return false;
		}
		_pending.reset();
		++_pages;
		_continuation = std::move(page.continuation);
		const auto remaining = kMaxItems - _view.items.size();
		const auto count = std::min(remaining, page.items.size());
		_view.items.insert(
			_view.items.end(),
			std::make_move_iterator(page.items.begin()),
			std::make_move_iterator(
				page.items.begin() + std::ptrdiff_t(count)));
		if (count != page.items.size()
			|| (!page.complete
			&& (_pages == kMaxPages || _view.items.size() == kMaxItems))) {
			limit();
		} else if (page.complete) {
			_view.phase = RecoveryPhase::Complete;
		} else {
			_seenContinuations.push_back(_continuation);
			_view.phase = RecoveryPhase::Partial;
		}
		return true;
	}

	void fail(const RecoveryTicket &ticket, const RecoveryQuery &current,
			PreviewClock now) {
		if (_pending
			&& *_pending == ticket
			&& check(current, now)
			&& _pending) {
			unavailable();
		}
	}

	[[nodiscard]] const RecoveryPresentation *visible(
			const RecoveryQuery &current,
			PreviewClock now) {
		return check(current, now) ? &_view : nullptr;
	}

	[[nodiscard]] std::optional<RecoverySelection> selected(
			const RecoveryQuery &current,
			std::string_view order, PreviewClock now) {
		const auto view = visible(current, now);
		if (!view || view->phase == RecoveryPhase::Unavailable)
			return std::nullopt;
		const auto item = std::ranges::find_if(
			view->items,
			[&](const RecoveryItem &item) { return item.order == order; });
		return item != view->items.end()
			? std::optional(RecoverySelection{ current, *item, _scan })
			: std::nullopt;
	}

	[[nodiscard]] bool matchesSelection(const RecoverySelection &selection,
			const RecoveryQuery &current, PreviewClock now) {
		if (!_scan || selection.scan != _scan || selection.query != current) {
			return false;
		}
		const auto active = selected(current, selection.item.order, now);
		return active
			&& active->scan == selection.scan
			&& active->item.status == selection.item.status
			&& active->item.revision == selection.item.revision;
	}

	void cancel() {
		closeContinuation();
		_pending.reset();
		_query.reset();
		_scan.reset();
		_view = {};
		_seenContinuations.clear();
		_pages = 0;
	}

	[[nodiscard]] std::optional<ClosedRecoveryContinuation>
		takeClosedContinuation() {
		return std::exchange(_closed, std::nullopt);
	}

private:
	static constexpr auto kMaxItems = std::size_t(1000);
	static constexpr auto kMaxPages = 20U;
	static constexpr auto kRequestMilliseconds = std::int64_t(5000);
	static constexpr auto kLeaseMilliseconds
		= std::int64_t(kMaxQuoteSeconds) * 1000;

	[[nodiscard]] static bool validClock(PreviewClock now) {
		return now.unixSeconds >= 0
			&& now.unixSeconds <= kMaxTimestamp
			&& now.monotonicMilliseconds >= 0
			&& now.monotonicMilliseconds
				<= std::numeric_limits<std::int64_t>::max()
					- kLeaseMilliseconds;
	}

	[[nodiscard]] static bool validPage(const RecoveryPage &page) {
		if (page.items.size() > kMaxRows
			|| page.complete != page.continuation.empty()
			|| (!page.complete
				&& (page.items.empty()
				|| !ValidToken(page.continuation)))) {
			return false;
		}
		for (auto i = page.items.begin(); i != page.items.end(); ++i) {
			if (!ValidRecoveryItem(*i)
				|| (i != page.items.begin() && (i - 1)->order >= i->order)) {
				return false;
			}
		}
		return true;
	}

	[[nodiscard]] bool check(const RecoveryQuery &current, PreviewClock now) {
		if (!_query || *_query != current || !AllowedRecovery(current)) {
			cancel();
			return false;
		}
		if (_view.phase == RecoveryPhase::Unavailable) return true;
		if (!validClock(now)
			|| now.unixSeconds < _last.unixSeconds
			|| now.monotonicMilliseconds < _last.monotonicMilliseconds
			|| now.unixSeconds - _started.unixSeconds >= kMaxQuoteSeconds
			|| now.monotonicMilliseconds - _started.monotonicMilliseconds
				>= kLeaseMilliseconds
			|| (_pending
				&& now.monotonicMilliseconds - _requestStarted
				>= kRequestMilliseconds)) {
			unavailable();
			return true;
		}
		_last = now;
		return true;
	}

	[[nodiscard]] std::optional<RecoveryTicket> startRequest(
			PreviewClock now) {
		_requestStarted = now.monotonicMilliseconds;
		_view.phase = RecoveryPhase::Loading;
		_pending = RecoveryTicket{ *_query, ++_generation, _continuation,
			std::make_shared<const ReadTicketIdentity>() };
		return _pending;
	}

	void closeContinuation() {
		if (!_continuation.empty()) {
			_closed = ClosedRecoveryContinuation{
				_query->scope, std::move(_continuation) };
			_continuation.clear();
		}
	}

	void limit() {
		closeContinuation();
		_view.phase = RecoveryPhase::Limited;
	}

	void unavailable() {
		closeContinuation();
		_pending.reset();
		_scan.reset();
		_view = { {}, RecoveryPhase::Unavailable };
		_seenContinuations.clear();
	}

	std::uint64_t _generation = 0;
	std::optional<RecoveryQuery> _query;
	std::shared_ptr<const RecoveryScanIdentity> _scan;
	std::optional<RecoveryTicket> _pending;
	std::optional<ClosedRecoveryContinuation> _closed;
	RecoveryPresentation _view;
	std::string _continuation;
	std::vector<std::string> _seenContinuations;
	PreviewClock _started;
	PreviewClock _last;
	std::int64_t _requestStarted = 0;
	unsigned _pages = 0;
};

[[nodiscard]] inline std::optional<StatusTicket>
	OrderPresenter::beginRecoveredStatus(
		const PreviewQuery &current,
		const RecoveryQuery &recoveryCurrent,
		RecoveryCoordinator &coordinator,
		const RecoverySelection &selection,
		PreviewClock now) {
	if (!AllowedRecovery(recoveryCurrent)
		|| selection.query != recoveryCurrent
		|| !AllowedPreview(current)
		|| current.scope != recoveryCurrent.scope
		|| current.session != recoveryCurrent.session
		|| !ValidRecoveryItem(selection.item)) {
		clear();
		return std::nullopt;
	}
	if (!coordinator.matchesSelection(selection, recoveryCurrent, now)) {
		return std::nullopt;
	}
	const auto ticket = beginStatus(
		current,
		selection.item.order,
		now,
		recoveryCurrent);
	if (!ticket) return std::nullopt;
	if (!_recoveryFloor
		|| selection.item.revision > _recoveryFloor->revision) {
		_recoveryFloor = selection.item;
	}
	if (_status && _revision) {
		if (*_revision < _recoveryFloor->revision) _statusUnavailable = true;
		if (!CompatibleRecoveryStatus(_recoveryFloor->status, *_status)) {
			_statusUnavailable = true;
			if (*_revision >= _recoveryFloor->revision)
				_reconciliationRequired = true;
		}
	}
	return ticket;
}

} // namespace Data::ExternalGiftMarket
