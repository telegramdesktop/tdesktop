/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_routing.h"

#include <range/v3/algorithm/contains.hpp>
#include <range/v3/algorithm/count.hpp>
#include <range/v3/algorithm/find.hpp>
#include <range/v3/algorithm/find_if.hpp>
#include <range/v3/algorithm/max_element.hpp>
#include <range/v3/algorithm/none_of.hpp>
#include <range/v3/algorithm/stable_sort.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace Speech {
namespace {

constexpr auto kFrameSamples = 480;
constexpr auto kMarginFrames = 7;
constexpr auto kNoiseMargin = 12.;
constexpr auto kMinThreshold = -55.;
constexpr auto kSteps = std::array{ 1000, 2000, 5000, 10000 };
constexpr auto kPauseGrowth = 100;
constexpr auto kFinalMinSpeech = 500;
constexpr auto kFinalSureAt = .6f;
constexpr auto kNeverSure = 2.f;
constexpr auto kSwitchConfirmed = .8f;
constexpr auto kMinProbability = .1f;

[[nodiscard]] bool Has(const Model &model, const QString &base) {
	return ranges::contains(model.bases, base);
}

[[nodiscard]] QString FirstLanguage(
		const ModelList &list,
		const std::vector<QString> &candidates,
		const std::vector<QString> &enabled) {
	if (!enabled.empty()) {
		const auto i = ranges::find_if(candidates, [&](const QString &base) {
			return ranges::contains(enabled, base);
		});
		return (i != end(candidates)) ? *i : enabled.front();
	}
	const auto i = ranges::find_if(candidates, [&](const QString &base) {
		return list.routes.contains(base);
	});
	return (i != end(candidates)) ? *i : QString();
}

[[nodiscard]] int OthersIn(
		const Model &model,
		const QString &first,
		const std::vector<QString> &others) {
	auto result = 0;
	for (const auto &other : others) {
		if (other != first && Has(model, other)) {
			++result;
		}
	}
	return result;
}

[[nodiscard]] const Model *BestModel(
		const ModelList &list,
		const QString &first,
		const std::vector<QString> &others,
		const Fn<bool(const QString &key)> &downloaded) {
	auto result = (const Model*)nullptr;
	auto best = 0;
	for (const auto &model : list.models) {
		const auto quality = Quality(model, first);
		if (!quality) {
			continue;
		}
		const auto score = 1000 * quality
			+ 10 * OthersIn(model, first, others)
			+ (downloaded(model.key) ? 1 : 0);
		if (score > best) {
			result = &model;
			best = score;
		}
	}
	return result;
}

[[nodiscard]] bool Allowed(
		const RouteContext &context,
		const Model &model,
		const QString &base) {
	if (base == u"en"_q
		|| ranges::contains(context.candidates, base)
		|| ranges::contains(context.enabled, base)) {
		return true;
	}
	return ranges::none_of(context.candidates, [&](const QString &other) {
		return (other != u"en"_q) && Has(model, other);
	});
}

[[nodiscard]] const Model *ModelFor(
		const ModelList &list,
		const RouteContext &context,
		const Route &current,
		const QString &base,
		bool sure) {
	const auto fetch = context.autoDownload
		&& (sure || ranges::contains(context.candidates, base));
	const auto fits = [&](const Model &model) {
		return Has(model, base) && Allowed(context, model, base);
	};
	const auto i = ranges::find(list.models, current.key, &Model::key);
	if (i != end(list.models)
		&& fits(*i)
		&& (fetch || context.downloaded(i->key))) {
		return &*i;
	}
	const auto j = ranges::find_if(list.models, [&](const Model &model) {
		return fits(model) && context.downloaded(model.key);
	});
	if (j != end(list.models)) {
		return &*j;
	}
	const auto k = list.routes.find(base);
	return (fetch && k != end(list.routes) && fits(list.models[k->second]))
		? &list.models[k->second]
		: nullptr;
}

[[nodiscard]] float64 FrameEnergy(const int16 *frame) {
	auto sum = 0.;
	for (auto i = 0; i != kFrameSamples; ++i) {
		const auto value = frame[i] / 32768.;
		sum += value * value;
	}
	return 10. * std::log10(sum / kFrameSamples + 1e-12);
}

[[nodiscard]] float SureAt(int speechMs) {
	if (speechMs < 1000) {
		return kNeverSure;
	} else if (speechMs < 2000) {
		return .85f;
	} else if (speechMs < 5000) {
		return .75f;
	} else if (speechMs < 10000) {
		return .6f;
	}
	return .5f;
}

[[nodiscard]] Verdict TakeVerdict(
		const std::vector<QString> &labels,
		const std::vector<float> &probabilities,
		float sureAt) {
	const auto top = ranges::max_element(probabilities);
	if (top == end(probabilities)) {
		return {};
	}
	const auto &language = labels[top - begin(probabilities)];
	const auto speech = (language != u"other"_q)
		&& (language != u"nospeech"_q);
	return {
		.language = language,
		.probability = *top,
		.sure = speech && (*top >= sureAt),
	};
}

} // namespace

