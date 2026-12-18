#include "secret_chats/secret_chats_view_request.h"

#include "core/application.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"

namespace SecretChats {

ViewRequest::ViewRequest()
: _retry([=] { schedule(); }) {
}

void ViewRequest::cancel() {
	++_revision;
	_queued = 0;
	_pending = nullptr;
	_retry.cancel();
}

void ViewRequest::submit(
		not_null<Main::Session*> session,
		FnMut<Task<>()> action,
		size_t bytes) {
	if (_session.get() != session.get()) {
		cancel();
	}
	++_revision;
	_pending = std::move(action);
	_bytes = bytes;
	_session = base::make_weak(session);
	schedule();
}

void ViewRequest::schedule() {
	if (!_pending || _queued || !_session || Core::Quitting()) {
		return;
	}
	const auto dispatch = [
		weak = base::make_weak(this),
		revision = _revision
	]() -> Task<> {
		if (!weak || weak->_queued != revision) {
			co_return;
		}
		weak->_queued = 0;
		if (weak->_revision != revision) {
			weak->schedule();
		} else if (auto action = base::take(weak->_pending)) {
			co_await action();
		}
	};
	if (_session->secretChats().postView(dispatch, _bytes)) {
		_queued = _revision;
		_retry.cancel();
	} else if (!_retry.isActive()) {
		_retry.callOnce(50);
	}
}

} // namespace SecretChats
