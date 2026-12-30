/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/click_handler_types.h"

#include "api/api_feed_events.h"
#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/qthelp_regex.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "chat_helpers/bot_command.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "core/local_url_handlers.h"
#include "data/data_game.h"
#include "data/data_session.h"
#include "data/data_types.h"
#include "data/data_user.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_schedule_box.h"
#include "history/view/history_view_scheduled_section.h"
#include "history/view/history_view_visit_actions.h"
#include "history/history.h"
#include "history/history_item.h"
#include "inline_bots/bot_attach_web_view.h"
#include "iv/iv_instance.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "menu/menu_send.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/popup_menu.h"
#include "wallet/wallet_address.h"
#include "wallet/wallet_panel.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"
#include "window/window_session_controller_link_info.h"

#include "styles/style_calls.h" // groupCallBoxLabel
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QTimeZone>

namespace {

constexpr auto kReminderSetToastDuration = 4 * crl::time(1000);

[[nodiscard]] QString TranslatedUrl(tr::phrase<> phrase) {
	const auto url = phrase(tr::now);
	const auto parsed = QUrl(url, QUrl::StrictMode);
	const auto scheme = parsed.scheme();
	return (parsed.isValid()
		&& !parsed.host().isEmpty()
		&& (scheme == u"http"_q || scheme == u"https"_q))
		? url
		: Lang::GetOriginalValue(phrase.base);
}

// QUrl keeps punycode for hosts outside its IDN whitelist.
[[nodiscard]] QString DisplayUrlWithUnicodeHost(const QUrl &url) {
	const auto result = url.toDisplayString();
	const auto shown = url.host();
	const auto ace = url.host(QUrl::FullyEncoded).toLatin1();
	const auto host = QUrl::fromAce(ace, QUrl::IgnoreIDNWhitelist);
	if (host == shown || QUrl::toAce(host) != ace) {
		return result;
	}
	const auto authority = result.indexOf(u"://"_q);
	const auto from = (authority < 0)
		? -1
		: url.userName().isEmpty()
		? (authority + 3)
		: (result.indexOf('@', authority + 3) + 1);
	return (from > 0 && result.mid(from, shown.size()) == shown)
		? QString(result).replace(from, shown.size(), host)
		: result;
}

[[nodiscard]] bool IsVisibleCodePoint(uint ch) {
	return QChar::isPrint(ch) && !QChar::isMark(ch) && !QChar::isSpace(ch);
}

[[nodiscard]] TextWithEntities HighlightSuspicious(
		const QString &url,
		const std::vector<UrlClickHandler::SuspiciousRange> &suspicious) {
	auto result = TextWithEntities();
	auto from = 0;
	for (const auto &range : suspicious) {
		result.append(url.mid(from, range.from - from));
		result.append(tr::bold(Ui::Text::Colorized(
			url.mid(range.from, range.length),
			1)));
		from = range.from + range.length;
	}
	result.append(url.mid(from));
	return result;
}

[[nodiscard]] TextWithEntities BoldDomainInUrl(const QString &url) {
	auto result = TextWithEntities{ .text = url };

	if (const auto parsedUrl = QUrl(url); parsedUrl.isValid()) {
		if (const auto host = parsedUrl.host(); !host.isEmpty()) {
			if (const auto hostPos = url.indexOf(host); hostPos != -1) {
				auto boldEntity = EntityInText(
					EntityType::Bold,
					hostPos,
					host.length());

				if (host.startsWith("www.")) {
					boldEntity = EntityInText(
						EntityType::Bold,
						hostPos + 4,
						host.length() - 4);
				}

				result.entities.push_back(boldEntity);
			}
		}
	}
	return result;
}

[[nodiscard]] std::vector<QString> DefaultWhitelistedDomains() {
	return {
		u"telegram.dog"_q,
		u"telegram.me"_q,
		u"telegram.org"_q,
		u"t.me"_q,
		u"telegra.ph"_q,
		u"te.legra.ph"_q,
		u"graph.org"_q,
		u"telesco.pe"_q,
		u"fragment.com"_q,
	};
}

[[nodiscard]] std::vector<QString> WhitelistedDomains(
		const Main::AppConfig &config) {
	return config.get<std::vector<QString>>(
		u"whitelisted_domains"_q,
		DefaultWhitelistedDomains());
}

[[nodiscard]] std::vector<QString> WhitelistedDomains(
		const ClickHandlerContext &my) {
	const auto &domain = Core::App().domain();
	const auto window = my.sessionWindow.get();
	const auto account = window
		? &window->session().account()
		: my.peer
		? &my.peer->session().account()
		: domain.started()
		? &domain.active()
		: nullptr;
	return account
		? WhitelistedDomains(account->appConfig())
		: DefaultWhitelistedDomains();
}

[[nodiscard]] bool HostInDomains(
		const QString &host,
		const std::vector<QString> &domains) {
	return ranges::any_of(domains, [&](const QString &domain) {
		return !domain.isEmpty()
			&& host.endsWith(domain, Qt::CaseInsensitive)
			&& (host.size() == domain.size()
				|| host[host.size() - domain.size() - 1] == '.');
	});
}

[[nodiscard]] bool HostInAnyWhitelist(const QString &host) {
	using Entry = Main::Domain::AccountWithIndex;
	return HostInDomains(host, DefaultWhitelistedDomains())
		|| ranges::any_of(Core::App().domain().accounts(), [&](
				const Entry &entry) {
			return HostInDomains(
				host,
				WhitelistedDomains(entry.account->appConfig()));
		});
}

[[nodiscard]] bool IsTelegramShortLinkHost(const QUrl &url) {
	using namespace qthelp;

	return regex_match(
		"(^|\\.)(telegram\\.(me|dog)|t\\.me)$",
		url.host(),
		RegExOption::CaseInsensitive).valid();
}

[[nodiscard]] bool HiddenUrlRequiresConfirmation(
		const QUrl &url,
		const ClickHandlerContext &my) {
	const auto scheme = url.scheme().toLower();
	return (scheme != u"https"_q && scheme != u"http"_q)
		|| !HostInDomains(url.host(), WhitelistedDomains(my))
		|| IsTelegramShortLinkHost(url);
}

[[nodiscard]] bool IsWebAuthTokenPart(QStringView part) {
	// Only the parameter name counts, a value may mention it freely.
	// The name is compared with its percent-encoding undone, however deep.
	auto name = part.left(part.indexOf('=')).toString();
	for (auto i = 0; i != 4; ++i) {
		const auto once = QUrl::fromPercentEncoding(name.toUtf8());
		if (once == name) {
			break;
		}
		name = once;
	}
	// WHY: URLSearchParams drops a leading "?", so "#??tgWebAuthToken="
	// still hands the token to the web client.
	while (name.startsWith('?')) {
		name.remove(0, 1);
	}
	// Any tgWebAuth* parameter only describes the foreign login.
	return name.startsWith(u"tgWebAuth"_q, Qt::CaseInsensitive)
		|| !name.compare(u"autologin_token"_q, Qt::CaseInsensitive);
}

// Removes the token parameters from "a=b&c=d", splitting only on "&" the
// way URLSearchParams does, so that a "?" stays inside the value it is in.
[[nodiscard]] std::optional<QString> WithoutWebAuthTokenParams(
		QStringView encoded) {
	auto result = QString();
	auto removed = false;
	auto first = true;
	for (const auto part : encoded.split('&')) {
		if (IsWebAuthTokenPart(part)) {
			removed = true;
			continue;
		} else if (!first) {
			result.append('&');
		}
		first = false;
		result.append(part);
	}
	return removed ? std::make_optional(result) : std::nullopt;
}

// A fragment may hold a route before its parameters, as in "#/k/?a=b",
// or hold the parameters right away, as in "#a=b", so both are cleaned.
[[nodiscard]] std::optional<QString> WithoutWebAuthTokenFragmentParams(
		const QString &encoded) {
	const auto question = encoded.indexOf('?');
	if (question < 0) {
		return WithoutWebAuthTokenParams(encoded);
	}
	const auto routePart = QStringView(encoded).left(question);
	const auto paramsPart = QStringView(encoded).mid(question + 1);
	const auto route = WithoutWebAuthTokenParams(routePart);
	const auto params = WithoutWebAuthTokenParams(paramsPart);
	if (!route && !params) {
		return std::nullopt;
	}
	auto result = route.value_or(routePart.toString());
	const auto rest = params.value_or(paramsPart.toString());
	if (!rest.isEmpty()) {
		result.append('?').append(rest);
	}
	return result;
}

[[nodiscard]] bool RequiresConfirmationAfterIvFallback(const QUrl &url) {
	const auto host = url.host().toLower();
	return (host == u"telegra.ph"_q)
		|| (host == u"te.legra.ph"_q)
		|| (host == u"graph.org"_q);
}

// Possible context owners: media viewer, profile, history widget.

void SearchByHashtag(ClickContext context, const QString &tag) {
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto delegate = my.elementDelegate
		? my.elementDelegate()
		: nullptr) {
		delegate->elementSearchInList(tag, my.itemId);
		return;
	}
	const auto controller = my.sessionWindow.get();
	if (!controller) {
		return;
	}
	if (controller->openedFolder().current()
		&& !controller->windowId().folder()) {
		controller->closeFolder();
	}

