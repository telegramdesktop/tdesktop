/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/field_rewrite_animation.h"

#include "base/random.h"
#include "ui/effects/animation_value.h"
#include "ui/effects/message_sending_text_flight.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/power_saving.h"

#include "styles/style_widgets.h"

#include <QtGui/QAbstractTextDocumentLayout>
#include <QtGui/QGlyphRun>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtGui/QTextLayout>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTextEdit>

namespace Ui {
namespace {

constexpr auto kSweepDuration = crl::time(330);
constexpr auto kStaggerMax = crl::time(17);
constexpr auto kStaggerTotal = crl::time(90);
constexpr auto kAccentFrom = crl::time(250);
constexpr auto kAccentTill = crl::time(570);
constexpr auto kAccentFade = crl::time(200);
constexpr auto kGlowRise = crl::time(180);
constexpr auto kDuration = crl::time(770);

constexpr auto kBandLines = 0.75;
constexpr auto kNoiseCell = 0.09;
constexpr auto kGlowLift = 28.;
constexpr auto kGlowMin = 0.1;
constexpr auto kGlowMax = 0.4;

struct VisibleLine {
	QTextBlock block;
	QTextLine line;
	QPointF origin;
	int top = 0;
	int bottom = 0;
	int ordinal = 0;
};

struct WordPlace {
	int position = 0;
	int ordinal = 0;
	int right = 0;
	int index = 0;
	crl::time fade = 0;
};

struct WordSegment {
	QRect rect;
	int word = 0;
};

[[nodiscard]] bool DecorationsDisabled() {
	return anim::Disabled() || PowerSaving::On(PowerSaving::kChatEffects);
}

[[nodiscard]] QRectF Logical(QRect device, int ratio) {
	return QRectF(
		device.x() / float64(ratio),
		device.y() / float64(ratio),
		device.width() / float64(ratio),
		device.height() / float64(ratio));
}

[[nodiscard]] float64 Luma(const QColor &color) {
	return 0.2126 * color.red()
		+ 0.7152 * color.green()
		+ 0.0722 * color.blue();
}

[[nodiscard]] float64 GlowPeak(const QColor &accent, const QColor &bg) {
	const auto contrast = Luma(accent) - Luma(bg);
	return (contrast > 0.)
		? std::clamp(kGlowLift / contrast, kGlowMin, kGlowMax)
		: 0.;
}

[[nodiscard]] float64 GlowAt(crl::time elapsed) {
	if (elapsed < kGlowRise) {
		return anim::easeOutCubic(1., elapsed / float64(kGlowRise));
	}
	const auto progress = (elapsed - kGlowRise)
		/ float64(kDuration - kGlowRise);
	return 1. - anim::sineInOut(1., std::min(progress, 1.));
}

[[nodiscard]] std::vector<VisibleLine> CollectVisibleLines(
		not_null<InputField*> field) {
	const auto edit = field->rawTextEdit();
	const auto document = field->document();
	const auto layout = document->documentLayout();
	const auto origin = QPointF(edit->viewport()->pos()) - QPointF(
		edit->horizontalScrollBar()->value(),
		edit->verticalScrollBar()->value());
	const auto height = edit->height();
	auto result = std::vector<VisibleLine>();
	auto ordinal = 0;
	for (auto block = document->begin(); block.isValid(); block = block.next()) {
		const auto position = layout->blockBoundingRect(block).topLeft()
			+ origin;
		const auto text = block.layout();
		const auto count = text ? text->lineCount() : 0;
		if (count <= 0) {
			continue;
		} else if (position.y() >= height) {
			break;
		}
		for (auto i = 0; i != count; ++i) {
			const auto line = text->lineAt(i);
			const auto top = position.y() + line.y();
			const auto bottom = top + line.height();
			if (bottom > 0. && top < height) {
				result.push_back({
					.block = block,
					.line = line,
					.origin = position,
					.top = int(std::floor(top)),
					.bottom = int(std::ceil(bottom)),
					.ordinal = ordinal + i,
				});
			}
		}
		ordinal += count;
	}
	return result;
}

[[nodiscard]] bool SeparatesWords(QChar ch) {
	return ch.isSpace() || (ch == QChar::ObjectReplacementCharacter);
}

void AddWord(
		const VisibleLine &visible,
		int from,
		int till,
		std::vector<WordPlace> &words,
		std::vector<WordSegment> &segments) {
	const auto word = int(words.size());
	const auto before = segments.size();
	auto right = std::numeric_limits<int>::min();
	for (const auto &run : visible.line.glyphRuns(from, till - from)) {
		const auto bounds = run.boundingRect();
		if (bounds.width() <= 0.) {
			continue;
		}
		const auto left = int(std::floor(visible.origin.x() + bounds.x()));
		const auto edge = int(std::ceil(
			visible.origin.x() + bounds.x() + bounds.width()));
		segments.push_back({
			.rect = QRect(
				left,
				visible.top,
				edge - left,
				visible.bottom - visible.top),
			.word = word,
		});
		right = std::max(right, edge);
	}
	if (segments.size() > before) {
		words.push_back({
			.position = visible.block.position() + from,
			.ordinal = visible.ordinal,
			.right = right,
		});
	}
}

void CollectWords(
		const VisibleLine &visible,
		std::vector<WordPlace> &words,
		std::vector<WordSegment> &segments) {
	const auto text = visible.block.text();
	const auto from = visible.line.textStart();
	const auto till = std::min(
		from + visible.line.textLength(),
		int(text.size()));
	auto start = -1;
	for (auto i = from; i < till; ++i) {
		if (!SeparatesWords(text[i])) {
			if (start < 0) {
				start = i;
			}
		} else if (start >= 0) {
			AddWord(visible, start, i, words, segments);
			start = -1;
		}
	}
	if (start >= 0) {
		AddWord(visible, start, till, words, segments);
	}
}

[[nodiscard]] QImage GrabAccented(
		not_null<InputField*> field,
		const QColor &accent,
		const QColor &bg) {
	const auto edit = field->rawTextEdit();
	auto selection = QTextEdit::ExtraSelection();
	selection.cursor = QTextCursor(field->document().get());
	selection.cursor.select(QTextCursor::Document);
	selection.format.setForeground(accent);
	const auto was = edit->extraSelections();
	edit->setExtraSelections({ selection });
	auto result = GrabFieldWithoutCaret(edit);
	edit->setExtraSelections(was);
	{
		auto p = QPainter(&result);
		p.setCompositionMode(QPainter::CompositionMode_DestinationOver);
		p.fillRect(QRect(QPoint(), edit->size()), bg);
	}
	return result;
}

} // namespace

FieldRewriteAnimation::FieldRewriteAnimation(not_null<InputField*> field)
: _field(field)
, _animation([=](crl::time now) { return tick(now); }) {
	const auto edit = field->rawTextEdit();
	if (DecorationsDisabled()
		|| !edit->isVisible()
		|| edit->size().isEmpty()) {
		return;
	}
	_ratio = style::DevicePixelRatio();
	_old = GrabFieldWithoutCaret(edit);
	for (const auto &line : CollectVisibleLines(field)) {
		_oldRows.push_back({ .top = line.top, .bottom = line.bottom });
	}
}

FieldRewriteAnimation::~FieldRewriteAnimation() = default;

bool FieldRewriteAnimation::start(QColor accent, bool glow) {
	const auto edit = _field->rawTextEdit();
	if (_old.isNull()
		|| DecorationsDisabled()
		|| !edit->isVisible()
		|| edit->size().isEmpty()
		|| (style::DevicePixelRatio() != _ratio)) {
		clear();
		return false;
	}
	_width = edit->width();
	const auto &st = _field->st();
	const auto margin = int(std::round(
		_field->document()->documentMargin()));
	const auto viewport = edit->viewport()->geometry();
	const auto line = st.style.font->height;
	_accentColor = accent;
	_bg = st.textBg->c;
	_glow = glow ? GlowPeak(accent, _bg) : 0.;
	_left = viewport.x() + margin;
	_textWidth = std::max(viewport.width() - 2 * margin, 1);
	_band = std::max(int(std::round(kBandLines * line * _ratio)), 1);
	_cell = std::max(int(std::round(kNoiseCell * line * _ratio)), 1);
	_noiseColumns = (_old.width() + _cell - 1) / _cell;
	_noise.resize(_noiseColumns * ((_old.height() + _cell - 1) / _cell));
	base::RandomFill(bytes::make_span(_noise));
	_startScroll = _field->scrollTop().current();

	_overlay = base::make_unique_q<RpWidget>(edit.get());
	const auto raw = _overlay.get();
	raw->setAttribute(Qt::WA_TransparentForMouseEvents);
	raw->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(raw);
		paint(p);
	}, raw->lifetime());
	build();

	_field->scrollTop().changes() | rpl::on_next([=] {
		rebuild();
	}, _lifetime);
	const auto fieldWidth = _field->width();
	_field->sizeValue() | rpl::skip(1) | rpl::on_next([=](QSize size) {
		// The inner editor is resized only after this notification.
		if (size.width() != fieldWidth) {
			finish();
		} else {
			rebuild();
		}
	}, _lifetime);
	rpl::merge(
		_field->changes(),
		style::PaletteChanged()
	) | rpl::on_next([=] {
		finish();
	}, _lifetime);

	_started = crl::now();
	raw->show();
	raw->raise();
	_animation.start();
	return true;
}

