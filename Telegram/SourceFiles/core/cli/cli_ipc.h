/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/cli/cli_activation.h"

class QLocalSocket;

namespace Core::Cli {

[[nodiscard]] QString ServerName(
	const QString &directory,
	QLocalSocket &socket);

inline constexpr auto kMaxRequestSize = 1024 * 1024;
inline constexpr auto kMaxReplySize = 64;

struct Control {
	QStringList commands;
};

struct Message {
	std::variant<Activation, Quit, Control> action;
	QByteArray token;
};

struct Reply {
	quint64 processId = 0;
	quint64 windowId = 0;
};

struct Incomplete {};
struct Invalid {};
using ReadResult = std::variant<Incomplete, Invalid, Message>;
using ReplyResult = std::variant<Incomplete, Invalid, Reply>;

class RequestReader {
public:
	[[nodiscard]] ReadResult feed(const QByteArray &bytes);

private:
	enum class Stream {
		Initial,
		Files,
		Links,
		Control,
		Done,
	};

	Stream _stream = Stream::Initial;
	QByteArray _buffer;

};

[[nodiscard]] std::optional<QByteArray> EncodeRequest(
	const Launch &launch,
	const Activation &activation,
	const QByteArray &token);

[[nodiscard]] QByteArray EncodeReply(Reply reply);
[[nodiscard]] ReplyResult DecodeReply(const QByteArray &bytes);

} // namespace Core::Cli
