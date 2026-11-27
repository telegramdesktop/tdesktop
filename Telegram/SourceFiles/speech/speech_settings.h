/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Speech {

[[nodiscard]] bool LiveTextEnabled();
void SetLiveTextEnabled(bool enabled);
[[nodiscard]] rpl::producer<bool> LiveTextEnabledChanges();

[[nodiscard]] std::vector<QString> EnabledLanguages();
void SetEnabledLanguages(const std::vector<QString> &bases);

[[nodiscard]] QString PickedVariant(const QString &base);
void SetPickedVariant(const QString &base, const QString &code);

[[nodiscard]] QString RememberedLanguage();
void SetRememberedLanguage(const QString &base);

} // namespace Speech