void FieldRewriteAnimation::build() {
	const auto size = _field->rawTextEdit()->size();
	const auto lines = CollectVisibleLines(_field);
	const auto initial = !_rows;
	if (initial && !lines.empty()) {
		_firstOrdinal = lines.front().ordinal;
		if (!_oldRows.empty()) {
			_anchor = lines.front().top - _oldRows.front().top;
		}
	}
	_shift = _anchor - (_field->scrollTop().current() - _startScroll);

	auto words = std::vector<WordPlace>();
	auto segments = std::vector<WordSegment>();
	_strips.clear();
	for (const auto &line : lines) {
		_strips.push_back({
			.top = line.top,
			.bottom = line.bottom,
			.index = line.ordinal - _firstOrdinal,
		});
		CollectWords(line, words, segments);
	}
	const auto covered = _strips.empty() ? 0 : _strips.back().bottom;
	for (const auto &row : _oldRows) {
		const auto top = std::max(row.top + _shift, covered);
		const auto bottom = row.bottom + _shift;
		if (top < bottom && top < size.height()) {
			_strips.push_back({
				.top = top,
				.bottom = bottom,
				.index = _strips.empty() ? 0 : (_strips.back().index + 1),
			});
		}
	}
	for (auto i = 1; i < int(_strips.size()); ++i) {
		_strips[i - 1].bottom = _strips[i].top;
	}
	if (!_strips.empty()) {
		_strips.front().top = 0;
		_strips.back().bottom = size.height();
	}

	if (initial) {
		_rows = std::max(int(_strips.size()), 1);
		_stagger = std::min(
			float64(kStaggerMax),
			kStaggerTotal / float64(std::max(_rows - 1, 1)));
		_rowDuration = kSweepDuration - _stagger * (_rows - 1);
	}
	for (auto &strip : _strips) {
		strip.index = std::clamp(strip.index, 0, _rows - 1);
	}
	for (auto &word : words) {
		word.index = std::clamp(word.ordinal - _firstOrdinal, 0, _rows - 1);
		word.fade = wordFade(word.position, word.index, word.right);
	}
	_segments.clear();
	_segments.reserve(segments.size());
	for (const auto &segment : segments) {
		const auto &word = words[segment.word];
		_segments.push_back({
			.rect = segment.rect,
			.fade = word.fade,
			.index = word.index,
		});
	}

	_accent = GrabAccented(_field, _accentColor, _bg);
	const auto height = size.height() * _ratio;
	if (_scratch.width() < _band || _scratch.height() < height) {
		_scratch = QImage(
			_band,
			height,
			QImage::Format_ARGB32_Premultiplied);
	}
	_overlay->setGeometry(QRect(QPoint(), size));
}

