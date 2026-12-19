/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/core_settings.h"

#include "base/platform/base_platform_info.h"
#include "calls/group/calls_group_common.h"
#include "chat_helpers/spellchecker_locale_ids.h"
#include "history/view/history_view_quick_action.h"
#include "lang/lang_keys.h"
#include "lang/translate_target.h"
#include "platform/platform_notifications_manager.h"
#include "spellcheck/spellcheck_types.h"
#include "storage/serialize_common.h"
#include "ui/gl/gl_detection.h"
#include "ui/widgets/fields/input_field.h"
#include "webrtc/webrtc_device_common.h"
#include "window/section_widget.h"

namespace Core {
namespace {

constexpr auto kInitialVideoQuality = 480; // Start with SD.
constexpr auto kMinIvZoom = 25;
constexpr auto kMaxIvZoom = 400;
constexpr auto kLanguageCodesFormat = qint32(1);
constexpr auto kPlainModePref = "plain_mode"_cs;
constexpr auto kSecretMapPreviews = "secret-map-previews";

[[nodiscard]] QString SerializeLanguage(QLocale::Language language) {
	return (language > QLocale::C)
		? QLocale::languageToCode(language)
		: QString();
}

[[nodiscard]] std::vector<LanguageId> DeserializeLanguages(
		const QStringList &codes) {
	auto result = std::vector<LanguageId>();
	for (const auto &code : codes) {
		const auto language = QLocale::codeToLanguage(code);
		if (language <= QLocale::C) {
			LOG(("Translate Settings: Skipping unknown language code: %1"
				).arg(code));
			continue;
		}
		const auto id = LanguageId{ language };
		if (!ranges::contains(result, id)) {
			result.push_back(id);
		}
	}
	return result;
}

[[nodiscard]] std::vector<LanguageId> MigrateTranslationLanguages(
		std::vector<LanguageId> &&list,
		int scheme) {
	auto result = std::vector<LanguageId>();
	for (const auto &id : list) {
		const auto raw = quint64(id.value);
		const auto recovered = Spellchecker::RecoverLangIdFromSerialized(
			raw,
			scheme);
		if (!recovered) {
			LOG(("Translate Settings: Dropped unknown language id: %1"
				).arg(raw));
			continue;
		}
		if (recovered != int(id.value)) {
			LOG(("Translate Settings: Migrated language id %1 -> %2"
				).arg(int(id.value)).arg(recovered));
		}
		const auto language = LanguageId{ QLocale::Language(recovered) };
		if (!ranges::contains(result, language)) {
			result.push_back(language);
		}
	}
	ranges::sort(result);
	result.erase(std::unique(result.begin(), result.end()), result.end());
	return result;
}

[[nodiscard]] int DefaultIvZoom() {
	const auto exact = cScale() * 100 / cScreenScale();
	const auto snap10 = ((exact + 5) / 10) * 10;
	const auto snap25 = ((exact + 12) / 25) * 25;
	return (std::abs(exact - snap25) <= std::abs(exact - snap10))
		? snap25
		: snap10;
}

[[nodiscard]] int ResolveIvZoom(int value) {
	return std::clamp(
		(value > 0) ? value : DefaultIvZoom(),
		kMinIvZoom,
		kMaxIvZoom);
}

[[nodiscard]] WindowPosition Deserialize(const QByteArray &data) {
	QDataStream stream(data);
	stream.setVersion(QDataStream::Qt_5_1);

	auto result = WindowPosition();
	stream
		>> result.x
		>> result.y
		>> result.w
		>> result.h
		>> result.moncrc
		>> result.maximized
		>> result.scale;
	return result;
}

void LogPosition(const WindowPosition &position, const QString &name) {
	DEBUG_LOG(("%1 Pos: Writing to storage %2, %3, %4, %5"
		" (scale %6%, maximized %7)")
		.arg(name)
		.arg(position.x)
		.arg(position.y)
		.arg(position.w)
		.arg(position.h)
		.arg(position.scale)
		.arg(position.maximized));
}

[[nodiscard]] QByteArray Serialize(const WindowPosition &position) {
	auto result = QByteArray();
	const auto size = 7 * sizeof(qint32);
	result.reserve(size);
	{
		QDataStream stream(&result, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< qint32(position.x)
			<< qint32(position.y)
			<< qint32(position.w)
			<< qint32(position.h)
			<< qint32(position.moncrc)
			<< qint32(position.maximized)
			<< qint32(position.scale);
	}
	return result;
}

[[nodiscard]] QString Serialize(RecentEmojiDocument document) {
	return u"%1-%2"_q.arg(document.id).arg(document.test ? 1 : 0);
}

[[nodiscard]] std::optional<RecentEmojiDocument> ParseRecentEmojiDocument(
		const QString &serialized) {
	const auto parts = QStringView(serialized).split('-');
	if (parts.size() != 2 || parts[1].size() != 1) {
		return {};
	}
	const auto id = parts[0].toULongLong();
	const auto test = parts[1][0];
	if (!id || (test != '0' && test != '1')) {
		return {};
	}
	return RecentEmojiDocument{ id, (test == '1') };
}

[[nodiscard]] quint32 SerializeVideoQuality(Media::VideoQuality quality) {
	static_assert(sizeof(Media::VideoQuality) == sizeof(uint32));
	auto result = uint32();
	const auto data = static_cast<const void*>(&quality);
	memcpy(&result, data, sizeof(quality));
	return result;
}

[[nodiscard]] Media::VideoQuality DeserializeVideoQuality(quint32 value) {
	auto result = Media::VideoQuality();
	const auto data = static_cast<void*>(&result);
	memcpy(data, &value, sizeof(result));
	return (result.height <= 4320) ? result : Media::VideoQuality();
}

} // namespace

[[nodiscard]] WindowPosition AdjustToScale(
		WindowPosition position,
		const QString &name) {
	DEBUG_LOG(("%1 Pos: Initializing first %2, %3, %4, %5 "
		"(scale %6%, maximized %7)")
		.arg(name)
		.arg(position.x)
		.arg(position.y)
		.arg(position.w)
		.arg(position.h)
		.arg(position.scale)
		.arg(position.maximized));

	if (!position.scale) {
		return position;
	}
	const auto scaleFactor = cScale() / float64(position.scale);
	if (scaleFactor != 1.) {
		// Change scale while keeping the position center in place.
		position.x += position.w / 2;
		position.y += position.h / 2;
		position.w *= scaleFactor;
		position.h *= scaleFactor;
		position.x -= position.w / 2;
		position.y -= position.h / 2;
	}
	return position;
}

Settings::Settings()
: _sendSubmitWay(Ui::InputSubmitSettings::Enter)
, _floatPlayerColumn(Window::Column::Second)
, _floatPlayerCorner(RectPart::TopRight)
, _dialogsWithChatWidthRatio(DefaultDialogsWidthRatio())
, _dialogsNoChatWidthRatio(DefaultDialogsWidthRatio())
, _videoQuality({ .height = kInitialVideoQuality }) {
}

Settings::~Settings() = default;

QByteArray Settings::serialize() const {
	const auto themesAccentColors = _themesAccentColors.serialize();
	const auto windowPosition = Serialize(_windowPosition);
	LogPosition(_windowPosition, u"Window"_q);
	const auto mediaViewPosition = Serialize(_mediaViewPosition);
	LogPosition(_mediaViewPosition, u"Viewer"_q);
	const auto ivPosition = Serialize(_ivPosition);
	LogPosition(_ivPosition, u"IV"_q);
	const auto callPanelPosition = Serialize(_callPanelPosition);
	LogPosition(_callPanelPosition, u"CallPanel"_q);
	const auto proxy = _proxy.serialize();
	const auto skipLanguages = _skipTranslationLanguages.current();

	auto recentEmojiPreloadGenerated = std::vector<RecentEmojiPreload>();
	if (_recentEmojiPreload.empty()) {
		recentEmojiPreloadGenerated.reserve(_recentEmoji.size());
		for (const auto &[id, rating] : _recentEmoji) {
			auto string = QString();
			if (const auto document = std::get_if<RecentEmojiDocument>(
					&id.data)) {
				string = Serialize(*document);
			} else if (const auto emoji = std::get_if<EmojiPtr>(&id.data)) {
				string = (*emoji)->id();
			}
			recentEmojiPreloadGenerated.push_back({ string, rating });
		}
	}
	const auto &recentEmojiPreloadData = _recentEmojiPreload.empty()
		? recentEmojiPreloadGenerated
		: _recentEmojiPreload;
	const auto noWarningExtensions = QStringList(
		begin(_noWarningExtensions),
		end(_noWarningExtensions)
	).join(' ');
	const auto translateToCode = SerializeLanguage(
		QLocale::Language(_translateToRaw.current()));
	const auto skipTranslationLanguageCodes = ranges::views::all(
		skipLanguages
	) | ranges::views::transform([](LanguageId id) {
		return SerializeLanguage(id.value);
	}) | ranges::to<QStringList>;

	auto size = Serialize::bytearraySize(themesAccentColors)
		+ sizeof(qint32) // _adaptiveForWide
		+ sizeof(qint32) // _moderateModeEnabled
		+ sizeof(qint32) // _songVolume
		+ sizeof(qint32) // _videoVolume
		+ sizeof(qint32) // _askDownloadPath
		+ Serialize::stringSize(_downloadPath.current())
		+ Serialize::bytearraySize(_downloadPathBookmark)
		+ sizeof(qint32) // legacy non-default voice speed
		+ sizeof(qint32) // _soundNotify
		+ sizeof(qint32) // _desktopNotify
		+ sizeof(qint32) // _flashBounceNotify
		+ sizeof(qint32) // _notifyView
		+ sizeof(qint32) // _nativeNotifications
		+ sizeof(qint32) // _notificationsCount
		+ sizeof(qint32) // _notificationsCorner
		+ sizeof(qint32) // _autoLock
		+ Serialize::stringSize(QString()) // legacy call output device id
		+ Serialize::stringSize(QString()) // legacy call input device id
		+ sizeof(qint32) // _callOutputVolume
		+ sizeof(qint32) // _callInputVolume
		+ sizeof(qint32) // _callAudioDuckingEnabled
		+ sizeof(qint32) // _lastSeenWarningSeen
		+ sizeof(qint32); // _soundOverrides count
	for (const auto &[key, value] : _soundOverrides) {
		size += Serialize::stringSize(key) + Serialize::stringSize(value);
	}
	size += sizeof(qint32) // _sendFilesWay
		+ sizeof(qint32) // _sendSubmitWay
		+ sizeof(qint32) // _includeMutedCounter
		+ sizeof(qint32) // _countUnreadMessages
		+ sizeof(qint32) // legacy exe launch warning
		+ sizeof(qint32) // _notifyAboutPinned
		+ sizeof(qint32) // _loopAnimatedStickers
		+ sizeof(qint32) // _largeEmoji
		+ sizeof(qint32) // _replaceEmoji
		+ sizeof(qint32) // _suggestEmoji
		+ sizeof(qint32) // _suggestStickersByEmoji
		+ sizeof(qint32) // _spellcheckerEnabled
		+ sizeof(qint32) // _videoPlaybackSpeed
		+ Serialize::bytearraySize(_videoPipGeometry)
		+ sizeof(qint32) // _dictionariesEnabled count
		+ (_dictionariesEnabled.current().size() * sizeof(quint64))
		+ sizeof(qint32) // _autoDownloadDictionaries
		+ sizeof(qint32) // _mainMenuAccountsShown
		+ sizeof(qint32) // _tabbedSelectorSectionEnabled
		+ sizeof(qint32) // _floatPlayerColumn
		+ sizeof(qint32) // _floatPlayerCorner
		+ sizeof(qint32) // _thirdSectionInfoEnabled
		+ sizeof(qint32) // _dialogsWithChatWidthRatio
		+ sizeof(qint32) // _thirdColumnWidth
		+ sizeof(qint32) // _thirdSectionExtendedBy
		+ sizeof(qint32) // _notifyFromAll
		+ sizeof(qint32) // _nativeWindowFrame
		+ sizeof(qint32) // legacy system dark mode
		+ Serialize::stringSize(_cameraDeviceId.current())
		+ sizeof(qint32) // _ipRevealWarning
		+ sizeof(qint32) // _groupCallPushToTalk
		+ Serialize::bytearraySize(_groupCallPushToTalkShortcut)
		+ sizeof(qint64) // _groupCallPushToTalkDelay
		+ sizeof(qint32) // legacy call audio backend
		+ sizeof(qint32) // legacy disable calls
		+ Serialize::bytearraySize(windowPosition)
		+ sizeof(qint32); // recentEmojiPreloadData count
	for (const auto &[id, rating] : recentEmojiPreloadData) {
		size += Serialize::stringSize(id) + sizeof(quint16);
	}
	size += sizeof(qint32); // _emojiVariants count
	for (const auto &[id, variant] : _emojiVariants) {
		size += Serialize::stringSize(id) + sizeof(quint8);
	}
	size += sizeof(qint32) // legacy disable OpenGL
		+ sizeof(qint32) // legacy noise suppression
		+ sizeof(qint32) // _workMode
		+ Serialize::bytearraySize(proxy)
		+ sizeof(qint32) // _hiddenGroupCallTooltips
		+ sizeof(qint32) // _disableOpenGL
		+ Serialize::bytearraySize(_photoEditorBrush)
		+ sizeof(qint32) // _groupCallNoiseSuppression
		+ sizeof(qint32) // _voicePlaybackSpeed
		+ sizeof(qint32) // _closeBehavior
		+ Serialize::stringSize(_customDeviceModel.current())
		+ sizeof(qint32) // _playerRepeatMode
		+ sizeof(qint32) // _playerOrderMode
		+ sizeof(qint32) // _macWarnBeforeQuit
		+ sizeof(qint32) // _accountsOrder count
		+ (_accountsOrder.size() * sizeof(quint64))
		+ sizeof(qint32) // legacy hardware accelerated video
		+ sizeof(qint32) // _chatQuickAction
		+ sizeof(qint32) // _hardwareAcceleratedVideo
		+ sizeof(qint32) // _suggestAnimatedEmoji
		+ sizeof(qint32) // _cornerReaction
		+ sizeof(qint32) // _translateButtonEnabled
		+ sizeof(qint32) // skipLanguages count
		+ (skipLanguages.size() * sizeof(quint64))
		+ sizeof(qint32) // _rememberedDeleteMessageOnlyForYou
		+ sizeof(qint32) // _translateChatEnabled
		+ sizeof(quint64) // _translateToRaw
		+ sizeof(qint32) // hideChatName
		+ sizeof(qint32) // hideAccountName
		+ sizeof(qint32) // hideTotalUnread
		+ Serialize::bytearraySize(mediaViewPosition)
		+ sizeof(qint32) // _ignoreBatterySaving
		+ sizeof(quint64) // _macRoundIconDigest
		+ sizeof(qint32) // _storiesClickTooltipHidden
		+ sizeof(qint32); // _recentEmojiSkip count
	for (const auto &id : _recentEmojiSkip) {
		size += Serialize::stringSize(id);
	}
	size += sizeof(qint32) // _trayIconMonochrome
		+ sizeof(qint32) // _ttlVoiceClickTooltipHidden
		+ Serialize::stringSize(_playbackDeviceId.current())
		+ Serialize::stringSize(_captureDeviceId.current())
		+ Serialize::stringSize(_callPlaybackDeviceId.current())
		+ Serialize::stringSize(_callCaptureDeviceId.current())
		+ Serialize::bytearraySize(ivPosition)
		+ Serialize::stringSize(noWarningExtensions)
		+ Serialize::stringSize(_customFontFamily)
		+ sizeof(qint32) // _dialogsNoChatWidthRatio
		+ sizeof(qint32) // _systemUnlockEnabled
		+ sizeof(qint32) // _weatherInCelsius
		+ Serialize::bytearraySize(_tonsiteStorageToken)
		+ sizeof(qint32) // _includeMutedCounterFolders
		+ sizeof(qint32) // _chatFiltersHorizontal
		+ sizeof(qint32) // _skipToastsInFocus
		+ sizeof(qint32) // _recordVideoMessages
		+ sizeof(qint32) // _videoQuality
		+ sizeof(qint32) // _ivZoom
		+ sizeof(qint32) // _systemDarkModeEnabled
		+ sizeof(qint32) // _quickDialogAction
		+ sizeof(ushort) // _notificationsVolume
		+ sizeof(qint32) // _notificationsDisplayChecksum
		+ Serialize::bytearraySize(callPanelPosition)
		+ sizeof(qint32) // _cornerReply
		+ sizeof(qint32) // _systemAccentColorEnabled
		+ sizeof(qint32) // _usePlatformTranslation
		+ sizeof(qint32); // _systemTextReplace
	size += sizeof(quint32); // _prefs count
	for (const auto &[key, value] : _prefs) {
		size += Serialize::bytearraySize(key)
			+ Serialize::bytearraySize(value);
	}
	size += sizeof(qint32) // _audioPlaybackSpeed
		+ sizeof(qint32) // _mediaGridZoomStep
		+ sizeof(qint32) // _pullToNextChannel
		+ sizeof(qint32) // _chatFiltersTabsMode
		+ sizeof(qint32) // _secretChatsLinkPreviews
		+ sizeof(qint32)
		+ sizeof(qint32)
		+ ranges::accumulate(
			skipTranslationLanguageCodes,
			0,
			[](int sum, const QString &code) {
				return sum + Serialize::stringSize(code);
			})
		+ Serialize::stringSize(translateToCode)
		+ sizeof(qint32); // _sendSilentByDefault

	auto result = QByteArray();
	result.reserve(size);
	{
		QDataStream stream(&result, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< themesAccentColors
			<< qint32(_adaptiveForWide.current() ? 1 : 0)
			<< qint32(_moderateModeEnabled ? 1 : 0)
			<< qint32(base::SafeRound(_songVolume.current() * 1e6))
			<< qint32(base::SafeRound(_videoVolume.current() * 1e6))
			<< qint32(_askDownloadPath ? 1 : 0)
			<< _downloadPath.current()
			<< _downloadPathBookmark
			<< qint32(1)
			<< qint32(_soundNotify ? 1 : 0)
			<< qint32(_desktopNotify ? 1 : 0)
			<< qint32(_flashBounceNotify ? 1 : 0)
			<< static_cast<qint32>(_notifyView)
			<< qint32(_nativeNotifications ? (*_nativeNotifications ? 1 : 2) : 0)
			<< qint32(_notificationsCount)
			<< static_cast<qint32>(_notificationsCorner)
			<< qint32(_autoLock)
			<< QString() // legacy call output device id
			<< QString() // legacy call input device id
			<< qint32(_callOutputVolume)
			<< qint32(_callInputVolume)
			<< qint32(_callAudioDuckingEnabled ? 1 : 0)
			<< qint32(_lastSeenWarningSeen ? 1 : 0)
			<< qint32(_soundOverrides.size());
		for (const auto &[key, value] : _soundOverrides) {
			stream << key << value;
		}
		stream
			<< qint32(_sendFilesWay.serialize())
			<< qint32(_sendSubmitWay.current())
			<< qint32(_includeMutedCounter ? 1 : 0)
			<< qint32(_countUnreadMessages ? 1 : 0)
			<< qint32(1) // legacy exe launch warning
			<< qint32(_notifyAboutPinned.current() ? 1 : 0)
			<< qint32(_loopAnimatedStickers ? 1 : 0)
			<< qint32(_largeEmoji.current() ? 1 : 0)
			<< qint32(_replaceEmoji.current() ? 1 : 0)
			<< qint32(_suggestEmoji ? 1 : 0)
			<< qint32(_suggestStickersByEmoji ? 1 : 0)
			<< qint32(_spellcheckerEnabled.current() ? 1 : 0)
			<< qint32(SerializePlaybackSpeed(_videoPlaybackSpeed))
			<< _videoPipGeometry
			<< qint32(_dictionariesEnabled.current().size());
		for (const auto i : _dictionariesEnabled.current()) {
			stream << quint64(i);
		}
		stream
			<< qint32(_autoDownloadDictionaries.current() ? 1 : 0)
			<< qint32(_mainMenuAccountsShown.current() ? 1 : 0)
			<< qint32(_tabbedSelectorSectionEnabled ? 1 : 0)
			<< qint32(_floatPlayerColumn)
			<< qint32(_floatPlayerCorner)
			<< qint32(_thirdSectionInfoEnabled ? 1 : 0)
			<< qint32(std::clamp(
				int(base::SafeRound(
					_dialogsWithChatWidthRatio.current() * 1000000)),
				0,
				1000000))
			<< qint32(_thirdColumnWidth.current())
			<< qint32(_thirdSectionExtendedBy)
			<< qint32(_notifyFromAll ? 1 : 0)
			<< qint32(_nativeWindowFrame.current() ? 1 : 0)
			<< qint32(0) // Legacy system dark mode
			<< _cameraDeviceId.current()
			<< qint32(_ipRevealWarning ? 1 : 0)
			<< qint32(_groupCallPushToTalk ? 1 : 0)
			<< _groupCallPushToTalkShortcut
			<< qint64(_groupCallPushToTalkDelay)
			<< qint32(0) // Call audio backend
			<< qint32(0) // Legacy disable calls, now in session settings
			<< windowPosition
			<< qint32(recentEmojiPreloadData.size());
		for (const auto &[id, rating] : recentEmojiPreloadData) {
			stream << id << quint16(rating);
		}
		stream
			<< qint32(_emojiVariants.size());
		for (const auto &[id, variant] : _emojiVariants) {
			stream << id << quint8(variant);
		}
		stream
			<< qint32(0) // Old Disable OpenGL
			<< qint32(0) // Old Noise Suppression
			<< qint32(_workMode.current())
			<< proxy
			<< qint32(_hiddenGroupCallTooltips.value())
			<< qint32(_disableOpenGL ? 1 : 0)
			<< _photoEditorBrush
			<< qint32(_groupCallNoiseSuppression ? 1 : 0)
			<< qint32(SerializePlaybackSpeed(_voicePlaybackSpeed.current()))
			<< qint32(_closeBehavior)
			<< _customDeviceModel.current()
			<< qint32(_playerRepeatMode.current())
			<< qint32(_playerOrderMode.current())
			<< qint32(_macWarnBeforeQuit ? 1 : 0);

		stream
			<< qint32(_accountsOrder.size());
		for (const auto &id : _accountsOrder) {
			stream << quint64(id);
		}

		stream
			<< qint32(0) // old hardwareAcceleratedVideo
			<< qint32(_chatQuickAction)
			<< qint32(_hardwareAcceleratedVideo ? 1 : 0)
			<< qint32(_suggestAnimatedEmoji ? 1 : 0)
			<< qint32(_cornerReaction.current() ? 1 : 0)
			<< qint32(_translateButtonEnabled ? 1 : 0);

		stream
			<< qint32(skipLanguages.size());
		for (const auto &id : skipLanguages) {
			stream << quint64(id.value);
		}

		stream
			<< qint32(_rememberedDeleteMessageOnlyForYou ? 1 : 0)
			<< qint32(_translateChatEnabled.current() ? 1 : 0)
			<< quint64(QLocale::Language(_translateToRaw.current()))
			<< qint32(_windowTitleContent.current().hideChatName ? 1 : 0)
			<< qint32(_windowTitleContent.current().hideAccountName ? 1 : 0)
			<< qint32(_windowTitleContent.current().hideTotalUnread ? 1 : 0)
			<< mediaViewPosition
			<< qint32(_ignoreBatterySaving.current() ? 1 : 0)
			<< quint64(_macRoundIconDigest.value_or(0))
			<< qint32(_storiesClickTooltipHidden.current() ? 1 : 0)
			<< qint32(_recentEmojiSkip.size());
		for (const auto &id : _recentEmojiSkip) {
			stream << id;
		}
		stream
			<< qint32(_trayIconMonochrome.current() ? 1 : 0)
			<< qint32(_ttlVoiceClickTooltipHidden.current() ? 1 : 0)
			<< _playbackDeviceId.current()
			<< _captureDeviceId.current()
			<< _callPlaybackDeviceId.current()
			<< _callCaptureDeviceId.current()
			<< ivPosition
			<< noWarningExtensions
			<< _customFontFamily
			<< qint32(std::clamp(
				int(base::SafeRound(
					_dialogsNoChatWidthRatio.current() * 1000000)),
				0,
				1000000))
			<< qint32(_systemUnlockEnabled ? 1 : 0)
			<< qint32(!_weatherInCelsius ? 0 : *_weatherInCelsius ? 1 : 2)
			<< _tonsiteStorageToken
			<< qint32(_includeMutedCounterFolders ? 1 : 0)
			<< qint32(_chatFiltersHorizontal.current() ? 1 : 0)
			<< qint32(_skipToastsInFocus ? 1 : 0)
			<< qint32(_recordVideoMessages ? 1 : 0)
			<< SerializeVideoQuality(_videoQuality)
			<< qint32(_ivZoom.current())
			<< qint32(_systemDarkModeEnabled.current() ? 1 : 0)
			<< qint32(_quickDialogAction)
			<< _notificationsVolume
			<< _notificationsDisplayChecksum
			<< callPanelPosition
			<< qint32(_cornerReply.current() ? 1 : 0)
			<< qint32(_systemAccentColorEnabled ? 1 : 0)
			<< qint32(_usePlatformTranslation ? 1 : 0)
			<< qint32(_systemTextReplace.current() ? 1 : 0);
		stream << quint32(_prefs.size());
		for (const auto &[key, value] : _prefs) {
			stream << key << value;
		}
		stream << qint32(SerializePlaybackSpeed(_audioPlaybackSpeed.current()));
		stream << qint32(_mediaGridZoomStep);
		stream << qint32(_pullToNextChannel.current() ? 1 : 0);
		stream << qint32(_chatFiltersTabsMode.current());
		stream << qint32(_secretChatsLinkPreviews ? 1 : 0);

		stream << kLanguageCodesFormat;
		stream << qint32(skipTranslationLanguageCodes.size());
		for (const auto &code : skipTranslationLanguageCodes) {
			stream << code;
		}
		stream << translateToCode << qint32(_sendSilentByDefault ? 1 : 0);
	}

	Ensures(result.size() == size);
	return result;
}

void Settings::addFromSerialized(
		const QByteArray &serialized,
		int writerVersion) {
	if (serialized.isEmpty()) {
		return;
	}

	QDataStream stream(serialized);
	stream.setVersion(QDataStream::Qt_5_1);

	QByteArray themesAccentColors;
	qint32 adaptiveForWide = _adaptiveForWide.current() ? 1 : 0;
	qint32 moderateModeEnabled = _moderateModeEnabled ? 1 : 0;
	qint32 songVolume = qint32(base::SafeRound(_songVolume.current() * 1e6));
	qint32 videoVolume = qint32(base::SafeRound(_videoVolume.current() * 1e6));
	qint32 askDownloadPath = _askDownloadPath ? 1 : 0;
	QString downloadPath = _downloadPath.current();
	QByteArray downloadPathBookmark = _downloadPathBookmark;
	qint32 nonDefaultVoicePlaybackSpeed = 1;
	qint32 soundNotify = _soundNotify ? 1 : 0;
	qint32 desktopNotify = _desktopNotify ? 1 : 0;
	qint32 flashBounceNotify = _flashBounceNotify ? 1 : 0;
	qint32 notifyView = static_cast<qint32>(_notifyView);
	qint32 nativeNotifications = _nativeNotifications ? (*_nativeNotifications ? 1 : 2) : 0;
	qint32 notificationsCount = _notificationsCount;
	qint32 notificationsCorner = static_cast<qint32>(_notificationsCorner);
	qint32 notificationsDisplayChecksum = _notificationsDisplayChecksum;
	qint32 autoLock = _autoLock;
	QString playbackDeviceId = _playbackDeviceId.current();
	QString captureDeviceId = _captureDeviceId.current();
	QString cameraDeviceId = _cameraDeviceId.current();
	QString legacyCallPlaybackDeviceId = _callPlaybackDeviceId.current();
	QString legacyCallCaptureDeviceId = _callCaptureDeviceId.current();
	QString callPlaybackDeviceId = _callPlaybackDeviceId.current();
	QString callCaptureDeviceId = _callCaptureDeviceId.current();
	qint32 callOutputVolume = _callOutputVolume;
	qint32 callInputVolume = _callInputVolume;
	qint32 callAudioDuckingEnabled = _callAudioDuckingEnabled ? 1 : 0;
	qint32 lastSeenWarningSeen = _lastSeenWarningSeen ? 1 : 0;
	qint32 soundOverridesCount = 0;
	base::flat_map<QString, QString> soundOverrides;
	qint32 sendFilesWay = _sendFilesWay.serialize();
	qint32 sendSubmitWay = static_cast<qint32>(_sendSubmitWay.current());
	qint32 includeMutedCounter = _includeMutedCounter ? 1 : 0;
	qint32 includeMutedCounterFolders = _includeMutedCounterFolders ? 1 : 0;
	qint32 countUnreadMessages = _countUnreadMessages ? 1 : 0;
	std::optional<QString> noWarningExtensions;
	qint32 legacyExeLaunchWarning = 1;
	qint32 notifyAboutPinned = _notifyAboutPinned.current() ? 1 : 0;
	qint32 loopAnimatedStickers = _loopAnimatedStickers ? 1 : 0;
	qint32 largeEmoji = _largeEmoji.current() ? 1 : 0;
	qint32 replaceEmoji = _replaceEmoji.current() ? 1 : 0;
	qint32 suggestEmoji = _suggestEmoji ? 1 : 0;
	qint32 suggestStickersByEmoji = _suggestStickersByEmoji ? 1 : 0;
	qint32 spellcheckerEnabled = _spellcheckerEnabled.current() ? 1 : 0;
	qint32 videoPlaybackSpeed = SerializePlaybackSpeed(_videoPlaybackSpeed);
	qint32 voicePlaybackSpeed = SerializePlaybackSpeed(
		_voicePlaybackSpeed.current());
	auto audioPlaybackSpeed = std::optional<qint32>();
	QByteArray videoPipGeometry = _videoPipGeometry;
	qint32 dictionariesEnabledCount = 0;
	std::vector<int> dictionariesEnabled;
	qint32 autoDownloadDictionaries = _autoDownloadDictionaries.current() ? 1 : 0;
	qint32 mainMenuAccountsShown = _mainMenuAccountsShown.current() ? 1 : 0;
	qint32 tabbedSelectorSectionEnabled = 1;
	qint32 floatPlayerColumn = static_cast<qint32>(Window::Column::Second);
	qint32 floatPlayerCorner = static_cast<qint32>(RectPart::TopRight);
	qint32 thirdSectionInfoEnabled = 0;
	float64 dialogsWithChatWidthRatio = _dialogsWithChatWidthRatio.current();
	float64 dialogsNoChatWidthRatio = _dialogsNoChatWidthRatio.current();
	qint32 thirdColumnWidth = _thirdColumnWidth.current();
	qint32 thirdSectionExtendedBy = _thirdSectionExtendedBy;
	qint32 notifyFromAll = _notifyFromAll ? 1 : 0;
	qint32 nativeWindowFrame = _nativeWindowFrame.current() ? 1 : 0;
	qint32 systemDarkModeEnabled = _systemDarkModeEnabled.current() ? 1 : 0;
	qint32 ipRevealWarning = _ipRevealWarning ? 1 : 0;
	qint32 groupCallPushToTalk = _groupCallPushToTalk ? 1 : 0;
	QByteArray groupCallPushToTalkShortcut = _groupCallPushToTalkShortcut;
	qint64 groupCallPushToTalkDelay = _groupCallPushToTalkDelay;
	qint32 legacyCallAudioBackend = 0;
	qint32 disableCallsLegacy = 0;
	QByteArray windowPosition;
	std::vector<RecentEmojiPreload> recentEmojiPreload;
	base::flat_map<QString, uint8> emojiVariants;
	qint32 disableOpenGL = _disableOpenGL ? 1 : 0;
	qint32 groupCallNoiseSuppression = _groupCallNoiseSuppression ? 1 : 0;
	qint32 workMode = static_cast<qint32>(_workMode.current());
	QByteArray proxy;
	qint32 hiddenGroupCallTooltips = qint32(_hiddenGroupCallTooltips.value());
	QByteArray photoEditorBrush = _photoEditorBrush;
	qint32 closeBehavior = qint32(_closeBehavior);
	QString customDeviceModel = _customDeviceModel.current();
	qint32 playerRepeatMode = static_cast<qint32>(_playerRepeatMode.current());
	qint32 playerOrderMode = static_cast<qint32>(_playerOrderMode.current());
	qint32 macWarnBeforeQuit = _macWarnBeforeQuit ? 1 : 0;
	qint32 accountsOrderCount = 0;
	std::vector<uint64> accountsOrder;
	qint32 hardwareAcceleratedVideo = _hardwareAcceleratedVideo ? 1 : 0;
	qint32 chatQuickAction = static_cast<qint32>(_chatQuickAction);
	qint32 suggestAnimatedEmoji = _suggestAnimatedEmoji ? 1 : 0;
	qint32 cornerReply = _cornerReply.current() ? 1 : 0;
	qint32 cornerReaction = _cornerReaction.current() ? 1 : 0;
	qint32 pullToNextChannel = _pullToNextChannel.current() ? 1 : 0;
	qint32 chatFiltersTabsMode = qint32(_chatFiltersTabsMode.current());
	auto secretChatsLinkPreviews
		= qint32(_secretChatsLinkPreviews ? 1 : 0);
	qint32 legacySkipTranslationForLanguage = _translateButtonEnabled ? 1 : 0;
	qint32 skipTranslationLanguagesCount = 0;
	std::vector<LanguageId> skipTranslationLanguages;
	qint32 rememberedDeleteMessageOnlyForYou = _rememberedDeleteMessageOnlyForYou ? 1 : 0;
	qint32 translateChatEnabled = _translateChatEnabled.current() ? 1 : 0;
	quint64 translateToRaw = _translateToRaw.current();
	qint32 hideChatName = _windowTitleContent.current().hideChatName ? 1 : 0;
	qint32 hideAccountName = _windowTitleContent.current().hideAccountName ? 1 : 0;
	qint32 hideTotalUnread = _windowTitleContent.current().hideTotalUnread ? 1 : 0;
	QByteArray mediaViewPosition;
	qint32 ignoreBatterySaving = _ignoreBatterySaving.current() ? 1 : 0;
	quint64 macRoundIconDigest = _macRoundIconDigest.value_or(0);
	qint32 storiesClickTooltipHidden = _storiesClickTooltipHidden.current() ? 1 : 0;
	base::flat_set<QString> recentEmojiSkip;
	qint32 trayIconMonochrome = (_trayIconMonochrome.current() ? 1 : 0);
	qint32 ttlVoiceClickTooltipHidden = _ttlVoiceClickTooltipHidden.current() ? 1 : 0;
	QByteArray ivPosition;
	QByteArray callPanelPosition;
	QString customFontFamily = _customFontFamily;
	qint32 systemUnlockEnabled = _systemUnlockEnabled ? 1 : 0;
	qint32 weatherInCelsius = !_weatherInCelsius ? 0 : *_weatherInCelsius ? 1 : 2;
	QByteArray tonsiteStorageToken = _tonsiteStorageToken;
	qint32 ivZoom = _ivZoom.current();
	qint32 skipToastsInFocus = _skipToastsInFocus ? 1 : 0;
	qint32 recordVideoMessages = _recordVideoMessages ? 1 : 0;
	quint32 videoQuality = SerializeVideoQuality(_videoQuality);
	quint32 chatFiltersHorizontal = _chatFiltersHorizontal.current() ? 1 : 0;
	quint32 quickDialogAction = quint32(_quickDialogAction);
	ushort notificationsVolume = _notificationsVolume;
	qint32 systemAccentColorEnabled = _systemAccentColorEnabled
		? 1
		: 0;
	qint32 usePlatformTranslation = _usePlatformTranslation ? 1 : 0;
	qint32 systemTextReplace = _systemTextReplace.current() ? 1 : 0;
	auto sendSilentByDefault = qint32(0);
	qint32 languageCodesFormat = 0;
	QStringList skipTranslationLanguageCodes;
	QString translateToCode;

	stream >> themesAccentColors;
	if (!stream.atEnd()) {
		stream
			>> adaptiveForWide
			>> moderateModeEnabled
			>> songVolume
			>> videoVolume
			>> askDownloadPath
			>> downloadPath
			>> downloadPathBookmark
			>> nonDefaultVoicePlaybackSpeed
			>> soundNotify
			>> desktopNotify
			>> flashBounceNotify
			>> notifyView
			>> nativeNotifications
			>> notificationsCount
			>> notificationsCorner
			>> autoLock
			>> legacyCallPlaybackDeviceId
			>> legacyCallCaptureDeviceId
			>> callOutputVolume
			>> callInputVolume
			>> callAudioDuckingEnabled
			>> lastSeenWarningSeen
			>> soundOverridesCount;
		if (stream.status() == QDataStream::Ok) {
			for (auto i = 0; i != soundOverridesCount; ++i) {
				QString key, value;
				stream >> key >> value;
				if (stream.status() != QDataStream::Ok) {
					break;
				}
				soundOverrides.emplace(key, value);
			}
		}
		stream
			>> sendFilesWay
			>> sendSubmitWay
			>> includeMutedCounter
			>> countUnreadMessages
			>> legacyExeLaunchWarning
			>> notifyAboutPinned
			>> loopAnimatedStickers
			>> largeEmoji
			>> replaceEmoji
			>> suggestEmoji
			>> suggestStickersByEmoji
			>> spellcheckerEnabled
			>> videoPlaybackSpeed
			>> videoPipGeometry
			>> dictionariesEnabledCount;
		if (stream.status() == QDataStream::Ok) {
			for (auto i = 0; i != dictionariesEnabledCount; ++i) {
				qint64 langId;
				stream >> langId;
				if (stream.status() != QDataStream::Ok) {
					break;
				}
				dictionariesEnabled.emplace_back(langId);
			}
		}
		stream
			>> autoDownloadDictionaries
			>> mainMenuAccountsShown;
	}
	if (!stream.atEnd()) {
		auto dialogsWithChatWidthRatioInt = qint32();
		stream
			>> tabbedSelectorSectionEnabled
			>> floatPlayerColumn
			>> floatPlayerCorner
			>> thirdSectionInfoEnabled
			>> dialogsWithChatWidthRatioInt
			>> thirdColumnWidth
			>> thirdSectionExtendedBy
			>> notifyFromAll;
		dialogsWithChatWidthRatio = std::clamp(
			dialogsWithChatWidthRatioInt / 1000000.,
			0.,
			1.);
	}
	if (!stream.atEnd()) {
		stream >> nativeWindowFrame;
	}
	if (!stream.atEnd()) {
		// Read over this one below, if was in the file.
		stream >> systemDarkModeEnabled;
	}
	if (!stream.atEnd()) {
		stream >> cameraDeviceId;
	}
	if (!stream.atEnd()) {
		stream >> ipRevealWarning;
	}
	if (!stream.atEnd()) {
		stream
			>> groupCallPushToTalk
			>> groupCallPushToTalkShortcut
			>> groupCallPushToTalkDelay;
	}
	if (!stream.atEnd()) {
		stream >> legacyCallAudioBackend;
	}
	if (!stream.atEnd()) {
		stream >> disableCallsLegacy;
	}
	if (!stream.atEnd()) {
		stream >> windowPosition;
	}
	if (!stream.atEnd()) {
		auto recentCount = qint32(0);
		stream >> recentCount;
		if (recentCount > 0 && recentCount < 10000) {
			recentEmojiPreload.reserve(recentCount);
			for (auto i = 0; i != recentCount; ++i) {
				auto id = QString();
				auto rating = quint16();
				stream >> id >> rating;
				recentEmojiPreload.push_back({ id, rating });
			}
		}
		auto variantsCount = qint32(0);
		stream >> variantsCount;
		if (variantsCount > 0 && variantsCount < 10000) {
			emojiVariants.reserve(variantsCount);
			for (auto i = 0; i != variantsCount; ++i) {
				auto id = QString();
				auto variant = quint8();
				stream >> id >> variant;
				emojiVariants.emplace(id, variant);
			}
		}
	}
	if (!stream.atEnd()) {
		qint32 disableOpenGLOld;
		stream >> disableOpenGLOld;
	}
	if (!stream.atEnd()) {
		qint32 groupCallNoiseSuppressionOld;
		stream >> groupCallNoiseSuppressionOld;
	}
	if (!stream.atEnd()) {
		stream >> workMode;
	}
	if (!stream.atEnd()) {
		stream >> proxy;
	}
	if (!stream.atEnd()) {
		stream >> hiddenGroupCallTooltips;
	}
	if (!stream.atEnd()) {
		stream >> disableOpenGL;
	}
	if (!stream.atEnd()) {
		stream >> photoEditorBrush;
	}
	if (!stream.atEnd()) {
		stream >> groupCallNoiseSuppression;
	}
	if (!stream.atEnd()) {
		stream >> voicePlaybackSpeed;
	}
	if (!stream.atEnd()) {
		stream >> closeBehavior;
	}
	if (!stream.atEnd()) {
		stream >> customDeviceModel;
	}
	if (!stream.atEnd()) {
		stream
			>> playerRepeatMode
			>> playerOrderMode;
	}
	if (!stream.atEnd()) {
		stream >> macWarnBeforeQuit;
	}
	if (!stream.atEnd()) {
		stream >> accountsOrderCount;
		if (stream.status() == QDataStream::Ok) {
			for (auto i = 0; i != accountsOrderCount; ++i) {
				quint64 sessionUniqueId;
				stream >> sessionUniqueId;
				if (stream.status() != QDataStream::Ok) {
					break;
				}
				accountsOrder.emplace_back(sessionUniqueId);
			}
		}
	}
	if (!stream.atEnd()) {
		qint32 legacyHardwareAcceleratedVideo = 0;
		stream >> legacyHardwareAcceleratedVideo;
	}
	if (!stream.atEnd()) {
		stream >> chatQuickAction;
	}
	if (!stream.atEnd()) {
		stream >> hardwareAcceleratedVideo;
	}
	if (!stream.atEnd()) {
		stream >> suggestAnimatedEmoji;
	}
	if (!stream.atEnd()) {
		stream >> cornerReaction;
	}
	if (!stream.atEnd()) {
		stream >> legacySkipTranslationForLanguage;
	}
	if (!stream.atEnd()) {
		stream >> skipTranslationLanguagesCount;
		if (stream.status() == QDataStream::Ok) {
			for (auto i = 0; i != skipTranslationLanguagesCount; ++i) {
				quint64 language;
				stream >> language;
				if (stream.status() != QDataStream::Ok) {
					break;
				}
				skipTranslationLanguages.push_back({
					QLocale::Language(language)
				});
			}
		}
	}
	if (!stream.atEnd()) {
		stream >> rememberedDeleteMessageOnlyForYou;
	}
	if (!stream.atEnd()) {
		stream
			>> translateChatEnabled
			>> translateToRaw;
	}
	if (!stream.atEnd()) {
		stream
			>> hideChatName
			>> hideAccountName
			>> hideTotalUnread;
	}
	if (!stream.atEnd()) {
		stream >> mediaViewPosition;
	}
	if (!stream.atEnd()) {
		stream >> ignoreBatterySaving;
	}
	if (!stream.atEnd()) {
		stream >> macRoundIconDigest;
	}
	if (!stream.atEnd()) {
		stream >> storiesClickTooltipHidden;
	}
	if (!stream.atEnd()) {
		auto count = qint32();
		stream >> count;
		if (stream.status() == QDataStream::Ok) {
			for (auto i = 0; i != count; ++i) {
				auto id = QString();
				stream >> id;
				if (stream.status() != QDataStream::Ok) {
					break;
				}
				recentEmojiSkip.emplace(id);
			}
		}
	}
	if (!stream.atEnd()) {
		stream >> trayIconMonochrome;
	} else {
		// Let existing clients use the old value.
		trayIconMonochrome = 0;
	}
	if (!stream.atEnd()) {
		stream >> ttlVoiceClickTooltipHidden;
	}
	if (!stream.atEnd()) {
		stream
			>> playbackDeviceId
			>> captureDeviceId;
	}
	if (!stream.atEnd()) {
		stream
			>> callPlaybackDeviceId
			>> callCaptureDeviceId;
	} else {
		const auto &defaultId = Webrtc::kDefaultDeviceId;
		callPlaybackDeviceId = (legacyCallPlaybackDeviceId == defaultId)
			? QString()
			: legacyCallPlaybackDeviceId;
		callCaptureDeviceId = (legacyCallCaptureDeviceId == defaultId)
			? QString()
			: legacyCallCaptureDeviceId;
	}
	if (!stream.atEnd()) {
		stream >> ivPosition;
	}
	if (!stream.atEnd()) {
		noWarningExtensions = QString();
		stream >> *noWarningExtensions;
	}
	if (!stream.atEnd()) {
		stream >> customFontFamily;
	}
	if (!stream.atEnd()) {
		auto dialogsNoChatWidthRatioInt = qint32();
		stream
			>> dialogsNoChatWidthRatioInt;
		dialogsNoChatWidthRatio = std::clamp(
			dialogsNoChatWidthRatioInt / 1000000.,
			0.,
			1.);
	}
	if (!stream.atEnd()) {
		stream >> systemUnlockEnabled;
	}
	if (!stream.atEnd()) {
		stream >> weatherInCelsius;
	}
	if (!stream.atEnd()) {
		stream >> tonsiteStorageToken;
	}
	if (!stream.atEnd()) {
		stream >> includeMutedCounterFolders;
	}
	if (!stream.atEnd()) {
		stream >> chatFiltersHorizontal;
	}
	if (!stream.atEnd()) {
		stream >> skipToastsInFocus;
	}
	if (!stream.atEnd()) {
		stream >> recordVideoMessages;
	}
	if (!stream.atEnd()) {
		stream >> videoQuality;
	}
	if (!stream.atEnd()) {
		stream >> ivZoom;
	}
	if (!stream.atEnd()) {
		stream >> systemDarkModeEnabled;
	}
	if (!stream.atEnd()) {
		stream >> quickDialogAction;
	}
	if (!stream.atEnd()) {
		stream >> notificationsVolume;
	}
	if (!stream.atEnd()) {
		stream >> notificationsDisplayChecksum;
	}
	if (!stream.atEnd()) {
		stream >> callPanelPosition;
	}
	if (!stream.atEnd()) {
		stream >> cornerReply;
	}
	if (!stream.atEnd()) {
		stream >> systemAccentColorEnabled;
	}
	if (!stream.atEnd()) {
		stream >> usePlatformTranslation;
	}
	if (!stream.atEnd()) {
		stream >> systemTextReplace;
	}
	if (!stream.atEnd()) {
		auto prefsCount = quint32();
		stream >> prefsCount;
		auto prefs = base::flat_map<QByteArray, QByteArray>();
		for (auto i = quint32(); i != prefsCount; ++i) {
			auto key = QByteArray();
			auto value = QByteArray();
			stream >> key >> value;
			if (stream.status() != QDataStream::Ok) {
				break;
			}
			prefs.emplace(std::move(key), std::move(value));
		}
		if (stream.status() == QDataStream::Ok) {
			_prefs = std::move(prefs);
		}
	}
	if (!stream.atEnd()) {
		auto speed = qint32();
		stream >> speed;
		if (stream.status() == QDataStream::Ok) {
			audioPlaybackSpeed = speed;
		}
	}
	if (!stream.atEnd()) {
		auto step = qint32();
		stream >> step;
		if (stream.status() == QDataStream::Ok) {
			_mediaGridZoomStep = step;
		}
	}
	if (!stream.atEnd()) {
		stream >> pullToNextChannel;
	}
	if (!stream.atEnd()) {
		stream >> chatFiltersTabsMode;
	}
	if (!stream.atEnd()) {
		stream >> secretChatsLinkPreviews;
	}
	if (!stream.atEnd()) {
		auto tail = stream.device()->readAll();
		auto tailStream = QDataStream(&tail, QIODevice::ReadOnly);
		tailStream.setVersion(QDataStream::Qt_5_1);
		auto format = qint32();
		tailStream >> format;
		if (tailStream.status() == QDataStream::Ok
			&& format == kLanguageCodesFormat) {
			auto count = qint32();
			tailStream >> count;
			if (tailStream.status() == QDataStream::Ok
				&& count >= 0
				&& count < 10000) {
				for (auto i = 0; i != count; ++i) {
					auto code = QString();
					tailStream >> code;
					if (tailStream.status() != QDataStream::Ok) {
						break;
					}
					skipTranslationLanguageCodes.push_back(code);
				}
			}
			if (tailStream.status() == QDataStream::Ok
				&& skipTranslationLanguageCodes.size() == count) {
				tailStream >> translateToCode;
				if (tailStream.status() == QDataStream::Ok) {
					languageCodesFormat = format;
				}
			}
		}
		if (languageCodesFormat == kLanguageCodesFormat
			&& !tailStream.atEnd()) {
			tailStream >> sendSilentByDefault;
		}
	}
	if (stream.status() != QDataStream::Ok) {
		LOG(("App Error: "
			"Bad data for Core::Settings::constructFromSerialized()"));
		return;
	} else if (!_themesAccentColors.setFromSerialized(themesAccentColors)) {
		return;
	} else if (!_proxy.setFromSerialized(proxy)) {
		return;
	}
	_adaptiveForWide = (adaptiveForWide == 1);
	_moderateModeEnabled = (moderateModeEnabled == 1);
	_songVolume = std::clamp(songVolume / 1e6, 0., 1.);
	_videoVolume = std::clamp(videoVolume / 1e6, 0., 1.);
	_askDownloadPath = (askDownloadPath == 1);
	_downloadPath = downloadPath;
	_downloadPathBookmark = downloadPathBookmark;
	_soundNotify = (soundNotify == 1);
	_desktopNotify = (desktopNotify == 1);
	_flashBounceNotify = (flashBounceNotify == 1);
	const auto uncheckedNotifyView = static_cast<NotifyView>(notifyView);
	switch (uncheckedNotifyView) {
	case NotifyView::ShowNothing:
	case NotifyView::ShowName:
	case NotifyView::ShowPreview: _notifyView = uncheckedNotifyView; break;
	}
	switch (nativeNotifications) {
	case 0: _nativeNotifications = std::nullopt; break;
	case 1: _nativeNotifications = true; break;
	case 2: _nativeNotifications = false; break;
	default: break;
	}
	_notificationsCount = (notificationsCount > 0) ? notificationsCount : 3;
	const auto uncheckedNotificationsCorner = static_cast<ScreenCorner>(notificationsCorner);
	switch (uncheckedNotificationsCorner) {
	case ScreenCorner::TopLeft:
	case ScreenCorner::TopRight:
	case ScreenCorner::BottomRight:
	case ScreenCorner::BottomLeft: _notificationsCorner = uncheckedNotificationsCorner; break;
	}
	_notificationsDisplayChecksum = notificationsDisplayChecksum;
	_systemAccentColorEnabled = (systemAccentColorEnabled == 1);
	_usePlatformTranslation = (usePlatformTranslation == 1);
	_includeMutedCounter = (includeMutedCounter == 1);
	_includeMutedCounterFolders = (includeMutedCounterFolders == 1);
	_countUnreadMessages = (countUnreadMessages == 1);
	_notifyAboutPinned = (notifyAboutPinned == 1);
	_autoLock = autoLock;
	_playbackDeviceId = playbackDeviceId;
	_captureDeviceId = captureDeviceId;
	const auto kOldDefault = u"default"_q;
	_cameraDeviceId = cameraDeviceId;
	_callPlaybackDeviceId = callPlaybackDeviceId;
	_callCaptureDeviceId = callCaptureDeviceId;
	_callOutputVolume = callOutputVolume;
	_callInputVolume = callInputVolume;
	_callAudioDuckingEnabled = (callAudioDuckingEnabled == 1);
	_lastSeenWarningSeen = (lastSeenWarningSeen == 1);
	_soundOverrides = std::move(soundOverrides);
	_sendFilesWay = Ui::SendFilesWay::FromSerialized(sendFilesWay).value_or(_sendFilesWay);
	auto uncheckedSendSubmitWay = static_cast<Ui::InputSubmitSettings>(sendSubmitWay);
	switch (uncheckedSendSubmitWay) {
	case Ui::InputSubmitSettings::Enter:
	case Ui::InputSubmitSettings::CtrlEnter: _sendSubmitWay = uncheckedSendSubmitWay; break;
	}
	if (noWarningExtensions) {
		const auto list = noWarningExtensions->mid(0, 10240)
			.split(' ', Qt::SkipEmptyParts)
			.mid(0, 1024);
		_noWarningExtensions = base::flat_set<QString>(list.begin(), list.end());
	}
	_ipRevealWarning = (ipRevealWarning == 1);
	_notifyAboutPinned = (notifyAboutPinned == 1);
	_loopAnimatedStickers = (loopAnimatedStickers == 1);
	_largeEmoji = (largeEmoji == 1);
	_replaceEmoji = (replaceEmoji == 1);
	_systemTextReplace = (systemTextReplace == 1);
	_suggestEmoji = (suggestEmoji == 1);
	_suggestStickersByEmoji = (suggestStickersByEmoji == 1);
	_spellcheckerEnabled = (spellcheckerEnabled == 1);
	_videoPlaybackSpeed = DeserializePlaybackSpeed(videoPlaybackSpeed);
	{
		auto speed = DeserializePlaybackSpeed(voicePlaybackSpeed);
		if (nonDefaultVoicePlaybackSpeed != 1) {
			speed.enabled = false;
		}
		_voicePlaybackSpeed = speed;
		_audioPlaybackSpeed = audioPlaybackSpeed
			? DeserializePlaybackSpeed(*audioPlaybackSpeed)
			: speed;
	}
	_videoPipGeometry = (videoPipGeometry);
	{
		auto list = std::move(dictionariesEnabled);
		const auto local = Spellchecker::LocalIdScheme();
		auto scheme = Spellchecker::LangIdSchemeForAppVersion(writerVersion);
		if (const auto stored = readPrefGeneric(
				Spellchecker::kDictionariesIdSchemePref)) {
			auto ok = false;
			const auto parsed = stored->toInt(&ok);
			if (ok && (parsed == 5 || parsed == 6)) {
				scheme = parsed;
			}
		}
		if (scheme != local) {
			auto converted = std::vector<int>();
			for (const auto id : list) {
				const auto value = Spellchecker::ConvertLangId(
					id,
					scheme,
					local);
				if (!value || ranges::contains(converted, value)) {
					continue;
				}
				converted.push_back(value);
			}
			list = std::move(converted);
		}
		writePref<int>(Spellchecker::kDictionariesIdSchemePref, local);
		_dictionariesEnabled = std::move(list);
	}
	_autoDownloadDictionaries = (autoDownloadDictionaries == 1);
	_mainMenuAccountsShown = (mainMenuAccountsShown == 1);
	_tabbedSelectorSectionEnabled = (tabbedSelectorSectionEnabled == 1);
	auto uncheckedColumn = static_cast<Window::Column>(floatPlayerColumn);
	switch (uncheckedColumn) {
	case Window::Column::First:
	case Window::Column::Second:
	case Window::Column::Third: _floatPlayerColumn = uncheckedColumn; break;
	}
	auto uncheckedCorner = static_cast<RectPart>(floatPlayerCorner);
	switch (uncheckedCorner) {
	case RectPart::TopLeft:
	case RectPart::TopRight:
	case RectPart::BottomLeft:
	case RectPart::BottomRight: _floatPlayerCorner = uncheckedCorner; break;
	}
	_thirdSectionInfoEnabled = thirdSectionInfoEnabled;
	_dialogsWithChatWidthRatio = dialogsWithChatWidthRatio;
	_dialogsNoChatWidthRatio = (dialogsWithChatWidthRatio > 0)
		? dialogsWithChatWidthRatio
		: dialogsNoChatWidthRatio;
	_thirdColumnWidth = thirdColumnWidth;
	_thirdSectionExtendedBy = thirdSectionExtendedBy;
	if (_thirdSectionInfoEnabled) {
		_tabbedSelectorSectionEnabled = false;
	}
	_notifyFromAll = (notifyFromAll == 1);
	_nativeWindowFrame = (nativeWindowFrame == 1);
	_systemDarkModeEnabled = (systemDarkModeEnabled == 1);
	_groupCallPushToTalk = (groupCallPushToTalk == 1);
	_groupCallPushToTalkShortcut = groupCallPushToTalkShortcut;
	_groupCallPushToTalkDelay = groupCallPushToTalkDelay;
	_disableCallsLegacy = (disableCallsLegacy == 1);
	if (!windowPosition.isEmpty()) {
		_windowPosition = Deserialize(windowPosition);
	}
	_recentEmojiPreload = std::move(recentEmojiPreload);
	_emojiVariants = std::move(emojiVariants);
	_disableOpenGL = (disableOpenGL == 1);
	Ui::GL::ForceDisable(_disableOpenGL);
	_groupCallNoiseSuppression = (groupCallNoiseSuppression == 1);
	const auto uncheckedWorkMode = static_cast<WorkMode>(workMode);
	switch (uncheckedWorkMode) {
	case WorkMode::WindowAndTray:
	case WorkMode::TrayOnly:
	case WorkMode::WindowOnly: _workMode = uncheckedWorkMode; break;
	}
	_hiddenGroupCallTooltips = [&] {
		using Tooltip = Calls::Group::StickedTooltip;
		return Tooltip(0)
			| ((hiddenGroupCallTooltips & int(Tooltip::Camera))
				? Tooltip::Camera
				: Tooltip(0))
			| ((hiddenGroupCallTooltips & int(Tooltip::Microphone))
				? Tooltip::Microphone
				: Tooltip(0));
	}();
	_photoEditorBrush = photoEditorBrush;
	const auto uncheckedCloseBehavior = static_cast<CloseBehavior>(closeBehavior);
	switch (uncheckedCloseBehavior) {
	case CloseBehavior::CloseToTaskbar:
	case CloseBehavior::RunInBackground:
	case CloseBehavior::Quit: _closeBehavior = uncheckedCloseBehavior; break;
	}
	_customDeviceModel = customDeviceModel;
	_accountsOrder = accountsOrder;
	const auto uncheckedPlayerRepeatMode = static_cast<Media::RepeatMode>(playerRepeatMode);
	switch (uncheckedPlayerRepeatMode) {
	case Media::RepeatMode::None:
	case Media::RepeatMode::One:
	case Media::RepeatMode::All: _playerRepeatMode = uncheckedPlayerRepeatMode; break;
	}
	const auto uncheckedPlayerOrderMode = static_cast<Media::OrderMode>(playerOrderMode);
	switch (uncheckedPlayerOrderMode) {
	case Media::OrderMode::Default:
	case Media::OrderMode::Reverse:
	case Media::OrderMode::Shuffle: _playerOrderMode = uncheckedPlayerOrderMode; break;
	}
	_macWarnBeforeQuit = (macWarnBeforeQuit == 1);
	_hardwareAcceleratedVideo = (hardwareAcceleratedVideo == 1);
	{
		using Quick = HistoryView::DoubleClickQuickAction;
		const auto uncheckedChatQuickAction = static_cast<Quick>(
			chatQuickAction);
		switch (uncheckedChatQuickAction) {
		case Quick::None:
		case Quick::Reply:
		case Quick::React: _chatQuickAction = uncheckedChatQuickAction; break;
		}
	}
	_suggestAnimatedEmoji = (suggestAnimatedEmoji == 1);
	_cornerReply = (cornerReply == 1);
	_plainMode = readPref<bool>(kPlainModePref);
	_cornerReaction = (cornerReaction == 1);
	_pullToNextChannel = (pullToNextChannel == 1);
	_secretChatsLinkPreviews = (secretChatsLinkPreviews == 1);
	_secretMapPreviews = readPref<bool>(kSecretMapPreviews);
	{
		using Mode = Ui::ChatsFiltersTabsMode;
		const auto uncheckedChatFiltersTabsMode = static_cast<Mode>(
			chatFiltersTabsMode);
		switch (uncheckedChatFiltersTabsMode) {
		case Mode::Default:
		case Mode::TextOnly:
		case Mode::TextAndIcons:
		case Mode::IconsOnly:
			_chatFiltersTabsMode = uncheckedChatFiltersTabsMode;
			break;
		}
	}
	{ // Parse the legacy translation setting.
		if (legacySkipTranslationForLanguage == 0) {
			_translateButtonEnabled = false;
		} else if (legacySkipTranslationForLanguage == 1) {
			_translateButtonEnabled = true;
		} else {
			_translateButtonEnabled = (legacySkipTranslationForLanguage > 0);
			skipTranslationLanguages.push_back({
				QLocale::Language(std::abs(legacySkipTranslationForLanguage))
			});
		}
	}
	if (languageCodesFormat == kLanguageCodesFormat) {
		_skipTranslationLanguages = DeserializeLanguages(
			skipTranslationLanguageCodes);
	} else {
		_skipTranslationLanguages = MigrateTranslationLanguages(
			std::move(skipTranslationLanguages),
			Spellchecker::LangIdSchemeForAppVersion(writerVersion));
	}
	_rememberedDeleteMessageOnlyForYou = (rememberedDeleteMessageOnlyForYou == 1);
	_translateChatEnabled = (translateChatEnabled == 1);
	auto decodedTranslateTo = 0;
	if (languageCodesFormat == kLanguageCodesFormat) {
		if (!translateToCode.isEmpty()) {
			const auto language = QLocale::codeToLanguage(translateToCode);
			if (language <= QLocale::C) {
				LOG(("Translate Settings: Skipping unknown language code: %1"
					).arg(translateToCode));
			} else {
				decodedTranslateTo = int(language);
			}
		}
	} else {
		decodedTranslateTo = Spellchecker::RecoverLangIdFromSerialized(
			translateToRaw,
			Spellchecker::LangIdSchemeForAppVersion(writerVersion));
		if (translateToRaw && !decodedTranslateTo) {
			LOG(("Translate Settings: Dropped unknown target language: %1"
				).arg(translateToRaw));
		}
	}
	// Older pickers offered Gusii and Teso rows that translated to gu and te.
	if (decodedTranslateTo == int(QLocale::Gusii)) {
		decodedTranslateTo = int(QLocale::Gujarati);
	} else if (decodedTranslateTo == int(QLocale::Teso)) {
		decodedTranslateTo = int(QLocale::Telugu);
	}
	_translateToRaw = decodedTranslateTo;
	_windowTitleContent = WindowTitleContent{
		.hideChatName = (hideChatName == 1),
		.hideAccountName = (hideAccountName == 1),
		.hideTotalUnread = (hideTotalUnread == 1),
	};
	if (!mediaViewPosition.isEmpty()) {
		_mediaViewPosition = Deserialize(mediaViewPosition);
		if (!_mediaViewPosition.w && !_mediaViewPosition.maximized) {
			_mediaViewPosition = { .maximized = 2 };
		}
	}
	_ignoreBatterySaving = (ignoreBatterySaving == 1);
	_macRoundIconDigest = macRoundIconDigest ? macRoundIconDigest : std::optional<uint64>();
	_storiesClickTooltipHidden = (storiesClickTooltipHidden == 1);
	_recentEmojiSkip = std::move(recentEmojiSkip);
	_trayIconMonochrome = (trayIconMonochrome == 1);
	_ttlVoiceClickTooltipHidden = (ttlVoiceClickTooltipHidden == 1);
	if (!ivPosition.isEmpty()) {
		_ivPosition = Deserialize(ivPosition);
	}
	if (!callPanelPosition.isEmpty()) {
		_callPanelPosition = Deserialize(callPanelPosition);
	}
	_customFontFamily = customFontFamily;
	_systemUnlockEnabled = (systemUnlockEnabled == 1);
	_weatherInCelsius = !weatherInCelsius
		? std::optional<bool>()
		: (weatherInCelsius == 1);
	_tonsiteStorageToken = tonsiteStorageToken;
	_ivZoom = ivZoom;
	_skipToastsInFocus = (skipToastsInFocus == 1);
	_recordVideoMessages = (recordVideoMessages == 1);
	_videoQuality = DeserializeVideoQuality(videoQuality);
	_chatFiltersHorizontal = (chatFiltersHorizontal == 1);
	_quickDialogAction = Dialogs::Ui::QuickDialogAction(quickDialogAction);
	_notificationsVolume = notificationsVolume;
	_sendSilentByDefault = (sendSilentByDefault == 1);
}

void Settings::setSecretMapPreviews(bool enabled) {
	writePref<bool>(kSecretMapPreviews, enabled);
	_secretMapPreviews = enabled;
}

void Settings::clearPref(std::string_view key) {
	const auto i = _prefs.find(QByteArray(key.data(), key.size()));
	if (i == end(_prefs)) {
		return;
	}
	_prefs.erase(i);
	_saveDelayed.fire({});
}

void Settings::writePrefGeneric(
		std::string_view key,
		const QByteArray &value) {
	const auto raw = QByteArray(key.data(), key.size());
	if (const auto i = _prefs.find(raw); i != end(_prefs)) {
		if (i->second == value) {
			return;
		}
		i->second = value;
	} else {
		_prefs.emplace(raw, value);
	}
	_saveDelayed.fire({});
}

std::optional<QByteArray> Settings::readPrefGeneric(std::string_view key) {
	const auto i = _prefs.find(QByteArray(key.data(), key.size()));
	return (i != end(_prefs)) ? i->second : std::optional<QByteArray>();
}

template <>
std::optional<bool> Settings::readPrefImpl<bool>(std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		return !data->isEmpty();
	}
	return {};
}

template <>
void Settings::writePrefImpl<bool>(std::string_view key, bool value) {
	writePrefGeneric(key, value ? "\x1"_q : QByteArray());
}

template <>
std::optional<int> Settings::readPrefImpl<int>(std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		auto ok = false;
		if (const auto result = data->toInt(&ok); ok) {
			return result;
		}
	}
	return {};
}

template <>
void Settings::writePrefImpl<int>(std::string_view key, int value) {
	writePrefGeneric(key, QByteArray::number(value));
}

template <>
std::optional<quint64> Settings::readPrefImpl<quint64>(std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		auto ok = false;
		if (const auto result = data->toULongLong(&ok); ok) {
			return result;
		}
	}
	return {};
}

