/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "core/deep_links/deep_links_preview.h"
#include "data/data_msg_id.h"
#include "ui/text/text_entity.h"
#include "ui/basic_click_handlers.h"

constexpr auto kPeerLinkPeerIdProperty = 0x01;
constexpr auto kPhotoLinkMediaProperty = 0x02;
constexpr auto kDocumentLinkMediaProperty = 0x03;
constexpr auto kSendReactionEmojiProperty = 0x04;
constexpr auto kReactionsCountEmojiProperty = 0x05;
constexpr auto kDocumentFilenameTooltipProperty = 0x06;
constexpr auto kPhoneNumberLinkProperty = 0x07;
constexpr auto kTodoListItemIdProperty = 0x08;
constexpr auto kPollOptionProperty = 0x09;
constexpr auto kFastShareProperty = 0x0a;

namespace Ui {
class Show;
} // namespace Ui

namespace InlineBots {
struct WebViewContext;
} // namespace InlineBots

namespace Main {
class Session;
} // namespace Main

namespace tr {
template <typename ...Tags>
struct phrase;
} // namespace tr

namespace HistoryView {
class ElementDelegate;
} // namespace HistoryView

namespace Window {
class SessionController;
} // namespace Window

[[nodiscard]] bool UrlRequiresConfirmation(
	not_null<Main::Session*> session,
	const QUrl &url);

// Our links open without a confirmation, so a web login token someone else
// put into such a link would log the user in to the sender's account.
[[nodiscard]] QString UrlWithoutWebAuthTokens(const QString &url);

class PeerData;
struct ClickHandlerContext {
	FullMsgId itemId;
	FullMsgId exactItemId;
	// Is filled from sections.
	Fn<HistoryView::ElementDelegate*()> elementDelegate;
	base::weak_ptr<Window::SessionController> sessionWindow;
	std::shared_ptr<InlineBots::WebViewContext> botWebviewContext;
	std::shared_ptr<Ui::Show> show;
	bool mayShowConfirmation = false;
	bool skipBotAutoLogin = false;
	bool keepWebAuthTokens = false; // Only for urls accepted by the server.
	bool botStartAutoSubmit = false;
	bool ignoreIv = false;
	bool forceExternalUrlConfirmation = false;
	bool dark = false;
	// Is filled from peer info.
	PeerData *peer = nullptr;
	Core::DeepLinks::PreviewHandlers preview;
};
Q_DECLARE_METATYPE(ClickHandlerContext);

class PhoneClickHandler;

class HiddenUrlClickHandler : public UrlClickHandler {
public:
	HiddenUrlClickHandler(QString url) : UrlClickHandler(url, false) {
	}
	QString copyToClipboardText() const override;
	QString copyToClipboardContextItemText() const override;
	QString dragText() const override;

	static void Open(QString url, QVariant context = {});
	static void OpenTranslated(tr::phrase<> phrase, QVariant context = {});
	static void OpenTranslatedWithIv(
		not_null<Main::Session*> session,
		tr::phrase<> phrase,
		QVariant context = {});
	void onClick(ClickContext context) const override {
		const auto button = context.button;
		if (button == Qt::LeftButton || button == Qt::MiddleButton) {
			const auto original = originalUrl();
			Open(
				UrlClickHandler::ExternalUrlFromInternalUrl(original).isEmpty()
					? url()
					: original,
				context.other);
		}
	}

	TextEntity getTextEntity() const override;

};

class UserData;
class BotGameUrlClickHandler : public UrlClickHandler {
public:
	BotGameUrlClickHandler(UserData *bot, QString url)
	: UrlClickHandler(url, false)
	, _bot(bot) {
	}
	void onClick(ClickContext context) const override;

private:
	UserData *_bot;

};

class MentionClickHandler : public TextClickHandler {
public:
	MentionClickHandler(const QString &tag) : _tag(tag) {
	}

	void onClick(ClickContext context) const override;

	QString dragText() const override {
		return _tag;
	}

	QString copyToClipboardContextItemText() const override;

	TextEntity getTextEntity() const override;

protected:
	QString url() const override {
		return _tag;
	}

private:
	QString _tag;

};

class MentionNameClickHandler : public ClickHandler {
public:
	MentionNameClickHandler(
		not_null<Main::Session*> session,
		QString text,
		UserId userId,
		uint64 accessHash)
	: _session(session)
	, _text(text)
	, _userId(userId)
	, _accessHash(accessHash) {
	}

	void onClick(ClickContext context) const override;

	TextEntity getTextEntity() const override;

	QString tooltip() const override;

private:
	const not_null<Main::Session*> _session;
	QString _text;
	UserId _userId;
	uint64 _accessHash;

};

class HashtagClickHandler : public TextClickHandler {
public:
	HashtagClickHandler(const QString &tag) : _tag(tag) {
	}

	void onClick(ClickContext context) const override;

	QString dragText() const override {
		return _tag;
	}

	QString copyToClipboardContextItemText() const override;

	TextEntity getTextEntity() const override;

protected:
	QString url() const override {
		return _tag;
	}

private:
	QString _tag;

};

class CashtagClickHandler : public TextClickHandler {
public:
	CashtagClickHandler(const QString &tag) : _tag(tag) {
	}

	void onClick(ClickContext context) const override;

	QString dragText() const override {
		return _tag;
	}

	QString copyToClipboardContextItemText() const override;

	TextEntity getTextEntity() const override;

protected:
	QString url() const override {
		return _tag;
	}

private:
	QString _tag;

};

class BotCommandClickHandler : public TextClickHandler {
public:
	BotCommandClickHandler(const QString &cmd) : _cmd(cmd) {
	}

	void onClick(ClickContext context) const override;

	QString dragText() const override {
		return _cmd;
	}

	TextEntity getTextEntity() const override;

protected:
	QString url() const override {
		return _cmd;
	}

private:
	QString _cmd;

};

class MonospaceClickHandler : public TextClickHandler {
public:
	MonospaceClickHandler(const QString &text, EntityType type);

	void onClick(ClickContext context) const override;

	TextEntity getTextEntity() const override;

protected:
	QString url() const override;

private:
	const QString _text;
	const TextEntity _entity;

};

class FormattedDateClickHandler : public ClickHandler {
public:
	FormattedDateClickHandler(TimeId date, FormattedDateFlags flags);

	void onClick(ClickContext context) const override;
	TextEntity getTextEntity() const override;
	QString tooltip() const override;

private:
	TimeId _date = 0;
	QString _entityData;

};

class TonAddressClickHandler : public ClickHandler {
public:
	explicit TonAddressClickHandler(QString address);

	void onClick(ClickContext context) const override;
	QString copyToClipboardText() const override;
	QString copyToClipboardContextItemText() const override;
	TextEntity getTextEntity() const override;

private:
	QString _address;

};