void FieldRewriteAnimation::rebuild() {
	if (!_overlay) {
		return;
	}
	_overlay->hide();
	build();
	_overlay->show();
}

void FieldRewriteAnimation::finish() {
	_animation.stop();
	clear();
}

void FieldRewriteAnimation::clear() {
	_overlay = nullptr;
	_old = QImage();
	_accent = QImage();
	_scratch = QImage();
	_oldRows.clear();
	_strips.clear();
	_segments.clear();
	_noise.clear();
}

bool FieldRewriteAnimation::tick(crl::time now) {
	if (!_overlay) {
		return false;
	} else if ((now - _started >= kDuration)
		|| (style::DevicePixelRatio() != _ratio)) {
		clear();
		return false;
	}
	_overlay->update();
	return true;
}

float64 FieldRewriteAnimation::frontAt(int index, crl::time elapsed) const {
	const auto progress = std::clamp(
		(elapsed - index * _stagger) / _rowDuration,
		0.,
		1.);
	return _left + (_textWidth + _band / float64(_ratio)) * progress;
}

crl::time FieldRewriteAnimation::wordFade(int position, int index, int right) {
	auto i = _wordRandom.find(position);
	if (i == end(_wordRandom)) {
		i = _wordRandom.emplace(position, _random.value()).first;
	}
	const auto zone = _textWidth + _band / float64(_ratio);
	const auto progress = std::clamp((right - _left) / zone, 0., 1.);
	const auto reveal = index * _stagger + _rowDuration * progress;
	const auto from = std::max(reveal, float64(kAccentFrom));
	return crl::time(std::round(from + (kAccentTill - from) * i->second));
}