	controller->widget()->ui_hideSettingsAndLayer(anim::type::normal);
	Core::App().hideMediaView();

	auto &data = controller->session().data();
	const auto inPeer = my.peer
		? my.peer
		: my.itemId
		? data.peer(my.itemId.peer).get()
		: nullptr;
	controller->content()->searchMessages(
		tag + ' ',
		(inPeer && !inPeer->isUser())
			? data.history(inPeer).get()
			: Dialogs::Key());
}

void ExportToCalendar(TimeId date, const QString &messageText) {
	const auto start = QDateTime::fromSecsSinceEpoch(date, QTimeZone::UTC);
	const auto end = QDateTime::fromSecsSinceEpoch(
		date + 3600,
		QTimeZone::UTC);
	const auto now = QDateTime::currentDateTimeUtc();
	const auto format = u"yyyyMMdd'T'HHmmss'Z'"_q;
	const auto locale = QLocale();
	const auto raw = locale.toString(
		base::unixtime::parse(date),
		QLocale::LongFormat);
	auto summary = raw;
	summary.replace('\\', u"\\\\"_q);
	summary.replace(';', u"\\;"_q);
	summary.replace(',', u"\\,"_q);
	summary.replace('\n', u"\\n"_q);
	auto description = messageText;
	description.replace('\\', u"\\\\"_q);
	description.replace(';', u"\\;"_q);
	description.replace(',', u"\\,"_q);
	description.replace('\n', u"\\n"_q);
	const auto uid = base::RandomValue<uint64>();
	const auto content = u"BEGIN:VCALENDAR\r\n"
		"VERSION:2.0\r\n"
		"PRODID:-//Telegram Desktop//EN\r\n"
		"BEGIN:VEVENT\r\n"
		"DTSTART:%1\r\n"
		"DTEND:%2\r\n"
		"DTSTAMP:%3\r\n"
		"UID:telegram-%4-%7@telegram.org\r\n"
		"SUMMARY:%5\r\n"
		"DESCRIPTION:%6\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n"_q
			.arg(start.toString(format))
			.arg(end.toString(format))
			.arg(now.toString(format))
			.arg(date)
			.arg(summary)
			.arg(description)
			.arg(uid, 0, 16);
	const auto dir = cWorkingDir() + u"tdata/temp"_q;
	QDir().mkpath(dir);
	const auto path = u"%1/event_%2.ics"_q
		.arg(dir)
		.arg(date);
	auto file = QFile(path);
	if (file.open(QIODevice::WriteOnly)) {
		file.write(content.toUtf8());
		file.close();
		File::Launch(path);
	}
}

