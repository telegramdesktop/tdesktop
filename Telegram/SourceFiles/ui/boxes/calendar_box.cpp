/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/boxes/calendar_box.h"

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "lang/lang_keys.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/animations.h"
#include "ui/effects/ripple_animation.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/vertical_drum_picker.h"
#include "ui/cached_round_corners.h"
#include "ui/dynamic_image.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"

#include "styles/style_boxes.h"
#include "styles/style_calendar_box.h"
#include "styles/style_chat.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QtCore/QLocale>

namespace Ui {
namespace {

constexpr auto kDaysInWeek = 7;
constexpr auto kThumbnailsPerPaint = 4;
constexpr auto kKeepMonthsAround = 2;
constexpr auto kTooltipDelay = crl::time(1000);
constexpr auto kJumpDelay = 2 * crl::time(1000);

// QDate -> 0..6
[[nodiscard]] int DayOfWeekIndex(const QDate &date, int firstDayOfWeek) {
	return (kDaysInWeek + date.dayOfWeek() - firstDayOfWeek) % kDaysInWeek;
}

// The month titles the view, even where months are lowercase.
[[nodiscard]] QString MonthTitle(QDate month) {
	return Text::Capitalized(
		langMonthOfYearFull(month.month(), month.year()));
}

void FillMonthYearPicker(
		not_null<GenericBox*> box,
		QDate current,
		QDate minDate,
		QDate maxDate,
		const style::CalendarSizes &st,
		Fn<void(QDate)> done) {
	box->setWidth(st::boxWideWidth);
	const auto content = box->addRow(
		object_ptr<FixedHeightWidget>(box, st::settingsWorkingHoursPicker));

	const auto font = st::boxTextFont;
	const auto itemHeight = st::settingsWorkingHoursPickerItemHeight;
	const auto picker = [=](
			int count,
			int startIndex,
			Fn<void(QPainter&, QRectF, int)> paint) {
		const auto result = CreateChild<VerticalDrumPicker>(
			content,
			VerticalDrumPicker::DefaultPaintCallback(
				font,
				itemHeight,
				paint),
			count,
			itemHeight,
			startIndex);
		result->show();
		return result;
	};

	const auto effectiveMaxDate = maxDate.isValid()
		? maxDate
		: QDate::currentDate().addDays(365);
	const auto minYear = minDate.isValid() ? minDate.year() : 2013;
	const auto maxYear = effectiveMaxDate.year();
	const auto yearsCount = maxYear - minYear + 1;
	const auto yearsStartIndex = current.year() - minYear;
	const auto yearsPaint = [=](QPainter &p, QRectF rect, int index) {
		p.drawText(rect, QString::number(minYear + index), style::al_center);
	};
	const auto years = picker(yearsCount, yearsStartIndex, yearsPaint);

	const auto monthsRange = [=](int year) {
		auto minMonth = 1;
		auto maxMonth = 12;
		if (minDate.isValid() && minDate.year() == year) {
			minMonth = minDate.month();
		}
		if (maxDate.isValid() && maxDate.year() == year) {
			maxMonth = maxDate.month();
		}
		return std::make_pair(minMonth, maxMonth);
	};

	struct State {
		base::unique_qptr<VerticalDrumPicker> months;
		int currentMinMonth = 0;
		int currentMaxMonth = 0;
	};
	const auto state = box->lifetime().make_state<State>();

	const auto [minMonth, maxMonth] = monthsRange(current.year());
	const auto monthsCount = maxMonth - minMonth + 1;
	const auto monthsStartIndex = current.month() - minMonth;
	const auto monthsPaint = [=, minMonth = minMonth](
			QPainter &p,
			QRectF rect,
			int index) {
		p.drawText(
			rect,
			Lang::Month(minMonth + index)(tr::now),
			style::al_center);
	};
	state->months = base::unique_qptr<VerticalDrumPicker>(
			picker(monthsCount, monthsStartIndex, monthsPaint));
	state->currentMinMonth = minMonth;
	state->currentMaxMonth = maxMonth;

	years->value(
	) | rpl::skip(1) | rpl::on_next([=](int yearIndex) {
		const auto year = minYear + yearIndex;
		const auto [newMinMonth, newMaxMonth] = monthsRange(year);

		if (newMinMonth != state->currentMinMonth
			|| newMaxMonth != state->currentMaxMonth) {
			const auto newMonthsCount = newMaxMonth - newMinMonth + 1;
			const auto oldMonth = state->currentMinMonth
				+ state->months->index();
			const auto clampedMonth = std::clamp(
				oldMonth - newMinMonth,
				0,
				newMonthsCount - 1);
			const auto newMonthsPaint = [=, minMonth = newMinMonth](
					QPainter &p,
					QRectF rect,
					int index) {
				p.drawText(
					rect,
					Lang::Month(minMonth + index)(tr::now),
					style::al_center);
			};
			state->months = base::unique_qptr<VerticalDrumPicker>(
					picker(newMonthsCount, clampedMonth, newMonthsPaint));
			state->currentMinMonth = newMinMonth;
			state->currentMaxMonth = newMaxMonth;
			const auto s = content->size();
			if (s.isValid()) {
				const auto half = s.width() / 2;
				state->months->setGeometry(0, 0, half, s.height());
			}
		}
	}, box->lifetime());

	content->sizeValue(
	) | rpl::on_next([=](QSize s) {
		const auto half = s.width() / 2;
		state->months->setGeometry(0, 0, half, s.height());
		years->setGeometry(half, 0, half, s.height());
	}, content->lifetime());

	content->paintRequest(
	) | rpl::on_next([=](const QRect &r) {
		auto p = QPainter(content);
		p.fillRect(r, Qt::transparent);
		const auto lineRect = QRect(
			0,
			content->height() / 2,
			content->width(),
			st::defaultInputField.borderActive);
		p.fillRect(
			lineRect.translated(0, itemHeight / 2),
			st::activeLineFg);
		p.fillRect(
			lineRect.translated(0, -itemHeight / 2),
			st::activeLineFg);
	}, content->lifetime());

	box->addButton(tr::lng_gift_menu_show(), [=] {
		const auto year = minYear + years->index();
		const auto [minMonth, maxMonth] = monthsRange(year);
		const auto month = minMonth + state->months->index();
		done(QDate(year, month, 1));
		box->closeBox();
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
}

} // namespace

class CalendarBox::Context {
public:
	Context(QDate month, QDate highlighted, QDate min, QDate max);

	void setAllowsSelection(bool allowsSelection);
	[[nodiscard]] bool allowsSelection() const {
		return _allowsSelection;
	}

	[[nodiscard]] int minDayIndex() const {
		return _minDayIndex;
	}
	[[nodiscard]] int maxDayIndex() const {
		return _maxDayIndex;
	}

	void skipMonth(int skip);
	void showMonth(QDate month);
	[[nodiscard]] bool showsMonthOf(QDate date) const;

	[[nodiscard]] int highlightedIndex() const {
		return _highlightedIndex;
	}
	[[nodiscard]] int rowsCount() const {
		return _rowsCount;
	}
	[[nodiscard]] int rowsCountMax() const {
		return 6;
	}
	[[nodiscard]] int daysShift() const {
		return _daysShift;
	}
	[[nodiscard]] int daysCount() const {
		return _daysCount;
	}
	[[nodiscard]] bool isEnabled(int index) const {
		return (index >= _minDayIndex) && (index <= _maxDayIndex);
	}

	[[nodiscard]] QDate month() const {
		return _month.current();
	}
	[[nodiscard]] rpl::producer<QDate> monthValue() const {
		return _month.value();
	}
	[[nodiscard]] int firstDayOfWeek() const {
		return _firstDayOfWeek;
	}

	[[nodiscard]] QDate dateFromIndex(int index) const;
	[[nodiscard]] QString labelFromIndex(int index) const;

	void toggleSelectionMode(bool enabled);
	[[nodiscard]] bool selectionMode() const;
	[[nodiscard]] rpl::producer<> selectionUpdates() const;
	[[nodiscard]] std::optional<int> selectedMin() const;
	[[nodiscard]] std::optional<int> selectedMax() const;

	void startSelection(int index);
	void updateSelection(int index);

private:
	struct Selection {
		QDate min;
		QDate max;
		int minIndex = 0;
		int maxIndex = 0;
	};
	void applyMonth(const QDate &month, bool forced = false);

	static int DaysShiftForMonth(
		const QDate &month,
		QDate min,
		int firstDayOfWeek);
	static int RowsCountForMonth(
		const QDate &month,
		QDate min,
		QDate max,
		int firstDayOfWeek);

	const int _firstDayOfWeek = 0;
	bool _allowsSelection = false;

	rpl::variable<QDate> _month;
	QDate _min, _max;
	QDate _highlighted;
	Fn<QString(int)> _dayOfWeek;
	Fn<QString(int, int)> _monthOfYear;

	int _highlightedIndex = 0;
	int _minDayIndex = 0;
	int _maxDayIndex = 0;
	int _daysCount = 0;
	int _daysShift = 0;
	int _rowsCount = 0;

	Selection _selection;
	QDate _selectionStart;
	int _selectionStartIndex = 0;
	rpl::event_stream<> _selectionUpdates;
	bool _selectionMode = false;

};

CalendarBox::Context::Context(
	QDate month,
	QDate highlighted,
	QDate min,
	QDate max)
: _firstDayOfWeek(static_cast<int>(QLocale().firstDayOfWeek())) // 1..7
, _min(min)
, _max(max)
, _highlighted(highlighted) {
	showMonth(month);
}

void CalendarBox::Context::setAllowsSelection(bool allows) {
	_allowsSelection = allows;
}

void CalendarBox::Context::showMonth(QDate month) {
	if (month.day() != 1) {
		month = QDate(month.year(), month.month(), 1);
	}
	applyMonth(month);
}

bool CalendarBox::Context::showsMonthOf(QDate date) const {
	const auto shown = _month.current();
	return (shown.year() == date.year()) && (shown.month() == date.month());
}

void CalendarBox::Context::applyMonth(const QDate &month, bool forced) {
	const auto was = _month.current();
	_daysCount = month.daysInMonth();
	_daysShift = DaysShiftForMonth(month, _min, _firstDayOfWeek);
	_rowsCount = RowsCountForMonth(month, _min, _max, _firstDayOfWeek);
	_highlightedIndex = month.daysTo(_highlighted);
	_minDayIndex = _min.isNull()
		? std::numeric_limits<int>::min()
		: month.daysTo(_min);
	_maxDayIndex = _max.isNull()
		? std::numeric_limits<int>::max()
		: month.daysTo(_max);
	const auto shift = was.isNull() ? 0 : month.daysTo(was);
	auto updated = false;
	const auto update = [&](const QDate &date, int &index) {
		if (shift && !date.isNull()) {
			index += shift;
		}
	};
	update(_selection.min, _selection.minIndex);
	update(_selection.max, _selection.maxIndex);
	update(_selectionStart, _selectionStartIndex);
	if (forced) {
		_month.force_assign(month);
	} else {
		_month = month;
	}
	if (updated) {
		_selectionUpdates.fire({});
	}
}

void CalendarBox::Context::skipMonth(int skip) {
	auto year = _month.current().year();
	auto month = _month.current().month();
	month += skip;
	while (month < 1) {
		--year;
		month += 12;
	}
	while (month > 12) {
		++year;
		month -= 12;
	}
	showMonth(QDate(year, month, 1));
}

int CalendarBox::Context::DaysShiftForMonth(
		const QDate &month,
		QDate min,
		int firstDayOfWeek) {
	Expects(!month.isNull());

	constexpr auto kMaxRows = 6;
	const auto inMonthIndex = month.day() - 1;
	const auto inWeekIndex = DayOfWeekIndex(month, firstDayOfWeek);
	const auto from = ((kMaxRows * kDaysInWeek) + inWeekIndex - inMonthIndex)
		% kDaysInWeek;
	if (min.isNull()) {
		min = month.addYears(-1);
	} else if (min >= month) {
		return from;
	}
	if (min.day() != 1) {
		min = QDate(min.year(), min.month(), 1);
	}
	const auto add = min.daysTo(month)
		- inWeekIndex
		+ DayOfWeekIndex(min, firstDayOfWeek);
	return from + add;
}

int CalendarBox::Context::RowsCountForMonth(
		const QDate &month,
		QDate min,
		QDate max,
		int firstDayOfWeek) {
	Expects(!month.isNull());

	const auto daysShift = DaysShiftForMonth(month, min, firstDayOfWeek);
	const auto daysCount = month.daysInMonth();
	const auto cellsCount = daysShift + daysCount;
	auto result = (cellsCount / kDaysInWeek);
	if (cellsCount % kDaysInWeek) {
		++result;
	}
	if (max.isNull()) {
		max = month.addYears(1);
	}
	if (max < month.addMonths(1)) {
		return result;
	}
	if (max.day() != 1) {
		max = QDate(max.year(), max.month(), 1);
	}
	max = max.addMonths(1);
	max = max.addDays(-DayOfWeekIndex(max, firstDayOfWeek));
	const auto cellsFull = daysShift + (month.day() - 1) + month.daysTo(max);
	return cellsFull / kDaysInWeek;
}

QDate CalendarBox::Context::dateFromIndex(int index) const {
	constexpr auto kMonthsCount = 12;
	auto month = _month.current().month();
	auto year = _month.current().year();
	while (index < 0) {
		if (!--month) {
			month += kMonthsCount;
			--year;
		}
		index += QDate(year, month, 1).daysInMonth();
	}
	for (auto maxIndex = QDate(year, month, 1).daysInMonth(); index >= maxIndex; maxIndex = QDate(year, month, 1).daysInMonth()) {
		index -= maxIndex;
		if (month++ == kMonthsCount) {
			month -= kMonthsCount;
			++year;
		}
	}
	return QDate(year, month, index + 1);
}

QString CalendarBox::Context::labelFromIndex(int index) const {
	auto day = [this, index] {
		if (index >= 0 && index < daysCount()) {
			return index + 1;
		}
		return dateFromIndex(index).day();
	};
	return QString::number(day());
}

void CalendarBox::Context::toggleSelectionMode(bool enabled) {
	if (_selectionMode == enabled) {
		return;
	}
	_selectionMode = enabled;
	_selectionStart = {};
	_selection = {};
	_selectionUpdates.fire({});
}

bool CalendarBox::Context::selectionMode() const {
	return _selectionMode;
}

rpl::producer<> CalendarBox::Context::selectionUpdates() const {
	return _selectionUpdates.events();
}

std::optional<int> CalendarBox::Context::selectedMin() const {
	return _selection.min.isNull()
		? std::optional<int>()
		: _selection.minIndex;
}

std::optional<int> CalendarBox::Context::selectedMax() const {
	return _selection.max.isNull()
		? std::optional<int>()
		: _selection.maxIndex;
}

void CalendarBox::Context::startSelection(int index) {
	Expects(_selectionMode);

	if (!_selectionStart.isNull() && _selectionStartIndex == index) {
		return;
	}
	_selectionStartIndex = index;
	_selectionStart = dateFromIndex(index);
	updateSelection(index);
}

void CalendarBox::Context::updateSelection(int index) {
	Expects(_selectionMode);
	Expects(!_selectionStart.isNull());

	index = std::clamp(index, minDayIndex(), maxDayIndex());
	const auto start = _selectionStartIndex;
	const auto min = std::min(index, start);
	const auto max = std::max(index, start);
	if (!_selection.min.isNull()
		&& _selection.minIndex == min
		&& !_selection.max.isNull()
		&& _selection.maxIndex == max) {
		return;
	}
	_selection = Selection{
		.min = dateFromIndex(min),
		.max = dateFromIndex(max),
		.minIndex = min,
		.maxIndex = max,
	};
	_selectionUpdates.fire({});
}

class CalendarBox::Inner final : public RpWidget {
public:
	Inner(
		QWidget *parent,
		not_null<Context*> context,
		const style::CalendarSizes &st,
		const style::CalendarColors &styleColors,
		Fn<void(QDate, CalendarImageSetter)> dynamicImageForDate);

	[[nodiscard]] int countMaxHeight() const;
	void setDateChosenCallback(Fn<void(QDate)> callback);
	void setDynamicImage(QDate date, std::shared_ptr<DynamicImage> image);
	void setRequireImage(bool require);

	~Inner();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	void monthChanged(QDate month);
	void setSelected(int selected);
	void setPressed(int pressed);
	void loadDynamicImages();
	void releaseDistantImages();

	int rowsLeft() const;
	int rowsTop() const;
	void resizeToCurrent();
	void paintRows(QPainter &p, QRect clip);

	const style::CalendarSizes &_st;
	const style::CalendarColors &_styleColors;
	const not_null<Context*> _context;
	bool _twoPressSelectionStarted = false;
	bool _requireImage = false;
	Fn<void(QDate, CalendarImageSetter)> _dynamicImageForDate;

	struct DynamicImageState {
		std::shared_ptr<DynamicImage> image;
		bool subscribed = false;
		bool animationFinished = false;
		anim::value animation;
		crl::time animationStart = 0;

		[[nodiscard]] bool animating() const {
			return animationStart > 0;
		}
	};

	std::map<int, std::unique_ptr<RippleAnimation>> _ripples;
	base::flat_map<QDate, DynamicImageState> _dynamicImageStates;
	base::flat_set<QDate> _requestedMonths;
	bool _thumbnailsLoadPending = false;
	Ui::Animations::Basic _animation;

	Fn<void(QDate)> _dateChosenCallback;

	static constexpr auto kEmptySelection
		= std::numeric_limits<int>::min() / 2;
	int _selected = kEmptySelection;
	int _pressed = kEmptySelection;
	bool _pointerCursor = false;
	bool _cursorSetWithoutMouseMove = false;

	QPoint _lastGlobalPosition;
	bool _mouseMoved = false;

};

class CalendarBox::FloatingDate final {
public:
	FloatingDate(QWidget *parent, not_null<Context*> context);

	[[nodiscard]] rpl::producer<int> widthValue() const;
	void move(int x, int y);

	[[nodiscard]] rpl::lifetime &lifetime();

private:
	void paint();

	const not_null<Context*> _context;
	RpWidget _widget;
	CornersPixmaps _corners;
	QString _text;

};

CalendarBox::FloatingDate::FloatingDate(
	QWidget *parent,
	not_null<Context*> context)
: _context(context)
, _widget(parent)
, _corners(
	PrepareCornerPixmaps(
		HistoryServiceMsgRadius(),
		st::roundedBg)) {
	_context->monthValue(
	) | rpl::on_next([=](QDate month) {
		_text = MonthTitle(month);
		const auto width = st::msgServiceFont->width(_text);
		const auto rect = QRect(0, 0, width, st::msgServiceFont->height);
		_widget.resize(rect.marginsAdded(st::msgServicePadding).size());
		_widget.update();
	}, _widget.lifetime());

	_widget.paintRequest(
	) | rpl::on_next([=] {
		paint();
	}, _widget.lifetime());

	_widget.setAttribute(Qt::WA_TransparentForMouseEvents);
	_widget.show();
}

rpl::producer<int> CalendarBox::FloatingDate::widthValue() const {
	return _widget.widthValue();
}

void CalendarBox::FloatingDate::move(int x, int y) {
	_widget.move(x, y);
}

rpl::lifetime &CalendarBox::FloatingDate::lifetime() {
	return _widget.lifetime();
}

void CalendarBox::FloatingDate::paint() {
	auto p = QPainter(&_widget);

	FillRoundRect(p, _widget.rect(), st::roundedBg, _corners);

	p.setFont(st::msgServiceFont);
	p.setPen(st::roundedFg);
	p.drawText(
		st::msgServicePadding.left(),
		st::msgServicePadding.top() + st::msgServiceFont->ascent,
		_text);
}

CalendarBox::Inner::Inner(
	QWidget *parent,
	not_null<Context*> context,
	const style::CalendarSizes &st,
	const style::CalendarColors &styleColors,
	Fn<void(QDate, CalendarImageSetter)> dynamicImageForDate)
: RpWidget(parent)
, _st(st)
, _styleColors(styleColors)
, _context(context)
, _dynamicImageForDate(std::move(dynamicImageForDate))
, _animation([=](crl::time now) {
	auto animating = false;
	for (auto &[date, state] : _dynamicImageStates) {
		if (!state.animating()) {
			continue;
		}
		const auto dt = std::clamp(
			(now - state.animationStart) / float64(st::fadeWrapDuration),
			0.,
			1.);
		state.animation.update(dt, anim::easeOutCubic);
		if (dt >= 1.) {
			state.animationStart = 0;
			state.animationFinished = true;
		} else {
			animating = true;
		}
	}
	update();
	return animating;
}) {
	setMouseTracking(true);

	context->monthValue(
	) | rpl::on_next([=](QDate month) {
		monthChanged(month);
	}, lifetime());

	context->selectionUpdates(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
}

void CalendarBox::Inner::monthChanged(QDate month) {
	setSelected(kEmptySelection);
	_ripples.clear();
	releaseDistantImages();
	loadDynamicImages();
	resizeToCurrent();
	update();
	SendSynteticMouseEvent(this, QEvent::MouseMove, Qt::NoButton);
}

void CalendarBox::Inner::loadDynamicImages() {
	if (!_dynamicImageForDate) {
		return;
	}
	const auto currentMonth = _context->month();
	for (const auto shift : { 0, -1, 1 }) {
		const auto month = currentMonth.addMonths(shift);
		const auto first = currentMonth.daysTo(month);
		const auto last = first + month.daysInMonth() - 1;
		if (last < _context->minDayIndex()
			|| first > _context->maxDayIndex()) {
			continue;
		} else if (!_requestedMonths.emplace(month).second) {
			continue;
		}
		_dynamicImageForDate(
			month,
			crl::guard(this, [=](
					QDate imageDate,
					std::shared_ptr<DynamicImage> image) {
				setDynamicImage(imageDate, std::move(image));
			}));
	}
}

void CalendarBox::Inner::releaseDistantImages() {
	const auto current = _context->month();
	const auto from = current.addMonths(-kKeepMonthsAround);
	const auto till = current.addMonths(kKeepMonthsAround + 1);
	const auto release = [](auto from, auto till) {
		for (auto i = from; i != till; ++i) {
			if (i->second.subscribed) {
				i->second.image->subscribeToUpdates(nullptr);
			}
		}
	};
	auto outdated = _dynamicImageStates.lower_bound(from);
	release(begin(_dynamicImageStates), outdated);
	_dynamicImageStates.erase(begin(_dynamicImageStates), outdated);
	outdated = _dynamicImageStates.lower_bound(till);
	release(outdated, end(_dynamicImageStates));
	_dynamicImageStates.erase(outdated, end(_dynamicImageStates));

	auto months = ranges::lower_bound(_requestedMonths, from);
	_requestedMonths.erase(begin(_requestedMonths), months);
	months = ranges::lower_bound(_requestedMonths, till);
	_requestedMonths.erase(months, end(_requestedMonths));
}

void CalendarBox::Inner::resizeToCurrent() {
	const auto height = _context->rowsCount() * _st.cellSize.height();
	resize(_st.width, _st.padding.top() + height + _st.padding.bottom());
}

void CalendarBox::Inner::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	auto clip = e->rect();

	_thumbnailsLoadPending = false;
	paintRows(p, clip);
	if (_thumbnailsLoadPending) {
		update();
	}
}

int CalendarBox::Inner::rowsLeft() const {
	return _st.padding.left();
}

int CalendarBox::Inner::rowsTop() const {
	return _st.padding.top();
}

void CalendarBox::Inner::paintRows(QPainter &p, QRect clip) {
	p.setFont(st::calendarDaysFont);
	auto y = rowsTop();
	auto index = -_context->daysShift();
	const auto selectionMode = _context->selectionMode();
	const auto impossible = index - 45;
	const auto selectedMin = _context->selectedMin().value_or(impossible);
	const auto selectedMax = _context->selectedMax().value_or(impossible);
	const auto highlightedIndex = selectionMode
		? impossible
		: _context->highlightedIndex();
	const auto daysCount = _context->daysCount();
	const auto rowsCount = _context->rowsCount();
	const auto rowHeight = _st.cellSize.height();
	const auto fromRow = std::max(clip.y() - y, 0) / rowHeight;
	const auto tillRow = std::min(
		(clip.y() + clip.height() + rowHeight - 1) / rowHeight,
		rowsCount);
	y += fromRow * rowHeight;
	index += fromRow * kDaysInWeek;
	const auto innerSkipLeft = (_st.cellSize.width() - _st.cellInner) / 2;
	const auto innerSkipTop = (_st.cellSize.height() - _st.cellInner) / 2;
	auto started = 0;
	const auto subscribed = [&](DynamicImageState &state) {
		if (state.subscribed) {
			return true;
		} else if (started == kThumbnailsPerPaint) {
			_thumbnailsLoadPending = true;
			return false;
		}
		++started;
		state.subscribed = true;
		state.image->subscribeToUpdates(crl::guard(this, [=] {
			update();
		}));
		return true;
	};
	for (auto row = fromRow; row != tillRow; ++row, y += rowHeight) {
		auto x = rowsLeft();
		const auto fromIndex = index;
		const auto tillIndex = (index + kDaysInWeek);
		const auto selectedFrom = std::max(fromIndex, selectedMin);
		const auto selectedTill = std::min(tillIndex, selectedMax + 1);
		const auto selectedInRow = (selectedTill - selectedFrom);
		if (selectedInRow > 0) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::activeButtonBg);
			p.drawRoundedRect(
				(x
					+ (selectedFrom - index) * _st.cellSize.width()
					+ innerSkipLeft
					- st::lineWidth),
				y + innerSkipTop - st::lineWidth,
				((selectedInRow - 1) * _st.cellSize.width()
					+ 2 * st::lineWidth
					+ _st.cellInner),
				_st.cellInner + 2 * st::lineWidth,
				(_st.cellInner / 2.) + st::lineWidth,
				(_st.cellInner / 2.) + st::lineWidth);
			p.setBrush(Qt::NoBrush);
		}
		for (auto col = 0; col != kDaysInWeek; ++col, ++index, x += _st.cellSize.width()) {
			const auto rect = myrtlrect(x, y, _st.cellSize.width(), _st.cellSize.height());
			const auto selected = (index >= selectedMin) && (index <= selectedMax);
			const auto grayedOut = !selected && (index < 0 || index >= daysCount);
			const auto highlighted = (index == highlightedIndex);
			const auto enabled = _context->isEnabled(index);
			const auto innerLeft = x + innerSkipLeft;
			const auto innerTop = y + innerSkipTop;
			const auto date = _context->dateFromIndex(index);
			auto dynamicImageProgress = -1.;
			if (const auto it = _dynamicImageStates.find(date);
					it != end(_dynamicImageStates)) {
				auto &state = it->second;
				if (state.image && subscribed(state)) {
					if (!state.animating() && !state.animationFinished) {
						state.animation = anim::value(0., 1.);
						state.animationStart = crl::now();
						if (!_animation.animating()) {
							_animation.start();
						}
					}
					auto image = state.image->image(_st.cellInner);
					if (!image.isNull()) {
						const auto opacity = grayedOut ? 0.5 : 1.;
						const auto shown = state.animating()
							? state.animation.current()
							: 1.;
						dynamicImageProgress = shown;
						if (shown > 0.) {
							auto hq = PainterHighQualityEnabler(p);
							const auto imgRect = QRectF(myrtlrect(
								innerLeft,
								innerTop,
								_st.cellInner,
								_st.cellInner));
							const auto side = _st.cellInner * shown;
							const auto revealRect = QRectF(
								imgRect.center()
									- QPointF(side / 2., side / 2.),
								QSizeF(side, side));
							p.setOpacity(opacity);
							p.drawImage(revealRect, image);
							p.setPen(Qt::NoPen);
							p.setBrush(st::songCoverOverlayFg);
							p.drawEllipse(revealRect);
							p.setBrush(Qt::NoBrush);
							p.setOpacity(1.);
						}
					}
				}
			}
			if (highlighted) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(grayedOut ? st::windowBgOver : st::dialogsBgActive);
				p.drawEllipse(myrtlrect(innerLeft, innerTop, _st.cellInner, _st.cellInner));
				p.setBrush(Qt::NoBrush);
			}
			const auto it = _ripples.find(index);
			if (it != _ripples.cend() && !selectionMode) {
				const auto colorOverride = ((dynamicImageProgress != -1)
					? st::shadowFg
					: !highlighted
					? _styleColors.rippleColor
					: grayedOut
					? _styleColors.rippleGrayedOutColor
					: _styleColors.rippleColorHighlighted)->c;
				it->second->paint(p, innerLeft, innerTop, width(), &colorOverride);
				if (it->second->empty()) {
					_ripples.erase(it);
				}
			}
			p.setPen(selected
				? st::activeButtonFg
				: highlighted
				? (grayedOut
					? _styleColors.dayTextGrayedOutColor
					: st::dialogsNameFgActive)
				: enabled
				? (grayedOut
					? _styleColors.dayTextGrayedOutColor
					: _styleColors.dayTextColor)
				: st::windowSubTextFg);
			if (dynamicImageProgress != -1) {
				const auto label = _context->labelFromIndex(index);
				p.setFont(st::calendarDaysFontOver);
				p.drawText(rect, label, style::al_center);
				const auto side = _st.cellInner * dynamicImageProgress;
				if (side > 0.) {
					const auto center = QRectF(myrtlrect(
						innerLeft,
						innerTop,
						_st.cellInner,
						_st.cellInner)).center();
					auto path = QPainterPath();
					path.addEllipse(center, side / 2., side / 2.);
					p.save();
					p.setClipPath(path);
					p.setPen(st::activeButtonFg);
					p.drawText(rect, label, style::al_center);
					p.restore();
				}
				p.setFont(st::calendarDaysFont);
			} else {
				p.drawText(
					rect,
					_context->labelFromIndex(index),
					style::al_center);
			}
		}
	}
}

