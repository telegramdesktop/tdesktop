#pragma once

#include "data/data_external_gift_market_json.h"
#include "data/data_external_gift_market_preview.h"
#include "data/data_external_gift_market_recovery.h"

#include <cassert>
#include <fstream>

inline void CheckGatewayTranscript(const char *path) {
	using namespace Data::ExternalGiftMarket;
	std::ifstream input(path);
	assert(input);
	std::vector<QByteArray> lines;
	std::string line;
	while (std::getline(input, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		lines.emplace_back(line.data(), qsizetype(line.size()));
	}
	assert(input.eof() && lines.size() == 16);

	const auto scope = Scope{ 123, 456 };
	const auto caps = ReferenceCapabilities{ true, true };
	const auto query = PreviewQuery{
		.scope = scope,
		.session = 1,
		.recipientSession = 1,
		.selfRecipient = true,
	};
	const auto clock = PreviewClock{ 1000, 0 };
	const auto assertRequest = [&](std::size_t pair, std::string_view request,
								   const auto &body) {
		const auto encoded = EncodeReadRequest(scope, request, body, caps);
		assert(encoded && *encoded == lines.at(pair * 2));
	};
	const auto reply = [&](std::size_t pair, ReferenceKind kind,
						   std::string_view request) {
		const auto decoded = DecodeEnvelope(
											lines.at(pair * 2 + 1),
											kind,
											scope,
											request,
											caps);
		assert(decoded);
		return *decoded;
	};

	PreviewCoordinator preview;
	const auto start = preview.begin(query, clock);
	assert(start);
	assertRequest(0, "catalog-start", start->readRequest());
	const auto first = DecodeCatalogWindow(
		reply(0, ReferenceKind::CatalogWindow, "catalog-start"),
		scope,
		clock.unixSeconds);
	assert(first
		&& first->catalog.rows.size() == 100
		&& !first->complete
		   && !first->capped);
	assert(preview.accept(*start, query, *first, clock));
	assert(preview.hasMore()
		   && preview.visible(query, clock)->rows.size() == 100);

	const auto next = preview.next(query, clock);
	assert(next);
	assertRequest(1, "catalog-next", next->readRequest());
	const auto second = DecodeCatalogWindow(
		reply(1, ReferenceKind::CatalogWindow, "catalog-next"),
		scope,
		clock.unixSeconds);
	assert(second
		&& second->catalog.rows.size() == 1
		&& second->complete
		   && !second->capped);
	assert(preview.accept(*next, query, *second, clock));
	const auto catalog = preview.visible(query, clock);
	assert(catalog
		&& catalog->rows.size() == 101
		&& preview.complete()
		   && !preview.hasMore());
	const auto selected = catalog->rows.back();
	assert(selected.gift == "SyntheticGift-101"
		   && selected.price == 1000000001);

	OrderPresenter review;
	const auto quoteTicket
		= review.beginQuote(preview, query, selected, clock);
	assert(quoteTicket);
	assertRequest(2, "quote-1", quoteTicket->readRequest());
	const auto quote = DecodeQuote(
								   reply(2, ReferenceKind::Quote, "quote-1"),
								   scope,
								   selected,
								   clock.unixSeconds);
	assert(quote
		&& quote->order == "synthetic-fixture-order"
		   && quote->fee == 23
		&& quote->total == 1000000024);
	assert(review.acceptQuote(preview, *quoteTicket, query, *quote, clock));
	const auto reviewed = review.visible(preview, query, clock);
	assert(reviewed
		&& reviewed->gift == selected.gift
		   && reviewed->recipient == "123"
		&& reviewed->price == "1.000000001"
		   && reviewed->fee == "0.000000023"
		   && reviewed->total == "1.000000024"
		&& !reviewed->status
		   && reviewed->purpose == OrderPresentationPurpose::QuoteReview);

	preview.cancel();
	const auto closed = preview.takeClosedView();
	assert(closed
		&& closed->scope == scope
		   && closed->handle == first->handle);
	OrderPresenter recovered;
	RecoveryCoordinator recoveryScan;
	const auto recoveryQuery = RecoveryQuery{
		.scope = scope,
		.session = 1,
		.enabled = true,
		.unlocked = true
	};
	const auto recoveryTicket = recoveryScan.begin(recoveryQuery, clock);
	assert(recoveryTicket);
	assertRequest(3, "recovery-1", recoveryTicket->readRequest());
	const auto recovery = DecodeRecovery(
		reply(3, ReferenceKind::Recovery, "recovery-1"),
		scope);
	assert(recovery
		&& recovery->complete
		&& recovery->items.size() == 1
		   && recovery->items.front().status == Status::Paid
		   && recovery->items.front().revision == 2);
	assert(recoveryScan.accept(
							   *recoveryTicket,
							   recoveryQuery,
							   *recovery,
							   clock));
	assert(recoveryScan.visible(recoveryQuery, clock)->phase ==
		   RecoveryPhase::Complete);
	const auto order = recovery->items.front().order;
	assert(order == quote->order);
	const auto retainedOrder
		= recoveryScan.selected(recoveryQuery, order, clock);
	assert(retainedOrder
		&& retainedOrder->readRequest().order == order
		   && retainedOrder->query == recoveryQuery
		   && retainedOrder->item.status == Status::Paid);

	const auto paidTicket = recovered.beginRecoveredStatus(
		query,
		recoveryQuery,
		recoveryScan,
		*retainedOrder,
		clock);
	assert(paidTicket);
	assertRequest(4, "status-1", retainedOrder->readRequest());
	assert(paidTicket->readRequest().order ==
		   retainedOrder->readRequest().order);
	const auto pendingStatus
		= recovered.visible(preview, query, clock, recoveryQuery);
	assert(pendingStatus
		&& pendingStatus->statusOnly()
		   && !pendingStatus->status
		&& pendingStatus->total.empty());
	const auto paid = DecodeOrderStatus(
		reply(4, ReferenceKind::Status, "status-1"),
		scope,
		order);
	assert(paid
		&& paid->status == Status::Paid
		&& paid->revision == 2
		   && !paid->compacted
		&& paid->quote == quote);
	assert(recovered.acceptStatus(
								  *paidTicket,
								  query,
								  *paid,
								  clock,
								  recoveryQuery) ==
		   StatusAcceptance::Accepted);
	const auto paidDisplay
		= recovered.visible(preview, query, clock, recoveryQuery);
	assert(paidDisplay
		&& paidDisplay->status == Status::Paid
		   && paidDisplay->gift == selected.gift
		   && paidDisplay->recipient == "123"
		&& paidDisplay->purpose == OrderPresentationPurpose::RecordedTerms);

	const auto deliveredTicket
		= recovered.beginStatus(query, paid->order, clock, recoveryQuery);
	assert(deliveredTicket);
	assertRequest(5, "status-2", deliveredTicket->readRequest());
	const auto delivered = DecodeOrderStatus(
		reply(5, ReferenceKind::Status, "status-2"),
		scope,
		order);
	assert(delivered
		&& delivered->status == Status::Delivered
		   && delivered->revision == 3
		&& !delivered->compacted);
	assert(recovered.acceptStatus(
								  *deliveredTicket,
								  query,
								  *delivered,
								  clock,
								  recoveryQuery) ==
		   StatusAcceptance::Accepted);
	const auto deliveredDisplay
		= recovered.visible(preview, query, clock, recoveryQuery);
	assert(
		deliveredDisplay
			&& deliveredDisplay->status == Status::Delivered
		&& deliveredDisplay->order == order
		&& deliveredDisplay->purpose ==
			OrderPresentationPurpose::RecordedTerms);

	const auto compactedTicket
		= recovered.beginStatus(
			query,
			delivered->order,
			clock,
			recoveryQuery);
	assert(compactedTicket);
	assertRequest(6, "status-3", compactedTicket->readRequest());
	const auto compacted = DecodeOrderStatus(
		reply(6, ReferenceKind::Status, "status-3"),
		scope,
		order);
	assert(compacted
		&& compacted->status == Status::Delivered
		   && compacted->revision == 4
		&& compacted->compacted
		   && !compacted->quote
		&& !compacted->progress);
	assert(recovered.acceptStatus(
								  *compactedTicket,
								  query,
								  *compacted,
								  clock,
								  recoveryQuery) ==
		   StatusAcceptance::Accepted);
	const auto terminal
		= recovered.visible(preview, query, clock, recoveryQuery);
	assert(terminal
		&& terminal->status == Status::Delivered
		   && terminal->statusOnly()
		&& terminal->order == order
		   && terminal->gift.empty()
		&& terminal->recipient.empty()
		   && terminal->total.empty());

	const auto emptyTicket = recoveryScan.begin(recoveryQuery, clock);
	assert(emptyTicket);
	assertRequest(7, "recovery-2", emptyTicket->readRequest());
	const auto empty = DecodeRecovery(
		reply(7, ReferenceKind::Recovery, "recovery-2"),
		scope);
	assert(empty && empty->complete && empty->items.empty());
	assert(recoveryScan.accept(*emptyTicket, recoveryQuery, *empty, clock));
	const auto emptyScan = recoveryScan.visible(recoveryQuery, clock);
	assert(emptyScan
		&& emptyScan->phase == RecoveryPhase::Complete
		   && emptyScan->items.empty());
}
