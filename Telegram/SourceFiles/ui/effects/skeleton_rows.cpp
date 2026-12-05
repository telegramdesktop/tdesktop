/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/skeleton_rows.h"

#include "base/object_ptr.h"
#include "base/random.h"
#include "styles/palette.h"
#include "ui/effects/skeleton_glare.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/rp_widget.h"
#include "ui/ui_utility.h"

#include "styles/style_basic.h"
#include "styles/style_dialogs.h"
#include "styles/style_widgets.h"

namespace Ui::Skeleton {

Line::Line(int thickness, int skip, const QColor &color)
: _thickness(thickness)
, _skip(skip)
, _color(color) {
}

int Line::height() const {
	return _thickness + _skip;
}

void Line::paint(QPainter &p, int width) {
	auto hq = PainterHighQualityEnabler(p);

	p.setPen(Qt::NoPen);
	p.setBrush(_color);
	const auto radius = _thickness / 2.;
	p.drawRoundedRect(QRect(0, 0, width, _thickness), radius, radius);
}

namespace {

class TextRow final {
public:
	TextRow(const style::TextStyle &st);

	[[nodiscard]] int height() const;
	void paint(QPainter &p, int width);

private:
	const style::TextStyle &_st;

};

TextRow::TextRow(const style::TextStyle &st) : _st(st) {
}

int TextRow::height() const {
	return _st.lineHeight ? _st.lineHeight : _st.font->height;
}

void TextRow::paint(QPainter &p, int width) {
	auto hq = PainterHighQualityEnabler(p);

	p.setPen(Qt::NoPen);

	p.setBrush(st::windowBgOver);
	const auto h = _st.font->ascent;
	p.drawRoundedRect(
		0,
		height() - h - (height() - _st.font->height),
		width,
		h,
		h / 2,
		h / 2);
}

[[nodiscard]] const style::PeerListItem &PeerListItemFromDialogRow(
		rpl::lifetime &lifetime,
		const style::DialogRow &st) {
	using namespace style;
	const auto button = lifetime.make_state<OutlineButton>(OutlineButton{
		.textBgOver = st::windowBgOver,
	});
	const auto item = lifetime.make_state<PeerListItem>(PeerListItem{
		.height = st.height,
		.photoPosition = QPoint(st.padding.left(), st.padding.top()),
		.namePosition = QPoint(st.nameLeft, st.nameTop),
		.nameStyle = st::semiboldTextStyle,
		.statusPosition = QPoint(st.textLeft, st.textTop),
		.photoSize = st.photoSize,
		.button = { *button },
	});
	return *item;
}

void PaintPeerPhoto(QPainter &p, const style::PeerListItem &st) {
	p.drawEllipse(
		st.photoPosition.x(),
		st.photoPosition.y(),
		st.photoSize,
		st.photoSize);
}

template <typename Callback>
void PaintRows(
		QPainter &p,
		QRect clip,
		int height,
		int count,
		Callback paint) {
	const auto [from, till] = RowsInRange(
		clip.y(),
		clip.y() + clip.height(),
		height,
		count);
	p.translate(0, height * from);
	for (auto i = from; i != till; ++i) {
		paint(i);
		p.translate(0, height);
	}
}

class PeerRow final {
public:
	explicit PeerRow(const style::PeerListItem &st);
	explicit PeerRow(const style::DialogRow &st);

