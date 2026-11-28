/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/const_string.h"

#define TDESKTOP_REQUESTED_ALPHA_VERSION (0ULL)

#ifdef TDESKTOP_ALLOW_CLOSED_ALPHA
#define TDESKTOP_ALPHA_VERSION TDESKTOP_REQUESTED_ALPHA_VERSION
#else // TDESKTOP_ALLOW_CLOSED_ALPHA
#define TDESKTOP_ALPHA_VERSION (0ULL)
#endif // TDESKTOP_ALLOW_CLOSED_ALPHA

// used in Updater.cpp and Setup.iss for Windows
constexpr auto AppId = "{8B1E6C2A-4D3F-4A7B-9E51-2C7D0F6A9B34}"_cs;
constexpr auto AppNameOld = "Unixgram Old"_cs;
constexpr auto AppName = "Unixgram"_cs;
constexpr auto AppDeveloper = "alienc"_cs;
constexpr auto AppFile = "Telegram"_cs;
constexpr auto AppVersion = 7004007;
constexpr auto AppVersionStr = "7.4.7";
constexpr auto AppBetaVersion = false;
constexpr auto AppAlphaVersion = TDESKTOP_ALPHA_VERSION;
