/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_page_canvas.h"

#include "tgw/tgw_page_repaint.h"
#include "tgw/tgw_painter.h"

namespace Tgw {
namespace {

constexpr auto kMaxRetryShift = 4;
constexpr auto kRetryShare = 4;
constexpr auto kMinRetryTime = crl::time(4);
constexpr auto kMaxRetryCredit = kRetryShare * kMaxRecordTime;

void CopyRows(QImage &to, const QImage &from, const QRect &rows) {
	std::memcpy(
		to.scanLine(rows.y()),
		from.constScanLine(rows.y()),
		std::size_t(from.bytesPerLine()) * rows.height());
}

} // namespace

PageCanvas::Painted PageCanvas::paint(
		twlite::DisplayList list,
		const std::vector<twlite::Rect> *damage,
		QtBackend &backend,
		QSize device,
		float64 scale,
		float64 ratio,
		crl::time started) {
	try {
		const auto planned = damage && _record && (_front.size() == device);
		auto limit = QString();
		auto record = planned
			? prepare(list, backend, device, scale, started, 0, limit)
			: nullptr;
		if (!limit.isEmpty()) {
			return { .limit = std::move(limit) };
		} else if (record) {
			record->list = std::move(list);
		}
		const auto &commands = record ? record->list : list;
		const auto patch = record
			? PlanPagePatch(*_record, *record, *damage, started)
			: std::nullopt;
		const auto painting = crl::now();
		auto result = patch
			? repaint(commands, backend, device, scale, *patch, started)
			: replay(commands, backend, device, scale, started);
		if (result.picture.isNull()) {
			return result;
		} else if (!planned) {
			const auto now = crl::now();
			const auto rest = std::min(
				started + (kMaxRasterTime - kMaxRecordTime),
				now);
			record = prepare(
				list,
				backend,
				device,
				scale,
				rest,
				now - painting,
				limit);
			if (record) {
				record->list = std::move(list);
			}
		}
		result.picture.setDevicePixelRatio(ratio);
		result.record = std::move(record);
		return result;
	} catch (const std::bad_alloc &) {
		reset();
		return {};
	}
}

std::unique_ptr<PageRecord> PageCanvas::prepare(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		crl::time started,
		crl::time replayed,
		QString &limit) {
	using Outcome = PagePrepared::Outcome;
	if (_skip > 0) {
		--_skip;
		return nullptr;
	}
	auto latch = std::optional<Latch>();
	auto shortened = false;
	const auto retry = _latch.has_value();
	if (retry) {
		_credit = std::min(_credit + replayed, kMaxRetryCredit);
		if (_credit < _need) {
			return nullptr;
		}
		latch = Latch{ device, scale, PageInputDigest(list) };
		if (!_curtailed && (*_latch == *latch)) {
			return nullptr;
		}
		const auto allowance = std::max(
			_credit / kRetryShare,
			kMinRetryTime);
		const auto limited = crl::now() + allowance - kMaxRecordTime;
		shortened = (limited < started);
		started = std::min(started, limited);
	}
	_latch = std::nullopt;
	const auto preparing = crl::now();
	auto prepared = PreparePage(list, backend, device, scale, started, _texts);
	const auto curtailed = shortened
		&& (prepared.outcome == Outcome::Exhausted)
		&& (crl::now() > started + kMaxRecordTime);
	if (!curtailed) {
		TrimPageTexts(_texts);
	}
	switch (prepared.outcome) {
	case Outcome::Recorded:
		_failures = 0;
		return std::move(prepared.record);
	case Outcome::Failed:
		_skip = (1 << std::min(_failures++, kMaxRetryShift)) - 1;
		return nullptr;
	case Outcome::Refused: limit = std::move(prepared.limit); break;
	case Outcome::Exhausted:
	case Outcome::Unrecordable: _failures = 0; break;
	}
	const auto spent = std::max(crl::now() - preparing, kMinRetryTime);
	_latch = latch
		? *latch
		: Latch{ device, scale, PageInputDigest(list) };
	_curtailed = curtailed;
	_credit = 0;
	_need = retry
		? std::min(2 * kRetryShare * spent, kMaxRetryCredit)
		: 0;
	return nullptr;
}

void PageCanvas::commit(Painted &&painted, bool shown) {
	if (painted.spans) {
		_back = std::exchange(_front, std::move(painted.picture));
		_backCharge = std::exchange(_frontCharge, std::move(painted.backing));
		_pending = std::move(*painted.spans);
	} else {
		_front = std::move(painted.picture);
		_frontCharge = std::move(painted.backing);
	}
	_record = std::move(painted.record);
	if (!shown) {
		dropBack();
	}
	_chained = true;
}

void PageCanvas::dropBack() {
	_back = QImage();
	_backCharge = nullptr;
	_pending.clear();
}

void PageCanvas::reset() {
	_front = QImage();
	_frontCharge = nullptr;
	dropBack();
	_record = nullptr;
	_texts.inks.clear();
	_latch = std::nullopt;
	_failures = 0;
	_skip = 0;
	_chained = false;
}

bool PageCanvas::takeChained() {
	return std::exchange(_chained, false);
}

PageCanvas::Painted PageCanvas::repaint(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		const PagePatch &patch,
		crl::time started) {
	auto result = Painted{ .spans = patch.spans };
	auto back = takeBack(device, result.backing);
	if (!back.isNull()) {
		back.setDevicePixelRatio(1.);
		const auto page = PagePaint{ .patch = &patch };
		auto painted = PaintFrame(
			list,
			backend,
			device,
			scale,
			started,
			[&](const Fn<QImage()> &) { return std::move(back); },
			&page);
		result.picture = std::move(painted.image);
		result.limit = std::move(painted.limit);
	}
	return result;
}

PageCanvas::Painted PageCanvas::replay(
		const twlite::DisplayList &list,
		QtBackend &backend,
		QSize device,
		float64 scale,
		crl::time started) {
	_front = QImage();
	_frontCharge = nullptr;
	_record = nullptr;
	dropBack();
	auto result = Painted();
	const auto page = PagePaint();
	auto painted = PaintFrame(
		list,
		backend,
		device,
		scale,
		started,
		KeptBudget::Counted(result.backing),
		&page);
	result.picture = std::move(painted.image);
	result.limit = std::move(painted.limit);
	return result;
}

QImage PageCanvas::takeBack(QSize device, Charge &backing) {
	auto result = base::take(_back);
	auto charge = base::take(_backCharge);
	const auto pending = base::take(_pending);
	if (!result.isNull()
		&& (result.size() == device)
		&& result.isDetached()) {
		for (const auto &rows : pending) {
			CopyRows(result, _front, rows);
		}
		backing = std::move(charge);
		return result;
	}
	result = QImage();
	charge = nullptr;
	return KeptBudget::Counted(backing)([&] {
		return _front.copy();
	});
}

} // namespace Tgw
