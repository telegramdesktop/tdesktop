/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_list.h"

#include "data/data_session.h"
#include "dialogs/ui/dialogs_layout.h"
#include "dialogs/dialogs_entry.h"

namespace Dialogs {

List::List(SortMode sortMode, FilterId filterId)
: _sortMode(sortMode)
, _filterId(filterId) {
}

void List::forEachRow(Fn<void(not_null<Row*>)> callback) const {
	for (const auto &row : _rows) {
		callback(row);
	}
	if (size() != fullSize()) {
		for (const auto &[key, row] : _rowByKey) {
			if (row->index() < 0) {
				callback(row.get());
			}
		}
	}
}

List::const_iterator List::cfind(Row *value) const {
	return (value && value->index() >= 0)
		? (cbegin() + value->index())
		: cend();
}

not_null<Row*> List::addToEnd(Key key) {
	if (const auto result = getRow(key)) {
		return result;
	}
	const auto result = _rowByKey.emplace(
		key,
		std::make_unique<Row>(key, _rows.size(), height())
	).first->second.get();
	result->recountHeight(_narrowRatio, _filterId);
	_rows.emplace_back(result);
	if (_sortMode == SortMode::Date) {
		adjustByDate(result);
	}
	return result;
}

Row *List::adjustByName(Key key) {
	Expects(_sortMode == SortMode::Name);

	const auto row = getRow(key);
	if (!row) {
		return nullptr;
	}
	adjustByName(row);
	return row;
}

not_null<Row*> List::addByName(Key key) {
	Expects(_sortMode == SortMode::Name);

	const auto row = addToEnd(key);
	adjustByName(key);
	return row;
}

void List::adjustByName(not_null<Row*> row) {
	Expects(row->index() >= 0 && row->index() < _rows.size());

	const auto &key = row->entry()->chatListNameSortKey();
	const auto index = row->index();
	const auto i = _rows.begin() + index;
	const auto before = std::find_if(i + 1, _rows.end(), [&](Row *row) {
		return row->entry()->chatListNameSortKey().compare(key) >= 0;
	});
	if (before != i + 1) {
		rotate(i, i + 1, before);
	} else if (i != _rows.begin()) {
		const auto from = std::make_reverse_iterator(i);
		const auto after = std::find_if(from, _rows.rend(), [&](Row *row) {
			return row->entry()->chatListNameSortKey().compare(key) <= 0;
		}).base();
		if (after != i) {
			rotate(after, i, i + 1);
		}
	}
}

void List::adjustByDate(not_null<Row*> row) {
	Expects(_sortMode == SortMode::Date);
	if (row->index() < 0) {
		return;
	}
	Expects(row->index() >= 0 && row->index() < _rows.size());

	if (_frozen) {
		const auto canAdjustWhileFrozen = _pendingAdjust.empty()
			&& (row->entry()->fixedOnTopIndex()
				|| row->entry()->isPinnedDialog(_filterId));
		if (!canAdjustWhileFrozen) {
			_pendingAdjust.emplace(row);
			return;
		}
	}

	const auto key = row->sortKey(_filterId);
	const auto index = row->index();
	const auto i = _rows.begin() + index;
	if (i + 1 != _rows.end() && (*(i + 1))->sortKey(_filterId) > key) {
		const auto before = std::lower_bound(
			i + 2,
			_rows.end(),
			key,
			[&](not_null<Row*> row, uint64 key) {
				return (row->sortKey(_filterId) > key);
			});
		rotate(i, i + 1, before);
	} else if (i != _rows.begin() && (*(i - 1))->sortKey(_filterId) < key) {
		const auto after = std::lower_bound(
			_rows.begin(),
			i - 1,
			key,
			[&](not_null<Row*> row, uint64 key) {
				return (row->sortKey(_filterId) >= key);
			});
		rotate(after, i, i + 1);
	}
}

void List::freeze() {
	_frozen = true;
}

void List::unfreeze() {
	_frozen = false;
	auto pending = base::take(_pendingAdjust);
	if (pending.empty()) {
		return;
	} else if (pending.size() == 1) {
		adjustByDate(*pending.begin());
		return;
	}
	for (const auto &row : pending) {
		adjustByDate(row);
	}
	if (!sortedByDate()) {
		sortByDate();
	}
}

bool List::sortedByDate() const {
	Expects(_sortMode == SortMode::Date);

	for (auto i = 1, count = int(_rows.size()); i != count; ++i) {
		if (_rows[i - 1]->sortKey(_filterId) < _rows[i]->sortKey(_filterId)) {
			return false;
		}
	}
	return true;
}

void List::sortByDate() {
	Expects(_sortMode == SortMode::Date);

	ranges::stable_sort(_rows, [&](Row *a, Row *b) {
		return a->sortKey(_filterId) > b->sortKey(_filterId);
	});
	auto top = 0;
	for (auto i = 0, count = int(_rows.size()); i != count; ++i) {
		const auto row = _rows[i];
		row->_index = i;
		row->_top = top;
		top += row->height();
	}
}

bool List::updateHeight(Key key, float64 narrowRatio) {
	const auto i = _rowByKey.find(key);
	if (i == _rowByKey.cend()) {
		return false;
	}
	const auto row = i->second.get();
	const auto index = row->index();
	if (index < 0) {
		return false;
	}
	auto top = row->top();
	const auto was = row->height();
	row->recountHeight(narrowRatio, _filterId);
	if (row->height() == was) {
		return false;
	}
	for (auto i = _rows.begin() + index, e = _rows.end(); i != e; ++i) {
		(*i)->_top = top;
		top += (*i)->height();
	}
	return true;
}

bool List::updateHeights(float64 narrowRatio) {
	_narrowRatio = narrowRatio;
	auto was = height();
	auto top = 0;
	for (const auto &row : _rows) {
		row->_top = top;
		row->recountHeight(narrowRatio, _filterId);
		top += row->height();
	}
	return (height() != was);
}

bool List::moveToTop(Key key) {
	const auto i = _rowByKey.find(key);
	if (i == _rowByKey.cend()) {
		return false;
	}
	const auto index = i->second->index();
	if (index < 0) {
		return false;
	}
	const auto begin = _rows.begin();
	rotate(begin, begin + index, begin + index + 1);
	return true;
}

void List::rotate(
		std::vector<not_null<Row*>>::iterator first,
		std::vector<not_null<Row*>>::iterator middle,
		std::vector<not_null<Row*>>::iterator last) {
	auto top = (*first)->top();
	std::rotate(first, middle, last);

	auto count = (last - first);
	auto index = (first - _rows.begin());
	while (count--) {
		const auto row = *first++;
		row->_index = index++;
		row->_top = top;
		top += row->height();
	}
}

bool List::remove(Key key, Row *replacedBy) {
	auto i = _rowByKey.find(key);
	if (i == _rowByKey.cend()) {
		return false;
	}

	const auto row = i->second.get();
	if (row->index() >= 0) {
		detach(row, replacedBy);
	}
	_rowByKey.erase(i);
	return true;
}

void List::setHidden(not_null<Row*> row, bool hidden) {
	Expects(row == getRow(row->key()));

	if (hidden == (row->index() < 0)) {
		return;
	} else if (hidden) {
		detach(row, nullptr);
	} else {
		const auto frozen = _frozen;
		if (frozen) {
			unfreeze();
		}
		row->_index = _rows.size();
		row->_top = height();
		row->recountHeight(_narrowRatio, _filterId);
		_rows.push_back(row);
		adjustByDate(row);
		_frozen = frozen;
	}
}

void List::detach(not_null<Row*> row, Row *replacedBy) {
	_pendingAdjust.remove(row);
	row->entry()->owner().dialogsRowReplaced({ row, replacedBy });

	auto top = row->top();
	const auto index = row->index();
	_rows.erase(_rows.begin() + index);
	for (auto i = index, count = int(_rows.size()); i != count; ++i) {
		const auto row = _rows[i];
		row->_index = i;
		row->_top = top;
		top += row->height();
	}
	row->_index = -1;
	row->_top = -row->height();
}

Row *List::rowAtY(int y) const {
	const auto i = findByY(y);
	if (i == cend()) {
		return nullptr;
	}
	const auto row = *i;
	const auto top = row->top();
	const auto bottom = top + row->height();
	return (top <= y && bottom > y) ? row.get() : nullptr;
}

List::iterator List::findByY(int y) const {
	return ranges::lower_bound(_rows, y, ranges::less(), [](const Row *row) {
		return row->top() + row->height() - 1;
	});
}

} // namespace Dialogs
