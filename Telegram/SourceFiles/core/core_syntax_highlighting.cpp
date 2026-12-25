/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/core_syntax_highlighting.h"

#include "core/version.h"
#include "platform/platform_widget_helper.h"
#include "spellcheck/spellcheck_highlight_syntax.h"
#include "twidget/remote_stream.h"

#include <QtCore/QtEndian>

#include <atomic>
#include <chrono>
#include <future>

namespace Core {
namespace {

constexpr auto kExitWait = crl::time(1000);
constexpr auto kKillWait = crl::time(1000);
constexpr auto kWireWait = std::chrono::seconds(3);
constexpr auto kSizeBytes = uint64(4);
constexpr auto kMaxOpeningBytes = uint64(4) << 20;
constexpr auto kMaxRequestBytes = uint64(1) << 20;
constexpr auto kMaxAnswerBytes = uint64(32) << 20;
constexpr auto kAnswerBytesPerCodeByte = uint64(1024);

using Clock = std::chrono::steady_clock;
using Stream = twidget::SandboxRemoteStream;

struct Answer {
	std::optional<QByteArray> body;
	QString failure;
	bool closed = false;
};

class Highlighter final {
public:
	[[nodiscard]] std::optional<QByteArray> tokenize(
		const QByteArray &grammars,
		const QByteArray &language,
		const QByteArray &code);
	void finish();

private:
	[[nodiscard]] bool start(
		const QByteArray &grammars,
		Clock::duration &budget);
	[[nodiscard]] Answer exchange(
		const QByteArray &frame,
		uint64 bound,
		Clock::duration &budget);
	void retire(const QString &reason);

