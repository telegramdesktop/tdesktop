/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_translation.h"

#include "data/data_changes.h"
#include "history/history.h"
#include "main/main_session.h"

namespace {

using UpdateFlag = Data::HistoryUpdate::Flag;

} // namespace

HistoryTranslation::HistoryTranslation(
	not_null<History*> history,
	const LanguageId &offerFrom)
: _history(history) {
	this->offerFrom(offerFrom);
}

void HistoryTranslation::offerFrom(LanguageId id) {
	if (_offerFrom == id) {
		return;
	}
	_offerFrom = id;
	auto &changes = _history->session().changes();
	changes.historyUpdated(_history, UpdateFlag::TranslateFrom);
}

LanguageId HistoryTranslation::offeredFrom() const {
	return _offerFrom;
}

void HistoryTranslation::translateTo(LanguageId id) {
	if (_translatedTo == id) {
		return;
	}
	_translatedTo = id;
	auto &changes = _history->session().changes();
	changes.historyUpdated(_history, UpdateFlag::TranslatedTo);
}

LanguageId HistoryTranslation::translatedTo() const {
	return _translatedTo;
}

void HistoryTranslation::setChosen(bool chosen) {
	_chosen = chosen;
}

bool HistoryTranslation::chosen() const {
	return _chosen;
}

bool History::translationOffered() const {
	return _newsTranslation
		? _newsTranslation->found
		: !!translateOfferedFrom();
}

void History::chooseTranslateTo(LanguageId id, bool translate) {
	if (id) {
		_translateToChosen = id;
	}
	if (translate) {
		_translateTurnedOff = !id;
	}
	if (_newsTranslation) {
		if (id && _newsTranslation->from == id) {
			_newsTranslation->from = LanguageId();
			_newsTranslation->found = false;
		}
		session().changes().historyUpdated(
			this,
			UpdateFlag::TranslateFrom | UpdateFlag::TranslatedTo);
	} else if (_translation && translate) {
		_translation->setChosen(!!id);
	}
}

void History::startNewsTranslation(
		LanguageId to,
		std::vector<LanguageId> skip) {
	const auto disabled = (peer->translationFlag()
		== PeerData::TranslationFlag::Disabled);
	if (!disabled
		&& _newsTranslation
		&& _newsTranslation->to == to
		&& _newsTranslation->skip == skip) {
		return;
	}
	finishNewsTranslation();
	if (disabled || (translatedTo() && _translation->chosen())) {
		return;
	}
	_newsTranslation = std::make_unique<HistoryNewsTranslation>(
		HistoryNewsTranslation{ .to = to, .skip = std::move(skip) });
	session().changes().historyUpdated(
		this,
		UpdateFlag::TranslateFrom | UpdateFlag::TranslatedTo);
}

bool History::offerNewsTranslation(LanguageId from) {
	Expects(_newsTranslation != nullptr);

	const auto news = _newsTranslation.get();
	if (from == newsTranslateTo() || ranges::contains(news->skip, from)) {
		return false;
	} else if (!news->found || (from && !news->from)) {
		news->found = true;
		news->from = from;
		session().changes().historyUpdated(
			this,
			UpdateFlag::TranslateFrom | UpdateFlag::TranslatedTo);
	}
	return true;
}

void History::finishNewsTranslation() {
	if (base::take(_newsTranslation)) {
		session().changes().historyUpdated(
			this,
			UpdateFlag::TranslateFrom | UpdateFlag::TranslatedTo);
	}
}

LanguageId History::newsTranslateTo() const {
	return !_newsTranslation
		? LanguageId()
		: _translateToChosen
		? _translateToChosen
		: _newsTranslation->to;
}
