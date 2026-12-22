/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_indexed_list.h"

#include "data/data_session.h"
#include "history/history.h"
#include "main/main_session.h"

namespace Dialogs {

bool MatchesNameWords(not_null<Entry*> entry, const QStringList &words) {
	const auto &names = entry->chatListNameWords();
	return ranges::all_of(words, [&](const QString &word) {
		return ranges::any_of(names, [&](const QString &name) {
			return name.startsWith(word);
		});
	});
}

IndexedList::IndexedList(SortMode sortMode, FilterId filterId)
: _sortMode(sortMode)
, _filterId(filterId)
, _list(sortMode, filterId)
, _empty(sortMode, filterId) {
}

RowsByLetter IndexedList::addToEnd(Key key) {
	if (const auto row = _list.getRow(key)) {
		return { row };
	}

	auto result = RowsByLetter{ _list.addToEnd(key) };
	if (key.entry()->pendingRemoval()) {
		_list.setHidden(result.main, true);
	}
	for (const auto &ch : key.entry()->chatListFirstLetters()) {
		auto j = _index.find(ch);
		if (j == _index.cend()) {
			j = _index.emplace(ch, _sortMode, _filterId).first;
		}
		result.letters.emplace(ch, j->second.addToEnd(key));
	}
	++_dateVersion;
	return result;
}

Row *IndexedList::addByName(Key key) {
	if (const auto row = _list.getRow(key)) {
		return row;
	}

	const auto result = _list.addByName(key);
	for (const auto &ch : key.entry()->chatListFirstLetters()) {
		auto j = _index.find(ch);
		if (j == _index.cend()) {
			j = _index.emplace(ch, _sortMode, _filterId).first;
		}
		j->second.addByName(key);
	}
	return result;
}

void IndexedList::setHidden(not_null<Row*> row, bool hidden) {
	_list.setHidden(row, hidden);
	++_dateVersion;
}

void IndexedList::adjustByDate(const RowsByLetter &links) {
	_list.adjustByDate(links.main);
	++_dateVersion;
}

bool IndexedList::updateHeights(float64 narrowRatio) {
	return _list.updateHeights(narrowRatio);
}

bool IndexedList::updateHeight(Key key, float64 narrowRatio) {
	return _list.updateHeight(key, narrowRatio);
}

void IndexedList::moveToTop(Key key) {
	if (_list.moveToTop(key)) {
		++_dateVersion;
	}
}

void IndexedList::movePinned(Row *row, int deltaSign) {
	auto swapPinnedIndexWith = find(row);
	Assert(swapPinnedIndexWith != cend());
	if (deltaSign > 0) {
		++swapPinnedIndexWith;
	} else {
		Assert(swapPinnedIndexWith != cbegin());
		--swapPinnedIndexWith;
	}
	row->key().entry()->owner().reorderTwoPinnedChats(
		_filterId,
		row->key(),
		(*swapPinnedIndexWith)->key());
}

void IndexedList::peerNameChanged(
		not_null<PeerData*> peer,
		const base::flat_set<QChar> &oldLetters) {
	Expects(_sortMode != SortMode::Date);

	if (const auto history = peer->owner().historyLoaded(peer)) {
		if (_sortMode == SortMode::Name) {
			adjustByName(history, oldLetters);
		} else {
			adjustNames(FilterId(), history, oldLetters);
		}
	}
}

void IndexedList::peerNameChanged(
		FilterId filterId,
		not_null<PeerData*> peer,
		const base::flat_set<QChar> &oldLetters) {
	Expects(_sortMode == SortMode::Date);

	if (const auto history = peer->owner().historyLoaded(peer)) {
		adjustNames(filterId, history, oldLetters);
	}
}

void IndexedList::entryNameChanged(
		FilterId filterId,
		Key key,
		const base::flat_set<QChar> &oldLetters) {
	Expects(_sortMode == SortMode::Date);

	adjustNames(filterId, key, oldLetters);
}

void IndexedList::adjustByName(
		Key key,
		const base::flat_set<QChar> &oldLetters) {
	Expects(_sortMode == SortMode::Name);

	const auto mainRow = _list.adjustByName(key);
	if (!mainRow) return;

	auto toRemove = oldLetters;
	auto toAdd = base::flat_set<QChar>();
	for (const auto &ch : key.entry()->chatListFirstLetters()) {
		auto j = toRemove.find(ch);
		if (j == toRemove.cend()) {
			toAdd.insert(ch);
		} else {
			toRemove.erase(j);
			if (auto it = _index.find(ch); it != _index.cend()) {
				it->second.adjustByName(key);
			}
		}
	}
	for (auto ch : toRemove) {
		if (auto it = _index.find(ch); it != _index.cend()) {
			it->second.remove(key, mainRow);
		}
	}
	if (!toAdd.empty()) {
		for (auto ch : toAdd) {
			auto j = _index.find(ch);
			if (j == _index.cend()) {
				j = _index.emplace(ch, _sortMode, _filterId).first;
			}
			j->second.addByName(key);
		}
	}
}

void IndexedList::adjustNames(
		FilterId filterId,
		Key key,
		const base::flat_set<QChar> &oldLetters) {
	auto mainRow = _list.getRow(key);
	if (!mainRow) return;

	const auto entry = key.entry();
	auto toRemove = oldLetters;
	auto toAdd = base::flat_set<QChar>();
	for (const auto &ch : entry->chatListFirstLetters()) {
		auto j = toRemove.find(ch);
		if (j == toRemove.cend()) {
			toAdd.insert(ch);
		} else {
			toRemove.erase(j);
		}
	}
	for (auto ch : toRemove) {
		if (_sortMode == SortMode::Date) {
			entry->removeChatListEntryByLetter(filterId, ch);
		}
		if (auto it = _index.find(ch); it != _index.cend()) {
			it->second.remove(key, mainRow);
		}
	}
	for (auto ch : toAdd) {
		auto j = _index.find(ch);
		if (j == _index.cend()) {
			j = _index.emplace(ch, _sortMode, _filterId).first;
		}
		auto row = j->second.addToEnd(key);
		if (_sortMode == SortMode::Date) {
			entry->addChatListEntryByLetter(filterId, ch, row);
		}
	}
	++_dateVersion;
}

void IndexedList::freeze() {
	_list.freeze();
	for (auto &[ch, list] : _index) {
		list.freeze();
	}
}

void IndexedList::unfreeze() {
	_list.unfreeze();
	for (auto &[ch, list] : _index) {
		list.unfreeze();
	}
}

void IndexedList::remove(Key key, Row *replacedBy) {
	if (_list.remove(key, replacedBy)) {
		for (const auto &ch : key.entry()->chatListFirstLetters()) {
			if (const auto it = _index.find(ch); it != _index.cend()) {
				it->second.remove(key, replacedBy);
			}
		}
	}
}

void IndexedList::clear() {
	_list.clear();
	_index.clear();
}

const List *IndexedList::filtered(QChar ch) const {
	const auto i = _index.find(ch);
	if (i == _index.end()) {
		return nullptr;
	}
	auto &list = i->second;
	if (_sortMode == SortMode::Date
		&& list.dateOrderVersion() != _dateVersion) {
		list.sortByDate();
		list.markDateOrderVersion(_dateVersion);
	}
	return &list;
}

std::vector<not_null<Row*>> IndexedList::filtered(
		const QStringList &words) const {
	const auto minimal = [&]() -> const Dialogs::List* {
		if (empty()) {
			return nullptr;
		}
		auto result = (const Dialogs::List*)nullptr;
		for (const auto &word : words) {
			if (word.isEmpty()) {
				continue;
			}
			const auto found = filtered(word[0]);
			if (!found || found->empty()) {
				return nullptr;
			} else if (!result || result->size() > found->size()) {
				result = found;
			}
		}
		return result;
	}();
	auto result = std::vector<not_null<Row*>>();
	if (!minimal || minimal->empty()) {
		return result;
	}
	result.reserve(minimal->size());
	for (const auto &row : *minimal) {
		if (!row->entry()->pendingRemoval()
			&& MatchesNameWords(row->entry(), words)) {
			result.push_back(row);
		}
	}
	return result;
}

} // namespace Dialogs