	std::optional<Platform::WidgetHelper::Launched> _helper;
	bool _disabled = false;

};

auto Instance = (Highlighter*)nullptr;
auto Stopping = std::atomic<bool>(false);
auto ExitRetry = Fn<void()>();

void AppendSize(QByteArray &to, uint64 size) {
	const auto bytes = qToLittleEndian(quint32(size));
	to.append(reinterpret_cast<const char*>(&bytes), sizeof(bytes));
}

[[nodiscard]] std::optional<QByteArray> Frame(
		const QByteArray &first,
		const QByteArray &second,
		uint64 bound) {
	const auto body = 2 * kSizeBytes
		+ uint64(first.size())
		+ uint64(second.size());
	if (body > bound) {
		return std::nullopt;
	}
	auto result = QByteArray();
	result.reserve(qsizetype(kSizeBytes + body));
	AppendSize(result, body);
	AppendSize(result, first.size());
	result.append(first);
	AppendSize(result, second.size());
	result.append(second);
	return result;
}

[[nodiscard]] uint64 ReadExact(Stream &stream, char *data, uint64 size) {
	auto filled = uint64();
	while (filled < size) {
		const auto read = stream.read(data + filled, size_t(size - filled));
		if (!read) {
			break;
		}
		filled += read;
	}
	return filled;
}

[[nodiscard]] Answer Exchange(
		Stream &stream,
		const QByteArray &frame,
		uint64 bound) {
	const auto ended = Answer{
		.failure = u"its stream ended"_q,
		.closed = true,
	};
	const auto bytes = std::string_view(
		frame.constData(),
		size_t(frame.size()));
	if (!stream.write(bytes)) {
		return ended;
	}
	char header[kSizeBytes] = { 0 };
	const auto got = ReadExact(stream, header, kSizeBytes);
	if (!got) {
		return ended;
	} else if (got != kSizeBytes) {
		return { .failure = u"a cut answer"_q };
	}
	const auto size = qFromLittleEndian<quint32>(header);
	if (size > bound) {
		return { .failure = u"an answer past its bound"_q };
	}
	auto body = QByteArray(qsizetype(size), Qt::Uninitialized);
	if (ReadExact(stream, body.data(), size) != size) {
		return { .failure = u"a cut answer"_q };
	}
	return { .body = std::move(body) };
}

std::optional<QByteArray> Highlighter::tokenize(
		const QByteArray &grammars,
		const QByteArray &language,
		const QByteArray &code) {
	if (Stopping) {
		return std::nullopt;
	}
	const auto request = Frame(language, code, kMaxRequestBytes);
	if (!request) {
		return std::nullopt;
	}
	const auto bound = std::min(
		kMaxAnswerBytes,
		kAnswerBytesPerCodeByte * (uint64(code.size()) + 1));
	auto budget = Clock::duration(kWireWait);
	const auto reused = _helper.has_value();
	if (!reused && !start(grammars, budget)) {
		return std::nullopt;
	}
	auto answer = exchange(*request, bound, budget);
	if (reused && answer.closed) {
		retire(answer.failure);
		if (!start(grammars, budget)) {
			return std::nullopt;
		}
		answer = exchange(*request, bound, budget);
	}
	if (!answer.body) {
		retire(answer.failure);
	}
	return answer.body;
}

bool Highlighter::start(
		const QByteArray &grammars,
		Clock::duration &budget) {
	if (_disabled || Stopping) {
		return false;
	}
	const auto opening = Frame(
		QByteArray::number(AppVersion),
		grammars,
		kMaxOpeningBytes);
	if (!opening) {
		return false;
	}
	auto launched = Platform::WidgetHelper::Launched();
	try {
		launched = Platform::WidgetHelper::Launch({
			QString::fromLatin1(Platform::WidgetHelper::kHighlightArgument),
		});
	} catch (const std::exception &e) {
		launched.error = QString::fromUtf8(e.what());
	}
	if (!launched.error.isEmpty()) {
		LOG(("Highlighting Error: The helper could not start: %1."
			).arg(launched.error));
		if (launched.complete) {
			_helper = std::move(launched);
			retire(u"its start failed"_q);
		}
		return false;
	}
	_helper = std::move(launched);
	LOG(("Highlighting: Helper %1 started.").arg(_helper->pid));
	const auto ready = exchange(*opening, 0, budget);
	if (!ready.body) {
		retire(u"no Ready, "_q + ready.failure);
		return false;
	}
	return true;
}

Answer Highlighter::exchange(
		const QByteArray &frame,
		uint64 bound,
		Clock::duration &budget) {
	const auto stream = _helper->stream;
	const auto started = Clock::now();
	auto result = Answer();
	try {
		auto running = std::async(std::launch::async, [=] {
			return Exchange(*stream, frame, bound);
		});
		if (running.wait_for(budget) == std::future_status::ready) {
			result = running.get();
		} else {
			stream->shutdown();
			running.wait();
			result.failure = u"no answer in time"_q;
		}
	} catch (const std::exception &e) {
		result.failure = QString::fromUtf8(e.what());
	}
	budget -= std::min(budget, Clock::now() - started);
	return result;
}

void Highlighter::retire(const QString &reason) {
	auto helper = base::take(_helper);
	if (helper->stream) {
		helper->stream->shutdown();
	}
	const auto result = helper->complete(kExitWait, kKillWait);
	const auto pid = QString::number(helper->pid);
	LOG(("Highlighting: Helper %1 ended after %2, %3."
		).arg(pid, reason, result.detail));
	if (!result.reaped) {
		_disabled = true;
		LOG(("Highlighting Error: The helper %1 was not reaped, "
			"it is not started again.").arg(pid));
	}
}

void Highlighter::finish() {
	if (_helper) {
		retire(u"the quit"_q);
	}
}

void Stopped() {
	Instance = nullptr;
	if (const auto retry = base::take(ExitRetry)) {
		retry();
	}
}

} // namespace

void SetupSyntaxHighlighting() {
	if (!Platform::WidgetHelper::Enabled()) {
		return;
	}
	Instance = new Highlighter();
	Spellchecker::SetSyntaxTokenizer([instance = Instance](
			const QByteArray &grammars,
			const QByteArray &language,
			const QByteArray &code) {
		return instance->tokenize(grammars, language, code);
	});
}

bool IsSyntaxHighlightingExitPrevent(Fn<void()> retry) {
	if (!Instance) {
		return false;
	} else if (!Stopping.exchange(true)) {
		const auto instance = Instance;
		const auto waiting = Spellchecker::StopSyntaxHighlighting([=] {
			instance->finish();
			crl::on_main([] {
				Stopped();
			});
		});
		if (!waiting) {
			Instance = nullptr;
			return false;
		}
	}
	ExitRetry = std::move(retry);
	return true;
}

} // namespace Core