void DoneSetReminder(std::shared_ptr<ChatHelpers::Show> show) {
	if (!show->valid()) {
		return;
	}
	const auto text = tr::lng_reminder_scheduled_in(
		tr::now,
		lt_link,
		tr::link(tr::bold(tr::lng_saved_messages(tr::now))),
		tr::marked);
	const auto session = &show->session();
	const auto filter = [=](
			const ClickHandlerPtr &,
			Qt::MouseButton) {
		if (const auto controller = show->resolveWindow()) {
			controller->showSection(
				std::make_shared<HistoryView::ScheduledMemento>(
					session->data().history(session->user())));
		}
		return false;
	};
	show->showToast({
		.text = text,
		.filter = filter,
		.iconLottie = u"toast/saved_messages"_q,
		.iconPadding = st::selfForwardsTaggerIconPadding,
		.st = &st::selfForwardsTaggerToast,
		.attach = RectPart::Top,
		.duration = kReminderSetToastDuration,
	});
};

} // namespace

bool UrlRequiresConfirmation(
		not_null<Main::Session*> session,
		const QUrl &url) {
	return !HostInDomains(
		url.host(),
		WhitelistedDomains(session->appConfig()));
}

QString UrlWithoutWebAuthTokens(const QString &url) {
	auto parsed = QUrl(url);
	const auto scheme = parsed.scheme().toLower();
	if (!parsed.isValid()
		|| (scheme != u"https"_q && scheme != u"http"_q)) {
		return url;
	}
	auto host = parsed.host();
	while (host.endsWith('.')) {
		host.chop(1);
	}
	// Stripping a foreign token is always safe, so check the widest list.
	if (!host.isEmpty() && !HostInAnyWhitelist(host)) {
		return url;
	}
	const auto query = WithoutWebAuthTokenParams(
		parsed.query(QUrl::FullyEncoded));
	const auto fragment = WithoutWebAuthTokenFragmentParams(
		parsed.fragment(QUrl::FullyEncoded));
	if (!query && !fragment) {
		return url;
	}
	if (query) {
		parsed.setQuery(
			query->isEmpty() ? QString() : *query);
	}
	if (fragment) {
		parsed.setFragment(
			fragment->isEmpty() ? QString() : *fragment);
	}
	return QString::fromUtf8(parsed.toEncoded());
}

