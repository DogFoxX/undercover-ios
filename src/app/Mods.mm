#import "Mods.h"

#import <UIKit/UIKit.h>

#include "../core/content.h"
#include "../core/known_dlc.h"
#include "../core/log.h"
#include "../modbuild/archive.h"
#include "../modbuild/build.h"
#import "Shared.h"

static NSString* const kFolderKey = @"otherModsFolder";
static NSString* const kPassedKey = @"modsPassedOver";

@implementation PSFoundMod
@end

NSString* PSModName(PSMod mod) {
  return @[ @"Director's Cut", @"Project Reformed", @"Undercover Exposed", @"Retextured Tri-City" ][NSUInteger(mod)];
}
NSString* PSModDownload(PSMod mod) {
  return @[ @"nfsucdirectorscutmod.zip", @"Project R 8.0 (v1.2).rar", @"UCE 1.4.4.7z", @"RetexturedTriCity.rar" ][NSUInteger(mod)];
}

NSString* PSModsDir() {
  NSString* dir = [PSRoot() stringByAppendingPathComponent:@"mods"];
  [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
  return dir;
}

// ---- the player's other folder ----

NSURL* PSOtherModsFolder() {
  NSData* d = [NSUserDefaults.standardUserDefaults dataForKey:kFolderKey];
  if (!d) return nil;
  BOOL stale = NO;
  NSURL* url = [NSURL URLByResolvingBookmarkData:d options:0 relativeToURL:nil bookmarkDataIsStale:&stale error:nil];
  if (url && stale) PSSetOtherModsFolder(url);
  return url;
}

BOOL PSSetOtherModsFolder(NSURL* url) {
  if (!url) {
    [NSUserDefaults.standardUserDefaults removeObjectForKey:kFolderKey];
    return YES;
  }
  const BOOL scoped = [url startAccessingSecurityScopedResource];
  NSError* e = nil;
  NSData* d = [url bookmarkDataWithOptions:0 includingResourceValuesForKeys:nil relativeToURL:nil error:&e];
  if (scoped) [url stopAccessingSecurityScopedResource];
  if (!d) {
    PS_LOG("mods", "folder not kept: %s", e.localizedDescription.UTF8String);
    return NO;
  }
  [NSUserDefaults.standardUserDefaults setObject:d forKey:kFolderKey];
  return YES;
}

// ---- finding ----

static NSString* Mark(NSURL* url) {
  NSNumber* size = nil;
  [url getResourceValue:&size forKey:NSURLFileSizeKey error:nil];
  return size.stringValue ?: @"";
}

PSFoundMod* PSIdentifyMod(NSURL* url, NSString** why) {
  std::string err;
  const auto a = modbuild::Archive::Open(PSStd(url.path), &err);
  const auto what = a ? modbuild::Identify(*a) : std::nullopt;
  if (!what) {
    if (why)
      *why = a ? @"it is none of the supported mods" : [NSString stringWithFormat:@"it can't be read (%@)", PSNS(err)];
    return nil;
  }
  PSFoundMod* m = [PSFoundMod new];
  m.mod = PSMod(*what), m.url = url, m.mark = Mark(url);
  return m;
}

void PSScanMods(void (^done)(NSArray<PSFoundMod*>*, NSArray<NSString*>*)) {
  static dispatch_queue_t queue;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ queue = dispatch_queue_create("mods.scan", DISPATCH_QUEUE_SERIAL); });
  dispatch_async(queue, ^{
    static NSMutableDictionary<NSString*, id>* known = [NSMutableDictionary dictionary];  // by mark: a PSFoundMod, or why it is none
    NSMutableArray<PSFoundMod*>* found = [NSMutableArray array];
    NSMutableArray<NSString*>* odd = [NSMutableArray array];
    NSMutableArray<NSURL*>* folders = [NSMutableArray arrayWithObject:[NSURL fileURLWithPath:PSModsDir()]];
    if (NSURL* other = PSOtherModsFolder()) [folders addObject:other];
    for (NSURL* folder in folders) {
      const BOOL other = folder != folders.firstObject, scoped = other && [folder startAccessingSecurityScopedResource];
      NSArray<NSURL*>* items = [NSFileManager.defaultManager contentsOfDirectoryAtURL:folder
                                                           includingPropertiesForKeys:@[ NSURLFileSizeKey, NSURLContentModificationDateKey ]
                                                                              options:NSDirectoryEnumerationSkipsHiddenFiles
                                                                                error:nil];
      items = [items sortedArrayUsingComparator:^(NSURL* a, NSURL* b) { return [a.lastPathComponent localizedStandardCompare:b.lastPathComponent]; }];
      for (NSURL* url in items) {
        if (![@[ @"zip", @"rar", @"7z" ] containsObject:url.pathExtension.lowercaseString]) continue;
        NSString* cloud = nil;  // (one that is only in iCloud so far: it is asked for, and looked at another time)
        [url getResourceValue:&cloud forKey:NSURLUbiquitousItemDownloadingStatusKey error:nil];
        if (cloud && [cloud isEqualToString:NSURLUbiquitousItemDownloadingStatusNotDownloaded]) {
          [NSFileManager.defaultManager startDownloadingUbiquitousItemAtURL:url error:nil];
          [odd addObject:[NSString stringWithFormat:@"%@ is still being downloaded from iCloud", url.lastPathComponent]];
          continue;
        }
        NSDate* date = nil;
        [url removeAllCachedResourceValues];
        [url getResourceValue:&date forKey:NSURLContentModificationDateKey error:nil];
        NSString* key = [NSString stringWithFormat:@"%@|%@|%f", url.path, Mark(url), date.timeIntervalSince1970];
        id what = known[key];
        if (!what) {
          NSString* why = nil;
          what = PSIdentifyMod(url, &why) ?: (id)why;
          known[key] = what;
          PS_LOG("mods", "%s: %s", PSStd(url.lastPathComponent).c_str(),
                 [what isKindOfClass:PSFoundMod.class] ? PSModName([(PSFoundMod*)what mod]).UTF8String : why.UTF8String);
        }
        if ([what isKindOfClass:PSFoundMod.class]) {
          ((PSFoundMod*)what).scoped = other;
          [found addObject:what];
        } else if (!other) {  // (in the player's own folder there may be anything)
          [odd addObject:[NSString stringWithFormat:@"Ignored %@: %@", url.lastPathComponent, what]];
        }
      }
      if (scoped) [folder stopAccessingSecurityScopedResource];
    }
    dispatch_async(dispatch_get_main_queue(), ^{ done(found, odd); });
  });
}