void CalendarBox::Inner::mouseMoveEvent(QMouseEvent *e) {
	const auto globalPosition = e->globalPosition().toPoint();
	_mouseMoved = (_lastGlobalPosition != globalPosition);
	_lastGlobalPosition = globalPosition;

	const auto size = _st.cellSize;
	const auto point = e->pos();
	const auto inner = QRect(
		rowsLeft(),
		rowsTop(),
		kDaysInWeek * size.width(),
		_context->rowsCount() * size.height());
	if (inner.contains(point)) {
		const auto row = (point.y() - rowsTop()) / size.height();
		const auto col = (point.x() - rowsLeft()) / size.width();
		const auto index = row * kDaysInWeek + col - _context->daysShift();
		setSelected(index);
	} else {
		setSelected(kEmptySelection);
	}
	if (_pressed != kEmptySelection && _context->selectionMode()) {
		const auto row = (point.y() >= rowsTop())
			? (point.y() - rowsTop()) / size.height()
			: -1;
		const auto col = (point.y() < rowsTop())
			? 0
			: (point.x() >= rowsLeft())
			? std::min(
				(point.x() - rowsLeft()) / size.width(),
				kDaysInWeek - 1)
			: 0;
		const auto index = row * kDaysInWeek + col - _context->daysShift();
		_context->updateSelection(index);
	}
}

