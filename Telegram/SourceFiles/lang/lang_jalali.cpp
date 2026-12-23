/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "lang/lang_jalali.h"

#include "base/options.h"
#include "lang/lang_keys.h"

#include <QtCore/QLocale>

namespace Lang {
namespace {

constexpr auto kMonthsInYear = 12;
constexpr auto kLongMonths = 6;
constexpr auto kLeapCycle = 33;
constexpr auto kDaysInLeapCycle = kLeapCycle * 365 + 8;

base::options::toggle OptionJalaliCalendar({
	.id = kOptionJalaliCalendar,
	.name = "Persian (Jalali) calendar",
	.description = "Show dates in the Persian calendar.",
	.defaultValue = true,
	.restartRequired = true,
});

// QCalendar uses the 2820 years cycle, which has a wrong leap year in 1404.
// The 33 years cycle gives the official calendar for the years 1244 - 1472.
[[nodiscard]] int LeapYearsBefore(int yearInCycle) {
	auto result = 0;
	for (const auto leap : { 1, 5, 9, 13, 17, 22, 26, 30 }) {
		if (leap < yearInCycle) {
			++result;
		}
	}
	return result;
}

[[nodiscard]] qint64 DaysBeforeYearInCycle(int yearInCycle) {
	return yearInCycle * 365 + LeapYearsBefore(yearInCycle);
}

[[nodiscard]] qint64 CycleStart(int cycle) {
	// 1386 = 42 * 33 is the first year of a cycle.
	static const auto kKnown = QDate(2007, 3, 21).toJulianDay();
	return kKnown + (cycle - 42) * qint64(kDaysInLeapCycle);
}

[[nodiscard]] int DaysBeforeMonth(int month) {
	const auto passed = month - 1;
	return passed * 30 + std::min(passed, kLongMonths);
}

} // namespace

const char kOptionJalaliCalendar[] = "jalali-calendar";

bool JalaliCalendar() {
	return OptionJalaliCalendar.value();
}

CalendarDate JalaliFromDate(QDate date) {
	if (!date.isValid()) {
		return {};
	}
	const auto julian = date.toJulianDay();
	const auto fromKnown = julian - CycleStart(0);
	auto cycle = int(fromKnown / kDaysInLeapCycle);
	if (fromKnown < 0 && (fromKnown % kDaysInLeapCycle)) {
		--cycle;
	}
	const auto inCycle = julian - CycleStart(cycle);
	auto yearInCycle = int(inCycle / 365);
	if (yearInCycle >= kLeapCycle
		|| DaysBeforeYearInCycle(yearInCycle) > inCycle) {
		--yearInCycle;
	}
	const auto inYear = int(inCycle - DaysBeforeYearInCycle(yearInCycle));
	constexpr auto kInLongMonths = kLongMonths * 31;
	const auto month = (inYear < kInLongMonths)
		? (1 + inYear / 31)
		: (1 + kLongMonths + (inYear - kInLongMonths) / 30);
	return {
		.year = cycle * kLeapCycle + yearInCycle,
		.month = month,
		.day = 1 + inYear - DaysBeforeMonth(month),
	};
}

QDate DateFromJalali(int year, int month, int day) {
	Expects(year > 0);
	Expects(month >= 1 && month <= kMonthsInYear);

	return QDate::fromJulianDay(CycleStart(year / kLeapCycle)
		+ DaysBeforeYearInCycle(year % kLeapCycle)
		+ DaysBeforeMonth(month)
		+ (day - 1));
}

QString JalaliMonth(int month) {
	switch (month) {
	case 1: return u"Farvardin"_q;
	case 2: return u"Ordibehesht"_q;
	case 3: return u"Khordad"_q;
	case 4: return u"Tir"_q;
	case 5: return u"Mordad"_q;
	case 6: return u"Shahrivar"_q;
	case 7: return u"Mehr"_q;
	case 8: return u"Aban"_q;
	case 9: return u"Azar"_q;
	case 10: return u"Dey"_q;
	case 11: return u"Bahman"_q;
	case 12: return u"Esfand"_q;
	}
	return u"MONTH_ERR"_q;
}

QString JalaliDayOfMonth(QDate date) {
	const auto jalali = JalaliFromDate(date);
	return QString::number(jalali.day) + ' ' + JalaliMonth(jalali.month);
}

QString JalaliDayOfMonthYear(QDate date) {
	return JalaliDayOfMonth(date)
		+ ' '
		+ QString::number(JalaliFromDate(date).year);
}

QString JalaliShort(QDate date) {
	const auto jalali = JalaliFromDate(date);
	return u"%1/%2/%3"_q
		.arg(jalali.year)
		.arg(jalali.month, 2, 10, QChar('0'))
		.arg(jalali.day, 2, 10, QChar('0'));
}

CalendarDate ToCalendar(QDate date) {
	return JalaliCalendar()
		? JalaliFromDate(date)
		: CalendarDate{ date.year(), date.month(), date.day() };
}

QDate FromCalendar(int year, int month, int day) {
	return JalaliCalendar()
		? DateFromJalali(year, month, day)
		: QDate(year, month, day);
}

QDate CalendarMonthStart(QDate date) {
	return date.addDays(1 - ToCalendar(date).day);
}

QDate CalendarAddMonths(QDate date, int months) {
	const auto from = ToCalendar(date);
	const auto index = from.year * kMonthsInYear + (from.month - 1) + months;
	return FromCalendar(
		index / kMonthsInYear,
		(index % kMonthsInYear) + 1,
		1);
}

int CalendarDaysInMonth(QDate date) {
	return CalendarMonthStart(date).daysTo(CalendarAddMonths(date, 1));
}

QString CalendarMonth(int month) {
	return JalaliCalendar() ? JalaliMonth(month) : Month(month)(tr::now);
}

QString CalendarMonthYear(QDate date) {
	const auto shown = ToCalendar(date);
	return JalaliCalendar()
		? (JalaliMonth(shown.month) + ' ' + QString::number(shown.year))
		: langMonthOfYearFull(shown.month, shown.year);
}

int CalendarFirstDayOfWeek() {
	return static_cast<int>(JalaliCalendar()
		? Qt::Saturday
		: QLocale().firstDayOfWeek());
}

} // namespace Lang

QString langDateShort(QDate date) {
	return Lang::JalaliCalendar()
		? Lang::JalaliShort(date)
		: QLocale().toString(date, QLocale::ShortFormat);
}

QString langDateTimeLong(const QDateTime &date) {
	return Lang::JalaliCalendar()
		? (langDayOfWeekFull(date.date())
			+ u", "_q
			+ Lang::JalaliDayOfMonthYear(date.date())
			+ ' '
			+ QLocale().toString(date.time(), QLocale::ShortFormat))
		: QLocale().toString(date, QLocale::LongFormat);
}
