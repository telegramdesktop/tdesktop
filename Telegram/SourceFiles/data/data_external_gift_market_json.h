/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_external_gift_market.h"

#include <QtCore/QByteArrayView>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>

#include <charconv>
#include <initializer_list>
#include <optional>

namespace Data::ExternalGiftMarket {
namespace JsonDetails {

constexpr auto kMaxJsonBytes = 64 * 1024;

[[nodiscard]] inline bool Fields(
		const QJsonObject &object,
		std::initializer_list<const char*> names) {
	return object.size() == qsizetype(names.size())
		&& std::ranges::all_of(names, [&](const char *name) {
			return object.contains(QLatin1StringView(name));
		});
}

template <typename Integer>
[[nodiscard]] std::optional<Integer> Decimal(const QJsonValue &value) {
	if (!value.isString()) {
		return std::nullopt;
	}
	const auto text = value.toString().toUtf8();
	if (text.isEmpty()
		|| text.size() > 20
		|| (text.size() > 1 && text[0] == '0')
		|| !std::ranges::all_of(text, [](char c) {
			return c >= '0' && c <= '9';
		})) {
		return std::nullopt;
	}
	auto result = Integer(0);
	const auto end = text.constData() + text.size();
	const auto parsed = std::from_chars(text.constData(), end, result);
	return (parsed.ec == std::errc() && parsed.ptr == end)
		? std::optional<Integer>(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<std::int64_t> Timestamp(
		const QJsonValue &value) {
	const auto result = value.toInteger(-1);
	return (value.isDouble() && result >= 0 && result <= kMaxTimestamp)
		? std::optional<std::int64_t>(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<std::string> Token(
		const QJsonValue &value) {
	if (!value.isString()) {
		return std::nullopt;
	}
	const auto result = value.toString().toStdString();
	return ValidToken(result) ? std::optional(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<std::string> NullableToken(
		const QJsonValue &value) {
	return value.isNull() ? std::optional(std::string()) : Token(value);
}

[[nodiscard]] inline std::optional<QJsonObject> Parse(QByteArrayView utf8) {
	if (utf8.empty() || utf8.size() > kMaxJsonBytes) {
		return std::nullopt;
	}
	QJsonParseError error;
	const auto result = QJsonDocument::fromJson(
		QByteArray(utf8.data(), utf8.size()),
		&error);
	return (error.error == QJsonParseError::NoError
		&& result.isObject()
		&& QByteArrayView(result.toJson(QJsonDocument::Compact)) == utf8)
		? std::optional(result.object()) : std::nullopt;
}

[[nodiscard]] inline std::optional<Scope> ReadScope(const QJsonValue &value) {
	const auto object = value.toObject();
	if (!Fields(object, { "account", "collection" })) {
		return std::nullopt;
	}
	const auto account = Decimal<std::uint64_t>(object.value(u"account"));
	const auto collection = Decimal<std::uint64_t>(
		object.value(u"collection"));
	return (account && collection && ValidScope({ *account, *collection }))
		? std::optional(Scope{ *account, *collection }) : std::nullopt;
}

[[nodiscard]] inline std::optional<Listing> ReadListing(
		const QJsonValue &value) {
	const auto object = value.toObject();
	if (!Fields(object, { "gift", "version", "price", "expiresAt" })) {
		return std::nullopt;
	}
	const auto gift = Token(object.value(u"gift"));
	const auto version = Token(object.value(u"version"));
	const auto price = Decimal<std::int64_t>(object.value(u"price"));
	const auto expiry = Timestamp(object.value(u"expiresAt"));
	return (gift && version && price && expiry)
		? std::optional(Listing{ *gift, *version, *price, *expiry })
		: std::nullopt;
}

[[nodiscard]] inline std::optional<Quote> ReadQuote(
		const QJsonObject &object) {
	if (!Fields(
		object,
		{
			"scope", "listing", "order", "fee", "total", "expiresAt"
		})) {
		return std::nullopt;
	}
	const auto scope = ReadScope(object.value(u"scope"));
	const auto listing = ReadListing(object.value(u"listing"));
	const auto order = Token(object.value(u"order"));
	const auto fee = Decimal<std::int64_t>(object.value(u"fee"));
	const auto total = Decimal<std::int64_t>(object.value(u"total"));
	const auto expiry = Timestamp(object.value(u"expiresAt"));
	return (scope && listing && order && fee && total && expiry)
		? std::optional(Quote{ *scope, *listing, *order, *fee, *total,
			*expiry }) : std::nullopt;
}

[[nodiscard]] inline Status ReadStatus(const QJsonValue &value) {
	const auto text = value.toString();
	return (text == QLatin1StringView("intent")) ? Status::Intent
		: (text == QLatin1StringView("uncertain")) ? Status::Uncertain
		: (text == QLatin1StringView("paid")) ? Status::Paid
		: (text == QLatin1StringView("delivered")) ? Status::Delivered
		: (text == QLatin1StringView("refunded")) ? Status::Refunded
		: (text == QLatin1StringView("cancelled")) ? Status::Cancelled
		: Status(-1);
}

[[nodiscard]] inline std::optional<Progress> ReadProgress(
		const QJsonValue &value) {
	const auto object = value.toObject();
	if (!Fields(object, { "status", "operation", "payment" })) {
		return std::nullopt;
	}
	const auto operation = NullableToken(object.value(u"operation"));
	const auto payment = NullableToken(object.value(u"payment"));
	if (!operation || !payment) {
		return std::nullopt;
	}
	const auto result = Progress{
		ReadStatus(object.value(u"status")), *operation, *payment };
	return ValidProgress(result) ? std::optional(result) : std::nullopt;
}

} // namespace JsonDetails

[[nodiscard]] inline std::optional<Catalog> DecodeCatalog(
		QByteArrayView utf8,
		Scope expected,
		std::int64_t now) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object || !Fields(*object, { "scope", "rows" })) {
		return std::nullopt;
	}
	const auto scope = ReadScope(object->value(u"scope"));
	const auto values = object->value(u"rows");
	if (!scope || *scope != expected || !values.isArray()) {
		return std::nullopt;
	}
	const auto rows = values.toArray();
	if (rows.size() > qsizetype(kMaxRows)) {
		return std::nullopt;
	}
	auto result = Catalog{ *scope, {} };
	for (const auto &row : rows) {
		const auto parsed = ReadListing(row);
		if (!parsed) {
			return std::nullopt;
		}
		result.rows.push_back(*parsed);
	}
	return ValidCatalog(result, expected, now)
		? std::optional(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<CatalogWindow> DecodeCatalogWindow(
		QByteArrayView utf8,
		Scope expected,
		std::int64_t now) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object
		|| !Fields(
			*object,
			{
				"catalog", "handle", "continuation", "complete", "capped"
			})) {
		return std::nullopt;
	}
	const auto catalog = DecodeCatalog(
		QJsonDocument(object->value(u"catalog").toObject()).toJson(
			QJsonDocument::Compact),
		expected,
		now);
	const auto handle = Token(object->value(u"handle"));
	const auto continuation = NullableToken(object->value(u"continuation"));
	const auto complete = object->value(u"complete");
	const auto capped = object->value(u"capped");
	if (!catalog
		|| !handle
		|| !continuation
		|| !complete.isBool()
		|| !capped.isBool()) {
		return std::nullopt;
	}
	const auto result = CatalogWindow{
		*catalog, *handle, *continuation,
		complete.toBool(), capped.toBool() };
	return ValidCatalogWindow(result, expected, now)
		? std::optional(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<Quote> DecodeQuote(
		QByteArrayView utf8,
		Scope expected,
		const Listing &selected,
		std::int64_t now) {
	const auto object = JsonDetails::Parse(utf8);
	const auto quote = object
		? JsonDetails::ReadQuote(*object) : std::nullopt;
	return (quote && CanReview(*quote, expected, selected, now))
		? quote : std::nullopt;
}

[[nodiscard]] inline std::optional<Observation> DecodeObservation(
		QByteArrayView utf8,
		const Quote &reviewed,
		const Progress &current) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object
		|| !Fields(
			*object,
			{
				"quote", "kind", "event", "ref", "amount", "currency",
				"recipient", "gift", "ownership"
			})) {
		return std::nullopt;
	}
	const auto quote = ReadQuote(object->value(u"quote").toObject());
	const auto kind = object->value(u"kind").toString();
	const auto event = Token(object->value(u"event"));
	const auto ref = NullableToken(object->value(u"ref"));
	const auto rawAmount = object->value(u"amount");
	const auto amount = Decimal<std::int64_t>(rawAmount);
	const auto currency = NullableToken(object->value(u"currency"));
	const auto recipient = Decimal<std::uint64_t>(
		object->value(u"recipient"));
	const auto gift = Token(object->value(u"gift"));
	const auto ownership = NullableToken(object->value(u"ownership"));
	if (!quote
		|| !event
		|| !ref
		|| (!rawAmount.isNull() && !amount)
		|| !currency
		|| !recipient
		|| !gift
		|| !ownership) {
		return std::nullopt;
	}
	const auto type = (kind == QLatin1StringView("submission"))
		? EvidenceKind::Submission
		: (kind == QLatin1StringView("cancel")) ? EvidenceKind::Cancel
		: (kind == QLatin1StringView("payment")) ? EvidenceKind::Payment
		: (kind == QLatin1StringView("delivery")) ? EvidenceKind::Delivery
		: (kind == QLatin1StringView("refund")) ? EvidenceKind::Refund
		: EvidenceKind(-1);
	const auto result = Observation{
		*quote, type, *event, *ref, amount, *currency, *recipient,
		*gift, *ownership };
	return Advance(reviewed, current, result)
		? std::optional(result) : std::nullopt;
}

[[nodiscard]] inline std::optional<OrderStatusSnapshot> DecodeOrderStatus(
		QByteArrayView utf8,
		Scope expected,
		std::string_view expectedOrder) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object
		|| !Fields(
			*object,
			{
				"scope", "order", "status", "compacted", "quote", "progress",
				"revision"
			})) {
		return std::nullopt;
	}
	const auto scope = ReadScope(object->value(u"scope"));
	const auto order = Token(object->value(u"order"));
	const auto status = ReadStatus(object->value(u"status"));
	const auto compacted = object->value(u"compacted");
	const auto revision = Timestamp(object->value(u"revision"));
	if (!scope
		|| *scope != expected
		|| !order
		|| *order != expectedOrder
		|| !ValidStatus(status)
		|| !compacted.isBool()
		|| !revision
		|| *revision != StatusRevision(status, compacted.toBool())) {
		return std::nullopt;
	}
	const auto rawQuote = object->value(u"quote");
	const auto rawProgress = object->value(u"progress");
	if (compacted.toBool()) {
		if ((status != Status::Delivered
			&& status != Status::Refunded
			&& status != Status::Cancelled)
			|| !rawQuote.isNull()
			|| !rawProgress.isNull()) {
			return std::nullopt;
		}
		return OrderStatusSnapshot{
			*scope, *order, status, true, {}, {}, std::uint64_t(*revision) };
	}
	const auto quote = ReadQuote(rawQuote.toObject());
	const auto progress = ReadProgress(rawProgress);
	if (!quote
		|| quote->order != *order
		|| quote->expiresAt <= 0
		|| !CanReview(*quote, expected, quote->listing, quote->expiresAt - 1)
		|| !progress
		|| progress->status != status) {
		return std::nullopt;
	}
	return OrderStatusSnapshot{
		*scope, *order, status, false, quote, progress,
		std::uint64_t(*revision) };
}

[[nodiscard]] inline std::optional<RecoveryPage> DecodeRecovery(
		QByteArrayView utf8,
		Scope expected) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object
		|| !Fields(
			*object,
			{
				"scope", "items", "continuation", "complete"
			})) {
		return std::nullopt;
	}
	const auto scope = ReadScope(object->value(u"scope"));
	const auto rows = object->value(u"items");
	const auto continuation = NullableToken(object->value(u"continuation"));
	const auto complete = object->value(u"complete");
	if (!scope
		|| *scope != expected
		|| !rows.isArray()
		|| !continuation
		|| !complete.isBool()
		|| complete.toBool() != continuation->empty()
		|| (!complete.toBool() && rows.toArray().isEmpty())
		|| rows.toArray().size() > qsizetype(kMaxRows)) {
		return std::nullopt;
	}
	auto result = RecoveryPage{
		*scope, {}, *continuation, complete.toBool() };
	for (const auto &row : rows.toArray()) {
		const auto item = row.toObject();
		if (!Fields(item, { "order", "status", "revision" })) {
			return std::nullopt;
		}
		const auto order = Token(item.value(u"order"));
		const auto status = ReadStatus(item.value(u"status"));
		const auto revision = Timestamp(item.value(u"revision"));
		if (!order
			|| !revision
			|| (status != Status::Intent
			&& status != Status::Uncertain
			&& status != Status::Paid)
			|| *revision != StatusRevision(status, false)
			|| (!result.items.empty()
				&& result.items.back().order >= *order)) {
			return std::nullopt;
		}
		result.items.push_back({ *order, status, std::uint64_t(*revision) });
	}
	return result;
}

enum class ReferenceKind {
	CatalogWindow, Quote, Observation, Status, Recovery,
	CatalogRequest, QuoteRequest, StatusRequest, RecoveryRequest
};
struct ReferenceCapabilities { bool preview = false; bool orders = false; };

[[nodiscard]] inline std::optional<QByteArray> DecodeEnvelope(
		QByteArrayView utf8,
		ReferenceKind kind,
		Scope expected,
		std::string_view request,
		ReferenceCapabilities capabilities = {}) {
	using namespace JsonDetails;
	const auto object = Parse(utf8);
	if (!object
		|| !Fields(
			*object,
			{
				"version", "kind", "capability", "request", "scope",
				"denomination", "body"
			})) {
		return std::nullopt;
	}
	const auto name = (kind == ReferenceKind::CatalogWindow)
		? "catalog-window"
		: (kind == ReferenceKind::Quote) ? "quote"
		: (kind == ReferenceKind::Observation) ? "observation"
		: (kind == ReferenceKind::Status) ? "status"
		: (kind == ReferenceKind::Recovery) ? "recovery"
		: (kind == ReferenceKind::CatalogRequest) ? "catalog-request"
		: (kind == ReferenceKind::QuoteRequest) ? "quote-request"
		: (kind == ReferenceKind::StatusRequest) ? "status-request"
		: (kind == ReferenceKind::RecoveryRequest) ? "recovery-request" : "";
	const auto preview = kind == ReferenceKind::CatalogWindow
		|| kind == ReferenceKind::CatalogRequest;
	const auto requested = Token(object->value(u"request"));
	const auto scope = ReadScope(object->value(u"scope"));
	const auto denomination = object->value(u"denomination").toObject();
	const auto version = Timestamp(object->value(u"version"));
	const auto body = object->value(u"body");
	if (!*name
		|| !(preview ? capabilities.preview : capabilities.orders)
		|| !version
		|| *version != 1
		|| object->value(u"kind").toString() != QLatin1StringView(name)
		|| object->value(u"capability").toString()
			!= QLatin1StringView(preview ? "preview" : "orders")
		|| !requested
		|| *requested != request
		|| !scope
		|| *scope != expected
		|| !Fields(denomination, { "currency", "scale" })
		|| denomination.value(u"currency").toString()
			!= QLatin1StringView("TON")
		|| Timestamp(denomination.value(u"scale")) != 9
		|| !body.isObject()) {
		return std::nullopt;
	}
	return QJsonDocument(body.toObject()).toJson(QJsonDocument::Compact);
}

[[nodiscard]] inline bool ValidReadRequest(
		QByteArrayView utf8,
		ReferenceKind kind,
		Scope expected,
		std::string_view request,
		ReferenceCapabilities capabilities = {}) {
	using namespace JsonDetails;
	const auto body = DecodeEnvelope(
		utf8,
		kind,
		expected,
		request,
		capabilities);
	if (!body) return false;
	const auto item = Parse(*body);
	if (!item) return false;
	if (kind == ReferenceKind::CatalogRequest) {
		const auto handle = NullableToken(item->value(u"handle"));
		const auto continuation = NullableToken(item->value(u"continuation"));
		return Fields(*item, { "handle", "continuation" })
			&& handle
			&& continuation
			&& handle->empty() == continuation->empty();
	} else if (kind == ReferenceKind::QuoteRequest) {
		return Fields(*item, { "handle", "gift", "version" })
			&& Token(item->value(u"handle"))
			&& Token(item->value(u"gift"))
			&& Token(item->value(u"version"));
	} else if (kind == ReferenceKind::StatusRequest) {
		return Fields(*item, { "order" })
			&& bool(Token(item->value(u"order")));
	} else if (kind == ReferenceKind::RecoveryRequest) {
		return Fields(*item, { "continuation" })
			&& bool(NullableToken(item->value(u"continuation")));
	}
	return false;
}

namespace JsonDetails {

[[nodiscard]] inline std::optional<QByteArray> WriteReadRequest(
		Scope scope,
		std::string_view request,
		ReferenceCapabilities capabilities,
		ReferenceKind kind, QJsonObject body) {
	const auto preview = kind == ReferenceKind::CatalogRequest;
	const auto name = preview ? "catalog-request"
		: kind == ReferenceKind::QuoteRequest ? "quote-request"
		: kind == ReferenceKind::StatusRequest ? "status-request"
		: kind == ReferenceKind::RecoveryRequest ? "recovery-request" : "";
	if (!*name
		|| !ValidScope(scope)
		|| !ValidToken(request)
		|| !(preview ? capabilities.preview : capabilities.orders)) {
		return std::nullopt;
	}
	const auto result = QJsonDocument(QJsonObject{
		{ QStringLiteral("version"), 1 },
		{ QStringLiteral("kind"), QString::fromLatin1(name) },
		{ QStringLiteral("capability"),
			QString::fromLatin1(preview ? "preview" : "orders") },
		{ QStringLiteral("request"),
			QString::fromLatin1(request.data(), qsizetype(request.size())) },
		{ QStringLiteral("scope"), QJsonObject{
			{ QStringLiteral("account"),
				QString::number(qulonglong(scope.account)) },
			{ QStringLiteral("collection"),
				QString::number(qulonglong(scope.collection)) },
		} },
		{ QStringLiteral("denomination"), QJsonObject{
			{ QStringLiteral("currency"), QStringLiteral("TON") },
			{ QStringLiteral("scale"), 9 },
		} },
		{ QStringLiteral("body"), std::move(body) },
	}).toJson(QJsonDocument::Compact);
	return ValidReadRequest(result, kind, scope, request, capabilities)
		? std::optional(result) : std::nullopt;
}

[[nodiscard]] inline QJsonValue WriteNullableToken(const std::string &value) {
	return value.empty() ? QJsonValue(QJsonValue::Null)
		: QJsonValue(QString::fromStdString(value));
}

} // namespace JsonDetails

[[nodiscard]] inline std::optional<QByteArray> EncodeReadRequest(
		Scope scope, std::string_view request, const CatalogReadRequest &body,
		ReferenceCapabilities capabilities = {}) {
	if (body.handle.empty() != body.continuation.empty()
		|| (!body.handle.empty()
			&& (!ValidToken(body.handle)
			|| !ValidToken(body.continuation)))) {
		return std::nullopt;
	}
	return JsonDetails::WriteReadRequest(
		scope,
		request,
		capabilities,
		ReferenceKind::CatalogRequest,
		{
			{ QStringLiteral("handle"),
				JsonDetails::WriteNullableToken(body.handle) },
			{ QStringLiteral("continuation"),
				JsonDetails::WriteNullableToken(body.continuation) },
		});
}

[[nodiscard]] inline std::optional<QByteArray> EncodeReadRequest(
		Scope scope, std::string_view request, const QuoteReadRequest &body,
		ReferenceCapabilities capabilities = {}) {
	if (!ValidToken(body.handle)
		|| !ValidToken(body.gift)
		|| !ValidToken(body.version)) {
		return std::nullopt;
	}
	return JsonDetails::WriteReadRequest(
		scope,
		request,
		capabilities,
		ReferenceKind::QuoteRequest,
		{
			{ QStringLiteral("handle"), QString::fromStdString(body.handle) },
			{ QStringLiteral("gift"), QString::fromStdString(body.gift) },
			{ QStringLiteral("version"),
				QString::fromStdString(body.version) },
		});
}

[[nodiscard]] inline std::optional<QByteArray> EncodeReadRequest(
		Scope scope, std::string_view request, const StatusReadRequest &body,
		ReferenceCapabilities capabilities = {}) {
	if (!ValidToken(body.order)) return std::nullopt;
	return JsonDetails::WriteReadRequest(
		scope,
		request,
		capabilities,
		ReferenceKind::StatusRequest,
		{
			{ QStringLiteral("order"), QString::fromStdString(body.order) },
		});
}

[[nodiscard]] inline std::optional<QByteArray> EncodeReadRequest(
		Scope scope,
		std::string_view request,
		const RecoveryReadRequest &body,
		ReferenceCapabilities capabilities = {}) {
	if (!body.continuation.empty() && !ValidToken(body.continuation))
		return std::nullopt;
	return JsonDetails::WriteReadRequest(
		scope,
		request,
		capabilities,
		ReferenceKind::RecoveryRequest,
		{
			{ QStringLiteral("continuation"),
				JsonDetails::WriteNullableToken(body.continuation) },
		});
}

} // namespace Data::ExternalGiftMarket