QString HiddenUrlClickHandler::copyToClipboardText() const {
	const auto original = originalUrl();
	const auto originalExternal = UrlClickHandler::ExternalUrlFromInternalUrl(
		original);
	if (!originalExternal.isEmpty()) {
		return originalExternal;
	}
	const auto value = url();
	const auto external = UrlClickHandler::ExternalUrlFromInternalUrl(value);
	return external.isEmpty() ? value : external;
}

QString HiddenUrlClickHandler::copyToClipboardContextItemText() const {
	const auto original = originalUrl();
	const auto originalExternal = UrlClickHandler::ExternalUrlFromInternalUrl(
		original);
	const auto value = originalExternal.isEmpty() ? url() : original;
	const auto external = originalExternal.isEmpty()
		? UrlClickHandler::ExternalUrlFromInternalUrl(value)
		: originalExternal;
	return value.isEmpty()
		? QString()
		: !value.startsWith(u"internal:"_q)
		? UrlClickHandler::copyToClipboardContextItemText()
		: !external.isEmpty()
		? UrlClickHandler::copyToClipboardContextItemText()
		: QString();
}

QString HiddenUrlClickHandler::dragText() const {
	const auto result = HiddenUrlClickHandler::copyToClipboardText();
	return result.startsWith(u"internal:"_q) ? QString() : result;
}

void HiddenUrlClickHandler::OpenTranslated(
		tr::phrase<> phrase,
		QVariant context) {
	Open(TranslatedUrl(phrase), std::move(context));
}

void HiddenUrlClickHandler::OpenTranslatedWithIv(
		not_null<Main::Session*> session,
		tr::phrase<> phrase,
		QVariant context) {
	const auto url = TranslatedUrl(phrase);
	const auto parsed = QUrl(url);
	auto my = context.value<ClickHandlerContext>();
	my.forceExternalUrlConfirmation = my.forceExternalUrlConfirmation
		|| (!base::IsCtrlPressed()
			&& (UrlRequiresConfirmation(session, parsed)
				|| IsTelegramShortLinkHost(parsed)
				|| RequiresConfirmationAfterIvFallback(parsed)));
	Core::App().iv().openWithIvPreferred(
		session,
		url,
		QVariant::fromValue(my));
}