template <>
void Settings::writePrefImpl<quint64>(std::string_view key, quint64 value) {
	writePrefGeneric(key, QByteArray::number(value));
}

template <>
std::optional<QByteArray> Settings::readPrefImpl<QByteArray>(
		std::string_view key) {
	return readPrefGeneric(key);
}

template <>
void Settings::writePrefImpl<QByteArray>(
		std::string_view key,
		QByteArray value) {
	writePrefGeneric(key, value);
}

void Settings::setPlainMode(bool value) {
	if (_plainMode.current() == value) {
		return;
	}
	_plainMode = value;
	writePref<bool>(kPlainModePref, value);
}

QString Settings::getSoundPath(const QString &key) const {
	auto it = _soundOverrides.find(key);
	if (it != _soundOverrides.end()) {
		return it->second;
	}
	return u":/sounds/"_q + key + u".mp3"_q;
}

void Settings::setTabbedSelectorSectionEnabled(bool enabled) {
	_tabbedSelectorSectionEnabled = enabled;
	if (enabled) {
		_thirdSectionInfoEnabled = false;
	}
}

void Settings::setThirdSectionInfoEnabled(bool enabled) {
	_thirdSectionInfoEnabled = enabled;
	if (enabled) {
		_tabbedSelectorSectionEnabled = false;
	}
}

