/*
Copyright (C) 2007-2008 Kristian Duske

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
#import "AppController.h"
#import "QSSDockMenuContent.h"
#import <ApplicationServices/ApplicationServices.h>
#import <IOKit/hid/IOHIDLib.h>
#import <IOKit/hid/IOHIDUsageTables.h>
#import <IOKit/hidsystem/IOHIDLib.h>
#import <SDL3/SDL.h>
#import "SDLMain.h"

NSString *FQPrefCommandLineKey = @"CommandLine";
static NSString *QSSPrefLastModKey = @"LastMod";
static NSString *QSSPrefPendingRawMouseKey = @"PendingRawMouseInput";
/* 2 is raw input; see in_sdl.c. */
static NSString *QSSRawMouseCvar = @"in_disablemacosxmouseaccel";
static NSString *QSSPrefWarnBeforeQuittingKey = @"WarnBeforeQuitting";
static const NSTimeInterval QSSCommandQHoldDuration = 1.0;
static const NSTimeInterval QSSQuitHoldCancelledDisplayDuration = 1.0;
static const NSTimeInterval QSSQuitHoldCompletionDisplayDuration = 0.08;
/* Half-size point measurements from the supplied 2x Retina reference. */
static const CGFloat QSSQuitHoldOverlayWidth = 356.0f;
static const CGFloat QSSQuitHoldOverlayHeight = 72.0f;
static const CGFloat QSSQuitHoldCornerRadius = 12.0f;

@interface QSSQuitHoldOverlayView : NSView
{
    CGFloat progress;
}
- (void)setProgress:(CGFloat)value;
@end

@implementation QSSQuitHoldOverlayView

- (BOOL)isOpaque
{
    return NO;
}

- (void)setProgress:(CGFloat)value
{
    progress = MAX(0.0f, MIN(1.0f, value));
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect
{
    NSRect bounds = [self bounds];
    NSBezierPath *background;
    NSBezierPath *borderPath;
    NSString *text = @"Hold \u2318Q to Quit";
    NSDictionary *attributes;
    NSSize textSize;
    NSPoint textOrigin;
    NSRect borderBounds;
    CGFloat radius;
    CGFloat perimeter;
    CGFloat dashPattern[2];
    CGFloat progressAlpha;
    CGFloat glowAlpha;
    NSShadow *progressShadow;

    (void)dirtyRect;
    background = [NSBezierPath bezierPathWithRoundedRect:bounds
                                                 xRadius:QSSQuitHoldCornerRadius
                                                 yRadius:QSSQuitHoldCornerRadius];
    [[NSColor colorWithCalibratedWhite:0.16f alpha:0.75f] setFill];
    [background fill];

    /* The outline is a clockwise progress indicator for the hold duration. */
    borderBounds = NSInsetRect(bounds, 1.5f, 1.5f);
    radius = QSSQuitHoldCornerRadius - 1.5f;
    perimeter = 2.0f * (borderBounds.size.width - 2.0f * radius) +
                2.0f * (borderBounds.size.height - 2.0f * radius) +
                2.0f * (CGFloat)M_PI * radius;
    borderPath = [NSBezierPath bezierPath];
    [borderPath moveToPoint:NSMakePoint(NSMidX(borderBounds), NSMaxY(borderBounds))];
    [borderPath lineToPoint:NSMakePoint(NSMaxX(borderBounds) - radius, NSMaxY(borderBounds))];
    [borderPath appendBezierPathWithArcWithCenter:NSMakePoint(NSMaxX(borderBounds) - radius,
                                                               NSMaxY(borderBounds) - radius)
                                           radius:radius startAngle:90.0f endAngle:0.0f clockwise:YES];
    [borderPath lineToPoint:NSMakePoint(NSMaxX(borderBounds), NSMinY(borderBounds) + radius)];
    [borderPath appendBezierPathWithArcWithCenter:NSMakePoint(NSMaxX(borderBounds) - radius,
                                                               NSMinY(borderBounds) + radius)
                                           radius:radius startAngle:0.0f endAngle:-90.0f clockwise:YES];
    [borderPath lineToPoint:NSMakePoint(NSMinX(borderBounds) + radius, NSMinY(borderBounds))];
    [borderPath appendBezierPathWithArcWithCenter:NSMakePoint(NSMinX(borderBounds) + radius,
                                                               NSMinY(borderBounds) + radius)
                                           radius:radius startAngle:-90.0f endAngle:-180.0f clockwise:YES];
    [borderPath lineToPoint:NSMakePoint(NSMinX(borderBounds), NSMaxY(borderBounds) - radius)];
    [borderPath appendBezierPathWithArcWithCenter:NSMakePoint(NSMinX(borderBounds) + radius,
                                                               NSMaxY(borderBounds) - radius)
                                           radius:radius startAngle:180.0f endAngle:90.0f clockwise:YES];
    [borderPath lineToPoint:NSMakePoint(NSMidX(borderBounds), NSMaxY(borderBounds))];
    [borderPath setLineWidth:1.0f];
    [borderPath setLineCapStyle:NSLineCapStyleRound];
    [[NSColor colorWithCalibratedWhite:1.0f alpha:0.16f] setStroke];
    [borderPath stroke];

    if (progress > 0.0f) {
        progressAlpha = progress >= 1.0f ? 1.0f : 0.66f;
        glowAlpha = progress >= 1.0f ? 0.42f : 0.21f;
        dashPattern[0] = MAX(0.01f, perimeter * progress);
        dashPattern[1] = perimeter;
        [borderPath setLineDash:dashPattern count:2 phase:0.0f];
        progressShadow = [[[NSShadow alloc] init] autorelease];
        [progressShadow setShadowOffset:NSZeroSize];
        [progressShadow setShadowBlurRadius:2.5f];
        [progressShadow setShadowColor:[NSColor colorWithCalibratedWhite:1.0f alpha:0.22f]];
        [NSGraphicsContext saveGraphicsState];
        [progressShadow set];
        [borderPath setLineWidth:3.0f];
        [[NSColor colorWithCalibratedWhite:1.0f alpha:glowAlpha] setStroke];
        [borderPath stroke];
        [NSGraphicsContext restoreGraphicsState];
        [borderPath setLineWidth:2.0f];
        [[NSColor colorWithCalibratedWhite:1.0f alpha:progressAlpha] setStroke];
        [borderPath stroke];
    }

    attributes = [NSDictionary dictionaryWithObjectsAndKeys:
        [NSFont boldSystemFontOfSize:24.0f], NSFontAttributeName,
        [NSColor whiteColor], NSForegroundColorAttributeName,
        nil];
    textSize = [text sizeWithAttributes:attributes];
    textOrigin = NSMakePoint(NSMidX(bounds) - textSize.width * 0.5f,
                             NSMidY(bounds) - textSize.height * 0.5f);
    [text drawAtPoint:textOrigin withAttributes:attributes];
}

@end

#ifndef MAC_OS_X_VERSION_10_13
#define NSControlStateValueOff NSOffState
#define NSControlStateValueOn NSOnState
#endif

typedef struct {
    CGRect frame;
    CGRect visibleFrame;
    BOOL valid;
} QSSSystemSettingsWindowSnapshot;

static const CGFloat QSSRawMouseOverlayWidth = 530.0f;
static const CGFloat QSSRawMouseOverlayHeight = 109.0f;
static const CGFloat QSSLauncherWindowWidth = 480.0f;
static const CGFloat QSSLauncherInset = 24.0f;
static const CGFloat QSSLauncherPopUpWidth = 260.0f;
static const NSUInteger QSSLauncherRecentServerLimit = 10;
static const CGFloat QSSShortcutTableRightGutter = 18.0f;

extern void Cbuf_AddText (const char *text); /* engine command buffer (cmd.c) */
extern int Host_ShouldConfirmQuitShortcut (void);
extern void IN_RestoreConsoleKey (int down);
extern void Host_QueueConfirmedQuit (void);

/*
 * Gatekeeper may launch a quarantined application from a randomized
 * AppTranslocation directory instead of the place where the user installed
 * it. QSS-M keeps its game data beside the application bundle, so every path
 * derived from NSBundle's translocated URL would otherwise point at the
 * read-only container and make the engine report that its data is missing.
 *
 * SecTranslocateCreateOriginalPathForURL is present on systems that support
 * App Translocation but is not exposed by the public SDK. Resolve it at
 * runtime to avoid a hard reference to private Security.framework SPI.
 */
static NSURL *QSSHostAppBundleURL(void)
{
    static NSURL *originalBundleURL;

    if (!originalBundleURL)
        originalBundleURL = [QSSOriginalApplicationURL([[NSBundle mainBundle] bundleURL],
                                                       @"QSS-M") copy];

    return originalBundleURL;
}

static NSURL *QSSGameFolderURL(void)
{
    return [QSSHostAppBundleURL() URLByDeletingLastPathComponent];
}

static NSString *QSSHostAppExecutablePath(void)
{
    static NSString *executablePath;

    if (!executablePath) {
        NSBundle *hostBundle = [NSBundle bundleWithURL:QSSHostAppBundleURL()];
        NSString *candidatePath = [hostBundle executablePath];

        if (candidatePath && [[NSFileManager defaultManager] isExecutableFileAtPath:candidatePath])
            executablePath = [candidatePath copy];
        else
            NSLog(@"QSS-M: unable to find the executable in application bundle %@",
                  QSSHostAppBundleURL());
    }

    return executablePath;
}

static void QSSLaunchNewInstance(void)
{
    NSURL *applicationURL = QSSHostAppBundleURL();
    NSError *error = nil;

    if (!applicationURL)
        return;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    /* Deprecated launch API, kept until it is migrated to NSWorkspaceOpenConfiguration. */
    if (![[NSWorkspace sharedWorkspace] launchApplicationAtURL:applicationURL
                                                       options:(NSWorkspaceLaunchDefault | NSWorkspaceLaunchNewInstance)
                                                 configuration:@{
                                                     NSWorkspaceLaunchConfigurationArguments : @[ @"-nolauncher" ]
                                                 }
                                                         error:&error])
        NSLog(@"QSS-M: unable to launch new instance: %@", error);
#pragma clang diagnostic pop
}

/* A row without insert starts a new submenu of the "+" menu. */
typedef struct {
    NSString *title;
    NSString *insert;
} QSSPresetArgumentEntry;

static QSSPresetArgumentEntry QSSPresetArgumentEntries[] = {
    { @"Startup", nil },
    { @"-condebug (log console to file)", @"-condebug" },
    { @"-safe (disable optional subsystems)", @"-safe" },
    { @"-nohome (ignore ~/.quakespasm)", @"-nohome" },
    { @"-fitz (FitzQuake emulation)", @"-fitz" },
    { @"-qmenu (classic menu)", @"-qmenu" },
    { @"+map <mapname>", @"+map " },
    { @"+skill <0-3>", @"+skill " },
    { @"+name <playername>", @"+name " },
    { @"+connect <address>", @"+connect " },
    { @"+exec <cfg>", @"+exec " },
    { @"+developer 1", @"+developer 1" },
    { @"Game Files", nil },
    { @"-game <gamedir>", @"-game " },
    { @"-basegame <gamedir>", @"-basegame " },
    { @"-basedir <path>", @"-basedir " },
    { @"-rogue (Dissolution of Eternity)", @"-rogue" },
    { @"-hipnotic (Scourge of Armagon)", @"-hipnotic" },
    { @"-quoth", @"-quoth" },
    { @"-nowildpaks (disable wildcard pak loading)", @"-nowildpaks" },
    { @"Video", nil },
    { @"-window (windowed)", @"-window" },
    { @"-fullscreen", @"-fullscreen" },
    { @"-current (use current display mode)", @"-current" },
    { @"-width <pixels>", @"-width " },
    { @"-height <pixels>", @"-height " },
    { @"-bpp <bits>", @"-bpp " },
    { @"-refreshrate <hz>", @"-refreshrate " },
    { @"-fsaa <samples>", @"-fsaa " },
    { @"-particles <count>", @"-particles " },
    { @"-novbo (disable VBOs)", @"-novbo" },
    { @"-nomtex (disable multitexture)", @"-nomtex" },
    { @"-nocombine (disable combine)", @"-nocombine" },
    { @"-noadd (disable additive blends)", @"-noadd" },
    { @"-notexturenpot (no NPOT textures)", @"-notexturenpot" },
    { @"-noglsl (disable GLSL)", @"-noglsl" },
    { @"-noglslgamma (disable GLSL gamma)", @"-noglslgamma" },
    { @"-noglslalias (disable GLSL alias)", @"-noglslalias" },
    { @"-nopackedpixels", @"-nopackedpixels" },
    { @"-nowarpmipmaps", @"-nowarpmipmaps" },
    { @"Sound", nil },
    { @"-nosound (disable sound)", @"-nosound" },
    { @"-noextmusic (disable external music)", @"-noextmusic" },
    { @"-sndspeed <hz>", @"-sndspeed " },
    { @"-mixspeed <hz>", @"-mixspeed " },
    { @"-nocdaudio (disable CD audio)", @"-nocdaudio" },
    { @"-cddev <device>", @"-cddev " },
    { @"Input", nil },
    { @"-nojoy (disable joystick)", @"-nojoy" },
    { @"-nomouse (disable mouse)", @"-nomouse" },
    { @"Network", nil },
    { @"-dedicated (dedicated server)", @"-dedicated" },
    { @"-listen (listen server)", @"-listen" },
    { @"-protocol <15|666|999>", @"-protocol " },
    { @"-port <port>", @"-port " },
    { @"-udpport <port>", @"-udpport " },
    { @"-ip <address>", @"-ip " },
    { @"-ip6 <address>", @"-ip6 " },
    { @"-nolan (disable LAN broadcast)", @"-nolan" },
    { @"-noudp (disable UDP)", @"-noudp" },
    { @"-noudp4 (disable IPv4 UDP)", @"-noudp4" },
    { @"-noudp6 (disable IPv6 UDP)", @"-noudp6" },
    { @"-useice (enable ICE networking)", @"-useice" },
    { @"-noice (disable ICE networking)", @"-noice" },
    { @"-privkey <file>", @"-privkey " },
    { @"-pubkey <file>", @"-pubkey " },
    { @"-certhost <host>", @"-certhost " },
    { @"Memory", nil },
    { @"-heapsize <kb> (engine heap)", @"-heapsize " },
    { @"-mem <mb> (engine heap)", @"-mem " },
    { @"-zone <kb>", @"-zone " },
    { @"-minmemory", @"-minmemory" },
    { @"-consize <kb> (console buffer)", @"-consize " },
};

static NSString * const QSSShortcutRowHeaderKey = @"header";
static NSString * const QSSShortcutRowTitleKey = @"title";
static NSString * const QSSShortcutRowActionKey = @"action";
static NSString * const QSSShortcutRowKeysKey = @"keys";
static NSString * const QSSShortcutRowSearchKey = @"search";
static NSString * const QSSShortcutActionColumnIdentifier = @"action";
static NSString * const QSSShortcutKeysColumnIdentifier = @"keys";

static NSDictionary *QSSKeyboardShortcutHeader(NSString *title)
{
    return @{
        QSSShortcutRowHeaderKey: [NSNumber numberWithBool:YES],
        QSSShortcutRowTitleKey: title,
        QSSShortcutRowSearchKey: [title lowercaseString]
    };
}

static NSDictionary *QSSKeyboardShortcutItem(NSString *category, NSString *action, NSString *keys)
{
    NSString *search = [[NSString stringWithFormat:@"%@ %@ %@", category, action, keys] lowercaseString];

    return @{
        QSSShortcutRowHeaderKey: [NSNumber numberWithBool:NO],
        QSSShortcutRowActionKey: action,
        QSSShortcutRowKeysKey: keys,
        QSSShortcutRowSearchKey: search
    };
}

static NSString *QSSLaunchOptionsDefaultHelperText(void)
{
    return @"Tab completes a switch. Click + to browse them all.";
}

static NSColor *QSSResolvedSystemColor(NSColor *color, NSWindow *window, NSColor *fallback)
{
    NSColor *resolved;

    if (!color)
        return fallback;

    if (@available(macOS 10.14, *)) {
        NSAppearance *appearance = window ? [window effectiveAppearance] : [NSAppearance currentAppearance];
        if (!appearance)
            appearance = [NSApp appearance];
        if (appearance) {
            __block NSColor *resolvedInAppearance = nil;
            if (@available(macOS 11.0, *)) {
                [appearance performAsCurrentDrawingAppearance:^{
                    resolvedInAppearance = [[color colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]] retain];
                }];
            } else {
                NSAppearance *previousAppearance = [NSAppearance currentAppearance];
                [NSAppearance setCurrentAppearance:appearance];
                resolvedInAppearance = [[color colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]] retain];
                [NSAppearance setCurrentAppearance:previousAppearance];
            }
            if (resolvedInAppearance)
                return [resolvedInAppearance autorelease];
        }
    }

    resolved = [color colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]];
    return resolved ? resolved : fallback;
}

static NSColor *QSSSystemColorWithAlpha(NSColor *color, NSWindow *window, NSColor *fallback, CGFloat alpha)
{
    NSColor *resolved = QSSResolvedSystemColor(color, window, fallback);
    return [resolved colorWithAlphaComponent:alpha];
}

