/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

struct tinyasr_models;
struct tinyasr_session;
struct tinyasr_file;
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
	bool paragraphs = false;
};

[[nodiscard]] int32 LibraryVersion();
[[nodiscard]] LoadedModels LoadRecognizer(
	const QByteArray &model,
	const QByteArray &vad,
	const QByteArray &paragraphs);
[[nodiscard]] LoadedModels LoadLanguageIdentifier(const QByteArray &model);
[[nodiscard]] std::vector<QString> LanguageLabels(const TinylidModel *model);
[[nodiscard]] std::vector<float> IdentifyLanguage(
	const TinylidModel *model,
	gsl::span<const float> speech,
	const QByteArray &languages);

class RecognitionSession final {
public:
	RecognitionSession(
		std::shared_ptr<const tinyasr_models> models,
		const QByteArray &codes);
	RecognitionSession(const RecognitionSession &) = delete;
	RecognitionSession &operator=(const RecognitionSession &) = delete;
	~RecognitionSession();

	[[nodiscard]] bool valid() const;
	[[nodiscard]] QByteArray push(gsl::span<const float> pcm);
	[[nodiscard]] QByteArray finish();

private:
	std::shared_ptr<const tinyasr_models> _models;
	tinyasr_session *_session = nullptr;

};

class RecognitionFile final {
public:
	RecognitionFile(
		std::shared_ptr<const tinyasr_models> models,
		gsl::span<const float> pcm,
		const QByteArray &codes);
	RecognitionFile(const RecognitionFile &) = delete;
	RecognitionFile &operator=(const RecognitionFile &) = delete;
	~RecognitionFile();

	[[nodiscard]] bool valid() const;
	[[nodiscard]] QString language() const;
	[[nodiscard]] QByteArray next();

private:
	std::shared_ptr<const tinyasr_models> _models;
	tinyasr_file *_file = nullptr;

};

} // namespace Speech