void FieldRewriteAnimation::paint(QPainter &p) {
	const auto elapsed = crl::now() - _started;
	if (elapsed < kSweepDuration) {
		for (const auto &strip : _strips) {
			paintStrip(p, strip, elapsed);
		}
	}
	paintAccent(p, elapsed);
	paintGlow(p, elapsed);
}

void FieldRewriteAnimation::paintStrip(
		QPainter &p,
		const Row &strip,
		crl::time elapsed) {
	const auto width = _width * _ratio;
	const auto front = int(std::round(
		frontAt(strip.index, elapsed) * _ratio));
	const auto top = strip.top * _ratio;
	const auto bottom = strip.bottom * _ratio;
	if (front >= width || top >= bottom) {
		return;
	}
	p.fillRect(
		Logical(QRect(front, top, width - front, bottom - top), _ratio),
		_bg);
	const auto shift = _shift * _ratio;
	const auto from = std::max(top, shift);
	const auto till = std::min(bottom, shift + _old.height());
	if (from >= till) {
		return;
	}
	const auto edge = std::min(width, _old.width());
	const auto intact = std::min(front + _band, edge);
	if (intact < edge) {
		const auto target = QRect(intact, from, edge - intact, till - from);
		p.drawImage(
			Logical(target, _ratio),
			_old,
			target.translated(0, -shift));
	}
	paintDissolve(p, front, intact, from, till);
}

void FieldRewriteAnimation::paintDissolve(
		QPainter &p,
		int from,
		int till,
		int top,
		int bottom) {
	const auto columns = std::min(till - from, _scratch.width());
	const auto lines = std::min(bottom - top, _scratch.height());
	if (columns <= 0 || lines <= 0) {
		return;
	}
	const auto shift = _shift * _ratio;
	const auto sourceStride = _old.bytesPerLine() / 4;
	const auto targetStride = _scratch.bytesPerLine() / 4;
	const auto source = reinterpret_cast<const uint32*>(_old.constBits());
	const auto target = reinterpret_cast<uint32*>(_scratch.bits());
	for (auto y = 0; y != lines; ++y) {
		const auto line = top - shift + y;
		const auto noise = _noise.data() + (line / _cell) * _noiseColumns;
		const auto input = source + line * sourceStride;
		const auto output = target + y * targetStride;
		for (auto x = 0; x != columns; ++x) {
			const auto column = from + x;
			const auto keep = ((2 * x + 1) << 8) / (2 * _band);
			output[x] = (noise[column / _cell] < keep) ? input[column] : 0;
		}
	}
	p.drawImage(
		Logical(QRect(from, top, columns, lines), _ratio),
		_scratch,
		QRect(0, 0, columns, lines));
}

void FieldRewriteAnimation::paintAccent(QPainter &p, crl::time elapsed) {
	const auto bounds = QRect(QPoint(), _accent.size());
	for (const auto &segment : _segments) {
		const auto faded = (elapsed - segment.fade) / float64(kAccentFade);
		if (faded >= 1.) {
			continue;
		}
		const auto front = int(std::round(
			frontAt(segment.index, elapsed) * _ratio));
		auto source = QRect(
			segment.rect.topLeft() * _ratio,
			segment.rect.size() * _ratio).intersected(bounds);
		source.setRight(std::min(source.right(), front - 1));
		if (source.isEmpty()) {
			continue;
		}
		p.setOpacity(1. - std::max(faded, 0.));
		p.drawImage(Logical(source, _ratio), _accent, source);
	}
	p.setOpacity(1.);
}

void FieldRewriteAnimation::paintGlow(QPainter &p, crl::time elapsed) {
	const auto alpha = _glow * GlowAt(elapsed);
	if (alpha <= 0.) {
		return;
	}
	auto color = _accentColor;
	color.setAlphaF(color.alphaF() * alpha);
	p.fillRect(QRect(QPoint(), _overlay->size()), color);
}

} // namespace Ui
