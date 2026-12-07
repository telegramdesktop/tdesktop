/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "tgw/tgw_page_repaint.h"

#include "tgw/tgw_page_record.h"
#include "tgw/tgw_painter.h"

#include <bit>
#include <numeric>

namespace Tgw {
namespace {

constexpr auto kMaxDamageRects = std::size_t(32);
constexpr auto kMaxSpans = std::size_t(4);
constexpr auto kMaxPasses = 16;
constexpr auto kMaxEdits = 64;
constexpr auto kMaxReached = std::size_t(64);
constexpr auto kMapperReach = int64(kContourReach) - 2;

struct Rows {
	int top = 0;
	int bottom = 0;
};

struct Change {
	QRect rect;
	int at = 0;
};

struct Matched {
	std::vector<int> before;
	std::vector<int> after;
};

[[nodiscard]] bool Same(float a, float b) {
	return std::bit_cast<uint32>(a) == std::bit_cast<uint32>(b);
}

[[nodiscard]] bool Same(const twlite::Rect &a, const twlite::Rect &b) {
	return Same(a.x, b.x)
		&& Same(a.y, b.y)
		&& Same(a.w, b.w)
		&& Same(a.h, b.h);
}

[[nodiscard]] bool Same(const twlite::Color &a, const twlite::Color &b) {
	return (a.r == b.r) && (a.g == b.g) && (a.b == b.b) && (a.a == b.a);
}

[[nodiscard]] bool Same(const twlite::Radii &a, const twlite::Radii &b) {
	return Same(a.tlx, b.tlx)
		&& Same(a.tly, b.tly)
		&& Same(a.trx, b.trx)
		&& Same(a.try_, b.try_)
		&& Same(a.brx, b.brx)
		&& Same(a.bry, b.bry)
		&& Same(a.blx, b.blx)
		&& Same(a.bly, b.bly);
}

[[nodiscard]] bool Same(
		const std::vector<float> &a,
		const std::vector<float> &b) {
	return ranges::equal(a, b, [](float x, float y) { return Same(x, y); });
}

[[nodiscard]] bool Same(
		const std::vector<twlite::Stop> &a,
		const std::vector<twlite::Stop> &b) {
	const auto same = [](const twlite::Stop &x, const twlite::Stop &y) {
		return Same(x.offset, y.offset) && Same(x.color, y.color);
	};
	return ranges::equal(a, b, same);
}

[[nodiscard]] bool Same(const twlite::Path &a, const twlite::Path &b) {
	const auto gradients = Same(a.x1, b.x1)
		&& Same(a.y1, b.y1)
		&& Same(a.x2, b.x2)
		&& Same(a.y2, b.y2)
		&& Same(a.r, b.r)
		&& Same(a.fx, b.fx)
		&& Same(a.fy, b.fy)
		&& ranges::equal(a.sg, b.sg, [](float x, float y) {
			return Same(x, y);
		});
	return (a.ops == b.ops)
		&& Same(a.points, b.points)
		&& (a.fill == b.fill)
		&& (a.evenodd == b.evenodd)
		&& Same(a.fill_color, b.fill_color)
		&& (a.gradient == b.gradient)
		&& gradients
		&& Same(a.stops, b.stops)
		&& (a.stroke == b.stroke)
		&& Same(a.stroke_color, b.stroke_color)
		&& Same(a.stroke_width, b.stroke_width)
		&& (a.line_cap == b.line_cap)
		&& (a.line_join == b.line_join)
		&& Same(a.miter_limit, b.miter_limit)
		&& Same(a.dashes, b.dashes)
		&& Same(a.dash_offset, b.dash_offset)
		&& (a.stroke_gradient == b.stroke_gradient)
		&& Same(a.stroke_stops, b.stroke_stops);
}

[[nodiscard]] bool Same(const twlite::Filter &a, const twlite::Filter &b) {
	return (a.kind == b.kind)
		&& Same(a.amount, b.amount)
		&& Same(a.x, b.x)
		&& Same(a.y, b.y)
		&& Same(a.color, b.color);
}

template <typename Value>
[[nodiscard]] bool SameShared(
		const std::shared_ptr<const Value> &a,
		const std::shared_ptr<const Value> &b) {
	if (a == b) {
		return true;
	} else if (!a || !b) {
		return false;
	} else if constexpr (std::is_same_v<Value, twlite::Filters>) {
		return ranges::equal(*a, *b, [](const auto &x, const auto &y) {
			return Same(x, y);
		});
	} else {
		return Same(*a, *b);
	}
}

[[nodiscard]] bool SameCommand(
		const twlite::Command &a,
		const twlite::Command &b) {
	const auto values = Same(a.width, b.width)
		&& Same(a.x, b.x)
		&& Same(a.y, b.y)
		&& Same(a.ax, b.ax)
		&& Same(a.ay, b.ay)
		&& Same(a.bx, b.bx)
		&& Same(a.by, b.by)
		&& Same(a.opacity, b.opacity)
		&& ranges::equal(a.matrix, b.matrix, [](float x, float y) {
			return Same(x, y);
		});
	return (a.kind == b.kind)
		&& Same(a.rect, b.rect)
		&& Same(a.radii, b.radii)
		&& Same(a.clip, b.clip)
		&& (a.has_clip == b.has_clip)
		&& Same(a.color, b.color)
		&& values
		&& (a.font == b.font)
		&& (a.text == b.text)
		&& (a.image == b.image)
		&& (a.canvas == b.canvas)
		&& Same(a.stops, b.stops)
		&& SameShared(a.path, b.path)
		&& SameShared(a.filter, b.filter)
		&& (a.hidden == b.hidden)
		&& (a.inset == b.inset)
		&& (a.key == b.key);
}

[[nodiscard]] bool SameOp(
		const PageRecord &before,
		int i,
		const PageRecord &after,
		int j) {
	const auto &a = before.ops[i];
	const auto &b = after.ops[j];
	const auto resources = [&] {
		const auto from = begin(before.resources) + a.resources;
		const auto till = from + a.resourceCount;
		const auto to = begin(after.resources) + b.resources;
		return (a.resourceCount == b.resourceCount)
			&& std::equal(from, till, to);
	};
	return (a.flags == b.flags)
		&& (a.cut == b.cut)
		&& (a.world == b.world)
		&& (a.support == b.support)
		&& (a.write == b.write)
		&& (a.read == b.read)
		&& (a.area == b.area)
		&& (a.whole == b.whole)
		&& (a.top == b.top)
		&& (a.bottom == b.bottom)
		&& ((a.layer < 0) == (b.layer < 0))
		&& ((a.mask < 0) == (b.mask < 0))
		&& resources()
		&& SameCommand(before.list[i], after.list[j]);
}

template <typename Link>
void Backtrack(
		const std::vector<std::vector<int>> &trace,
		int offset,
		int n,
		int m,
		Link &&link) {
	auto x = n;
	auto y = m;
	for (auto d = int(trace.size()) - 1; d > 0; --d) {
		const auto &v = trace[d - 1];
		const auto k = x - y;
		const auto down = (k == -d)
			|| ((k != d) && (v[offset + k - 1] < v[offset + k + 1]));
		const auto previous = down ? (k + 1) : (k - 1);
		const auto px = v[offset + previous];
		const auto start = down ? px : (px + 1);
		while (x > start) {
			--x;
			--y;
			link(x, y);
		}
		x = px;
		y = px - previous;
	}
	while ((x > 0) && (y > 0)) {
		--x;
		--y;
		link(x, y);
	}
}

template <typename Same, typename Link>
[[nodiscard]] bool Diff(int n, int m, Same &&same, Link &&link) {
	if (!n || !m) {
		return true;
	}
	const auto most = std::min(kMaxEdits, n + m);
	const auto offset = most + 1;
	auto v = std::vector<int>(2 * most + 3);
	auto trace = std::vector<std::vector<int>>();
	for (auto d = 0; d <= most; ++d) {
		for (auto k = -d; k <= d; k += 2) {
			const auto down = (k == -d)
				|| ((k != d) && (v[offset + k - 1] < v[offset + k + 1]));
			auto x = down ? v[offset + k + 1] : (v[offset + k - 1] + 1);
			auto y = x - k;
			while ((x < n) && (y < m) && same(x, y)) {
				++x;
				++y;
			}
			v[offset + k] = x;
			if ((x == n) && (y == m)) {
				trace.push_back(v);
				Backtrack(trace, offset, n, m, link);
				return true;
			}
		}
		trace.push_back(v);
	}
	return false;
}

[[nodiscard]] std::optional<Matched> Match(
		const PageRecord &before,
		const PageRecord &after,
		crl::time deadline) {
	const auto n = int(before.ops.size());
	const auto m = int(after.ops.size());
	auto result = Matched{
		.before = std::vector<int>(n, -1),
		.after = std::vector<int>(m, -1),
	};
	auto compared = std::size_t();
	auto late = false;
	const auto same = [&](int i, int j) {
		if (!late
			&& !(++compared % kDeadlineStride)
			&& (crl::now() > deadline)) {
			late = true;
		}
		return !late && SameOp(before, i, after, j);
	};
	const auto link = [&](int i, int j) {
		result.before[i] = j;
		result.after[j] = i;
	};
	auto head = 0;
	while ((head < n) && (head < m) && same(head, head)) {
		link(head, head);
		++head;
	}
	auto tail = 0;
	while ((head + tail < n)
		&& (head + tail < m)
		&& same(n - 1 - tail, m - 1 - tail)) {
		link(n - 1 - tail, m - 1 - tail);
		++tail;
	}
	const auto middle = Diff(
		n - head - tail,
		m - head - tail,
		[&](int i, int j) { return same(head + i, head + j); },
		[&](int i, int j) { link(head + i, head + j); });
	if (!middle || late) {
		return std::nullopt;
	}
	for (auto i = 0; i != n; ++i) {
		const auto j = result.before[i];
		if (j < 0) {
			continue;
		}
		const auto p = before.ops[i].parent;
		const auto q = after.ops[j].parent;
		const auto corresponds = (p < 0)
			? (q < 0)
			: ((q >= 0) && (result.before[p] == q));
		if (!corresponds) {
			result.before[i] = result.after[j] = -1;
		}
	}
	return result;
}

[[nodiscard]] Rows RowsOf(const QRect &rect) {
	return rect.isEmpty()
		? Rows()
		: Rows{ rect.top(), rect.bottom() + 1 };
}

[[nodiscard]] Rows Clamped(int64 top, int64 bottom, int height) {
	return {
		int(std::clamp(top, int64(), int64(height))),
		int(std::clamp(bottom, int64(), int64(height))),
	};
}

[[nodiscard]] Rows Clamped(Rows rows, int height) {
	return Clamped(rows.top, rows.bottom, height);
}

void AddRows(std::vector<Rows> &rows, Rows add) {
	if (add.top < add.bottom) {
		rows.push_back(add);
	}
}

[[nodiscard]] int64 Area(const QRect &rect) {
	return int64(rect.width()) * rect.height();
}

void Insert(std::vector<QRect> &set, QRect rect) {
	if (rect.isEmpty()) {
		return;
	}
	const auto fills = [&](const QRect &other) {
		return Area(other | rect)
			== Area(other) + Area(rect) - Area(other & rect);
	};
	const auto growth = [&](const QRect &other) {
		return Area(other | rect) - Area(other);
	};
	while (true) {
		auto i = ranges::find_if(set, fills);
		if (i == end(set)) {
			if (set.size() < kMaxReached) {
				break;
			}
			i = ranges::min_element(set, ranges::less(), growth);
		}
		rect |= *i;
		set.erase(i);
	}
	set.push_back(rect);
}

[[nodiscard]] bool Reached(const std::vector<QRect> &set, const QRect &rect) {
	return ranges::any_of(set, [&](const QRect &reached) {
		return reached.intersects(rect);
	});
}

template <typename Position>
[[nodiscard]] bool Changed(
		const PageRecord &record,
		const std::vector<int> &matched,
		Position &&position,
		std::vector<Rows> &rows,
		std::vector<Change> &changes) {
	auto added = std::vector<uchar>(record.ops.size());
	for (auto i = 0, count = int(record.ops.size()); i != count; ++i) {
		const auto &op = record.ops[i];
		if (matched[i] >= 0) {
			continue;
		} else if (op.flags & (PageOp::Unknown | PageOp::Refused)) {
			return false;
		}
		const auto target = (op.layer >= 0) ? op.layer : i;
		if (!std::exchange(added[target], 1)) {
			const auto &changed = record.ops[target].write;
			if (!changed.isEmpty()) {
				rows.push_back(RowsOf(changed));
				changes.push_back({ changed, position(target) });
			}
		}
	}
	return true;
}

[[nodiscard]] bool React(
		const PageRecord &after,
		std::vector<Change> changes,
		std::vector<Rows> &rows,
		crl::time deadline) {
	if (changes.empty() || after.effects.empty()) {
		return true;
	}
	ranges::sort(changes, ranges::less(), &Change::at);
	auto reached = std::vector<QRect>();
	auto next = std::size_t();
	auto scanned = std::size_t();
	const auto late = [&] {
		return !(++scanned % kDeadlineStride) && (crl::now() > deadline);
	};
	for (const auto index : after.effects) {
		if (late()) {
			return false;
		}
		for (; (next != changes.size()) && (changes[next].at < 2 * index)
			; ++next) {
			if (late()) {
				return false;
			}
			Insert(reached, changes[next].rect);
		}
		const auto &op = after.ops[index];
		if (Reached(reached, op.read)) {
			AddRows(rows, RowsOf(op.write));
			AddRows(rows, RowsOf(op.read));
			Insert(reached, op.write);
		}
	}
	return true;
}

[[nodiscard]] std::vector<Rows> Spans(std::vector<Rows> rows, int height) {
	for (auto &row : rows) {
		row = Clamped(row, height);
	}
	ranges::sort(rows, ranges::less(), &Rows::top);
	auto merged = std::vector<Rows>();
	for (const auto &row : rows) {
		if (row.top >= row.bottom) {
			continue;
		} else if (!merged.empty() && (row.top <= merged.back().bottom)) {
			merged.back().bottom = std::max(merged.back().bottom, row.bottom);
		} else {
			merged.push_back(row);
		}
	}
	if (merged.size() <= kMaxSpans) {
		return merged;
	}
	auto gaps = std::vector<std::size_t>(merged.size() - 1);
	std::iota(begin(gaps), end(gaps), std::size_t());
	const auto wider = [&](std::size_t a, std::size_t b) {
		return (merged[a + 1].top - merged[a].bottom)
			> (merged[b + 1].top - merged[b].bottom);
	};
	ranges::sort(gaps, wider);
	gaps.resize(kMaxSpans - 1);
	ranges::sort(gaps);
	auto result = std::vector<Rows>();
	auto from = std::size_t();
	for (const auto gap : gaps) {
		result.push_back({ merged[from].top, merged[gap].bottom });
		from = gap + 1;
	}
	result.push_back({ merged[from].top, merged.back().bottom });
	return result;
}

[[nodiscard]] bool Meets(const std::vector<Rows> &spans, Rows rows) {
	return ranges::any_of(spans, [&](Rows span) {
		return (rows.top < span.bottom) && (span.top < rows.bottom);
	});
}

[[nodiscard]] bool Inside(const std::vector<Rows> &spans, Rows rows) {
	return ranges::any_of(spans, [&](Rows span) {
		return (span.top <= rows.top) && (rows.bottom <= span.bottom);
	});
}

void Join(const std::vector<Rows> &spans, Rows rows, std::vector<Rows> &to) {
	if ((rows.top < rows.bottom) && !Inside(spans, rows)) {
		to.push_back(rows);
	}
}

[[nodiscard]] bool Near(const QRect &whole, QSize device) {
	return !whole.isEmpty()
		&& (int64(whole.left()) >= -kMapperReach)
		&& (int64(whole.top()) >= -kMapperReach)
		&& (int64(whole.right()) < device.width() + kMapperReach)
		&& (int64(whole.bottom()) < device.height() + kMapperReach);
}

[[nodiscard]] bool Trims(
		const PageOp &op,
		int64 top,
		int64 bottom,
		const std::vector<Rows> &spans) {
	const auto refit = (top < spans.front().top - kMapperReach)
		|| (bottom > spans.back().bottom + kMapperReach);
	if (!refit) {
		return true;
	} else if (op.flags & PageOp::Fixed) {
		return false;
	}
	const auto [from, till] = TrimWindow(
		spans.front().top,
		spans.back().bottom);
	const auto straight = [&](int64 row) {
		return (top + op.top <= row) && (row <= bottom - op.bottom);
	};
	return ((top >= from) || straight(from))
		&& ((bottom <= till) || straight(till));
}

[[nodiscard]] bool Settle(
		const PageOp &op,
		const std::vector<Rows> &spans,
		QSize device,
		std::vector<Rows> &grown) {
	const auto height = device.height();
	const auto top = int64(op.whole.top());
	const auto bottom = int64(op.whole.bottom()) + 1;
	if (op.cut == PageCut::Free) {
		return true;
	} else if (op.cut == PageCut::Whole) {
		if (!Near(op.whole, device)) {
			return false;
		}
		Join(spans, Clamped(top, bottom, height), grown);
		return true;
	}
	const auto bands = std::array{
		Clamped(top, std::min(top + op.top, bottom), height),
		Clamped(std::max(bottom - op.bottom, top), bottom, height),
	};
	const auto cut = [&](Rows band) {
		return (band.top < band.bottom) && Meets(spans, band);
	};
	if (!ranges::any_of(bands, cut)) {
		return true;
	} else if (!Near(op.whole, device)) {
		return false;
	} else if ((op.cut == PageCut::Banded)
		|| !Trims(op, top, bottom, spans)) {
		Join(spans, Clamped(top, bottom, height), grown);
		return true;
	}
	for (const auto band : bands) {
		if (cut(band)) {
			Join(spans, band, grown);
		}
	}
	return true;
}

[[nodiscard]] std::optional<std::vector<Rows>> Grow(
		const PageRecord &after,
		std::vector<Rows> rows,
		crl::time deadline) {
	const auto device = after.device;
	auto used = std::vector<int>(after.ops.size());
	auto scanned = std::size_t();
	for (auto pass = 1; pass <= kMaxPasses; ++pass) {
		auto spans = Spans(std::move(rows), device.height());
		auto grown = std::vector<Rows>();
		for (const auto index : after.reactive) {
			if (!(++scanned % kDeadlineStride) && (crl::now() > deadline)) {
				return std::nullopt;
			}
			const auto &op = after.ops[index];
			if ((op.flags & PageOp::Mask) || !Meets(spans, RowsOf(op.write))) {
				continue;
			} else if ((op.flags & PageOp::Unknown)
				|| !Settle(op, spans, device, grown)) {
				return std::nullopt;
			} else if (op.mask >= 0) {
				used[op.mask] = pass;
			}
			if (op.flags & PageOp::Reads) {
				Join(spans, Clamped(RowsOf(op.read), device.height()), grown);
			}
		}
		for (auto k = after.reactive.size(); k != 0;) {
			const auto index = after.reactive[--k];
			const auto &op = after.ops[index];
			if (!(op.flags & PageOp::Mask) || (used[index] != pass)) {
				continue;
			} else if (!Settle(op, spans, device, grown)) {
				return std::nullopt;
			} else if (op.mask >= 0) {
				used[op.mask] = pass;
			}
		}
		if (grown.empty()) {
			return spans;
		}
		rows = std::move(spans);
		rows.insert(end(rows), begin(grown), end(grown));
	}
	return std::nullopt;
}

} // namespace

bool PagePatch::skips(std::size_t index) const {
	return (index < runs.size()) && (runs[index] == Run::Skip);
}

bool PagePatch::hides(std::size_t index) const {
	return (index < runs.size()) && (runs[index] == Run::Hide);
}

bool PagePatch::drawn(std::size_t index) const {
	return record
		&& (index < record->ops.size())
		&& (record->ops[index].flags & PageOp::Drawn);
}

std::optional<PagePatch> PlanPagePatch(
		const PageRecord &before,
		const PageRecord &after,
		const std::vector<twlite::Rect> &damage,
		crl::time started) {
	const auto device = after.device;
	if ((damage.size() > kMaxDamageRects)
		|| device.isEmpty()
		|| (before.device != device)
		|| (before.scale != after.scale)) {
		return std::nullopt;
	}
	const auto scale = after.scale;
	auto rows = std::vector<Rows>();
	for (const auto &rect : damage) {
		if (!FiniteRect(rect) || (rect.w < 0.f) || (rect.h < 0.f)) {
			return std::nullopt;
		} else if ((rect.w > 0.f) && (rect.h > 0.f)) {
			const auto top = std::floor(float64(rect.y) * scale);
			const auto bottom = std::ceil(
				(float64(rect.y) + rect.h) * scale);
			const auto most = float64(device.height());
			AddRows(rows, {
				int(std::clamp(top, 0., most)),
				int(std::clamp(bottom, 0., most)),
			});
		}
	}
	const auto deadline = started + kMaxRecordTime;
	const auto matched = Match(before, after, deadline);
	if (!matched) {
		return std::nullopt;
	}
	const auto count = int(before.ops.size());
	auto anchor = std::vector<int>(count);
	for (auto i = count, next = int(after.ops.size()); i != 0;) {
		if (matched->before[--i] >= 0) {
			next = matched->before[i];
		}
		anchor[i] = next;
	}
	auto changes = std::vector<Change>();
	const auto removed = [&](int i) { return 2 * anchor[i] - 1; };
	const auto added = [](int j) { return 2 * j; };
	if (!Changed(before, matched->before, removed, rows, changes)
		|| !Changed(after, matched->after, added, rows, changes)
		|| !React(after, std::move(changes), rows, deadline)) {
		return std::nullopt;
	}
	const auto spans = Grow(after, std::move(rows), deadline);
	if (!spans) {
		return std::nullopt;
	}
	auto covered = 0;
	auto result = PagePatch{ .record = &after };
	for (const auto &span : *spans) {
		covered += span.bottom - span.top;
		result.spans.emplace_back(
			0,
			span.top,
			device.width(),
			span.bottom - span.top);
	}
	if (2 * int64(covered) > device.height()) {
		return std::nullopt;
	}
	result.runs.assign(after.ops.size(), PagePatch::Run::Paint);
	for (auto i = 0, count = int(after.ops.size()); i != count; ++i) {
		const auto &op = after.ops[i];
		if ((op.layer >= 0) || (op.flags & PageOp::Hidden)) {
			continue;
		} else if (Meets(*spans, RowsOf(op.write))) {
			continue;
		} else if (op.flags & PageOp::Layer) {
			result.runs[i] = PagePatch::Run::Hide;
		} else if (!Structural(after.list[i].kind)) {
			result.runs[i] = PagePatch::Run::Skip;
		}
	}
	return result;
}

} // namespace Tgw