static BOOL QSSWindowUsesDarkAppearance(NSWindow *window)
{
    if (@available(macOS 10.14, *)) {
        NSAppearance *appearance = window ? [window effectiveAppearance] : [NSAppearance currentAppearance];
        NSString *match;

        if (!appearance)
            appearance = [NSApp appearance];
        if (!appearance)
            return NO;

        match = [appearance bestMatchFromAppearancesWithNames:
                 @[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
        return [match isEqualToString:NSAppearanceNameDarkAqua];
    }

    return NO;
}

static NSColor *QSSSeparatorColorForWindow(NSWindow *window)
{
    if (QSSWindowUsesDarkAppearance(window))
        return [NSColor colorWithCalibratedWhite:0.70f alpha:0.12f];

    return [NSColor colorWithCalibratedWhite:0.0f alpha:0.14f];
}

static NSColor *QSSAboutLinkColor(void)
{
    return [NSColor colorWithSRGBRed:139.0f/255.0f green:95.0f/255.0f blue:71.0f/255.0f alpha:1.0f];
}

static NSColor *QSSShortcutPillFillColorForWindow(NSWindow *window)
{
    if (QSSWindowUsesDarkAppearance(window))
        return [NSColor colorWithCalibratedWhite:1.0f alpha:0.11f];

    return [NSColor colorWithCalibratedWhite:0.0f alpha:0.08f];
}

static NSColor *QSSShortcutPillTextColorForWindow(NSWindow *window)
{
    return QSSSystemColorWithAlpha([NSColor labelColor], window,
        [NSColor colorWithCalibratedWhite:0.16f alpha:1.0f], 0.82f);
}

static NSString *QSSTrimmedShortcutToken(NSString *token)
{
    return [token stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

static NSString *QSSDisplayShortcutToken(NSString *token)
{
    NSString *trimmed = QSSTrimmedShortcutToken(token);
    NSArray *parts = [trimmed componentsSeparatedByString:@"+"];
    NSMutableArray *keyParts = [NSMutableArray array];
    BOOL hasCommand = NO;
    BOOL hasControl = NO;
    BOOL hasOption = NO;
    BOOL hasShift = NO;

    if ([trimmed caseInsensitiveCompare:@"Alt/Option"] == NSOrderedSame)
        return @"⌥";

    for (NSString *rawPart in parts) {
        NSString *part = QSSTrimmedShortcutToken(rawPart);

        if ([part caseInsensitiveCompare:@"Cmd"] == NSOrderedSame ||
            [part caseInsensitiveCompare:@"Command"] == NSOrderedSame) {
            hasCommand = YES;
        } else if ([part caseInsensitiveCompare:@"Ctrl"] == NSOrderedSame ||
                   [part caseInsensitiveCompare:@"Control"] == NSOrderedSame) {
            hasControl = YES;
        } else if ([part caseInsensitiveCompare:@"Option"] == NSOrderedSame ||
                   [part caseInsensitiveCompare:@"Alt"] == NSOrderedSame) {
            hasOption = YES;
        } else if ([part caseInsensitiveCompare:@"Shift"] == NSOrderedSame) {
            hasShift = YES;
        } else if ([part length] > 0) {
            [keyParts addObject:part];
        }
    }

    if (!hasCommand && !hasControl && !hasOption && !hasShift)
        return trimmed;

    NSMutableString *display = [NSMutableString string];
    if (hasControl)
        [display appendString:@"⌃"];
    if (hasOption)
        [display appendString:@"⌥"];
    if (hasShift)
        [display appendString:@"⇧"];
    if (hasCommand)
        [display appendString:@"⌘"];
    [display appendString:[keyParts componentsJoinedByString:@"+"]];
    return display;
}

static NSString *QSSShortcutDedupeSignature(NSString *token, BOOL *commandOnly, BOOL *controlOnly)
{
    NSString *trimmed = QSSTrimmedShortcutToken(token);
    NSArray *parts = [trimmed componentsSeparatedByString:@"+"];
    NSMutableArray *signatureParts = [NSMutableArray array];
    NSMutableArray *keyParts = [NSMutableArray array];
    BOOL hasCommand = NO;
    BOOL hasControl = NO;
    BOOL hasOption = NO;
    BOOL hasShift = NO;

    for (NSString *rawPart in parts) {
        NSString *part = QSSTrimmedShortcutToken(rawPart);

        if ([part caseInsensitiveCompare:@"Cmd"] == NSOrderedSame ||
            [part caseInsensitiveCompare:@"Command"] == NSOrderedSame) {
            hasCommand = YES;
        } else if ([part caseInsensitiveCompare:@"Ctrl"] == NSOrderedSame ||
                   [part caseInsensitiveCompare:@"Control"] == NSOrderedSame) {
            hasControl = YES;
        } else if ([part caseInsensitiveCompare:@"Option"] == NSOrderedSame ||
                   [part caseInsensitiveCompare:@"Alt"] == NSOrderedSame) {
            hasOption = YES;
        } else if ([part caseInsensitiveCompare:@"Shift"] == NSOrderedSame) {
            hasShift = YES;
        } else if ([part length] > 0) {
            [keyParts addObject:[part lowercaseString]];
        }
    }

    if (commandOnly)
        *commandOnly = hasCommand && !hasControl;
    if (controlOnly)
        *controlOnly = hasControl && !hasCommand;

    if (!hasCommand && !hasControl)
        return nil;

    if (hasOption)
        [signatureParts addObject:@"option"];
    if (hasShift)
        [signatureParts addObject:@"shift"];
    [signatureParts addObjectsFromArray:keyParts];
    return [signatureParts componentsJoinedByString:@"+"];
}

static NSArray *QSSDisplayShortcutTokensForKeys(NSString *keys)
{
    NSArray *parts = [keys componentsSeparatedByString:@" / "];
    NSMutableArray *tokens = [NSMutableArray array];
    NSMutableSet *commandSignatures = [NSMutableSet set];

    for (NSString *part in parts) {
        BOOL commandOnly = NO;
        NSString *signature = QSSShortcutDedupeSignature(part, &commandOnly, NULL);

        if (commandOnly && [signature length] > 0)
            [commandSignatures addObject:signature];
    }

    for (NSString *part in parts) {
        BOOL controlOnly = NO;
        NSString *signature = QSSShortcutDedupeSignature(part, NULL, &controlOnly);
        NSString *display;

        if (controlOnly && [signature length] > 0 && [commandSignatures containsObject:signature])
            continue;

        display = QSSDisplayShortcutToken(part);
        if ([display length] > 0)
            [tokens addObject:display];
    }

    return tokens;
}

static IOHIDAccessType QSSInputMonitoringAccessType(void)
{
    if (@available(macOS 10.15, *))
        return IOHIDCheckAccess(kIOHIDRequestTypeListenEvent);
    return kIOHIDAccessTypeGranted;
}

static BOOL QSSCanOpenHIDMouseInput(void)
{
    IOHIDManagerRef manager = NULL;
    CFMutableDictionaryRef mice = NULL;
    CFNumberRef pageRef = NULL;
    CFNumberRef usageRef = NULL;
    UInt32 page = kHIDPage_GenericDesktop;
    UInt32 usage = kHIDUsage_GD_Mouse;
    IOReturn ret;
    BOOL granted = NO;

    manager = IOHIDManagerCreate(kCFAllocatorSystemDefault, kIOHIDOptionsTypeNone);
    if (!manager)
        goto cleanup;

    mice = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!mice)
        goto cleanup;

    pageRef = CFNumberCreate(kCFAllocatorSystemDefault, kCFNumberIntType, &page);
    usageRef = CFNumberCreate(kCFAllocatorSystemDefault, kCFNumberIntType, &usage);
    if (!pageRef || !usageRef)
        goto cleanup;

    CFDictionarySetValue(mice, CFSTR(kIOHIDDeviceUsagePageKey), pageRef);
    CFDictionarySetValue(mice, CFSTR(kIOHIDDeviceUsageKey), usageRef);
    IOHIDManagerSetDeviceMatching(manager, mice);

    ret = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    granted = (ret == kIOReturnSuccess);
    if (granted)
        IOHIDManagerClose(manager, kIOHIDOptionsTypeNone);

cleanup:
    if (pageRef)
        CFRelease(pageRef);
    if (usageRef)
        CFRelease(usageRef);
    if (mice)
        CFRelease(mice);
    if (manager)
        CFRelease(manager);

    return granted;
}

static BOOL QSSInputMonitoringIsGranted(void)
{
    if (QSSInputMonitoringAccessType() == kIOHIDAccessTypeGranted)
        return YES;

    if (@available(macOS 10.15, *))
    {
        if (CGPreflightListenEventAccess())
            return YES;
    }

    if (QSSCanOpenHIDMouseInput())
        return YES;

    return NO;
}

static NSURL *QSSInputMonitoringSettingsURL(void)
{
    NSString *settingsPath;

    if (@available(macOS 13.0, *))
        settingsPath = @"x-apple.systempreferences:com.apple.settings.PrivacySecurity.extension?Privacy_ListenEvent";
    else
        settingsPath = @"x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent";

    return [NSURL URLWithString:settingsPath];
}

static BOOL QSSOpenInputMonitoringSettings(void)
{
    NSURL *settingsURL = QSSInputMonitoringSettingsURL();

    if (settingsURL && [[NSWorkspace sharedWorkspace] openURL:settingsURL])
        return YES;

    settingsURL = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent"];
    if (settingsURL && [[NSWorkspace sharedWorkspace] openURL:settingsURL])
        return YES;

    return NO;
}

static BOOL QSSIsSystemSettingsOwnerName(NSString *ownerName)
{
    return [ownerName isEqualToString:@"System Settings"] ||
        [ownerName isEqualToString:@"System Preferences"];
}

static BOOL QSSFrontmostAppIsSystemSettings(void)
{
    NSRunningApplication *frontmostApp = [[NSWorkspace sharedWorkspace] frontmostApplication];
    NSString *bundleIdentifier = [frontmostApp bundleIdentifier];
    NSString *localizedName = [frontmostApp localizedName];

    if ([bundleIdentifier isEqualToString:@"com.apple.systempreferences"] ||
        [bundleIdentifier isEqualToString:@"com.apple.SystemSettings"])
        return YES;

    return QSSIsSystemSettingsOwnerName(localizedName);
}

static BOOL QSSConvertWindowFrameToAppKit(CGRect cgFrame, CGRect *frame, CGRect *visibleFrame)
{
    NSArray *screens = [NSScreen screens];
    NSScreen *matchedScreen = nil;
    CGRect matchedBounds = CGRectZero;
    CGFloat bestArea = 0.0f;

    for (NSScreen *screen in screens)
    {
        NSNumber *screenNumber = [[screen deviceDescription] objectForKey:@"NSScreenNumber"];
        if (!screenNumber)
            continue;

        CGDirectDisplayID displayID = (CGDirectDisplayID)[screenNumber unsignedIntValue];
        CGRect displayBounds = CGDisplayBounds(displayID);
        CGRect intersection = CGRectIntersection(displayBounds, cgFrame);
        CGFloat area;

        if (CGRectIsNull(intersection) || CGRectIsEmpty(intersection))
            continue;

        area = CGRectGetWidth(intersection) * CGRectGetHeight(intersection);
        if (area > bestArea)
        {
            bestArea = area;
            matchedScreen = screen;
            matchedBounds = displayBounds;
        }
    }

    if (!matchedScreen)
    {
        if (frame)
            *frame = cgFrame;
        if (visibleFrame)
            *visibleFrame = [[NSScreen mainScreen] visibleFrame];
        return YES;
    }

    if (frame)
    {
        CGFloat localX = CGRectGetMinX(cgFrame) - CGRectGetMinX(matchedBounds);
        CGFloat localY = CGRectGetMinY(cgFrame) - CGRectGetMinY(matchedBounds);
        NSRect screenFrame = [matchedScreen frame];

        *frame = CGRectMake(NSMinX(screenFrame) + localX,
            NSMaxY(screenFrame) - localY - CGRectGetHeight(cgFrame),
            CGRectGetWidth(cgFrame), CGRectGetHeight(cgFrame));
    }

    if (visibleFrame)
        *visibleFrame = [matchedScreen visibleFrame];

    return YES;
}

static BOOL QSSCopySystemSettingsWindowSnapshot(QSSSystemSettingsWindowSnapshot *snapshot)
{
    CFArrayRef windowInfoRef;
    NSArray *windowInfo;
    NSDictionary *info;
    CGFloat bestArea = 0.0f;

    if (!snapshot || !QSSFrontmostAppIsSystemSettings())
        return NO;

    snapshot->valid = NO;
    windowInfoRef = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
        kCGNullWindowID);
    if (!windowInfoRef)
        return NO;

    windowInfo = (NSArray *)windowInfoRef;
    for (info in windowInfo)
    {
        NSString *ownerName = [info objectForKey:(id)kCGWindowOwnerName];
        NSNumber *layer = [info objectForKey:(id)kCGWindowLayer];
        NSDictionary *bounds = [info objectForKey:(id)kCGWindowBounds];
        CGRect cgFrame;
        CGRect frame;
        CGRect visibleFrame;
        CGFloat area;

        if (!QSSIsSystemSettingsOwnerName(ownerName))
            continue;
        if ([layer intValue] != 0)
            continue;
        if (![bounds isKindOfClass:[NSDictionary class]])
            continue;
        if (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)bounds, &cgFrame))
            continue;
        if (CGRectGetWidth(cgFrame) <= 320.0f || CGRectGetHeight(cgFrame) <= 240.0f)
            continue;

        QSSConvertWindowFrameToAppKit(cgFrame, &frame, &visibleFrame);
        area = CGRectGetWidth(frame) * CGRectGetHeight(frame);
        if (area <= bestArea)
            continue;

        bestArea = area;
        snapshot->frame = frame;
        snapshot->visibleFrame = visibleFrame;
        snapshot->valid = YES;
    }

    CFRelease(windowInfoRef);
    return snapshot->valid;
}

static NSPoint QSSRawMouseOverlayOrigin(QSSSystemSettingsWindowSnapshot snapshot)
{
    CGFloat sidebarWidth = 170.0f;
    CGFloat contentMinX = NSMinX(snapshot.frame) + sidebarWidth;
    CGFloat contentWidth = MAX(NSWidth(snapshot.frame) - sidebarWidth, QSSRawMouseOverlayWidth);
    CGFloat preferredX = contentMinX + ((contentWidth - QSSRawMouseOverlayWidth) / 2.0f) - 8.0f;
    CGFloat preferredY = NSMinY(snapshot.frame) + 14.0f;
    CGFloat minX = NSMinX(snapshot.visibleFrame) + 8.0f;
    CGFloat maxX = NSMaxX(snapshot.visibleFrame) - QSSRawMouseOverlayWidth - 8.0f;
    CGFloat minY = NSMinY(snapshot.visibleFrame) + 8.0f;
    CGFloat maxY = NSMaxY(snapshot.visibleFrame) - QSSRawMouseOverlayHeight - 8.0f;

    if (maxX < minX)
        maxX = minX;
    if (maxY < minY)
        maxY = minY;

    return NSMakePoint(MIN(MAX(preferredX, minX), maxX),
        MIN(MAX(preferredY, minY), maxY));
}

static NSString *QSSHostAppDisplayName(void)
{
    NSBundle *bundle = [NSBundle mainBundle];
    NSString *displayName = [bundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];

    if (!displayName || [displayName length] == 0)
        displayName = [bundle objectForInfoDictionaryKey:(NSString *)kCFBundleNameKey];
    if (!displayName || [displayName length] == 0)
        displayName = [[[bundle bundleURL] URLByDeletingPathExtension] lastPathComponent];

    return displayName ? displayName : @"QSS-M";
}

static NSImage *QSSHostAppIcon(void)
{
    NSImage *icon = [[NSWorkspace sharedWorkspace] iconForFile:[[QSSHostAppBundleURL() path] stringByStandardizingPath]];
    [icon setSize:NSMakeSize(48.0f, 48.0f)];
    return icon;
}

@interface QSSAppDragSourceView : NSView <NSDraggingSource> {
    NSURL *bundleURL;
    NSString *displayName;
    NSImage *appIcon;
    NSView *rowView;
    void (^successfulDropHandler)(void);
}

- (id)initWithFrame:(NSRect)frameRect
          bundleURL:(NSURL *)appBundleURL
        displayName:(NSString *)appDisplayName
               icon:(NSImage *)icon
   onSuccessfulDrop:(void (^)(void))handler;

@end

@implementation QSSAppDragSourceView