void Settings::updateDialogsWidthRatio(float64 ratio) {
	if (_dialogsWithChatWidthRatio.current() != ratio) {
		_dialogsWithChatWidthRatio = ratio;
		_dialogsNoChatWidthRatio = ratio;
	}
}

void Settings::setThirdColumnWidth(int width) {
	_thirdColumnWidth = width;
}

QString Settings::deviceModel() const {
	const auto custom = customDeviceModel();
	return custom.isEmpty() ? Platform::DeviceModelPretty() : custom;
}

rpl::producer<QString> Settings::deviceModelChanges() const {
	return customDeviceModelChanges() | rpl::map([=] {
		return deviceModel();
	});
}

WindowColumns Settings::windowColumns() const {
	return {
		.dialogsWithChatWidthRatio = _dialogsWithChatWidthRatio.current(),
		.dialogsNoChatWidthRatio = _dialogsNoChatWidthRatio.current(),
		.thirdColumnWidth = _thirdColumnWidth.current(),
		.thirdSectionExtendedBy = _thirdSectionExtendedBy,
		.tabbedSelectorSectionEnabled = _tabbedSelectorSectionEnabled,
		.thirdSectionInfoEnabled = _thirdSectionInfoEnabled,
	};
}

void Settings::setWindowColumns(const WindowColumns &columns) {
	_dialogsWithChatWidthRatio = columns.dialogsWithChatWidthRatio;
	_dialogsNoChatWidthRatio = columns.dialogsNoChatWidthRatio;
	_thirdColumnWidth = columns.thirdColumnWidth;
	_thirdSectionExtendedBy = columns.thirdSectionExtendedBy;
	_tabbedSelectorSectionEnabled = columns.tabbedSelectorSectionEnabled;
	_thirdSectionInfoEnabled = columns.thirdSectionInfoEnabled;
}

