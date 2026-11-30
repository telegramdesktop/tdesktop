/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "data/data_file_origin.h"
#include "speech/speech_recognizer.h"

class DocumentData;

namespace Core {
class FileLocation;
} // namespace Core

namespace Data {
class DocumentMedia;
} // namespace Data

namespace Speech {

enum class TranscriptionResult : uchar {
	Done,
	Unavailable,
	TooLong,
	Failed,
};

class Transcriber final : public base::has_weak_ptr {
public:
	using Unit = Recognizer::Unit;

	Transcriber(
		not_null<DocumentData*> document,
		Data::FileOrigin origin,
		Fn<void(std::vector<Unit>)> piece,
		Fn<void(TranscriptionResult)> done);
	~Transcriber();

	void start();

private:
	struct Heard;

	static void Listen(
		const Core::FileLocation &location,
		const QByteArray &bytes,
		const std::shared_ptr<const TinylidModel> &identifier,
		const std::shared_ptr<std::atomic<bool>> &stopped,
		const base::weak_ptr<Transcriber> &weak);
	static void Recognize(
		std::shared_ptr<const tinyasr_models> models,
		const QByteArray &codes,
		std::vector<int16> samples,
		const std::shared_ptr<std::atomic<bool>> &stopped,
		const base::weak_ptr<Transcriber> &weak);

	void checkLoaded();
	void acquireIdentifier();
	void listen(std::shared_ptr<const TinylidModel> identifier);
	void heard(Heard result);
	void recognize(
		std::shared_ptr<const tinyasr_models> models,
		QByteArray codes);
	void finish(TranscriptionResult result);

	const not_null<DocumentData*> _document;
	const Data::FileOrigin _origin;
	const Fn<void(std::vector<Unit>)> _piece;
	Fn<void(TranscriptionResult)> _done;
	const std::shared_ptr<std::atomic<bool>> _stopped;
	std::shared_ptr<Data::DocumentMedia> _media;
	std::vector<int16> _samples;
	rpl::lifetime _load;

};

} // namespace Speech
