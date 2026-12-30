/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/notifications_emoji.h"

#include "ui/emoji_config.h"

#include <array>

namespace Window::Notifications {
namespace {

struct EmojiCodeRange {
	constexpr EmojiCodeRange(char32_t code)
	: first(code)
	, last(code) {
	}

	constexpr EmojiCodeRange(char32_t from, char32_t till)
	: first(from)
	, last(till) {
	}

	char32_t first;
	char32_t last;
};

// Emoji_Presentation ranges from Unicode 18.0 emoji-data.txt.
constexpr EmojiCodeRange kEmojiPresentationRanges[] = {
	{ 0x231A, 0x231B },
	{ 0x23E9, 0x23EC },
	0x23F0,
	0x23F3,
	{ 0x25FD, 0x25FE },
	{ 0x2614, 0x2615 },
	{ 0x2648, 0x2653 },
	0x267F,
	0x2693,
	0x26A1,
	{ 0x26AA, 0x26AB },
	{ 0x26BD, 0x26BE },
	{ 0x26C4, 0x26C5 },
	0x26CE,
	0x26D4,
	0x26EA,
	{ 0x26F2, 0x26F3 },
	0x26F5,
	0x26FA,
	0x26FD,
	0x2705,
	{ 0x270A, 0x270B },
	0x2728,
	0x274C,
	0x274E,
	{ 0x2753, 0x2755 },
	0x2757,
	{ 0x2795, 0x2797 },
	0x27B0,
	0x27BF,
	{ 0x2B1B, 0x2B1C },
	0x2B50,
	0x2B55,
	0x1F004,
	0x1F0CF,
	0x1F18E,
	{ 0x1F191, 0x1F19A },
	{ 0x1F1E6, 0x1F1FF },
	0x1F201,
	0x1F21A,
	0x1F22F,
	{ 0x1F232, 0x1F236 },
	{ 0x1F238, 0x1F23A },
	{ 0x1F250, 0x1F251 },
	{ 0x1F300, 0x1F320 },
	{ 0x1F32D, 0x1F335 },
	{ 0x1F337, 0x1F37C },
	{ 0x1F37E, 0x1F393 },
	{ 0x1F3A0, 0x1F3CA },
	{ 0x1F3CF, 0x1F3D3 },
	{ 0x1F3E0, 0x1F3F0 },
	0x1F3F4,
	{ 0x1F3F8, 0x1F43E },
	0x1F440,
	{ 0x1F442, 0x1F4FC },
	{ 0x1F4FF, 0x1F53D },
	{ 0x1F54B, 0x1F54E },
	{ 0x1F550, 0x1F567 },
	0x1F57A,
	{ 0x1F595, 0x1F596 },
	0x1F5A4,
	{ 0x1F5FB, 0x1F64F },
	{ 0x1F680, 0x1F6C5 },
	0x1F6CC,
	{ 0x1F6D0, 0x1F6D2 },
	{ 0x1F6D5, 0x1F6D9 },
	{ 0x1F6DC, 0x1F6DF },
	{ 0x1F6EB, 0x1F6EC },
	{ 0x1F6F4, 0x1F6FC },
	{ 0x1F7E0, 0x1F7EB },
	0x1F7F0,
	{ 0x1F90C, 0x1F93A },
	{ 0x1F93C, 0x1F945 },
	{ 0x1F947, 0x1F9FF },
	{ 0x1FA70, 0x1FA7C },
	{ 0x1FA80, 0x1FAC6 },
	0x1FAC8,
	{ 0x1FACC, 0x1FADD },
	{ 0x1FADF, 0x1FAEB },
	{ 0x1FAEF, 0x1FAFA },
};

template <char32_t From, char32_t Till>
consteval auto MakeEmojiBitmap() {
	static_assert((Till - From) % 64 == 0);
	auto result = std::array<uint64_t, (Till - From) / 64>();
	for (const auto &[first, last] : kEmojiPresentationRanges) {
		for (auto code = first; code <= last; ++code) {
			if (code >= From && code < Till) {
				const auto index = code - From;
				result[index / 64] |= uint64_t(1) << (index % 64);
			}
		}
	}
	return result;
}

constexpr auto kBasic = MakeEmojiBitmap<0x2300, 0x2C00>();
constexpr auto kExtended = MakeEmojiBitmap<0x1F000, 0x1FB00>();

[[nodiscard]] constexpr bool IsEmojiPresentation(char32_t code) {
	const auto test = [](const auto &bits, char32_t index) {
		return (bits[index / 64] >> (index % 64)) & 1;
	};
	if (code >= 0x2300 && code < 0x2C00) {
		return test(kBasic, code - 0x2300);
	} else if (code >= 0x1F000 && code < 0x1FB00) {
		return test(kExtended, code - 0x1F000);
	}
	return false;
}

static_assert([] {
	for (const auto &[first, last] : kEmojiPresentationRanges) {
		for (auto code = first; code <= last; ++code) {
			if (!IsEmojiPresentation(code)) {
				return false;
			}
		}
	}
	return true;
}());

[[nodiscard]] bool IsKnownSingleEmoji(QStringView text) {
	auto length = 0;
	if (Ui::Emoji::Find(text, &length) && (length == text.size())) {
		return true;
	}
	if (text.size() == 1) {
		// Handle PostfixRequired emoji (©, ®, ™) that Ui::Emoji::Find
		// rejects without U+FE0F.
		const QChar withPostfix[2] = { text[0], QChar(Ui::Emoji::kPostfix) };
		return Ui::Emoji::Find(withPostfix, withPostfix + 2, &length)
			&& (length == 2);
	}
	return false;
}

[[nodiscard]] bool NeedsEmojiPresentationSelector(char32_t code) {
	if (code == 0x200D
		|| code == 0x20E3
		|| code == 0xFE0E
		|| code == 0xFE0F
		|| (code >= 0x1F3FB && code <= 0x1F3FF)
		|| (code >= 0x1F1E6 && code <= 0x1F1FF)
		|| (code >= 0xE0020 && code <= 0xE007F)) {
		return false;
	}
	return !IsEmojiPresentation(code);
}

} // namespace

QString WithEmojiPresentation(const QString &text) {
	if (text.size() > 2 && !IsKnownSingleEmoji(text)) {
		return text;
	}
	const auto size = int(text.size());
	auto result = QString();
	auto copied = 0;
	for (auto i = 0; i < size;) {
		const auto unit = text[i];
		auto step = 1;
		auto code = char32_t(unit.unicode());
		if (unit.isHighSurrogate()
			&& (i + 1 < size)
			&& text[i + 1].isLowSurrogate()) {
			code = QChar::surrogateToUcs4(unit, text[i + 1]);
			step = 2;
		}
		const auto next = i + step;
		const auto followedByBoundary = (next == size)
			|| (text[next] == QChar(0x200D))
			|| (text[next] == QChar(0x20E3));
		if (followedByBoundary && NeedsEmojiPresentationSelector(code)) {
			if (result.isEmpty()) {
				if (size <= 2 && !IsKnownSingleEmoji(text)) {
					return text;
				}
				result.reserve(size + 2);
			}
			result.append(text.constData() + copied, next - copied);
			result.append(QChar(Ui::Emoji::kPostfix));
			copied = next;
		}
		i = next;
	}
	if (result.isEmpty()) {
		return text;
	}
	if (copied < size) {
		result.append(text.constData() + copied, size - copied);
	}
	return result;
}

} // namespace Window::Notifications
