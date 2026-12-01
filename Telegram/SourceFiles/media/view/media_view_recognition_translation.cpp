/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/view/media_view_recognition_translation.h"

#include "base/algorithm.h"
#include "base/weak_ptr.h"
#include "boxes/translate_box.h"
#include "lang/lang_keys.h"
#include "lang/translate_provider.h"
#include "ui/painter.h"

#include "styles/style_media_view.h"

#include <deque>

namespace Media::View {
namespace {

struct TranslationBatch {
	int first = 0;
	std::vector<Ui::TranslateProviderRequest> requests;
};

struct TranslationPart {
	int row = 0;
	QString translated;
	bool received = false;
};

} // namespace

struct RecognitionTranslation::Request : base::has_weak_ptr {
	std::deque<TranslationBatch> batches;
	std::vector<TranslationPart> parts;
	std::vector<RecognitionSpan> spans;
	LanguageId to;
	Fn<void(QString)> toast;
	Fn<void()> repaint;
};

RecognitionTranslation::RecognitionTranslation(
	const RecognitionResult &source,
	RecognitionSelection &selection,
	const QImage &image)
: _source(source)
, _sourceSelection(selection)
, _original(image) {
}

RecognitionTranslation::~RecognitionTranslation() = default;

void RecognitionTranslation::invalidateImage() {
	_image = {};
}

void RecognitionTranslation::clear() {
	_selection.clear();
	_selection.setSources(&_result, &_original);
	_result = {};
	_requests.clear();
	_provider = nullptr;
	_rows = std::vector<Row>();
	_image = {};
}

void RecognitionTranslation::translate(
		not_null<Main::Session*> session,
		History *history,
		std::vector<RecognitionSpan> spans,
		Fn<void(QString)> toast,
		Fn<void()> repaint) {
	if (spans.empty()) {
		for (auto i = 0; i != _source.items.size(); ++i) {
			const auto length = int(_source.items[i].text.size());
			spans.push_back({ i, 0, length });
		}
	}
	constexpr auto kMaxRows = 20;
	constexpr auto kMaxLength = 4096;
	const auto i = _requests.emplace(_requests.end());
	auto &batches = i->batches;
	auto &parts = i->parts;
	auto length = 0;
	for (auto row = 0; row != spans.size(); ++row) {
		const auto &span = spans[row];
		const auto line = _source.items[span.item].text.mid(
			span.from,
			span.till - span.from);
		for (auto offset = qsizetype(0); offset < line.size();) {
			auto count = std::min<qsizetype>(
				line.size() - offset,
				kMaxLength);
			if (offset + count < line.size()
				&& line[offset + count - 1].isHighSurrogate()) {
				--count;
			}
			if (batches.empty()
				|| batches.back().requests.size() == kMaxRows
				|| length + count > kMaxLength) {
				batches.push_back({ .first = int(parts.size()) });
				length = 0;
			}
			batches.back().requests.push_back({
				.text = { line.mid(offset, count) },
			});
			parts.push_back({ .row = row });
			length += count;
			offset += count;
		}
	}
	if (!_provider) {
		_provider = Ui::CreateTranslateProvider(session);
	}
	i->spans = std::move(spans);
	i->to = history
		? Ui::ChooseTranslateTo(history)
		: Ui::ChooseTranslateTo(LanguageId());
	i->toast = toast;
	i->repaint = repaint;
	sendBatch(i);
	repaint();
	toast(tr::lng_bot_languages_translating_title(tr::now));
}

void RecognitionTranslation::sendBatch(Requests::iterator i) {
	const auto next = crl::guard(&*i, [=] { batchDone(i); });
	if (i->batches.empty()) {
		crl::on_main(next);
		return;
	}
	auto batch = std::move(i->batches.front());
	i->batches.pop_front();
	const auto store = [=, first = batch.first](int index, auto result) {
		auto &part = i->parts[first + index];
		part.received = true;
		if (result.text) {
			part.translated = std::move(result.text->text);
		}
	};
	_provider->requestBatch(
		std::move(batch.requests),
		i->to,
		crl::guard(&*i, store),
		[=] { crl::on_main(next); });
}

void RecognitionTranslation::batchDone(Requests::iterator i) {
	auto texts = QStringList(i->spans.size());
	auto failedRow = -1;
	for (const auto &[row, translated, received] : i->parts) {
		if (!received || translated.isEmpty()) {
			failedRow = row;
			texts[row].clear();
		} else if (row != failedRow) {
			texts[row] += translated;
		}
	}
	const auto success = !ranges::all_of(texts, &QString::isEmpty);
	if (success) {
		if (_rows.empty()) {
			_rows.resize(_source.items.size());
		}
		for (auto j = 0; j != texts.size(); ++j) {
			const auto &span = i->spans[j];
			auto &row = _rows[span.item];
			const auto &previous = row.span;
			if (!texts[j].isEmpty()
				&& (row.text.isEmpty()
					|| (span.from <= previous.from
						&& span.till >= previous.till))) {
				row.span = span;
				row.text.setText(
					st::mediaviewTextStyle,
					texts[j],
					{ .dir = Qt::LayoutDirectionAuto });
			}
		}
		invalidateImage();
	}
	const auto repaint = i->repaint;
	if (!i->batches.empty()) {
		sendBatch(i);
	} else {
		const auto toast = std::move(i->toast);
		_requests.erase(i);
		if (!success) {
			if (_requests.empty() && _rows.empty()) {
				clear();
			}
			toast(tr::lng_translate_box_error(tr::now));
		}
	}
	repaint();
}

const QImage &RecognitionTranslation::image(Qt::Orientations flip) {
	const auto count = _rows.size();
	if (!count || _original.isNull()) {
		return _original;
	} else if (!_image.isNull()) {
		return _image;
	}
	_image = _original;
	auto painter = QPainter(&_image);
	const auto quality = PainterHighQualityEnabler(painter);
	auto background = st::mediaviewCaptionBg->c;
	background.setAlphaF(0.92);
	const auto selection = _result.success
		? _selection.spans()
		: std::vector<RecognitionSpan>();
	const auto size = _source.coordinateSize;
	_result = { .coordinateSize = size, .success = true };
	_result.items.resize(count);
	for (auto i = 0; i != count; ++i) {
		auto &[span, text, left, scale] = _rows[i];
		if (text.isEmpty()) {
			continue;
		}
		const auto &item = _source.items[span.item];
		auto rect = (!span.from && span.till == item.text.size())
			? item.rect
			: _sourceSelection.bandFor(span.item, span.from, span.till);
		if (flip & Qt::Horizontal) {
			rect.moveLeft(size.width() - rect.right() - 1);
		}
		if (flip & Qt::Vertical) {
			rect.moveTop(size.height() - rect.bottom() - 1);
		}
		if (rect.isEmpty()) {
			continue;
		}
		const auto width = text.maxWidth();
		const auto height = text.minHeight();
		const auto frame = QRectF(rect);
		const auto radius = std::min(frame.width(), frame.height()) / 4.;
		const auto padY = radius / 3.;
		const auto content = frame.adjusted(radius, padY, -radius, -padY);
		scale = std::min(
			content.width() / (width + 2.),
			content.height() / (height + 2.));
		const auto origin = content.center()
			- QPointF(width, height) * (scale / 2.);
		left = origin.x();
		_result.items[i] = { text.toString(), rect };
		auto selected = TextSelection();
		for (const auto &range : selection) {
			if (range.item == i) {
				selected = { uint16(range.from), uint16(range.till) };
				break;
			}
		}
		painter.save();
		painter.setPen(Qt::NoPen);
		painter.setBrush(background);
		painter.drawRoundedRect(frame, radius, radius);
		painter.setPen(st::mediaviewCaptionFg);
		painter.translate(origin);
		painter.scale(scale, scale);
		text.draw(
			painter,
			{
				.availableWidth = width,
				.palette = &st::mediaviewTextPalette,
				.fullWidthSelection = false,
				.selection = selected,
			});
		painter.restore();
	}
	const auto cursorAt = [=](int index, qreal x) {
		const auto &row = _rows[index];
		auto request = Ui::Text::StateRequest();
		request.flags = Ui::Text::StateRequest::Flag::LookupSymbol;
		const auto localX = int(base::SafeRound((x - row.left) / row.scale));
		const auto state = row.text.getState(
			QPoint(localX, row.text.minHeight() / 2),
			row.text.maxWidth(),
			request);
		return state.symbol + int(state.afterSymbol);
	};
	_selection.setSources(&_result, &_original, cursorAt);
	return _image;
}

} // namespace Media::View
