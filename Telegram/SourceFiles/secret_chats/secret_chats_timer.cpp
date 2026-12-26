#include "secret_chats/secret_chats_timer.h"

#include "lang/lang_keys.h"

namespace {

constexpr auto kMinute = 60;
constexpr auto kHour = 60 * kMinute;
constexpr auto kDay = 24 * kHour;
constexpr auto kWeek = 7 * kDay;
constexpr auto kYear = 365 * kDay;

} // namespace

SecretChatTtlParts SecretChatTtlPartsFrom(TimeId ttl) {
	return {
		.days = ttl / kDay,
		.hours = (ttl % kDay) / kHour,
		.minutes = (ttl % kHour) / kMinute,
		.seconds = ttl % kMinute,
	};
}

TimeId SecretChatTtlSeconds(SecretChatTtlParts parts) {
	return parts.days * kDay
		+ parts.hours * kHour
		+ parts.minutes * kMinute
		+ parts.seconds;
}

namespace SecretChats {
namespace {

struct TimerUnit {
	TimeId seconds = 0;
	tr::phrase<lngtag_count> full;
	tr::phrase<lngtag_count> compact;
};

constexpr auto kUnits = std::array{
	TimerUnit{ kYear, tr::lng_years, tr::lng_years_badge },
	TimerUnit{ kWeek, tr::lng_weeks, tr::lng_weeks_badge },
	TimerUnit{ kDay, tr::lng_days, tr::lng_days_badge },
	TimerUnit{ kHour, tr::lng_hours, tr::lng_hours_badge },
	TimerUnit{ kMinute, tr::lng_minutes, tr::lng_minutes_tiny },
	TimerUnit{ 1, tr::lng_seconds, tr::lng_seconds_tiny },
};

} // namespace

QString TimerText(TimeId ttl, TimerFormat format) {
	const auto full = (format == TimerFormat::Full);
	if (ttl <= 0) {
		return full
			? tr::lng_settings_ttl_after_off(tr::now)
			: tr::lng_secret_chat_ttl_off(tr::now);
	}
	auto result = QString();
	for (const auto &unit : kUnits) {
		const auto count = ttl / unit.seconds;
		if (!count) {
			continue;
		}
		ttl %= unit.seconds;
		const auto phrase = full ? unit.full : unit.compact;
		if (!result.isEmpty()) {
			result += ' ';
		}
		result += phrase(tr::now, lt_count, count);
		if (!ttl) {
			break;
		} else if (format == TimerFormat::Badge) {
			result += '+';
			break;
		}
	}
	return result;
}

} // namespace SecretChats