BOOL PSModIsPassedOver(NSString* mark) {
  return [[NSUserDefaults.standardUserDefaults arrayForKey:kPassedKey] containsObject:mark];
}
void PSPassOverMod(NSString* mark, BOOL over) {
  if (!mark) return;
  NSMutableArray* a = [NSMutableArray arrayWithArray:[NSUserDefaults.standardUserDefaults arrayForKey:kPassedKey] ?: @[]];
  [a removeObject:mark];
  if (over) [a addObject:mark];
  [NSUserDefaults.standardUserDefaults setObject:a forKey:kPassedKey];
}

// ---- what is built ----

static NSString* Home() {
  NSString* lib = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
  return [lib stringByAppendingPathComponent:@"mods"];
}
static NSString* Dir(PSMod mod) {
  return [Home() stringByAppendingPathComponent:@[ @"directorsCut", @"reformed", @"exposed", @"triCity" ][NSUInteger(mod)]];
}
static NSDictionary* Stamp(PSMod mod) {
  return [NSDictionary dictionaryWithContentsOfFile:[Dir(mod) stringByAppendingPathComponent:@"built.plist"]];
}

NSString* PSBuiltModDir(PSMod mod) { return [Stamp(mod)[@"version"] intValue] == modbuild::BuildVersion(modbuild::Mod(mod)) ? Dir(mod) : nil; }
BOOL PSModIsOutdated(PSMod mod) { return Stamp(mod) && !PSBuiltModDir(mod); }
NSString* PSBuiltModMark(PSMod mod) { return Stamp(mod)[@"mark"]; }
uint64_t PSBuiltModBytes(PSMod mod) { return [Stamp(mod)[@"bytes"] unsignedLongLongValue]; }
NSString* PSBuiltModFile(PSMod mod, NSString* name) {
  NSString* path = [PSBuiltModDir(mod) stringByAppendingPathComponent:name];
  return path && [NSFileManager.defaultManager fileExistsAtPath:path] ? path : nil;
}

void PSRemoveMod(PSMod mod) {
  NSError* e = nil;
  if (![NSFileManager.defaultManager removeItemAtPath:Dir(mod) error:&e])
    PS_LOG("mods", "%s not removed: %s", PSModName(mod).UTF8String, e.localizedDescription.UTF8String);
}

void PSClearModLeftovers() {
  for (NSInteger i = 0; i < kPSModCount; i++)
    [NSFileManager.defaultManager removeItemAtPath:[Dir(PSMod(i)) stringByAppendingString:@".new"] error:nil];
}

