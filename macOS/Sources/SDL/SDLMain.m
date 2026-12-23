/*   SDLMain.m - main entry point for our Cocoa-ized SDL app
       Initial Version: Darrell Walisser <dwaliss1@purdue.edu>
       Non-NIB-Code & other changes: Max Horn <max@quendi.de>

    Feel free to customize this file to suit your needs
*/

#import <SDL3/SDL.h>
#import "SDLMain.h"
#import <UserNotifications/UserNotifications.h>
#import <sys/param.h> /* for MAXPATHLEN */
#import <unistd.h>

int    gArgc;
char  **gArgv;
BOOL   gFinderLaunch;
BOOL   gCalledAppMainline = FALSE;

/* woods: show download progress, player and notification counts on the Dock icon

   Notification counts use the stock system badge. Progress and players share a
   custom content view that redraws the app icon plus a Chrome-style ring at the
   bottom-right: progress while there is some, otherwise the player count with
   the ring showing how full the server is. AppKit draws the notification badge
   over either form of the tile. */

#define DOCKBADGE_R (0x8f / 255.0)
#define DOCKBADGE_G (0x58 / 255.0)
#define DOCKBADGE_B (0x48 / 255.0)

@interface QSSDockProgressView : NSView
{
    float progress;     /* 0..1 of the ring */
    NSString *glyph;    /* text inside the ring, or nil for a download arrow */
}
- (void) setProgress:(float)p glyph:(NSString *)g;
@end

@implementation QSSDockProgressView

- (void) setProgress:(float)p glyph:(NSString *)g
{
    progress = p;
    if (g != glyph)
    {
        [glyph release];
        glyph = [g copy];
    }
    [self setNeedsDisplay:YES];
}

- (void) drawRect:(NSRect)rect
{
    NSRect b = [self bounds];

    /* draw the normal application icon underneath */
    [[NSApp applicationIconImage] drawInRect:b fromRect:NSZeroRect
        operation:NSCompositingOperationCopy fraction:1.0];

    /* white disc anchored at the bottom-right (non-flipped coords: y grows up) */
    CGFloat radius = b.size.width * 0.20;
    CGFloat margin = b.size.width * 0.02;
    NSPoint c = NSMakePoint(b.size.width - radius - margin, radius + margin);
    NSRect discRect = NSMakeRect(c.x - radius, c.y - radius, radius * 2.0, radius * 2.0);

    NSBezierPath *disc = [NSBezierPath bezierPathWithOvalInRect:discRect];
    [[NSColor whiteColor] setFill];
    [disc fill];

    /* progress ring sits flush with the disc edge (no white rim outside it),
       like Chrome: a thin track + coloured arc for the completed fraction */
    CGFloat ringWidth = radius * 0.22;
    CGFloat ringRadius = radius - ringWidth * 0.5;	/* outer edge = disc edge */
    NSColor *fg = [NSColor colorWithSRGBRed:DOCKBADGE_R green:DOCKBADGE_G blue:DOCKBADGE_B alpha:1.0];

    NSBezierPath *track = [NSBezierPath bezierPath];
    [track appendBezierPathWithArcWithCenter:c radius:ringRadius startAngle:0.0 endAngle:360.0];
    [track setLineWidth:ringWidth];
    [[NSColor colorWithWhite:0.85 alpha:1.0] setStroke];
    [track stroke];

    if (progress > 0.0f)
    {
        /* Draw the completed arc with a subtle gradient (like Chrome) by clipping
           to the stroked arc and filling it with an NSGradient. Built with Core
           Graphics so it works below 10.14 (no -[NSBezierPath CGPath]). */
        CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
        CGFloat sweep = MIN(progress, 1.0f) * (CGFloat)(2.0 * M_PI);

        CGContextSaveGState(ctx);
        if (sweep >= (CGFloat)(2.0 * M_PI) - 0.001f)
            CGContextAddArc(ctx, c.x, c.y, ringRadius, 0.0f, (CGFloat)(2.0 * M_PI), 0);
        else /* clockwise from 12 o'clock */
            CGContextAddArc(ctx, c.x, c.y, ringRadius, (CGFloat)M_PI_2, (CGFloat)M_PI_2 - sweep, 1);
        CGContextSetLineWidth(ctx, ringWidth);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextReplacePathWithStrokedPath(ctx);
        CGContextClip(ctx);

        NSGradient *grad = [[[NSGradient alloc]
            initWithStartingColor:[fg shadowWithLevel:0.18]
                      endingColor:[fg highlightWithLevel:0.22]] autorelease];
        [grad drawInRect:discRect angle:65.0];	/* lighter toward the upper-right */
        CGContextRestoreGState(ctx);
    }

    if (!glyph)
    {
        CGFloat h = radius * 0.42;
        NSBezierPath *arrow = [NSBezierPath bezierPath];
        [arrow moveToPoint:NSMakePoint(c.x, c.y + h)];
        [arrow lineToPoint:NSMakePoint(c.x, c.y - h)];
        [arrow moveToPoint:NSMakePoint(c.x - h * 0.75, c.y - h * 0.25)];
        [arrow lineToPoint:NSMakePoint(c.x, c.y - h)];
        [arrow lineToPoint:NSMakePoint(c.x + h * 0.75, c.y - h * 0.25)];
        [arrow setLineWidth:radius * 0.17];
        [arrow setLineCapStyle:NSLineCapStyleRound];
        [arrow setLineJoinStyle:NSLineJoinStyleRound];
        [fg setStroke];
        [arrow stroke];
        return;
    }

    /* centre the digits by cap height: the line box sits visibly low */
    static const CGFloat glyphScale[] = { 1.05, 0.85, 0.62 };
    NSUInteger digits = MAX((NSUInteger)1, MIN([glyph length], (NSUInteger)3));
    NSFont *font = [NSFont boldSystemFontOfSize:radius * glyphScale[digits - 1]];
    NSDictionary *attrs = [NSDictionary dictionaryWithObjectsAndKeys:
        font, NSFontAttributeName,
        fg, NSForegroundColorAttributeName,
        nil];
    NSSize ts = [glyph sizeWithAttributes:attrs];
    [glyph drawAtPoint:NSMakePoint(c.x - ts.width * 0.5,
                                   c.y - [font capHeight] * 0.5 + [font descender])
        withAttributes:attrs];
}

