/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_options.h"
#include "platform/platform_cli.h"

#include <QtCore/QDir>

#include <windows.h>

namespace Platform {

bool CliOptionAvailable(const Core::Cli::Option &option) {
	using Core::Cli::Rule;
	return option.key != Core::Cli::Key::WebviewHelper
		&& option.rule != Rule::IgnoredPrefix;
}

bool AbsolutePackagePath(const QString &path) {
	return QDir::isAbsolutePath(path);
}

bool WriteCliOutput(const QByteArray &text, bool error) {
	const auto stream = error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
	auto handle = GetStdHandle(stream);
	if (!handle || handle == INVALID_HANDLE_VALUE) {
		AttachConsole(ATTACH_PARENT_PROCESS);
		handle = GetStdHandle(stream);
		if (!handle || handle == INVALID_HANDLE_VALUE) {
			const auto message = QString::fromUtf8(text).toStdWString();
			return MessageBoxW(
				nullptr,
				message.c_str(),
				L"Telegram",
				MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION)) != 0;
		}
	}
	auto written = DWORD();
	const auto size = DWORD(text.size());
	return WriteFile(handle, text.constData(), size, &written, nullptr)
		&& written == size;
}

} // namespace Platform