void HiddenUrlClickHandler::Open(QString url, QVariant context) {
	if (const auto external = UrlClickHandler::ExternalUrlFromInternalUrl(url);
			!external.isEmpty()) {
		url = external;
	}
	url = Core::TryConvertUrlToLocal(url);
	if (Core::InternalPassportOrOAuthLink(url)) {
		return;
	}

	if (url.startsWith(u"tg://"_q, Qt::CaseInsensitive)
		|| url.startsWith(u"internal:"_q, Qt::CaseInsensitive)) {
		UrlClickHandler::Open(url, QVariant::fromValue([&] {
			auto result = context.value<ClickHandlerContext>();
			result.mayShowConfirmation = !base::IsCtrlPressed();
			return result;
		}()));
	} else {
		auto my = context.value<ClickHandlerContext>();
		const auto isEmail = UrlClickHandler::IsEmail(url);
		const auto external = QUrl(url);
		const auto parsedUrl = external.scheme().isEmpty()
			? QUrl::fromUserInput(url)
			: external;
		if (!isEmail
			&& (!external.isValid()
				|| !parsedUrl.isValid()
				|| parsedUrl.isLocalFile()
				|| !File::IsUrlSchemeAllowed(parsedUrl.scheme()))) {
			if (my.show) {
				my.show->showToast(tr::lng_open_link_unsupported(tr::now));
			} else {
				File::ShowUnsupportedUrl();
			}
			return;
		}
		if (!isEmail) {
			url = QString::fromUtf8(parsedUrl.toEncoded());
		}
		auto openContext = context;
		const auto forceConfirmation = my.forceExternalUrlConfirmation
			&& my.ignoreIv;
		const auto skipConfirmation = base::IsCtrlPressed();
		if (forceConfirmation) {
			my.forceExternalUrlConfirmation = false;
			openContext = QVariant::fromValue(my);
		}
		const auto confirmAfterIvFallback
			= RequiresConfirmationAfterIvFallback(parsedUrl)
			&& !my.ignoreIv
			&& !skipConfirmation;
		const auto canTryIv = my.sessionWindow.get()
			&& !peerIsSecretChat(my.itemId.peer);
		if (confirmAfterIvFallback && canTryIv) {
			my.forceExternalUrlConfirmation = true;
			openContext = QVariant::fromValue(my);
		}
		const auto open = [=] {
			UrlClickHandler::Open(url, openContext);
		};
		if (forceConfirmation
			|| (confirmAfterIvFallback && !canTryIv)
			|| (HiddenUrlRequiresConfirmation(parsedUrl, my)
				&& !skipConfirmation)) {
			if (!my.show) {
				Core::App().hideMediaView();
			}
			const auto displayed = parsedUrl.isValid()
				? DisplayUrlWithUnicodeHost(parsedUrl)
				: url;
			const auto suspicious = SuspiciousRanges(displayed);
			const auto visible = ranges::all_of(suspicious, [&](
					const SuspiciousRange &range) {
				return ranges::all_of(
					displayed.mid(range.from, range.length).toUcs4(),
					IsVisibleCodePoint);
			});
			const auto displayUrl = visible
				? displayed
				: parsedUrl.isValid()
				? QString::fromUtf8(parsedUrl.toEncoded())
				: ShowEncoded(displayed);
			const auto marked = visible && !suspicious.empty();
			const auto controller = my.sessionWindow.get();
			const auto use = controller
				? &controller->window()
				: Core::App().activeWindow();
			auto box = Box([=](not_null<Ui::GenericBox*> box) {
				Ui::ConfirmBox(box, {
					.text = (tr::lng_open_this_link(tr::now)),
					.confirmed = [=](Fn<void()> hide) { hide(); open(); },
					.confirmText = tr::lng_open_link(),
					.labelStyle = my.dark ? &st::groupCallBoxLabel : nullptr,
				});
				const auto &st = my.dark
					? st::groupCallBoxLabel
					: st::boxLabel;
				box->addSkip(st.style.lineHeight - st::boxPadding.bottom());
				const auto url = box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						rpl::single(marked
							? HighlightSuspicious(displayUrl, suspicious)
							: BoldDomainInUrl(displayUrl)),
						st));
				if (marked) {
					const auto colors = url->lifetime().make_state<
						std::array<Ui::Text::SpecialColor, 1>>();
					colors->front() = {
						.pen = &st::attentionButtonFg->p,
						.penSelected = &st::attentionButtonFg->p,
					};
					url->setColors(*colors);
				}
				url->setContextMenuHook([=](
						Ui::FlatLabel::ContextMenuRequest request) {
					const auto copyContextText = [=] {
						TextUtilities::SetClipboardText(
							TextForMimeData::Simple(displayUrl));
					};
					if (request.fullSelection) {
						request.menu->addAction(
							tr::lng_context_copy_link(tr::now),
							copyContextText);
					} else if (request.uponSelection
						&& !request.fullSelection) {
						const auto selection = request.selection;
						const auto copySelectedText = [=] {
							TextUtilities::SetClipboardText(
								TextForMimeData::Simple(
									displayUrl.mid(
										selection.from,
										selection.to - selection.from)));
						};
						request.menu->addAction(
							tr::lng_context_copy_selected(tr::now),
							copySelectedText);
					} else if (request.selection.empty()) {
						request.menu->addAction(
							tr::lng_context_copy_link(tr::now),
							copyContextText);
					}
				});
				url->setSelectable(true);
				url->setContextCopyText(tr::lng_context_copy_link(tr::now));
				if (marked) {
					box->addSkip(st.style.lineHeight);
					box->addRow(object_ptr<Ui::FlatLabel>(
						box,
						tr::lng_open_link_suspicious_chars(),
						st));
				}
			});
			if (my.show) {
				my.show->showBox(std::move(box));
			} else if (use) {
				use->show(std::move(box));
				use->activate();
			}
		} else {
			open();
		}
	}
}