	[[nodiscard]] int height() const;
	void paint(QPainter &p, int width);

private:
	rpl::lifetime _lifetime;
	const style::PeerListItem &_st;

};

PeerRow::PeerRow(const style::PeerListItem &st) : _st(st) {
}
PeerRow::PeerRow(const style::DialogRow &st)
: _st(PeerListItemFromDialogRow(_lifetime, st)) {
}

int PeerRow::height() const {
	return _st.height;
}
void PeerRow::paint(QPainter &p, int width) {
	auto hq = PainterHighQualityEnabler(p);

	const auto &style = _st.nameStyle;
	const auto offset = -style.font->ascent
		- (style.lineHeight - style.font->height);

	p.setPen(Qt::NoPen);
	p.setBrush(_st.button.textBgOver);

	PaintPeerPhoto(p, _st);

	constexpr auto kNameWidth = 60;
	constexpr auto kStatusWidth = 100;

	const auto h1 = st::semiboldTextStyle.font->ascent;
	p.drawRoundedRect(
		_st.namePosition.x(),
		_st.namePosition.y() + offset,
		kNameWidth,
		h1,
		h1 / 2,
		h1 / 2);

	{
		const auto h2 = st::defaultTextStyle.font->ascent;
		const auto radius = h2 / 2;
		const auto rect = QRect(
			_st.statusPosition.x(),
			_st.statusPosition.y() + offset,
			kStatusWidth,
			h2);
		if (rect::bottom(rect) < height()) {
			p.drawRoundedRect(rect, radius, radius);
		}
	}
}

template <typename Element, typename ...ElementArgs>
object_ptr<Ui::RpWidget> CreateRowsWidget(
		not_null<Ui::RpWidget*> parent,
		int lines,
		QColor bg,
		rpl::producer<bool> rtl,
		ElementArgs &&...args) {
	auto widget = object_ptr<Ui::RpWidget>(parent);
	const auto raw = widget.data();

	struct State {
		int lastLineWidth = 0;
		rpl::variable<bool> rtl;
	};

	const auto glare = widget->lifetime().make_state<Glare>(raw, bg);
	const auto state = widget->lifetime().make_state<State>();
	state->rtl = std::move(rtl);
	state->rtl.value(
	) | rpl::on_next([=] { raw->update(); }, raw->lifetime());
	const auto element = raw->lifetime().make_state<Element>(
		std::forward<ElementArgs>(args)...);
	raw->resize(raw->width(), element->height() * lines);

	const auto draw = [=](QPainter &p, QRect clip) {
		const auto paint = [&](int i) {
			const auto w = (i == lines - 1)
				? state->lastLineWidth
				: raw->width();
			element->paint(p, w);
		};
		PaintRows(p, clip, element->height(), lines, paint);
		p.resetTransform();

		glare->paint(p, raw->size());
	};

	widget->paintRequest(
	) | rpl::on_next([=](const QRect &r) {
		auto p = QPainter(raw);
		if (state->rtl.current()) {
			const auto r = raw->rect();
			p.translate(r.center());
			p.scale(-1., 1.);
			p.translate(-r.center());
		}
		draw(p, r);
	}, widget->lifetime());

	widget->widthValue(
	) | rpl::on_next([=](int width) {
		state->lastLineWidth = (width < 2)
			? width
			: (width / 4) + base::RandomIndex(width / 2);
	}, widget->lifetime());

	return widget;
}

} // namespace

object_ptr<Ui::RpWidget> CreateTextWidget(
		not_null<Ui::RpWidget*> parent,
		const style::TextStyle &st,
		int lines,
		rpl::producer<bool> rtl) {
	return CreateRowsWidget<TextRow>(
		parent,
		lines,
		st::dialogsBg->c,
		std::move(rtl),
		st);
}

object_ptr<Ui::RpWidget> CreatePeerRows(
		not_null<Ui::RpWidget*> parent,
		const style::PeerListItem &st,
		int lines,
		std::optional<QColor> bgOverride) {
	return CreateRowsWidget<PeerRow>(
		parent,
		lines,
		bgOverride.value_or(st::dialogsBg->c),
		rpl::single(false),
		st);
}

object_ptr<Ui::RpWidget> CreateStaticPeerRows(
		not_null<Ui::RpWidget*> parent,
		const style::PeerListItem &st,
		int count) {
	auto widget = object_ptr<Ui::RpWidget>(parent);
	const auto raw = widget.data();
	raw->resize(raw->width(), count * st.height);
	raw->paintRequest() | rpl::on_next([=, &st](QRect clip) {
		auto p = QPainter(raw);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		const auto paint = [&](int i) {
			PaintPeerPhoto(p, st);
			const auto small = int(1.5 * st.photoSize);
			const auto large = 2 * small;
			const auto second = (i % 2) ? large : small;
			const auto height = st.nameStyle.font->height / 2;
			const auto radius = height / 2;
			const auto left = st.namePosition.x();
			const auto top = st.namePosition.y()
				+ (st.nameStyle.font->height - height) / 2;
			const auto skip = st.namePosition.x()
				- st.photoPosition.x()
				- st.photoSize;
			const auto next = left + small + skip;
			p.drawRoundedRect(left, top, small, height, radius, radius);
			p.drawRoundedRect(next, top, second, height, radius, radius);
		};
		PaintRows(p, clip, st.height, count, paint);
	}, raw->lifetime());
	return widget;
}

object_ptr<Ui::RpWidget> CreateDialogRowWidget(
		not_null<Ui::RpWidget*> parent,
		const style::DialogRow &st,
		int lines) {
	return CreateRowsWidget<PeerRow>(
		parent,
		lines,
		st::dialogsBg->c,
		rpl::single(false),
		st);
}

} // namespace Ui::Skeleton
