#pragma once
#import <UIKit/UIKit.h>

#import "Sheet.h"

// "Remap Controls" (Controls tab, Controller): each driving action of the game's controller
// Configuration 1 and its control, which a tap or A changes (docs/DESIGN.md, "Remap Controls").
// The binds are PSSettings.driveBinds; a change goes to the game at once (src/runtime/remap.h). Also
// shown over the game, from the in-game menu.
PSSheet* PSRemapSheet(void);
// Gives the saved binds to the game, before it starts or while it runs. Any thread.
void PSApplyDriveBinds(void);
