/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_item_transcription.h"

#include "api/api_transcribes.h"
#include "history/history_item.h"
#include "history/history_item_components.h"

bool IsSavedTranscription(
		bool transcribed,
		const QString &text,
		const MTPMessageMedia *media) {
	if (!transcribed
		|| text.isEmpty()
		|| !media
		|| media->type() != mtpc_messageMediaDocument) {
		return false;
	}
	const auto &data = media->c_messageMediaDocument();
	const auto document = data.vdocument();
	return (data.is_voice() || data.is_round())
		&& !data.vttl_seconds()
		&& document
		&& (document->type() == mtpc_document);
}

HistoryTranscription ParseSavedTranscription(
		bool transcribed,
		const QString &text,
		const MTPVector<MTPTranscriptionTimestamp> *timestamps,
		const MTPMessageMedia *media) {
	if (!IsSavedTranscription(transcribed, text, media)) {
		return {};
	}
	const auto round = media->c_messageMediaDocument().is_round();
	return {
		.text = text,
		.units = Api::TranscriptionUnits(text, round ? nullptr : timestamps),
	};
}

HistoryTranscription HistoryItemTranscription(
		not_null<const HistoryItem*> item) {
	const auto saved = item->Get<HistoryMessageTranscription>();
	return saved
		? HistoryTranscription{ saved->text, saved->units }
		: HistoryTranscription();
}