- (id)initWithFrame:(NSRect)frameRect
          bundleURL:(NSURL *)appBundleURL
        displayName:(NSString *)appDisplayName
               icon:(NSImage *)icon
   onSuccessfulDrop:(void (^)(void))handler
{
    NSView *iconChrome;
    NSImageView *iconView;
    NSTextField *label;

    self = [super initWithFrame:frameRect];
    if (!self)
        return nil;

    bundleURL = [appBundleURL retain];
    displayName = [appDisplayName copy];
    appIcon = [icon retain];
    successfulDropHandler = [handler copy];

    [self setAutoresizingMask:(NSViewWidthSizable | NSViewMinYMargin)];
    [self setWantsLayer:YES];

    rowView = [[[NSView alloc] initWithFrame:[self bounds]] autorelease];
    [rowView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
    [rowView setWantsLayer:YES];
    [[rowView layer] setCornerRadius:7.0f];
    [[rowView layer] setBorderWidth:1.0f];
    [[rowView layer] setBorderColor:[QSSSeparatorColorForWindow(nil) CGColor]];
    [[rowView layer] setBackgroundColor:[[NSColor controlBackgroundColor] colorWithAlphaComponent:0.96f].CGColor];
    [self addSubview:rowView];

    iconChrome = [[[NSView alloc] initWithFrame:NSMakeRect(10.0f, 8.0f, 26.0f, 26.0f)] autorelease];
    [iconChrome setWantsLayer:YES];
    [[iconChrome layer] setCornerRadius:6.0f];
    [[iconChrome layer] setBackgroundColor:[[NSColor whiteColor] colorWithAlphaComponent:0.9f].CGColor];
    [iconChrome setAutoresizingMask:NSViewMaxXMargin];
    [rowView addSubview:iconChrome];

    iconView = [[[NSImageView alloc] initWithFrame:NSMakeRect(2.0f, 2.0f, 22.0f, 22.0f)] autorelease];
    [iconView setImage:appIcon];
    [iconView setImageScaling:NSImageScaleProportionallyUpOrDown];
    [iconChrome addSubview:iconView];

    label = [[[NSTextField alloc] initWithFrame:NSMakeRect(47.0f, 11.0f, NSWidth(frameRect) - 59.0f, 20.0f)] autorelease];
    [label setAutoresizingMask:(NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin)];
    [label setBezeled:NO];
    [label setDrawsBackground:NO];
    [label setEditable:NO];
    [label setSelectable:NO];
    [label setFont:[NSFont boldSystemFontOfSize:15.0f]];
    [label setTextColor:[NSColor labelColor]];
    [label setStringValue:displayName];
    [rowView addSubview:label];

    return self;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event
{
    (void)event;
    return YES;
}

- (void)mouseDown:(NSEvent *)event
{
    NSDraggingItem *draggingItem;
    NSDraggingSession *session;

    if (!bundleURL)
        return;

    draggingItem = [[[NSDraggingItem alloc] initWithPasteboardWriter:bundleURL] autorelease];
    [draggingItem setDraggingFrame:[self draggingFrame] contents:[self draggingImage]];

    session = [self beginDraggingSessionWithItems:[NSArray arrayWithObject:draggingItem]
                                            event:event
                                           source:self];
    [session setAnimatesToStartingPositionsOnCancelOrFail:YES];
}

- (NSDragOperation)draggingSession:(NSDraggingSession *)session sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
    (void)session;
    (void)context;
    return NSDragOperationCopy;
}

- (void)draggingSession:(NSDraggingSession *)session willBeginAtPoint:(NSPoint)screenPoint
{
    (void)session;
    (void)screenPoint;
    [rowView setHidden:YES];
}

- (void)draggingSession:(NSDraggingSession *)session endedAtPoint:(NSPoint)screenPoint operation:(NSDragOperation)operation
{
    (void)session;
    (void)screenPoint;

    if (operation == NSDragOperationNone)
        [rowView setHidden:NO];
    else if (successfulDropHandler)
        successfulDropHandler();
}

- (NSRect)draggingFrame
{
    return [self convertRect:[rowView bounds] fromView:rowView];
}

- (NSImage *)draggingImage
{
    NSBitmapImageRep *rep;
    NSImage *image;

    rep = [[[rowView bitmapImageRepForCachingDisplayInRect:[rowView bounds]] retain] autorelease];
    [rowView cacheDisplayInRect:[rowView bounds] toBitmapImageRep:rep];

    image = [[[NSImage alloc] initWithSize:[rowView bounds].size] autorelease];
    [image addRepresentation:rep];
    return image;
}

- (void)dealloc
{
    [bundleURL release];
    [displayName release];
    [appIcon release];
    [successfulDropHandler release];
    [super dealloc];
}

@end

@interface QSSPassthroughTextField : NSTextField
@end

@implementation QSSPassthroughTextField

- (NSView *)hitTest:(NSPoint)point
{
    (void)point;
    return nil;
}

@end

/* Launch options are literal, so nothing may rewrite them while typing. */
@protocol QSSLaunchOptionsDelegate <NSTextFieldDelegate>
- (void)launchOptionsSelectionDidChange;
@end

@interface NSTextField (QSSSelectionForwarding)
- (void)textViewDidChangeSelection:(NSNotification *)notification;
@end

@interface QSSLaunchOptionsTextField : NSTextField
@end

@implementation QSSLaunchOptionsTextField

- (BOOL)becomeFirstResponder
{
    BOOL became = [super becomeFirstResponder];
    NSText *editor = [self currentEditor];

    if ([editor isKindOfClass:[NSTextView class]]) {
        NSTextView *textView = (NSTextView *)editor;

        [textView setAutomaticQuoteSubstitutionEnabled:NO];
        [textView setAutomaticDashSubstitutionEnabled:NO];
        [textView setAutomaticTextReplacementEnabled:NO];
        [textView setAutomaticSpellingCorrectionEnabled:NO];
        [textView setContinuousSpellCheckingEnabled:NO];
    }
    return became;
}

/* The field is its editor's delegate. The completion belongs to the word at
   the caret, so it has to follow the caret as well as the text. */
- (void)textViewDidChangeSelection:(NSNotification *)notification
{
    if ([NSTextField instancesRespondToSelector:_cmd])
        [super textViewDidChangeSelection:notification];
    if ([[self delegate] respondsToSelector:@selector(launchOptionsSelectionDidChange)])
        [(id<QSSLaunchOptionsDelegate>)[self delegate] launchOptionsSelectionDidChange];
}

@end

@interface QSSShortcutHeaderView : NSView {
    NSString *title;
}

- (void)setTitle:(NSString *)newTitle;

@end

@implementation QSSShortcutHeaderView

- (void)setTitle:(NSString *)newTitle
{
    if (title == newTitle || [title isEqualToString:newTitle])
        return;

    [title release];
    title = [newTitle copy];
    [self setNeedsDisplay:YES];
}

- (void)viewDidChangeEffectiveAppearance
{
    if (@available(macOS 10.14, *))
        [super viewDidChangeEffectiveAppearance];
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect
{
    NSDictionary *attributes;
    NSFont *font;
    NSColor *textColor;
    NSSize textSize;
    NSPoint textOrigin;

    (void)dirtyRect;
    if ([title length] == 0)
        return;

    font = [NSFont boldSystemFontOfSize:15.0f];
    textColor = [NSColor labelColor];
    attributes = @{
        NSFontAttributeName: font,
        NSForegroundColorAttributeName: textColor
    };
    textSize = [title sizeWithAttributes:attributes];
    textOrigin.x = 0.0f;
    textOrigin.y = 10.0f;
    if (textOrigin.y + textSize.height > NSHeight([self bounds]))
        textOrigin.y = floorf((float)((NSHeight([self bounds]) - textSize.height) / 2.0f));

    [title drawAtPoint:textOrigin withAttributes:attributes];
}

- (void)dealloc
{
    [title release];
    [super dealloc];
}

@end

@interface QSSShortcutKeysView : NSView {
    NSArray *shortcutTokens;
}

- (void)setShortcutKeysString:(NSString *)keys;

@end

@implementation QSSShortcutKeysView

- (void)setShortcutKeysString:(NSString *)keys
{
    NSArray *tokens = QSSDisplayShortcutTokensForKeys(keys ? keys : @"");

    if ([tokens isEqualToArray:shortcutTokens])
        return;

    [shortcutTokens release];
    shortcutTokens = [tokens copy];
    /* Drawn by hand below, so VoiceOver has to be told what it says. */
    [self setAccessibilityElement:YES];
    [self setAccessibilityRole:NSAccessibilityStaticTextRole];
    [self setAccessibilityLabel:[tokens componentsJoinedByString:@", "]];
    [self setNeedsDisplay:YES];
}

- (void)viewDidChangeEffectiveAppearance
{
    if (@available(macOS 10.14, *))
        [super viewDidChangeEffectiveAppearance];
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect
{
    NSDictionary *attributes;
    NSMutableArray *tokenWidths;
    NSColor *fillColor;
    NSColor *textColor;
    NSFont *font;
    CGFloat totalWidth = 0.0f;
    CGFloat gap = 7.0f;
    CGFloat horizontalPadding = 9.0f;
    CGFloat pillHeight = 22.0f;
    CGFloat x;
    CGFloat y;
    NSRect bounds = [self bounds];

    (void)dirtyRect;
    if ([shortcutTokens count] == 0)
        return;

    font = [NSFont systemFontOfSize:13.0f weight:NSFontWeightMedium];
    fillColor = QSSShortcutPillFillColorForWindow([self window]);
    textColor = QSSShortcutPillTextColorForWindow([self window]);
    attributes = @{
        NSFontAttributeName: font,
        NSForegroundColorAttributeName: textColor
    };

    tokenWidths = [NSMutableArray arrayWithCapacity:[shortcutTokens count]];
    for (NSString *token in shortcutTokens) {
        NSSize textSize = [token sizeWithAttributes:attributes];
        CGFloat width = ceilf((float)textSize.width) + horizontalPadding * 2.0f;

        [tokenWidths addObject:[NSNumber numberWithDouble:width]];
        totalWidth += width;
    }

    totalWidth += gap * ([shortcutTokens count] - 1);
    x = floorf((float)(NSMaxX(bounds) - totalWidth - QSSShortcutTableRightGutter));
    y = floorf((float)(NSMidY(bounds) - pillHeight / 2.0f));

    for (NSUInteger i = 0; i < [shortcutTokens count]; i++) {
        NSString *token = [shortcutTokens objectAtIndex:i];
        CGFloat width = [[tokenWidths objectAtIndex:i] doubleValue];
        NSRect pillRect = NSMakeRect(x, y, width, pillHeight);
        NSSize textSize = [token sizeWithAttributes:attributes];
        NSPoint textOrigin;

        [fillColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:pillRect
                                         xRadius:pillHeight / 2.0f
                                         yRadius:pillHeight / 2.0f] fill];

        textOrigin.x = floorf((float)(NSMidX(pillRect) - textSize.width / 2.0f));
        textOrigin.y = floorf((float)(NSMidY(pillRect) - textSize.height / 2.0f));
        [token drawAtPoint:textOrigin withAttributes:attributes];
        x += width + gap;
    }
}

- (void)dealloc
{
    [shortcutTokens release];
    [super dealloc];
}

@end

@interface AppController ()
- (NSText *)activeArgumentFieldEditor;
- (NSString *)currentArgumentText;
- (void)installQuitKeyMonitor;
- (void)handleCommandQEventDown:(BOOL)down;
- (void)beginQuitHold;
- (void)cancelQuitHold;
- (void)cancelQuitHoldAfterDelay;
- (void)quitHoldDismissTimerFired:(NSTimer *)timer;
- (void)quitHoldTimerFired:(NSTimer *)timer;
- (void)updateQuitHoldProgress:(NSTimer *)timer;
- (void)showQuitHoldOverlay;
- (void)hideQuitHoldOverlay;
- (void)quitNow;
- (void)quitShortcutNow;
- (BOOL)warnBeforeQuittingEnabled;
- (void)hideArgumentCompletionGhost;
- (void)updateArgumentCompletionGhostWithText:(NSString *)text
                                   completion:(NSString *)completion
                                   tokenRange:(NSRange)tokenRange;
- (void)updateArgumentCompletionHint;
- (void)updateAdvancedSummary;
- (NSString *)trimmedArgumentText;
- (void)refreshRawMouseSwitchState;
- (void)stopRawMousePermissionAssistant;
@end

@implementation AppController

+(void) initialize {
    NSMutableDictionary *defaults = [NSMutableDictionary dictionary];

    [defaults setObject:@"" forKey:FQPrefCommandLineKey];
    [defaults setObject:[NSNumber numberWithBool:YES] forKey:QSSPrefWarnBeforeQuittingKey];
    // Repeat held keys instead of opening the accent menu. SDL's press-and-hold
    // hint has no effect here because the launcher creates NSApp before SDL.
    [defaults setObject:[NSNumber numberWithBool:NO] forKey:@"ApplePressAndHoldEnabled"];

    [[NSUserDefaults standardUserDefaults] registerDefaults:defaults];
}

- (id)init {
    self = [super init];
    if (!self)
        return nil;

    arguments = [[QuakeArguments alloc] initWithArguments:gArgv + 1 count:gArgc - 1];
    return self;
}

#pragma mark - Menu configuration

- (NSArray *)keyboardShortcutRows
{
    NSMutableArray *rows;

    if (keyboardShortcutRows)
        return keyboardShortcutRows;

    rows = [NSMutableArray array];

    [rows addObject:QSSKeyboardShortcutHeader(@"App and System")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Show keyboard shortcuts", @"Cmd+/")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Show the launcher", @"Hold Option at launch")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Toggle fullscreen", @"Option+Enter")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Show command history", @"Cmd+Y")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Cancel active download, port probe, or connection", @"Cmd+.")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Paste clipboard file", @"Cmd+V")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Mute or unmute sound", @"Cmd+M")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Increase UI scale", @"Cmd+Shift+Wheel Up")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Decrease UI scale", @"Cmd+Shift+Wheel Down")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Increase volume", @"Option+Shift+Wheel Up")];
    [rows addObject:QSSKeyboardShortcutItem(@"App and System", @"Decrease volume", @"Option+Shift+Wheel Down")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Movement")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Move forward", @"W / Up Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Move backward", @"S / Down Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Move left", @"A / ,")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Move right", @"D / .")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Turn left", @"Left Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Turn right", @"Right Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Strafe", @"Alt/Option")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Run", @"Shift")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Jump / swim up", @"Space / Mouse2 / Left Trigger")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Swim up", @"E")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Swim down", @"C")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Look up", @"Page Down")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Look down", @"Delete")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Center view", @"End")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Mouse look", @"Backslash")];
    [rows addObject:QSSKeyboardShortcutItem(@"Movement", @"Keyboard look", @"Insert")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Combat and Weapons")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Attack", @"Ctrl / Mouse1 / Right Trigger")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Next weapon", @"Slash / Wheel Down / Right Shoulder")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Previous weapon", @"Wheel Up / Left Shoulder")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Axe", @"1")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Shotgun", @"2")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Super Shotgun", @"3")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Nailgun", @"4")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Super Nailgun", @"5")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Grenade Launcher", @"6")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Rocket Launcher", @"7")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Thunderbolt", @"8")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Impulse 0", @"0")];
    [rows addObject:QSSKeyboardShortcutItem(@"Combat and Weapons", @"Weapon wheel", @"Y Button")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Menus and HUD")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Show scores", @"Tab")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Help", @"F1")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Save menu", @"F2")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Load menu", @"F3")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Options menu", @"F4")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Multiplayer menu", @"F5")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Quicksave", @"F6")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Quickload", @"F9")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Quit prompt", @"F10")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Screenshot", @"F12 / Print Screen")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Toggle zoom", @"F11")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Pause", @"Pause")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Main menu", @"Esc")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Larger view", @"+ / =")];
    [rows addObject:QSSKeyboardShortcutItem(@"Menus and HUD", @"Smaller view", @"-")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Console")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Toggle console", @"` / ~")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Force console", @"Shift+Esc")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Autocomplete", @"Tab")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Previous or next command", @"Up Arrow / Down Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Scroll console", @"Page Up / Page Down / Wheel")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Page console scroll", @"Cmd+Page Up / Cmd+Page Down")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Jump to top or bottom", @"Cmd+Home / Cmd+End")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Move cursor by word", @"Cmd+Left / Cmd+Right")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Adjust console height", @"Cmd+Up / Cmd+Down")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Extend selection", @"Shift+Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Delete previous or next word", @"Cmd+Backspace / Cmd+Delete")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Clear line", @"Cmd+U")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Paste text", @"Cmd+V / Shift+Insert")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Select all", @"Cmd+A")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Copy console", @"Cmd+C")];
    [rows addObject:QSSKeyboardShortcutItem(@"Console", @"Abort line", @"Cmd+D")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Chat")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Open chat", @"T")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Send or cancel chat", @"Enter / Esc")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Send chat as team chat", @"Cmd+Enter")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Delete previous word", @"Cmd+Backspace")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Clear message", @"Cmd+U")];
    [rows addObject:QSSKeyboardShortcutItem(@"Chat", @"Paste message", @"Cmd+V")];

    [rows addObject:QSSKeyboardShortcutHeader(@"Demo Playback")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Pause or resume", @"Space")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Increase speed", @"Up Arrow / Shift+.")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Decrease speed", @"Down Arrow / Shift+,")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Rewind or fast-forward", @"Left Arrow / Right Arrow")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Fine rewind or fast-forward", @"Cmd+Left / Cmd+Right")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Single-frame step while paused", @", / .")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Seek to 10-90 percent", @"1-9")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Restart demo", @"0 / Home")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Jump to end", @"End")];
    [rows addObject:QSSKeyboardShortcutItem(@"Demo Playback", @"Jump backward or forward 10 seconds", @"J / L")];

    keyboardShortcutRows = [rows copy];
    return keyboardShortcutRows;
}

- (NSArray *)keyboardShortcutSearchTerms
{
    NSString *text = [[keyboardShortcutsSearchField stringValue] lowercaseString];
    NSArray *parts = [text componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSMutableArray *terms = [NSMutableArray array];

    for (NSString *part in parts) {
        if ([part length] > 0)
            [terms addObject:part];
    }

    return terms;
}

- (BOOL)keyboardShortcutRow:(NSDictionary *)row matchesSearchTerms:(NSArray *)terms
{
    NSString *searchText = [row objectForKey:QSSShortcutRowSearchKey];

    for (NSString *term in terms) {
        if ([searchText rangeOfString:term].location == NSNotFound)
            return NO;
    }

    return YES;
}

- (void)filterKeyboardShortcuts
{
    NSArray *terms = [self keyboardShortcutSearchTerms];
    NSMutableArray *rows = [NSMutableArray array];
    NSDictionary *pendingHeader = nil;

    if ([terms count] == 0) {
        [filteredKeyboardShortcutRows release];
        filteredKeyboardShortcutRows = [[self keyboardShortcutRows] retain];
        [keyboardShortcutsTableView reloadData];
        return;
    }

    for (NSDictionary *row in [self keyboardShortcutRows]) {
        if ([[row objectForKey:QSSShortcutRowHeaderKey] boolValue]) {
            pendingHeader = row;
            continue;
        }

        if ([self keyboardShortcutRow:row matchesSearchTerms:terms]) {
            if (pendingHeader) {
                [rows addObject:pendingHeader];
                pendingHeader = nil;
            }
            [rows addObject:row];
        }
    }

    [filteredKeyboardShortcutRows release];
    filteredKeyboardShortcutRows = [rows copy];
    [keyboardShortcutsTableView reloadData];
}

- (void)configureAboutMenu {
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenuItem *appMenuItem = ([mainMenu numberOfItems] > 0) ? [mainMenu itemAtIndex:0] : nil;
    NSMenu *appMenu = [appMenuItem submenu];
    NSMenuItem *aboutItem = [appMenu itemWithTitle:@"About QSS-M"];
    if (!aboutItem && [appMenu numberOfItems] > 0)
        aboutItem = [appMenu itemAtIndex:0];

    if (aboutItem) {
        NSString *aboutIconPath = [[NSBundle mainBundle] pathForResource:@"QSSAboutMenuIcon"
                                                                     ofType:@"png"];
        NSImage *aboutIcon = [[[NSImage alloc] initWithContentsOfFile:aboutIconPath] autorelease];

        [aboutItem setTitle:@"About QSS-M"];
        [aboutItem setTarget:self];
        [aboutItem setAction:@selector(showAboutPanel:)];
        [aboutItem setEnabled:YES];

        /* Replace macOS's default info glyph with the supplied QSS-M emblem. As a
           template it takes the menu's text color; the file itself is white. */
        [aboutIcon setSize:NSMakeSize(16.0f, 16.0f)];
        [aboutIcon setTemplate:YES];
        [aboutItem setImage:aboutIcon];
    }
}

- (void)configureSettingsMenu
{
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenuItem *appMenuItem = ([mainMenu numberOfItems] > 0) ? [mainMenu itemAtIndex:0] : nil;
    NSMenu *appMenu = [appMenuItem submenu];
    NSMenuItem *settingsItem = [appMenu itemWithTitle:@"Settings…"];

    if (!settingsItem)
        settingsItem = [appMenu itemWithTitle:@"Preferences…"];

    if (settingsItem) {
        [settingsItem setTitle:@"Settings…"];
        [settingsItem setTarget:self];
        [settingsItem setAction:@selector(showSettings:)];
        [settingsItem setKeyEquivalent:@","];
        [settingsItem setKeyEquivalentModifierMask:NSEventModifierFlagCommand];
        [settingsItem setEnabled:YES];
    }
}

- (void)configureHelpMenu
{
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenuItem *helpMenuItem;
    NSMenu *helpMenu;
    NSMenuItem *shortcutsItem;

    if (!mainMenu)
        return;

    helpMenuItem = [mainMenu itemWithTitle:@"Help"];
    if (!helpMenuItem) {
        helpMenuItem = [[[NSMenuItem alloc] initWithTitle:@"Help" action:NULL keyEquivalent:@""] autorelease];
        [mainMenu addItem:helpMenuItem];
    }

    helpMenu = [helpMenuItem submenu];
    if (!helpMenu) {
        helpMenu = [[[NSMenu alloc] initWithTitle:@"Help"] autorelease];
        [helpMenuItem setSubmenu:helpMenu];
    }

    shortcutsItem = [helpMenu itemWithTitle:@"Keyboard Shortcuts…"];
    if (!shortcutsItem) {
        BOOL addSeparator = [helpMenu numberOfItems] > 0 && ![[helpMenu itemAtIndex:0] isSeparatorItem];

        shortcutsItem = [[[NSMenuItem alloc] initWithTitle:@"Keyboard Shortcuts…"
                                                    action:@selector(showKeyboardShortcutsPanel:)
                                             keyEquivalent:@"/"] autorelease];
        [helpMenu insertItem:shortcutsItem atIndex:0];
        if (addSeparator)
            [helpMenu insertItem:[NSMenuItem separatorItem] atIndex:1];
    }

    [shortcutsItem setTarget:self];
    [shortcutsItem setAction:@selector(showKeyboardShortcutsPanel:)];
    [shortcutsItem setKeyEquivalent:@"/"];
    [shortcutsItem setKeyEquivalentModifierMask:NSEventModifierFlagCommand];
    [shortcutsItem setEnabled:YES];
}

- (void)configureQuitMenu {
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenuItem *appMenuItem = ([mainMenu numberOfItems] > 0) ? [mainMenu itemAtIndex:0] : nil;
    NSMenu *appMenu = [appMenuItem submenu];
    NSMenuItem *quitItem = [appMenu itemWithTitle:@"Quit QSS-M"];
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    BOOL warnBeforeQuitting = [defaults boolForKey:QSSPrefWarnBeforeQuittingKey];

    if (!quitItem)
        quitItem = [appMenu itemWithTitle:@"Hold \u2318Q to Quit"];

    if (!quitItem) {
        NSInteger idx = [appMenu indexOfItemWithTarget:nil andAction:@selector(terminate:)];
        if (idx != -1)
            quitItem = [appMenu itemAtIndex:idx];
    }

    if (quitItem) {
        warnBeforeQuittingItem = [appMenu itemWithTitle:@"Warn Before Quitting"];
        if (!warnBeforeQuittingItem) {
            warnBeforeQuittingItem = [[[NSMenuItem alloc] initWithTitle:@"Warn Before Quitting"
                                                                   action:@selector(toggleWarnBeforeQuitting:)
                                                            keyEquivalent:@""] autorelease];
            [appMenu insertItem:warnBeforeQuittingItem atIndex:[appMenu indexOfItem:quitItem]];
        }

        [warnBeforeQuittingItem setTarget:self];
        [warnBeforeQuittingItem setAction:@selector(toggleWarnBeforeQuitting:)];
        [warnBeforeQuittingItem setState:warnBeforeQuitting ? NSControlStateValueOn : NSControlStateValueOff];
        [warnBeforeQuittingItem setEnabled:YES];

        [quitItem setTitle:warnBeforeQuitting ? @"Hold \u2318Q to Quit" : @"Quit QSS-M"];
        [quitItem setTarget:self];
        [quitItem setAction:@selector(cancel:)];
        [quitItem setKeyEquivalent:warnBeforeQuitting ? @"" : @"q"];
        [quitItem setKeyEquivalentModifierMask:warnBeforeQuitting ? 0 : NSEventModifierFlagCommand];
        [quitItem setEnabled:YES];
    }
}

- (BOOL)warnBeforeQuittingEnabled
{
    return [[NSUserDefaults standardUserDefaults] boolForKey:QSSPrefWarnBeforeQuittingKey];
}

- (void)installQuitKeyMonitor
{
    __block AppController *blockSelf = self;

    if (quitKeyMonitor)
        return;

    quitKeyMonitor = [[NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskKeyDown | NSEventMaskKeyUp)
        handler:^NSEvent *(NSEvent *event) {
            NSEventModifierFlags flags;
            NSString *characters;
            BOOL commandQ;

            flags = [event modifierFlags] & NSEventModifierFlagDeviceIndependentFlagsMask;
            characters = [[event charactersIgnoringModifiers] lowercaseString];
            commandQ = ([characters isEqualToString:@"q"] &&
                        (flags & NSEventModifierFlagCommand) != 0 &&
                        (flags & (NSEventModifierFlagShift | NSEventModifierFlagOption |
                                  NSEventModifierFlagControl)) == 0);

            if ([event type] == NSEventTypeKeyDown && commandQ) {
                [blockSelf handleCommandQEventDown:YES];
                /* Do not let the key equivalent or the game see Command-Q. */
                return nil;
            }

            if ([event type] == NSEventTypeKeyUp &&
                blockSelf->quitKeyDown && [characters isEqualToString:@"q"]) {
                [blockSelf handleCommandQEventDown:NO];
                return nil;
            }

            /* Monitors run after SDL has handled the event. Leave modified presses
             * such as Option-` alone, but always pass on the release. */
            if (([event type] == NSEventTypeKeyUp ||
                 (![event isARepeat] &&
                  (flags & (NSEventModifierFlagCommand | NSEventModifierFlagOption |
                            NSEventModifierFlagControl)) == 0)) &&
                [event keyCode] == (KBGetLayoutType(LMGetKbdType()) == kKeyboardISO ? kVK_ISO_Section : kVK_ANSI_Grave))
                IN_RestoreConsoleKey([event type] == NSEventTypeKeyDown);

            return event;
        }] retain];
}

