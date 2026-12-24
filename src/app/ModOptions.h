#pragma once
// An overhaul's Extra Options, one list for the launcher and the in-game menu. Their values: PSSettings.modOptionValues.
#import <Foundation/Foundation.h>

#import "Mods.h"

typedef NS_ENUM(NSInteger, PSModRowKind) {
  PSModRowSwitch,
  PSModRowChoice,
  PSModRowNote,    // a small text, under the row before it
  PSModRowGet,     // the launcher's: how to add `mod`, and the button that removes it
  PSModRowRemove,
};

@interface PSModRow : NSObject
@property(nonatomic) PSModRowKind kind;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* help;            // nil: none (a note's text)
@property(nonatomic, copy) NSString* name;            // the option
@property(nonatomic, copy) NSArray<NSString*>* names; // a choice's, in the order of its values
@property(nonatomic) BOOL part;                       // other rows show only while it is on
@property(nonatomic) BOOL enabled;
@property(nonatomic) BOOL atPlay;                     // only as the game starts, or for a new career: not in the in-game menu
@property(nonatomic) PSMod mod;
@end

// The rows as the settings are now.
NSArray<PSModRow*>* PSModRows(PSMod overhaul);
// The overhaul that is on, with its files there. NO: none.
BOOL PSOverhaulOn(PSMod* mod);