const std::vector<RecentEmoji> &Settings::recentEmoji() const {
	if (!_recentEmojiResolved) {
		_recentEmojiResolved = true;
		resolveRecentEmoji();
	}
	return _recentEmoji;
}

void Settings::resolveRecentEmoji() const {
	const auto haveAlready = [&](RecentEmojiId id) {
		return ranges::contains(
			_recentEmoji,
			id,
			[](const RecentEmoji &data) { return data.id; });
	};
	auto testCount = 0;
	auto nonTestCount = 0;
	if (!_recentEmojiPreload.empty()) {
		_recentEmoji.reserve(_recentEmojiPreload.size());
		for (const auto &[id, rating] : base::take(_recentEmojiPreload)) {
			auto length = int();
			const auto emoji = Ui::Emoji::Find(id, &length);
			if (emoji && length == id.size()) {
				if (!haveAlready({ emoji })) {
					_recentEmoji.push_back({ { emoji }, rating });
				}
			} else if (const auto document = ParseRecentEmojiDocument(id)) {
				if (!haveAlready({ *document })) {
					_recentEmoji.push_back({ { *document }, rating });
					if (document->test) {
						++testCount;
					} else {
						++nonTestCount;
					}
				}
			}
		}
		_recentEmojiPreload.clear();
	}
	const auto specialCount = std::max(testCount, nonTestCount);
	for (const auto emoji : Ui::Emoji::GetDefaultRecent()) {
		if (_recentEmoji.size() >= specialCount + kRecentEmojiLimit) {
			break;
		} else if (_recentEmojiSkip.contains(emoji->id())) {
			continue;
		} else if (!haveAlready({ emoji })) {
			_recentEmoji.push_back({ { emoji }, 1 });
		}
	}
}