static NSString* Build(PSFoundMod* m, NSString* iso, BOOL (^progress)(double)) {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSString *dir = Dir(m.mod), *made = [dir stringByAppendingString:@".new"];
  [fm removeItemAtPath:made error:nil];
  NSError* e = nil;
  if (![fm createDirectoryAtPath:made withIntermediateDirectories:YES attributes:nil error:&e]) return e.localizedDescription;
  NSURL* home = [NSURL fileURLWithPath:Home() isDirectory:YES];
  [home setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];  // (it can be made again)

  // What it takes while it is built, with the world file Tri-City's pictures are in.
  const uint64_t need = (uint64_t[]){50, 700, 1100, 1700}[m.mod] << 20;
  NSNumber* space = nil;
  if ([home getResourceValue:&space forKey:NSURLVolumeAvailableCapacityForImportantUsageKey error:nil] && space.unsignedLongLongValue < need) {
    [fm removeItemAtPath:made error:nil];
    return [NSString stringWithFormat:@"There isn't enough free space: %@ are needed while it is built, %@ are free.", PSFormatBytes(need),
                                      PSFormatBytes(space.unsignedLongLongValue)];
  }

  PS_LOG("mods", "building %s from %s", PSModName(m.mod).UTF8String, PSStd(m.url.lastPathComponent).c_str());
  NSDate* start = NSDate.date;
  modbuild::Log log;
  std::string err;
  const bool ok = modbuild::Build(PSStd(m.url.path), PSStd(iso), PSStd(made), [&](double p) { return bool(progress(p)); }, log, &err);
  for (const std::string& l : log.lines) PS_LOG("mods", "  %s", l.c_str());
  if (!ok) {
    PS_LOG("mods", "not built: %s", err.empty() ? "stopped" : err.c_str());
    [fm removeItemAtPath:made error:nil];
    return PSNS(err);
  }
  uint64_t bytes = 0;
  for (NSString* name in [fm contentsOfDirectoryAtPath:made error:nil])
    bytes += [fm attributesOfItemAtPath:[made stringByAppendingPathComponent:name] error:nil].fileSize;
  NSDictionary* stamp = @{@"version" : @(modbuild::BuildVersion(modbuild::Mod(m.mod))), @"mark" : m.mark, @"bytes" : @(bytes)};
  if (![stamp writeToURL:[NSURL fileURLWithPath:[made stringByAppendingPathComponent:@"built.plist"]] error:&e]) return e.localizedDescription;
  [fm removeItemAtPath:dir error:nil];
  if (![fm moveItemAtPath:made toPath:dir error:&e]) return e.localizedDescription;
  PS_LOG("mods", "built in %.0f s: %s", -start.timeIntervalSinceNow, PSFormatBytes(bytes).UTF8String);
  return nil;
}

NSString* PSBuildMod(PSFoundMod* m, NSString* iso, BOOL (^progress)(double)) {
  NSURL* open = m.scoped ? PSOtherModsFolder() : m.url;  // (what iOS gives access to: the folder, or the picked file)
  const BOOL scoped = [open startAccessingSecurityScopedResource];
  NSString* err = Build(m, iso, progress);
  if (scoped) [open stopAccessingSecurityScopedResource];
  return err;
}

// ---- Undercover Exposed's options ----

NSString* PSChallengeDlc() {
  for (const ps::DlcPackage& d : ps::ScanDlc(PSStd(PSDlcDir())))
    if (ps::FindSupportedDlc(d.path, d.name) == &ps::kSupportedDlc[0]) return PSNS(d.path);
  return nil;
}

// What of it depends on the game's own files is made for the disc alone, as it is built. The Challenge Series Expansion pack
// brings its own version of some of them: made again when it came or went.
static BOOL ApplyExposedDlc(NSString* dir, NSString* iso, NSString* dlc) {
  NSString *mark = dlc.lastPathComponent ?: @"", *markFile = [dir stringByAppendingPathComponent:@"dlc.txt"];
  NSString* was = [NSString stringWithContentsOfFile:markFile encoding:NSUTF8StringEncoding error:nil] ?: @"";
  if ([was isEqualToString:mark]) return YES;
  NSDate* start = NSDate.date;
  NSString *pack = [dir stringByAppendingPathComponent:@"uce_game.pak"], *made = [pack stringByAppendingString:@".new"];
  std::string err;
  modbuild::Log log;
  if (!modbuild::ExposedGame(PSStd(dir), PSStd(iso), PSStd(dlc), PSStd(made), log, &err) || rename(PSStd(made).c_str(), PSStd(pack).c_str()) != 0) {
    PS_LOG("mods", "Undercover Exposed not made ready %s the challenge pack: %s", dlc ? "for" : "without", err.c_str());
    [NSFileManager.defaultManager removeItemAtPath:made error:nil];
    return NO;
  }
  [mark writeToFile:markFile atomically:YES encoding:NSUTF8StringEncoding error:nil];
  PS_LOG("mods", "Undercover Exposed made ready %s the challenge pack in %.1f s", dlc ? "for" : "without", -start.timeIntervalSinceNow);
  return YES;
}

