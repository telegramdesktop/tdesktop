/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_external_gift_market.h"

#include <cstddef>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace Data::ExternalGiftMarket {

struct PreviewQuery {
	Scope scope;
	std::uintptr_t session = 0;
	std::uintptr_t recipientSession = 0;
	bool selfRecipient = false;
	bool forCraft = false;
	bool starsOnly = false;
	bool tonOnly = false;
	bool fragmentOnly = false;
	bool attributesSelected = false;
	int sort = 0;
	bool operator==(const PreviewQuery &) const = default;
};

[[nodiscard]] inline bool AllowedPreview(const PreviewQuery &query) {
	return ValidScope(query.scope)
		&& query.session != 0
		&& query.session == query.recipientSession
		&& query.selfRecipient
		&& !query.forCraft
		&& !query.starsOnly
		&& !query.fragmentOnly
		&& !query.attributesSelected
		&& query.sort >= 0
		&& query.sort <= 2;
}

struct PreviewClock {
	std::int64_t unixSeconds = -1;
	std::int64_t monotonicMilliseconds = -1;
};

struct ReadTicketIdentity final {};

struct PreviewTicket {
	PreviewQuery query;
	std::uint64_t generation = 0;
	std::string handle;
	std::string continuation;
	std::shared_ptr<const ReadTicketIdentity> identity;
	bool operator==(const PreviewTicket &) const = default;
	[[nodiscard]] CatalogReadRequest readRequest() const {
		return { handle, continuation };
	}
};

struct PreviewViewIdentity final {};

struct PreviewSelection {
	std::shared_ptr<const PreviewViewIdentity> view;
	std::string handle;
};

struct QuoteReviewLease {
	std::shared_ptr<const PreviewViewIdentity> view;
	std::int64_t deadline = 0;
};

struct ClosedPreviewView {
	Scope scope;
	std::string handle;
	bool operator==(const ClosedPreviewView &) const = default;
};

class PreviewCoordinator final {
public:
	PreviewCoordinator() = default;
	PreviewCoordinator(const PreviewCoordinator &) = delete;
	PreviewCoordinator &operator=(const PreviewCoordinator &) = delete;
	PreviewCoordinator(PreviewCoordinator &&) = delete;
	PreviewCoordinator &operator=(PreviewCoordinator &&) = delete;

	[[nodiscard]] std::optional<PreviewTicket> begin(
			PreviewQuery query,
			PreviewClock now) {
		cancel();
		if (_closedView
			|| !AllowedPreview(query)
			|| !validClock(now)
			|| _generation == std::numeric_limits<std::uint64_t>::max()) {
			return std::nullopt;
		}
		_started = _last = now;
		_view = std::make_shared<const PreviewViewIdentity>();
		_maxWallLead = 0;
		_deadline = now.monotonicMilliseconds + kLeaseMilliseconds;
		_ticket = PreviewTicket{ query, ++_generation, {}, {},
			std::make_shared<const ReadTicketIdentity>() };
		_requestStarted = now.monotonicMilliseconds;
		_pending = true;
		return _ticket;
	}

	[[nodiscard]] std::optional<PreviewTicket> next(
			const PreviewQuery &current,
			PreviewClock now) {
		if (!check(current, now)
			|| _pending
			|| !_catalog
			|| _continuation.empty()) {
			return std::nullopt;
		}
		if (_windows == kMaxWindows
			|| _catalog->rows.size() == kMaxAccumulatedRows
			|| _generation == std::numeric_limits<std::uint64_t>::max()) {
			_continuation.clear();
			_capped = true;
			return std::nullopt;
		}
		_ticket = PreviewTicket{
			current, ++_generation, _handle, _continuation,
			std::make_shared<const ReadTicketIdentity>() };
		_requestStarted = now.monotonicMilliseconds;
		_pending = true;
		return _ticket;
	}