void Settings::incrementRecentEmoji(RecentEmojiId id) {
	resolveRecentEmoji();

	if (const auto emoji = std::get_if<EmojiPtr>(&id.data)) {
		_recentEmojiSkip.remove((*emoji)->id());
	}
	auto i = _recentEmoji.begin(), e = _recentEmoji.end();
	for (; i != e; ++i) {
		if (i->id == id) {
			++i->rating;
			if (i->rating > 0x8000) {
				for (auto j = _recentEmoji.begin(); j != e; ++j) {
					if (j->rating > 1) {
						j->rating /= 2;
					} else {
						j->rating = 1;
					}
				}
			}
			for (; i != _recentEmoji.begin(); --i) {
				if ((i - 1)->rating > i->rating) {
					break;
				}
				std::swap(*i, *(i - 1));
			}
			break;
		}
	}
	if (i == e) {
		_recentEmoji.push_back({ id, 1 });
		for (i = _recentEmoji.end() - 1; i != _recentEmoji.begin(); --i) {
			if ((i - 1)->rating > i->rating) {
				break;
			}
			std::swap(*i, *(i - 1));
		}
		auto testCount = 0;
		auto nonTestCount = 0;
		for (const auto &emoji : _recentEmoji) {
			const auto id = &emoji.id.data;
			if (const auto document = std::get_if<RecentEmojiDocument>(id)) {
				if (document->test) {
					++testCount;
				} else {
					++nonTestCount;
				}
			}
		}
		const auto specialCount = std::max(testCount, nonTestCount);
		while (_recentEmoji.size() >= specialCount + kRecentEmojiLimit) {
			_recentEmoji.pop_back();
		}
	}
	_recentEmojiUpdated.fire({});
	_saveDelayed.fire({});
}