void PSApplyExposedOptions(NSString* iso, BOOL running) {
  NSString* dir = PSBuiltModDir(PSModExposed);
  if (!dir) return;
  PSSettings* st = PSSettings.shared;
  NSString* dlc = PSChallengeDlc();
  if (!running) ApplyExposedDlc(dir, iso, dlc);
  modbuild::ExposedOptions o = modbuild::ExposedDefaults();
  auto part = [&](NSString* name, std::initializer_list<const char*> switches) {
    for (const char* s : switches) {
      if ([st modOptionOn:name]) o.on.insert(s);
      else o.on.erase(s);
    }
  };
  part(@"exposedCars", {"CARS"}), part(@"exposedPresets", {"PRESETS"}), part(@"exposedPhysics", {"FIZICS"}), part(@"exposedRetunes", {"RETUNES"});
  part(@"exposedNoLimiters", {"NO-SPEED-LIMITERS"}), part(@"exposedM3Engine", {"M3GTR"}), part(@"exposedVisuals", {"VISUALS"});
  part(@"exposedShading", {"SHADING"}), part(@"exposedPaint", {"SHADINGMET"}), part(@"exposedDamage", {"SMOKE"}), part(@"exposedNitrousLook", {"NOS"});
  part(@"exposedCameras", {"CAMERAS"}), part(@"exposedDodge", {"cameradodge"}), part(@"exposedHighway", {"camerahb"}), part(@"exposedDarkSmoke", {"DARKSMK"});
  part(@"exposedUnlocks", {"UNLOCKS"}), part(@"exposedRivalSkill", {"AI"}), part(@"exposedPolice", {"COPS"}), part(@"exposedHeat", {"HEAT"});
  part(@"exposedNoPatrols", {"no-cops"}), part(@"exposedStarters", {"STARTERS"}), part(@"exposedMusic", {"MUSIC"}), part(@"exposedTuning", {"TUNING"});
  part(@"exposedTraffic", {"TRAFFIC"}), part(@"exposedBosses", {"BOSSPRESETS"});
  part(@"exposedWorld", {"WMPATCH"}), part(@"exposedHints", {"HINTSNTIPS"}), part(@"exposedChallenges", {"CHALLENGE"});

  static std::set<std::string> atStart;  // what makes objects of the game's own only as it starts, or is for a new career
  for (const char* x : {"CARS", "PRESETS", "STARTERS", "WMPATCH", "CHALLENGE"}) {
    if (running ? atStart.count(x) : o.on.count(x)) o.on.insert(x), atStart.insert(x);
    else o.on.erase(x), atStart.erase(x);
  }
  if (!o.on.count("CARS")) o.on.erase("PRESETS"), o.on.erase("CHALLENGE");  // (they drive the new cars)
  if (!dlc) o.on.erase("CHALLENGE");
  for (NSArray<NSString*>* c in @[ @[ @"exposedDifficulty", @"difficulty" ], @[ @"exposedTime", @"visualmode" ], @[ @"exposedTuningPage", @"tuning" ],
                                   @[ @"exposedRoute", @"minimaproutecolor" ], @[ @"exposedNitrousShape", @"nosStyle" ], @[ @"exposedNitrousColour", @"nosColor" ],
                                   @[ @"exposedNight", @"nightbrightness" ] ])
    o.choice[PSStd(c[1])] = PSStd([st modOption:c[0]]);
  if (o.choice["visualmode"] == "cycle") o.choice["visualmode"] = "day";  // (the clock itself: rt::SetDayCycle)

  std::string key = "2 ";  // (raised when the same options make another table)
  for (const std::string& s : o.on) key += s + " ";
  for (const auto& [k, v] : o.choice) key += k + "=" + v + " ";
  if (dlc) key += "dlc=" + PSStd(dlc.lastPathComponent);
  NSString* keyFile = [dir stringByAppendingPathComponent:@"options.txt"];
  NSString* was = [NSString stringWithContentsOfFile:keyFile encoding:NSUTF8StringEncoding error:nil];
  if ([was isEqualToString:PSNS(key)]) return;
  NSDate* start = NSDate.date;
  NSString *table = [dir stringByAppendingPathComponent:@"mods.dat"], *made = [table stringByAppendingString:@".new"];
  std::string err;
  if (!modbuild::ExposedTable(PSStd(dir), PSStd(iso), PSStd(dlc), o, PSStd(made), &err) || rename(PSStd(made).c_str(), PSStd(table).c_str()) != 0) {
    PS_LOG("mods", "Undercover Exposed's options not applied: %s", err.c_str());
    return;
  }
  [PSNS(key) writeToFile:keyFile atomically:YES encoding:NSUTF8StringEncoding error:nil];
  PS_LOG("mods", "Undercover Exposed's options, made in %.1f s: %s", -start.timeIntervalSinceNow, key.c_str());
}
