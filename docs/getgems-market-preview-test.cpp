#include "data/data_external_gift_market_preview.h"
#include "data/data_external_gift_market_recovery.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEventLoop>
#include <QtCore/QTimer>
#include <QtWidgets/QApplication>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QLabel>
#include <QtWidgets/QVBoxLayout>
#include <QtWidgets/QWidget>

#include <cassert>
#include <iostream>
#include <memory>
#include <type_traits>

using namespace Data::ExternalGiftMarket;

namespace {

void FlushEvents() {
	QEventLoop loop;
	QTimer::singleShot(5, &loop, &QEventLoop::quit);
	loop.exec();
}

QString StatusText(const OrderPresentation &data, bool russian) {
	const auto warning
		= data.reconciliationRequired
			? (russian ? QStringLiteral("Требуется сверка")
					   : QStringLiteral("Reconciliation required"))
		: data.statusRefreshing
			? (russian ? QStringLiteral("Проверка статуса")
					   : QStringLiteral("Checking status"))
		: data.statusUnavailable
			? (russian ? QStringLiteral("Статус недоступен")
					   : QStringLiteral("Status unavailable"))
			: QString();
	if (!data.status) {
		if (!warning.isEmpty())
			return warning;
		if (data.statusOnly()) {
			return russian ? QStringLiteral("Проверка статуса")
						   : QStringLiteral("Checking status");
		}
		return russian ? QStringLiteral("Проверка цены")
					   : QStringLiteral("Review only");
	}
	const auto state = [&] {
		switch (*data.status) {
		case Status::Intent:
			return russian ? QStringLiteral("Не отправлено")
						   : QStringLiteral("Not submitted");
		case Status::Uncertain:
			return russian ? QStringLiteral("Результат уточняется")
						   : QStringLiteral("Outcome unknown");
		case Status::Paid:
			return russian ? QStringLiteral("Оплачено, ожидается подарок")
						   : QStringLiteral("Paid, awaiting gift");
		case Status::Delivered:
			return russian ? QStringLiteral("Подарок зачислен")
						   : QStringLiteral("Gift credited");
		case Status::Refunded:
			return russian ? QStringLiteral("Средства возвращены")
						   : QStringLiteral("Refunded");
		case Status::Cancelled:
			return russian ? QStringLiteral("Отменено до отправки")
						   : QStringLiteral("Cancelled before submission");
		}
		return QString();
	}();
	return warning.isEmpty()
		? state
		: warning
			+ (russian
				? QStringLiteral(
					". Последний известный статус "
					"(актуальность не подтверждена): ")
				: QStringLiteral(
					". Last known status "
					"(not confirmed current): "))
			+ state;
}

void CheckPanel(const OrderPresentation &data, bool russian) {
	QWidget panel;
	auto layout = std::make_unique<QVBoxLayout>();
	panel.setLayout(layout.release());
	panel.setAccessibleName(QStringLiteral("Getgems read-only review"));
	const auto add = [&](const QString &name, QString value,
						 bool wrapToken = false) {
		const auto canonical = value;
		if (wrapToken) {
			value
				= QString::fromStdString(
					DisplayIdentity(value.toStdString()));
		}
		auto owned = std::make_unique<QLabel>(std::move(value), &panel);
		const auto label = owned.get();
		label->setTextFormat(Qt::PlainText);
		label->setTextInteractionFlags(Qt::NoTextInteraction);
		label->setOpenExternalLinks(false);
		label->setWordWrap(true);
		label->setAccessibleName(name);
		label->setAccessibleDescription(canonical);
		panel.layout()->addWidget(owned.release());
		return label;
	};
	add(QStringLiteral("Provider"), QStringLiteral("Getgems"));
	const auto order = add(
						   QStringLiteral("Order"),
						   QString::fromStdString(data.order),
						   true);
	assert(order->text().remove(QChar(u'\n')) ==
		   QString::fromStdString(data.order));
	assert(order->accessibleDescription() ==
		   QString::fromStdString(data.order));
	if (!data.statusOnly()) {
		const auto recorded
			= data.purpose == OrderPresentationPurpose::RecordedTerms;
		assert((recorded && data.status.has_value())
			   || (data.purpose == OrderPresentationPurpose::QuoteReview
				&& !data.status
				&& !data.statusRefreshing
				&& !data.statusUnavailable
				&& !data.reconciliationRequired));
		const auto purpose
			= recorded
				? (russian
					? QStringLiteral(
						"Зафиксированные условия заказа — "
						"не текущая сумма к оплате")
					: QStringLiteral(
						"Recorded order terms — "
						"not a current payable amount"))
				: (russian
					? QStringLiteral("Условия котировки — только просмотр")
					: QStringLiteral("Quote terms — read-only review"));
		const auto heading = add(QStringLiteral("Terms purpose"), purpose);
		assert(heading->text() == purpose
			   && heading->accessibleDescription() == purpose);
		const auto gift = add(
							  QStringLiteral("Gift"),
							  QString::fromStdString(data.gift),
							  true);
		const auto recipient
			= add(
				QStringLiteral("Recipient"),
				QString::fromStdString(data.recipient),
				true);
		const auto priceName
			= recorded ? (russian ? QStringLiteral("Зафиксированная цена")
								: QStringLiteral("Recorded price"))
					 : (russian ? QStringLiteral("Цена котировки")
								: QStringLiteral("Quote price"));
		const auto feeName
			= recorded ? (russian ? QStringLiteral("Зафиксированная комиссия")
								: QStringLiteral("Recorded fee"))
					 : (russian ? QStringLiteral("Комиссия котировки")
								: QStringLiteral("Quote fee"));
		const auto totalName
			= recorded ? (russian ? QStringLiteral("Зафиксированное итого")
								: QStringLiteral("Recorded total"))
					 : (russian ? QStringLiteral("Итого в котировке")
								: QStringLiteral("Quote total"));
		const auto expiryName
			= recorded ? (russian
				? QStringLiteral("Срок сохранённой котировки")
								: QStringLiteral("Recorded quote expiry"))
					 : (russian ? QStringLiteral("Срок котировки")
								: QStringLiteral("Quote expiry"));
		const auto amount = [&](const QString &name,
								const std::string &value) {
			return add(
				name,
				name
					+ QStringLiteral(": ")
					+ QString::fromStdString(value)
					+ QStringLiteral(" TON"));
		};
		const auto price = amount(priceName, data.price);
		const auto fee = amount(feeName, data.fee);
		const auto total = amount(totalName, data.total);
		const auto deadline
			= add(
				expiryName,
				expiryName
					+ QStringLiteral(": ")
					+ QString::number(data.deadline));
		assert(gift->text().remove(QChar(u'\n')) ==
			   QString::fromStdString(data.gift));
		assert(recipient->text().remove(QChar(u'\n')) ==
			   QString::fromStdString(data.recipient));
		assert(gift->accessibleDescription() ==
			   QString::fromStdString(data.gift));
		assert(recipient->accessibleDescription() ==
			   QString::fromStdString(data.recipient));
		assert(price->text() == priceName
			+ QStringLiteral(": ")
			+ QString::fromStdString(data.price)
			+ QStringLiteral(" TON"));
		assert(fee->text() == feeName
			+ QStringLiteral(": ")
			+ QString::fromStdString(data.fee)
			+ QStringLiteral(" TON"));
		assert(total->text() == totalName
			+ QStringLiteral(": ")
			+ QString::fromStdString(data.total)
			+ QStringLiteral(" TON"));
		assert(deadline->text() == expiryName
			+ QStringLiteral(": ")
			+ QString::number(data.deadline));
		assert(price->accessibleName() == priceName
			   && price->accessibleDescription() == price->text());
		assert(fee->accessibleName() == feeName
			   && fee->accessibleDescription() == fee->text());
		assert(total->accessibleName() == totalName
			   && total->accessibleDescription() == total->text());
		assert(deadline->accessibleName() == expiryName
			   && deadline->accessibleDescription() == deadline->text());
	} else {
		assert(data.gift.empty()
			&& data.recipient.empty()
			   && data.price.empty()
			&& data.fee.empty()
			&& data.total.empty()
			   && !data.deadline);
	}
	const auto state
		= add(QStringLiteral("Status"), StatusText(data, russian));
	if (data.reconciliationRequired) {
		assert(state->text().startsWith(
			russian ? QStringLiteral("Требуется сверка")
					: QStringLiteral("Reconciliation required")));
	} else if (data.statusRefreshing) {
		assert(state->text().startsWith(
			russian ? QStringLiteral("Проверка статуса")
					: QStringLiteral("Checking status")));
	} else if (data.statusUnavailable) {
		assert(state->text().startsWith(
			russian ? QStringLiteral("Статус недоступен")
					: QStringLiteral("Status unavailable")));
	}
	if (data.status
		&& (data.statusRefreshing
		|| data.statusUnavailable
						|| data.reconciliationRequired)) {
		assert(state->text().contains(
			russian ? QStringLiteral("Последний известный статус")
					: QStringLiteral("Last known status")));
	}
	if (data.status && data.statusUnavailable) {
		const auto text = russian ? QStringLiteral("Статус недоступен")
								  : QStringLiteral("Status unavailable");
		assert(add(QStringLiteral("Status unavailable"), text)->text() ==
			   text);
	}
	if (data.reconciliationRequired) {
		const auto text = russian ? QStringLiteral("Требуется сверка")
								  : QStringLiteral("Reconciliation required");
		assert(add(QStringLiteral("Reconciliation"), text)->text() == text);
	}
	assert(!panel.findChildren<QAbstractButton *>().size());
	for (auto label : panel.findChildren<QLabel *>()) {
		assert(label->textFormat() == Qt::PlainText
			   && !label->openExternalLinks());
		assert(label->textInteractionFlags() == Qt::NoTextInteraction);
		assert(!label->accessibleName().isEmpty());
	}
	assert(!state->text().isEmpty());
	panel.resize(320, 500);
	panel.layout()->activate();
	assert(panel.layout()->count() ==
		(data.statusOnly() ? 3 : 10)
			+ int(data.reconciliationRequired)
			+ int(data.status.has_value() && data.statusUnavailable));
	assert(panel.width() == 320);
	for (auto label : panel.findChildren<QLabel *>()) {
		assert(label->geometry().width() > 0);
		assert(label->geometry().right() < panel.width());
	}
	assert(!panel.isVisible());
}

Observation Event(const Quote &quote, EvidenceKind kind, std::string id,
				  std::string ref = {},
				  std::optional<std::int64_t> amount = std::nullopt,
				  std::string currency = {}, std::string ownership = {}) {
	return { quote,
			 kind,
			 std::move(id),
			 std::move(ref),
			 amount,
			 std::move(currency),
			 quote.scope.account,
			 quote.listing.gift,
			 std::move(ownership) };
}

CatalogWindow Window(Catalog catalog, std::string handle = "handle-1",
					 std::string continuation = {}) {
	const auto complete = continuation.empty();
	return { std::move(catalog), std::move(handle), std::move(continuation),
			 complete, false };
}

void CheckClosed(PreviewCoordinator &model, Scope scope,
				 const std::string &handle) {
	const auto closed = model.takeClosedView();
	assert(closed && closed->scope == scope && closed->handle == handle);
	assert(!model.takeClosedView());
}

bool ReviewQuote(OrderPresenter &presenter, PreviewCoordinator &model,
				 const PreviewQuery &query, const Quote &quote,
				 PreviewClock now) {
	const auto ticket
		= presenter.beginQuote(model, query, quote.listing, now);
	return ticket && presenter.acceptQuote(model, *ticket, query, quote, now);
}

void CheckIndependentTickets() {
	static_assert(!std::is_copy_constructible_v<PreviewCoordinator>
				  && !std::is_copy_assignable_v<PreviewCoordinator>
				  && !std::is_move_constructible_v<PreviewCoordinator>
				  && !std::is_move_assignable_v<PreviewCoordinator>);
	static_assert(!std::is_copy_constructible_v<OrderPresenter>
				  && !std::is_copy_assignable_v<OrderPresenter>
				  && !std::is_move_constructible_v<OrderPresenter>
				  && !std::is_move_assignable_v<OrderPresenter>);
	static_assert(!std::is_copy_constructible_v<RecoveryCoordinator>
				  && !std::is_copy_assignable_v<RecoveryCoordinator>
				  && !std::is_move_constructible_v<RecoveryCoordinator>
				  && !std::is_move_assignable_v<RecoveryCoordinator>);
	const auto scope = Scope{ 123, 456 };
	const auto query = PreviewQuery{ .scope = scope,
									 .session = 11,
									 .recipientSession = 11,
									 .selfRecipient = true };
	const auto start = PreviewClock{ 1000, 0 };
	const auto row
		= Listing{ "SyntheticGift-1", "version-1", 1'000'000'001, 1100 };
	PreviewCoordinator firstPreview, secondPreview;
	const auto first = firstPreview.begin(query, start);
	const auto second = secondPreview.begin(query, start);
	assert(first
		&& second
		&& first->identity
		&& second->identity
		   && *first != *second);
	assert(first->readRequest().handle == second->readRequest().handle
		   && first->readRequest().continuation ==
			   second->readRequest().continuation);
	const auto window
		= Window(Catalog{ scope, { row } }, "ordinary-view", "ordinary-next");
	assert(firstPreview.accept(*first, query, window, start));
	OrderPresenter firstReview, secondReview;
	const auto firstQuote
		= firstReview.beginQuote(firstPreview, query, row, start);
	const auto secondQuote
		= secondReview.beginQuote(firstPreview, query, row, start);
	assert(firstQuote
		&& secondQuote
		   && firstQuote->view == secondQuote->view);
	assert(firstQuote->identity
		&& secondQuote->identity
		   && *firstQuote != *secondQuote);
	assert(firstQuote->readRequest().handle ==
			   secondQuote->readRequest().handle
		   && firstQuote->readRequest().gift ==
			   secondQuote->readRequest().gift
		   && firstQuote->readRequest().version ==
			   secondQuote->readRequest().version);
	const auto more = firstPreview.next(query, start);
	assert(more && more->identity && more->identity != first->identity);
	OrderPresenter firstStatus, secondStatus;
	const auto firstOrder
		= firstStatus.beginStatus(query, "ordinary-order", start);
	const auto secondOrder
		= secondStatus.beginStatus(query, "ordinary-order", start);
	assert(firstOrder
		&& secondOrder
		&& firstOrder->identity
		   && secondOrder->identity
		&& *firstOrder != *secondOrder);
	assert(firstOrder->readRequest().order ==
		   secondOrder->readRequest().order);
	const auto recoveryQuery = RecoveryQuery{
		.scope = scope,
		.session = 11,
		.enabled = true,
		.unlocked = true
	};
	RecoveryCoordinator firstRecovery, secondRecovery;
	const auto firstScan = firstRecovery.begin(recoveryQuery, start);
	const auto secondScan = secondRecovery.begin(recoveryQuery, start);
	assert(firstScan
		&& secondScan
		&& firstScan->identity
		   && secondScan->identity
		&& *firstScan != *secondScan);
	assert(firstScan->readRequest().continuation ==
		   secondScan->readRequest().continuation);
}

void CheckRecovery() {
	const auto scope = Scope{ 123, 456 };
	const auto query = RecoveryQuery{
		.scope = scope,
		.session = 11,
		.enabled = true,
		.unlocked = true
	};
	const auto changed = RecoveryQuery{ .scope = { 124, 456 },
										.session = 12,
										.enabled = true,
										.unlocked = true };
	const auto first = RecoveryItem{ "order-01", Status::Intent, 0 };
	const auto second = RecoveryItem{ "order-02", Status::Uncertain, 1 };
	const auto third = RecoveryItem{ "order-03", Status::Paid, 2 };
	const auto start = PreviewClock{ 1000, 0 };
	RecoveryCoordinator recovery;
	assert(!recovery.begin(RecoveryQuery{ scope, 11 }, start));
	const auto root = recovery.begin(query, start);
	assert(root && root->readRequest().continuation.empty());
	assert(recovery.visible(query, start)->phase == RecoveryPhase::Loading);
	assert(!recovery.next(query, start));
	assert(recovery.accept(
						   *root,
						   query,
						   { scope, { first }, "recovery-1", false },
						   { 1000, 1 }));
	assert(recovery.visible(query, { 1000, 2 })->phase ==
		   RecoveryPhase::Partial);
	assert(recovery.selected(query, first.order, { 1000, 2 })
			   ->readRequest()
			   .order == first.order);
	const auto next = recovery.next(query, { 1000, 3 });
	assert(next && next->readRequest().continuation == "recovery-1");
	assert(recovery.visible(query, { 1000, 4 })->phase ==
		   RecoveryPhase::Loading);
	assert(!recovery.next(query, { 1000, 4 }));
	assert(recovery.accept(
						   *next,
						   query,
						   { scope, { second }, "recovery-2", false },
						   { 1000, 5 }));
	const auto last = recovery.next(query, { 1000, 6 });
	assert(last && last->readRequest().continuation == "recovery-2");
	assert(recovery.accept(
						   *last,
						   query,
						   { scope, { third }, {}, true },
						   { 1000, 7 }));
	const auto complete = recovery.visible(query, { 1000, 8 });
	assert(complete
		&& complete->phase == RecoveryPhase::Complete
		   && complete->items.size() == 3);
	assert(complete->items[0].order == first.order
		   && complete->items[1].order == second.order
		   && complete->items[2].order == third.order);
	const auto selected = recovery.selected(query, third.order, { 1000, 8 });
	assert(selected
		&& selected->query == query
		   && selected->item.status == Status::Paid
		   && selected->item.revision == 2
		   && selected->readRequest().order == third.order);
	assert(!recovery.selected(query, "not-in-list", { 1000, 8 }));
	assert(!recovery.next(query, { 1000, 8 })
		   && !recovery.takeClosedContinuation());
	const auto empty = recovery.begin(query, start);
	assert(empty
		&& recovery.accept(
									*empty,
									query,
									{ scope, {}, {}, true },
									{ 1000, 1 }));
	const auto emptyView = recovery.visible(query, { 1000, 2 });
	assert(emptyView
		&& emptyView->phase == RecoveryPhase::Complete
		   && emptyView->items.empty());
	const auto failed = recovery.begin(query, start);
	assert(failed);
	recovery.fail(*failed, query, { 1000, 1 });
	assert(recovery.visible(query, { 1000, 2 })->phase ==
		   RecoveryPhase::Unavailable);
	assert(!recovery.selected(query, first.order, { 1000, 2 }));
	const auto closing = recovery.begin(query, start);
	assert(closing
		   && recovery.accept(
						   *closing,
						   query,
						   { scope, { first }, "scope-close", false },
						   { 1000, 1 }));
	assert(!recovery.visible(changed, { 1000, 2 }));
	assert(!recovery.begin(changed, { 1000, 2 }));
	const auto closed = recovery.takeClosedContinuation();
	assert(closed
		&& closed->scope == scope
		   && closed->continuation == "scope-close");
	assert(!recovery.takeClosedContinuation());
	const auto switchRoot = recovery.begin(changed, { 1000, 2 });
	assert(switchRoot
		   && recovery.accept(
						   *switchRoot,
						   changed,
						   { changed.scope, {}, {}, true },
						   { 1000, 3 }));
	assert(recovery.visible(changed, { 1000, 4 })->items.empty());
	const auto cancelling = recovery.begin(query, start);
	assert(cancelling
		   && recovery.accept(
						   *cancelling,
						   query,
						   { scope, { first }, "cancel-close", false },
						   { 1000, 1 }));
	const auto pending = recovery.next(query, { 1000, 2 });
	assert(pending);
	recovery.cancel();
	assert(!recovery.visible(query, { 1000, 3 }));
	const auto cancelled = recovery.takeClosedContinuation();
	assert(cancelled
		&& cancelled->scope == scope
		   && cancelled->continuation == "cancel-close");
	const auto partial = recovery.begin(query, start);
	assert(partial
		   && recovery.accept(
						   *partial,
						   query,
						   { scope, { first }, "failure-close", false },
						   { 1000, 1 }));
	const auto unavailable = recovery.next(query, { 1000, 2 });
	assert(unavailable);
	recovery.fail(*unavailable, query, { 1000, 3 });
	const auto failure = recovery.visible(query, { 1000, 4 });
	assert(failure
		&& failure->phase == RecoveryPhase::Unavailable
		   && failure->items.empty());
	const auto failedClose = recovery.takeClosedContinuation();
	assert(failedClose
		&& failedClose->scope == scope
		   && failedClose->continuation == "failure-close");
	const auto timeout = recovery.begin(query, start);
	assert(timeout
		&& recovery.visible(query, { 1005, 5000 })->phase ==
						  RecoveryPhase::Unavailable);
	assert(!recovery.selected(query, first.order, { 1005, 5000 }));
	assert(!recovery.takeClosedContinuation());
	auto page = recovery.begin(query, start);
	for (auto i = 0; i != 20; ++i) {
		assert(page);
		const auto order = "page-order-" + std::to_string(100 + i);
		const auto continuation = "page-cont-" + std::to_string(i);
		const auto item = RecoveryItem{ order, Status::Paid, 2 };
		auto currentPage
			= RecoveryPage{ scope, { item }, continuation, false };
		const auto pageClock = PreviewClock{ 1000, i * 2 + 1 };
		assert(
			recovery.accept(*page, query, std::move(currentPage), pageClock));
		if (i != 19) {
			page = recovery.next(query, { 1000, i * 2 + 2 });
			assert(page && page->readRequest().continuation == continuation);
		}
	}
	const auto limited = recovery.visible(query, { 1000, 40 });
	assert(limited
		&& limited->phase == RecoveryPhase::Limited
		   && limited->items.size() == 20);
	assert(!recovery.next(query, { 1000, 40 }));
	const auto capClose = recovery.takeClosedContinuation();
	assert(capClose
		&& capClose->scope == scope
		   && capClose->continuation == "page-cont-19");
	const auto lease = recovery.begin(query, start);
	assert(lease
		   && recovery.accept(
						   *lease,
						   query,
						   { scope, { first }, "lease-close", false },
						   { 1000, 1 }));
	const auto leasedSelection
		= recovery.selected(query, first.order, { 1000, 2 });
	assert(leasedSelection
		&& recovery.matchesSelection(*leasedSelection, query, { 1000, 2 }));
	assert(!recovery.matchesSelection(
									  *leasedSelection,
									  query,
									  { 1120, 120000 }));
	const auto expired = recovery.visible(query, { 1120, 120000 });
	assert(expired
		&& expired->phase == RecoveryPhase::Unavailable
		   && expired->items.empty());
	const auto expiredClose = recovery.takeClosedContinuation();
	assert(expiredClose
		&& expiredClose->scope == scope
		   && expiredClose->continuation == "lease-close");
}

void CheckRecoveredStatus() {
	const auto scope = Scope{ 123, 456 };
	const auto current = PreviewQuery{ .scope = scope,
									   .session = 11,
									   .recipientSession = 11,
									   .selfRecipient = true };
	const auto query = RecoveryQuery{
		.scope = scope,
		.session = 11,
		.enabled = true,
		.unlocked = true
	};
	const auto start = PreviewClock{ 1000, 0 };
	const auto quote = Quote{
		scope,      { "SyntheticGift-1", "version-1", 1000000001, 1120 },
		"order-03", 23,
		1000000024, 1050
	};
	const auto summary = RecoveryItem{ quote.order, Status::Paid, 2 };
	const auto intent = OrderStatusSnapshot{
		scope, quote.order, Status::Intent, false, quote, Progress{}, 0
	};
	const auto paid = OrderStatusSnapshot{
		scope,
		quote.order,
		Status::Paid,
		false,
		quote,
		Progress{ Status::Paid, "local-submit", "payment-paid" },
		2
	};
	const auto delivered = OrderStatusSnapshot{
		scope, quote.order, Status::Delivered, true, {}, {}, 4
	};
	PreviewCoordinator preview;
	RecoveryCoordinator recovery;
	const auto root = recovery.begin(query, start);
	assert(root
		&& recovery.accept(
								   *root,
								   query,
								   { scope, { summary }, {}, true },
								   start));
	const auto selected = recovery.selected(query, quote.order, start);
	assert(selected && selected->item.status == Status::Paid);
	OrderPresenter presenter;
	const auto first = presenter.beginRecoveredStatus(
		current,
		query,
		recovery,
		*selected,
		start);
	assert(first && first->readRequest().order == quote.order);
	recovery.cancel();
	assert(!recovery.matchesSelection(*selected, query, start));
	const auto pending = presenter.visible(preview, current, start, query);
	assert(pending
		&& pending->statusRefreshing
		&& pending->statusOnly()
		   && !pending->status
		&& pending->total.empty());
	CheckPanel(*pending, false);
	assert(presenter.acceptStatus(*first, current, intent, start, query) ==
		   StatusAcceptance::Ignored);
	const auto stale = presenter.visible(preview, current, start, query);
	assert(stale
		&& !stale->statusRefreshing
		&& stale->statusOnly()
		   && stale->statusUnavailable
		&& !stale->status);
	const auto currentRead
		= presenter.beginStatus(current, quote.order, start, query);
	assert(currentRead
		   && presenter.acceptStatus(
								  *currentRead,
								  current,
								  paid,
								  start,
								  query) == StatusAcceptance::Accepted);
	const auto currentPaid
		= presenter.visible(preview, current, start, query);
	assert(currentPaid
		&& currentPaid->status == Status::Paid
		   && !currentPaid->statusUnavailable
		   && !currentPaid->statusRefreshing
		&& currentPaid->purpose == OrderPresentationPurpose::RecordedTerms);
	CheckPanel(*currentPaid, false);
	CheckPanel(*currentPaid, true);
	assert(CompatibleRecoveryStatus(Status::Intent, Status::Cancelled));
	assert(CompatibleRecoveryStatus(Status::Uncertain, Status::Paid));
	assert(CompatibleRecoveryStatus(Status::Paid, Status::Delivered));
	assert(CompatibleRecoveryStatus(Status::Paid, Status::Refunded));
	assert(!CompatibleRecoveryStatus(Status::Uncertain, Status::Cancelled));
	assert(!CompatibleRecoveryStatus(Status::Paid, Status::Cancelled));
	const auto delayed
		= presenter.beginStatus(current, quote.order, { 1001, 1000 }, query);
	assert(delayed);
	const auto checkingPaid
		= presenter.visible(preview, current, { 1001, 1001 }, query);
	assert(checkingPaid
		&& checkingPaid->status == Status::Paid
		   && checkingPaid->statusRefreshing
		   && !checkingPaid->statusUnavailable);
	CheckPanel(*checkingPaid, false);
	CheckPanel(*checkingPaid, true);
	const auto timeout
		= presenter.visible(preview, current, { 1006, 6000 }, query);
	assert(timeout
		&& timeout->status == Status::Paid
		   && timeout->statusUnavailable
		&& !timeout->statusRefreshing);
	const auto refreshed
		= presenter.beginStatus(current, quote.order, { 1006, 6001 }, query);
	assert(refreshed
		&& presenter.acceptStatus(
											   *refreshed,
											   current,
											   delivered,
											   { 1006, 6002 },
											   query) ==
							StatusAcceptance::Accepted);
	const auto terminal
		= presenter.visible(preview, current, { 1006, 6003 }, query);
	assert(terminal
		&& terminal->statusOnly()
		   && terminal->status == Status::Delivered
		   && !terminal->statusUnavailable
		&& !terminal->statusRefreshing
		   && terminal->total.empty());
	const auto refresh
		= presenter.beginStatus(current, quote.order, { 1007, 7000 }, query);
	assert(refresh);
	const auto checkingTerminal
		= presenter.visible(preview, current, { 1007, 7000 }, query);
	assert(
		checkingTerminal
			&& checkingTerminal->status == Status::Delivered
			&& checkingTerminal->statusOnly()
			&& checkingTerminal->statusRefreshing);
	CheckPanel(*checkingTerminal, true);
	auto locked = query;
	locked.unlocked = false;
	assert(!presenter.visible(preview, current, { 1007, 7001 }, locked));
	assert(!presenter.visible(preview, current, { 1007, 7002 }, query));
	OrderPresenter lockedPresenter;
	const auto reopenClock = PreviewClock{ 1008, 8000 };
	const auto reopenedScan = recovery.begin(query, reopenClock);
	assert(reopenedScan
		   && recovery.accept(
						   *reopenedScan,
						   query,
						   { scope, { summary }, {}, true },
						   reopenClock));
	const auto selectedAgain
		= recovery.selected(query, quote.order, reopenClock);
	assert(selectedAgain
		&& selectedAgain->scan != selected->scan
		   && !recovery.matchesSelection(*selected, query, reopenClock)
		   && recovery.matchesSelection(*selectedAgain, query, reopenClock));
	assert(!lockedPresenter.beginRecoveredStatus(
		current,
		locked,
		recovery,
		*selectedAgain,
		reopenClock));
	assert(!lockedPresenter.visible(preview, current, reopenClock, locked));
	const auto reopen = lockedPresenter.beginRecoveredStatus(
		current,
		query,
		recovery,
		*selectedAgain,
		reopenClock);
	assert(reopen && !lockedPresenter.visible(preview, current, reopenClock));
	assert(!lockedPresenter.visible(preview, current, reopenClock, query));
	OrderPresenter history;
	assert(history.restore(current, quote, *paid.progress, { 1120, 120000 }));
	assert(history.beginStatus(current, quote.order, { 1121, 121000 }));
	const auto rollover = history.visible(preview, current, { 1120, 121001 });
	assert(rollover
		&& rollover->status == Status::Paid
		   && rollover->statusUnavailable);
	const auto reread
		= history.beginStatus(current, quote.order, { 1122, 122000 });
	assert(reread
		&& history.acceptStatus(*reread, current, paid, { 1122, 122001 }) ==
			   StatusAcceptance::Ignored);
	assert(!history.visible(preview, current, { 1122, 122002 })
				->statusUnavailable);
}

} // namespace

int main(int argc, char **argv) {
	QApplication app(argc, argv);
	assert(QApplication::platformName() == QStringLiteral("offscreen"));
	const auto scope = Scope{ 123, 456 };
	const auto q = PreviewQuery{ .scope = scope,
								 .session = 11,
								 .recipientSession = 11,
								 .selfRecipient = true,
								 .sort = 1 };
	const auto statusClock = PreviewClock{ 1120, 120000 };
	const auto row
		= Listing{ "SyntheticGift-1", "version-1", 1'000'000'001, 1120 };
	const auto catalog = Catalog{ scope, { row } };
	const auto start = PreviewClock{ 1000, 0 };
	assert(AllowedPreview(q));
	for (auto bad :
		 { PreviewQuery{ q.scope, 11, 12, true },
		   PreviewQuery{ q.scope, 11, 11, false },
		   PreviewQuery{ q.scope, 11, 11, true, true },
		   PreviewQuery{ q.scope, 11, 11, true, false, true },
		   PreviewQuery{ q.scope, 11, 11, true, false, false, false, true },
		   PreviewQuery{ q.scope, 11, 11, true, false, false, false, false,
						 true } }) {
		assert(!AllowedPreview(bad));
	}
	PreviewCoordinator model;
	assert(ShouldOpenPreview(true, nullptr, q, start));
	assert(!ShouldOpenPreview(false, nullptr, q, start));
	const auto first = model.begin(q, start);
	assert(first && model.pending(q, start));
	assert(!ShouldOpenPreview(false, &model, q, start));
	const auto second = model.begin(q, start);
	assert(second && second->generation > first->generation);
	bool rejectedOld = false;
	bool acceptedNew = false;
	QObject context;
	QTimer::singleShot(
		0,
		&context,
		[&] {
		rejectedOld = !model.accept(*first, q, Window(catalog), { 1000, 1 });
	});
	QTimer::singleShot(
		0,
		&context,
		[&] {
		acceptedNew = model.accept(*second, q, Window(catalog), { 1000, 2 });
	});
	FlushEvents();
	assert(rejectedOld && acceptedNew);
	assert(ShouldOpenPreview(false, &model, q, { 1000, 3 }));
	assert(!model.accept(*second, q, Window(catalog), { 1000, 4 }));
	assert(model.visible(q, { 1000, 5 }));
	const auto changedFilter
		= PreviewQuery{ q.scope, 11,   11,    true,  false,
					  false,   true, false, false, 1 };
	assert(!model.visible(changedFilter, { 1000, 6 }));
	assert(!model.visible(q, { 1000, 7 }));
	CheckClosed(model, scope, "handle-1");
	assert(ShouldOpenPreview(true, &model, q, { 1000, 8 }));
	const auto changedAccount
		= PreviewQuery{ { 124, 456 }, 12,    12,    true,  false,
					  false,        false, false, false, 1 };
	const auto sameAccountNewSession
		= PreviewQuery{ q.scope, 12,    12,    true,  false,
					  false,   false, false, false, 1 };
	for (auto changed : { changedAccount, sameAccountNewSession,
						  PreviewQuery{ { 123, 457 },
										11,
										11,
										true,
										false,
										false,
										false,
										false,
										false,
										1 } }) {
		const auto ticket = model.begin(q, start);
		assert(ticket);
		assert(
			!model.accept(*ticket, changed, Window(catalog), { 1000, 10 }));
		assert(!model.visible(q, { 1000, 11 }));
	}
	const auto pending = model.begin(q, start);
	assert(pending && model.pending(q, { 1004, 4999 }));
	assert(!model.accept(*pending, q, Window(catalog), { 1005, 5000 }));
	const auto failed = model.begin(q, start);
	assert(failed);
	model.fail(*failed);
	assert(!model.pending(q, { 1000, 1 }));
	const auto cancelled = model.begin(q, start);
	assert(cancelled);
	model.cancel();
	assert(!model.accept(*cancelled, q, Window(catalog), { 1000, 1 }));
	const auto timer = model.begin(q, start);
	assert(timer && model.accept(*timer, q, Window(catalog), { 1000, 0 }));
	assert(model.visible(q, { 1118, 118999 }));
	assert(!model.visible(q, { 1119, 119000 }));
	CheckClosed(model, scope, "handle-1");
	const auto corrected = model.begin(q, start);
	assert(corrected
		   && model.accept(*corrected, q, Window(catalog), { 1000, 0 }));
	assert(model.visible(q, { 1002, 2000 }));
	assert(!model.visible(q, { 1001, 3000 }));
	CheckClosed(model, scope, "handle-1");
	const auto suspended = model.begin(q, start);
	assert(suspended
		   && model.accept(*suspended, q, Window(catalog), { 1000, 0 }));
	assert(!model.visible(q, { 1000, 3000 }));
	CheckClosed(model, scope, "handle-1");
	const auto wallJump = model.begin(q, start);
	assert(wallJump
		   && model.accept(*wallJump, q, Window(catalog), { 1000, 0 }));
	assert(!model.visible(q, { 1120, 100 }));
	CheckClosed(model, scope, "handle-1");
	assert(!model.begin(q, { -1, 0 }));
	const auto wrongScope = model.begin(q, start);
	assert(wrongScope
		   && !model.accept(
						 *wrongScope,
						 q,
						 Window({ { 124, 456 }, { row } }),
						 { 1000, 1 }));
	const auto invalidRows = model.begin(q, start);
	assert(invalidRows
		   && !model.accept(
						 *invalidRows,
						 q,
						 Window({ scope, { row, row } }),
						 { 1000, 1 }));
	bool closedCallback = false;
	{
		auto owner = std::make_unique<QObject>();
		auto body = std::make_shared<PreviewCoordinator>();
		const auto request = body->begin(q, start);
		assert(request);
		QTimer::singleShot(
			0,
			owner.get(),
			[&, body, request] {
			closedCallback
				= body->accept(*request, q, Window(catalog), start);
		});
		owner.reset();
	}
	FlushEvents();
	assert(!closedCallback);

	PreviewCoordinator pages;
	const auto makeRows = [&](int offset, int count) {
		auto page = Catalog{ scope, {} };
		for (auto i = offset; i < offset + count; ++i) {
			page.rows.push_back({ "Gift-" + std::to_string(i),
				"version-" + std::to_string(i),
				1'000'000'001, 1120 });
		}
		return page;
	};
	auto page = pages.begin(q, start);
	assert(page
		   && pages.accept(
						*page,
						q,
						Window({ scope, {} }, "page-handle", "token-0"),
						start));
	assert(pages.visible(q, start) && pages.visible(q, start)->rows.empty());
	assert(ShouldOpenPreview(false, &pages, q, start) && pages.hasMore());
	page = pages.next(q, { 1000, 1 });
	assert(page
		&& page->handle == "page-handle"
		   && page->continuation == "token-0");
	assert(!pages.next(q, { 1000, 1 }));
	assert(pages.accept(
						*page,
						q,
						Window(makeRows(0, 100), "page-handle", "token-1"),
						{ 1000, 2 }));
	page = pages.next(q, { 1000, 3 });
	assert(page
		   && pages.accept(
						*page,
						q,
						Window(makeRows(100, 100), "page-handle", "token-2"),
						{ 1000, 4 }));
	page = pages.next(q, { 1000, 5 });
	assert(page
		   && pages.accept(
						*page,
						q,
						Window(makeRows(200, 50), "page-handle"),
						{ 1000, 6 }));
	assert(pages.visible(q, { 1000, 7 })->rows.size() == 250
		   && pages.complete()
		&& !pages.hasMore()
		&& !pages.capped());
	assert(!pages.next(q, { 1000, 8 }));
	pages.cancel();
	CheckClosed(pages, scope, "page-handle");
	for (auto badWindow :
		 { Window(makeRows(0, 1), "handle-test", "next"),
		   Window(makeRows(1, 1), "different-handle", "later"),
		   Window(makeRows(1, 1), "handle-test", "next"),
		   CatalogWindow{ makeRows(1, 1), "handle-test", "bad", true,
						  false } }) {
		page = pages.begin(q, start);
		assert(page
			   && pages.accept(
							*page,
							q,
							Window(makeRows(0, 1), "handle-test", "next"),
							start));
		page = pages.next(q, { 1000, 1 });
		assert(page
			   && !pages.accept(*page, q, std::move(badWindow), { 1000, 2 }));
		assert(!pages.visible(q, { 1000, 3 }));
		CheckClosed(pages, scope, "handle-test");
	}
	page = pages.begin(q, start);
	assert(page
		&& pages.accept(
								*page,
								q,
								Window(makeRows(0, 1), "handle-test", "next"),
								start));
	const auto latePage = pages.next(q, { 1000, 1 });
	assert(latePage);
	pages.fail(*latePage);
	assert(!pages.accept(
						 *latePage,
						 q,
						 Window(makeRows(1, 1), "handle-test"),
						 { 1000, 3 }));
	assert(!pages.visible(q, { 1000, 4 }));
	CheckClosed(pages, scope, "handle-test");
	page = pages.begin(q, start);
	assert(page
		   && pages.accept(
			   *page,
			   q,
			   CatalogWindow{ { scope, {} }, "cap-handle", {}, false, true },
			   start));
	assert(pages.capped() && !pages.complete() && !pages.hasMore());
	pages.cancel();
	assert(!pages.begin(q, start));
	pages.cancel();
	CheckClosed(pages, scope, "cap-handle");
	page = pages.begin(q, start);
	assert(
		page
		&& pages.accept(
			*page,
			q,
			Window({ scope, {} }, "empty-handle"),
			start));
	assert(!ShouldOpenPreview(false, &pages, q, start)
		   && ShouldOpenPreview(true, &pages, q, start));
	assert(!pages.begin(changedAccount, start));
	assert(!pages.begin(q, start));
	CheckClosed(pages, scope, "empty-handle");
	const auto changedPage = pages.begin(changedAccount, start);
	assert(changedPage
		   && pages.accept(
						*changedPage,
						changedAccount,
						Window({ changedAccount.scope, {} }, "other-handle"),
						start));
	pages.cancel();
	pages.cancel();
	assert(!pages.begin(q, start));
	CheckClosed(pages, changedAccount.scope, "other-handle");
	page = pages.begin(q, start);
	assert(page
		   && pages.accept(
						*page,
						q,
						Window(makeRows(0, 1), "expiry-handle", "next"),
						start));
	page = pages.next(q, { 1117, 117000 });
	assert(page
		   && !pages.accept(
						 *page,
						 q,
						 Window(makeRows(1, 1), "expiry-handle"),
						 { 1119, 119000 }));
	assert(!pages.visible(q, { 1119, 119000 }));
	CheckClosed(pages, scope, "expiry-handle");

	const auto phases = { OpeningPhase::Pending, OpeningPhase::Available,
						  OpeningPhase::Empty, OpeningPhase::Failed,
						  OpeningPhase::Disabled };
	for (auto native : phases)
		for (auto provider : phases) {
			const auto decision = DecideOpening(native, provider);
			if (native == OpeningPhase::Available)
				assert(decision == OpeningAction::Native);
			else if (provider == OpeningPhase::Available)
				assert(decision == OpeningAction::Provider);
			else if (native == OpeningPhase::Pending
					 || provider == OpeningPhase::Pending)
				assert(decision == OpeningAction::Wait);
			else
				assert(decision == OpeningAction::Nothing);
		}
	auto opening = std::make_shared<OpeningCompletion>();
	assert(opening->updateNative(OpeningPhase::Failed) ==
		   OpeningAction::Wait);
	assert(opening->updateProvider(OpeningPhase::Available) ==
		   OpeningAction::Provider);
	assert(opening->finish() && !opening->finish());
	assert(opening->updateNative(OpeningPhase::Available) ==
		   OpeningAction::Wait);
	int opened = 0;
	{
		auto owner = std::make_unique<QObject>();
		auto state = std::make_shared<OpeningCompletion>();
		const auto completion = [&, state] {
			if (state->finish()) {
				owner.reset();
				++opened;
			}
		};
		QTimer::singleShot(0, owner.get(), completion);
		QTimer::singleShot(0, owner.get(), completion);
		FlushEvents();
		assert(opened == 1 && !owner);
	}

	const auto good = model.begin(q, start);
	assert(good && model.accept(*good, q, Window(catalog), start));
	const auto quote
		= Quote{ scope, row, "order-1", 23, 1'000'000'024, 1050 };
	OrderPresenter presenter;
	assert(ReviewQuote(presenter, model, q, quote, { 1000, 1 }));
	const auto review = presenter.visible(model, q, { 1000, 2 });
	assert(review
		&& !review->status
		   && review->purpose == OrderPresentationPurpose::QuoteReview
		   && review->price == "1.000000001"
		&& review->fee == "0.000000023"
		   && review->total == "1.000000024");
	assert(review->order == quote.order
		&& review->recipient == "123"
		&& review->gift == row.gift
		&& review->deadline == quote.expiresAt);
	CheckPanel(*review, false);
	CheckPanel(*review, true);
	auto longIdentity = *review;
	longIdentity.gift = std::string(128, 'A');
	longIdentity.recipient
		= std::to_string(std::numeric_limits<std::uint64_t>::max());
	CheckPanel(longIdentity, true);
	assert(!presenter.visible(model, changedAccount, { 1000, 3 }));
	assert(!presenter.visible(model, q, { 1000, 4 }));
	auto changedQuote = quote;
	changedQuote.total++;
	assert(!ReviewQuote(presenter, model, q, changedQuote, { 1000, 5 }));
	assert(ReviewQuote(presenter, model, q, quote, { 1000, 6 }));
	assert(!presenter.visible(model, q, { 1050, 50000 }));
	{
		PreviewCoordinator quoteModel;
		OrderPresenter quotePresenter;
		const auto otherRow
			= Listing{ "SyntheticGift-2", "version-2", 1'000'000'002, 1120 };
		const auto otherQuote
			= Quote{ scope, otherRow, "order-2", 23, 1'000'000'025, 1050 };
		const auto bothRows = Catalog{ scope, { row, otherRow } };
		const auto opening = quoteModel.begin(q, start);
		assert(opening
			   && quoteModel.accept(
								 *opening,
								 q,
								 Window(bothRows, "quote-handle"),
								 start));
		assert(!quotePresenter.review(quoteModel, q, quote, start));
		const auto oldQuoteRequest
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 1 });
		const auto newQuoteRequest
			= quotePresenter.beginQuote(quoteModel, q, otherRow, { 1000, 2 });
		assert(oldQuoteRequest
			   && oldQuoteRequest->readRequest().handle == "quote-handle"
			   && oldQuoteRequest->readRequest().gift == row.gift
			   && oldQuoteRequest->readRequest().version == row.version);
		assert(newQuoteRequest
			   && newQuoteRequest->readRequest().handle == "quote-handle"
			   && newQuoteRequest->readRequest().gift == otherRow.gift
			   && newQuoteRequest->readRequest().version == otherRow.version);
		assert(oldQuoteRequest
			&& newQuoteRequest
			   && newQuoteRequest->generation > oldQuoteRequest->generation);
		quotePresenter.cancelQuote(*oldQuoteRequest);
		bool oldRejected = false;
		bool newAccepted = false;
		QObject quoteContext;
		QTimer::singleShot(
			0,
			&quoteContext,
			[&] {
			oldRejected = !quotePresenter.acceptQuote(
				quoteModel,
				*oldQuoteRequest,
				q,
				quote,
				{ 1000, 3 });
		});
		QTimer::singleShot(
			0,
			&quoteContext,
			[&] {
			newAccepted = quotePresenter.acceptQuote(
				quoteModel,
				*newQuoteRequest,
				q,
				otherQuote,
				{ 1000, 4 });
		});
		FlushEvents();
		assert(oldRejected && newAccepted);
		assert(!quotePresenter.acceptQuote(
										   quoteModel,
										   *newQuoteRequest,
										   q,
										   otherQuote,
										   { 1000, 5 }));
		assert(quotePresenter.visible(quoteModel, q, { 1000, 6 })->order ==
			   otherQuote.order);
		const auto canceled
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 7 });
		assert(canceled);
		quotePresenter.cancelQuote(*canceled);
		assert(!quotePresenter.acceptQuote(
										   quoteModel,
										   *canceled,
										   q,
										   quote,
										   { 1000, 8 }));
		const auto mismatch
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 9 });
		assert(mismatch
			   && !quotePresenter.acceptQuote(
										   quoteModel,
										   *mismatch,
										   q,
										   otherQuote,
										   { 1000, 10 }));
		assert(!quotePresenter.acceptQuote(
										   quoteModel,
										   *mismatch,
										   q,
										   quote,
										   { 1000, 11 }));
		const auto scoped
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 12 });
		assert(scoped
			&& !quotePresenter.acceptQuote(
													 quoteModel,
													 *scoped,
													 changedAccount,
													 quote,
													 { 1000, 13 }));
		assert(!quotePresenter.visible(quoteModel, q, { 1000, 14 }));
		const auto pendingQuote
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 15 });
		assert(pendingQuote);
		assert(!quoteModel.begin(q, { 1000, 16 }));
		CheckClosed(quoteModel, scope, "quote-handle");
		const auto reopened = quoteModel.begin(q, { 1000, 16 });
		assert(reopened
			   && quoteModel.accept(
								 *reopened,
								 q,
								 Window(bothRows, "quote-new-handle"),
								 { 1000, 16 }));
		assert(!quotePresenter.acceptQuote(
										   quoteModel,
										   *pendingQuote,
										   q,
										   quote,
										   { 1000, 17 }));
		const auto freshQuoteRequest
			= quotePresenter.beginQuote(quoteModel, q, row, { 1000, 18 });
		assert(freshQuoteRequest
			   && freshQuoteRequest->readRequest().handle ==
				   "quote-new-handle"
			   && freshQuoteRequest->readRequest().gift == row.gift
			   && freshQuoteRequest->readRequest().version == row.version);
		assert(freshQuoteRequest);
		assert(!quotePresenter.acceptQuote(
										   quoteModel,
										   *pendingQuote,
										   q,
										   quote,
										   { 1000, 19 }));
		assert(quotePresenter.acceptQuote(
										  quoteModel,
										  *freshQuoteRequest,
										  q,
										  quote,
										  { 1000, 20 }));
		assert(quotePresenter.visible(quoteModel, q, { 1000, 21 })->order ==
			   quote.order);
		assert(quotePresenter.restore(
			q,
			quote,
			{ Status::Paid, "local-submit", "payment-paid" },
			statusClock));
		assert(!quotePresenter.beginQuote(
										  quoteModel,
										  q,
										  otherRow,
										  { 1000, 22 }));
		assert(quotePresenter.visible(quoteModel, q, { 1000, 23 })->status ==
			   Status::Paid);
	}

	{
		PreviewCoordinator pendingCatalog;
		OrderPresenter pendingPresenter;
		const auto opening = pendingCatalog.begin(q, start);
		assert(opening
			   && pendingCatalog.accept(
				   *opening,
				   q,
				   Window(catalog, "pending-quote"),
				   start));
		const auto delayed = pendingPresenter.beginQuote(
														 pendingCatalog,
														 q,
														 row,
														 { 1001, 1000 });
		assert(delayed
			&& !pendingPresenter.visible(pendingCatalog, q, { 1005, 5999 }));
		assert(!pendingPresenter.acceptQuote(
											 pendingCatalog,
											 *delayed,
											 q,
											 quote,
											 { 1006, 6000 }));
		assert(pendingCatalog.visible(q, { 1006, 6000 }));
		assert(!pendingCatalog.takeClosedView());
		const auto retry = pendingPresenter.beginQuote(
													   pendingCatalog,
													   q,
													   row,
													   { 1006, 6001 });
		assert(retry
			&& pendingPresenter.acceptQuote(
											pendingCatalog,
											*retry,
											q,
											quote,
											{ 1007, 7000 }));
		const auto reviewAfterReadDeadline
			= pendingPresenter.visible(pendingCatalog, q, { 1013, 13000 });
		assert(reviewAfterReadDeadline
			   && reviewAfterReadDeadline->order == quote.order
			   && reviewAfterReadDeadline->purpose ==
				   OrderPresentationPurpose::QuoteReview);
		const auto corrected = pendingPresenter.beginQuote(
			pendingCatalog,
			q,
			row,
			{ 1014, 14000 });
		assert(corrected
			&& !pendingPresenter.visible(pendingCatalog, q, { 1013, 14001 }));
		assert(pendingCatalog.visible(q, { 1014, 14002 }));
		const auto invalidClock = pendingPresenter.beginQuote(
			pendingCatalog,
			q,
			row,
			{ 1015, 15000 });
		assert(invalidClock
			&& !pendingPresenter.acceptQuote(
											 pendingCatalog,
											 *invalidClock,
											 q,
											 quote,
											 { -1, 15001 }));
		assert(pendingCatalog.visible(q, { 1015, 15002 }));
		const auto fresh = pendingPresenter.beginQuote(
													   pendingCatalog,
													   q,
													   row,
													   { 1015, 15003 });
		assert(fresh
			&& pendingPresenter.acceptQuote(
											pendingCatalog,
											*fresh,
											q,
											quote,
											{ 1015, 15004 }));
	}

	PreviewCoordinator leaseModel;
	const auto leaseTicket = leaseModel.begin(q, start);
	assert(leaseTicket
		   && leaseModel.accept(
							 *leaseTicket,
							 q,
							 Window(catalog, "lease-handle", "lease-next"),
							 start));
	OrderPresenter leasePresenter;
	assert(ReviewQuote(leasePresenter, leaseModel, q, quote, start));
	const auto firstLease = leaseModel.reviewLease(q, quote, start);
	assert(firstLease && firstLease->deadline == 49000);
	const auto leaseNext = leaseModel.next(q, { 1001, 500 });
	assert(leaseNext
		   && leaseModel.accept(
							 *leaseNext,
							 q,
							 Window({ scope, {} }, "lease-handle"),
							 { 1001, 500 }));
	const auto tightened = leaseModel.reviewLease(q, quote, { 1001, 500 });
	assert(tightened
		&& tightened->deadline == 48500
		   && tightened->view == firstLease->view);
	assert(leasePresenter.review(leaseModel, q, quote, { 1001, 1500 }));
	const auto repeated = leaseModel.reviewLease(q, quote, { 1001, 1500 });
	assert(repeated && repeated->deadline == tightened->deadline);
	assert(leasePresenter.visible(leaseModel, q, { 1048, 48499 }));
	assert(!leasePresenter.visible(leaseModel, q, { 1048, 48500 }));
	assert(!leasePresenter.review(leaseModel, q, quote, { 1048, 48500 }));
	assert(leaseModel.visible(
		q,
		{ 1048, 48500 }));
	assert(!leaseModel.begin(q, start));
	CheckClosed(leaseModel, scope, "lease-handle");
	const auto replacement = leaseModel.begin(q, start);
	assert(replacement
		   && leaseModel.accept(*replacement, q, Window(catalog), start));
	assert(ReviewQuote(leasePresenter, leaseModel, q, quote, { 1000, 1 }));
	PreviewCoordinator otherView;
	const auto otherTicket = otherView.begin(q, start);
	assert(otherTicket
		   && otherView.accept(*otherTicket, q, Window(catalog), start));
	assert(!leasePresenter.visible(
		otherView,
		q,
		{ 1000, 2 }));
	assert(ReviewQuote(leasePresenter, leaseModel, q, quote, { 1000, 3 }));
	assert(!leaseModel.begin(q, { 1000, 4 }));
	CheckClosed(leaseModel, scope, "handle-1");
	const auto reopened = leaseModel.begin(q, { 1000, 4 });
	assert(reopened
		   && leaseModel.accept(*reopened, q, Window(catalog), { 1000, 4 }));
	assert(!leasePresenter.visible(leaseModel, q, { 1000, 5 }));
	assert(ReviewQuote(leasePresenter, leaseModel, q, quote, { 1000, 6 }));
	assert(!leasePresenter.visible(
		leaseModel,
		q,
		{ 999, 7 }));
	assert(!leasePresenter.visible(leaseModel, q, { 1000, 8 }));
	CheckClosed(leaseModel, scope, "handle-1");
	assert(leasePresenter.restore(
		q,
		quote,
		{ Status::Paid, "local-submit", "payment-paid" },
		statusClock));
	assert(leasePresenter.visible(leaseModel, q, { 1120, 120000 })->status ==
		   Status::Paid);
	assert(!leasePresenter.visible(
								   leaseModel,
								   sameAccountNewSession,
								   { 1120, 120000 }));
	assert(!leasePresenter.visible(leaseModel, q, { 1120, 120000 }));

	assert(!presenter.restore(changedAccount, quote, {}, statusClock));
	assert(
		!presenter.restore(q, quote, { Status::Paid, {}, {} }, statusClock));
	assert(presenter.restore(q, quote, {}, statusClock));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Intent);
	assert(presenter.observe(
		q,
		Event(quote, EvidenceKind::Submission, "local-submit")));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Uncertain);
	assert(!presenter.observe(
		q,
		Event(quote, EvidenceKind::Cancel, "local-cancel")));
	assert(presenter.observe(
		q,
		Event(
									  quote,
									  EvidenceKind::Payment,
									  "payment-paid",
									  "local-submit",
									  quote.total,
									  "TON")));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Paid);
	CheckPanel(*presenter.visible(model, q, { 1120, 120000 }), true);
	assert(!presenter.observe(
		q,
		Event(
									   quote,
									   EvidenceKind::Delivery,
									   "telegram-delivery",
									   "payment-paid",
									   {},
									   {},
									   "hosted")));
	assert(presenter.observe(
		q,
		Event(
									  quote,
									  EvidenceKind::Delivery,
									  "telegram-delivery",
									  "payment-paid",
									  {},
									  {},
									  "native")));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Delivered);
	assert(!presenter.observe(
		q,
		Event(
									   quote,
									   EvidenceKind::Refund,
									   "refund-refund",
									   "payment-paid",
									   quote.total,
									   "TON")));
	assert(
		!presenter.visible(model, sameAccountNewSession, { 1120, 120000 }));
	assert(presenter.restore(
							 q,
							 quote,
							 { Status::Paid, "local-submit", "payment-paid" },
							 statusClock));
	assert(presenter.observe(
		q,
		Event(
									  quote,
									  EvidenceKind::Refund,
									  "refund-refund",
									  "payment-paid",
									  quote.total,
									  "TON")));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Refunded);
	presenter.clear();
	assert(presenter.restore(q, quote, {}, statusClock));
	assert(presenter.observe(
		q,
		Event(quote, EvidenceKind::Cancel, "local-cancel")));
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Cancelled);
	presenter.clear();
	const auto snapshot = [&](Status status, std::uint64_t revision,
							  Progress progress) {
		return OrderStatusSnapshot{ scope,   quote.order, status,
									false,   quote,       std::move(progress),
									revision };
	};
	auto oldStatus = presenter.beginStatus(q, quote.order, statusClock);
	auto currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(oldStatus && currentStatus);
	assert(presenter.acceptStatus(
								  *oldStatus,
								  q,
								  snapshot(Status::Intent, 0, {}),
								  statusClock) == StatusAcceptance::Ignored);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   snapshot(
						Status::Paid,
						2,
						{ Status::Paid, "local-submit", "payment-paid" }),
			   statusClock) == StatusAcceptance::Accepted);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   snapshot(
						Status::Uncertain,
						1,
						{ Status::Uncertain, "local-submit", {} }),
			   statusClock) == StatusAcceptance::Ignored);
	const auto olderSnapshot = presenter.visible(model, q, { 1120, 120000 });
	assert(olderSnapshot
		&& olderSnapshot->status == Status::Paid
		   && olderSnapshot->statusUnavailable
		   && !olderSnapshot->statusRefreshing);
	CheckPanel(*olderSnapshot, false);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(
		presenter.acceptStatus(
			*currentStatus,
			q,
			snapshot(
					 Status::Delivered,
					 3,
					 { Status::Delivered, "local-submit", "payment-paid" }),
			statusClock) == StatusAcceptance::Accepted);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   snapshot(
						Status::Refunded,
						3,
						{ Status::Refunded, "local-submit", "payment-paid" }),
			   statusClock) == StatusAcceptance::ReconciliationRequired);
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
			   Status::Delivered
		   && presenter.visible(model, q, { 1120, 120000 })
			   ->reconciliationRequired);
	CheckPanel(*presenter.visible(model, q, { 1120, 120000 }), true);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, quote.order, Status::Delivered, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Accepted);
	const auto terminal = presenter.visible(model, q, { 1120, 120000 });
	assert(terminal
		&& terminal->statusOnly()
		   && terminal->order == quote.order
		&& terminal->gift.empty()
		&& terminal->price.empty()
		&& terminal->status == Status::Delivered);
	assert(terminal->reconciliationRequired && !terminal->statusUnavailable);
	CheckPanel(*terminal, false);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   snapshot(
						Status::Paid,
						2,
						{ Status::Paid, "local-submit", "payment-paid" }),
			   statusClock) == StatusAcceptance::Ignored);
	assert(!presenter.visible(model, changedAccount, { 1120, 120000 }));
	assert(!presenter.visible(model, q, { 1120, 120000 }));
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, quote.order, Status::Refunded, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Accepted);
	assert(presenter.visible(model, q, { 1120, 120000 })->statusOnly());
	presenter.clear();
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   snapshot(
						Status::Paid,
						2,
						{ Status::Paid, "local-submit", "payment-paid" }),
			   statusClock) == StatusAcceptance::Accepted);
	currentStatus = presenter.beginStatus(q, quote.order, statusClock);
	assert(
		presenter.acceptStatus(
			*currentStatus,
			q,
			snapshot(
					 Status::Delivered,
					 3,
					 { Status::Delivered, "local-submit", "payment-other" }),
			statusClock) == StatusAcceptance::ReconciliationRequired);
	{
		OrderPresenter retry;
		const auto paid
			= snapshot(
					 Status::Paid,
					 2,
					 { Status::Paid, "local-submit", "payment-paid" });
		assert(retry.restore(q, quote, *paid.progress, statusClock));
		const auto failure = retry.beginStatus(q, quote.order, statusClock);
		assert(failure);
		retry.failStatus(*failure, q, statusClock);
		const auto previous = retry.visible(model, q, { 1120, 120000 });
		assert(previous
			&& previous->status == Status::Paid
			   && previous->statusUnavailable
			   && !previous->reconciliationRequired);
		CheckPanel(*previous, true);
		const auto olderRetry
			= retry.beginStatus(q, quote.order, statusClock);
		const auto newerRetry
			= retry.beginStatus(q, quote.order, statusClock);
		assert(olderRetry && newerRetry);

		assert(retry.acceptStatus(*olderRetry, q, paid, statusClock) ==
			   StatusAcceptance::Ignored);
		assert(retry.visible(model, q, { 1120, 120000 })->statusUnavailable);
		assert(retry.acceptStatus(
				   *newerRetry,
				   q,
				   snapshot(
							Status::Uncertain,
							1,
							{ Status::Uncertain, "local-submit", {} }),
				   statusClock) == StatusAcceptance::Ignored);
		assert(retry.visible(model, q, { 1120, 120000 })->statusUnavailable);
		const auto matching = retry.beginStatus(q, quote.order, statusClock);
		assert(matching
			   && retry.acceptStatus(*matching, q, paid, statusClock) ==
				   StatusAcceptance::Ignored);
		assert(!retry.visible(model, q, { 1120, 120000 })->statusUnavailable);
		const auto secondFailure
			= retry.beginStatus(q, quote.order, statusClock);
		assert(secondFailure);
		retry.failStatus(*secondFailure, q, statusClock);
		const auto advanced = retry.beginStatus(q, quote.order, statusClock);
		assert(advanced
			&& retry.acceptStatus(
				*advanced,
				q,
				snapshot(
					Status::Delivered,
					3,
					{ Status::Delivered, "local-submit",
						"payment-paid" }),
				statusClock) == StatusAcceptance::Accepted);
		const auto delivered = retry.visible(model, q, { 1120, 120000 });
		assert(delivered
			&& delivered->status == Status::Delivered
			   && !delivered->statusUnavailable
			   && !delivered->reconciliationRequired);
	}
	assert(presenter.visible(model, q, { 1120, 120000 })->status ==
		   Status::Paid);

	presenter.clear();
	const auto longOrder = std::string(128, 'Q');
	const auto older = presenter.beginStatus(q, longOrder, statusClock);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(older && currentStatus);
	const auto pendingStatus = presenter.visible(model, q, { 1120, 120000 });
	assert(pendingStatus
		&& pendingStatus->statusOnly()
		   && pendingStatus->order == longOrder
		   && pendingStatus->statusRefreshing
		&& !pendingStatus->status
		   && !pendingStatus->statusUnavailable
		   && !pendingStatus->reconciliationRequired);
	CheckPanel(*pendingStatus, false);
	presenter.failStatus(
		*older,
		q,
		statusClock);
	assert(!presenter.visible(model, q, { 1120, 120000 })->statusUnavailable);
	presenter.failStatus(*currentStatus, q, statusClock);
	const auto unavailable = presenter.visible(model, q, { 1120, 120000 });
	assert(unavailable
		&& unavailable->statusOnly()
		   && unavailable->order == longOrder
		&& !unavailable->status
		   && unavailable->statusUnavailable
		   && !unavailable->reconciliationRequired);
	CheckPanel(*unavailable, true);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, longOrder, Status::Delivered, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Accepted);
	const auto recoveredStatus
		= presenter.visible(model, q, { 1120, 120000 });
	assert(recoveredStatus
		&& recoveredStatus->statusOnly()
		   && recoveredStatus->status == Status::Delivered
		   && !recoveredStatus->statusUnavailable
		   && !recoveredStatus->reconciliationRequired);
	presenter.clear();
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	presenter.failStatus(*currentStatus, q, statusClock);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(presenter.acceptStatus(
								  *currentStatus,
								  q,
		{ changedAccount.scope,
			longOrder,
			Status::Delivered,
			true,
			{},
			{},
			4 },
								  statusClock) ==
		   StatusAcceptance::ReconciliationRequired);
	const auto wrongStatusScope
		= presenter.visible(model, q, { 1120, 120000 });
	assert(wrongStatusScope
		&& wrongStatusScope->order == longOrder
		   && !wrongStatusScope->status
		&& wrongStatusScope->statusOnly()
		   && wrongStatusScope->statusUnavailable
		   && wrongStatusScope->reconciliationRequired);
	CheckPanel(*wrongStatusScope, false);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, longOrder, Status::Delivered, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Accepted);
	assert(presenter.visible(model, q, { 1120, 120000 })
			   ->reconciliationRequired);
	assert(!presenter.visible(model, q, { 1120, 120000 })->statusUnavailable);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(!presenter.visible(model, changedAccount, { 1120, 120000 }));
	assert(!presenter.visible(model, q, { 1120, 120000 }));
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, longOrder, Status::Delivered, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Ignored);
	currentStatus = presenter.beginStatus(q, longOrder, statusClock);
	assert(presenter.acceptStatus(
			   *currentStatus,
			   q,
			   { scope, longOrder, Status::Delivered, true, {}, {}, 4 },
			   statusClock) == StatusAcceptance::Accepted);
	const auto longTerminal = presenter.visible(model, q, { 1120, 120000 });
	assert(longTerminal
		&& longTerminal->order == longOrder
		   && longTerminal->statusOnly()
		   && longTerminal->status == Status::Delivered);
	CheckPanel(*longTerminal, true);
	presenter.clear();
	assert(!presenter.visible(model, q, { 1120, 120000 }));
	assert(DisplayNanoAmount(kMaxAmount) == "1000000.000000000");
	assert(DisplayNanoAmount(0) == "0.000000000"
		   && DisplayNanoAmount(-1).empty());
	CheckRecovery();
	CheckIndependentTickets();
	CheckRecoveredStatus();
	std::cout
		<< "Qt preview coordinator, read-only order presenter, "
			"recovery scan and offscreen label component checks passed, Qt "
		<< qVersion() << '\n';
}
