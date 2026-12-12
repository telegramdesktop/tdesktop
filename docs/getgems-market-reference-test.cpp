#include "../Telegram/SourceFiles/data/data_external_gift_market.h"
#include <cassert>
#include <iostream>

using namespace Data::ExternalGiftMarket;

int main() {
	constexpr auto now = 1000;
	const auto scope = Scope{ 123, 456 };
	const auto row
		= Listing{ "SyntheticGift-1", "opaque-v1", 1000000001, 1100 };
	const auto quote = Quote{ scope, row, "order-1", 23, 1000000024, 1050 };
	assert(ValidCatalog({ scope, { row } }, scope, now));
	assert(!ValidCatalog({ scope, { row, row } }, scope, now));
	assert(
		!ValidCatalog({ scope, std::vector<Listing>(101, row) }, scope, now));
	assert(!ValidCatalog({ scope, { row } }, { 124, 456 }, now));
	assert(!ValidCatalog({ scope, { row } }, { 123, 457 }, now));
	assert(!ValidCatalog({ { 0, 456 }, {} }, { 0, 456 }, now));
	assert(!ValidCatalog({ scope, {} }, scope, -1));
	assert(!ValidCatalog({ scope, {} }, scope, kMaxTimestamp + 1));
	assert(PreviewSeconds({ scope, {} }, scope, now) == 0);
	auto earlier = row;
	earlier.gift = "SyntheticGift-2";
	earlier.expiresAt = 1020;
	assert(PreviewSeconds({ scope, { row, earlier } }, scope, now) == 20);
	assert(PreviewSeconds({ scope, { row, earlier } }, scope, 1020) == 0);
	for (const auto name :
		 { "", "<script>", "https://host/", "a\n", "a b" }) {
		auto bad = row;
		bad.gift = name;
		assert(!ValidListing(bad, now));
	}
	for (const auto price :
		 { std::int64_t(0), std::int64_t(-1), kMaxAmount + 1 }) {
		auto bad = row;
		bad.price = price;
		assert(!ValidListing(bad, now));
	}
	assert(!ValidListing(row, 1100));
	assert(!ValidListing(row, 979));
	assert(!ValidListing(row, -1));
	assert(CanReview(quote, scope, row, now));
	assert(CanCommit(quote, quote, scope, now));
	assert(!CanCommit(quote, quote, scope, 1050));
	assert(!CanReview(quote, scope, row, 1050));
	auto changed = quote;
	changed.listing.version = "other";
	assert(!CanReview(changed, scope, row, now));
	changed = quote;
	changed.fee = kMaxAmount;
	assert(!CanReview(changed, scope, row, now));
	changed = quote;
	++changed.fee;
	++changed.total;
	assert(CanReview(changed, scope, row, now));
	assert(!CanCommit(quote, changed, scope, now));
	changed = quote;
	++changed.total;
	assert(!CanReview(changed, scope, row, now));
	changed = quote;
	changed.expiresAt = 1101;
	assert(!CanReview(changed, scope, row, now));
	const auto submission = Observation{ quote,      EvidenceKind::Submission,
										 "local-op", {},
										 {},         {},
										 123,        row.gift,
										 {} };
	const auto cancelled = Observation{ quote,
										EvidenceKind::Cancel,
										"local-cancel",
										{},
										{},
										{},
										123,
										row.gift,
										{} };
	const auto paid = Observation{ quote,
								   EvidenceKind::Payment,
								   "payment-pay",
								   "local-op",
								   quote.total,
								   "TON",
								   123,
								   row.gift,
								   {} };
	const auto delivered = Observation{ quote,
										EvidenceKind::Delivery,
										"telegram-credit",
										"payment-pay",
										{},
										{},
										123,
										row.gift,
										"native" };
	const auto refunded = Observation{ quote,
									   EvidenceKind::Refund,
									   "refund-credit",
									   "payment-pay",
									   quote.total,
									   "TON",
									   123,
									   row.gift,
									   {} };
	const auto intent = Progress();
	const auto uncertain = Advance(quote, intent, submission);
	assert(uncertain
		&& uncertain->status == Status::Uncertain
		   && uncertain->operation == "local-op");
	assert(!Advance(quote, *uncertain, cancelled));
	const auto payment = Advance(quote, *uncertain, paid);
	assert(payment
		&& payment->status == Status::Paid
		   && payment->payment == "payment-pay");
	assert(!Advance(quote, intent, delivered));
	assert(!Advance(quote, *uncertain, delivered));
	assert(Advance(quote, *payment, delivered)->status == Status::Delivered);
	assert(Advance(quote, *payment, refunded)->status == Status::Refunded);
	assert(Advance(quote, intent, cancelled)->status == Status::Cancelled);
	assert(!Advance(quote, *Advance(quote, *payment, delivered), refunded));
	assert(!Advance(quote, *Advance(quote, *payment, refunded), delivered));
	assert(!Advance(quote, *Advance(quote, intent, cancelled), submission));
	assert(!Advance(quote, *payment, paid));
	auto bad = delivered;
	bad.ownership = "hosted";
	assert(!Advance(quote, *payment, bad));
	bad = delivered;
	bad.recipient = 124;
	assert(!Advance(quote, *payment, bad));
	bad = delivered;
	bad.ref = "other-pay";
	assert(!Advance(quote, *payment, bad));
	bad = paid;
	bad.amount = 1;
	assert(!Advance(quote, *uncertain, bad));
	bad = delivered;
	bad.quote.scope.account = 124;
	assert(!Advance(quote, *payment, bad));
	bad = delivered;
	bad.quote.order = "order-2";
	assert(!Advance(quote, *payment, bad));
	assert(!Advance(quote, { Status(99), {}, {} }, submission));
	changed = quote;
	changed.total = 1;
	bad = delivered;
	bad.quote = changed;
	assert(!Advance(changed, *payment, bad));
	const auto maxScope = Scope{ UINT64_MAX, UINT64_MAX };
	const auto maxRow = Listing{ std::string(128, 'A'), std::string(128, 'B'),
								 kMaxAmount, kMaxTimestamp };
	const auto maxQuote = Quote{ maxScope, maxRow,     std::string(128, 'Z'),
								 0,        kMaxAmount, kMaxTimestamp };
	assert(CanReview(maxQuote, maxScope, maxRow, kMaxTimestamp - 120));
	std::cout << "Getgems client component checks passed\n";
}