void Settings::hideRecentEmoji(RecentEmojiId id) {
	resolveRecentEmoji();

	_recentEmoji.erase(
		ranges::remove(_recentEmoji, id, &RecentEmoji::id),
		end(_recentEmoji));
	if (const auto emoji = std::get_if<EmojiPtr>(&id.data)) {
		for (const auto always : Ui::Emoji::GetDefaultRecent()) {
			if (always == *emoji) {
				_recentEmojiSkip.emplace(always->id());
				break;
			}
		}
	}
	_recentEmojiUpdated.fire({});
	_saveDelayed.fire({});
}

void Settings::resetRecentEmoji() {
	resolveRecentEmoji();

	_recentEmoji.clear();
	_recentEmojiSkip.clear();
	_recentEmojiPreload.clear();
	_recentEmojiResolved = false;

	_recentEmojiUpdated.fire({});
	_saveDelayed.fire({});
}

void Settings::setLegacyRecentEmojiPreload(
		QVector<QPair<QString, ushort>> data) {
	if (!_recentEmojiPreload.empty() || data.isEmpty()) {
		return;
	}
	_recentEmojiPreload.reserve(data.size());
	for (const auto &[id, rating] : data) {
		_recentEmojiPreload.push_back({ id, rating });
	}
}

EmojiPtr Settings::lookupEmojiVariant(EmojiPtr emoji) const {
	if (emoji->hasVariants()) {
		const auto i = _emojiVariants.find(emoji->nonColoredId());
		if (i != end(_emojiVariants)) {
			return emoji->variant(i->second);
		}
		const auto j = _emojiVariants.find(QString());
		if (j != end(_emojiVariants)) {
			return emoji->variant(j->second);
		}
	}
	return emoji;
}

