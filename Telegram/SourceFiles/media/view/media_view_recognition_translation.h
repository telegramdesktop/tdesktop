/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "media/view/media_view_recognition_selection.h"
#include "ui/text/text.h"

#include <list>

class History;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class TranslateProvider;
} // namespace Ui

namespace Media::View {

class RecognitionTranslation final {
public:
	RecognitionTranslation(
		const RecognitionResult &source,
		RecognitionSelection &selection,
		const QImage &image);
	~RecognitionTranslation();

	void translate(
		not_null<Main::Session*> session,
		History *history,
		std::vector<RecognitionSpan> spans,
		Fn<void(QString)> toast,
		Fn<void()> repaint);
	void clear();
	void invalidateImage();

	[[nodiscard]] bool active() const { return _provider != nullptr; }
	[[nodiscard]] const RecognitionResult &result() const { return _result; }
	[[nodiscard]] RecognitionSelection &selection() { return _selection; }
	[[nodiscard]] const QImage &image(Qt::Orientations flip);

private:
	struct Request;
	using Requests = std::list<Request>;

	void sendBatch(Requests::iterator i);
	void batchDone(Requests::iterator i);

	struct Row {
		RecognitionSpan span;
		Ui::Text::String text;
		qreal left = 0.;
		qreal scale = 1.;
	};

	const RecognitionResult &_source;
	RecognitionSelection &_sourceSelection;
	const QImage &_original;
	std::unique_ptr<Ui::TranslateProvider> _provider;
	RecognitionResult _result;
	RecognitionSelection _selection;
	Requests _requests;
	std::vector<Row> _rows;
	QImage _image;
};

} // namespace Media::View