@end

static QSSDockProgressView *dockProgressView = nil;
static NSUInteger dockNotificationCount = 0;

void Sys_ClearDockNotificationBadge (void)
{
    dispatch_block_t apply = ^{
        @autoreleasepool {
            NSDockTile *tile;

            dockNotificationCount = 0;
            tile = [NSApp dockTile];
            if (tile && [tile badgeLabel] != nil)
            {
                [tile setBadgeLabel:nil];
                [tile display];
            }
        }
    };
    if ([NSThread isMainThread])
        apply();
    else
        dispatch_async (dispatch_get_main_queue(), apply);
}

void Sys_IncrementDockNotificationBadge (void)
{
    /* Discord notifications are queued from the engine thread today, but keep
       all AppKit access on the main thread if that ever changes. */
    dispatch_block_t apply = ^{
        @autoreleasepool {
            NSDockTile *tile = [NSApp dockTile];
            NSString *label;

            /* count first so the unread state survives even if the tile is
               somehow unavailable; the next increment redraws the total. */
            if (dockNotificationCount < NSUIntegerMax)
                dockNotificationCount++;

            if (!tile)
                return;

            label = (dockNotificationCount > 99)
                ? @"99+"
                : [NSString stringWithFormat:@"%lu", (unsigned long)dockNotificationCount];
            [tile setBadgeLabel:label];
            [tile display];
        }
    };
    if ([NSThread isMainThread])
        apply();
    else
        dispatch_async (dispatch_get_main_queue(), apply);
}

static float dockProgress = -1.0f;	/* <0 when there is none */
static BOOL dockPortProbe = NO;
static int dockPlayers = 0;
static int dockMaxPlayers = 0;

/* Redraw the ring from everything that can occupy it, so clearing one source
   reveals the other instead of removing it. Main thread only. */
