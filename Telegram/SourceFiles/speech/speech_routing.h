/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "speech/speech_model_rules.h"

#include <optional>
#include <vector>

namespace Speech {

struct Route {
	QString key;
	std::vector<QString> bases;

	friend inline bool operator==(const Route &, const Route &) = default;
};

struct RouteContext {
	std::vector<QString> candidates;
	std::vector<QString> enabled;
	Fn<bool(const QString &key)> downloaded;
	bool autoDownload = false;
};

struct Verdict {
	QString language;
	float probability = 0.f;
	bool sure = false;
};

[[nodiscard]] std::vector<QString> KeyboardCandidates(
	const std::vector<QString> &tags);

[[nodiscard]] std::optional<Route> StartingRoute(
	const ModelList &list,
	const RouteContext &context);
[[nodiscard]] std::optional<Route> RouteFor(
	const ModelList &list,
	const RouteContext &context,
	const Route &current,
	const QString &base);
[[nodiscard]] std::optional<Route> RouteAmong(
	const ModelList &list,
	const RouteContext &context,
	const Route &current,
	const std::vector<QString> &labels,
	const std::vector<float> &probabilities);
[[nodiscard]] std::vector<QString> RestrictLanguages(
	const ModelList &list,
	const RouteContext &context,
	const Route &current,
	const std::vector<QString> &labels);
[[nodiscard]] std::optional<Route> RecordedRoute(
	const ModelList &list,
	Fn<bool(const QString &key)> downloaded,
	const std::vector<QString> &labels,
	const std::vector<float> &probabilities);

[[nodiscard]] std::vector<float> SpeechOnly(gsl::span<const int16> samples);
[[nodiscard]] bool LiveCheckDue(int speechMs, int previousMs, int answeredMs);
[[nodiscard]] bool FinalCheckDue(int speechMs);
[[nodiscard]] Verdict LiveVerdict(
	const std::vector<QString> &labels,
	const std::vector<float> &probabilities,
	int speechMs);
[[nodiscard]] Verdict FinalVerdict(
	const std::vector<QString> &labels,
	const std::vector<float> &probabilities,
	int speechMs);
[[nodiscard]] bool SwitchAllowed(const Verdict &verdict, bool confirmed);

} // namespace Speech
