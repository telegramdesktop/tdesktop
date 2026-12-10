/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar/items/mac_pinned_chats_item.h"

#include "base/platform/mac/base_utilities_mac.h"
#include "base/algorithm.h"
#include "base/call_delayed.h"
#include "base/flat_map.h"
#include "base/weak_ptr.h"
#include "lang/lang_keys.h"
#include "platform/mac/touchbar/items/mac_pinned_chat_accessibility.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/effects/animations.h"
#include "ui/style/style_core.h"
#include "ui/empty_userpic.h"
#include "ui/unread_badge_paint.h"

#include "styles/style_dialogs.h"

#include <QtGui/QPainter>
#include <QtWidgets/QApplication>

#import <AppKit/NSColor.h>
#import <AppKit/NSGraphicsContext.h>
#import <AppKit/NSPressGestureRecognizer.h>

using TouchBar::kCircleDiameter;

namespace {

constexpr auto kPinnedButtonsSpace = 30;
constexpr auto kPinnedButtonsLeftSkip = kPinnedButtonsSpace / 2;

constexpr auto kOnlineCircleSize = 8;
constexpr auto kOnlineCircleStrokeWidth = 1.5;
constexpr auto kUnreadBadgeSize = 15;

using NativeImage = std::shared_ptr<CGImage>;

NativeImage Native(const QImage &image) {
	if (auto result = image.toCGImage()) {
		return NativeImage(result, CGImageRelease);
	}
	return nullptr;
}

int UserpicSize() {
	return kCircleDiameter * style::DevicePixelRatio();
}

QImage PrepareImage() {
	const auto s = UserpicSize();
	auto result = QImage(QSize(s, s), QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	return result;
}

QImage SavedMessagesUserpic() {
	auto result = PrepareImage();
	auto paint = QPainter(&result);

	const auto s = result.width();
	Ui::EmptyUserpic::PaintSavedMessages(paint, 0, 0, s, s);
	return result;
}

QImage RepliesMessagesUserpic() {
	auto result = PrepareImage();
	auto paint = QPainter(&result);

	const auto s = result.width();
	Ui::EmptyUserpic::PaintRepliesMessages(paint, 0, 0, s, s);
	return result;
}

QImage UnreadBadge(int count, bool muted) {
	const auto counter = count ? QString::number(count) : QString();
	Ui::UnreadBadgeStyle unreadSt;
	unreadSt.sizeId = Ui::UnreadBadgeSize::TouchBar;
	unreadSt.muted = muted;
	// Use constant values to draw badge regardless of cConfigScale().
	unreadSt.size = kUnreadBadgeSize * float64(style::DevicePixelRatio());
	unreadSt.padding = 4 * float64(style::DevicePixelRatio());
	unreadSt.font = style::font(
		9.5 * float64(style::DevicePixelRatio()),
		unreadSt.font->flags(),
		unreadSt.font->family());

	auto result = QImage(
		QSize(kCircleDiameter, kUnreadBadgeSize) * style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	auto p = QPainter(&result);

	Ui::PaintUnreadBadge(
		p,
		counter,
		result.width(),
		result.height() - unreadSt.size,
		unreadSt,
		2);
	return result;
}

NSRect PeerRectByIndex(int index) {
	return NSMakeRect(
		index * (kCircleDiameter + kPinnedButtonsSpace)
			+ kPinnedButtonsLeftSkip,
		0,
		kCircleDiameter,
		kCircleDiameter);
}

} // namespace

#pragma mark - PinnedDialogsPanel

@interface PinnedDialogsPanel() <PinnedChatActions>
- (int)indexOfPeer:(TouchBar::PeerId)peerId;
@end // @interface PinnedDialogsPanel

@implementation PinnedDialogsPanel {
	struct Pin {
		TouchBar::PeerId peerId = 0;
		QString name;
		QImage userpicImage;
		int index = -1;
		NativeImage userpic;
		NativeImage unreadBadge;
		int badgeCount = -1;
		bool badgeMuted = false;
		bool isSelf = false;
		bool isReplies = false;
		bool online = false;

		Ui::Animations::Simple shiftAnimation;
		int shift = 0;
		int finalShift = 0;
		int deltaShift = 0;
		int x = 0;
		int horizontalShift = 0;
		bool onTop = false;

		Ui::Animations::Simple onlineAnimation;
	};
	rpl::lifetime _lifetime;
	TouchBar::HostCommands _commands;
	NSMutableDictionary *_accessiblePins;

	std::vector<std::unique_ptr<Pin>> _pins;
	NativeImage _savedMessages;
	NativeImage _repliesMessages;
	NativeImage _archive;
	QImage _archiveImage;
	TouchBar::PeerId _selfPeerId;
	uint64_t _generation;
	bool _hasGeneration;
	bool _invalidated;

	bool _hasArchive;
	bool _selfUnpinned;
	bool _repliesUnpinned;

	Fn<void()> _cancelDrag;

	rpl::event_stream<not_null<NSEvent*>> _touches;
	rpl::event_stream<not_null<NSPressGestureRecognizer*>> _gestures;

	CGFloat _r, _g, _b, _a; // The online circle color.
}

- (int)indexOfPeer:(TouchBar::PeerId)peerId {
	for (auto i = 0, count = int(_pins.size()); i != count; ++i) {
		if (_pins[i]->peerId == peerId) {
			return i;
		}
	}
	return -1;
}

- (void)processHorizontalReorder {
	// This method is a simplified version of the VerticalLayoutReorder class
	// and is adapatized for horizontal use.
	enum class State : uchar {
		Started,
		Applied,
		Cancelled,
	};

	const auto currentStart = _lifetime.make_state<int>(0);
	const auto currentPeer = _lifetime.make_state<TouchBar::PeerId>(0);
	const auto currentState = _lifetime.make_state<State>(State::Cancelled);
	const auto currentDesiredIndex = _lifetime.make_state<int>(-1);
	const auto waitForFinish = _lifetime.make_state<bool>(false);
	const auto isDragging = _lifetime.make_state<bool>(false);

	const auto indexOf = [=](TouchBar::PeerId peerId) {
		const auto index = [self indexOfPeer:peerId];
		Assert(index >= 0);
		return index;
	};

	const auto setHorizontalShift = [=](const auto &pin, int shift) {
		if (const auto delta = shift - pin->horizontalShift) {
			pin->horizontalShift = shift;
			pin->x += delta;

			// Redraw a rectangle
			// from the beginning point of the pin movement to the end point.
			auto rect = PeerRectByIndex(indexOf(pin->peerId) + [self shift]);
			const auto absDelta = std::abs(delta);
			rect.origin.x = pin->x - absDelta;
			rect.size.width += absDelta * 2;
			[self setNeedsDisplayInRect:rect];
		}
	};

	const auto updateShift = [=](TouchBar::PeerId peerId) {
		const auto index = [self indexOfPeer:peerId];
		if (index < 0) {
			return;
		}
		const auto &entry = _pins[index];
		entry->shift = entry->deltaShift
			+ base::SafeRound(
				entry->shiftAnimation.value(entry->finalShift));
		if (entry->deltaShift && !entry->shiftAnimation.animating()) {
			entry->finalShift += entry->deltaShift;
			entry->deltaShift = 0;
		}
		setHorizontalShift(entry, entry->shift);
	};

	const auto moveToShift = [=](int index, int shift) {
		Expects(index >= 0 && index < int(_pins.size()));
		const auto peerId = _pins[index]->peerId;
		_commands.enterAppLoop([=] {
			const auto currentIndex = [self indexOfPeer:peerId];
			if (currentIndex < 0) {
				return;
			}
			auto &entry = _pins[currentIndex];
			if (entry->finalShift + entry->deltaShift == shift) {
				return;
			}
			entry->shiftAnimation.start(
				[=] { updateShift(peerId); },
				entry->finalShift,
				shift - entry->deltaShift,
				st::slideWrapDuration);
			entry->finalShift = shift - entry->deltaShift;
		});
	};

	const auto cancelCurrentPeer = [=] {
		Expects(*currentPeer != 0);

		if (*currentState == State::Started) {
			*currentState = State::Cancelled;
		}
		*currentPeer = 0;
		for (auto i = 0, count = int(_pins.size()); i != count; ++i) {
			moveToShift(i, 0);
		}
	};

	const auto cancelCurrent = [=] {
		if (*currentPeer) {
			cancelCurrentPeer();
		}
	};
	_cancelDrag = cancelCurrent;

	const auto updateOrder = [=](int index, int positionX) {
		const auto shift = positionX - *currentStart;
		const auto &current = _pins[index];
		current->shiftAnimation.stop();
		current->shift = current->finalShift = shift;
		setHorizontalShift(current, shift);

		const auto count = int(_pins.size());
		const auto currentWidth = UserpicSize();
		const auto currentMiddle = current->x + currentWidth / 2;
		*currentDesiredIndex = index;
		if (shift > 0) {
			auto top = current->x - shift;
			for (auto next = index + 1; next != count; ++next) {
				top += currentWidth;
				if (currentMiddle < top) {
					moveToShift(next, 0);
				} else {
					*currentDesiredIndex = next;
					moveToShift(next, -currentWidth);
				}
			}
			for (auto prev = index - 1; prev >= 0; --prev) {
				moveToShift(prev, 0);
			}
		} else {
			for (auto next = index + 1; next != count; ++next) {
				moveToShift(next, 0);
			}
			for (auto prev = index - 1; prev >= 0; --prev) {
				const auto &entry = _pins[prev];
				if (currentMiddle >= entry->x - entry->shift + currentWidth) {
					moveToShift(prev, 0);
				} else {
					*currentDesiredIndex = prev;
					moveToShift(prev, currentWidth);
				}
			}
		}
	};

	const auto checkForStart = [=](int positionX) {
		const auto shift = positionX - *currentStart;
		const auto delta = QApplication::startDragDistance();
		*isDragging = (std::abs(shift) > delta);
		if (!*isDragging) {
			return;
		}

		*currentState = State::Started;
		*currentStart += (shift > 0) ? delta : -delta;

		const auto index = indexOf(*currentPeer);
		*currentDesiredIndex = index;

		// Raise the pin.
		for (const auto &pin : _pins) {
			pin->onTop = false;
		}
		_pins[index]->onTop = true;

		updateOrder(index, positionX);
	};

	const auto localGuard = _lifetime.make_state<base::has_weak_ptr>();

	const auto finishCurrent = [=] {
		if (!*currentPeer) {
			return;
		}
		const auto index = indexOf(*currentPeer);
		if (*currentDesiredIndex == index
			|| *currentState != State::Started) {
			cancelCurrentPeer();
			return;
		}
		const auto result = *currentDesiredIndex;
		*currentState = State::Cancelled;
		*currentPeer = 0;

		const auto &current = _pins[index];
		// Since the width of all elements is the same
		// we can use a single value.
		current->finalShift += (index - result) * UserpicSize();

		if (!(current->finalShift + current->deltaShift)) {
			current->shift = 0;
			setHorizontalShift(current, 0);
		}
		current->horizontalShift = current->finalShift;
		base::reorder(_pins, index, result);

		auto order = std::vector<TouchBar::PeerId>();
		order.reserve(_pins.size());
		for (const auto &pin : _pins) {
			order.push_back(pin->peerId);
		}

		*waitForFinish = true;
		const auto generation = _generation;
		// Call on end of an animation.
		base::call_delayed(
			st::slideWrapDuration,
			&(*localGuard),
			[=] {
				_commands.enterAppLoop([=] {
					if (index != result
						&& generation == _generation
						&& _commands.reorderPinned) {
						_commands.reorderPinned(order);
					}
					*waitForFinish = false;
				});
			});

		moveToShift(result, 0);
	};

	const auto touchBegan = [=](int touchX) {
		*isDragging = false;
		cancelCurrent();
		*currentStart = touchX;
		if (_pins.size() < 2) {
			return;
		}
		const auto index = [self indexFromX:*currentStart];
		if (index < 0) {
			return;
		}
		*currentPeer = _pins[index]->peerId;
	};

	const auto touchMoved = [=](int touchX) {
		if (!*currentPeer) {
			return;
		} else if (*currentState != State::Started) {
			checkForStart(touchX);
		} else {
			updateOrder(indexOf(*currentPeer), touchX);
		}
	};

	const auto touchEnded = [=](int touchX) {
		if (*isDragging) {
			finishCurrent();
			return;
		}
		const auto step = QApplication::startDragDistance();
		if (std::abs(*currentStart - touchX) < step) {
			[self performAction:touchX];
		}
	};

	_gestures.events(
	) | rpl::filter([=] { return !(*waitForFinish); }) | rpl::on_next([=](
			not_null<NSPressGestureRecognizer*> gesture) {
		const auto currentPosition = [gesture locationInView:self].x;

		switch ([gesture state]) {
		case NSGestureRecognizerStateBegan:
			return touchBegan(currentPosition);
		case NSGestureRecognizerStateChanged:
			return touchMoved(currentPosition);
		case NSGestureRecognizerStateCancelled:
		case NSGestureRecognizerStateEnded:
			return touchEnded(currentPosition);
		}
	}, _lifetime);

	_lifetime.add([=] {
		for (const auto &pin : _pins) {
			pin->shiftAnimation.stop();
			pin->onlineAnimation.stop();
		}
	});

}

- (id)init:(rpl::producer<TouchBar::PinnedSnapshot>)pinned
		commands:(TouchBar::HostCommands)commands
		destroyEvent:(rpl::producer<>)destroyEvent {
	self = [super init];
	_commands = commands;
	_hasArchive = _selfUnpinned = false;
	_selfPeerId = 0;
	_generation = 0;
	_hasGeneration = false;
	_invalidated = false;
	_savedMessages = Native(SavedMessagesUserpic());
	_repliesMessages = Native(RepliesMessagesUserpic());

	auto *gesture = [[[NSPressGestureRecognizer alloc]
		initWithTarget:self
		action:@selector(gestureHandler:)] autorelease];
	gesture.allowedTouchTypes = NSTouchTypeMaskDirect;
	gesture.minimumPressDuration = 0;
	gesture.allowableMovement = 0;
	[self addGestureRecognizer:gesture];

	const auto lastDialogsCount = _lifetime.make_state<int>(0);

	const auto animateOnline = [=](Pin *pin) {
		if (![NSApplication sharedApplication].active) {
			pin->onlineAnimation.stop();
			return;
		}
		const auto online = pin->online;
		if (pin->onlineAnimation.animating()) {
			pin->onlineAnimation.change(
				online ? 1. : 0.,
				st::dialogsOnlineBadgeDuration);
			return;
		}
		const auto peerId = pin->peerId;
		_commands.enterAppLoop([=] {
			const auto index = [self indexOfPeer:peerId];
			if (index < 0) {
				return;
			}
			const auto s = kOnlineCircleSize + kOnlineCircleStrokeWidth;
			_pins[index]->onlineAnimation.start(
				[=] {
					const auto currentIndex = [self indexOfPeer:peerId];
					if (currentIndex < 0) {
						return;
					}
					[self setNeedsDisplayInRect:NSMakeRect(
						_pins[currentIndex]->x + kCircleDiameter - s,
						0,
						s,
						s)];
				},
				online ? 0. : 1.,
				online ? 1. : 0.,
				st::dialogsOnlineBadgeDuration);
		});
	};

	const auto applySnapshot = [=](TouchBar::PinnedSnapshot snapshot) {
		if (_hasGeneration && snapshot.generation != _generation) {
			if (_cancelDrag) {
				_cancelDrag();
			}
			for (const auto &pin : _pins) {
				pin->shiftAnimation.stop();
				pin->onlineAnimation.stop();
			}
			_pins.clear();
			[_accessiblePins removeAllObjects];
		}
		_hasGeneration = true;
		_generation = snapshot.generation;
		_selfPeerId = snapshot.selfPeerId;

		auto orderChanged = (snapshot.items.size() != _pins.size());
		if (!orderChanged) {
			for (auto i = 0, count = int(_pins.size()); i != count; ++i) {
				if (_pins[i]->peerId != snapshot.items[i].peerId) {
					orderChanged = true;
					break;
				}
			}
		}
		if (orderChanged && _cancelDrag) {
			_cancelDrag();
		}

		_hasArchive = snapshot.hasArchive;
		if (_archiveImage != snapshot.archiveUserpic) {
			_archiveImage = snapshot.archiveUserpic;
			_archive = Native(_archiveImage);
		}

		auto previous = base::flat_map<TouchBar::PeerId, Pin*>();
		for (const auto &pin : _pins) {
			previous.emplace(pin->peerId, pin.get());
		}

		auto next = std::vector<std::unique_ptr<Pin>>();
		auto collected = std::vector<Pin*>();
		next.reserve(snapshot.items.size());
		for (auto &item : snapshot.items) {
			std::unique_ptr<Pin> pin;
			auto isNew = false;
			if (previous.contains(item.peerId)) {
				for (auto &old : _pins) {
					if (old && old->peerId == item.peerId) {
						pin = std::move(old);
						break;
					}
				}
			}
			if (!pin) {
				pin = std::make_unique<Pin>();
				isNew = true;
			}
			pin->peerId = item.peerId;
			pin->name = item.name;
			pin->index = int(next.size());
			pin->isSelf = item.isSelf;
			pin->isReplies = item.isReplies;

			if (item.isSelf) {
				pin->userpic = _savedMessages;
			} else if (item.isReplies) {
				pin->userpic = _repliesMessages;
			} else if (pin->userpicImage != item.userpic) {
				pin->userpicImage = item.userpic;
				pin->userpic = Native(item.userpic);
			}

			if (!item.isSelf
				&& (pin->badgeCount != item.unreadCount
					|| pin->badgeMuted != item.unreadMuted)) {
				if (PinnedChatButton *button
					= _accessiblePins[@(item.peerId)]) {
					[button setUnreadCount:item.unreadCount];
					NSAccessibilityPostNotification(
						button,
						NSAccessibilityValueChangedNotification);
				}
				pin->badgeCount = item.unreadCount;
				pin->badgeMuted = item.unreadMuted;
				pin->unreadBadge = (pin->badgeCount < 0)
					? nullptr
					: Native(UnreadBadge(pin->badgeCount, pin->badgeMuted));
			}

			if (pin->online != item.online) {
				pin->online = item.online;
				if (!isNew) {
					collected.push_back(pin.get());
				}
			}

			if (!isNew && orderChanged) {
				pin->x = 0;
				pin->finalShift = 0;
				pin->deltaShift = 0;
				pin->horizontalShift = 0;
				pin->shift = 0;
				pin->onTop = false;
			}
			next.push_back(std::move(pin));
		}
		_pins = std::move(next);
		for (const auto pin : collected) {
			animateOnline(pin);
		}

		_selfUnpinned = true;
		_repliesUnpinned = true;
		for (const auto &item : snapshot.items) {
			if (item.isSelf) {
				_selfUnpinned = false;
			}
			if (item.isReplies) {
				_repliesUnpinned = false;
			}
		}

		const auto dialogsCount = [self shift] + int(_pins.size());
		if (*lastDialogsCount != dialogsCount) {
			*lastDialogsCount = dialogsCount;
			if (self.image) {
				[self.image release];
			}
			// TODO: replace it with NSLayoutConstraint.
			self.image = [[NSImage alloc] initWithSize:NSMakeSize(
				dialogsCount * (kCircleDiameter + kPinnedButtonsSpace)
					+ kPinnedButtonsLeftSkip
					- kPinnedButtonsSpace / 2,
				kCircleDiameter)];
		}

		[self setNeedsDisplay:YES];
		[self accessibleOrderChanged];
	};

	[self processHorizontalReorder];
	std::move(
		destroyEvent
	) | rpl::on_next([=] {
		_invalidated = true;
		if (_cancelDrag) {
			_cancelDrag();
		}
		[_accessiblePins removeAllObjects];
		_lifetime.destroy();
	}, _lifetime);

	std::move(
		pinned
	) | rpl::on_next(applySnapshot, _lifetime);

	const auto updateOnlineColor = [=] {
		auto r = 0, g = 0, b = 0, a = 0;
		st::dialogsOnlineBadgeFg->c.getRgb(&r, &g, &b, &a);
		_r = r / 255.;
		_g = g / 255.;
		_b = b / 255.;
		_a = a / 255.;
	};
	updateOnlineColor();

	const auto localGuard = _lifetime.make_state<base::has_weak_ptr>();

	style::PaletteChanged(
	) | rpl::on_next([=] {
		crl::on_main(&(*localGuard), [=] {
			updateOnlineColor();
			_archive = Native(_archiveImage);
			_savedMessages = Native(SavedMessagesUserpic());
			_repliesMessages = Native(RepliesMessagesUserpic());
			for (const auto &pin : _pins) {
				if (pin->isSelf) {
					pin->userpic = _savedMessages;
				} else if (pin->isReplies) {
					pin->userpic = _repliesMessages;
				} else {
					pin->userpic = Native(pin->userpicImage);
				}
				pin->unreadBadge = (pin->badgeCount < 0)
					? nullptr
					: Native(UnreadBadge(pin->badgeCount, pin->badgeMuted));
			}
			[self setNeedsDisplay:YES];
		});
	}, _lifetime);

	return self;
}

- (void)dealloc {
	[_accessiblePins release];
	if (self.image) {
		[self.image release];
	}
	[super dealloc];
}

- (int)shift {
	return (_hasArchive ? 1 : 0) + (_selfUnpinned ? 1 : 0);
}

- (void)accessibleOrderChanged {
	if (_accessiblePins) {
		[self accessibilityChildren];
		NSAccessibilityPostNotification(
			self,
			NSAccessibilityLayoutChangedNotification);
	}
}

- (BOOL)isAccessibilityElement {
	return YES;
}

- (NSString*)accessibilityRole {
	return NSAccessibilityGroupRole;
}

- (NSArray*)accessibilityChildren {
	if (_invalidated) {
		return @[];
	}
	if (!_accessiblePins) {
		_accessiblePins = [[NSMutableDictionary alloc] init];
	}
	auto *result = [NSMutableArray array];
	auto *keep = [NSMutableSet set];
	const auto shift = [self shift];
	for (auto i = -shift; i < int(_pins.size()); ++i) {
		const auto archive = (_hasArchive && i == -shift);
		const auto peerId = archive
			? TouchBar::PeerId(0)
			: (i < 0 ? _selfPeerId : _pins[i]->peerId);
		auto *key = @(peerId);
		PinnedChatButton *button = _accessiblePins[key];
		if (!button) {
			button = [[[PinnedChatButton alloc] init] autorelease];
			button.accessibilityRole = NSAccessibilityButtonRole;
			button.accessibilityParent = self;
			_accessiblePins[key] = button;
		}
		const auto name = archive
			? tr::lng_archived_name(tr::now)
			: (i < 0 || _pins[i]->isSelf)
				? tr::lng_saved_messages(tr::now)
				: _pins[i]->name;
		button.accessibilityLabel = Platform::Q2NSString(name);
		const auto count = (i >= 0) ? _pins[i]->badgeCount : -1;
		[button setUnreadCount:count];
		button.accessibilityFrameInParentSpace = PeerRectByIndex(i + shift);
		[keep addObject:key];
		[result addObject:button];
	}
	for (NSNumber *key in _accessiblePins.allKeys) {
		if (![keep containsObject:key]) {
			[_accessiblePins removeObjectForKey:key];
		}
	}
	return result;
}

- (BOOL)pressAccessiblePin:(NSAccessibilityElement*)element {
	const auto index = [self.accessibilityChildren
		indexOfObjectIdenticalTo:element];
	if (index == NSNotFound) {
		return NO;
	}
	return [self activatePinAtIndex:int(index) - [self shift]];
}

- (void)gestureHandler:(NSPressGestureRecognizer*)gesture {
	_gestures.fire(std::move(gesture));
}

- (int)indexFromX:(int)position {
	const auto x = position
		- kPinnedButtonsLeftSkip
		+ kPinnedButtonsSpace / 2;
	return x / (kCircleDiameter + kPinnedButtonsSpace) - [self shift];
}

- (void)performAction:(int)xPosition {
	[self activatePinAtIndex:[self indexFromX:xPosition]];
}

- (BOOL)activatePinAtIndex:(int)index {
	if (_invalidated || index < -[self shift] || index >= int(_pins.size())) {
		return NO;
	}
	const auto isArchive = _hasArchive
		&& (index == (_selfUnpinned ? -2 : -1));
	const auto isSelfPlaceholder = (_selfUnpinned && index == -1);
	const auto peerId = isSelfPlaceholder
		? _selfPeerId
		: (index < 0 ? TouchBar::PeerId(0) : _pins[index]->peerId);
	_commands.enterAppLoop([=] {
		if (isArchive) {
			if (_commands.openArchive) {
				_commands.openArchive();
			}
		} else if (_commands.openPeer) {
			_commands.openPeer(peerId);
		}
	});
	return YES;
}

- (CGImageRef)imageToDraw:(int)i {
	Expects(i < int(std::size(_pins)));
	if (i < 0) {
		if (_hasArchive && (i == -[self shift])) {
			return _archive.get();
		} else if (_selfUnpinned) {
			return _savedMessages.get();
		} else if (_repliesUnpinned) {
			return _repliesMessages.get();
		}
	}
	return _pins[i]->userpic.get();
}

- (void)drawSinglePin:(int)i rect:(NSRect)dirtyRect {
	const auto rect = [&] {
		auto rect = PeerRectByIndex(i + [self shift]);
		if (i < 0) {
			return rect;
		}
		auto &pin = _pins[i];
		// We can have x = 0 when the pin is dragged.
		rect.origin.x = ((!pin->x && !pin->onTop) ? rect.origin.x : pin->x);
		pin->x = rect.origin.x;
		return rect;
	}();
	if (!NSIntersectsRect(rect, dirtyRect)) {
		return;
	}
	CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
	CGContextDrawImage(context, rect, [self imageToDraw:i]);

	if (i >= 0) {
		const auto &pin = _pins[i];
		const auto rectRight = NSMaxX(rect);
		if (const auto image = pin->unreadBadge.get()) {
			const auto w = CGImageGetWidth(image)
				/ float64(style::DevicePixelRatio());
			const auto borderRect = CGRectMake(
				rectRight - w,
				0,
				w,
				CGImageGetHeight(image)
					/ float64(style::DevicePixelRatio()));
			CGContextDrawImage(context, borderRect, image);
			return;
		}
		const auto online = pin->online;
		const auto value = pin->onlineAnimation.value(online ? 1. : 0.);
		if (value < 0.05) {
			return;
		}
		const auto lineWidth = kOnlineCircleStrokeWidth;
		const auto circleSize = kOnlineCircleSize;
		const auto progress = value * circleSize;
		const auto diff = (circleSize - progress) / 2;
		const auto borderRect = CGRectMake(
			rectRight - circleSize + diff - lineWidth / 2,
			diff,
			progress,
			progress);

		CGContextSetRGBStrokeColor(context, 0, 0, 0, 1.0);
		CGContextSetRGBFillColor(context, _r, _g, _b, _a);
		CGContextSetLineWidth(context, lineWidth);
		CGContextFillEllipseInRect(context, borderRect);
		CGContextStrokeEllipseInRect(context, borderRect);
	}
}

- (void)drawRect:(NSRect)dirtyRect {
	const auto shift = [self shift];
	if (_pins.empty() && !shift) {
		return;
	}
	auto indexToTop = -1;
	const auto guard = gsl::finally([&] {
		if (indexToTop >= 0) {
			[self drawSinglePin:indexToTop rect:dirtyRect];
		}
	});
	for (auto i = -shift; i < int(std::size(_pins)); i++) {
		if (i >= 0 && _pins[i]->onTop && (indexToTop < 0)) {
			indexToTop = i;
			continue;
		}
		[self drawSinglePin:i rect:dirtyRect];
	}
}

@end // @@implementation PinnedDialogsPanel