static void RefreshDockRing (void)
{
    NSDockTile *tile = [NSApp dockTile];
    if (!tile)
        return;
    if (dockProgress >= 0.0f || dockPlayers > 0)
    {
        if (!dockProgressView)
            dockProgressView = [[QSSDockProgressView alloc] initWithFrame:NSMakeRect(0, 0, 128, 128)];
        if (dockProgress >= 0.0f)
            [dockProgressView setProgress:dockProgress glyph:(dockPortProbe ? @"P" : nil)];
        else
            /* keep a visible gap until the server is really full */
            [dockProgressView setProgress:(dockPlayers >= dockMaxPlayers ? 1.0f :
                                           MIN((float)dockPlayers / dockMaxPlayers, 0.9f))
                                    glyph:[NSString stringWithFormat:@"%d", dockPlayers]];
        if ([tile contentView] != dockProgressView)
            [tile setContentView:dockProgressView];
        [tile display];
    }
    else if ([tile contentView] != nil)
    {
        /* restore the default Dock icon when there's nothing to show */
        [tile setContentView:nil];
        [tile display];
    }
}

void Sys_SetDockProgress (float fraction, int port_probe)
{
    /* the arguments are captured by value; all AppKit access happens inside the
       block so the function is safe to call from any thread. */
    dispatch_block_t apply = ^{
        @autoreleasepool {
            dockProgress = fraction;
            dockPortProbe = (port_probe != 0);
            RefreshDockRing ();
        }
    };
    if ([NSThread isMainThread])
        apply();
    else
        dispatch_async (dispatch_get_main_queue(), apply);
}

void Sys_SetDockPlayers (int players, int maxplayers)
{
    dispatch_block_t apply = ^{
        @autoreleasepool {
            dockPlayers = players;
            dockMaxPlayers = maxplayers;
            RefreshDockRing ();
        }
    };
    if ([NSThread isMainThread])
        apply();
    else
        dispatch_async (dispatch_get_main_queue(), apply);
}

/* woods #playerbadge: tell someone in another app that a player joined or wrote to them */

static NSString * const playerAlertIdentifier = @"player-alert";
static BOOL playerAlertWanted = NO;	/* main thread only */

@interface QSSNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation QSSNotificationDelegate
/* Clicking the notification returns to the game. Without the presentation
   callback, nothing is shown while the game is already in front. */
- (void) userNotificationCenter:(UNUserNotificationCenter *)center
 didReceiveNotificationResponse:(UNNotificationResponse *)response
          withCompletionHandler:(void (^)(void))completionHandler
{
    (void)center;
    (void)response;
    dispatch_async (dispatch_get_main_queue(), ^{
        [NSApp unhide:nil];
        for (NSWindow *window in [NSApp windows])
            if ([window isMiniaturized])
                [window deminiaturize:nil];
        [NSApp activateIgnoringOtherApps:YES];
    });
    completionHandler ();
}
@end

/* nil when run outside the app bundle, where asking for the centre throws */
static UNUserNotificationCenter *PlayerAlertCenter (void)
{
    static UNUserNotificationCenter *center = nil;
    static dispatch_once_t once;

    dispatch_once (&once, ^{
        NSBundle *bundle = [NSBundle mainBundle];
        if ([bundle bundleIdentifier] && [[bundle bundlePath] hasSuffix:@".app"])
        {
            center = [[UNUserNotificationCenter currentNotificationCenter] retain];
            [center setDelegate:[[QSSNotificationDelegate alloc] init]];	/* a weak property: ours to keep */
        }
    });
    return center;
}

void Sys_PreparePlayerAlert (void)
{
    static BOOL asked = NO;

    if (asked)
        return;
    asked = YES;
    @autoreleasepool {
        /* macOS prompts only the first time and remembers the answer */
        [PlayerAlertCenter () requestAuthorizationWithOptions:UNAuthorizationOptionAlert
            completionHandler:^(BOOL granted, NSError *error) {
                (void)granted;
                (void)error;
            }];
    }
}

