/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_parser.h"

namespace Core::Cli {
struct Option;
} // namespace Core::Cli

namespace Platform {

[[nodiscard]] bool CliOptionAvailable(const Core::Cli::Option &option);
[[nodiscard]] bool AbsolutePackagePath(const QString &path);
using CliFormatter = QByteArray (*)(int columns, bool color);

[[nodiscard]] bool WriteFormattedCliOutput(CliFormatter format);
[[nodiscard]] bool WriteCliOutput(const QByteArray &text, bool error);
[[nodiscard]] std::optional<int> RunCliCommand(
	const Core::Cli::ParseResult &request);

} // namespace Platform
