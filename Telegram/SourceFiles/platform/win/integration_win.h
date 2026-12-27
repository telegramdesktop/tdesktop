/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/platform/win/base_windows_shlobj_h.h"
#include "base/platform/win/base_windows_winrt.h"
#include "base/invoke_queued.h"
#include "base/timer.h"
#include "platform/platform_integration.h"

#include <QAbstractNativeEventFilter>

namespace Platform {

class TaskbarButtons;

class WindowsIntegration final
	: public Integration
	, public QAbstractNativeEventFilter {
public:
	WindowsIntegration();
	~WindowsIntegration();

	void init() override;

	[[nodiscard]] ITaskbarList3 *taskbarList() const;

	[[nodiscard]] static WindowsIntegration &Instance();

private:
	enum class PowerState {
		Awake,
		SuspendNotified,
		SuspendSettled,
		AutomaticResumeNotified,
		AutomaticResumeSettled,
		UserResumeNotified,
	};

	bool nativeEventFilter(
		const QByteArray &eventType,
		void *message,
		native_event_filter_result *result) override;
	bool processEvent(
		HWND hWnd,
		UINT msg,
		WPARAM wParam,
		LPARAM lParam,
		LRESULT *result);
	bool handleVkPacket(
		HWND hWnd,
		UINT msg,
		WPARAM wParam,
		LPARAM lParam,
		LRESULT *result);

	void createCustomJumpList();
	void refreshCustomJumpList();
	void setupTaskbarButtons(HWND window);

	bool _synthesizingVkPacketUp = false;
	uint32 _taskbarCreatedMsgId = 0;
	PowerState _powerState = PowerState::Awake;
	base::Timer _powerBroadcastTimer;
	SingleQueuedInvokation _routeChanges;
	HANDLE _routeChangesNotification = nullptr;
	winrt::com_ptr<ITaskbarList3> _taskbarList;
	winrt::com_ptr<ICustomDestinationList> _jumpList;
	std::unique_ptr<TaskbarButtons> _taskbarButtons;

};

[[nodiscard]] std::unique_ptr<Integration> CreateIntegration();

} // namespace Platform
