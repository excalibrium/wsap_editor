#import <AppKit/AppKit.h>
#include <yasl/yasl.h>

static NSWindow *native_window(yasl_surface *surface)
{
    struct yasl_native native;
    return surface && !yasl_surface_get_native(surface, &native)
        ? (__bridge NSWindow *)native.ns_window : nil;
}

void wsap_macos_raise_window(yasl_surface *surface)
{
    NSWindow *window = native_window(surface);
    if (window && !window.isKeyWindow) [window makeKeyAndOrderFront:nil];
}

void wsap_macos_order_tool(yasl_surface *surface, yasl_surface *workspace, bool behind_modal)
{
    NSWindow *tool = native_window(surface);
    NSWindow *editor = native_window(workspace);
    if (!tool || !editor) return;
    tool.level = behind_modal ? NSNormalWindowLevel : NSFloatingWindowLevel;
    if (behind_modal && editor.isVisible) {
        [tool orderWindow:NSWindowBelow relativeTo:editor.windowNumber];
        if (NSApp.isActive && !editor.isKeyWindow) [editor makeKeyAndOrderFront:nil];
    }
}

void wsap_macos_tool_window(yasl_surface *surface, bool place, int x, int y)
{
    NSWindow *window = native_window(surface);
    if (!window) return;
    window.contentMinSize = NSMakeSize(252, 160);
    window.tabbingMode = NSWindowTabbingModeDisallowed;
    window.level = NSFloatingWindowLevel;
    window.hidesOnDeactivate = YES;
    if (place) {
        NSScreen *first = NSScreen.screens.firstObject;
        NSPoint top = NSMakePoint(x, (first ? NSMaxY(first.frame) : 0) - y);
        NSScreen *screen = window.screen ?: NSScreen.mainScreen;
        for (NSScreen *s in NSScreen.screens) {
            if (NSPointInRect(top, s.frame)) {
                screen = s;
                break;
            }
        }
        /* Keep the grip reachable after a display is disconnected. */
        if (screen) {
            NSRect area = screen.visibleFrame;
            top.x = MAX(NSMinX(area), MIN(top.x, NSMaxX(area) - window.frame.size.width));
            top.y = MIN(NSMaxY(area), MAX(top.y, NSMinY(area) + window.frame.size.height));
        }
        [window setFrameTopLeftPoint:top];
    }
    if (!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
        window.alphaValue = 0;
        [NSAnimationContext beginGrouping];
        NSAnimationContext.currentContext.duration = 0.15;
        [[window animator] setAlphaValue:1.0];
        [NSAnimationContext endGrouping];
    }
}

/* The editor owns capture, so AppKit's modal system move must not take over.
 * Follow the live desktop pointer without waiting for an animation to catch up. */
bool wsap_macos_drag_window(yasl_surface *surface, double x, double y)
{
    if (!(NSEvent.pressedMouseButtons & 1)) return false;
    NSWindow *window = native_window(surface);
    if (!window || window.styleMask & NSWindowStyleMaskFullScreen) return false;
    NSPoint point = NSEvent.mouseLocation;
    point.x -= x;
    point.y += y;
    if (window.alphaValue != 0.4) window.alphaValue = 0.4;
    [window setFrameTopLeftPoint:point];
    return true;
}

void wsap_macos_finish_drag(yasl_surface *surface)
{
    NSWindow *window = native_window(surface);
    if (!window) return;
    [NSAnimationContext beginGrouping];
    NSAnimationContext.currentContext.duration =
        NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion ? 0 : 0.12;
    [[window animator] setAlphaValue:1];
    [NSAnimationContext endGrouping];
}
