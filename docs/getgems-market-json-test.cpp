#include "data/data_external_gift_market_json.h"
#include "getgems-market-gateway-test.h"
#include <cassert>
#include <fstream>
#include <iostream>

using namespace Data::ExternalGiftMarket;

int main(int argc, char **argv) {
	assert(argc == 3);
	std::ifstream input(argv[1]);
	std::string line;
	std::vector<QByteArray> fixtures;
	while (std::getline(input, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		fixtures.emplace_back(line.data(), qsizetype(line.size()));
	}
	assert(fixtures.size() == 20);
	const auto scope = Scope{ 123, 456 };
	const auto result = DecodeCatalog(fixtures[0], scope, 1000);
	assert(result && result->rows.size() == 1);
	const auto selected = result->rows.front();
	assert(selected.gift == "SyntheticGift-1"
		   && selected.price == 1000000001);
	assert(selected.version.size() == 64);
	assert(PreviewSeconds(*result, scope, 1000) == 120);
	assert(PreviewSeconds(*result, scope, 1119) == 1);
	assert(PreviewSeconds(*result, scope, 1120) == 0);
	assert(!DecodeCatalog(fixtures[0], { 124, 456 }, 1000));
	assert(!DecodeCatalog(fixtures[0], scope, 1120));
	const auto quote = DecodeQuote(fixtures[1], scope, selected, 1000);
	assert(quote && quote->fee == 23 && quote->total == 1000000024);
	assert(!DecodeQuote(fixtures[1], scope, selected, 1050));
	const auto intent = Progress();
	const auto submitted = DecodeObservation(fixtures[2], *quote, intent);
	assert(submitted && submitted->kind == EvidenceKind::Submission);
	const auto uncertain = Advance(*quote, intent, *submitted);
	assert(uncertain && uncertain->status == Status::Uncertain);
	const auto paid = DecodeObservation(fixtures[4], *quote, *uncertain);
	assert(paid && paid->kind == EvidenceKind::Payment);
	const auto payment = Advance(*quote, *uncertain, *paid);
	assert(payment && payment->status == Status::Paid);
	const auto delivered = DecodeObservation(fixtures[5], *quote, *payment);
	assert(delivered
		&& Advance(*quote, *payment, *delivered)->status ==
							Status::Delivered);
	const auto cancelled = DecodeObservation(fixtures[3], *quote, intent);
	const auto refunded = DecodeObservation(fixtures[6], *quote, *payment);
	assert(cancelled && refunded);
	const auto states
		= std::vector<Progress>{ intent,
							   *uncertain,
							   *payment,
							   *Advance(*quote, *payment, *delivered),
							   *Advance(*quote, *payment, *refunded),
							   *Advance(*quote, intent, *cancelled) };
	for (auto stateIndex = 0U; stateIndex != states.size(); ++stateIndex) {
		for (auto eventIndex = 0U; eventIndex != 5; ++eventIndex) {
			const auto allowed
				= (stateIndex == 0 && (eventIndex == 0 || eventIndex == 1))
				|| (stateIndex == 1 && eventIndex == 2)
				|| (stateIndex == 2 && (eventIndex == 3 || eventIndex == 4));
			assert(bool(DecodeObservation(
										  fixtures[2 + eventIndex],
										  *quote,
										  states[stateIndex])) == allowed);
		}
	}
	const auto maxScope = Scope{ UINT64_MAX, UINT64_MAX };
	const auto maxCatalog
		= DecodeCatalog(fixtures[7], maxScope, kMaxTimestamp - 120);
	assert(maxCatalog && maxCatalog->rows.size() == 100);
	assert(maxCatalog->rows.front().price == kMaxAmount
		   && maxCatalog->rows.front().gift.size() == 128);
	const auto maxQuote = DecodeQuote(
		fixtures[8],
		maxScope,
		maxCatalog->rows.front(),
		kMaxTimestamp - 120);
	assert(maxQuote
		&& maxQuote->total == kMaxAmount
		   && maxQuote->expiresAt == kMaxTimestamp);
	const auto restored = DecodeOrderStatus(fixtures[9], scope, quote->order);
	assert(restored
		&& !restored->compacted
		&& restored->quote == quote
		   && restored->progress == payment
		&& restored->revision == 2);
	const auto compacted
		= DecodeOrderStatus(fixtures[10], scope, quote->order);
	assert(compacted
		&& compacted->status == Status::Delivered
		   && compacted->compacted
		&& !compacted->quote
		   && !compacted->progress
		&& compacted->revision == 4);
	assert(!DecodeOrderStatus(fixtures[9], { 124, 456 }, quote->order));
	assert(!DecodeOrderStatus(fixtures[9], scope, "different-order"));
	const auto replaced = [](QByteArray input, const char *from,
							 const char *to) {
		assert(input.contains(from));
		return input.replace(from, to);
	};
	assert(!DecodeCatalog(
		replaced(fixtures[0], "\"1000000001\"", "1000000001"),
		scope,
		1000));
	assert(!DecodeCatalog(
						  replaced(fixtures[0], "\"123\"", "\"0123\""),
						  scope,
						  1000));
	assert(!DecodeCatalog(
		replaced(fixtures[0], "\"123\"", "\"18446744073709551616\""),
		scope,
		1000));
	assert(DecodeCatalog(
		replaced(fixtures[0], "\"123\"", "\"18446744073709551615\""),
		{ UINT64_MAX, 456 },
		1000));
	assert(
		!DecodeCatalog(replaced(fixtures[0], "1120", "1120.5"), scope, 1000));
	assert(!DecodeCatalog(
						  replaced(fixtures[0], "1120", "9007199254740992"),
						  scope,
						  1000));
	assert(!DecodeCatalog(
		replaced(
				 fixtures[0],
				 "\"gift\":",
				 "\"url\":\"https://example.invalid\",\"gift\":"),
		scope,
		1000));
	assert(!DecodeCatalog(
						  replaced(
								   fixtures[0],
								   "\"account\":\"123\"",
								   "\"account\":\"123\",\"account\":\"123\""),
						  scope,
						  1000));
	assert(!DecodeCatalog(fixtures[0] + ' ', scope, 1000));
	assert(!DecodeCatalog(QByteArray(65537, ' '), scope, 1000));
	assert(!DecodeQuote(
						replaced(fixtures[1], "1000000024", "1000000025"),
						scope,
						selected,
						1000));
	assert(!DecodeObservation(
		replaced(fixtures[5], "\"native\"", "\"hosted\""),
		*quote,
		*payment));
	assert(!DecodeObservation(
		replaced(fixtures[5], "synthetic-order", "another-order"),
		*quote,
		*payment));
	assert(!DecodeObservation(
							  replaced(fixtures[5], "\"123\"", "\"124\""),
							  *quote,
							  *payment));
	assert(!DecodeObservation(
							  replaced(fixtures[5], "\"native\"", "true"),
							  *quote,
							  *payment));
	assert(!DecodeObservation(
		replaced(fixtures[5], "\"delivery\"", "\"unknown\""),
		*quote,
		*payment));
	assert(!DecodeOrderStatus(
							  replaced(
									   fixtures[9],
									   "\"status\":\"paid\"",
									   "\"status\":\"uncertain\""),
							  scope,
							  quote->order));
	assert(!DecodeOrderStatus(
		replaced(fixtures[10], "\"delivered\"", "\"uncertain\""),
		scope,
		quote->order));
	assert(!DecodeOrderStatus(
		replaced(fixtures[9], "\"revision\":2", "\"revision\":3"),
		scope,
		quote->order));
	const auto caps = ReferenceCapabilities{ true, true };
	assert(!DecodeEnvelope(
						   fixtures[11],
						   ReferenceKind::CatalogWindow,
						   scope,
						   "catalog-window-1"));
	const auto pageBody
		= DecodeEnvelope(
					   fixtures[11],
					   ReferenceKind::CatalogWindow,
					   scope,
					   "catalog-window-1",
					   caps);
	assert(pageBody);
	const auto page = DecodeCatalogWindow(*pageBody, scope, 1000);
	assert(page
		&& page->handle == "view-1"
		   && page->continuation == "next-1"
		&& !page->complete
		   && !page->capped);
	auto sameWindow = *page;
	auto secondRow = sameWindow.catalog.rows.front();
	secondRow.gift = "OtherGift";
	secondRow.version = "other-version";
	sameWindow.catalog.rows.push_back(secondRow);
	assert(ValidCatalogWindow(sameWindow, scope, 1000));
	sameWindow.catalog.rows.back().version
		= sameWindow.catalog.rows.front().version;
	assert(!ValidCatalogWindow(sameWindow, scope, 1000));
	sameWindow.catalog.rows.clear();
	assert(ValidCatalogWindow(sameWindow, scope, 1000));
	assert(!DecodeCatalogWindow(
		replaced(*pageBody, "\"complete\":false", "\"complete\":true"),
		scope,
		1000));
	assert(!DecodeEnvelope(
						   fixtures[11],
						   ReferenceKind::Quote,
						   scope,
						   "catalog-window-1",
						   caps));
	assert(!DecodeEnvelope(
						   fixtures[11],
						   ReferenceKind::CatalogWindow,
						   scope,
						   "other-request",
						   caps));
	assert(!DecodeEnvelope(
						   fixtures[11],
						   ReferenceKind::CatalogWindow,
						   { 124, 456 },
						   "catalog-window-1",
						   caps));
	assert(!DecodeEnvelope(
						   replaced(
									fixtures[11],
									"\"currency\":\"TON\"",
									"\"currency\":\"GRAM\""),
						   ReferenceKind::CatalogWindow,
						   scope,
						   "catalog-window-1",
						   caps));
	assert(!DecodeEnvelope(
		replaced(fixtures[11], "\"scale\":9", "\"scale\":8"),
		ReferenceKind::CatalogWindow,
		scope,
		"catalog-window-1",
		caps));
	assert(!DecodeEnvelope(
		replaced(fixtures[11], "\"version\":1", "\"version\":2"),
		ReferenceKind::CatalogWindow,
		scope,
		"catalog-window-1",
		caps));
	const auto quoteBody = DecodeEnvelope(
										  fixtures[12],
										  ReferenceKind::Quote,
										  scope,
										  "quote-1",
										  caps);
	assert(quoteBody
		   && DecodeQuote(*quoteBody, scope, selected, 1000) == quote);
	const auto evidenceBody = DecodeEnvelope(
		fixtures[13],
		ReferenceKind::Observation,
		scope,
		"payment-1",
		caps);
	assert(evidenceBody
		   && DecodeObservation(*evidenceBody, *quote, *uncertain));
	const auto statusBody = DecodeEnvelope(
		fixtures[14],
		ReferenceKind::Status,
		scope,
		"status-1",
		caps);
	assert(statusBody
		   && DecodeOrderStatus(*statusBody, scope, quote->order)->revision ==
			   2);
	const auto recoveryBody = DecodeEnvelope(
		fixtures[15],
		ReferenceKind::Recovery,
		scope,
		"recovery-1",
		caps);
	assert(recoveryBody);
	const auto recovery = DecodeRecovery(*recoveryBody, scope);
	assert(recovery
		&& recovery->complete
		&& recovery->items.size() == 1
		   && recovery->items[0].order == quote->order
		   && recovery->items[0].status == Status::Paid);
	const auto emptyRecovery = QByteArrayLiteral(
		"{\"complete\":true,\"continuation\":null,\"items\":[],"
		"\"scope\":{\"account\":\"123\",\"collection\":\"456\"}}");
	const auto emptyDone = DecodeRecovery(emptyRecovery, scope);
	assert(emptyDone && emptyDone->complete && emptyDone->items.empty());
	const auto emptyMore = QByteArrayLiteral(
		"{\"complete\":false,\"continuation\":\"next1\",\"items\":[],"
		"\"scope\":{\"account\":\"123\",\"collection\":\"456\"}}");
	assert(!DecodeRecovery(emptyMore, scope));
	assert(ValidReadRequest(
							fixtures[16],
							ReferenceKind::CatalogRequest,
							scope,
							"catalog-2",
							caps));
	assert(ValidReadRequest(
							fixtures[17],
							ReferenceKind::QuoteRequest,
							scope,
							"quote-2",
							caps));
	assert(ValidReadRequest(
							fixtures[18],
							ReferenceKind::StatusRequest,
							scope,
							"status-2",
							caps));
	assert(ValidReadRequest(
							fixtures[19],
							ReferenceKind::RecoveryRequest,
							scope,
							"recovery-2",
							caps));
	const auto catalogRequest = CatalogReadRequest{ "view-1", "next-1" };
	const auto quoteRequest
		= QuoteReadRequest{ "view-1", selected.gift, selected.version };
	const auto statusRequest = StatusReadRequest{ quote->order };
	const auto recoveryRequest = RecoveryReadRequest{};
	assert(EncodeReadRequest(scope, "catalog-2", catalogRequest, caps) ==
		   fixtures[16]);
	assert(EncodeReadRequest(scope, "quote-2", quoteRequest, caps) ==
		   fixtures[17]);
	assert(EncodeReadRequest(scope, "status-2", statusRequest, caps) ==
		   fixtures[18]);
	assert(EncodeReadRequest(scope, "recovery-2", recoveryRequest, caps) ==
		   fixtures[19]);
	assert(!EncodeReadRequest(scope, "catalog-2", catalogRequest));
	assert(!EncodeReadRequest(scope, "quote-2", quoteRequest));
	assert(!EncodeReadRequest(scope, "status-2", statusRequest));
	assert(!EncodeReadRequest(scope, "recovery-2", recoveryRequest));
	assert(
		!EncodeReadRequest(scope, "quote-2", quoteRequest, { true, false }));
	assert(!EncodeReadRequest(
							  scope,
							  "catalog-2",
							  catalogRequest,
							  { false, true }));
	assert(!EncodeReadRequest(Scope{}, "catalog-2", catalogRequest, caps));
	assert(!EncodeReadRequest(scope, "", statusRequest, caps));
	const auto firstCatalogRequest
		= EncodeReadRequest(
			scope,
			"catalog-first",
			CatalogReadRequest{},
			caps);
	assert(firstCatalogRequest
		   && ValidReadRequest(
							*firstCatalogRequest,
							ReferenceKind::CatalogRequest,
							scope,
							"catalog-first",
							caps));
	assert(!EncodeReadRequest(
							  scope,
							  "catalog-2",
							  CatalogReadRequest{ "view-1", {} },
							  caps));
	assert(EncodeReadRequest(maxScope, "status-2", statusRequest, caps));
	assert(!ValidReadRequest(
							 fixtures[18],
							 ReferenceKind::StatusRequest,
							 scope,
							 "status-2"));
	assert(!ValidReadRequest(
							 fixtures[18],
							 ReferenceKind::StatusRequest,
							 scope,
							 "wrong-request",
							 caps));
	assert(!ValidReadRequest(
							 fixtures[15],
							 ReferenceKind::RecoveryRequest,
							 scope,
							 "recovery-1",
							 caps));
	assert(!ValidReadRequest(
							 replaced(fixtures[16], "\"next-1\"", "null"),
							 ReferenceKind::CatalogRequest,
							 scope,
							 "catalog-2",
							 caps));
	CheckGatewayTranscript(argv[2]);
	std::cout << "Qt JSON cross-language component checks passed, Qt "
			  << qVersion() << '\n';
}