	[[nodiscard]] bool accept(
			const PreviewTicket &ticket,
			const PreviewQuery &current,
			CatalogWindow window,
			PreviewClock now) {
		if (!_pending || !_ticket || *_ticket != ticket) {
			return false;
		} else if (!check(current, now)) {
			return false;
		}
		if (!ValidCatalogWindow(window, current.scope, now.unixSeconds)
			|| (!ticket.handle.empty() && window.handle != ticket.handle)
			|| (_catalog
				&& window.catalog.rows.size()
				> kMaxAccumulatedRows - _catalog->rows.size())
			|| _windows == kMaxWindows
			|| (!window.continuation.empty()
				&& std::ranges::find(_seenContinuations, window.continuation)
					!= _seenContinuations.end())) {
			cancel();
			return false;
		}
		if (_catalog
			&& std::ranges::any_of(
				window.catalog.rows,
				[&](const Listing &row) {
			return std::ranges::any_of(
					_catalog->rows,
					[&](const Listing &previous) {
				return row.gift == previous.gift
					|| row.version == previous.version;
			});
		})) {
			cancel();
			return false;
		}
		for (auto i = window.catalog.rows.begin();
			i != window.catalog.rows.end(); ++i) {
			if (std::any_of(
				window.catalog.rows.begin(),
				i,
				[&](const Listing &row) {
				return row.version == i->version;
			})) {
				cancel();
				return false;
			}
		}
		if (!window.catalog.rows.empty()) {
			const auto seconds = PreviewSeconds(
				window.catalog,
				current.scope,
				now.unixSeconds);
			if (seconds <= 1) {
				cancel();
				return false;
			}
			_deadline = std::min(
				_deadline,
				now.monotonicMilliseconds
				+ (seconds - 1) * std::int64_t(1000));
		}
		_pending = false;
		_handle = std::move(window.handle);
		_continuation = std::move(window.continuation);
		_complete = window.complete;
		_capped = window.capped;
		if (!_catalog) {
			_catalog = Catalog{ current.scope, {} };
		}
		_catalog->rows.insert(
			_catalog->rows.end(),
			std::make_move_iterator(window.catalog.rows.begin()),
			std::make_move_iterator(window.catalog.rows.end()));
		++_windows;
		if (!_continuation.empty()) {
			_seenContinuations.push_back(_continuation);
			if (_windows == kMaxWindows
				|| _catalog->rows.size() == kMaxAccumulatedRows) {
				_continuation.clear();
				_capped = true;
			}
		}
		return true;
	}

	void fail(const PreviewTicket &ticket) {
		if (_pending && _ticket && *_ticket == ticket) {
			cancel();
		}
	}

	[[nodiscard]] const Catalog *visible(
			const PreviewQuery &current,
			PreviewClock now) {
		if (!check(current, now) || !_catalog) {
			return nullptr;
		} else if (std::ranges::any_of(
			_catalog->rows,
			[&](const Listing &row) {
			return !ValidListing(row, now.unixSeconds);
		})) {
			cancel();
			return nullptr;
		}
		return &*_catalog;
	}

	[[nodiscard]] bool pending(
			const PreviewQuery &current,
			PreviewClock now) {
		return check(current, now) && _pending;
	}

	[[nodiscard]] bool hasMore() const { return !_continuation.empty(); }
	[[nodiscard]] bool complete() const { return _complete; }
	[[nodiscard]] bool capped() const { return _capped; }
	[[nodiscard]] std::optional<ClosedPreviewView> takeClosedView() {
		return std::exchange(_closedView, std::nullopt);
	}

	[[nodiscard]] std::optional<PreviewSelection> selection(
			const PreviewQuery &current,
			const Listing &selected,
			PreviewClock now) {
		const auto catalog = visible(current, now);
		return (catalog
			&& std::ranges::find(catalog->rows, selected)
				!= catalog->rows.end())
			? std::optional(PreviewSelection{ _view, _handle })
			: std::nullopt;
	}

	[[nodiscard]] std::shared_ptr<const PreviewViewIdentity> selectionView(
			const PreviewQuery &current,
			const Listing &selected,
			PreviewClock now) {
		const auto value = selection(current, selected, now);
		return value ? value->view : nullptr;
	}