void BotGameUrlClickHandler::onClick(ClickContext context) const {
	const auto url = Core::TryConvertUrlToLocal(this->url());
	if (Core::InternalPassportOrOAuthLink(url)) {
		return;
	}
	const auto openLink = [=] {
		UrlClickHandler::Open(url, context.other);
	};
	const auto my = context.other.value<ClickHandlerContext>();
	const auto weakController = my.sessionWindow;
	const auto controller = weakController.get();
	const auto item = controller
		? controller->session().data().message(my.itemId)
		: nullptr;
	const auto media = item ? item->media() : nullptr;
	const auto game = media ? media->game() : nullptr;
	if (url.startsWith(u"tg://"_q, Qt::CaseInsensitive)
		|| Core::IsGetPremiumLocalUrl(url)
		|| !_bot
		|| !game) {
		openLink();
		return;
	}
	const auto bot = _bot;
	const auto title = game->title;
	const auto itemId = my.itemId;
	const auto openGame = [=] {
		bot->session().attachWebView().open({
			.bot = bot,
			.context = { .controller = weakController },
			.button = {.url = url.toUtf8() },
			.source = InlineBots::WebViewSourceGame{
				.messageId = itemId,
				.title = title,
			},
		});
	};
	if (_bot->isVerified()
		|| _bot->session().local().isPeerTrustedOpenGame(_bot->id)) {
		openGame();
	} else {
		if (const auto controller = my.sessionWindow.get()) {
			const auto callback = [=, bot = _bot](Fn<void()> close) {
				close();
				bot->session().local().markPeerTrustedOpenGame(bot->id);
				openGame();
			};
			controller->show(Ui::MakeConfirmBox({
				.text = tr::lng_allow_bot_pass(
					tr::now,
					lt_bot_name,
					_bot->name()),
				.confirmed = callback,
				.confirmText = tr::lng_allow_bot(),
				.labelStyle = my.dark ? &st::groupCallBoxLabel : nullptr,
			}));
		}
	}
}

auto HiddenUrlClickHandler::getTextEntity() const -> TextEntity {
	const auto original = originalUrl();
	return {
		EntityType::CustomUrl,
		UrlClickHandler::ExternalUrlFromInternalUrl(original).isEmpty()
			? url()
			: original
	};
}