- (void)handleCommandQEventDown:(BOOL)down
{
    if (!down) {
        if (quitKeyDown) {
            quitKeyDown = NO;
            [self cancelQuitHoldAfterDelay];
        }
        return;
    }

    if (![self warnBeforeQuittingEnabled] || !Host_ShouldConfirmQuitShortcut()) {
        [self quitShortcutNow];
        return;
    }

    if (!quitKeyDown) {
        quitKeyDown = YES;
        [self beginQuitHold];
    }
}

void PL_CommandQEvent(int down)
{
    id delegate = [NSApp delegate];

    if ([delegate respondsToSelector:@selector(handleCommandQEventDown:)]) {
        [(AppController *)delegate handleCommandQEventDown:(down != 0)];
        return;
    }

    if (down)
        Host_QueueConfirmedQuit();
}

- (void)beginQuitHold
{
    if (quitHoldTimer)
        return;

    if (quitHoldDismissTimer) {
        [quitHoldDismissTimer invalidate];
        [quitHoldDismissTimer release];
        quitHoldDismissTimer = nil;
    }
    [self showQuitHoldOverlay];
    quitHoldStartedAt = CFAbsoluteTimeGetCurrent();
    [quitHoldOverlayView setProgress:0.0f];
    quitHoldProgressTimer = [[NSTimer scheduledTimerWithTimeInterval:(1.0 / 120.0)
                                                               target:self
                                                             selector:@selector(updateQuitHoldProgress:)
                                                             userInfo:nil
                                                              repeats:YES] retain];
    [quitHoldProgressTimer setTolerance:0.0];
    quitHoldTimer = [[NSTimer scheduledTimerWithTimeInterval:QSSCommandQHoldDuration
                                                       target:self
                                                     selector:@selector(quitHoldTimerFired:)
                                                     userInfo:nil
                                                      repeats:NO] retain];
}

- (void)cancelQuitHold
{
    if (quitHoldTimer) {
        [quitHoldTimer invalidate];
        [quitHoldTimer release];
        quitHoldTimer = nil;
    }
    if (quitHoldProgressTimer) {
        [quitHoldProgressTimer invalidate];
        [quitHoldProgressTimer release];
        quitHoldProgressTimer = nil;
    }
    if (quitHoldDismissTimer) {
        [quitHoldDismissTimer invalidate];
        [quitHoldDismissTimer release];
        quitHoldDismissTimer = nil;
    }
    [quitHoldOverlayView setProgress:0.0f];
    [self hideQuitHoldOverlay];
}

- (void)cancelQuitHoldAfterDelay
{
    if (quitHoldTimer) {
        [quitHoldTimer invalidate];
        [quitHoldTimer release];
        quitHoldTimer = nil;
    }
    if (quitHoldProgressTimer) {
        [quitHoldProgressTimer invalidate];
        [quitHoldProgressTimer release];
        quitHoldProgressTimer = nil;
    }
    [quitHoldOverlayView setProgress:0.0f];
    [quitHoldOverlayView displayIfNeeded];
    if (quitHoldDismissTimer) {
        [quitHoldDismissTimer invalidate];
        [quitHoldDismissTimer release];
    }
    quitHoldDismissTimer = [[NSTimer scheduledTimerWithTimeInterval:QSSQuitHoldCancelledDisplayDuration
                                                              target:self
                                                            selector:@selector(quitHoldDismissTimerFired:)
                                                            userInfo:nil
                                                             repeats:NO] retain];
}

- (void)quitHoldDismissTimerFired:(NSTimer *)timer
{
    (void)timer;

    [quitHoldDismissTimer release];
    quitHoldDismissTimer = nil;
    [quitHoldOverlayView setProgress:0.0f];
    [self hideQuitHoldOverlay];
}

