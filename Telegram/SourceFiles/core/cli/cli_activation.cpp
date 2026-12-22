/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_activation.h"

#include "base/basic_types.h"

#include <QtCore/QDir>

namespace Core::Cli {
namespace {

[[nodiscard]] QUrl ResolveTarget(
		const QString &target,
		const QString &initialDirectory) {
	if (!target.contains(u"://"_q) || QDir::isAbsolutePath(target)) {
		return QUrl::fromUserInput(target, initialDirectory);
	}
	const auto url = QUrl(target.trimmed());
	const auto empty = url.isLocalFile()
		? url.toLocalFile().isEmpty()
		: url.host().isEmpty();
	if (empty && url != QUrl(u"tg://"_q)) {
		return {};
	}
	return url;
}

} // namespace

std::variant<Activation, ParseError> ResolveActivation(
		const Action &action,
		const QString &initialDirectory) {
	auto result = Activation();
	if (const auto open = std::get_if<Open>(&action)) {
		for (const auto &target : open->targets) {
			const auto url = ResolveTarget(target, initialDirectory);
			if (!url.isValid()) {
				return ParseError{ Error::InvalidTarget };
			} else if (url.toEncoded().size() > kMaxArgumentLength) {
				return ParseError{ Error::TooLong };
			} else if (!result.urls.isEmpty()
				&& result.urls.front().isLocalFile() != url.isLocalFile()) {
				return ParseError{ Error::MixedTargets };
			}
			result.urls.push_back(url);
		}
	} else if (std::holds_alternative<ShowSettings>(action)) {
		result.settings = true;
	}
	return result;
}

} // namespace Core::Cli