QString MentionClickHandler::copyToClipboardContextItemText() const {
	return tr::lng_context_copy_mention(tr::now);
}

void MentionClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (Core::App().passcodeLocked()) {
		return;
	} else if (button == Qt::LeftButton || button == Qt::MiddleButton) {
		const auto my = context.other.value<ClickHandlerContext>();
		const auto controller = my.sessionWindow.get();
		const auto use = controller
			? controller
			: Core::App().activeWindow()
			? Core::App().activeWindow()->sessionController()
			: nullptr;
		if (use && !Wallet::OpenWalletInsteadOfOldBot(use, _tag.mid(1))) {
			const auto opened = HistoryView::VisitLinkOpenedCallback(
				context.other,
				Api::FeedEventKind::InApp);
			use->showPeerByLink(Window::PeerByLinkInfo{
				.usernameOrId = _tag.mid(1),
				.resolveType = Window::ResolveType::Mention,
			});
			if (opened) {
				opened();
			}
		}
	}
}

auto MentionClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::Mention };
}

void MentionNameClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (button == Qt::LeftButton || button == Qt::MiddleButton) {
		const auto my = context.other.value<ClickHandlerContext>();
		if (const auto controller = my.sessionWindow.get()) {
			if (auto user = _session->data().userLoaded(_userId)) {
				const auto opened = HistoryView::VisitLinkOpenedCallback(
					context.other,
					Api::FeedEventKind::InApp);
				controller->showPeerInfo(user);
				if (opened) {
					opened();
				}
			}
		}
	}
}

auto MentionNameClickHandler::getTextEntity() const -> TextEntity {
	const auto data = TextUtilities::MentionNameDataFromFields({
		.selfId = _session->userId().bare,
		.userId = _userId.bare,
		.accessHash = _accessHash,
	});
	return { EntityType::MentionName, data };
}

QString MentionNameClickHandler::tooltip() const {
	if (const auto user = _session->data().userLoaded(_userId)) {
		const auto name = user->name();
		if (name != _text) {
			return name;
		}
	}
	return QString();
}

QString HashtagClickHandler::copyToClipboardContextItemText() const {
	return tr::lng_context_copy_hashtag(tr::now);
}

void HashtagClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (button == Qt::LeftButton || button == Qt::MiddleButton) {
		SearchByHashtag(context, _tag);
	}
}

auto HashtagClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::Hashtag };
}

QString CashtagClickHandler::copyToClipboardContextItemText() const {
	return tr::lng_context_copy_hashtag(tr::now);
}

void CashtagClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (button == Qt::LeftButton || button == Qt::MiddleButton) {
		SearchByHashtag(context, _tag);
	}
}

auto CashtagClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::Cashtag };
}

void BotCommandClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (button != Qt::LeftButton && button != Qt::MiddleButton) {
		return;
	}
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto delegate = my.elementDelegate
		? my.elementDelegate()
		: nullptr) {
		delegate->elementSendBotCommand(_cmd, my.itemId);
	} else if (const auto controller = my.sessionWindow.get()) {
		const auto item = controller->session().data().message(my.itemId);
		const auto peer = my.peer
			? my.peer
			: item
			? item->history()->peer.get()
			: nullptr;
		// Can't find context.
		if (!peer) {
			return;
		}
		controller->widget()->ui_hideSettingsAndLayer(anim::type::normal);
		Core::App().hideMediaView();
		controller->content()->sendBotCommand({
			.peer = peer,
			.command = _cmd,
			.context = my.itemId,
		});
	}
}

auto BotCommandClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::BotCommand };
}

MonospaceClickHandler::MonospaceClickHandler(
	const QString &text,
	EntityType type)
: _text(text)
, _entity({ type }) {
}

