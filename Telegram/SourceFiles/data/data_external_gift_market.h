/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Data::ExternalGiftMarket {

constexpr auto kMaxRows = 100U;
constexpr auto kMaxQuoteSeconds = 120;
constexpr auto kMaxAmount = std::int64_t(1'000'000'000'000'000);
constexpr auto kMaxTimestamp = std::int64_t(9'007'199'254'740'991);

struct Scope {
	std::uint64_t account = 0;
	std::uint64_t collection = 0;
	bool operator==(const Scope &) const = default;
};

struct Listing {
	std::string gift;
	std::string version;
	std::int64_t price = 0;
	std::int64_t expiresAt = 0;
	bool operator==(const Listing &) const = default;
};

struct Catalog {
	Scope scope;
	std::vector<Listing> rows;
};

struct CatalogWindow {
	Catalog catalog;
	std::string handle;
	std::string continuation;
	bool complete = false;
	bool capped = false;
};

struct CatalogReadRequest {
	std::string handle;
	std::string continuation;
};

struct QuoteReadRequest {
	std::string handle;
	std::string gift;
	std::string version;
};

struct StatusReadRequest {
	std::string order;
};

struct RecoveryReadRequest {
	std::string continuation;
};

struct Quote {
	Scope scope;
	Listing listing;
	std::string order;
	std::int64_t fee = 0;
	std::int64_t total = 0;
	std::int64_t expiresAt = 0;
	bool operator==(const Quote &) const = default;
};

enum class Status { Intent, Uncertain, Paid, Delivered, Refunded, Cancelled };
enum class EvidenceKind { Submission, Cancel, Payment, Delivery, Refund };

struct RecoveryItem {
	std::string order;
	Status status = Status::Intent;
	std::uint64_t revision = 0;
};

struct RecoveryPage {
	Scope scope;
	std::vector<RecoveryItem> items;
	std::string continuation;
	bool complete = false;
};

[[nodiscard]] inline bool ValidStatus(Status status) {
	return status == Status::Intent
		|| status == Status::Uncertain
		|| status == Status::Paid
		|| status == Status::Delivered
		|| status == Status::Refunded
		|| status == Status::Cancelled;
}

struct Progress {
	Status status = Status::Intent;
	std::string operation;
	std::string payment;
	bool operator==(const Progress &) const = default;
};

struct OrderStatusSnapshot {
	Scope scope;
	std::string order;
	Status status = Status::Intent;
	bool compacted = false;
	std::optional<Quote> quote;
	std::optional<Progress> progress;
	std::uint64_t revision = 0;
};

struct Observation {
	Quote quote;
	EvidenceKind kind = EvidenceKind::Submission;
	std::string event;
	std::string ref;
	std::optional<std::int64_t> amount;
	std::string currency;
	std::uint64_t recipient = 0;
	std::string gift;
	std::string ownership;
};

[[nodiscard]] inline bool ValidToken(std::string_view value) {
	return !value.empty()
		&& value.size() <= 128
		&& std::ranges::all_of(value, [](char ch) {
			return (ch >= 'a' && ch <= 'z')
				|| (ch >= 'A' && ch <= 'Z')
				|| (ch >= '0' && ch <= '9')
				|| ch == '-'
				|| ch == '_';
		});
}

[[nodiscard]] inline bool EventToken(
		std::string_view value,
		std::string_view prefix) {
	return ValidToken(value)
		&& value.starts_with(prefix)
		&& value.size() > prefix.size();
}

[[nodiscard]] inline bool ValidScope(Scope scope) {
	return scope.account != 0 && scope.collection != 0;
}

[[nodiscard]] inline bool Fresh(std::int64_t expiresAt, std::int64_t now) {
	return now >= 0
		&& expiresAt <= kMaxTimestamp
		&& expiresAt > now
		&& expiresAt - now <= kMaxQuoteSeconds;
}

[[nodiscard]] inline bool ValidListing(const Listing &row, std::int64_t now) {
	return ValidToken(row.gift)
		&& ValidToken(row.version)
		&& row.price > 0
		&& row.price <= kMaxAmount
		&& Fresh(row.expiresAt, now);
}

[[nodiscard]] inline bool ValidCatalog(
		const Catalog &catalog,
		Scope scope,
		std::int64_t now) {
	if (now < 0
		|| now > kMaxTimestamp
		|| !ValidScope(scope)
		|| catalog.scope != scope
		|| catalog.rows.size() > kMaxRows) {
		return false;
	}
	for (auto i = catalog.rows.begin(); i != catalog.rows.end(); ++i) {
		if (!ValidListing(*i, now)
			|| std::any_of(
				catalog.rows.begin(),
				i,
				[&](const Listing &other) {
					return other.gift == i->gift;
				})) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] inline bool ValidCatalogWindow(
		const CatalogWindow &window,
		Scope scope,
		std::int64_t now) {
	if (!ValidCatalog(window.catalog, scope, now)
		|| !ValidToken(window.handle)
		|| (window.complete && window.capped)
		|| ((window.complete || window.capped)
			? !window.continuation.empty()
			: !ValidToken(window.continuation))) {
		return false;
	}
	const auto &rows = window.catalog.rows;
	for (auto i = rows.begin(); i != rows.end(); ++i) {
		if (std::any_of(
			rows.begin(),
			i,
			[&](const Listing &other) {
				return other.version == i->version;
			})) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] inline int PreviewSeconds(
		const Catalog &catalog,
		Scope scope,
		std::int64_t now) {
	if (catalog.rows.empty() || !ValidCatalog(catalog, scope, now)) {
		return 0;
	}
	const auto soonest = std::ranges::min_element(
		catalog.rows,
		{},
		&Listing::expiresAt);
	return int(soonest->expiresAt - now);
}

[[nodiscard]] inline bool CanReview(
		const Quote &quote,
		Scope scope,
		const Listing &selected,
		std::int64_t now) {
	return ValidScope(scope)
		&& quote.scope == scope
		&& quote.listing == selected
		&& ValidListing(selected, now)
		&& ValidToken(quote.order)
		&& Fresh(quote.expiresAt, now)
		&& quote.expiresAt <= selected.expiresAt
		&& quote.fee >= 0
		&& quote.fee <= kMaxAmount - selected.price
		&& quote.total == selected.price + quote.fee;
}

[[nodiscard]] inline bool CanCommit(
		const Quote &reviewed,
		const Quote &current,
		Scope scope,
		std::int64_t now) {
	return reviewed == current
		&& CanReview(current, scope, reviewed.listing, now);
}

[[nodiscard]] inline bool ValidProgress(const Progress &progress) {
	const auto status = progress.status;
	if (status == Status::Intent || status == Status::Cancelled) {
		return progress.operation.empty() && progress.payment.empty();
	} else if (status == Status::Uncertain) {
		return EventToken(progress.operation, "local-")
			&& progress.payment.empty();
	} else if (status == Status::Paid
		|| status == Status::Delivered
		|| status == Status::Refunded) {
		return EventToken(progress.operation, "local-")
			&& EventToken(progress.payment, "payment-")
			&& progress.operation != progress.payment;
	}
	return false;
}

[[nodiscard]] inline int StatusRevision(Status status, bool compacted) {
	if (compacted
		&& status != Status::Cancelled
		&& status != Status::Delivered
		&& status != Status::Refunded) {
		return -1;
	}
	const auto revision = (status == Status::Intent) ? 0
		: (status == Status::Uncertain || status == Status::Cancelled) ? 1
		: (status == Status::Paid) ? 2
		: (status == Status::Delivered || status == Status::Refunded)
		? 3 : -1;
	return revision < 0 ? -1 : revision + (compacted ? 1 : 0);
}

[[nodiscard]] inline bool ValidObservation(
		const Quote &reviewed,
		const Observation &observation) {
	if (reviewed.expiresAt <= 0
		|| !CanReview(
			reviewed,
			reviewed.scope,
			reviewed.listing,
			reviewed.expiresAt - 1)
		|| observation.quote != reviewed
		|| !ValidToken(observation.event)
		|| observation.recipient != reviewed.scope.account
		|| observation.gift != reviewed.listing.gift) {
		return false;
	}
	const auto kind = observation.kind;
	if (kind == EvidenceKind::Submission || kind == EvidenceKind::Cancel) {
		return EventToken(observation.event, "local-")
			&& observation.ref.empty()
			&& !observation.amount
			&& observation.currency.empty()
			&& observation.ownership.empty();
	} else if (kind == EvidenceKind::Payment
		|| kind == EvidenceKind::Refund) {
		return EventToken(
			observation.event,
			kind == EvidenceKind::Payment ? "payment-" : "refund-")
			&& EventToken(
				observation.ref,
				kind == EvidenceKind::Payment ? "local-" : "payment-")
			&& observation.event != observation.ref
			&& observation.amount == reviewed.total
			&& observation.currency == "TON"
			&& observation.ownership.empty();
	} else if (kind == EvidenceKind::Delivery) {
		return EventToken(observation.event, "telegram-")
			&& EventToken(observation.ref, "payment-")
			&& observation.event != observation.ref
			&& !observation.amount
			&& observation.currency.empty()
			&& observation.ownership == "native";
	}
	return false;
}

[[nodiscard]] inline std::optional<Progress> Advance(
		const Quote &reviewed,
		const Progress &current,
		const Observation &observation) {
	if (!ValidProgress(current)
		|| !ValidObservation(reviewed, observation)
		|| observation.event == current.operation
		|| observation.event == current.payment) {
		return std::nullopt;
	}
	const auto kind = observation.kind;
	if (current.status == Status::Intent) {
		if (kind == EvidenceKind::Submission) {
			return Progress{ Status::Uncertain, observation.event, {} };
		} else if (kind == EvidenceKind::Cancel) {
			return Progress{ Status::Cancelled, {}, {} };
		}
	} else if (current.status == Status::Uncertain
		&& kind == EvidenceKind::Payment
		&& observation.ref == current.operation) {
		return Progress{ Status::Paid, current.operation, observation.event };
	} else if (current.status == Status::Paid
		&& observation.ref == current.payment) {
		if (kind == EvidenceKind::Delivery || kind == EvidenceKind::Refund) {
			return Progress{
				(kind == EvidenceKind::Delivery)
					? Status::Delivered : Status::Refunded,
				current.operation,
				current.payment,
			};
		}
	}
	return std::nullopt;
}

} // namespace Data::ExternalGiftMarket
