/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"

namespace SecretChats {

inline constexpr auto kKeySize = 256;
inline constexpr auto kKeyHashSize = 36;

[[nodiscard]] uint64 KeyFingerprint(bytes::const_span key);

[[nodiscard]] QByteArray KeyVisualizationHash(bytes::const_span key);

[[nodiscard]] QByteArray LeftPaddedKey(bytes::vector &&key);

} // namespace SecretChats
