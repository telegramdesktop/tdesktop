/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/secret_chat_key_box.h"

#include "base/unique_qptr.h"
#include "core/application.h"
#include "core/core_screenshot_protection.h"
#include "data/data_secret_chat.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/rp_widget.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/ui_utility.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtGui/QClipboard>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QGuiApplication>

namespace {

constexpr auto kIdenticonGrid = 12;
constexpr auto kHexLines = 4;
constexpr auto kHexLineBytes = 8;

[[nodiscard]] QString HexText(const QByteArray &keyHash) {
	const auto hex = QString::fromLatin1(
		keyHash.left(kHexLines * kHexLineBytes).toHex()).toUpper();
	auto result = QString();
	const auto pairs = kHexLines * kHexLineBytes;
	for (auto i = 0; i != pairs; ++i) {
		if (i != 0) {
			if (!(i % kHexLineBytes)) {
				result.append('\n');
			} else if (!(i % 4)) {
				result.append(u"  "_q);
			} else {
				result.append(' ');
			}
		}
		result.append(hex.mid(i * 2, 2));
	}
	return result;
}

class KeyIdenticonWidget final : public Ui::RpWidget {
public:
	KeyIdenticonWidget(QWidget *parent, int height)
	: RpWidget(parent) {
		resize(width(), height);
	}

	void setContextMenuCallback(Fn<void(QContextMenuEvent*)> callback) {
		_contextMenuCallback = std::move(callback);
	}

	QAccessible::Role accessibilityRole() override {
		return QAccessible::Role::Graphic;
	}
	QString accessibilityName() override {
		return tr::lng_secret_chat_key_title(tr::now);
	}

protected:
	void contextMenuEvent(QContextMenuEvent *e) override {
		if (_contextMenuCallback) {
			_contextMenuCallback(e);
		}
	}

private:
	Fn<void(QContextMenuEvent*)> _contextMenuCallback;

};

class KeyHexLabel final : public Ui::FlatLabel {
public:
	using Ui::FlatLabel::FlatLabel;

	QAccessible::Role accessibilityRole() override {
		return QAccessible::Role::StaticText;
	}
	QString accessibilityName() override {
		return Ui::FlatLabel::accessibilityName().replace('\n', u", "_q);
	}

};

} // namespace

QImage SecretChatKeyImage(const QByteArray &keyHash, int size) {
	const auto colors = std::array<QColor, 4>{
		QColor(0xFF, 0xFF, 0xFF),
		QColor(0xD5, 0xE6, 0xF3),
		QColor(0x2D, 0x57, 0x75),
		QColor(0x2F, 0x99, 0xC9),
	};
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(colors[0]);
	if (keyHash.size() * 4 < kIdenticonGrid * kIdenticonGrid) {
		return result;
	}
	auto p = QPainter(&result);
	const auto data = reinterpret_cast<const uchar*>(keyHash.constData());
	const auto edge = [&](int index) {
		return (index * size) / kIdenticonGrid;
	};
	for (auto row = 0; row != kIdenticonGrid; ++row) {
		for (auto column = 0; column != kIdenticonGrid; ++column) {
			const auto cell = row * kIdenticonGrid + column;
			const auto value
				= (data[cell / 4] >> ((cell % 4) * 2)) & 0x03;
			p.fillRect(
				edge(column),
				edge(row),
				edge(column + 1) - edge(column),
				edge(row + 1) - edge(row),
				colors[value]);
		}
	}
	p.end();
	return result;
}

void SecretChatKeyBox(
		not_null<Ui::GenericBox*> box,
		not_null<SecretChatData*> chat) {
	box->setTitle(tr::lng_secret_chat_key_title());
	box->setWidth(st::boxWideWidth);

	Core::App().screenshotProtection().addContentReason(
		box->window(),
		rpl::single(true),
		box->lifetime());

	const auto size = st::secretChatKeyImageSize;
	const auto image = box->addRow(
		object_ptr<KeyIdenticonWidget>(box, size),
		st::secretChatKeyImagePadding);
	struct IdenticonState {
		QByteArray keyHash;
		QImage image;
		base::unique_qptr<Ui::PopupMenu> menu;
	};
	const auto state = image->lifetime().make_state<IdenticonState>();
	chat->keyHashValue(
	) | rpl::on_next([=](const QByteArray &keyHash) {
		state->keyHash = keyHash;
		state->image = SecretChatKeyImage(keyHash, size);
		image->resize(image->width(), keyHash.isEmpty() ? 0 : size);
		image->update();
	}, image->lifetime());
	image->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(image);
		p.drawImage((image->width() - size) / 2, 0, state->image);
	}, image->lifetime());
	image->setContextMenuCallback([=](QContextMenuEvent *e) {
		if (state->keyHash.isEmpty()) {
			return;
		}
		const auto rect = QRect((image->width() - size) / 2, 0, size, size);
		if (e->reason() == QContextMenuEvent::Mouse
			&& !rect.contains(e->pos())) {
			return;
		}
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			image,
			st::popupMenuWithIcons);
		state->menu->addAction(
			tr::lng_context_copy_image(tr::now),
			[=] {
				if (!state->image.isNull()) {
					QGuiApplication::clipboard()->setImage(state->image);
				}
			},
			&st::menuIconCopy);
		state->menu->addAction(
			tr::lng_context_copy_text(tr::now),
			[=] {
				if (!state->keyHash.isEmpty()) {
					QGuiApplication::clipboard()->setText(
						HexText(state->keyHash));
					box->showToast(tr::lng_text_copied(tr::now));
				}
			},
			&st::menuIconCopy);
		state->menu->popup(e->globalPos());
		e->accept();
	});

	const auto hexStyle = box->lifetime().make_state<style::FlatLabel>(
		st::secretChatKeyHexLabel);
	hexStyle->style.font = hexStyle->style.font->monospace();
	const auto hexWrap = box->addRow(
		object_ptr<Ui::RpWidget>(box),
		st::secretChatKeyHexPadding);
	const auto hexLabel = Ui::CreateChild<KeyHexLabel>(
		hexWrap,
		chat->keyHashValue() | rpl::map(
			[](const QByteArray &keyHash) {
			return keyHash.isEmpty()
				? tr::lng_secret_chat_key_not_ready(tr::now)
				: HexText(keyHash);
		}),
		*hexStyle);
	hexLabel->setSelectable(true);
	hexLabel->setContextCopyText(tr::lng_context_copy_text(tr::now));
	rpl::combine(
		hexWrap->widthValue(),
		hexLabel->sizeValue()
	) | rpl::on_next([=](int width, QSize size) {
		hexWrap->resize(width, size.height());
		hexLabel->moveToLeft((width - size.width()) / 2, 0);
	}, hexLabel->lifetime());

	const auto name = chat->user()
		? chat->user()->shortName()
		: QString();
	auto about = tr::lng_secret_chat_key_about(
		tr::now,
		lt_user,
		tr::bold(name),
		tr::marked);
	about.append(u"\n\n"_q).append(
		tr::lng_secret_chat_key_about_verify(
			tr::now,
			lt_user,
			tr::bold(name),
			tr::marked));
	about.append(u"\n\n"_q).append(
		tr::lng_secret_chat_key_link(
			tr::now,
			tr::url(u"https://telegram.org/faq#secret-chats"_q)));
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(std::move(about)),
			st::secretChatKeyAboutLabel),
		st::secretChatKeyAboutPadding);

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}
