/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/basic_types.h"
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

bool WriteFormattedCliOutput(CliFormatter format) {
	auto output = GetStdHandle(STD_OUTPUT_HANDLE);
	if (!output || output == INVALID_HANDLE_VALUE) {
		AttachConsole(ATTACH_PARENT_PROCESS);
		output = GetStdHandle(STD_OUTPUT_HANDLE);
	}
	auto mode = DWORD();
	auto info = CONSOLE_SCREEN_BUFFER_INFO();
	if (!GetConsoleMode(output, &mode)
		|| !GetConsoleScreenBufferInfo(output, &info)) {
		return WriteCliOutput(format(0, false), false);
	}
	const auto columns = info.srWindow.Right - info.srWindow.Left + 1;
	const auto vt = mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
	const auto color = qEnvironmentVariableIsEmpty("NO_COLOR")
		&& SetConsoleMode(output, vt);
	const auto text = QString::fromUtf8(format(columns, color))
		.replace(u"\n"_q, u"\r\n"_q);
	auto written = DWORD();
	const auto size = DWORD(text.size());
	const auto ok = WriteConsoleW(
		output,
		text.utf16(),
		size,
		&written,
		nullptr);
	if (color && mode != vt) {
		SetConsoleMode(output, mode);
	}
	return ok && written == size;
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