bool Settings::hasChosenEmojiVariant(EmojiPtr emoji) const {
	return _emojiVariants.contains(QString())
		|| _emojiVariants.contains(emoji->nonColoredId());
}

void Settings::saveEmojiVariant(EmojiPtr emoji) {
	Expects(emoji->hasVariants());

	_emojiVariants[emoji->nonColoredId()] = emoji->variantIndex(emoji);
	_saveDelayed.fire({});
}

void Settings::saveAllEmojiVariants(EmojiPtr emoji) {
	Expects(emoji->hasVariants());

	_emojiVariants.clear();
	_emojiVariants[QString()] = emoji->variantIndex(emoji);
	_saveDelayed.fire({});
}

void Settings::setLegacyEmojiVariants(QMap<QString, int> data) {
	if (!_emojiVariants.empty() || data.isEmpty()) {
		return;
	}
	_emojiVariants.reserve(data.size());
	for (auto i = data.begin(), e = data.end(); i != e; ++i) {
		_emojiVariants.emplace(i.key(), i.value());
	}
}

void Settings::resetOnLastLogout() {
	_adaptiveForWide = true;
	_plainMode = false;
	_moderateModeEnabled = false;

	_songVolume = kDefaultVolume;
	_videoVolume = kDefaultVolume;

	_askDownloadPath = false;
	_downloadPath = QString();
	_downloadPathBookmark = QByteArray();

	_soundNotify = true;
	_desktopNotify = true;
	_flashBounceNotify = true;
	_notifyView = NotifyView::ShowPreview;
	//_nativeNotifications = std::nullopt;
	//_skipToastsInFocus = false;
	//_notificationsCount = 3;
	//_notificationsCorner = ScreenCorner::BottomRight;
	_includeMutedCounter = true;
	_includeMutedCounterFolders = true;
	_countUnreadMessages = true;
	_notifyAboutPinned = true;
	//_autoLock = 3600;

	//_playbackDeviceId = QString();
	//_captureDeviceId = QString();
	//_cameraDeviceId = QString();
	//_callPlaybackDeviceId = QString();
	//_callCaptureDeviceId = QString();
	//_callOutputVolume = 100;
	//_callInputVolume = 100;
	//_callAudioDuckingEnabled = true;

	_disableCallsLegacy = false;

	_groupCallPushToTalk = false;
	_groupCallPushToTalkShortcut = QByteArray();
	_groupCallPushToTalkDelay = 20;

	_groupCallNoiseSuppression = false;

	//_themesAccentColors = Window::Theme::AccentColors();

	_lastSeenWarningSeen = false;
	_sendFilesWay = Ui::SendFilesWay();
	//_sendSubmitWay = Ui::InputSubmitSettings::Enter;
	_sendSilentByDefault = false;
	_soundOverrides = {};

	_noWarningExtensions.clear();
	_ipRevealWarning = true;
	_loopAnimatedStickers = true;
	_largeEmoji = true;
	_replaceEmoji = true;
	_systemTextReplace = true;
	_suggestEmoji = true;
	_suggestStickersByEmoji = true;
	_suggestAnimatedEmoji = true;
	_spellcheckerEnabled = true;
	_videoPlaybackSpeed = PlaybackSpeed();
	_voicePlaybackSpeed = PlaybackSpeed();
	_audioPlaybackSpeed = PlaybackSpeed();
	//_videoPipGeometry = QByteArray();
	_dictionariesEnabled = std::vector<int>();
	_autoDownloadDictionaries = true;
	_mainMenuAccountsShown = true;
	_tabbedSelectorSectionEnabled = false; // per-window
	_floatPlayerColumn = Window::Column::Second; // per-window
	_floatPlayerCorner = RectPart::TopRight; // per-window
	_thirdSectionInfoEnabled = true; // per-window
	_thirdSectionExtendedBy = -1; // per-window
	_dialogsWithChatWidthRatio = DefaultDialogsWidthRatio(); // per-window
	_dialogsNoChatWidthRatio = DefaultDialogsWidthRatio(); // per-window
	_thirdColumnWidth = kDefaultThirdColumnWidth; // p-w
	_notifyFromAll = true;
	_hiddenGroupCallTooltips = 0;
	_storiesClickTooltipHidden = false;
	_ttlVoiceClickTooltipHidden = false;
	const auto srDisabled = readPref<bool>(kScreenReaderModeDisabledKey);
	const auto translateChosen = readPref<bool>(kTranslateButtonChosenKey);
	_prefs.clear();
	if (srDisabled) {
		writePref<bool>(kScreenReaderModeDisabledKey, true);
	}
	if (translateChosen) {
		writePref<bool>(kTranslateButtonChosenKey, true);
	}
	_ivZoom = 0;
	_recordVideoMessages = false;
	_videoQuality = {};
	_chatFiltersHorizontal = false;
	_chatFiltersTabsMode = Ui::ChatsFiltersTabsMode::Default;
	_pullToNextChannel = true;
	_secretChatsLinkPreviews = true;
	_secretMapPreviews = false;
	_quickDialogAction = Dialogs::Ui::QuickDialogAction::Disabled;
	_notificationsVolume = 100;

	_recentEmojiPreload.clear();
	_recentEmoji.clear();
	_emojiVariants.clear();

	_accountsOrder.clear();
}