	[[nodiscard]] std::optional<Quote> review(
			const PreviewQuery &current,
			const Quote &quote,
			PreviewClock now) {
		return reviewLease(current, quote, now)
			? std::optional(quote) : std::nullopt;
	}

	[[nodiscard]] std::optional<QuoteReviewLease> reviewLease(
			const PreviewQuery &current,
			const Quote &quote,
			PreviewClock now) {
		const auto view = selectionView(current, quote.listing, now);
		if (!view
			|| !CanReview(
				quote,
				current.scope,
				quote.listing,
				now.unixSeconds)) {
			return std::nullopt;
		}
		const auto remaining
			= (quote.expiresAt - _started.unixSeconds - 1) * 1000
			- _maxWallLead;
		if (remaining <= 0) return std::nullopt;
		const auto deadline = std::min(
			_deadline,
			_started.monotonicMilliseconds
			+ std::min(remaining, kLeaseMilliseconds));
		return now.monotonicMilliseconds < deadline
			? std::optional(QuoteReviewLease{ view, deadline })
			: std::nullopt;
	}

	void cancel() {
		if (!_handle.empty()) {
			_closedView = ClosedPreviewView{
				_ticket->query.scope, std::move(_handle) };
		}
		_handle.clear();
		_continuation.clear();
		_seenContinuations.clear();
		_complete = _capped = false;
		_windows = 0;
		_pending = false;
		_ticket.reset();
		_catalog.reset();
		_view.reset();
		_maxWallLead = 0;
		_deadline = 0;
	}

private:
	static constexpr auto kMaxAccumulatedRows = 1000U;
	static constexpr auto kMaxWindows = 20U;
	static constexpr auto kRequestMilliseconds = std::int64_t(5000);
	static constexpr auto kLeaseMilliseconds
		= std::int64_t(kMaxQuoteSeconds) * 1000;

	[[nodiscard]] static bool validClock(PreviewClock value) {
		return value.unixSeconds >= 0
			&& value.unixSeconds <= kMaxTimestamp
			&& value.monotonicMilliseconds >= 0
			&& value.monotonicMilliseconds
				<= std::numeric_limits<std::int64_t>::max()
				- kLeaseMilliseconds;
	}

	[[nodiscard]] bool check(const PreviewQuery &current, PreviewClock now) {
		if (!_ticket
			|| current != _ticket->query
			|| !AllowedPreview(current)
			|| !validClock(now)
			|| now.unixSeconds < _last.unixSeconds
			|| now.monotonicMilliseconds < _last.monotonicMilliseconds
			|| now.monotonicMilliseconds >= _deadline
			|| (_pending
				&& now.monotonicMilliseconds - _requestStarted
				>= kRequestMilliseconds)
			|| (now.unixSeconds - _started.unixSeconds)
				< ((now.monotonicMilliseconds
					- _started.monotonicMilliseconds) / 1000)
				- 1) {
			cancel();
			return false;
		}
		_maxWallLead = std::max(
			_maxWallLead,
			(now.unixSeconds - _started.unixSeconds) * 1000
				- (now.monotonicMilliseconds
					- _started.monotonicMilliseconds));
		_last = now;
		return true;
	}

	std::uint64_t _generation = 0;
	std::optional<PreviewTicket> _ticket;
	std::optional<Catalog> _catalog;
	std::shared_ptr<const PreviewViewIdentity> _view;
	PreviewClock _started;
	PreviewClock _last;
	std::int64_t _maxWallLead = 0;
	std::int64_t _deadline = 0;
	std::int64_t _requestStarted = 0;
	std::string _handle;
	std::optional<ClosedPreviewView> _closedView;
	std::string _continuation;
	std::vector<std::string> _seenContinuations;
	unsigned _windows = 0;
	bool _complete = false;
	bool _capped = false;
	bool _pending = false;
};

[[nodiscard]] inline bool ShouldOpenPreview(
		bool nativeAvailable,
		PreviewCoordinator *preview,
		const PreviewQuery &current,
		PreviewClock now) {
	if (nativeAvailable) {
		return true;
	}
	const auto catalog = preview ? preview->visible(current, now) : nullptr;
	return catalog
		&& (!catalog->rows.empty()
		|| preview->hasMore()
		|| preview->capped());
}

