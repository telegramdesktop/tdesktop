/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QDate>
#include <QtCore/QDateTime>

namespace Lang {

// The dates are shown in the Persian (Jalali) calendar, if enabled.
extern const char kOptionJalaliCalendar[];
[[nodiscard]] bool JalaliCalendar();

struct CalendarDate {
	int year = 0;
	int month = 0; // 1..12
	int day = 0; // 1..31
};

[[nodiscard]] CalendarDate JalaliFromDate(QDate date);
[[nodiscard]] QDate DateFromJalali(int year, int month, int day);

[[nodiscard]] QString JalaliMonth(int month);
[[nodiscard]] QString JalaliDayOfMonth(QDate date); // 2 Dey
[[nodiscard]] QString JalaliDayOfMonthYear(QDate date); // 2 Dey 1405
[[nodiscard]] QString JalaliShort(QDate date); // 1405/10/02

// These use the calendar that is shown to the user.
[[nodiscard]] CalendarDate ToCalendar(QDate date);
[[nodiscard]] QDate FromCalendar(int year, int month, int day);
[[nodiscard]] QDate CalendarMonthStart(QDate date);
[[nodiscard]] QDate CalendarAddMonths(QDate date, int months); // Month start.
[[nodiscard]] int CalendarDaysInMonth(QDate date);
[[nodiscard]] QString CalendarMonth(int month);
[[nodiscard]] QString CalendarMonthYear(QDate date);
[[nodiscard]] int CalendarFirstDayOfWeek(); // 1..7

} // namespace Lang

[[nodiscard]] QString langDateShort(QDate date);
[[nodiscard]] QString langDateTimeLong(const QDateTime &date);