std::vector<QString> KeyboardCandidates(const std::vector<QString> &tags) {
	auto result = std::vector<QString>();
	for (const auto &tag : tags) {
		auto base = BaseLanguage(QString(tag).replace(u'_', u'-'));
		if (!base.isEmpty()
			&& base != u"und"_q
			&& !ranges::contains(result, base)) {
			result.push_back(std::move(base));
		}
	}
	return result;
}

std::optional<Route> StartingRoute(
		const ModelList &list,
		const RouteContext &context) {
	if (list.models.empty()) {
		return std::nullopt;
	}
	const auto &candidates = context.candidates;
	const auto &enabled = context.enabled;
	const auto &others = enabled.empty() ? candidates : enabled;
	const auto first = FirstLanguage(list, candidates, enabled);
	const auto model = first.isEmpty()
		? nullptr
		: BestModel(list, first, others, context.downloaded);
	if (!model) {
		const auto i = ranges::find_if(list.models, [&](const Model &entry) {
			return context.downloaded(entry.key);
		});
		const auto &fallback = (i != end(list.models))
			? *i
			: list.models.front();
		return Route{ .key = fallback.key, .bases = fallback.bases };
	}
	auto result = Route{ .key = model->key, .bases = { first } };
	for (const auto &other : others) {
		if (other != first && Has(*model, other)) {
			result.bases.push_back(other);
		}
	}
	return result;
}

std::optional<Route> RouteFor(
		const ModelList &list,
		const RouteContext &context,
		const Route &current,
		const QString &base) {
	if (const auto model = ModelFor(list, context, current, base, true)) {
		return Route{ .key = model->key, .bases = { base } };
	}
	return std::nullopt;
}

std::optional<Route> RouteAmong(
		const ModelList &list,
		const RouteContext &context,
		const Route &current,
		const std::vector<QString> &labels,
		const std::vector<float> &probabilities) {
	auto assigned = std::vector<const Model*>(labels.size());
	auto mass = std::vector<float>(list.models.size());
	for (auto i = 0; i != int(labels.size()); ++i) {
		if (probabilities[i] < kMinProbability) {
			continue;
		}
		assigned[i] = ModelFor(list, context, current, labels[i], false);
		if (assigned[i]) {
			mass[assigned[i] - list.models.data()] += probabilities[i];
		}
	}
	const auto best = ranges::max_element(mass);
	if (best == end(mass) || *best <= 0.f) {
		return std::nullopt;
	}
	const auto &model = list.models[best - begin(mass)];
	auto order = std::vector<int>(labels.size());
	std::iota(begin(order), end(order), 0);
	ranges::stable_sort(order, std::greater<>(), [&](int i) {
		return probabilities[i];
	});
	auto result = Route{ .key = model.key };
	for (const auto i : order) {
		if (assigned[i] == &model) {
			result.bases.push_back(labels[i]);
		}
	}
	const auto &first = current.bases.front();
	if (Has(model, first) && !ranges::contains(result.bases, first)) {
		result.bases.push_back(first);
	}
	return result;
}

