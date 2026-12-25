/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "statistics/view/stack_linear_chart_common.h"

#include "data/data_statistics_chart.h"
#include "statistics/chart_lines_filter_controller.h"
#include "statistics/statistics_common.h"

namespace Statistic {

PiePartData PiePartsPercentage(
		const std::vector<float64> &sums,
		float64 totalSum,
		bool round) {
	auto result = PiePartData();
	result.parts.reserve(sums.size());
	auto percentages = std::vector<int>(sums.size());
	if (totalSum > 0.) {
		auto remaining = 100;
		auto remainders = std::vector<std::pair<float64, int>>();
		remainders.reserve(sums.size());
		for (auto i = 0; i != sums.size(); ++i) {
			const auto exact = sums[i] * 100. / totalSum;
			const auto whole = int(exact);
			percentages[i] = whole;
			remaining -= whole;
			remainders.emplace_back(whole - exact, i);
		}
		ranges::sort(remainders);
		for (auto i = 0; i < remaining; ++i) {
			++percentages[remainders[i].second];
		}
	}

	auto stackedPercentage = 0.;
	for (auto i = 0; i != sums.size(); ++i) {
		const auto fraction = round
			? percentages[i] / 100.
			: totalSum > 0.
			? sums[i] / totalSum
			: 0.;
		stackedPercentage += fraction;
		result.parts.push_back({
			fraction,
			stackedPercentage * 360. - 180.,
			QString::number(percentages[i]) + '%',
		});
		result.pieHasSinglePart |= (fraction == 1.);
	}
	return result;
}

PiePartData PiePartsPercentageByIndices(
		const Data::StatisticalChart &chartData,
		const std::shared_ptr<LinesFilterController> &linesFilter,
		const Limits &xIndices) {
	auto sums = std::vector<float64>();
	sums.reserve(chartData.lines.size());
	auto totalSum = 0.;
	for (const auto &line : chartData.lines) {
		auto sum = ChartValue(0);
		for (auto i = xIndices.min; i <= xIndices.max; i++) {
			const auto index = int(base::SafeRound(i));
			Assert(index >= 0 && index < line.y.size());
			sum += std::max(line.y[index], ChartValue(0));
		}
		if (linesFilter) {
			sum *= linesFilter->alpha(line.id);
		}
		totalSum += sum;
		sums.push_back(sum);
	}
	return PiePartsPercentage(sums, totalSum, true);
}

} // namespace Statistic
