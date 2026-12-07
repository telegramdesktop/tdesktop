/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/src/display_list.h"
#include "tgw/tgw_kept_budget.h"
#include "tgw/tgw_page_record.h"

namespace Tgw {

class QtBackend;
struct PagePatch;

class PageCanvas final {
public:
	using Charge = std::shared_ptr<const KeptBudget::Backing>;

	struct Painted {
		QImage picture;
		Charge backing;
		QString limit;
		std::optional<std::vector<QRect>> spans;
		std::unique_ptr<PageRecord> record;
	};

	[[nodiscard]] Painted paint(
		twlite::DisplayList list,
		const std::vector<twlite::Rect> *damage,
		QtBackend &backend,
		QSize device,
		float64 scale,
		float64 ratio,
		crl::time started);
	void commit(Painted &&painted, bool shown);
	void dropBack();
	void reset();
	[[nodiscard]] bool takeChained();

private:
	struct Latch {
		QSize device;
		float64 scale = 0.;
		uint64 digest = 0;

		friend inline bool operator==(const Latch &, const Latch &) = default;
	};

	[[nodiscard]] std::unique_ptr<PageRecord> prepare(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		crl::time started,
		crl::time replayed,
		QString &limit);

	[[nodiscard]] Painted repaint(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		const PagePatch &patch,
		crl::time started);
	[[nodiscard]] Painted replay(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		crl::time started);
	[[nodiscard]] QImage takeBack(QSize device, Charge &backing);

	QImage _front;
	Charge _frontCharge;
	QImage _back;
	Charge _backCharge;
	std::vector<QRect> _pending;
	std::unique_ptr<PageRecord> _record;
	PageTexts _texts;
	std::optional<Latch> _latch;
	crl::time _credit = 0;
	crl::time _need = 0;
	int _failures = 0;
	int _skip = 0;
	bool _curtailed = false;
	bool _chained = false;

};

} // namespace Tgw
