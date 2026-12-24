#pragma once
// The overhauls' files: the player's own downloads, found in a "mods" folder or picked in Files, and what this
// iPhone makes of them for this port (src/modbuild). None of it is in the app.
#import <Foundation/Foundation.h>

typedef NS_ENUM(NSInteger, PSMod) { PSModDirectorsCut, PSModReformed, PSModExposed, PSModTriCity };  // (as modbuild::Mod)
constexpr NSInteger kPSModCount = 4;

NSString* PSModName(PSMod mod);
NSString* PSModDownload(PSMod mod);  // the file's name, as the mod's page has it
NSString* PSModsDir();               // "mods" in the app's folder in Files; made when it isn't there

// Another folder of the player's (in Downloads, say): iOS lets the app into it once it was picked. nil: none.
NSURL* PSOtherModsFolder();
BOOL PSSetOtherModsFolder(NSURL* url);  // nil: forgets it

// A download that is there.
@interface PSFoundMod : NSObject
@property(nonatomic) PSMod mod;
@property(nonatomic, copy) NSURL* url;
@property(nonatomic, copy) NSString* mark;  // tells this download from another: its size
@property(nonatomic) BOOL scoped;           // (its folder isn't the app's)
@end

// Looks at both folders, off the main thread. `odd`: a line for each archive that is none of the supported mods.
void PSScanMods(void (^done)(NSArray<PSFoundMod*>* found, NSArray<NSString*>* odd));
// What a picked file is, by what is in it. nil: none of them, `why` says it.
PSFoundMod* PSIdentifyMod(NSURL* url, NSString** why);

// Not on the main thread. nil: built. @"": stopped. Else what went wrong; one built before stays then.
NSString* PSBuildMod(PSFoundMod* mod, NSString* iso, BOOL (^progress)(double));

NSString* PSBuiltModDir(PSMod mod);  // nil: not built, or by an older version of the app that made it differently
BOOL PSModIsOutdated(PSMod mod);
NSString* PSBuiltModMark(PSMod mod);
uint64_t PSBuiltModBytes(PSMod mod);
NSString* PSBuiltModFile(PSMod mod, NSString* name);  // nil: not there
void PSRemoveMod(PSMod mod);
void PSClearModLeftovers();  // of a build the app was closed during

// Downloads that aren't to be built by themselves: the player stopped it, or removed the mod.
BOOL PSModIsPassedOver(NSString* mark);
void PSPassOverMod(NSString* mark, BOOL over);

// The Challenge Series Expansion pack's file, when it is installed. nil: it isn't.
NSString* PSChallengeDlc();

// Undercover Exposed's options are part of what is built: made again (a second or so) if they changed. Before the game boots,
// or while it runs (one at a time): its new cars then stay as they were.
void PSApplyExposedOptions(NSString* iso, BOOL running);