- (void)showQuitHoldOverlay
{
    NSView *overlayView;
    NSWindow *anchorWindow;
    NSScreen *screen;
    NSRect frame;

    if (!quitHoldOverlayWindow) {
        frame = NSMakeRect(0.0f, 0.0f, QSSQuitHoldOverlayWidth, QSSQuitHoldOverlayHeight);
        quitHoldOverlayWindow = [[NSPanel alloc] initWithContentRect:frame
                                                             styleMask:(NSWindowStyleMaskBorderless |
                                                                        NSWindowStyleMaskNonactivatingPanel)
                                                               backing:NSBackingStoreBuffered
                                                                 defer:NO];
        [quitHoldOverlayWindow setOpaque:NO];
        [quitHoldOverlayWindow setBackgroundColor:[NSColor clearColor]];
        [quitHoldOverlayWindow setHasShadow:NO];
        [quitHoldOverlayWindow setFloatingPanel:YES];
        [quitHoldOverlayWindow setHidesOnDeactivate:NO];
        [quitHoldOverlayWindow setIgnoresMouseEvents:YES];
        /* Exclusive fullscreen uses Core Graphics' shielding level. The HUD
           exists only while Command-Q is held, so placing it one level above
           the shield is safe and keeps it visible in every video mode. */
        [quitHoldOverlayWindow setLevel:(NSWindowLevel)(CGShieldingWindowLevel() + 1)];
        [quitHoldOverlayWindow setAnimationBehavior:NSWindowAnimationBehaviorNone];
        [quitHoldOverlayWindow setCollectionBehavior:(NSWindowCollectionBehaviorCanJoinAllSpaces |
                                                       NSWindowCollectionBehaviorFullScreenAuxiliary |
                                                       NSWindowCollectionBehaviorStationary |
                                                       NSWindowCollectionBehaviorIgnoresCycle)];

        /* A fixed alpha view preserves the same translucent appearance over
           the launcher, console, renderer and every fullscreen style. */
        overlayView = [[[QSSQuitHoldOverlayView alloc] initWithFrame:frame] autorelease];
        quitHoldOverlayView = overlayView;
        [overlayView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
        [[quitHoldOverlayWindow contentView] addSubview:overlayView];
    }

    anchorWindow = [NSApp keyWindow];
    if (!anchorWindow)
        anchorWindow = [NSApp mainWindow];
    screen = anchorWindow ? [anchorWindow screen] : [NSScreen mainScreen];
    if (anchorWindow)
        frame = [anchorWindow frame];
    else
        frame = [screen visibleFrame];

    frame.origin.x = NSMidX(frame) - QSSQuitHoldOverlayWidth * 0.5f;
    frame.origin.y = NSMaxY(frame) - QSSQuitHoldOverlayHeight - 72.0f;
    frame.size.width = QSSQuitHoldOverlayWidth;
    frame.size.height = QSSQuitHoldOverlayHeight;
    [quitHoldOverlayWindow setFrame:frame display:NO];
    [quitHoldOverlayWindow orderFrontRegardless];
}

- (void)hideQuitHoldOverlay
{
    if (quitHoldOverlayWindow)
        [quitHoldOverlayWindow orderOut:nil];
}

- (void)quitHoldTimerFired:(NSTimer *)timer
{
    (void)timer;

    [quitHoldTimer release];
    quitHoldTimer = nil;
    [quitHoldProgressTimer invalidate];
    [quitHoldProgressTimer release];
    quitHoldProgressTimer = nil;
    [quitHoldOverlayView setProgress:1.0f];
    [quitHoldOverlayView displayIfNeeded];
    [quitHoldOverlayWindow display];
    [self performSelector:@selector(quitShortcutNow)
               withObject:nil
               afterDelay:QSSQuitHoldCompletionDisplayDuration];
}

- (void)updateQuitHoldProgress:(NSTimer *)timer
{
    CGFloat elapsed;

    (void)timer;
    elapsed = (CGFloat)(CFAbsoluteTimeGetCurrent() - quitHoldStartedAt);
    [quitHoldOverlayView setProgress:elapsed / (CGFloat)QSSCommandQHoldDuration];
}

- (void)toggleWarnBeforeQuitting:(id)sender
{
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    BOOL enabled = ![self warnBeforeQuittingEnabled];

    (void)sender;
    [defaults setBool:enabled forKey:QSSPrefWarnBeforeQuittingKey];
    [defaults synchronize];
    if (!enabled) {
        quitKeyDown = NO;
        [self cancelQuitHold];
    }
    [self configureQuitMenu];
}

- (void)configureFileMenu
{
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenuItem *fileMenuItem;
    NSMenu *fileMenu;
    NSMenuItem *openFolderItem;

    if (!mainMenu)
        return;

    fileMenuItem = [mainMenu itemWithTitle:@"File"];
    if (!fileMenuItem) {
        fileMenuItem = [[[NSMenuItem alloc] initWithTitle:@"File" action:NULL keyEquivalent:@""] autorelease];
        [mainMenu insertItem:fileMenuItem atIndex:MIN(1, [mainMenu numberOfItems])];
    }

    fileMenu = [fileMenuItem submenu];
    if (!fileMenu) {
        fileMenu = [[[NSMenu alloc] initWithTitle:@"File"] autorelease];
        [fileMenuItem setSubmenu:fileMenu];
    }

    [fileMenu removeAllItems];
    openFolderItem = [[[NSMenuItem alloc] initWithTitle:@"Open Quake Folder"
                                                 action:@selector(openQuakeFolder:)
                                          keyEquivalent:@""] autorelease];
    [openFolderItem setTarget:self];
    [openFolderItem setEnabled:YES];
    [fileMenu addItem:openFolderItem];
}

- (void)removeUnusedMenus
{
    NSMenu *mainMenu = [NSApp mainMenu];
    NSArray *titles = @[ @"Format", @"View" ];

    for (NSString *title in titles) {
        NSMenuItem *item = [mainMenu itemWithTitle:title];
        if (item)
            [mainMenu removeItem:item];
    }
}

#pragma mark - Keyboard shortcuts window

- (NSTableCellView *)createShortcutCellWithIdentifier:(NSString *)identifier
{
    NSTableCellView *cell = [[[NSTableCellView alloc] initWithFrame:NSZeroRect] autorelease];
    NSTextField *field = [NSTextField labelWithString:@""];

    [field setFont:[NSFont systemFontOfSize:14.0f]];
    [field setLineBreakMode:NSLineBreakByTruncatingTail];
    [field setTranslatesAutoresizingMaskIntoConstraints:NO];
    [cell setIdentifier:identifier];
    [cell addSubview:field];
    [cell setTextField:field];
    [NSLayoutConstraint activateConstraints:@[
        [[field leadingAnchor] constraintEqualToAnchor:[cell leadingAnchor]],
        [[field trailingAnchor] constraintLessThanOrEqualToAnchor:[cell trailingAnchor]],
        [[field centerYAnchor] constraintEqualToAnchor:[cell centerYAnchor]]
    ]];

    return cell;
}

- (void)layoutKeyboardShortcutsTableColumns
{
    NSScrollView *scrollView = [keyboardShortcutsTableView enclosingScrollView];
    NSTableColumn *actionColumn = [keyboardShortcutsTableView tableColumnWithIdentifier:QSSShortcutActionColumnIdentifier];
    NSTableColumn *keysColumn = [keyboardShortcutsTableView tableColumnWithIdentifier:QSSShortcutKeysColumnIdentifier];
    NSRect tableFrame;
    CGFloat contentWidth;
    CGFloat columnWidth;
    CGFloat intercellWidth;
    CGFloat keysWidth;
    CGFloat actionWidth;

    if (!scrollView || !actionColumn || !keysColumn)
        return;

    contentWidth = floorf((float)NSWidth([[scrollView contentView] bounds]));
    if (contentWidth <= 0.0f)
        return;

    tableFrame = [keyboardShortcutsTableView frame];
    tableFrame.size.width = contentWidth;
    [keyboardShortcutsTableView setFrame:tableFrame];

    intercellWidth = [keyboardShortcutsTableView intercellSpacing].width;
    columnWidth = MAX(1.0f, contentWidth - QSSShortcutTableRightGutter);
    keysWidth = floorf((float)MIN(360.0f, MAX(220.0f, columnWidth * 0.42f)));
    if (keysWidth > columnWidth - 160.0f)
        keysWidth = MAX(120.0f, columnWidth - 160.0f);

    actionWidth = MAX(1.0f, columnWidth - keysWidth - intercellWidth);
    [actionColumn setWidth:actionWidth];
    [keysColumn setWidth:keysWidth];
}

- (void)createKeyboardShortcutsWindowIfNeeded
{
    NSRect frame = NSMakeRect(0.0f, 0.0f, 860.0f, 640.0f);
    NSView *contentView;
    NSTextField *titleField;
    NSScrollView *scrollView;
    NSTableColumn *actionColumn;
    NSTableColumn *keysColumn;

    if (keyboardShortcutsWindow)
        return;

    keyboardShortcutsWindow = [[NSWindow alloc] initWithContentRect:frame
                                                          styleMask:(NSWindowStyleMaskTitled |
                                                                     NSWindowStyleMaskClosable |
                                                                     NSWindowStyleMaskResizable)
                                                            backing:NSBackingStoreBuffered
                                                              defer:NO];
    [keyboardShortcutsWindow setTitle:@"Keyboard Shortcuts"];
    [keyboardShortcutsWindow setDelegate:self];
    [keyboardShortcutsWindow setReleasedWhenClosed:NO];
    [keyboardShortcutsWindow setMinSize:NSMakeSize(640.0f, 420.0f)];

    contentView = [keyboardShortcutsWindow contentView];

    titleField = [[[NSTextField alloc] initWithFrame:NSMakeRect(24.0f, 586.0f, 812.0f, 32.0f)] autorelease];
    [titleField setBezeled:NO];
    [titleField setDrawsBackground:NO];
    [titleField setEditable:NO];
    [titleField setSelectable:NO];
    [titleField setFont:[NSFont boldSystemFontOfSize:24.0f]];
    [titleField setStringValue:@"Keyboard Shortcuts"];
    [titleField setAutoresizingMask:(NSViewWidthSizable | NSViewMinYMargin)];
    [contentView addSubview:titleField];

    keyboardShortcutsSearchField = [[NSSearchField alloc] initWithFrame:NSMakeRect(24.0f, 538.0f, 812.0f, 32.0f)];
    [keyboardShortcutsSearchField setPlaceholderString:@"Search Shortcuts"];
    [keyboardShortcutsSearchField setDelegate:self];
    [keyboardShortcutsSearchField setAutoresizingMask:(NSViewWidthSizable | NSViewMinYMargin)];
    [contentView addSubview:keyboardShortcutsSearchField];

    scrollView = [[[NSScrollView alloc] initWithFrame:NSMakeRect(24.0f, 24.0f, 812.0f, 492.0f)] autorelease];
    [scrollView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
    [scrollView setHasVerticalScroller:YES];
    [scrollView setHasHorizontalScroller:NO];
    [scrollView setHorizontalScrollElasticity:NSScrollElasticityNone];
    [scrollView setScrollerStyle:NSScrollerStyleOverlay];
    [scrollView setAutohidesScrollers:YES];
    [scrollView setBorderType:NSNoBorder];
    [scrollView setDrawsBackground:NO];

    keyboardShortcutsTableView = [[NSTableView alloc] initWithFrame:[[scrollView contentView] bounds]];
    [keyboardShortcutsTableView setHeaderView:nil];
    [keyboardShortcutsTableView setDelegate:self];
    [keyboardShortcutsTableView setDataSource:self];
    [keyboardShortcutsTableView setRowHeight:30.0f];
    [keyboardShortcutsTableView setSelectionHighlightStyle:NSTableViewSelectionHighlightStyleNone];
    [keyboardShortcutsTableView setColumnAutoresizingStyle:NSTableViewNoColumnAutoresizing];
    [keyboardShortcutsTableView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];

    actionColumn = [[[NSTableColumn alloc] initWithIdentifier:QSSShortcutActionColumnIdentifier] autorelease];
    [actionColumn setWidth:440.0f];
    [actionColumn setMinWidth:140.0f];
    [actionColumn setResizingMask:NSTableColumnNoResizing];
    [keyboardShortcutsTableView addTableColumn:actionColumn];

    keysColumn = [[[NSTableColumn alloc] initWithIdentifier:QSSShortcutKeysColumnIdentifier] autorelease];
    [keysColumn setWidth:350.0f];
    [keysColumn setMinWidth:120.0f];
    [keysColumn setResizingMask:NSTableColumnNoResizing];
    [keyboardShortcutsTableView addTableColumn:keysColumn];

    [scrollView setDocumentView:keyboardShortcutsTableView];
    [self layoutKeyboardShortcutsTableColumns];
    [contentView addSubview:scrollView];

    [self filterKeyboardShortcuts];
}

- (NSDictionary *)keyboardShortcutRowAtIndex:(NSInteger)row
{
    if (row < 0 || row >= (NSInteger)[filteredKeyboardShortcutRows count])
        return nil;

    return [filteredKeyboardShortcutRows objectAtIndex:(NSUInteger)row];
}

- (void)windowDidResize:(NSNotification *)notification
{
    if ([notification object] == keyboardShortcutsWindow)
        [self layoutKeyboardShortcutsTableColumns];
}

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView
{
    if (tableView != keyboardShortcutsTableView)
        return 0;

    return (NSInteger)[filteredKeyboardShortcutRows count];
}

- (BOOL)tableView:(NSTableView *)tableView isGroupRow:(NSInteger)row
{
    (void)tableView;
    (void)row;
    return NO;
}

- (BOOL)tableView:(NSTableView *)tableView shouldSelectRow:(NSInteger)row
{
    NSDictionary *shortcutRow;

    if (tableView != keyboardShortcutsTableView)
        return YES;

    shortcutRow = [self keyboardShortcutRowAtIndex:row];
    return ![[shortcutRow objectForKey:QSSShortcutRowHeaderKey] boolValue];
}

- (CGFloat)tableView:(NSTableView *)tableView heightOfRow:(NSInteger)row
{
    NSDictionary *shortcutRow;

    if (tableView != keyboardShortcutsTableView)
        return 30.0f;

    shortcutRow = [self keyboardShortcutRowAtIndex:row];
    if ([[shortcutRow objectForKey:QSSShortcutRowHeaderKey] boolValue])
        return 44.0f;

    return 30.0f;
}

- (NSView *)tableView:(NSTableView *)tableView
   viewForTableColumn:(NSTableColumn *)tableColumn
                  row:(NSInteger)row
{
    NSDictionary *shortcutRow;
    BOOL header;
    NSString *columnIdentifier;
    NSString *identifier;
    NSTableCellView *cell;
    QSSShortcutHeaderView *headerView;
    QSSShortcutKeysView *keysView;

    if (tableView != keyboardShortcutsTableView)
        return nil;

    shortcutRow = [self keyboardShortcutRowAtIndex:row];
    header = [[shortcutRow objectForKey:QSSShortcutRowHeaderKey] boolValue];
    columnIdentifier = [tableColumn identifier];
    identifier = header ?
        [NSString stringWithFormat:@"KeyboardShortcutHeaderCell.%@", columnIdentifier] :
        columnIdentifier;

    if (header && [columnIdentifier isEqualToString:QSSShortcutActionColumnIdentifier]) {
        headerView = [tableView makeViewWithIdentifier:identifier owner:self];
        if (!headerView) {
            headerView = [[[QSSShortcutHeaderView alloc] initWithFrame:NSZeroRect] autorelease];
            [headerView setIdentifier:identifier];
        }

        [headerView setTitle:[shortcutRow objectForKey:QSSShortcutRowTitleKey]];
        return headerView;
    }

    if (!header && [columnIdentifier isEqualToString:QSSShortcutKeysColumnIdentifier]) {
        keysView = [tableView makeViewWithIdentifier:identifier owner:self];
        if (!keysView) {
            keysView = [[[QSSShortcutKeysView alloc] initWithFrame:NSZeroRect] autorelease];
            [keysView setIdentifier:identifier];
        }

        [keysView setShortcutKeysString:[shortcutRow objectForKey:QSSShortcutRowKeysKey]];
        return keysView;
    }

    cell = [tableView makeViewWithIdentifier:identifier owner:self];
    if (!cell)
        cell = [self createShortcutCellWithIdentifier:identifier];
    [[cell textField] setStringValue:header ? @"" : [shortcutRow objectForKey:QSSShortcutRowActionKey]];
    return cell;
}

#pragma mark - Launcher window layout

- (NSTextField *)launcherLabelWithText:(NSString *)text font:(NSFont *)font color:(NSColor *)color
{
    NSTextField *label = [NSTextField labelWithString:text];

    [label setFont:font];
    [label setTextColor:color];
    [label setLineBreakMode:NSLineBreakByTruncatingTail];
    [label setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                    forOrientation:NSLayoutConstraintOrientationHorizontal];
    return label;
}

- (NSStackView *)launcherStackWithViews:(NSArray *)views
                            orientation:(NSUserInterfaceLayoutOrientation)orientation
                                spacing:(CGFloat)spacing
{
    NSStackView *stack = [NSStackView stackViewWithViews:views];

    [stack setOrientation:orientation];
    [stack setAlignment:(orientation == NSUserInterfaceLayoutOrientationVertical) ?
        NSLayoutAttributeLeading : NSLayoutAttributeCenterY];
    [stack setSpacing:spacing];
    return stack;
}

/* Pushes whatever follows it to the trailing edge. */
- (NSView *)launcherSpacer
{
    NSView *spacer = [[[NSView alloc] initWithFrame:NSZeroRect] autorelease];

    [spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [spacer setContentCompressionResistancePriority:1
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];
    return spacer;
}

- (void)addLauncherRow:(NSView *)row toStack:(NSStackView *)stack
{
    [stack addArrangedSubview:row];
    [[[row widthAnchor] constraintEqualToAnchor:[stack widthAnchor]] setActive:YES];
}

- (void)addLauncherSeparatorToStack:(NSStackView *)stack
{
    NSBox *separator = [[[NSBox alloc] initWithFrame:NSMakeRect(0.0f, 0.0f, 100.0f, 1.0f)] autorelease];

    [separator setBoxType:NSBoxSeparator];
    [self addLauncherRow:separator toStack:stack];
}

- (NSPopUpButton *)launcherPopUpNamed:(NSString *)name
{
    NSPopUpButton *popUp = [[[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO] autorelease];

    [popUp setAutoenablesItems:NO];
    [[popUp cell] setLineBreakMode:NSLineBreakByTruncatingTail];
    [popUp setAccessibilityLabel:name];
    [[[popUp widthAnchor] constraintEqualToConstant:QSSLauncherPopUpWidth] setActive:YES];
    return popUp;
}

- (NSMenuItem *)addItemWithTitle:(NSString *)title value:(NSString *)value toPopUp:(NSPopUpButton *)popUp
{
    /* Straight to the menu: -[NSPopUpButton addItemWithTitle:] removes any
       other item with the same title, and two bookmarks may share an alias. */
    NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:title action:NULL keyEquivalent:@""] autorelease];

    [item setRepresentedObject:value];
    [[popUp menu] addItem:item];
    return item;
}

- (NSString *)selectedValueInPopUp:(NSPopUpButton *)popUp
{
    return [[popUp selectedItem] representedObject];
}

/* Selects the item carrying value, adding one when the list does not have it. */
- (void)selectValue:(NSString *)value inPopUp:(NSPopUpButton *)popUp
{
    /* id1 is the game itself, listed first as Quake. */
    if (popUp == gamePopUp && [value caseInsensitiveCompare:@"id1"] == NSOrderedSame) {
        [popUp selectItemAtIndex:0];
        return;
    }
    for (NSMenuItem *item in [popUp itemArray]) {
        if ([[item representedObject] isKindOfClass:[NSString class]] &&
            [[item representedObject] caseInsensitiveCompare:value] == NSOrderedSame) {
            [popUp selectItem:item];
            return;
        }
    }
    [popUp selectItem:[self addItemWithTitle:value value:value toPopUp:popUp]];
}

- (void)addServers:(NSArray *)entries heading:(NSString *)heading limit:(NSUInteger)limit
{
    NSMenuItem *headingItem;
    NSUInteger shown = 0;

    if ([entries count] == 0)
        return;

    [[serverPopUp menu] addItem:[NSMenuItem separatorItem]];
    headingItem = [self addItemWithTitle:heading value:nil toPopUp:serverPopUp];
    [headingItem setEnabled:NO];
    for (NSDictionary *entry in entries) {
        if (shown++ == limit)
            break;
        [self addItemWithTitle:QSSServerMenuTitle(entry) value:QSSServerAddress(entry)
                       toPopUp:serverPopUp];
    }
}

- (void)populateLauncherPopUps
{
    NSURL *gameFolderURL = QSSGameFolderURL();

    [self addItemWithTitle:@"Quake" value:nil toPopUp:gamePopUp];
    for (NSString *mod in QSSModsForGameFolder(gameFolderURL)) {
        if ([mod caseInsensitiveCompare:@"id1"] == NSOrderedSame)
            continue;
        if ([gamePopUp numberOfItems] == 1)
            [[gamePopUp menu] addItem:[NSMenuItem separatorItem]];
        [self addItemWithTitle:mod value:mod toPopUp:gamePopUp];
    }

    [self addItemWithTitle:@"Don’t Connect" value:nil toPopUp:serverPopUp];
    [self addServers:QSSBookmarksForGameFolder(gameFolderURL) heading:@"Bookmarks" limit:NSUIntegerMax];
    [self addServers:QSSRecentServersForGameFolder(gameFolderURL) heading:@"Recent"
               limit:QSSLauncherRecentServerLimit];
}

- (NSView *)buildLauncherHeader
{
    NSString *version = [[[NSBundle mainBundle] infoDictionary] objectForKey:@"CFBundleShortVersionString"];
    NSImageView *iconView = [NSImageView imageViewWithImage:[NSApp applicationIconImage]];
    NSView *iconHolder = [[[NSView alloc] initWithFrame:NSZeroRect] autorelease];
    NSStackView *titles;

    [iconView setImageScaling:NSImageScaleProportionallyUpOrDown];
    [iconView setAccessibilityElement:NO];
    [iconView setTranslatesAutoresizingMaskIntoConstraints:NO];
    [iconHolder addSubview:iconView];
    /* App icons carry a transparent margin; line the artwork up with the card. */
    [NSLayoutConstraint activateConstraints:@[
        [[iconView widthAnchor] constraintEqualToConstant:56.0f],
        [[iconView heightAnchor] constraintEqualToConstant:56.0f],
        [[iconView leadingAnchor] constraintEqualToAnchor:[iconHolder leadingAnchor] constant:-5.0f],
        [[iconView trailingAnchor] constraintEqualToAnchor:[iconHolder trailingAnchor]],
        [[iconView topAnchor] constraintEqualToAnchor:[iconHolder topAnchor]],
        [[iconView bottomAnchor] constraintEqualToAnchor:[iconHolder bottomAnchor]]
    ]];

    titles = [self launcherStackWithViews:@[
        [self launcherLabelWithText:@"Launch Quake"
                               font:[NSFont systemFontOfSize:24.0f weight:NSFontWeightBold]
                              color:[NSColor labelColor]],
        [self launcherLabelWithText:[NSString stringWithFormat:@"QSS-M %@", version ? version : @""]
                               font:[NSFont systemFontOfSize:12.0f]
                              color:[NSColor secondaryLabelColor]]
    ] orientation:NSUserInterfaceLayoutOrientationVertical spacing:2.0f];

    return [self launcherStackWithViews:@[ iconHolder, titles ]
                            orientation:NSUserInterfaceLayoutOrientationHorizontal
                                spacing:10.0f];
}

- (NSView *)launcherRowWithTitle:(NSString *)title control:(NSView *)control
{
    NSTextField *label = [self launcherLabelWithText:title font:[NSFont systemFontOfSize:13.0f]
                                               color:[NSColor labelColor]];

    return [self launcherStackWithViews:@[ label, [self launcherSpacer], control ]
                            orientation:NSUserInterfaceLayoutOrientationHorizontal
                                spacing:12.0f];
}

- (NSView *)buildLauncherCard
{
    NSBox *card = [[[NSBox alloc] initWithFrame:NSZeroRect] autorelease];
    NSStackView *rows = [self launcherStackWithViews:@[]
                                         orientation:NSUserInterfaceLayoutOrientationVertical
                                             spacing:11.0f];
    NSView *content = [card contentView];
    NSStackView *mouseText;

    [card setBoxType:NSBoxCustom];
    [card setTitlePosition:NSNoTitle];
    [card setCornerRadius:12.0f];
    [card setBorderWidth:1.0f];
    [card setBorderColor:[NSColor separatorColor]];
    [card setFillColor:[NSColor controlBackgroundColor]];
    [card setContentViewMargins:NSZeroSize];

    gamePopUp = [[self launcherPopUpNamed:@"Game"] retain];
    [gamePopUp setTarget:self];
    [gamePopUp setAction:@selector(gameSelectionChanged:)];
    serverPopUp = [[self launcherPopUpNamed:@"Server"] retain];
    [self populateLauncherPopUps];
    gameGiven = [arguments argument:@"-game"] != nil;
    serverGiven = [arguments argument:@"+connect"] != nil;
    [self adoptArgument:@"-game" inPopUp:gamePopUp];
    [self adoptArgument:@"+connect" inPopUp:serverPopUp];

    /* A list with nothing to choose from is only noise. */
    if ([gamePopUp numberOfItems] > 1) {
        [self addLauncherRow:[self launcherRowWithTitle:@"Game" control:gamePopUp] toStack:rows];
        [self addLauncherSeparatorToStack:rows];
    }
    if ([serverPopUp numberOfItems] > 1) {
        [self addLauncherRow:[self launcherRowWithTitle:@"Server" control:serverPopUp] toStack:rows];
        [self addLauncherSeparatorToStack:rows];
    }

    rawMouseDetailLabel = [[self launcherLabelWithText:@"" font:[NSFont systemFontOfSize:11.0f]
                                                 color:[NSColor secondaryLabelColor]] retain];
    mouseText = [self launcherStackWithViews:@[
        [self launcherLabelWithText:@"Raw mouse input" font:[NSFont systemFontOfSize:13.0f]
                              color:[NSColor labelColor]],
        rawMouseDetailLabel
    ] orientation:NSUserInterfaceLayoutOrientationVertical spacing:2.0f];

    rawMouseAllowButton = [[NSButton buttonWithTitle:@"Allow…" target:self
                                              action:@selector(allowRawMousePressed:)] retain];
    [rawMouseAllowButton setControlSize:NSControlSizeSmall];
    [rawMouseAllowButton setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
    [rawMouseAllowButton setAccessibilityLabel:@"Allow raw mouse input in System Settings"];

    rawMouseSwitch = [[NSSwitch alloc] initWithFrame:NSZeroRect];
    [rawMouseSwitch setTarget:self];
    [rawMouseSwitch setAction:@selector(rawMouseSwitchToggled:)];
    [rawMouseSwitch setAccessibilityLabel:@"Raw mouse input"];

    [self addLauncherRow:[self launcherStackWithViews:@[ mouseText, [self launcherSpacer],
                                                         rawMouseAllowButton, rawMouseSwitch ]
                                          orientation:NSUserInterfaceLayoutOrientationHorizontal
                                              spacing:12.0f]
                 toStack:rows];

    [rows setTranslatesAutoresizingMaskIntoConstraints:NO];
    [content addSubview:rows];
    [NSLayoutConstraint activateConstraints:@[
        [[rows leadingAnchor] constraintEqualToAnchor:[content leadingAnchor] constant:16.0f],
        [[rows trailingAnchor] constraintEqualToAnchor:[content trailingAnchor] constant:-16.0f],
        [[rows topAnchor] constraintEqualToAnchor:[content topAnchor] constant:12.0f],
        [[rows bottomAnchor] constraintEqualToAnchor:[content bottomAnchor] constant:-12.0f]
    ]];
    return card;
}

- (NSView *)buildLauncherAdvancedHeader
{
    advancedButton = [[NSButton buttonWithTitle:@"Advanced" target:self
                                         action:@selector(toggleAdvancedOptions:)] retain];
    [advancedButton setBordered:NO];
    [advancedButton setImagePosition:NSImageLeading];
    [advancedButton setFont:[NSFont systemFontOfSize:13.0f weight:NSFontWeightMedium]];

    /* What is typed still applies while the section is closed, so show it. */
    advancedSummaryLabel = [[self launcherLabelWithText:@"" font:[NSFont systemFontOfSize:12.0f]
                                                  color:[NSColor secondaryLabelColor]] retain];

    return [self launcherStackWithViews:@[ advancedButton, advancedSummaryLabel, [self launcherSpacer] ]
                            orientation:NSUserInterfaceLayoutOrientationHorizontal
                                spacing:8.0f];
}

- (NSStackView *)buildLauncherAdvancedBody
{
    NSStackView *fieldRow;
    NSStackView *body;

    argumentTextField = [[QSSLaunchOptionsTextField alloc] initWithFrame:NSZeroRect];
    [argumentTextField setBezelStyle:NSTextFieldRoundedBezel];
    [argumentTextField setControlSize:NSControlSizeLarge];
    [argumentTextField setFont:[NSFont systemFontOfSize:13.0f]];
    [argumentTextField setPlaceholderString:@"-condebug +map e1m1"];
    [argumentTextField setAccessibilityLabel:@"Launch options"];
    [[argumentTextField cell] setUsesSingleLineMode:YES];
    [[argumentTextField cell] setScrollable:YES];
    [argumentTextField setDelegate:self];
    [argumentTextField setContentHuggingPriority:1
                                  forOrientation:NSLayoutConstraintOrientationHorizontal];

    addArgumentButton = [[NSButton buttonWithImage:
        [NSImage imageWithSystemSymbolName:@"plus" accessibilityDescription:@"Add launch option"]
                                            target:self
                                            action:@selector(addArgumentButtonPressed:)] retain];
    [addArgumentButton setAccessibilityLabel:@"Add launch option"];
    [addArgumentButton setToolTip:@"Add launch option"];

    fieldRow = [self launcherStackWithViews:@[ argumentTextField, addArgumentButton ]
                                orientation:NSUserInterfaceLayoutOrientationHorizontal
                                    spacing:8.0f];

    argumentCompletionGhostLabel = [[QSSPassthroughTextField labelWithString:@""] retain];
    [argumentCompletionGhostLabel setFont:[argumentTextField font]];
    [argumentCompletionGhostLabel setTextColor:[NSColor tertiaryLabelColor]];
    [argumentCompletionGhostLabel setAccessibilityElement:NO];
    [argumentCompletionGhostLabel setTranslatesAutoresizingMaskIntoConstraints:YES];
    [argumentCompletionGhostLabel setHidden:YES];
    [fieldRow addSubview:argumentCompletionGhostLabel positioned:NSWindowAbove relativeTo:nil];

    helperLabel = [[self launcherLabelWithText:QSSLaunchOptionsDefaultHelperText()
                                          font:[NSFont systemFontOfSize:11.0f]
                                         color:[NSColor secondaryLabelColor]] retain];

    body = [self launcherStackWithViews:@[]
                            orientation:NSUserInterfaceLayoutOrientationVertical
                                spacing:6.0f];
    [self addLauncherRow:fieldRow toStack:body];
    [self addLauncherRow:helperLabel toStack:body];
    return body;
}

- (NSView *)buildLauncherButtons
{
    launchButton = [[NSButton buttonWithTitle:@"Launch" target:self
                                       action:@selector(launchQuake:)] retain];
    [launchButton setKeyEquivalent:@"\r"];
    [launchButton setBezelColor:QSSAboutLinkColor()];

    cancelButton = [[NSButton buttonWithTitle:@"Quit" target:self action:@selector(cancel:)] retain];
    [cancelButton setKeyEquivalent:@"\033"];

    for (NSButton *button in @[ cancelButton, launchButton ]) {
        [button setControlSize:NSControlSizeLarge];
        [[[button widthAnchor] constraintGreaterThanOrEqualToConstant:104.0f] setActive:YES];
    }

    return [self launcherStackWithViews:@[ [self launcherSpacer], cancelButton, launchButton ]
                            orientation:NSUserInterfaceLayoutOrientationHorizontal
                                spacing:12.0f];
}

- (void)buildLauncherUI
{
    NSView *contentView = [launcherWindow contentView];
    NSView *header = [self buildLauncherHeader];
    NSLayoutConstraint *bottom;

    launcherStack = [[self launcherStackWithViews:@[]
                                      orientation:NSUserInterfaceLayoutOrientationVertical
                                          spacing:18.0f] retain];
    [self addLauncherRow:header toStack:launcherStack];
    [self addLauncherRow:[self buildLauncherCard] toStack:launcherStack];
    [self addLauncherRow:[self buildLauncherAdvancedHeader] toStack:launcherStack];
    advancedBody = [[self buildLauncherAdvancedBody] retain];
    [self addLauncherRow:advancedBody toStack:launcherStack];
    [self addLauncherRow:[self buildLauncherButtons] toStack:launcherStack];

    [launcherStack setTranslatesAutoresizingMaskIntoConstraints:NO];
    [contentView addSubview:launcherStack];
    /* The window is sized from the stack in sizeLauncherWindowAnimated:, so the
       bottom edge has to give way while that animates. */
    bottom = [[launcherStack bottomAnchor] constraintEqualToAnchor:[contentView bottomAnchor]
                                                          constant:-QSSLauncherInset];
    [bottom setPriority:NSLayoutPriorityDragThatCannotResizeWindow];
    [NSLayoutConstraint activateConstraints:@[
        [[launcherStack leadingAnchor] constraintEqualToAnchor:[contentView leadingAnchor]
                                                      constant:QSSLauncherInset],
        [[launcherStack trailingAnchor] constraintEqualToAnchor:[contentView trailingAnchor]
                                                       constant:-QSSLauncherInset],
        [[launcherStack topAnchor] constraintEqualToAnchor:[contentView topAnchor]
                                                  constant:QSSLauncherInset],
        bottom
    ]];
}

- (void)configureLauncherWindow
{
    NSWindowStyleMask style = [launcherWindow styleMask];

    style |= NSWindowStyleMaskTitled | NSWindowStyleMaskFullSizeContentView;
    style &= ~(NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
    [launcherWindow setStyleMask:style];
    [launcherWindow setTitle:@"QSS-M"];
    [launcherWindow setTitleVisibility:NSWindowTitleHidden];
    [launcherWindow setTitlebarAppearsTransparent:YES];
    [launcherWindow setMovableByWindowBackground:YES];
    [launcherWindow setAutorecalculatesKeyViewLoop:YES];
    [launcherWindow setContentSize:NSMakeSize(QSSLauncherWindowWidth, NSHeight([[launcherWindow contentView] frame]))];
}

/* Fits the window to its content, keeping the top edge where it is. */
- (void)sizeLauncherWindowAnimated:(BOOL)animated
{
    NSRect frame = [launcherWindow frame];
    CGFloat lowest = -CGFLOAT_MAX;
    CGFloat height;

    [[launcherWindow contentView] layoutSubtreeIfNeeded];
    height = [launcherStack fittingSize].height + QSSLauncherInset * 2.0f;
    /* Growing near the bottom of the screen must not push Launch off it. */
    if (height > NSHeight(frame) && [launcherWindow screen])
        lowest = MIN(NSMinY(frame), NSMinY([[launcherWindow screen] visibleFrame]));
    frame.origin.y = MAX(NSMaxY(frame) - height, lowest);
    frame.size.height = height;
    if ([[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion])
        animated = NO;
    [launcherWindow setFrame:frame display:YES animate:animated];
}

- (void)gameSelectionChanged:(id)sender
{
    (void)sender;
    /* The engine keeps a config per game directory. */
    [self storePendingRawMouse];
    [self refreshRawMouseSwitchState];
}

- (void)setAdvancedOptionsShown:(BOOL)shown animated:(BOOL)animated
{
    [advancedBody setHidden:!shown];
    /* Closed, the header is followed by the buttons and needs the full gap. */
    [launcherStack setCustomSpacing:(shown ? 8.0f : NSStackViewSpacingUseDefault)
                          afterView:[advancedButton superview]];
    [advancedButton setImage:[NSImage imageWithSystemSymbolName:(shown ? @"chevron.down" : @"chevron.right")
                                       accessibilityDescription:nil]];
    [advancedButton setAccessibilityExpanded:shown];
    [self updateAdvancedSummary];
    [self sizeLauncherWindowAnimated:animated];
}

- (void)updateAdvancedSummary
{
    BOOL shown = ![advancedBody isHidden];

    [advancedSummaryLabel setStringValue:shown ? @"" : [self trimmedArgumentText]];
}

- (void)toggleAdvancedOptions:(id)sender
{
    BOOL show = [advancedBody isHidden];

    (void)sender;
    if (!show && [self activeArgumentFieldEditor])
        [launcherWindow makeFirstResponder:nil];
    [self hideArgumentCompletionGhost];
    [self setAdvancedOptionsShown:show animated:YES];
    if (show)
        [launcherWindow makeFirstResponder:argumentTextField];
}

/* Moves a lone "-game x" or "+connect x" from the command line into its popup,
   so the window shows what will really happen. */
- (void)adoptArgument:(NSString *)name inPopUp:(NSPopUpButton *)popUp
{
    QuakeArgument *argument = [arguments argument:name];
    NSString *value = [[[argument value] retain] autorelease];
    NSUInteger occurrences = 0;

    for (NSString *word in [arguments words])
        occurrences += [word isEqualToString:name];
    if (occurrences != 1 || [value length] == 0)
        return;
    [arguments removeArgument:name];
    [self selectValue:value inPopUp:popUp];
}

/* Starts from what was launched last time, unless the command line says
   otherwise. The server is left alone: joining one again should be a choice,
   not something Return does by itself. */
- (void)restoreLauncherChoices
{
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    QuakeArguments *options = [[[QuakeArguments alloc] init] autorelease];
    NSString *mod = [defaults stringForKey:QSSPrefLastModKey];

    if ([arguments count] > 0) {
        /* Everything else is shown in the field, which then owns it. */
        [options appendArguments:arguments];
        [arguments parseArguments:@""];
        [self setAdvancedOptionsText:options];
    } else {
        [options parseArguments:[defaults stringForKey:FQPrefCommandLineKey]];
        if (gameGiven)
            [options removeArgument:@"-game"];
        if (serverGiven)
            [options removeArgument:@"+connect"];
        [self setAdvancedOptionsText:options];
    }

    /* A mod named in the field was launched with the popup on Quake. */
    if (gameGiven || [options argument:@"-game"] || [mod length] == 0)
        return;
    for (NSMenuItem *item in [gamePopUp itemArray]) {
        if ([[item representedObject] isEqual:mod])
            [gamePopUp selectItem:item];
    }
}

- (void)setAdvancedOptionsText:(QuakeArguments *)options
{
    [argumentTextField setStringValue:[QuakeArguments stringFromWords:[options words]]];
}

- (void)saveLauncherChoices
{
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    NSString *mod = [self selectedValueInPopUp:gamePopUp];
    NSString *server = [self selectedValueInPopUp:serverPopUp];
    NSString *text = [self trimmedArgumentText];
    QuakeArguments *options = [[[QuakeArguments alloc] init] autorelease];

    /* What a popup overruled is not part of what was launched. */
    [options parseArguments:text];
    if ((mod && [options argument:@"-game"]) || (server && [options argument:@"+connect"])) {
        if (mod)
            [options removeArgument:@"-game"];
        if (server)
            [options removeArgument:@"+connect"];
        text = [QuakeArguments stringFromWords:[options words]];
    }
    [defaults setObject:text forKey:FQPrefCommandLineKey];
    [defaults setObject:(mod ? mod : @"") forKey:QSSPrefLastModKey];
    [defaults synchronize];
}

- (void)showLauncher
{
    [self configureLauncherWindow];
    [self buildLauncherUI];
    [self restoreLauncherChoices];
    if ([[NSUserDefaults standardUserDefaults] boolForKey:QSSPrefPendingRawMouseKey])
        [self setRawMouseChoice:YES];
    [self refreshRawMouseSwitchState];
    [self setAdvancedOptionsShown:([[self trimmedArgumentText] length] > 0) animated:NO];
    [launcherWindow center];
    [launcherWindow setInitialFirstResponder:launchButton];
    [launcherWindow makeKeyAndOrderFront:self];
}

#pragma mark - Raw mouse input

/* The engine's own setting for the chosen game, defaulting to on as it does. */
- (BOOL)rawMouseEnabledInConfig
{
    NSURL *gameFolderURL = QSSGameFolderURL();
    NSString *mod = [self selectedValueInPopUp:gamePopUp];
    NSMutableArray *folders = [NSMutableArray array];

    if (mod) {
        for (NSString *prefix in @[ @"", @"games/", @"mods/" ])
            [folders addObject:[prefix stringByAppendingString:mod]];
    }
    [folders addObject:@"id1"];

    /* As in COM_ConfigFilePrefersConfigsDir: one configs/config.cfg anywhere on
       the search path rules out every config.cfg outside a configs folder. */
    for (NSString *name in @[ @"configs/config.cfg", @"config.cfg" ]) {
        for (NSString *folder in folders) {
            NSString *path = [[gameFolderURL path] stringByAppendingPathComponent:
                              [folder stringByAppendingPathComponent:name]];
            NSData *data = [NSData dataWithContentsOfFile:path];
            NSString *config;
            BOOL enabled = YES;

            if (!data)
                continue;
            /* Player names may hold any byte, so this must not fail on one. */
            config = [[[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding] autorelease];
            for (NSString *line in [config componentsSeparatedByCharactersInSet:
                                    [NSCharacterSet newlineCharacterSet]]) {
                NSArray *words = [QuakeArguments wordsFromString:line];

                /* The last one wins, as it does when the engine runs the file. */
                if ([words count] >= 2 && [[words objectAtIndex:0] isEqualToString:QSSRawMouseCvar])
                    enabled = [[words objectAtIndex:1] floatValue] == 2.0f;
            }
            return enabled;
        }
    }
    return YES;
}

/* A flipped switch belongs to the chosen game and to this launcher: nil when it
   was not flipped, and forgotten on Quit. */
- (NSNumber *)rawMouseChoice
{
    NSString *mod = [self selectedValueInPopUp:gamePopUp];

    return [rawMouseChoices objectForKey:(mod ? mod : @"")];
}

- (void)setRawMouseChoice:(BOOL)on
{
    NSString *mod = [self selectedValueInPopUp:gamePopUp];

    if (!rawMouseChoices)
        rawMouseChoices = [[NSMutableDictionary alloc] init];
    if (on == [self rawMouseEnabledInConfig])
        [rawMouseChoices removeObjectForKey:(mod ? mod : @"")];
    else
        [rawMouseChoices setObject:[NSNumber numberWithBool:on] forKey:(mod ? mod : @"")];
}

/* Allowing Input Monitoring makes macOS offer to quit and reopen QSS-M. Only
   then does the choice that asked for it have to outlive the launcher. */
- (void)storePendingRawMouse
{
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];

    if ([[self rawMouseChoice] boolValue] && !QSSInputMonitoringIsGranted())
        [defaults setBool:YES forKey:QSSPrefPendingRawMouseKey];
    else
        [defaults removeObjectForKey:QSSPrefPendingRawMouseKey];
    [defaults synchronize];
}

- (void)clearPendingRawMouse
{
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:QSSPrefPendingRawMouseKey];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

- (void)refreshRawMouseSwitchState
{
    NSNumber *choice;
    BOOL wanted;
    BOOL granted;

    if (!rawMouseSwitch)
        return;

    choice = [self rawMouseChoice];
    wanted = choice ? [choice boolValue] : [self rawMouseEnabledInConfig];
    granted = QSSInputMonitoringIsGranted();

    [rawMouseSwitch setState:wanted ? NSControlStateValueOn : NSControlStateValueOff];
    [rawMouseAllowButton setHidden:(!wanted || granted)];
    [rawMouseDetailLabel setStringValue:(wanted && !granted) ?
        @"Off until you allow Input Monitoring." : @"Aim without macOS pointer acceleration."];

    if (granted)
        [self stopRawMousePermissionAssistant];
}

#pragma mark - Launch options field

- (NSText *)activeArgumentFieldEditor
{
    return [argumentTextField currentEditor];
}

- (NSString *)currentArgumentText
{
    NSText *editor = [self activeArgumentFieldEditor];
    NSString *text = editor ? [editor string] : [argumentTextField stringValue];

    return text ? [[text copy] autorelease] : @"";
}

- (NSString *)trimmedArgumentText
{
    return [[self currentArgumentText] stringByTrimmingCharactersInSet:
            [NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

/* Goes through the editor like typing does, so that Undo can take it back. */
- (void)replaceArgumentTextInRange:(NSRange)range withString:(NSString *)string
{
    NSTextView *editor;

    if (![self activeArgumentFieldEditor])
        [launcherWindow makeFirstResponder:argumentTextField];
    editor = (NSTextView *)[self activeArgumentFieldEditor];
    if (![editor isKindOfClass:[NSTextView class]] || NSMaxRange(range) > [[editor string] length])
        return;
    [editor breakUndoCoalescing];
    [editor insertText:string replacementRange:range];
    [editor breakUndoCoalescing];
}

- (NSRange)argumentCompletionTokenRangeForText:(NSString *)text cursor:(NSUInteger)cursor
{
    NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSUInteger length = [text length];
    NSUInteger start;
    NSUInteger end;

    if (cursor > length)
        cursor = length;

    start = cursor;
    while (start > 0 && ![ws characterIsMember:[text characterAtIndex:start - 1]])
        start--;

    end = cursor;
    while (end < length && ![ws characterIsMember:[text characterAtIndex:end]])
        end++;

    return NSMakeRange(start, end - start);
}

- (NSString *)argumentCompletionForText:(NSString *)text tokenRange:(NSRange *)tokenRangeOut
{
    NSText *editor;
    NSRange selectedRange;
    NSRange tokenRange;
    NSString *partial;

    if (!text)
        text = [self currentArgumentText];

    selectedRange = NSMakeRange([text length], 0);
    editor = [self activeArgumentFieldEditor];
    if (editor)
        selectedRange = [editor selectedRange];
    if (selectedRange.length > 0)
        return nil;

    tokenRange = [self argumentCompletionTokenRangeForText:text cursor:selectedRange.location];
    if (tokenRangeOut)
        *tokenRangeOut = tokenRange;
    if (tokenRange.length < 2)
        return nil;

    partial = [text substringWithRange:tokenRange];
    if (!([partial hasPrefix:@"-"] || [partial hasPrefix:@"+"]))
        return nil;

    for (size_t i = 0; i < sizeof(QSSPresetArgumentEntries) / sizeof(QSSPresetArgumentEntries[0]); i++) {
        NSString *insert = QSSPresetArgumentEntries[i].insert;
        NSString *candidate;
        if (!insert)
            continue;

        candidate = [insert stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if ([candidate length] == 0)
            continue;

        if ([candidate caseInsensitiveCompare:partial] == NSOrderedSame)
            return [insert hasSuffix:@" "] ? insert : nil;
    }

    for (size_t i = 0; i < sizeof(QSSPresetArgumentEntries) / sizeof(QSSPresetArgumentEntries[0]); i++) {
        NSString *insert = QSSPresetArgumentEntries[i].insert;
        NSString *candidate;
        if (!insert)
            continue;

        candidate = [insert stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if ([candidate length] == 0)
            continue;

        if ([candidate rangeOfString:partial options:(NSAnchoredSearch | NSCaseInsensitiveSearch)].location == NSNotFound)
            continue;

        if ([candidate length] > [partial length])
            return insert;
    }

    return nil;
}

- (void)hideArgumentCompletionGhost
{
    if (!argumentCompletionGhostLabel)
        return;

    [argumentCompletionGhostLabel setStringValue:@""];
    [argumentCompletionGhostLabel setHidden:YES];
}

- (void)updateArgumentCompletionGhostWithText:(NSString *)text
                                   completion:(NSString *)completion
                                   tokenRange:(NSRange)tokenRange
{
    NSText *editor = [self activeArgumentFieldEditor];
    NSRange selectedRange = [editor selectedRange];
    NSString *suffix;
    NSRect caret;
    NSRect fieldFrame;
    NSRect ghostFrame;
    CGFloat maxX;

    [self hideArgumentCompletionGhost];

    /* Only a completion that would extend the very end of the text can be
       drawn in place; elsewhere it would cover what follows. */
    if (!completion || ![editor isKindOfClass:[NSTextView class]] || selectedRange.length != 0 ||
        selectedRange.location != [text length] || NSMaxRange(tokenRange) != [text length] ||
        [completion length] <= tokenRange.length)
        return;

    suffix = [[completion substringFromIndex:tokenRange.length] stringByTrimmingCharactersInSet:
              [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if ([suffix length] == 0)
        return;

    caret = [(NSTextView *)editor firstRectForCharacterRange:selectedRange actualRange:NULL];
    caret = [launcherWindow convertRectFromScreen:caret];
    caret = [[argumentCompletionGhostLabel superview] convertRect:caret fromView:nil];
    fieldFrame = [argumentTextField frame];
    maxX = NSMaxX(fieldFrame) - 8.0f;

    [argumentCompletionGhostLabel setStringValue:suffix];
    ghostFrame.size = [argumentCompletionGhostLabel fittingSize];
    ghostFrame.origin.x = NSMinX(caret) - 2.0f; /* a label pads its text by 2 */
    ghostFrame.origin.y = NSMidY(caret) - ghostFrame.size.height * 0.5f;
    if (NSMinX(ghostFrame) >= maxX)
        return;
    ghostFrame.size.width = MIN(ghostFrame.size.width, maxX - NSMinX(ghostFrame));
    [argumentCompletionGhostLabel setFrame:ghostFrame];
    [argumentCompletionGhostLabel setHidden:NO];
}

- (void)updateArgumentCompletionHint
{
    NSString *text = [self currentArgumentText];
    NSString *display;
    NSRange tokenRange = NSMakeRange(NSNotFound, 0);
    NSString *completion = [self argumentCompletionForText:text tokenRange:&tokenRange];

    argumentCompletionDismissed = NO;
    [self updateArgumentCompletionGhostWithText:text completion:completion tokenRange:tokenRange];
    if (!completion) {
        [helperLabel setStringValue:QSSLaunchOptionsDefaultHelperText()];
        return;
    }

    display = [completion stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    [helperLabel setStringValue:[NSString stringWithFormat:
        [completion hasSuffix:@" "] ? @"Tab completes %@. It needs a value." : @"Tab completes %@.", display]];
}

- (BOOL)acceptArgumentCompletion
{
    NSString *text = [self currentArgumentText];
    NSRange tokenRange;
    NSString *completion = [self argumentCompletionForText:text tokenRange:&tokenRange];

    if (!completion || argumentCompletionDismissed)
        return NO;

    [self replaceArgumentTextInRange:tokenRange withString:completion];
    return YES;
}

- (BOOL)control:(NSControl *)control
       textView:(NSTextView *)textView
doCommandBySelector:(SEL)commandSelector
{
    (void)textView;

    if (control != argumentTextField)
        return NO;

    if (commandSelector == @selector(insertTab:))
        return [self acceptArgumentCompletion];

    /* The field would keep Return to itself, but it belongs to Launch. */
    if (commandSelector == @selector(insertNewline:)) {
        [launchButton performClick:nil];
        return YES;
    }

    /* Escape backs out one step at a time instead of quitting mid-word. */
    if (commandSelector == @selector(cancelOperation:)) {
        if (!argumentCompletionDismissed && [self argumentCompletionForText:nil tokenRange:NULL]) {
            [self hideArgumentCompletionGhost];
            [helperLabel setStringValue:QSSLaunchOptionsDefaultHelperText()];
            argumentCompletionDismissed = YES;
        } else
            [launcherWindow makeFirstResponder:launchButton];
        return YES;
    }

    return NO;
}

- (void)controlTextDidEndEditing:(NSNotification *)notification
{
    if ([notification object] != argumentTextField)
        return;

    [self hideArgumentCompletionGhost];
    [helperLabel setStringValue:QSSLaunchOptionsDefaultHelperText()];
}

- (void)launchOptionsSelectionDidChange
{
    if ([self activeArgumentFieldEditor])
        [self updateArgumentCompletionHint];
}

- (void)controlTextDidChange:(NSNotification *)notification
{
    if ([notification object] == keyboardShortcutsSearchField)
        [self filterKeyboardShortcuts];
    else if ([notification object] == argumentTextField)
        [self updateArgumentCompletionHint];
}

- (NSMenu *)buildPresetArgumentsMenu
{
    NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    NSMenu *submenu = nil;

    for (size_t i = 0; i < sizeof(QSSPresetArgumentEntries) / sizeof(QSSPresetArgumentEntries[0]); i++) {
        NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:QSSPresetArgumentEntries[i].title
                                                       action:NULL
                                                keyEquivalent:@""] autorelease];

        if (!QSSPresetArgumentEntries[i].insert) {
            submenu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
            [item setSubmenu:submenu];
            [menu addItem:item];
            continue;
        }
        [item setTarget:self];
        [item setAction:@selector(presetMenuSelected:)];
        [item setRepresentedObject:QSSPresetArgumentEntries[i].insert];
        [submenu addItem:item];
    }

    return menu;
}

- (void)presetMenuSelected:(id)sender
{
    NSString *insert = [sender representedObject];
    NSString *text = [self currentArgumentText];
    NSCharacterSet *whitespace = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    QuakeArguments *options = [[[QuakeArguments alloc] init] autorelease];
    NSArray *words = [QuakeArguments wordsFromString:insert];
    QuakeArgument *present;
    NSUInteger end = [text length];

    /* Adding what is already there does nothing. One that still needs its
       value is always added. */
    [options parseArguments:text];
    present = [options argument:[words objectAtIndex:0]];
    if (present && ![insert hasSuffix:@" "] &&
        ([words count] == 1 || [[words objectAtIndex:1] isEqual:[present value]]))
        return;

    while (end > 0 && [whitespace characterIsMember:[text characterAtIndex:end - 1]])
        end--;
    if (end > 0)
        insert = [@" " stringByAppendingString:insert];
    [self replaceArgumentTextInRange:NSMakeRange(end, [text length] - end) withString:insert];
}

- (void)addArgumentButtonPressed:(id)sender
{
    (void)sender;

    if (!presetArgumentsMenu)
        presetArgumentsMenu = [[self buildPresetArgumentsMenu] retain];
    [presetArgumentsMenu popUpMenuPositioningItem:nil
                                       atLocation:NSMakePoint(0.0f, NSMaxY([addArgumentButton bounds]) + 4.0f)
                                           inView:addArgumentButton];
}

#pragma mark - Input Monitoring assistant

- (BOOL)openMacOSInstructionsPage
{
    NSURL *instructionsURL = [[NSBundle mainBundle] URLForResource:@"macos_instructions"
                                                     withExtension:@"html"];
    if (!instructionsURL)
        return NO;

    return [[NSWorkspace sharedWorkspace] openURL:instructionsURL];
}

- (BOOL)rawMouseOverlayShouldShowDragSource
{
    return !QSSInputMonitoringIsGranted() && !rawMouseDragCompleted;
}

- (void)refreshRawMouseOverlayContent
{
    BOOL showDragSource;

    if (!rawMouseOverlayTitleField)
        return;

    showDragSource = [self rawMouseOverlayShouldShowDragSource];

    if (showDragSource)
    {
        [rawMouseOverlayTitleField setFrame:NSMakeRect(66.0f, 68.0f, 438.0f, 22.0f)];
        [rawMouseOverlayTitleField setFont:[NSFont systemFontOfSize:14.0f weight:NSFontWeightMedium]];
        [rawMouseOverlayTitleField setStringValue:[NSString stringWithFormat:
            @"Drag %@ to the list above to allow raw mouse input", QSSHostAppDisplayName()]];
        [rawMouseOverlayArrowField setFrame:NSMakeRect(28.0f, 62.0f, 36.0f, 36.0f)];
        [rawMouseOverlayDragSourceView setHidden:NO];
    }
    else
    {
        [rawMouseOverlayTitleField setFrame:NSMakeRect(66.0f, 44.0f, 438.0f, 34.0f)];
        [rawMouseOverlayTitleField setFont:[NSFont systemFontOfSize:14.0f weight:NSFontWeightMedium]];
        [rawMouseOverlayTitleField setStringValue:@"Enable QSS-M in the list above, then choose Quit & Reopen if macOS asks."];
        [rawMouseOverlayArrowField setFrame:NSMakeRect(28.0f, 42.0f, 36.0f, 36.0f)];
        [rawMouseOverlayDragSourceView setHidden:YES];
    }
}

- (void)rawMousePermissionDragDidComplete
{
    rawMouseDragCompleted = YES;
    [self refreshRawMouseSwitchState];
    if (rawMouseOverlayWindow)
        [rawMouseOverlayWindow orderOut:nil];
    rawMouseOverlayPresented = NO;
}

- (void)createRawMouseOverlayWindowIfNeeded
{
    NSPanel *panel;
    NSVisualEffectView *materialView;
    NSRect bounds;
    QSSAppDragSourceView *dragSourceView;
    __block AppController *blockSelf;

    if (rawMouseOverlayWindow)
        return;

    panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0.0f, 0.0f,
            QSSRawMouseOverlayWidth, QSSRawMouseOverlayHeight)
                                       styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                                         backing:NSBackingStoreBuffered
                                           defer:NO];
    [panel setOpaque:NO];
    [panel setBackgroundColor:[NSColor clearColor]];
    [panel setHasShadow:YES];
    [panel setHidesOnDeactivate:NO];
    [panel setFloatingPanel:YES];
    [panel setLevel:NSStatusWindowLevel];
    [panel setCollectionBehavior:(NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorStationary |
        NSWindowCollectionBehaviorIgnoresCycle)];

    bounds = NSMakeRect(0.0f, 0.0f, QSSRawMouseOverlayWidth, QSSRawMouseOverlayHeight);
    materialView = [[[NSVisualEffectView alloc] initWithFrame:bounds] autorelease];
    [materialView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];
    [materialView setMaterial:NSVisualEffectMaterialPopover];
    [materialView setBlendingMode:NSVisualEffectBlendingModeBehindWindow];
    [materialView setState:NSVisualEffectStateActive];
    [materialView setWantsLayer:YES];
    [[materialView layer] setCornerRadius:18.0f];
    [[materialView layer] setMasksToBounds:YES];
    [[materialView layer] setBorderWidth:0.5f];
    [[materialView layer] setBorderColor:[QSSSeparatorColorForWindow(panel) CGColor]];

    rawMouseOverlayArrowField = [[NSTextField alloc] initWithFrame:NSMakeRect(28.0f, 62.0f, 36.0f, 36.0f)];
    [rawMouseOverlayArrowField setBezeled:NO];
    [rawMouseOverlayArrowField setDrawsBackground:NO];
    [rawMouseOverlayArrowField setEditable:NO];
    [rawMouseOverlayArrowField setSelectable:NO];
    [rawMouseOverlayArrowField setAlignment:NSTextAlignmentCenter];
    [rawMouseOverlayArrowField setFont:[NSFont boldSystemFontOfSize:28.0f]];
    [rawMouseOverlayArrowField setTextColor:[NSColor colorWithSRGBRed:0.15f green:0.54f blue:0.98f alpha:1.0f]];
    [rawMouseOverlayArrowField setStringValue:@"↑"];
    [materialView addSubview:rawMouseOverlayArrowField];

    rawMouseOverlayTitleField = [[NSTextField alloc] initWithFrame:NSMakeRect(66.0f, 68.0f, 438.0f, 22.0f)];
    [rawMouseOverlayTitleField setBezeled:NO];
    [rawMouseOverlayTitleField setDrawsBackground:NO];
    [rawMouseOverlayTitleField setEditable:NO];
    [rawMouseOverlayTitleField setSelectable:NO];
    [rawMouseOverlayTitleField setTextColor:[NSColor labelColor]];
    [rawMouseOverlayTitleField setAlignment:NSTextAlignmentLeft];
    [[rawMouseOverlayTitleField cell] setWraps:YES];
    [[rawMouseOverlayTitleField cell] setScrollable:NO];
    [[rawMouseOverlayTitleField cell] setLineBreakMode:NSLineBreakByWordWrapping];
    [materialView addSubview:rawMouseOverlayTitleField];

    blockSelf = self;
    dragSourceView = [[[QSSAppDragSourceView alloc] initWithFrame:NSMakeRect(24.0f, 18.0f, 482.0f, 43.0f)
                                                        bundleURL:QSSHostAppBundleURL()
                                                      displayName:QSSHostAppDisplayName()
                                                             icon:QSSHostAppIcon()
                                                 onSuccessfulDrop:^{
        [blockSelf rawMousePermissionDragDidComplete];
    }] autorelease];
    rawMouseOverlayDragSourceView = [dragSourceView retain];
    [materialView addSubview:dragSourceView];

    [panel setContentView:materialView];
    rawMouseOverlayWindow = panel;
    [self refreshRawMouseOverlayContent];
}

- (NSRect)rawMouseSwitchFrameInScreen
{
    NSRect buttonFrameInWindow;

    if (!rawMouseSwitch || !launcherWindow || ![rawMouseSwitch superview])
        return NSZeroRect;

    buttonFrameInWindow = [[rawMouseSwitch superview] convertRect:[rawMouseSwitch frame]
                                                           toView:nil];
    return [launcherWindow convertRectToScreen:buttonFrameInWindow];
}

- (void)showRawMouseOverlayWithSnapshot:(QSSSystemSettingsWindowSnapshot)snapshot
{
    NSPoint targetOrigin;
    NSRect targetFrame;

    [self createRawMouseOverlayWindowIfNeeded];

    targetOrigin = QSSRawMouseOverlayOrigin(snapshot);
    targetFrame = NSMakeRect(targetOrigin.x, targetOrigin.y,
        QSSRawMouseOverlayWidth, QSSRawMouseOverlayHeight);

    if (!rawMouseOverlayPresented || ![rawMouseOverlayWindow isVisible])
    {
        NSRect startFrame = [self rawMouseSwitchFrameInScreen];

        if (NSIsEmptyRect(startFrame))
            startFrame = targetFrame;

        [rawMouseOverlayWindow setAlphaValue:NSIsEmptyRect(startFrame) ? 1.0f : 0.0f];
        [rawMouseOverlayWindow setFrame:startFrame display:NO];
        [rawMouseOverlayWindow orderFrontRegardless];

        [NSAnimationContext beginGrouping];
        [[NSAnimationContext currentContext] setDuration:0.22f];
        [[rawMouseOverlayWindow animator] setAlphaValue:1.0f];
        [[rawMouseOverlayWindow animator] setFrame:targetFrame display:YES];
        [NSAnimationContext endGrouping];

        rawMouseOverlayPresented = YES;
        return;
    }

    [rawMouseOverlayWindow setAlphaValue:1.0f];
    [rawMouseOverlayWindow setFrame:targetFrame display:YES];
    [rawMouseOverlayWindow orderFrontRegardless];
}

- (void)updateRawMousePermissionOverlay:(NSTimer *)timer
{
    QSSSystemSettingsWindowSnapshot snapshot;

    (void)timer;

    if (QSSInputMonitoringIsGranted())
    {
        [self refreshRawMouseSwitchState];
        return;
    }

    if (rawMouseDragCompleted)
    {
        if (rawMouseOverlayWindow)
            [rawMouseOverlayWindow orderOut:nil];
        rawMouseOverlayPresented = NO;
        return;
    }

    if (!QSSCopySystemSettingsWindowSnapshot(&snapshot))
    {
        if (rawMouseOverlayWindow)
            [rawMouseOverlayWindow orderOut:nil];
        rawMouseOverlayPresented = NO;
        return;
    }

    [self refreshRawMouseOverlayContent];
    [self showRawMouseOverlayWithSnapshot:snapshot];
}

- (void)startRawMousePermissionAssistant
{
    NSNotificationCenter *workspaceNotificationCenter;

    if (rawMouseOverlayTimer)
        [rawMouseOverlayTimer invalidate];
    [rawMouseOverlayTimer release];
    rawMouseOverlayTimer = [[NSTimer scheduledTimerWithTimeInterval:0.20f
                                                             target:self
                                                           selector:@selector(updateRawMousePermissionOverlay:)
                                                           userInfo:nil
                                                            repeats:YES] retain];

    workspaceNotificationCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
    if (!rawMouseActivationObserver)
    {
        rawMouseActivationObserver = [workspaceNotificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
                                                                              object:nil
                                                                               queue:[NSOperationQueue mainQueue]
                                                                          usingBlock:^(NSNotification *note) {
            (void)note;
            [self updateRawMousePermissionOverlay:nil];
            [self refreshRawMouseSwitchState];
        }];
    }

    [self updateRawMousePermissionOverlay:nil];
}

- (void)stopRawMousePermissionAssistant
{
    NSNotificationCenter *workspaceNotificationCenter;

    if (rawMouseOverlayTimer)
    {
        [rawMouseOverlayTimer invalidate];
        [rawMouseOverlayTimer release];
        rawMouseOverlayTimer = nil;
    }

    if (rawMouseActivationObserver)
    {
        workspaceNotificationCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
        [workspaceNotificationCenter removeObserver:rawMouseActivationObserver];
        rawMouseActivationObserver = nil;
    }

    if (rawMouseOverlayWindow)
        [rawMouseOverlayWindow orderOut:nil];
    rawMouseOverlayPresented = NO;
}

- (void)startPermissionFlow
{
    if (QSSInputMonitoringIsGranted()) {
        [self refreshRawMouseSwitchState];
        return;
    }

    rawMouseDragCompleted = NO;
    (void)IOHIDRequestAccess(kIOHIDRequestTypeListenEvent);

    if (QSSOpenInputMonitoringSettings())
        [self startRawMousePermissionAssistant];
    else
        [self openMacOSInstructionsPage];
}

- (void)allowRawMousePressed:(id)sender
{
    (void)sender;
    [self startPermissionFlow];
}

- (void)rawMouseSwitchToggled:(id)sender
{
    BOOL on = [rawMouseSwitch state] == NSControlStateValueOn;

    (void)sender;
    [self setRawMouseChoice:on];
    [self storePendingRawMouse];
    [self refreshRawMouseSwitchState];
    if (on)
        [self startPermissionFlow];
    else
        [self stopRawMousePermissionAssistant];
}

#pragma mark - App lifecycle

- (void)applicationDidFinishLaunching:(NSNotification *)aNotification {
    NSUInteger flags;
    BOOL optionKeyPressed;
    BOOL launcherRequested;

    (void)aNotification;

    [self configureAboutMenu];
    [self configureSettingsMenu];
    [self configureHelpMenu];
    [self configureQuitMenu];
    [self installQuitKeyMonitor];
    [self configureFileMenu];
    [self removeUnusedMenus];

    flags = [NSEvent modifierFlags] & NSEventModifierFlagDeviceIndependentFlagsMask;
    optionKeyPressed = (flags & NSEventModifierFlagOption) != 0;
    launcherRequested = ([arguments argument:@"-launcher"] != nil);

    if (launcherRequested)
        [arguments removeArgument:@"-launcher"];

    if ([arguments argument:@"-nolauncher"] != nil) {
        [arguments removeArgument:@"-nolauncher"];
        [self launchQuake:self];
    } else if (!optionKeyPressed && !launcherRequested) {
        [self launchQuake:self];
    } else {
        // Build the optional launcher only when it will be shown.
        [self showLauncher];
    }
}

- (void)applicationDidBecomeActive:(NSNotification *)notification {
    (void)notification;
    /* The launcher is gone once the game runs in this process. */
    if (SDL_WasInit(0) == 0)
        [self refreshRawMouseSwitchState];
}

- (NSMenu *)applicationDockMenu:(NSApplication *)sender
{
    NSMenu *menu;
    NSMenuItem *newInstanceItem;
    NSMenuItem *launcherItem;

    (void)sender;

    /* Explicit targets: automatic validation resolves nil-target actions
       through the responder chain, which no longer reaches us once the SDL
       window takes over, leaving the items greyed out while the game runs. */
    menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    [menu setAutoenablesItems:NO];
    newInstanceItem = [[[NSMenuItem alloc] initWithTitle:@"New Instance"
                                                  action:@selector(startNewInstance:)
                                           keyEquivalent:@""] autorelease];
    [newInstanceItem setTarget:self];
    [menu addItem:newInstanceItem];

    launcherItem = [[[NSMenuItem alloc] initWithTitle:@"Open with Launcher"
                                               action:@selector(openWithLauncher:)
                                        keyEquivalent:@""] autorelease];
    [launcherItem setTarget:self];
    /* The launcher only chooses arguments for a not-yet-started game, so it
       has nothing to offer once QSSM_Main has taken over this process. */
    [launcherItem setEnabled:(SDL_WasInit(0) == 0)];
    [menu addItem:launcherItem];

    {
        NSURL *gameFolderURL = QSSGameFolderURL();
        SEL connect = @selector(connectToRecentServer:);

        QSSAddServersSection(menu, @"Recent",
                             QSSRecentServersForGameFolder(gameFolderURL), self, connect);
        QSSAddServersSection(menu, @"Bookmarks",
                             QSSBookmarksForGameFolder(gameFolderURL), self, connect);
        QSSAddModsSection(menu, QSSModsForGameFolder(gameFolderURL), self,
                          @selector(switchToMod:));
    }

    [menu addItem:[NSMenuItem separatorItem]];
    {
        NSMenuItem *folderItem = [[[NSMenuItem alloc] initWithTitle:@"Open Game Folder"
                                                             action:@selector(openQuakeFolder:)
                                                      keyEquivalent:@""] autorelease];
        [folderItem setTarget:self];
        [menu addItem:folderItem];
    }
    return menu;
}

- (IBAction)startNewInstance:(id)sender
{
    (void)sender;
    QSSLaunchNewInstance();
}

- (IBAction)openWithLauncher:(id)sender
{
    (void)sender;

    /* Disabled in the Dock menu once the game is running, so this only ever
       has to bring this instance's launcher window back to the front. */
    if (SDL_WasInit(0) != 0 || !launcherWindow)
        return;

    [launcherWindow makeKeyAndOrderFront:self];
    [NSApp activateIgnoringOtherApps:YES];
}

- (IBAction)connectToRecentServer:(id)sender
{
    id represented = [sender respondsToSelector:@selector(representedObject)] ?
        [sender representedObject] : nil;
    NSString *server = [represented isKindOfClass:[NSString class]] ? represented : nil;

    if (!QSSValidServerAddress(server))
        return;

    if (SDL_WasInit(0) == 0) {
        /* Replace, so a saved "+connect other" cannot make the game connect
           somewhere else first and then here. */
        if (serverPopUp)
            [self selectValue:server inPopUp:serverPopUp];
        else
            [arguments setArgument:@"+connect" withValue:server];
        [self launchQuake:self];
    } else {
        /* The game runs in this process, and this action is dispatched from
           the engine's event pump on the main thread, so hand the command
           straight to the running game instead of spawning a new instance. */
        Cbuf_AddText([[NSString stringWithFormat:@"connect \"%@\"\n", server] UTF8String]);
        [NSApp activateIgnoringOtherApps:YES];
    }
}

- (IBAction)switchToMod:(id)sender
{
    id represented = [sender respondsToSelector:@selector(representedObject)] ?
        [sender representedObject] : nil;
    NSString *mod = [represented isKindOfClass:[NSString class]] ? represented : nil;

    if (!QSSValidModName(mod))
        return;

    if (SDL_WasInit(0) == 0) {
        /* Replace: COM_InitFilesystem stacks a gamedir for every -game it
           finds, so appending to a saved "-game other" would launch both. */
        if (gamePopUp) {
            QuakeArguments *options = [[[QuakeArguments alloc] init] autorelease];

            /* Quake adds no -game of its own to overrule a typed one. */
            [options parseArguments:[self trimmedArgumentText]];
            if ([options argument:@"-game"]) {
                [options removeArgument:@"-game"];
                [launcherWindow makeFirstResponder:nil];
                [self setAdvancedOptionsText:options];
            }
            [self selectValue:mod inPopUp:gamePopUp];
            [self gameSelectionChanged:nil];
        } else
            [arguments setArgument:@"-game" withValue:mod];
        [self launchQuake:self];
    } else {
        /* COM_Game_f disconnects and reloads the game directory itself. */
        Cbuf_AddText([[NSString stringWithFormat:@"game \"%@\"\n", mod] UTF8String]);
        [NSApp activateIgnoringOtherApps:YES];
    }
}

- (void)showLaunchFailure:(NSString *)reason
{
    NSAlert *alert = [[[NSAlert alloc] init] autorelease];

    NSLog(@"QSS-M: unable to launch: %@", reason);
    [alert setMessageText:@"Quake couldn’t start"];
    [alert setInformativeText:reason];
    [alert runModal];
}

/* A dedicated server needs a console. Terminal opens a .command file like any
   document; scripting Terminal instead would need Automation permission. It is
   asked for by name because an editor may have claimed shell scripts. */
- (void)launchDedicatedServerWithArguments:(QuakeArguments *)launchArguments
{
    NSString *executablePath = QSSHostAppExecutablePath();
    NSURL *terminalURL = [[NSWorkspace sharedWorkspace]
        URLForApplicationWithBundleIdentifier:@"com.apple.Terminal"];
    NSString *scriptPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"QSS-M Server %@.command", [[NSUUID UUID] UUIDString]]];
    NSMutableString *script = [NSMutableString stringWithString:@"#!/bin/sh\nrm -f \"$0\"\nexec"];
    NSMutableArray *words = [NSMutableArray array];
    NSError *error = nil;

    if (!executablePath) {
        [self showLaunchFailure:@"The QSS-M application can’t be found. It may have been moved."];
        return;
    }

    [words addObject:executablePath];
    [words addObject:@"-nolauncher"];
    [words addObjectsFromArray:[launchArguments words]];
    if (![launchArguments argument:@"-mem"] && ![launchArguments argument:@"-heapsize"])
        [words addObjectsFromArray:@[ @"-mem", @"128" ]];
    for (NSString *word in words)
        [script appendFormat:@" '%@'", [word stringByReplacingOccurrencesOfString:@"'" withString:@"'\\''"]];
    [script appendString:@"\n"];

    if (![script writeToFile:scriptPath atomically:YES encoding:NSUTF8StringEncoding error:&error] ||
        ![[NSFileManager defaultManager] setAttributes:@{ NSFilePosixPermissions: @0700 }
                                          ofItemAtPath:scriptPath error:&error]) {
        [[NSFileManager defaultManager] removeItemAtPath:scriptPath error:NULL];
        [self showLaunchFailure:[error localizedDescription]];
        return;
    }
    if (!terminalURL) {
        [[NSFileManager defaultManager] removeItemAtPath:scriptPath error:NULL];
        [self showLaunchFailure:@"The dedicated server needs Terminal, which can’t be found."];
        return;
    }

    /* Wait for the answer: quitting sooner would hide a failure. */
    [launchButton setEnabled:NO];
    [[NSWorkspace sharedWorkspace] openURLs:@[ [NSURL fileURLWithPath:scriptPath] ]
                       withApplicationAtURL:terminalURL
                              configuration:[NSWorkspaceOpenConfiguration configuration]
                          completionHandler:^(NSRunningApplication *app, NSError *openError) {
        (void)app;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!openError) {
                [self stopRawMousePermissionAssistant];
                exit(0);
            }
            [[NSFileManager defaultManager] removeItemAtPath:scriptPath error:NULL];
            [launchButton setEnabled:YES];
            [self showLaunchFailure:[openError localizedDescription]];
        });
    }];
}

- (QuakeArguments *)launchArgumentsFromLauncher
{
    QuakeArguments *launchArguments = [[[QuakeArguments alloc] init] autorelease];
    QuakeArguments *options = [[[QuakeArguments alloc] init] autorelease];
    NSString *mod = [self selectedValueInPopUp:gamePopUp];
    NSString *server = [self selectedValueInPopUp:serverPopUp];

    [options parseArguments:[self trimmedArgumentText]];
    [options removeArgument:@"-nolauncher"];
    [options removeArgument:@"-launcher"];

    /* What the popups show wins. The engine stacks every -game it finds and
       runs every +connect, so typed ones have to go rather than be outvoted. */
    if (mod) {
        [options removeArgument:@"-game"];
        [launchArguments addArgument:@"-game" withValue:mod];
    }
    if (server)
        [options removeArgument:@"+connect"];
    [launchArguments appendArguments:options];
    if (server)
        [launchArguments addArgument:@"+connect" withValue:server];
    return launchArguments;
}

- (IBAction)launchQuake:(id)sender {
    BOOL fromLauncher = (argumentTextField != nil);
    const char *executableFileSystemPath;
    NSString *executablePath;
    NSString *path;
    NSNumber *rawMouse;
    QuakeArguments *launchArguments;
    int argc;

    (void)sender;

    launchArguments = [(fromLauncher ? [self launchArgumentsFromLauncher] : arguments) retain];

    if (fromLauncher) {
        [self saveLauncherChoices];
        if ([launchArguments argument:@"-dedicated"] != nil) {
            [self launchDedicatedServerWithArguments:launchArguments];
            [launchArguments release];
            return;
        }
    }

    executablePath = QSSHostAppExecutablePath();
    executableFileSystemPath = [executablePath fileSystemRepresentation];
    path = [QSSGameFolderURL() path];
    if (!executableFileSystemPath || !path ||
        ![[NSFileManager defaultManager] changeCurrentDirectoryPath:path]) {
        [launchArguments release];
        [self showLaunchFailure:[NSString stringWithFormat:
            @"The game folder can’t be opened:\n%@\n\nKeep QSS-M in your Quake folder, next to id1.",
            path ? path : @"(unknown)"]];
        /* Without the launcher there is no window to go back to. */
        if (!fromLauncher)
            exit(1);
        return;
    }

    if (fromLauncher)
        rawMouse = [self rawMouseChoice];
    else
        rawMouse = [[NSUserDefaults standardUserDefaults] boolForKey:QSSPrefPendingRawMouseKey] ?
            [NSNumber numberWithBool:YES] : nil;
    if ([launchArguments argument:@"-dedicated"] != nil)
        rawMouse = nil;
    else
        [self clearPendingRawMouse];
    if (rawMouse) {
        /* First, so that anything the player asked for runs after it. */
        QuakeArguments *withRawMouse = [[QuakeArguments alloc] init];

        [withRawMouse addArgument:[@"+" stringByAppendingString:QSSRawMouseCvar]
                        withValue:[rawMouse boolValue] ? @"2" : @"0"];
        [withRawMouse appendArguments:launchArguments];
        [launchArguments release];
        launchArguments = withRawMouse;
    }

    argc = [launchArguments count] + 1;
    {
        char *argv[argc + 1];
        argv[0] = (char *)executableFileSystemPath;
        [launchArguments setArguments:argv + 1];
        argv[argc] = NULL;

        [self stopRawMousePermissionAssistant];
        if (launcherWindow)
            [launcherWindow close];

        int status = QSSM_Main(argc, argv);
        [launchArguments release];
        exit(status);
    }
}

- (IBAction)cancel:(id)sender {
    (void)sender;

    [self quitNow];
}

- (void)quitNow
{
    quitKeyDown = NO;
    [self cancelQuitHold];

    /* Once SDL is running, let the engine perform its normal quit sequence. */
    if (SDL_WasInit(0) != 0) {
        SDL_Event event = {0};
        event.type = SDL_EVENT_QUIT;
        if (SDL_PushEvent(&event))
            return;
    }

    /* Quit cancels. macOS quits us through terminate: instead, which keeps it. */
    if (launcherStack)
        [self clearPendingRawMouse];
    [self stopRawMousePermissionAssistant];
    exit(0);
}

- (void)quitShortcutNow
{
    quitKeyDown = NO;
    [self cancelQuitHold];
    if (SDL_WasInit(0) != 0)
        Host_QueueConfirmedQuit();
    else
        [self quitNow];
}

- (IBAction)showSettings:(id)sender
{
    (void)sender;

    if (SDL_WasInit(0) != 0) {
        const SDL_Scancode scancodes[] = {
            SDL_SCANCODE_LGUI, SDL_SCANCODE_COMMA,
            SDL_SCANCODE_COMMA, SDL_SCANCODE_LGUI
        };
        const SDL_Keycode keycodes[] = {
            SDLK_LGUI, SDLK_COMMA, SDLK_COMMA, SDLK_LGUI
        };
        const bool downs[] = { true, true, false, false };
        SDL_Window *focus = SDL_GetKeyboardFocus();
        size_t i;

        for (i = 0; i < sizeof(scancodes) / sizeof(scancodes[0]); ++i) {
            SDL_Event event = {0};  /* a zero timestamp is filled in by SDL_PushEvent */
            event.type = downs[i] ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.windowID = focus ? SDL_GetWindowID(focus) : 0;
            event.key.down = downs[i];
            event.key.scancode = scancodes[i];
            event.key.key = keycodes[i];
            event.key.mod = (i == 0 || i == 3) ? SDL_KMOD_NONE : SDL_KMOD_GUI;
            SDL_PushEvent(&event);
        }
        return;
    }

    [launcherWindow makeKeyAndOrderFront:self];
    [NSApp activateIgnoringOtherApps:YES];
}

- (IBAction)showAboutPanel:(id)sender {
    if (aboutWindow) {
        [aboutWindow makeKeyAndOrderFront:self];
        [NSApp activateIgnoringOtherApps:YES];
        return;
    }

    NSString *githubDisplay = @"github.com/timbergeron/QSS-M";
    NSString *versionString = [[[NSBundle mainBundle] infoDictionary] objectForKey:@"CFBundleShortVersionString"];
    if (!versionString)
        versionString = @"";

    NSRect frame = NSMakeRect(0, 0, 480, 260);
    aboutWindow = [[NSWindow alloc] initWithContentRect:frame
                                                        styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];

    [aboutWindow setReleasedWhenClosed:NO];

    NSView *contentView = [aboutWindow contentView];
    NSRect bounds = [contentView bounds];

    NSImage *appIcon = [NSApp applicationIconImage];
    CGFloat iconSize = 128.0f;
    CGFloat iconX = (NSWidth(bounds) - iconSize) / 2.0f;
    CGFloat iconY = NSMaxY(bounds) - iconSize - 20.0f;
    NSImageView *imageView = [[[NSImageView alloc] initWithFrame:NSMakeRect(iconX, iconY, iconSize, iconSize)] autorelease];
    [imageView setImage:appIcon];
    [imageView setImageScaling:NSImageScaleProportionallyUpOrDown];
    [contentView addSubview:imageView];

    CGFloat textWidth = 260.0f;
    CGFloat textX = (NSWidth(bounds) - textWidth) / 2.0f;
    CGFloat titleY = iconY - 28.0f;
    CGFloat versionY = titleY - 22.0f;
    CGFloat linkY = versionY - 16.0f;

    NSTextField *titleField = [[[NSTextField alloc] initWithFrame:NSMakeRect(textX, titleY, textWidth, 24)] autorelease];
    [titleField setBezeled:NO];
    [titleField setDrawsBackground:NO];
    [titleField setEditable:NO];
    [titleField setSelectable:NO];
    [titleField setAlignment:NSTextAlignmentCenter];
    [titleField setFont:[NSFont boldSystemFontOfSize:18.0f]];
    [titleField setStringValue:@"QSS-M"];
    [contentView addSubview:titleField];

    NSTextField *versionField = [[[NSTextField alloc] initWithFrame:NSMakeRect(textX, versionY, textWidth, 20)] autorelease];
    [versionField setBezeled:NO];
    [versionField setDrawsBackground:NO];
    [versionField setEditable:NO];
    [versionField setSelectable:NO];
    [versionField setAlignment:NSTextAlignmentCenter];
    [versionField setFont:[NSFont systemFontOfSize:[NSFont systemFontSize]]];
    [versionField setStringValue:[NSString stringWithFormat:@"Version %@", versionString]];
    [contentView addSubview:versionField];

    NSButton *linkButton = [[[NSButton alloc] initWithFrame:NSMakeRect(textX, linkY, textWidth, 20)] autorelease];
    [linkButton setBordered:NO];
    [linkButton setButtonType:NSButtonTypeMomentaryChange];
    [linkButton setTarget:self];
    [linkButton setAction:@selector(openGithub:)];
    [linkButton setFont:[NSFont systemFontOfSize:[NSFont systemFontSize]]];

    NSDictionary *linkAttributes = @{
        NSForegroundColorAttributeName: QSSAboutLinkColor(),
        NSUnderlineStyleAttributeName: [NSNumber numberWithInt:NSUnderlineStyleSingle]
    };
    NSMutableAttributedString *linkTitle = [[[NSMutableAttributedString alloc] initWithString:githubDisplay attributes:linkAttributes] autorelease];
    [linkButton setAttributedTitle:linkTitle];
    [contentView addSubview:linkButton];

    NSButton *minimizeButton = [aboutWindow standardWindowButton:NSWindowMiniaturizeButton];
    if (minimizeButton)
        [minimizeButton setHidden:YES];
    NSButton *zoomButton = [aboutWindow standardWindowButton:NSWindowZoomButton];
    if (zoomButton)
        [zoomButton setHidden:YES];

    [aboutWindow center];
    [aboutWindow makeKeyAndOrderFront:self];
    [NSApp activateIgnoringOtherApps:YES];
}

- (IBAction)openQuakeFolder:(id)sender {
    NSURL *folderURL;

    (void)sender;

    folderURL = QSSGameFolderURL();
    if (!folderURL)
        folderURL = [NSURL fileURLWithPath:[[NSFileManager defaultManager] currentDirectoryPath]
                               isDirectory:YES];

    if (folderURL)
        [[NSWorkspace sharedWorkspace] openURL:folderURL];
}

- (IBAction)openGithub:(id)sender {
    (void)sender;
    NSURL *url = [NSURL URLWithString:@"https://github.com/timbergeron/QSS-M"];
    if (url)
        [[NSWorkspace sharedWorkspace] openURL:url];
}

- (IBAction)showKeyboardShortcutsPanel:(id)sender {
    (void)sender;

    [self createKeyboardShortcutsWindowIfNeeded];
    [self layoutKeyboardShortcutsTableColumns];
    [keyboardShortcutsWindow center];
    [keyboardShortcutsWindow makeKeyAndOrderFront:self];
    [keyboardShortcutsWindow makeFirstResponder:keyboardShortcutsSearchField];
    [NSApp activateIgnoringOtherApps:YES];
}

- (IBAction)openWebsite:(id)sender {
    (void)sender;
    NSURL *url = [NSURL URLWithString:@"https://qssm.quakeone.com/"];
    if (url)
        [[NSWorkspace sharedWorkspace] openURL:url];
}

- (void) dealloc {
    [self stopRawMousePermissionAssistant];
    if (quitKeyMonitor)
        [NSEvent removeMonitor:quitKeyMonitor];
    [quitKeyMonitor release];
    [quitHoldTimer invalidate];
    [quitHoldTimer release];
    [quitHoldProgressTimer invalidate];
    [quitHoldProgressTimer release];
    [quitHoldDismissTimer invalidate];
    [quitHoldDismissTimer release];
    [quitHoldOverlayWindow orderOut:nil];
    [quitHoldOverlayWindow release];
    [rawMouseOverlayWindow release];
    [rawMouseOverlayArrowField release];
    [rawMouseOverlayTitleField release];
    [rawMouseOverlayDragSourceView release];
    [gamePopUp release];
    [serverPopUp release];
    [rawMouseSwitch release];
    [rawMouseChoices release];
    [rawMouseDetailLabel release];
    [rawMouseAllowButton release];
    [advancedButton release];
    [advancedSummaryLabel release];
    [advancedBody release];
    [launcherStack release];
    [argumentTextField release];
    [argumentCompletionGhostLabel release];
    [addArgumentButton release];
    [helperLabel release];
    [presetArgumentsMenu release];
    [aboutWindow release];
    [arguments release];
    [keyboardShortcutsWindow setDelegate:nil];
    [keyboardShortcutsWindow release];
    [keyboardShortcutsSearchField release];
    [keyboardShortcutsTableView release];
    [keyboardShortcutRows release];
    [filteredKeyboardShortcutRows release];
    [launchButton release];
    [cancelButton release];
    [super dealloc];
}

@end
