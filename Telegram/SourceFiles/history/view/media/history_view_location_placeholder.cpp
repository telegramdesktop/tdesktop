#include "history/view/media/history_view_location_placeholder.h"

#include "history/view/media/history_view_media.h"
#include "history/view/history_view_element.h"
#include "lang/lang_keys.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/animation_value.h"
#include "ui/effects/ripple_animation.h"
#include "ui/image/image.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

namespace HistoryView {
namespace {

[[nodiscard]] QImage FoldedMap(
		QSize size,
		Ui::BubbleRounding rounding,
		bool dark) {
	struct Cache {
		QImage image;
		Ui::BubbleRounding rounding;
		bool dark = false;
	};
	static auto entries = std::array<Cache, 4>();
	const auto ratio = style::DevicePixelRatio();
	const auto pixels = size * ratio;
	for (auto i = begin(entries); i != end(entries); ++i) {
		if (i->dark == dark
			&& i->image.size() == pixels
			&& i->image.devicePixelRatio() == ratio
			&& i->rounding == rounding) {
			std::rotate(begin(entries), i, i + 1);
			return entries.front().image;
		}
	}

	auto image = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
	image.fill(QColor(dark ? 0x203848 : 0xe6eff4));
	{
		auto p = QPainter(&image);
		p.setRenderHint(QPainter::Antialiasing);
		p.scale(pixels.width() / 300., pixels.height() / 178.);
		const auto land = QColor(dark ? 0x294657 : 0xd9e6ee);
		p.fillRect(0, 0, 77, 178, land);
		p.fillRect(151, 0, 77, 178, land);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(dark ? 0x255948 : 0xc1e5d1));
		p.drawPolygon(
			QPolygonF{
				{ 0, 0 },
				{ 35, 0 },
				{ 70, 42 },
				{ 40, 83 },
				{ 0, 78 },
			});
		p.drawPolygon(
			QPolygonF{
				{ 228, 117 },
				{ 300, 82 },
				{ 300, 178 },
				{ 254, 178 },
			});
		p.setPen(QPen(QColor(dark ? 0x234f6d : 0xb4dcef), 21));
		p.drawPolyline(
			QPolygonF{
				{ -10, 120 },
				{ 77, 86 },
				{ 151, 115 },
				{ 228, 59 },
				{ 310, 91 },
			});
		p.setPen(QPen(QColor(dark ? 0x426070 : 0xffffff), 5));
		p.drawPolyline(
			QPolygonF{
				{ -8, 64 },
				{ 77, 30 },
				{ 151, 72 },
				{ 228, 28 },
				{ 309, 49 },
			});
		p.drawPolyline(
			QPolygonF{
				{ 28, 190 },
				{ 77, 127 },
				{ 151, 144 },
				{ 228, 102 },
				{ 312, 132 },
			});
		p.drawLine(32, -9, 116, 192);
		p.drawLine(164, -15, 265, 188);
		p.setPen(QPen(QColor(dark ? 0x53768b : 0x99bacd), 1.5));
		p.setOpacity(.55);
		for (const auto x : { 77, 151, 228 }) {
			p.drawLine(x, 0, x, 178);
		}
	}
	std::rotate(begin(entries), end(entries) - 1, end(entries));
	auto &cache = entries.front();
	cache.image = Images::Round(
		std::move(image),
		MediaRoundingMask(rounding));
	cache.image.setDevicePixelRatio(ratio);
	cache.rounding = rounding;
	cache.dark = dark;
	return cache.image;
}

[[nodiscard]] int ButtonHeight() {
	return st::semiboldFont->height + 2 * st::msgPadding.top();
}

[[nodiscard]] int FooterHeight(bool hasText) {
	return hasText
		? 0
		: st::msgDateFont->height
			+ 2 * st::msgDateImgPadding.y()
			+ st::msgDateImgDelta;
}

} // namespace

LocationPlaceholder::LocationPlaceholder(not_null<Element*> parent)
: _parent(parent) {
}

LocationPlaceholder::~LocationPlaceholder() = default;

int LocationPlaceholder::minHeight(bool hasText) const {
	return st::historyMapPoint.height()
		+ 3 * st::msgPadding.top()
		+ ButtonHeight()
		+ FooterHeight(hasText);
}

void LocationPlaceholder::paint(
		QPainter &p,
		QRect area,
		Ui::BubbleRounding rounding,
		const Ui::ChatStyle &style,
		bool hasText) {
	const auto dark = style.dark();
	p.drawImage(area.topLeft(), FoldedMap(area.size(), rounding, dark));

	const auto font = st::semiboldFont;
	const auto gap = st::msgPadding.top();
	const auto padding = st::msgPadding.left();
	const auto available = std::max(0, area.width() - 4 * padding);
	const auto label = font->elided(
		tr::lng_secret_map_open(tr::now),
		available);
	const auto w = std::min(available, font->width(label)) + 2 * padding;
	const auto h = ButtonHeight();
	const auto center = rect::center(area).y();
	const auto top = std::min(
		center + font->height,
		area.y() + area.height() - FooterHeight(hasText) - gap - h);
	const auto tip = std::min(center, top - gap);
	const auto marker = [&](const style::icon &icon) {
		icon.paint(
			p,
			area.x() + (area.width() - icon.width()) / 2,
			tip - icon.height(),
			area.width());
	};
	marker(style.historyMapPoint());
	marker(style.historyMapPointInner());

	const auto rect = QRect(area.x() + (area.width() - w) / 2, top, w, h);
	if (_button != rect) {
		_button = rect;
		_ripple = nullptr;
	}
	auto guard = PainterHighQualityEnabler(p);
	const auto ink = QColor(dark ? 0xbfe6ff : 0x266391);
	const auto tint = anim::with_alpha(ink, .18);
	p.setPen(QPen(tint, st::lineWidth));
	p.setBrush(QColor(dark ? 0x14283a : 0xffffff));
	p.drawRoundedRect(rect, h / 2., h / 2.);
	if (_ripple) {
		_ripple->paint(p, rect.x(), rect.y(), area.width(), &tint);
		if (_ripple->empty()) {
			_ripple = nullptr;
		}
	}
	p.setPen(ink);
	p.setFont(font);
	p.drawText(rect, label, style::al_center);
}

void LocationPlaceholder::pressedChanged(QPoint point, bool pressed) {
	if (!pressed) {
		if (_ripple) {
			_ripple->lastStop();
		}
	} else if (_button.contains(point)) {
		if (!_ripple) {
			_ripple = std::make_unique<Ui::RippleAnimation>(
				st::defaultRippleAnimation,
				Ui::RippleAnimation::RoundRectMask(
					_button.size(),
					_button.height() / 2),
				[parent = _parent] { parent->repaint(); });
		}
		_ripple->add(point - _button.topLeft(), st::msgPadding.top());
	}
}

} // namespace HistoryView
