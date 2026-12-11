/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_transcription_unit.h"

class HistoryItem;

struct HistoryTranscription {
	QString text;
	std::vector<Data::TranscriptionUnit> units;
};

[[nodiscard]] bool IsSavedTranscription(
	bool transcribed,
	const QString &text,
	const MTPMessageMedia *media);
[[nodiscard]] HistoryTranscription ParseSavedTranscription(
	bool transcribed,
	const QString &text,
	const MTPVector<MTPTranscriptionTimestamp> *timestamps,
	const MTPMessageMedia *media);
[[nodiscard]] HistoryTranscription HistoryItemTranscription(
	not_null<const HistoryItem*> item);