bool Settings::ThirdColumnByDefault() {
	return Platform::IsMacStoreBuild();
}

float64 Settings::DefaultDialogsWidthRatio() {
	return ThirdColumnByDefault()
		? kDefaultBigDialogsWidthRatio
		: kDefaultDialogsWidthRatio;
}

qint32 Settings::SerializePlaybackSpeed(PlaybackSpeed speed) {
	using namespace Media;

	const auto value = int(base::SafeRound(
		std::clamp(speed.value, kSpeedMin, kSpeedMax) * 100));
	return speed.enabled ? value : -value;
}

auto Settings::DeserializePlaybackSpeed(qint32 speed) -> PlaybackSpeed {
	using namespace Media;

	auto enabled = true;
	const auto validate = [&](float64 result) {
		return PlaybackSpeed{
			.value = (result == 1.) ? kSpedUpDefault : result,
			.enabled = enabled && (result != 1.),
		};
	};
	if (speed >= 0 && speed < 10) {
		// The old values in settings.
		return validate((std::clamp(speed, 0, 6) + 2) / 4.);
	} else if (speed < 0) {
		speed = -speed;
		enabled = false;
	}
	return validate(std::clamp(speed / 100., kSpeedMin, kSpeedMax));
}

bool Settings::nativeNotifications() const {
	return _nativeNotifications.value_or(
		Platform::Notifications::ByDefault());
}

void Settings::setNativeNotifications(bool value) {
	_nativeNotifications = (value == Platform::Notifications::ByDefault())
		? std::nullopt
		: std::make_optional(value);
}

bool Settings::skipToastsInFocus() const {
	return _skipToastsInFocus;
}

void Settings::setSkipToastsInFocus(bool value) {
	_skipToastsInFocus = value;
}

void Settings::setTranslateButtonEnabled(bool value) {
	_translateButtonEnabled = value;
}

bool Settings::translateButtonEnabled() const {
	return _translateButtonEnabled;
}

void Settings::setUsePlatformTranslation(bool value) {
	_usePlatformTranslation = value;
}

bool Settings::usePlatformTranslation() const {
	return _usePlatformTranslation;
}

void Settings::setTranslateChatEnabled(bool value) {
	_translateChatEnabled = value;
}

bool Settings::translateChatEnabled() const {
	return _translateChatEnabled.current();
}

rpl::producer<bool> Settings::translateChatEnabledValue() const {
	return _translateChatEnabled.value();
}

[[nodiscard]] const std::vector<LanguageId> &DefaultSkipLanguages() {
	using namespace Platform;

	static auto Result = [&] {
		auto list = std::vector<LanguageId>();
		list.push_back({ LanguageId::FromName(Lang::Id()) });
		const auto systemId = LanguageId::FromName(SystemLanguage());
		if (list.back() != systemId) {
			list.push_back(systemId);
		}

		Ensures(!list.empty());
		return list;
	}();
	return Result;
}

[[nodiscard]] std::vector<LanguageId> NonEmptySkipList(
		std::vector<LanguageId> list) {
	return list.empty() ? DefaultSkipLanguages() : list;
}

[[nodiscard]] LanguageId EffectiveTranslateTo(int raw) {
	if (raw) {
		return { QLocale::Language(raw) };
	}
	const auto result = DefaultSkipLanguages().front();
	return Ui::HasTranslationTargetCode(result)
		? result
		: LanguageId{ QLocale::English };
}

void Settings::setTranslateTo(LanguageId id) {
	_translateToRaw = int(id.value);
}

LanguageId Settings::translateTo() const {
	return EffectiveTranslateTo(_translateToRaw.current());
}

rpl::producer<LanguageId> Settings::translateToValue() const {
	return _translateToRaw.value(
	) | rpl::map(EffectiveTranslateTo) | rpl::distinct_until_changed();
}

void Settings::setSkipTranslationLanguages(
		std::vector<LanguageId> languages) {
	_skipTranslationLanguages = std::move(languages);
}

auto Settings::skipTranslationLanguages() const -> std::vector<LanguageId> {
	return NonEmptySkipList(_skipTranslationLanguages.current());
}

auto Settings::skipTranslationLanguagesValue() const
-> rpl::producer<std::vector<LanguageId>> {
	return _skipTranslationLanguages.value() | rpl::map(NonEmptySkipList);
}

void Settings::setRememberedDeleteMessageOnlyForYou(bool value) {
	_rememberedDeleteMessageOnlyForYou = value;
}

bool Settings::rememberedDeleteMessageOnlyForYou() const {
	return _rememberedDeleteMessageOnlyForYou;
}

int Settings::ivZoom() const {
	return ResolveIvZoom(_ivZoom.current());
}

rpl::producer<int> Settings::ivZoomValue() const {
	return _ivZoom.value() | rpl::map(ResolveIvZoom);
}

void Settings::setIvZoom(int value) {
	const auto resolved = ResolveIvZoom(value);
	if (!value || resolved == ResolveIvZoom(0)) {
		_ivZoom = 0;
		return;
	}
	_ivZoom = resolved;
}

bool Settings::normalizeIvZoom() {
	const auto value = _ivZoom.current();
	if (!value) {
		return false;
	}
	const auto resolved = ResolveIvZoom(value);
	if (resolved == ResolveIvZoom(0)) {
		_ivZoom = 0;
		return true;
	} else if (resolved != value) {
		_ivZoom = resolved;
		return true;
	}
	return false;
}

Media::VideoQuality Settings::videoQuality() const {
	return _videoQuality;
}

void Settings::setVideoQuality(Media::VideoQuality value) {
	_videoQuality = value;
}

bool Settings::chatFiltersHorizontal() const {
	return _chatFiltersHorizontal.current();
}

rpl::producer<bool> Settings::chatFiltersHorizontalChanges() const {
	return _chatFiltersHorizontal.changes();
}

void Settings::setChatFiltersHorizontal(bool value) {
	_chatFiltersHorizontal = value;
}

Ui::ChatsFiltersTabsMode Settings::chatFiltersTabsMode() const {
	return _chatFiltersTabsMode.current();
}

auto Settings::chatFiltersTabsModeValue() const
-> rpl::producer<Ui::ChatsFiltersTabsMode> {
	return _chatFiltersTabsMode.value();
}

void Settings::setChatFiltersTabsMode(Ui::ChatsFiltersTabsMode value) {
	_chatFiltersTabsMode = value;
}

Dialogs::Ui::QuickDialogAction Settings::quickDialogAction() const {
	return _quickDialogAction;
}

void Settings::setQuickDialogAction(Dialogs::Ui::QuickDialogAction action) {
	_quickDialogAction = action;
}

} // namespace Core
