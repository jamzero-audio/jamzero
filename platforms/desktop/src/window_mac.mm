#import <Cocoa/Cocoa.h>

namespace audionode::desktop {

// Pixels per point where an NSView will be shown: its window's, else the main screen's (a host often hands over its view
// before putting it in a window)
double backingScaleOf(void* nsView) {
    NSView* view = (__bridge NSView*)nsView;
    if (view.window) return view.window.backingScaleFactor;
    NSScreen* screen = [NSScreen mainScreen];
    return screen ? screen.backingScaleFactor : 1.0;
}

}  // namespace audionode::desktop