std::vector<QString> RestrictLanguages(
		const ModelList &list,
		const RouteContext &context,
		const Route &current,
		const std::vector<QString> &labels) {
	auto result = context.candidates;
	for (const auto &label : labels) {
		if (!ranges::contains(result, label)
			&& ModelFor(list, context, current, label, true)) {
			result.push_back(label);
		}
	}
	return result;
}

std::optional<Route> RecordedRoute(
		const ModelList &list,
		Fn<bool(const QString &key)> downloaded,
		const std::vector<QString> &labels,
		const std::vector<float> &probabilities) {
	const auto context = RouteContext{
		.downloaded = std::move(downloaded),
		.autoDownload = true, // the caller decides if a model may download
	};
	const auto start = StartingRoute(list, context);
	const auto verdict = TakeVerdict(labels, probabilities, kFinalSureAt);
	if (!start
		|| verdict.language.isEmpty()
		|| verdict.language == u"nospeech"_q) {
		return start;
	} else if (verdict.sure) {
		return RouteFor(list, context, *start, verdict.language);
	} else if (verdict.probability >= kFinalSureAt) {
		return std::nullopt;
	}
	return RouteAmong(list, context, *start, labels, probabilities);
}

std::vector<float> SpeechOnly(gsl::span<const int16> samples) {
	const auto frames = int(samples.size()) / kFrameSamples;
	if (!frames) {
		return {};
	}
	auto energies = std::vector<float64>(frames);
	for (auto f = 0; f != frames; ++f) {
		energies[f] = FrameEnergy(samples.data() + f * kFrameSamples);
	}
	auto sorted = energies;
	const auto noise = begin(sorted) + frames / 10;
	std::nth_element(begin(sorted), noise, end(sorted));
	const auto threshold = std::max(*noise + kNoiseMargin, kMinThreshold);
	auto keep = std::vector<bool>(frames);
	for (auto f = 0; f != frames; ++f) {
		if (energies[f] > threshold) {
			const auto from = std::max(f - kMarginFrames, 0);
			const auto till = std::min(f + kMarginFrames + 1, frames);
			std::fill(begin(keep) + from, begin(keep) + till, true);
		}
	}
	auto result = std::vector<float>();
	result.reserve(ranges::count(keep, true) * kFrameSamples);
	for (auto f = 0; f != frames; ++f) {
		if (keep[f]) {
			const auto frame = samples.data() + f * kFrameSamples;
			for (auto i = 0; i != kFrameSamples; ++i) {
				result.push_back(frame[i] / 32768.f);
			}
		}
	}
	return result;
}

bool LiveCheckDue(int speechMs, int previousMs, int answeredMs) {
	const auto next = ranges::find_if(kSteps, [&](int step) {
		return step > answeredMs;
	});
	if (next != end(kSteps) && speechMs >= *next) {
		return true;
	}
	return (speechMs >= kSteps.front())
		&& (speechMs - previousMs < kPauseGrowth)
		&& (speechMs - answeredMs >= kPauseGrowth);
}

bool FinalCheckDue(int speechMs) {
	return (speechMs >= kFinalMinSpeech);
}

Verdict LiveVerdict(
		const std::vector<QString> &labels,
		const std::vector<float> &probabilities,
		int speechMs) {
	return TakeVerdict(labels, probabilities, SureAt(speechMs));
}

Verdict FinalVerdict(
		const std::vector<QString> &labels,
		const std::vector<float> &probabilities,
		int speechMs) {
	return TakeVerdict(
		labels,
		probabilities,
		std::min(kFinalSureAt, SureAt(speechMs)));
}

bool SwitchAllowed(const Verdict &verdict, bool confirmed) {
	return !confirmed || (verdict.probability >= kSwitchConfirmed);
}

} // namespace Speech