void CalendarBox::Inner::setSelected(int selected) {
	if (selected != kEmptySelection && !_context->isEnabled(selected)) {
		selected = kEmptySelection;
	}
	if (selected != kEmptySelection && _requireImage) {
		const auto date = _context->dateFromIndex(selected);
		const auto it = _dynamicImageStates.find(date);
		if (it == end(_dynamicImageStates) || !it->second.image) {
			selected = kEmptySelection;
		}
	}
	_selected = selected;
	const auto pointer = (_selected != kEmptySelection);
	const auto force = (_mouseMoved && _cursorSetWithoutMouseMove);
	if (_pointerCursor != pointer || force) {
		if (force) {
			// Workaround some strange bug. When I call setCursor while
			// scrolling by touchpad the new cursor is not applied and
			// then it is not applied until it is changed.
			setCursor(pointer ? style::cur_default : style::cur_pointer);
		}
		setCursor(pointer ? style::cur_pointer : style::cur_default);
		_cursorSetWithoutMouseMove = !_mouseMoved;
		_pointerCursor = pointer;
	}
	_mouseMoved = false;
}

void CalendarBox::Inner::mousePressEvent(QMouseEvent *e) {
	setPressed(_selected);
	if (_selected != kEmptySelection) {
		auto index = _selected + _context->daysShift();
		Assert(index >= 0);

		auto row = index / kDaysInWeek;
		auto col = index % kDaysInWeek;
		auto cell = QRect(rowsLeft() + col * _st.cellSize.width(), rowsTop() + row * _st.cellSize.height(), _st.cellSize.width(), _st.cellSize.height());
		auto it = _ripples.find(_selected);
		if (it == _ripples.cend()) {
			auto mask = RippleAnimation::EllipseMask(QSize(_st.cellInner, _st.cellInner));
			auto update = [this, cell] { rtlupdate(cell); };
			it = _ripples.emplace(_selected, std::make_unique<RippleAnimation>(st::defaultRippleAnimation, std::move(mask), std::move(update))).first;
		}
		auto ripplePosition = QPoint(cell.x() + (_st.cellSize.width() - _st.cellInner) / 2, cell.y() + (_st.cellSize.height() - _st.cellInner) / 2);
		it->second->add(e->pos() - ripplePosition);

		if (_context->selectionMode()) {
			if (_context->selectedMin().has_value()
				&& ((e->modifiers() & Qt::ShiftModifier)
					|| (_twoPressSelectionStarted
						&& (_context->selectedMin()
							== _context->selectedMax())))) {
				_context->updateSelection(_selected);
				_twoPressSelectionStarted = false;
			} else {
				_context->startSelection(_selected);
				_twoPressSelectionStarted = true;
			}
		}
	}
}