enum class OpeningPhase { Pending, Available, Empty, Failed, Disabled };
enum class OpeningAction { Wait, Native, Provider, Nothing };

[[nodiscard]] inline OpeningAction DecideOpening(
		OpeningPhase native,
		OpeningPhase provider) {
	if (native == OpeningPhase::Available) return OpeningAction::Native;
	if (provider == OpeningPhase::Available) return OpeningAction::Provider;
	if (native == OpeningPhase::Pending || provider == OpeningPhase::Pending)
		return OpeningAction::Wait;
	return OpeningAction::Nothing;
}

class OpeningCompletion final {
public:
	[[nodiscard]] OpeningAction updateNative(OpeningPhase phase) {
		if (_finished || _native != OpeningPhase::Pending)
			return OpeningAction::Wait;
		_native = phase;
		return DecideOpening(_native, _provider);
	}
	[[nodiscard]] OpeningAction updateProvider(OpeningPhase phase) {
		if (_finished || _provider != OpeningPhase::Pending)
			return OpeningAction::Wait;
		_provider = phase;
		return DecideOpening(_native, _provider);
	}
	[[nodiscard]] bool finish() { return !std::exchange(_finished, true); }
	[[nodiscard]] bool finished() const { return _finished; }
private:
	OpeningPhase _native = OpeningPhase::Pending;
	OpeningPhase _provider = OpeningPhase::Pending;
	bool _finished = false;
};

enum class OrderPresentationPurpose { StatusOnly, QuoteReview,
	RecordedTerms };

struct OrderPresentation {
	std::string order;
	std::string gift;
	std::string recipient;
	std::string price;
	std::string fee;
	std::string total;
	std::int64_t deadline = 0;
	std::optional<Status> status;
	OrderPresentationPurpose purpose = OrderPresentationPurpose::StatusOnly;
	bool statusUnavailable = false;
	bool reconciliationRequired = false;
	bool statusRefreshing = false;
	[[nodiscard]] bool statusOnly() const {
		return purpose == OrderPresentationPurpose::StatusOnly;
	}
};

