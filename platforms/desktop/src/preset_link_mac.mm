#import <Cocoa/Cocoa.h>

#include <utility>

#include "jamzero/desktop/app_update.hpp"

// Receives the links of the site that the system opens with the app
@interface JamZeroLinks : NSObject
@end

namespace {
std::function<void(const std::string&)> opened;
JamZeroLinks* links = nil;
}  // namespace

@implementation JamZeroLinks
- (void)open:(NSAppleEventDescriptor*)event reply:(NSAppleEventDescriptor*)reply {
    (void)reply;
    NSString* link = [[event paramDescriptorForKeyword:keyDirectObject] stringValue];
    const std::string code = link ? jamzero::desktop::presetCodeOfLink([link UTF8String]) : std::string();
    if (!code.empty() && opened) opened(code);
    [NSApp activateIgnoringOtherApps:YES];
}
@end

namespace jamzero::desktop {

void onPresetLink(std::function<void(const std::string&)> open) {
    opened = std::move(open);
    if (!links) links = [[JamZeroLinks alloc] init];
    NSAppleEventManager* events = [NSAppleEventManager sharedAppleEventManager];
    if (opened) [events setEventHandler:links andSelector:@selector(open:reply:) forEventClass:kInternetEventClass andEventID:kAEGetURL];
    else [events removeEventHandlerForEventClass:kInternetEventClass andEventID:kAEGetURL];
}

}  // namespace jamzero::desktop