void CalendarBox::Inner::mouseReleaseEvent(QMouseEvent *e) {
	auto pressed = _pressed;
	setPressed(kEmptySelection);
	if (pressed != kEmptySelection
		&& pressed == _selected
		&& !_context->selectionMode()) {
		crl::on_main(this, [=] {
			const auto onstack = _dateChosenCallback;
			onstack(_context->dateFromIndex(pressed));
		});
	}
}

void CalendarBox::Inner::setPressed(int pressed) {
	if (_pressed != pressed) {
		if (_pressed != kEmptySelection) {
			auto it = _ripples.find(_pressed);
			if (it != _ripples.cend()) {
				it->second->lastStop();
			}
		}
		_pressed = pressed;
	}
}

int CalendarBox::Inner::countMaxHeight() const {
	const auto innerHeight = _context->rowsCountMax() * _st.cellSize.height();
	return _st.padding.top()
		+ innerHeight
		+ _st.padding.bottom();
}

void CalendarBox::Inner::setDateChosenCallback(Fn<void(QDate)> callback) {
	_dateChosenCallback = std::move(callback);
}

void CalendarBox::Inner::setDynamicImage(
		QDate date,
		std::shared_ptr<DynamicImage> image) {
	if (!image) {
		if (_dynamicImageStates.remove(date)) {
			update();
		}
		return;
	}
	auto &state = _dynamicImageStates[date];
	if (state.image == image) {
		return;
	}
	state.image = std::move(image);
	state.subscribed = false;
	update();
}