[[nodiscard]] inline std::string DisplayNanoAmount(std::int64_t amount) {
	if (amount < 0 || amount > kMaxAmount) {
		return {};
	}
	const auto integer = std::to_string(amount / 1'000'000'000);
	const auto fraction = std::to_string(amount % 1'000'000'000);
	return integer + '.' + std::string(9 - fraction.size(), '0') + fraction;
}

[[nodiscard]] inline std::string DisplayIdentity(std::string token) {
	if (!ValidToken(token)) return {};
	for (auto index = std::ptrdiff_t(token.size()) - 24;
		index > 0; index -= 24) {
		token.insert(std::size_t(index), "\n");
	}
	return token;
}

[[nodiscard]] inline bool TerminalStatus(Status status) {
	return status == Status::Delivered
		|| status == Status::Refunded
		|| status == Status::Cancelled;
}

struct RecoveryQuery {
	Scope scope;
	std::uintptr_t session = 0;
	bool enabled = false;
	bool unlocked = false;
	bool operator==(const RecoveryQuery &) const = default;
};

[[nodiscard]] inline bool AllowedRecovery(const RecoveryQuery &query) {
	return query.enabled
		&& query.unlocked
		&& query.session
		&& ValidScope(query.scope);
}

[[nodiscard]] inline bool ValidRecoveryItem(const RecoveryItem &item) {
	return ValidToken(item.order)
		&& (item.status == Status::Intent
			|| item.status == Status::Uncertain
			|| item.status == Status::Paid)
		&& item.revision == std::uint64_t(StatusRevision(item.status, false));
}

struct RecoveryScanIdentity final {};

struct RecoverySelection {
	RecoveryQuery query;
	RecoveryItem item;
	std::shared_ptr<const RecoveryScanIdentity> scan;
	[[nodiscard]] StatusReadRequest readRequest() const {
		return { item.order };
	}
};

class RecoveryCoordinator;

[[nodiscard]] inline bool CompatibleRecoveryStatus(
		Status observed,
		Status current) {
	if (!ValidStatus(current)) return false;
	if (observed == Status::Intent) return true;
	if (observed == Status::Uncertain) {
		return current == Status::Uncertain
			|| current == Status::Paid
			|| current == Status::Delivered
			|| current == Status::Refunded;
	}
	return observed == Status::Paid
		&& (current == Status::Paid
		|| current == Status::Delivered
		|| current == Status::Refunded);
}

struct StatusTicket {
	PreviewQuery query;
	std::string order;
	std::uint64_t generation = 0;
	std::shared_ptr<const ReadTicketIdentity> identity;
	bool operator==(const StatusTicket &) const = default;
	[[nodiscard]] StatusReadRequest readRequest() const { return { order }; }
};

struct QuoteTicket {
	PreviewQuery query;
	Listing selected;
	std::shared_ptr<const PreviewViewIdentity> view;
	std::string handle;
	std::uint64_t generation = 0;
	std::shared_ptr<const ReadTicketIdentity> identity;
	bool operator==(const QuoteTicket &) const = default;
	[[nodiscard]] QuoteReadRequest readRequest() const {
		return { handle, selected.gift, selected.version };
	}
};

enum class StatusAcceptance { Ignored, Accepted, ReconciliationRequired };

class OrderPresenter final {
public:
	OrderPresenter() = default;
	OrderPresenter(const OrderPresenter &) = delete;
	OrderPresenter &operator=(const OrderPresenter &) = delete;
	OrderPresenter(OrderPresenter &&) = delete;
	OrderPresenter &operator=(OrderPresenter &&) = delete;

	[[nodiscard]] std::optional<QuoteTicket> beginQuote(
			PreviewCoordinator &preview,
			const PreviewQuery &current,
			const Listing &selected,
			PreviewClock now) {
		if (_query
			&& *_query == current
			&& (_status
				|| _ticket
				|| _statusUnavailable
				|| _reconciliationRequired)) {
			return std::nullopt;
		}
		clear();
		if (_generation == std::numeric_limits<std::uint64_t>::max())
			return std::nullopt;
		const auto selection = preview.selection(current, selected, now);
		if (!selection) return std::nullopt;
		_query = current;
		_quoteStarted = _quoteLast = now;
		_quoteTicket = QuoteTicket{
			current, selected, selection->view, selection->handle,
			++_generation, std::make_shared<const ReadTicketIdentity>() };
		return _quoteTicket;
	}

	[[nodiscard]] bool acceptQuote(
			PreviewCoordinator &preview,
			const QuoteTicket &ticket,
			const PreviewQuery &current,
			const Quote &quote,
			PreviewClock now) {
		if (!_quoteTicket || *_quoteTicket != ticket || !checkQuoteLease(now))
			return false;
		_quoteTicket.reset();
		if (!sameQuery(current) || quote.listing != ticket.selected) {
			clear();
			return false;
		}
		const auto accepted = preview.reviewLease(current, quote, now);
		if (!accepted || accepted->view != ticket.view) {
			clear();
			return false;
		}
		_quote = quote;
		_reviewLease = *accepted;
		_order = quote.order;
		return true;
	}

	void cancelQuote(const QuoteTicket &ticket) {
		if (_quoteTicket && *_quoteTicket == ticket) clear();
	}

	[[nodiscard]] bool review(
			PreviewCoordinator &preview,
			const PreviewQuery &current,
			const Quote &quote,
			PreviewClock now) {
		if (!sameQuery(current)
			|| _status
			|| _ticket
			|| _quoteTicket
			|| _statusUnavailable
			|| _reconciliationRequired
			|| !_quote
			|| *_quote != quote) return false;
		if (refreshReview(preview, current, now)) return true;
		clear();
		return false;
	}

	[[nodiscard]] bool restore(
			const PreviewQuery &current,
			const Quote &quote,
			const Progress &progress,
			PreviewClock now,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!AllowedPreview(current)
			|| quote.expiresAt <= 0
			|| !CanReview(
				quote,
				current.scope,
				quote.listing,
				quote.expiresAt - 1)
			|| !ValidProgress(progress)) {
			return false;
		}
		const auto ticket = beginStatus(
			current,
			quote.order,
			now,
			recoveryCurrent);
		return ticket
			&& acceptStatus(
				*ticket,
				current,
				{
					current.scope, quote.order, progress.status, false,
					quote, progress,
					std::uint64_t(StatusRevision(progress.status, false)),
				},
				now,
				recoveryCurrent) == StatusAcceptance::Accepted;
	}

	[[nodiscard]] std::optional<StatusTicket> beginRecoveredStatus(
			const PreviewQuery &current,
			const RecoveryQuery &recoveryCurrent,
			RecoveryCoordinator &coordinator,
			const RecoverySelection &selection,
			PreviewClock now);

	[[nodiscard]] std::optional<StatusTicket> beginStatus(
			const PreviewQuery &current,
			std::string order,
			PreviewClock now,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!AllowedPreview(current)
			|| !ValidToken(order)
			|| !matchesRecovery(current, recoveryCurrent)
			|| _generation == std::numeric_limits<std::uint64_t>::max()) {
			clear();
			return std::nullopt;
		}
		if (!_query || *_query != current || _order != order) {
			clear();
			_query = current;
			_order = order;
		}
		_recoveryContext = recoveryCurrent;
		if (!validStatusClock(now)) {
			_ticket.reset();
			_statusUnavailable = true;
			return std::nullopt;
		}
		if (!checkStatusLease(now)) return std::nullopt;
		_statusStarted = _statusLast = now;
		_ticket = StatusTicket{ current, std::move(order), ++_generation,
			std::make_shared<const ReadTicketIdentity>() };
		return _ticket;
	}

	[[nodiscard]] StatusAcceptance acceptStatus(
			const StatusTicket &ticket,
			const PreviewQuery &current,
			const OrderStatusSnapshot &snapshot,
			PreviewClock now,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!_ticket || *_ticket != ticket) return StatusAcceptance::Ignored;
		if (!sameQuery(current, recoveryCurrent) || !checkStatusLease(now))
			return StatusAcceptance::Ignored;
		_ticket.reset();
		const auto reconcile = [&] {
			_reconciliationRequired = true;
			return StatusAcceptance::ReconciliationRequired;
		};
		if (snapshot.scope != current.scope
			|| snapshot.order != _order
			|| !ValidStatus(snapshot.status)
			|| StatusRevision(snapshot.status, snapshot.compacted) < 0
			|| snapshot.revision != std::uint64_t(StatusRevision(
				snapshot.status,
				snapshot.compacted))) {
			return reconcile();
		}
		if (snapshot.compacted) {
			if (!TerminalStatus(snapshot.status)
				|| snapshot.quote
				|| snapshot.progress) return reconcile();
		} else if (!snapshot.quote
			|| !snapshot.progress
			|| snapshot.quote->order != _order
			|| snapshot.quote->expiresAt <= 0
			|| !CanReview(
				*snapshot.quote,
				current.scope,
				snapshot.quote->listing,
				snapshot.quote->expiresAt - 1)
			|| !ValidProgress(*snapshot.progress)
			|| snapshot.progress->status != snapshot.status
			|| (_quote && *_quote != *snapshot.quote)) {
			return reconcile();
		}
		if (_recoveryFloor) {
			if (snapshot.revision < _recoveryFloor->revision) {
				_statusUnavailable = true;
				return StatusAcceptance::Ignored;
			}
			if (!CompatibleRecoveryStatus(
				_recoveryFloor->status,
				snapshot.status)) {
				_statusUnavailable = true;
				return reconcile();
			}
		}
		if (_revision && snapshot.revision < *_revision) {
			_statusUnavailable = true;
			return StatusAcceptance::Ignored;
		}
		if (_status) {
			if (TerminalStatus(*_status) && *_status != snapshot.status)
				return reconcile();
			if (_statusOnly && !snapshot.compacted) return reconcile();
			if (snapshot.revision == *_revision) {
				if (_status == snapshot.status
					&& _statusOnly == snapshot.compacted
					&& _quote == snapshot.quote
					&& _progress == snapshot.progress) {
					_statusUnavailable = false;
					return StatusAcceptance::Ignored;
				}
				return reconcile();
			}
			if (snapshot.compacted) {
				const auto sameTerminal = TerminalStatus(*_status)
					&& snapshot.status == *_status;
				const auto recoveredForward = _recoveryFloor
					&& !TerminalStatus(*_status)
					&& CompatibleRecoveryStatus(*_status, snapshot.status);
				if (!sameTerminal && !recoveredForward) return reconcile();
			} else if (_progress && snapshot.progress) {
				if ((!_progress->operation.empty()
					&& _progress->operation != snapshot.progress->operation)
					|| (!_progress->payment.empty()
						&& _progress->payment != snapshot.progress->payment)
					|| (snapshot.status == Status::Cancelled
						&& *_status != Status::Intent)) return reconcile();
			}
		}
		_revision = snapshot.revision;
		_status = snapshot.status;
		_statusOnly = snapshot.compacted;
		_statusUnavailable = false;
		_quote = snapshot.quote;
		_progress = snapshot.progress;
		_reviewLease.reset();
		return StatusAcceptance::Accepted;
	}

	void failStatus(const StatusTicket &ticket,
			const PreviewQuery &current, PreviewClock now,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!_ticket || *_ticket != ticket) return;
		if (!sameQuery(current, recoveryCurrent) || !checkStatusLease(now))
			return;
		_ticket.reset();
		_statusUnavailable = true;
	}

	[[nodiscard]] bool observe(
			const PreviewQuery &current,
			const Observation &observation,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!sameQuery(current, recoveryCurrent)
			|| !_progress
			|| !_quote
			|| _statusUnavailable
			|| _reconciliationRequired) {
			return false;
		}
		const auto updated = Advance(*_quote, *_progress, observation);
		if (!updated) {
			return false;
		}
		_progress = *updated;
		_status = updated->status;
		_revision = StatusRevision(updated->status, false);
		return true;
	}

	[[nodiscard]] std::optional<OrderPresentation> visible(
			PreviewCoordinator &preview,
			const PreviewQuery &current,
			PreviewClock now,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!sameQuery(current, recoveryCurrent)) {
			return std::nullopt;
		}
		static_cast<void>(checkStatusLease(now));
		if (_quoteTicket) {
			if (checkQuoteLease(now)
				&& preview.selectionView(current, _quoteTicket->selected, now)
					!= _quoteTicket->view) clear();
			return std::nullopt;
		} else if (_recoveryFloor
			&& _status
			&& _revision
			&& (*_revision < _recoveryFloor->revision
				|| !CompatibleRecoveryStatus(
					_recoveryFloor->status,
					*_status))) {
			return OrderPresentation{ _order, {}, {}, {}, {}, {}, 0, {},
				OrderPresentationPurpose::StatusOnly, true,
				_reconciliationRequired, _ticket.has_value() };
		} else if (_statusOnly
			|| (!_status
			&& (_ticket || _statusUnavailable || _reconciliationRequired))) {
			return OrderPresentation{ _order, {}, {}, {}, {}, {}, 0, _status,
				OrderPresentationPurpose::StatusOnly, _statusUnavailable,
				_reconciliationRequired, _ticket.has_value() };
		} else if (!_quote) {
			return std::nullopt;
		} else if (!_progress && !refreshReview(preview, current, now)) {
			clear();
			return std::nullopt;
		}
		return OrderPresentation{
			.order = _order,
			.gift = _quote->listing.gift,
			.recipient = std::to_string(_quote->scope.account),
			.price = DisplayNanoAmount(_quote->listing.price),
			.fee = DisplayNanoAmount(_quote->fee),
			.total = DisplayNanoAmount(_quote->total),
			.deadline = _quote->expiresAt,
			.status = _progress
				? std::optional(_progress->status) : std::nullopt,
			.purpose = _progress ? OrderPresentationPurpose::RecordedTerms
				: OrderPresentationPurpose::QuoteReview,
			.statusUnavailable = _statusUnavailable,
			.reconciliationRequired = _reconciliationRequired,
			.statusRefreshing = _ticket.has_value(),
		};
	}

	void clear() {
		_query.reset();
		_quote.reset();
		_reviewLease.reset();
		_progress.reset();
		_order.clear();
		_ticket.reset();
		_quoteTicket.reset();
		_status.reset();
		_revision.reset();
		_recoveryFloor.reset();
		_recoveryContext.reset();
		_statusOnly = false;
		_statusUnavailable = false;
		_reconciliationRequired = false;
	}

