/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <string>

namespace Platform {

[[nodiscard]] inline std::wstring QuotedArgument(const std::wstring &value) {
	if (!value.empty()
		&& value.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
		return value;
	}
	auto result = std::wstring(1, L'"');
	auto slashes = std::size_t();
	for (const auto ch : value) {
		if (ch == L'\\') {
			++slashes;
			continue;
		}
		result.append((ch == L'"') ? (slashes * 2 + 1) : slashes, L'\\');
		slashes = 0;
		result.push_back(ch);
	}
	result.append(slashes * 2, L'\\');
	result.push_back(L'"');
	return result;
}

} // namespace Platform
