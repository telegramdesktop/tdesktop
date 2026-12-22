/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_ipc.h"

#include "base/basic_types.h"

#include <charconv>

namespace Core::Cli {
namespace {

constexpr char kTokenPrefix[] = "XDG_ACTIVATION_TOKEN:";
constexpr char kBatchPrefix[] = "BATCH:";

[[nodiscard]] QByteArray EncodeUrls(const QList<QUrl> &urls) {
	auto bytes = QByteArray();
	for (const auto &url : urls) {
		auto encoded = url.toEncoded();
		encoded.replace("%", "%0025");
		encoded.replace(";", "%003b");
		bytes += "OPEN:" + encoded + ';';
		if (bytes.size() > kMaxRequestSize) {
			return {};
		}
	}
	if (urls.size() > 1) {
		// Older receivers ignore the byte count and read the OPEN records.
		bytes.prepend(kBatchPrefix + QByteArray::number(bytes.size()) + ';');
	}
	return bytes;
}

[[nodiscard]] QUrl DecodeUrl(QByteArray encoded) {
	encoded.replace("%003b", ";");
	encoded.replace("%0025", "%");
	if (encoded.size() > kMaxArgumentLength) {
		return {};
	}
	return QUrl::fromEncoded(encoded, QUrl::StrictMode);
}

} // namespace

std::optional<QByteArray> EncodeRequest(
		const Launch &launch,
		const Activation &activation,
		const QByteArray &token) {
	auto result = QByteArray();
	if (std::holds_alternative<Quit>(launch.action)) {
		return QByteArray("CMD:quit;");
	} else if (!activation.urls.isEmpty()) {
		result = EncodeUrls(activation.urls);
		if (result.isEmpty()) {
			return std::nullopt;
		}
	} else if (activation.settings) {
		result = "CMD:settings;";
	} else if (launch.options.autoStart) {
		return QByteArray();
	} else {
		result = "CMD:show;";
	}
	if (!token.isEmpty()) {
		result.prepend(kTokenPrefix + token.toBase64() + ';');
	}
	if (result.size() > kMaxRequestSize) {
		return std::nullopt;
	}
	return result;
}

ReadResult RequestReader::feed(const QByteArray &bytes) {
	if (_stream == Stream::Done
		|| bytes.size() > kMaxRequestSize - _buffer.size()) {
		return Invalid();
	}
	_buffer.append(bytes);
	if (!_buffer.endsWith(';')) {
		return Incomplete();
	}

	auto body = _buffer;
	auto result = Message();
	if (body.startsWith(kTokenPrefix)) {
		const auto end = body.indexOf(';');
		constexpr auto start = int(sizeof(kTokenPrefix) - 1);
		result.token = QByteArray::fromBase64(body.mid(start, end - start));
		body.remove(0, end + 1);
		if (body.isEmpty()) {
			return Incomplete();
		}
	}

	const auto batch = body.startsWith(kBatchPrefix);
	if (batch) {
		const auto end = body.indexOf(';');
		constexpr auto start = int(sizeof(kBatchPrefix) - 1);
		const auto last = body.constData() + end;
		auto size = 0;
		const auto parsed = std::from_chars(
			body.constData() + start,
			last,
			size);
		if (parsed.ec != std::errc() || parsed.ptr != last) {
			return Invalid();
		}
		body.remove(0, end + 1);
		if (size <= 0 || size > kMaxRequestSize || body.size() > size) {
			return Invalid();
		} else if (body.size() < size) {
			return Incomplete();
		} else if (!body.startsWith("OPEN:")) {
			return Invalid();
		}
	}
	_buffer.clear();

	if (body.startsWith("CMD:")) {
		if (_stream != Stream::Initial) {
			return Invalid();
		}
		if (body == "CMD:quit;") {
			result.action = Quit();
		} else if (body == "CMD:settings;") {
			result.action = Activation{ .settings = true };
		} else if (body != "CMD:show;") {
			return Invalid();
		}
		_stream = Stream::Done;
		return result;
	}

	auto urls = QList<QUrl>();
	auto controls = QStringList();
	for (auto from = 0; from < body.size();) {
		const auto end = body.indexOf(';', from);
		const auto record = body.mid(from, end - from);
		from = end + 1;
		if (record.startsWith("OPEN:")) {
			const auto url = DecodeUrl(record.mid(5));
			const auto type = url.isLocalFile()
				? Stream::Files
				: Stream::Links;
			if (!url.isValid()
				|| url.isRelative()
				|| (_stream != Stream::Initial && _stream != type)) {
				return Invalid();
			}
			_stream = type;
			urls.push_back(url);
		} else if (record.startsWith("CTRL:")
			&& (_stream == Stream::Initial || _stream == Stream::Control)) {
			_stream = Stream::Control;
			controls.push_back(QString::fromLatin1(record.mid(5)));
		} else {
			return Invalid();
		}
	}
	if (!controls.isEmpty()) {
		result.action = Control{ std::move(controls) };
	} else {
		result.action = Activation{ .urls = std::move(urls) };
	}
	if (batch) {
		_stream = Stream::Done;
	}
	return result;
}

QByteArray EncodeReply(Reply reply) {
	return "RES:"
		+ QByteArray::number(reply.processId)
		+ '_'
		+ QByteArray::number(reply.windowId)
		+ ';';
}

ReplyResult DecodeReply(const QByteArray &bytes) {
	const auto end = bytes.indexOf(';');
	if (end < 0 && bytes.size() < kMaxReplySize) {
		return Incomplete();
	} else if (end < 0 || end >= kMaxReplySize || !bytes.startsWith("RES:")) {
		return Invalid();
	}
	auto reply = Reply();
	const auto last = bytes.constData() + end;
	const auto process = std::from_chars(
		bytes.constData() + 4,
		last,
		reply.processId);
	if (process.ec != std::errc()
		|| !reply.processId
		|| process.ptr == last
		|| *process.ptr != '_') {
		return Invalid();
	}
	const auto window = std::from_chars(
		process.ptr + 1,
		last,
		reply.windowId);
	if (window.ec != std::errc() || window.ptr != last) {
		return Invalid();
	}
	return reply;
}

} // namespace Core::Cli