void CalendarBox::Inner::setRequireImage(bool require) {
	_requireImage = require;
}

CalendarBox::Inner::~Inner() = default;

class CalendarBox::Title final : public AbstractButton {
public:
	Title(
		QWidget *parent,
		not_null<Context*> context,
		const style::CalendarSizes &st,
		const style::CalendarColors &styleColors);

protected:
	void paintEvent(QPaintEvent *e);

private:
	void setTextFromMonth(QDate month);
	void setText(QString text);
	void paintDayNames(QPainter &p, QRect clip);

	const style::CalendarSizes &_st;
	const style::CalendarColors &_styleColors;
	const not_null<Context*> _context;

	QString _text;
	int _textWidth = 0;
	int _textLeft = 0;

};

CalendarBox::Title::Title(
	QWidget *parent,
	not_null<Context*> context,
	const style::CalendarSizes &st,
	const style::CalendarColors &styleColors)
: AbstractButton(parent)
, _st(st)
, _styleColors(styleColors)
, _context(context) {
	const auto dayWidth = st::calendarDaysFont->width(langDayOfWeek(1));
	_textLeft = _st.padding.left() + (_st.cellSize.width() - dayWidth) / 2;

	_context->monthValue(
	) | rpl::filter([=] {
		return !_context->selectionMode();
	}) | rpl::on_next([=](QDate date) {
		setTextFromMonth(date);
	}, lifetime());

	_context->selectionUpdates(
	) | rpl::on_next([=] {
		if (!_context->selectionMode()) {
			setTextFromMonth(_context->month());
			setAttribute(Qt::WA_TransparentForMouseEvents, false);
		} else {
			setAttribute(Qt::WA_TransparentForMouseEvents, true);
			if (!_context->selectedMin()) {
				setText(tr::lng_calendar_select_days(tr::now));
			} else {
				setText(tr::lng_calendar_days(
					tr::now,
					lt_count,
					(1 + *_context->selectedMax()
						- *_context->selectedMin())));
			}
		}
	}, lifetime());
}

