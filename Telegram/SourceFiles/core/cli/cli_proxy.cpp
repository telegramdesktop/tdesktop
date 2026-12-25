/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_proxy.h"

#include "base/basic_types.h"
#include "core/cli/cli_ipc.h"
#include "core/cli/cli_output.h"
#include "core/control/external_control.h"
#include "platform/platform_cli.h"
#include "platform/platform_specific.h"

#include <QtCore/QDeadlineTimer>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTemporaryFile>
#include <QtNetwork/QLocalSocket>

#include <algorithm>

namespace Core::Cli {
namespace {

[[nodiscard]] int PrintResponse(
		const QByteArray &data,
		const Proxy &proxy) {
	const auto checking = (proxy.command == u"proxy-check"_q);
	const auto connection = (proxy.command == u"proxy-status"_q);
	const auto result = QJsonDocument::fromJson(data).object();
	const auto ok = result.value("ok");
	const auto state = result.value("state").toString();
	const auto available = result.value(
		connection ? "connected" : "available");
	const auto code = (!ok.toBool() || available.isNull())
		? 1
		: ((checking || connection) && !available.toBool()) ? 3 : 0;
	if (!ok.isBool()
		|| (connection && ok.toBool() && state.isEmpty())
		|| (ok.toBool()
			&& (connection || (checking && !available.isNull()))
			&& !available.isBool())) {
		return PrintFailure(u"Invalid proxy response."_q);
	} else if (proxy.json) {
		const auto written = Platform::WriteCliOutput(
			QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n',
			!ok.toBool());
		return written ? code : 1;
	} else if (!ok.toBool()) {
		return PrintFailure(result.value("error").toString());
	} else if (connection) {
		const auto text = state.toUtf8() + '\n';
		return Platform::WriteCliOutput(text, false) ? code : 1;
	} else if (!checking && !result.contains("proxies")) {
		return 0;
	}
	auto text = checking
		? u"ID\tType\tAddress\tStatus\n"_q
		: u"ID\tType\tAddress\n"_q;
	const auto list = result.contains("proxies")
		? result.value("proxies").toArray()
		: QJsonArray{ result };
	for (const auto &entry : list) {
		const auto item = entry.toObject();
		text += u"%1\t%2\t%3:%4"_q.arg(
			QString::number(item.value("id").toInt()),
			item.value("type").toString(),
			item.value("host").toString(),
			QString::number(item.value("port").toInt()));
		if (checking) {
			const auto status = item.value("available");
			text += status.isNull()
				? u"\tNot tested"_q
				: status.toBool()
				? u"\t%1 ms"_q.arg(item.value("ping_ms").toInt())
				: u"\tUnavailable"_q;
		} else if (item.value("selected").toBool()) {
			text += u" *"_q;
		}
		text += '\n';
	}
	if (!checking) {
		text += u"Mode: %1\n"_q.arg(result.value("mode").toString());
	}
	return Platform::WriteCliOutput(text.toUtf8(), false) ? code : 1;
}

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

int RunProxy(const Proxy &proxy, const QString &directory) {
	constexpr auto kTimeout = 10000;
	constexpr auto kReplyGrace = 5000;
	auto socket = QLocalSocket();
	const auto name = ServerName(
		directory.isEmpty() ? DefaultDirectory() : directory,
		socket);
	auto request = "CTRL:" + proxy.command.toLatin1();
	if (!proxy.argument.isEmpty()) {
		auto value = proxy.argument.toUtf8();
		if (value == "-") {
			auto input = QFile();
			if (!input.open(stdin, QIODevice::ReadOnly)) {
				return PrintFailure(u"Could not read stdin."_q);
			}
			value = input.readLine(kMaxArgumentLength + 3);
			if (value.endsWith('\n')) {
				value.chop(1);
				if (value.endsWith('\r')) {
					value.chop(1);
				}
			}
		}
		const auto valid = [](char ch) {
			return ch > ' ' && ch <= '~' && ch != ';';
		};
		if (value.isEmpty()
			|| value.size() > kMaxArgumentLength
			|| !std::all_of(value.begin(), value.end(), valid)) {
			return PrintError({ Error::InvalidProxy });
		}
		request += ':' + value;
	}
	request += ';';
	socket.setReadBufferSize(kMaxRequestSize);
	socket.connectToServer(name);
	if (!socket.waitForConnected(kTimeout)) {
		return PrintFailure(u"Could not connect to running Telegram."_q);
	} else if (!Platform::LocalSocketPeerAllowed(socket.socketDescriptor())) {
		return PrintFailure(u"Untrusted socket peer."_q);
	}
	const auto timeout = (proxy.command == u"proxy-check"_q)
		? (kProxyCheckDeadline + kReplyGrace)
		: kTimeout;
	auto deadline = QDeadlineTimer(timeout);
	if (socket.write(request) != request.size()) {
		return PrintFailure(u"Could not send proxy command."_q);
	}
	while (socket.bytesToWrite() > 0) {
		if (deadline.hasExpired()
			|| !socket.waitForBytesWritten(int(deadline.remainingTime()))) {
			return PrintFailure(u"Could not send proxy command."_q);
		}
	}
	auto reply = QByteArray();
	while (!reply.endsWith(';')) {
		if (deadline.hasExpired()
			|| (!socket.bytesAvailable()
				&& !socket.waitForReadyRead(int(deadline.remainingTime())))) {
			return PrintFailure(u"No proxy response."_q);
		}
		reply += socket.readAll();
		if (reply.size() > kMaxRequestSize) {
			return PrintFailure(u"Proxy response too large."_q);
		}
	}
	if (!reply.startsWith("DATA:")) {
		return PrintFailure(u"Unexpected proxy response."_q);
	}
	const auto data = QByteArray::fromBase64(
		reply.mid(5, reply.size() - 6),
		QByteArray::AbortOnBase64DecodingErrors);
	return PrintResponse(data, proxy);
}

} // namespace Core::Cli
