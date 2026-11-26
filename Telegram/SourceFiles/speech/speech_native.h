/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

struct tinyasr_models;
struct TinylidModel;

namespace Speech {

enum class LoadError : uchar {
	None,
	Model,
	Vad,
	Unavailable,
};

struct LoadedModels {
	std::shared_ptr<const tinyasr_models> recognizer;
	std::shared_ptr<const TinylidModel> languageIdentifier;
	std::vector<QString> codes;
	LoadError error = LoadError::None;
};

[[nodiscard]] int32 LibraryVersion();
[[nodiscard]] LoadedModels LoadRecognizer(
	const QByteArray &model,
	const QByteArray &vad);
[[nodiscard]] LoadedModels LoadLanguageIdentifier(const QByteArray &model);

} // namespace Speech
