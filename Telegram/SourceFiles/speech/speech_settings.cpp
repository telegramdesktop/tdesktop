/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_settings.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "speech/speech_catalog.h"
#include "speech/speech_store.h"

namespace Speech {
namespace {

constexpr auto kLiveTextKey = std::string_view("speech.live_text");
constexpr auto kLanguagesKey = std::string_view("speech.languages");

[[nodiscard]] std::string VariantKey(const QString &base) {
	return "speech.variant." + base.toStdString();
}

} // namespace

bool LiveTextEnabled() {
	return Core::App().settings().readPref<bool>(kLiveTextKey, true);
}

void SetLiveTextEnabled(bool enabled) {
	Core::App().settings().writePref<bool>(kLiveTextKey, enabled);
}

std::vector<QString> EnabledLanguages() {
	const auto &catalog = Core::App().speechCatalog();
	const auto raw = Core::App().settings().readPref<QByteArray>(
		kLanguagesKey);
	auto result = std::vector<QString>();
	for (const auto &part : raw.split(',')) {
		const auto base = QString::fromUtf8(part);
		const auto model = catalog.model(base);
		if (model && catalog.store().downloaded(model->key)) {
			result.push_back(base);
		}
	}
	return result;
}

void SetEnabledLanguages(const std::vector<QString> &bases) {
	const auto value = QStringList(begin(bases), end(bases)).join(',');
	Core::App().settings().writePref<QByteArray>(
		kLanguagesKey,
		value.toUtf8());
}

QString PickedVariant(const QString &base) {
	return QString::fromUtf8(
		Core::App().settings().readPref<QByteArray>(VariantKey(base)));
}

void SetPickedVariant(const QString &base, const QString &code) {
	Core::App().settings().writePref<QByteArray>(
		VariantKey(base),
		code.toUtf8());
}

} // namespace Speech
