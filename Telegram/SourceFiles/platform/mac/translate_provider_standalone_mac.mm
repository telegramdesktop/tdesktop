/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/weak_ptr.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "platform/mac/translate_provider_mac.h"

#import <Foundation/Foundation.h>
#import <NaturalLanguage/NLLanguageRecognizer.h>

@interface _LTTextResult : NSObject
@property (readonly) NSString *targetText;
@end

@interface _LTTextSession : NSObject
- (instancetype)initWithSourceLocale:(NSLocale *)source
	targetLocale:(NSLocale *)target
	preferredStrategy:(NSInteger)strategy
	isHeadless:(BOOL)headless;
@property BOOL allowOnlineTranslation;
- (void)translateString:(NSString *)text
	completionHandler:(void (^)(_LTTextResult *, NSError *))completion;
@end

namespace Platform {
namespace {

using Error = Ui::TranslateProviderError;
using Result = Ui::TranslateProviderResult;

constexpr auto kNotInstalled = 16;

[[nodiscard]] Class FindSessionClass() {
	if (@available(macOS 26.0, *)) {
		const auto bundle = [NSBundle bundleWithPath:
			@"/System/Library/Frameworks/Translation.framework"];
		const auto session = [bundle classNamed:@"_LTTextSession"];
		const auto init = @selector(
			initWithSourceLocale:targetLocale:preferredStrategy:isHeadless:);
		const auto translate = @selector(translateString:completionHandler:);
		const auto setter = @selector(setAllowOnlineTranslation:);
		const auto getter = @selector(allowOnlineTranslation);
		if ([session instancesRespondToSelector:init]
			&& [session instancesRespondToSelector:translate]
			&& [session instancesRespondToSelector:setter]
			&& [session instancesRespondToSelector:getter]) {
			return session;
		}
	}
	return Nil;
}

[[nodiscard]] Class SessionClass() {
	static const auto result = FindSessionClass();
	return result;
}

[[nodiscard]] Result ParseResult(_LTTextResult *result, NSError *error) {
	if (!error && [result respondsToSelector:@selector(targetText)]) {
		const auto text = result.targetText;
		if (text.length) {
			return {
				.text = TextWithEntities{
					.text = QString::fromNSString(text),
				},
			};
		}
	}
	const auto missing = (error.code == kNotInstalled)
		&& [error.domain isEqualToString:@"TranslationErrorDomain"];
	return {
		.error = missing ? Error::LocalLanguagePackMissing : Error::Unknown,
	};
}

API_AVAILABLE(macos(26.0))
void Translate(
		const QString &text,
		const QString &target,
		Fn<void(Result)> done) {
	const auto string = text.toNSString();
	const auto source = [NLLanguageRecognizer
		dominantLanguageForString:string];
	const auto language = target.toNSString();
	if (!source) {
		done({ .error = Error::Unknown });
		return;
	} else if ([source isEqualToString:language]) {
		done({ .text = TextWithEntities{ .text = text } });
		return;
	}

	_LTTextSession *session = [[SessionClass() alloc]
		initWithSourceLocale:[NSLocale localeWithLocaleIdentifier:source]
		targetLocale:[NSLocale localeWithLocaleIdentifier:language]
		preferredStrategy:0
		isHeadless:YES];
	session.allowOnlineTranslation = NO;
	if (!session || session.allowOnlineTranslation) {
		[session release];
		done({ .error = Error::Unknown });
		return;
	}
	[session translateString:string completionHandler:^(
			_LTTextResult *result,
			NSError *error) {
		done(ParseResult(result, error));
		[session release];
	}];
}

class TranslateProvider final : public Ui::TranslateProvider
, public base::has_weak_ptr {
public:
	[[nodiscard]] bool supportsMessageId() const override;
	void request(
		Ui::TranslateProviderRequest request,
		LanguageId to,
		Fn<void(Result)> done) override;

};

bool TranslateProvider::supportsMessageId() const {
	return false;
}

void TranslateProvider::request(
		Ui::TranslateProviderRequest request,
		LanguageId to,
		Fn<void(Result)> done) {
	const auto target = to.twoLetterCode();
	if (request.text.text.isEmpty() || !to.known() || target.isEmpty()) {
		done({ .error = Error::Unknown });
		return;
	}
	const auto finish = [weak = base::make_weak(this),
			done = std::move(done)](Result result) {
		crl::on_main(weak, [=, result = std::move(result)]() mutable {
			done(std::move(result));
		});
	};
	crl::async([=, text = std::move(request.text.text)] {
		@autoreleasepool {
			if (@available(macOS 26.0, *)) {
				Translate(text, target, finish);
			} else {
				finish({ .error = Error::Unknown });
			}
		}
	});
}

} // namespace

std::unique_ptr<Ui::TranslateProvider> CreateTranslateProvider() {
	return IsTranslateProviderAvailable()
		? std::make_unique<TranslateProvider>()
		: nullptr;
}

bool IsTranslateProviderAvailable() {
	// Keep the user's local choice if a system update removes the API.
	return SessionClass() || Core::App().settings().usePlatformTranslation();
}

} // namespace Platform
