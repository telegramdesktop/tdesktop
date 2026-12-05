/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "spellcheck/spellcheck_types.h"

namespace Ui {

[[nodiscard]] inline bool HasTranslationTargetCode(LanguageId id) {
	return (QLocale::languageToCode(id.language()) == id.twoLetterCode());
}

} // namespace Ui
