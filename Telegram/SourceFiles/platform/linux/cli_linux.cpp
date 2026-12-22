/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_options.h"
#include "platform/platform_cli.h"

namespace Platform {

bool CliOptionAvailable(const Core::Cli::Option &option) {
	using Core::Cli::Rule;
	return option.rule != Rule::IgnoredPrefix;
}

} // namespace Platform
