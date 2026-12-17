#include "platform/linux/secret_chat_unlock_linux.h"

#include "base/algorithm.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QTimer>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusPendingCallWatcher>
#include <QtDBus/QDBusVariant>

namespace Storage::details {
namespace {

constexpr auto kPromptTimeout = 90000;

class UnlockPrompt final : public QObject {
	Q_OBJECT

public:
	UnlockPrompt(
		const QString &service,
		const QString &path,
		Fn<void(bool)> done);
	void start();

private Q_SLOTS:
	void completed(bool dismissed, const QDBusVariant &);

private:
	[[nodiscard]] QDBusMessage call(const QString &method) const;
	void finish(bool unlocked);
	const QString _service;
	const QString _path;
	const QString _interface = u"org.freedesktop.Secret.Prompt"_q;
	Fn<void(bool)> _done;
};

UnlockPrompt::UnlockPrompt(
	const QString &service,
	const QString &path,
	Fn<void(bool)> done)
: QObject(QCoreApplication::instance())
, _service(service)
, _path(path)
, _done(std::move(done)) {
}

void UnlockPrompt::start() {
	auto bus = QDBusConnection::sessionBus();
	if (!bus.connect(
			_service,
			_path,
			_interface,
			u"Completed"_q,
			this,
			SLOT(completed(bool,QDBusVariant)))) {
		finish(false);
		return;
	}
	auto request = call(u"Prompt"_q);
	request << QString();
	const auto watcher = std::make_unique<QDBusPendingCallWatcher>(
		bus.asyncCall(request, 3000),
		this).release();
	connect(
		watcher,
		&QDBusPendingCallWatcher::finished,
		this,
		[this, watcher] {
		if (watcher->isError()) {
			finish(false);
		}
	});
	QTimer::singleShot(
		kPromptTimeout,
		this,
		[this] {
		if (_done) {
			QDBusConnection::sessionBus().send(call(u"Dismiss"_q));
			finish(false);
		}
	});
}

void UnlockPrompt::completed(bool dismissed, const QDBusVariant &) {
	finish(!dismissed);
}

QDBusMessage UnlockPrompt::call(const QString &method) const {
	return QDBusMessage::createMethodCall(
		_service,
		_path,
		_interface,
		method);
}

void UnlockPrompt::finish(bool unlocked) {
	if (auto done = base::take(_done)) {
		deleteLater();
		done(unlocked);
	}
}

} // namespace

void ShowSecretChatPrompt(
		const QString &service,
		const QString &path,
		Fn<void(bool)> done) {
	std::make_unique<UnlockPrompt>(
		service,
		path,
		std::move(done)).release()->start();
}

} // namespace Storage::details

#include "secret_chat_unlock_linux.moc"