void CalendarBox::Title::setTextFromMonth(QDate month) {
	setText(MonthTitle(month));
}

void CalendarBox::Title::setText(QString text) {
	_text = std::move(text);
	_textWidth = st::calendarTitleFont->width(_text);
	update();
}

void CalendarBox::Title::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto clip = e->rect();

	const auto triangleSize = st::lineWidth * 6;
	const auto triangleX = _textLeft;
	const auto triangleY = (st::calendarTitleHeight
		- st::calendarTitleFont->height) / 2
		+ st::calendarTitleFont->height / 2;
	auto triangle = QPainterPath();
	triangle.moveTo(triangleX, triangleY - triangleSize / 2);
	triangle.lineTo(triangleX + triangleSize, triangleY);
	triangle.lineTo(triangleX, triangleY + triangleSize / 2);
	triangle.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowSubTextFg);
	p.drawPath(triangle);

	p.setFont(st::calendarTitleFont);
	p.setPen(_styleColors.titleTextColor);
	Ui::DrawTextLeft(
		p,
		_textLeft + triangleSize * 2,
		(st::calendarTitleHeight - st::calendarTitleFont->height) / 2,
		width(),
		_text,
		_textWidth);

	paintDayNames(p, clip);
}

void CalendarBox::Title::paintDayNames(QPainter &p, QRect clip) {
	p.setFont(st::calendarDaysFont);
	p.setPen(st::calendarDaysFg);
	auto y = st::calendarTitleHeight + _st.padding.top();
	auto x = _st.padding.left();
	if (!myrtlrect(x, y, _st.cellSize.width() * kDaysInWeek, _st.daysHeight).intersects(clip)) {
		return;
	}
	const auto from = _context->firstDayOfWeek();
	const auto to = from + kDaysInWeek;
	for (auto i = from; i != to; ++i, x += _st.cellSize.width()) {
		auto rect = myrtlrect(x, y, _st.cellSize.width(), _st.daysHeight);
		if (!rect.intersects(clip)) {
			continue;
		}
		p.drawText(rect, langDayOfWeek(((i - 1) % 7) + 1), style::al_top);
	}
}