private:
	[[nodiscard]] bool matchesRecovery(const PreviewQuery &current,
			const std::optional<RecoveryQuery> &recoveryCurrent) const {
		return (!_recoveryContext || recoveryCurrent == _recoveryContext)
			&& (!recoveryCurrent
				|| (AllowedRecovery(*recoveryCurrent)
				&& current.scope == recoveryCurrent->scope
				&& current.session == recoveryCurrent->session));
	}

	static constexpr auto kReadRequestMilliseconds = std::int64_t(5000);

	[[nodiscard]] static bool validStatusClock(PreviewClock now) {
		return now.unixSeconds >= 0
			&& now.unixSeconds <= kMaxTimestamp
			&& now.monotonicMilliseconds >= 0;
	}

	[[nodiscard]] bool checkQuoteLease(PreviewClock now) {
		if (!_quoteTicket) return false;
		if (!validStatusClock(now)
			|| now.unixSeconds < _quoteLast.unixSeconds
			|| now.monotonicMilliseconds < _quoteLast.monotonicMilliseconds
			|| now.monotonicMilliseconds - _quoteStarted.monotonicMilliseconds
				>= kReadRequestMilliseconds) {
			clear();
			return false;
		}
		_quoteLast = now;
		return true;
	}

	[[nodiscard]] bool checkStatusLease(PreviewClock now) {
		if (!_ticket) return true;
		if (!validStatusClock(now)
			|| now.unixSeconds < _statusLast.unixSeconds
			|| now.monotonicMilliseconds < _statusLast.monotonicMilliseconds
			|| now.monotonicMilliseconds
				- _statusStarted.monotonicMilliseconds
				>= kReadRequestMilliseconds) {
			_ticket.reset();
			_statusUnavailable = true;
			return false;
		}
		_statusLast = now;
		return true;
	}

	[[nodiscard]] bool refreshReview(PreviewCoordinator &preview,
			const PreviewQuery &current, PreviewClock now) {
		if (!_reviewLease || !_quote) return false;
		const auto next = preview.reviewLease(current, *_quote, now);
		if (!next || next->view != _reviewLease->view) return false;
		_reviewLease->deadline = std::min(
			_reviewLease->deadline,
			next->deadline);
		return now.monotonicMilliseconds < _reviewLease->deadline;
	}

	[[nodiscard]] bool sameQuery(const PreviewQuery &current,
			std::optional<RecoveryQuery> recoveryCurrent = std::nullopt) {
		if (!_query
			|| *_query != current
			|| !AllowedPreview(current)
			|| !matchesRecovery(current, recoveryCurrent)) {
			clear();
			return false;
		}
		return true;
	}

	std::optional<PreviewQuery> _query;
	std::optional<Quote> _quote;
	std::optional<QuoteReviewLease> _reviewLease;
	std::optional<Progress> _progress;
	std::string _order;
	std::optional<StatusTicket> _ticket;
	std::optional<QuoteTicket> _quoteTicket;
	std::optional<Status> _status;
	std::optional<std::uint64_t> _revision;
	std::optional<RecoveryItem> _recoveryFloor;
	std::optional<RecoveryQuery> _recoveryContext;
	PreviewClock _quoteStarted;
	PreviewClock _quoteLast;
	PreviewClock _statusStarted;
	PreviewClock _statusLast;
	std::uint64_t _generation = 0;
	bool _statusOnly = false;
	bool _statusUnavailable = false;
	bool _reconciliationRequired = false;
};

} // namespace Data::ExternalGiftMarket