void Sys_ShowPlayerAlert (const char *title, const char *body)
{
    @autoreleasepool {
        UNUserNotificationCenter *center = PlayerAlertCenter ();
        UNMutableNotificationContent *content = [[[UNMutableNotificationContent alloc] init] autorelease];
        NSString *titleString = [NSString stringWithUTF8String:title];
        NSString *bodyString = [NSString stringWithUTF8String:body];

        if (!center)
        {
            [NSApp requestUserAttention:NSInformationalRequest];
            return;
        }
        [content setTitle:titleString ? titleString : @"QSS-M"];
        [content setBody:bodyString ? bodyString : @""];

        playerAlertWanted = YES;
        [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *settings) {
            BOOL allowed = [settings authorizationStatus] == UNAuthorizationStatusAuthorized &&
                           [settings alertSetting] == UNNotificationSettingEnabled;
            dispatch_async (dispatch_get_main_queue(), ^{
                if (!playerAlertWanted)
                    return;	/* withdrawn in the meantime */
                if (allowed)
                    [center addNotificationRequest:
                        [UNNotificationRequest requestWithIdentifier:playerAlertIdentifier
                                                             content:content
                                                             trigger:nil]
                        withCompletionHandler:nil];
                else
                    [NSApp requestUserAttention:NSInformationalRequest];
            });
        }];
    }
}

void Sys_ClearPlayerAlert (void)
{
    @autoreleasepool {
        NSArray *identifiers = [NSArray arrayWithObject:playerAlertIdentifier];

        playerAlertWanted = NO;
        [PlayerAlertCenter () removePendingNotificationRequestsWithIdentifiers:identifiers];
        [PlayerAlertCenter () removeDeliveredNotificationsWithIdentifiers:identifiers];
    }
}

void Sys_HideInactiveApp (void)
{
    @autoreleasepool {
        if (![NSApp isActive])
            [NSApp hide:nil];
    }
}

/* The main class of the application, the application's delegate */
@implementation SDLMain

/* Set the working directory to the .app's parent directory */
- (void) setupWorkingDirectory:(BOOL)shouldChdir
{
    if (shouldChdir)
    {
        char parentdir[MAXPATHLEN];
		CFURLRef url = CFBundleCopyBundleURL(CFBundleGetMainBundle());
		CFURLRef url2 = CFURLCreateCopyDeletingLastPathComponent(0, url);
		if (CFURLGetFileSystemRepresentation(url2, true, (UInt8 *)parentdir, MAXPATHLEN)) {
	        assert ( chdir (parentdir) == 0 );   /* chdir to the binary app's parent */
		}
		CFRelease(url);
		CFRelease(url2);
	}

}

/* Called when the internal event loop has just started running */
- (void) applicationDidFinishLaunching: (NSNotification *) note
{
    int status;

    /* Set the working directory to the .app's parent directory */
    [self setupWorkingDirectory:gFinderLaunch];

    /* Hand off to main application code */
    gCalledAppMainline = TRUE;
    status = QSSM_Main (gArgc, gArgv);

    /* We're done, thank you for playing */
    exit(status);
}
@end


#ifdef main
#  undef main
#endif


static int IsRootCwd()
{
    char buf[MAXPATHLEN];
    char *cwd = getcwd(buf, sizeof (buf));
    return (cwd && (strcmp(cwd, "/") == 0));
}

static int IsFinderLaunch(const int argc, char **argv)
{
    /* -psn_XXX is passed if we are launched from Finder, SOMETIMES */
    if ( (argc >= 2) && (strncmp(argv[1], "-psn", 4) == 0) ) {
        return 1;
    } else if ((argc == 1) && IsRootCwd()) {
        /* we might still be launched from the Finder; on 10.9+, you might not
        get the -psn command line anymore. If there's no
        command line, and if our current working directory is "/", it
        might as well be a Finder launch. */
        return 1;
    }
    return 0;  /* not a Finder launch. */
}

/* Main entry point to executable - should *not* be SDL_main! */
int main (int argc, char **argv)
{
    /* Copy the arguments into a global variable */
    if (IsFinderLaunch(argc, argv)) {
        gArgv = (char **) SDL_malloc(sizeof (char *) * 2);
        gArgv[0] = argv[0];
        gArgv[1] = NULL;
        gArgc = 1;
        gFinderLaunch = YES;
    } else {
        int i;
        gArgc = argc;
        gArgv = (char **) SDL_malloc(sizeof (char *) * (argc+1));
        for (i = 0; i <= argc; i++)
            gArgv[i] = argv[i];
        gFinderLaunch = NO;
    }

    NSApplicationMain (argc, (const char**) argv);
    return 0;
}