CalendarBox::CalendarBox(QWidget*, CalendarBoxArgs &&args)
: _st(args.st)
, _styleColors(args.stColors)
, _context(
	std::make_unique<Context>(
		args.month.value(),
		args.highlighted.value(),
		args.minDate,
		args.maxDate))
, _scroll(std::make_unique<ScrollArea>(this, st::calendarScroll))
, _inner(_scroll->setOwnedWidget(object_ptr<Inner>(
	this,
	_context.get(),
	_st,
	_styleColors,
	std::move(args.dynamicImageForDate))))
, _title(this, _context.get(), _st, _styleColors)
, _previous(this, _styleColors.iconButtonPrevious)
, _next(this, _styleColors.iconButtonNext)
, _callback(std::move(args.callback.value()))
, _finalize(std::move(args.finalize))
, _jumpTimer([=] { jump(_jumpButton); })
, _selectionChanged(std::move(args.selectionChanged)) {
	_inner->setRequireImage(args.requireImage);
	_context->setAllowsSelection(args.allowsSelection);

	_title->setClickedCallback([=,
			minDate = args.minDate,
			maxDate = args.maxDate] {
		BoxContent::uiShow()->show(Box([=](not_null<GenericBox*> box) {
			FillMonthYearPicker(
				box,
				_context->month(),
				minDate,
				maxDate,
				_st,
				[=](QDate date) {
					_watchScroll = false;
					_context->showMonth(date);
					setExactScroll();
				});
		}), LayerOption::KeepOther);
	});

	_scroll->scrolls(
	) | rpl::filter([=] {
		return _watchScroll;
	}) | rpl::on_next([=] {
		processScroll();
	}, lifetime());

	const auto setupJumps = [&](
			not_null<IconButton*> button,
			not_null<bool*> enabled) {
		button->events(
		) | rpl::filter([=] {
			return *enabled;
		}) | rpl::on_next([=](not_null<QEvent*> e) {
			const auto type = e->type();
			if (type == QEvent::MouseMove
				&& !(static_cast<QMouseEvent*>(e.get())->buttons()
					& Qt::LeftButton)) {
				showJumpTooltip(button);
			} else if (type == QEvent::Leave) {
				Ui::Tooltip::Hide();
			} else if (type == QEvent::MouseButtonPress
				&& (static_cast<QMouseEvent*>(e.get())->button()
					== Qt::LeftButton)) {
				jumpAfterDelay(button);
			} else if (type == QEvent::MouseButtonRelease
				&& (static_cast<QMouseEvent*>(e.get())->button()
					== Qt::LeftButton)) {
				_jumpTimer.cancel();
			}
		}, lifetime());
	};
	setupJumps(_previous.data(), &_previousEnabled);
	setupJumps(_next.data(), &_nextEnabled);

	_context->selectionUpdates(
	) | rpl::on_next([=] {
		if (!_context->selectionMode()) {
			_floatingDate = nullptr;
		} else if (!_floatingDate) {
			_floatingDate = std::make_unique<FloatingDate>(
				this,
				_context.get());
			rpl::combine(
				_scroll->geometryValue(),
				_floatingDate->widthValue()
			) | rpl::on_next([=](QRect scroll, int width) {
				const auto shift = _st.daysHeight
					- _st.padding.top()
					- st::calendarDaysFont->height;
				_floatingDate->move(
					scroll.x() + (scroll.width() - width) / 2,
					scroll.y() - shift);
			}, _floatingDate->lifetime());
		}
	}, lifetime());
}

CalendarBox::~CalendarBox() = default;

void CalendarBox::toggleSelectionMode(bool enabled) {
	_context->toggleSelectionMode(enabled);
}

QDate CalendarBox::selectedFirstDate() const {
	const auto min = _context->selectedMin();
	return min.has_value() ? _context->dateFromIndex(*min) : QDate();
}

QDate CalendarBox::selectedLastDate() const {
	const auto max = _context->selectedMax();
	return max.has_value() ? _context->dateFromIndex(*max) : QDate();
}

void CalendarBox::setDynamicImage(
		QDate date,
		std::shared_ptr<DynamicImage> image) {
	_inner->setDynamicImage(date, std::move(image));
}

void CalendarBox::showJumpTooltip(not_null<IconButton*> button) {
	_tooltipButton = button;
	Ui::Tooltip::Show(kTooltipDelay, this);
}

void CalendarBox::jumpAfterDelay(not_null<IconButton*> button) {
	_jumpButton = button;
	_jumpTimer.callOnce(kJumpDelay);
	Ui::Tooltip::Hide();
}

void CalendarBox::jump(QPointer<IconButton> button) {
	const auto jumpToIndex = [&](int index) {
		_watchScroll = false;
		_context->showMonth(_context->dateFromIndex(index));
		setExactScroll();
	};
	if (button == _previous.data() && _previousEnabled) {
		jumpToIndex(_context->minDayIndex());
	} else if (button == _next.data() && _nextEnabled) {
		jumpToIndex(_context->maxDayIndex());
	}
	_jumpButton = nullptr;
	_jumpTimer.cancel();
}

