/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/control/cli_control.h"

#include "core/cli/cli_ipc.h"
#include "core/cli/cli_output.h"
#include "platform/platform_cli.h"
#include "platform/platform_specific.h"

#include <QtCore/QDeadlineTimer>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryFile>
#include <QtNetwork/QLocalSocket>

namespace Core::Cli {
namespace {

[[nodiscard]] QString DefaultDirectory() {
	const auto portable = cExeDir() + u"TelegramForcePortable"_q;
	if (cAlphaVersion() || QDir(portable).exists()) {
		return portable;
	}
#if (defined Q_OS_WIN || defined _DEBUG) \
	&& !defined Q_OS_WINRT \
	&& !defined OS_WIN_STORE \
	&& !defined OS_MAC_STORE
#ifdef Q_OS_WIN
	auto probe = QTemporaryFile(cExeDir() + u"log_XXXXXX"_q);
	if (probe.open()) {
#else
	if (QFileInfo(cExeDir()).isWritable()) {
#endif
		return cExeDir();
	}
#endif
	return psAppDataPath();
}

} // namespace

int RunControl(
		const QString &directory,
		QByteArray request,
		int timeout,
		Fn<int(const QByteArray&)> print) {
	constexpr auto kTimeout = 10000;
	auto socket = QLocalSocket();
	const auto name = ServerName(
		directory.isEmpty() ? DefaultDirectory() : directory,
		socket);
	request += ';';
	socket.setReadBufferSize(kMaxRequestSize);
	socket.connectToServer(name);
	if (!socket.waitForConnected(kTimeout)) {
		return PrintFailure(u"Could not connect to running Telegram."_q);
	} else if (!Platform::LocalSocketPeerAllowed(socket.socketDescriptor())) {
		return PrintFailure(u"Untrusted socket peer."_q);
	}
	auto deadline = QDeadlineTimer(timeout);
	if (socket.write(request) != request.size()) {
		return PrintFailure(u"Could not send control command."_q);
	}
	while (socket.bytesToWrite() > 0) {
		if (deadline.hasExpired()
			|| !socket.waitForBytesWritten(int(deadline.remainingTime()))) {
			return PrintFailure(u"Could not send control command."_q);
		}
	}
	auto reply = QByteArray();
	while (!reply.endsWith(';')) {
		if (deadline.hasExpired()
			|| (!socket.bytesAvailable()
				&& !socket.waitForReadyRead(int(deadline.remainingTime())))) {
			return PrintFailure(u"No control response."_q);
		}
		reply += socket.readAll();
		if (reply.size() > kMaxRequestSize) {
			return PrintFailure(u"Control response too large."_q);
		}
	}
	if (!reply.startsWith("DATA:")) {
		return PrintFailure(u"Unexpected control response."_q);
	}
	const auto data = QByteArray::fromBase64(
		reply.mid(5, reply.size() - 6),
		QByteArray::AbortOnBase64DecodingErrors);
	return print(data);
}

} // namespace Core::Cli