void MonospaceClickHandler::onClick(ClickContext context) const {
	const auto button = context.button;
	if (button != Qt::LeftButton && button != Qt::MiddleButton) {
		return;
	}
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto controller = my.sessionWindow.get()) {
		controller->showToast({
			.text = { tr::lng_text_copied(tr::now) },
			.iconLottie = u"toast/copy"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	}
	TextUtilities::SetClipboardText(TextForMimeData::Simple(_text.trimmed()));
}

auto MonospaceClickHandler::getTextEntity() const -> TextEntity {
	return _entity;
}

QString MonospaceClickHandler::url() const {
	return _text;
}

FormattedDateClickHandler::FormattedDateClickHandler(
	int32 date,
	FormattedDateFlags flags)
: _date(date)
, _entityData(SerializeFormattedDateData(date, flags)) {
}

void FormattedDateClickHandler::onClick(ClickContext context) const {
	if (context.button != Qt::LeftButton) {
		return;
	}
	const auto my = context.other.value<ClickHandlerContext>();
	const auto controller = my.sessionWindow.get();
	if (!controller) {
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(
		controller->content(),
		st::popupMenuWithIcons);

	const auto date = _date;
	const auto show = controller->uiShow();

	menu->addAction(
		tr::lng_context_copy_date(tr::now),
		[date, show] {
			const auto text = QLocale().toString(
				base::unixtime::parse(date),
				QLocale::LongFormat);
			TextUtilities::SetClipboardText(TextForMimeData::Simple(text));
			show->showToast({
				.text = { tr::lng_date_copied(tr::now) },
				.iconLottie = u"toast/copy"_q,
				.iconLottieSize = st::toastLottieIconSize,
			});
		},
		&st::menuIconCopy);

	const auto itemId = my.itemId;
	const auto &owner = controller->session().data();
	const auto item = owner.message(itemId);

	const auto messageText = item ? item->originalText().text : QString();
	menu->addAction(
		tr::lng_context_add_to_calendar(tr::now),
		[date, messageText] { ExportToCalendar(date, messageText); },
		&st::menuIconSchedule);

	const auto canForward = item
		&& !item->forbidsForward()
		&& item->history()->peer->allowsForwarding();
	if (canForward) {
		menu->addAction(
			tr::lng_context_set_reminder(tr::now),
			[date, itemId, show] {
				const auto session = &show->session();
				if (!session->data().message(itemId)) {
					return;
				}
				const auto self = session->user();
				const auto history = self->owner().history(self);
				const auto now = base::unixtime::now();
				const auto scheduleTime = (date > now + 60)
					? date
					: HistoryView::DefaultScheduleTime();
				show->showBox(HistoryView::PrepareScheduleBox(
					session,
					show,
					SendMenu::Details{ .type = SendMenu::Type::Reminder },
					[=](Api::SendOptions options) {
						const auto item = session->data().message(itemId);
						if (!item) {
							return;
						}
						auto action = Api::SendAction(history, options);
						action.clearDraft = false;
						action.generateLocal = false;
						session->api().forwardMessages(
							Data::ResolvedForwardDraft{
								.items = { item },
							},
							action,
							[=] { DoneSetReminder(show); });
					},
					Api::SendOptions(),
					scheduleTime));
			},
			&st::menuIconNotifications);
	}

	menu->popup(QCursor::pos());
}

auto FormattedDateClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::FormattedDate, _entityData };
}

QString FormattedDateClickHandler::tooltip() const {
	return QLocale().toString(
		base::unixtime::parse(_date),
		QLocale::LongFormat);
}

TonAddressClickHandler::TonAddressClickHandler(QString address)
: _address(std::move(address)) {
}

void TonAddressClickHandler::onClick(ClickContext context) const {
	if (context.button != Qt::LeftButton) {
		return;
	}
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto controller = my.sessionWindow.get()) {
		Wallet::OpenAddressEntity(controller, _address);
	}
}

QString TonAddressClickHandler::copyToClipboardText() const {
	const auto address = _address.trimmed();
	return Wallet::ParseAddress(address) ? address : QString();
}

QString TonAddressClickHandler::copyToClipboardContextItemText() const {
	return copyToClipboardText().isEmpty()
		? QString()
		: tr::lng_context_copy_wallet_address(tr::now);
}

auto TonAddressClickHandler::getTextEntity() const -> TextEntity {
	return { EntityType::TonAddress };
}
