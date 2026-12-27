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

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import "QuakeArguments.h"

extern NSString *FQPrefCommandLineKey;

@interface AppController : NSObject <NSTextFieldDelegate, NSSearchFieldDelegate, NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate> {
    IBOutlet NSWindow *launcherWindow;

    NSStackView *launcherStack;
    NSPopUpButton *gamePopUp;
    NSPopUpButton *serverPopUp;
    NSSwitch *rawMouseSwitch;
    NSTextField *rawMouseDetailLabel;
    NSButton *rawMouseAllowButton;
    NSButton *advancedButton;
    NSTextField *advancedSummaryLabel;
    BOOL argumentCompletionDismissed;
    BOOL gameGiven; /* on the command line */
    BOOL serverGiven;
    NSMutableDictionary *rawMouseChoices; /* NSNumber by mod, @"" for Quake */
    NSStackView *advancedBody;
    NSTextField *argumentTextField;
    NSTextField *argumentCompletionGhostLabel;
    NSButton *addArgumentButton;
    NSMenu *presetArgumentsMenu;
    NSTextField *helperLabel;
    NSButton *cancelButton;
    NSButton *launchButton;
    NSWindow *aboutWindow;

    NSWindow *rawMouseOverlayWindow;
    NSTextField *rawMouseOverlayArrowField;
    NSTextField *rawMouseOverlayTitleField;
    NSView *rawMouseOverlayDragSourceView;
    NSTimer *rawMouseOverlayTimer;
    id rawMouseActivationObserver;
    BOOL rawMouseOverlayPresented;
    BOOL rawMouseDragCompleted;

    NSWindow *keyboardShortcutsWindow;
    NSSearchField *keyboardShortcutsSearchField;
    NSTableView *keyboardShortcutsTableView;
    NSArray *keyboardShortcutRows;
    NSArray *filteredKeyboardShortcutRows;

    id quitKeyMonitor;
    NSTimer *quitHoldTimer;
    NSTimer *quitHoldProgressTimer;
    NSTimer *quitHoldDismissTimer;
    NSPanel *quitHoldOverlayWindow;
    id quitHoldOverlayView;
    NSMenuItem *warnBeforeQuittingItem;
    BOOL quitKeyDown;
    CFAbsoluteTime quitHoldStartedAt;

    QuakeArguments *arguments;
}

- (IBAction)launchQuake:(id)sender;
- (IBAction)cancel:(id)sender;
- (IBAction)showAboutPanel:(id)sender;
- (IBAction)showSettings:(id)sender;
- (IBAction)showKeyboardShortcutsPanel:(id)sender;
- (IBAction)openWithLauncher:(id)sender;
- (IBAction)startNewInstance:(id)sender;
- (IBAction)connectToRecentServer:(id)sender;
- (IBAction)switchToMod:(id)sender;
- (IBAction)openQuakeFolder:(id)sender;
- (IBAction)openGithub:(id)sender;
- (IBAction)openWebsite:(id)sender;
- (void)handleCommandQEventDown:(BOOL)down;

@end