void CalendarBox::prepare() {
	_previous->setClickedCallback([=] { goPreviousMonth(); });
	_next->setClickedCallback([=] { goNextMonth(); });

	_inner->setDateChosenCallback([=, c = std::move(_callback)](
			const QDate &date) {
		c(date, crl::guard(this, [=] { closeBox(); }));
	});

	_context->monthValue(
	) | rpl::on_next([=](QDate month) {
		monthChanged(month);
	}, lifetime());
	setExactScroll();

	_context->selectionUpdates(
	) | rpl::on_next([=] {
		_selectionMode = _context->selectionMode();
		if (_selectionChanged) {
			const auto count = !_selectionMode
				? std::optional<int>()
				: !_context->selectedMin()
				? 0
				: (1 + *_context->selectedMax() - *_context->selectedMin());
			_selectionChanged(this, count);
		}
		if (!_selectionMode) {
			clearButtons();
			createButtons();
		}
	}, lifetime());
	createButtons();

	if (_finalize) {
		_finalize(this);
	}
}

bool CalendarBox::isPreviousEnabled() const {
	return (_context->minDayIndex() < 0);
}

bool CalendarBox::isNextEnabled() const {
	return (_context->maxDayIndex() >= _context->daysCount());
}

void CalendarBox::goPreviousMonth() {
	if (isPreviousEnabled()) {
		_watchScroll = false;
		_context->skipMonth(-1);
		setExactScroll();
	}
}

void CalendarBox::goNextMonth() {
	if (isNextEnabled()) {
		_watchScroll = false;
		_context->skipMonth(1);
		setExactScroll();
	}
}

void CalendarBox::setExactScroll() {
	const auto top = _st.padding.top()
		+ (_context->daysShift() / kDaysInWeek) * _st.cellSize.height();
	_scroll->scrollToY(top);
	_watchScroll = true;
}

void CalendarBox::processScroll() {
	const auto wasTop = _scroll->scrollTop();
	const auto wasShift = _context->daysShift();
	const auto point = _scroll->rect().center() + QPoint(0, wasTop);
	const auto row = (point.y() - _st.padding.top()) / _st.cellSize.height();
	const auto col = (point.x() - _st.padding.left()) / _st.cellSize.width();
	const auto index = row * kDaysInWeek + col;
	const auto date = _context->dateFromIndex(index - wasShift);
	if (_context->showsMonthOf(date)) {
		return;
	}
	const auto wasFirst = _context->dateFromIndex(-wasShift);
	const auto month = QDate(date.year(), date.month(), 1);
	_watchScroll = false;
	_context->showMonth(month);
	const auto nowShift = _context->daysShift();
	const auto nowFirst = _context->dateFromIndex(-nowShift);
	const auto delta = nowFirst.daysTo(wasFirst) / kDaysInWeek;
	_scroll->scrollToY(wasTop + delta * _st.cellSize.height());
	_watchScroll = true;
}

void CalendarBox::createButtons() {
	if (!_context->allowsSelection()) {
		addButton(tr::lng_close(), [=] { closeBox(); });
	} else if (!_context->selectionMode()) {
		addButton(tr::lng_close(), [=] { closeBox(); });
		addLeftButton(tr::lng_calendar_select_days(), [=] {
			_context->toggleSelectionMode(true);
		});
	} else {
		addButton(tr::lng_cancel(), [=] {
			_context->toggleSelectionMode(false);
		});
	}
}

QString CalendarBox::tooltipText() const {
	if (_tooltipButton == _previous.data()) {
		return tr::lng_calendar_start_tip(tr::now);
	} else if (_tooltipButton == _next.data()) {
		return tr::lng_calendar_end_tip(tr::now);
	}
	return QString();
}

QPoint CalendarBox::tooltipPos() const {
	return QCursor::pos();
}

bool CalendarBox::tooltipWindowActive() const {
	return window()->isActiveWindow();
}

void CalendarBox::monthChanged(QDate month) {
	setDimensions(
		_st.width,
		st::calendarTitleHeight + _st.daysHeight + _inner->countMaxHeight());

	_previousEnabled = isPreviousEnabled();
	_previous->setIconOverride(_previousEnabled
		? nullptr
		: &_styleColors.iconButtonPreviousDisabled);
	_previous->setRippleColorOverride(_previousEnabled
		? nullptr
		: &_styleColors.iconButtonRippleColorDisabled);
	_previous->setPointerCursor(_previousEnabled);
	if (!_previousEnabled) {
		_previous->clearState();
	}
	_nextEnabled = isNextEnabled();
	_next->setIconOverride(_nextEnabled
		? nullptr
		: &_styleColors.iconButtonNextDisabled);
	_next->setRippleColorOverride(_nextEnabled
		? nullptr
		: &_styleColors.iconButtonRippleColorDisabled);
	_next->setPointerCursor(_nextEnabled);
	if (!_nextEnabled) {
		_next->clearState();
	}
}

void CalendarBox::resizeEvent(QResizeEvent *e) {
	const auto dayWidth = st::calendarDaysFont->width(langDayOfWeek(7));
	const auto skip = _st.padding.left()
		+ _st.cellSize.width() * (kDaysInWeek - 1)
		+ (_st.cellSize.width() - dayWidth) / 2
		+ dayWidth;
	const auto right = width() - skip;
	const auto shift = _next->width()
		- (_next->width() - st::calendarPrevious.icon.width()) / 2
		- st::calendarPrevious.icon.width();
	_next->moveToRight(right - shift, 0);
	_previous->moveToRight(right - shift + _next->width(), 0);
	const auto title = st::calendarTitleHeight + _st.daysHeight;
	_title->setGeometryToLeft(0, 0, width(), title);
	_scroll->setGeometryToLeft(0, title, width(), height() - title);
	BoxContent::resizeEvent(e);
}

void CalendarBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		if (_context->selectionMode()) {
			_context->toggleSelectionMode(false);
		} else {
			e->ignore();
		}
	} else if (e->key() == Qt::Key_Home) {
		jump(_previous.data());
	} else if (e->key() == Qt::Key_End) {
		jump(_next.data());
	} else if (e->key() == Qt::Key_Left
		|| e->key() == Qt::Key_Up
		|| e->key() == Qt::Key_PageUp) {
		goPreviousMonth();
	} else if (e->key() == Qt::Key_Right
		|| e->key() == Qt::Key_Down
		|| e->key() == Qt::Key_PageDown) {
		goNextMonth();
	}
}

} // namespace Ui
