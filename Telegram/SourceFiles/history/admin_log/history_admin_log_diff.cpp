/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/admin_log/history_admin_log_diff.h"

#include "data/data_web_page.h"
#include "history/view/history_view_log_entry_original.h"
#include "history/view/history_view_reply_button.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "iv/iv_rich_page.h"
#include "ui/text/text_utilities.h"

#include "styles/style_chat.h"

#include <QtCore/QTextBoundaryFinder>

namespace AdminLog {
namespace {

constexpr auto kMaxCells = 2 * 1024 * 1024;

[[nodiscard]] std::vector<int> Boundaries(const QString &text) {
	auto words = QTextBoundaryFinder(QTextBoundaryFinder::Word, text);
	auto clusters = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	auto result = std::vector<int>{ 0 };
	while (words.toNextBoundary() >= 0) {
		clusters.setPosition(words.position());
		if (clusters.isAtBoundary()) {
			result.push_back(words.position());
		}
	}
	return result;
}

} // namespace

TextWithEntities RemovedText(TextWithEntities text) {
	return Ui::Text::Colorized(
		Ui::Text::Wrapped(std::move(text), EntityType::StrikeOut),
		Iv::kTextDiffDeletedColorIndex);
}

TextWithEntities AddedText(TextWithEntities text) {
	return Ui::Text::Colorized(
		Ui::Text::Wrapped(std::move(text), EntityType::Underline),
		Iv::kTextDiffInsertedColorIndex);
}

TextWithEntities TextChanges(
		const QString &before,
		const QString &after) {
	const auto a = Boundaries(before);
	const auto b = Boundaries(after);
	auto n = int(a.size()) - 1;
	auto m = int(b.size()) - 1;
	const auto equal = [&](int i, int j) {
		return QStringView(before).sliced(a[i], a[i + 1] - a[i])
			== QStringView(after).sliced(b[j], b[j + 1] - b[j]);
	};
	auto start = 0;
	while (start < n && start < m && equal(start, start)) {
		++start;
	}
	while (n > start && m > start && equal(n - 1, m - 1)) {
		--n;
		--m;
	}
	auto result = TextWithEntities{ before.left(a[start]) };
	auto oldOffset = a[start];
	auto newOffset = b[start];
	const auto flush = [&](int i, int j) {
		if (a[i] > oldOffset) {
			const auto part = before.mid(oldOffset, a[i] - oldOffset);
			result.append(RemovedText({ part }));
		}
		if (b[j] > newOffset) {
			const auto part = after.mid(newOffset, b[j] - newOffset);
			result.append(AddedText({ part }));
		}
	};
	const auto width = m - start + 1;
	const auto cells = int64(n - start + 1) * width;
	if (n > start && m > start && cells <= kMaxCells) {
		auto scores = std::vector<int>(cells);
		const auto score = [&](int i, int j) -> int& {
			return scores[(i - start) * width + (j - start)];
		};
		for (auto i = n - 1; i >= start; --i) {
			for (auto j = m - 1; j >= start; --j) {
				score(i, j) = equal(i, j)
					? score(i + 1, j + 1) + a[i + 1] - a[i]
					: std::max(score(i + 1, j), score(i, j + 1));
			}
		}
		auto i = start;
		auto j = start;
		while (i < n && j < m) {
			if (equal(i, j)) {
				if (a[i] != oldOffset
					&& b[j] != newOffset
					&& before[a[i]] == ' '
					&& i + 1 < n
					&& j + 1 < m
					&& !equal(i + 1, j + 1)) {
					++i;
					++j;
					continue;
				}
				flush(i, j);
				const auto from = a[i];
				oldOffset = a[++i];
				newOffset = b[++j];
				result.append(before.mid(from, oldOffset - from));
			} else if (score(i + 1, j) >= score(i, j + 1)) {
				++i;
			} else {
				++j;
			}
		}
	}
	flush(n, m);
	result.append(before.mid(a[n]));
	return result;
}

namespace {

[[nodiscard]] bool HasSpoiler(const TextWithEntities &text) {
	return ranges::any_of(text.entities, [](const EntityInText &entity) {
		return entity.type() == EntityType::Spoiler;
	});
}

} // namespace

TextWithEntities ComparisonText(not_null<HistoryItem*> item) {
	const auto entry = item->Get<HistoryMessageLogEntryOriginal>();
	const auto &before = entry->page->description;
	const auto &after = item->originalText();
	auto changes = TextChanges(before.text, after.text);
	if (HasSpoiler(before) || HasSpoiler(after)) {
		changes = Ui::Text::Wrapped(std::move(changes), EntityType::Spoiler);
	}
	return changes;
}

HistoryView::ReplyButton::ButtonParameters ComparisonButton(
		not_null<HistoryView::Element*> view,
		QPoint position,
		bool overButton) {
	const auto log = view->Get<HistoryView::LogEntryOriginal>();
	if (!log
		|| !log->toggle
		|| !view->data()->computeUnavailableReason().isEmpty()) {
		return {};
	}
	const auto geometry = view->countGeometry();
	const auto right = std::min(
		geometry.right(),
		view->width()
			- st::historyScroll.width
			- st::replyCornerShadow.right()
			- 1);
	return {
		.context = view->data()->fullId(),
		.center = QPoint(
			right - st::adminLogDiffButtonSize / 2,
			geometry.top() + st::replyCornerCenter.y()),
		.pointer = position,
		.link = log->toggle,
		.icon = log->combined ? &st::adminLogExpand : &st::adminLogCollapse,
		.outside = !overButton && !geometry.contains(position),
	};
}

} // namespace AdminLog
