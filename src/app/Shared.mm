#import "Shared.h"

#import "Mods.h"

#import "LiveContainer.h"
#import "PadNav.h"

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <sys/utsname.h>

#include <algorithm>

#include "../core/log.h"
#include "../core/profiles.h"
#include "../runtime/remap.h"
#include "touch_layout.h"

// What @available calls for versions newer than the one the app is built for. It is
// part of clang's runtime library for iOS, which isn't there when building on Windows.
extern "C" int32_t __isPlatformVersionAtLeast(uint32_t platform, uint32_t major, uint32_t minor, uint32_t patch) {
  return [NSProcessInfo.processInfo
      isOperatingSystemAtLeastVersion:(NSOperatingSystemVersion){(NSInteger)major, (NSInteger)minor, (NSInteger)patch}];
}

UIButton* PSPrimaryButton(NSString* title) {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
  [b setTitle:title forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
  b.contentEdgeInsets = UIEdgeInsetsMake(8, 18, 8, 18);
  PSStyleChoice(b, YES);
  return b;
}

UIButton* PSSecondaryButton(NSString* title) {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
  [b setTitle:title forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
  b.contentEdgeInsets = UIEdgeInsetsMake(8, 14, 8, 14);
  PSStyleChoice(b, NO);
  return b;
}

void PSStyleChoice(UIButton* b, BOOL selected) {
  UIColor* text = selected ? PS_BG2 : UIColor.whiteColor;
  b.backgroundColor = selected ? PS_ACCENT : UIColor.clearColor;
  b.layer.cornerRadius = 16;
  b.layer.cornerCurve = kCACornerCurveContinuous;
  [b setTitleColor:text forState:UIControlStateNormal];
  [b setTitleColor:[text colorWithAlphaComponent:0.5] forState:UIControlStateHighlighted];
  [b setTitleColor:selected ? text : [text colorWithAlphaComponent:0.35] forState:UIControlStateDisabled];
}

static UILabel* MakeLabel(NSString* t, UIFont* f, UIColor* c) {
  UILabel* l = [UILabel new];
  l.text = t;
  l.font = f;
  l.textColor = c;
  l.numberOfLines = 0;
  return l;
}
UILabel* PSHeader(NSString* t) { return MakeLabel(t, [UIFont systemFontOfSize:15 weight:UIFontWeightBold], UIColor.whiteColor); }  // tabs are 16 pt
UILabel* PSSubheader(NSString* t) { return MakeLabel(t, [UIFont systemFontOfSize:15], PS_ACCENT); }
UILabel* PSHelp(NSString* t) { return MakeLabel(t, [UIFont systemFontOfSize:13], [UIColor colorWithWhite:1 alpha:0.55]); }
UILabel* PSBody(NSString* t) { return MakeLabel(t, [UIFont systemFontOfSize:15], UIColor.whiteColor); }

UIStackView* PSOverlayOpacityControl(void (^changed)(void)) {
  PSSettings* settings = PSSettings.shared;
  UILabel* label = PSBody([NSString stringWithFormat:@"Background Opacity %ld%%", (long)settings.overlayOpacity]);
  [label setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisVertical];
  UISlider* slider = [UISlider new];
  [slider.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
  __weak UISlider* weakSlider = slider;
  slider.accessibilityLabel = @"Background Opacity";
  slider.minimumValue = 5;
  slider.maximumValue = 100;
  slider.value = settings.overlayOpacity;
  slider.padStep = 5;
  slider.minimumTrackTintColor = PS_PRIMARY;
  slider.thumbTintColor = UIColor.whiteColor;
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
    UISlider* sender = weakSlider;
    NSInteger value = std::clamp<NSInteger>(lroundf(sender.value / 5) * 5, 5, 100);
    if (!sender.tracking) sender.value = value;
    if (settings.overlayOpacity == value) return;
    settings.overlayOpacity = value;
    label.text = [NSString stringWithFormat:@"Background Opacity %ld%%", (long)value];
    if (changed) changed();
    if (!sender.tracking) [settings save];  // Accessibility adjustments have no touch-up.
  }] forControlEvents:UIControlEventValueChanged];
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
    weakSlider.value = settings.overlayOpacity;
    [settings save];
  }]
      forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  UIStackView* control = [[UIStackView alloc] initWithArrangedSubviews:@[ label, slider ]];
  control.axis = UILayoutConstraintAxisVertical;
  control.spacing = 10;
  return control;
}

NSString* PSRoot() {
  return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}
NSString* PSDlcDir() { return [PSRoot() stringByAppendingPathComponent:@"DLC"]; }
NSString* PSSaveDir() { return [PSRoot() stringByAppendingPathComponent:@"save"]; }
NSString* PSAppliedTuDir() {
  NSString* lib = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
  return [lib stringByAppendingPathComponent:@"TitleUpdate"];
}
NSString* PSSettingsPath() { return [PSRoot() stringByAppendingPathComponent:@"settings.json"]; }
NSString* PSLogPath() { return [PSRoot() stringByAppendingPathComponent:@"log.txt"]; }

NSString* PSLogPrevPath() { return [PSRoot() stringByAppendingPathComponent:@"log.prev.txt"]; }

void PSApplyLogLevel() {
  NSString* v = PSSettings.shared.logLevel;
  const bool debug = [v isEqualToString:@"debug"];
  ps::SetLogLevel([v isEqualToString:@"off"] ? ps::LogLevel::Off : debug ? ps::LogLevel::Debug : ps::LogLevel::Normal, debug);
}

void PSLogStart(BOOL gameSession) {
  PSApplyLogLevel();
  ps::LogOpen(PSStd(PSLogPath()), gameSession);
  if (!gameSession) PS_LOG("app", "---- app launch ----");
  struct utsname u;
  uname(&u);
  NSProcessInfo* pi = NSProcessInfo.processInfo;
  PS_LOG("app", "Undercover %s on %s, %s, RAM %s, %lu cores", PSStd(PSAppVersion()).c_str(), u.machine,
         PSStd(pi.operatingSystemVersionString).c_str(), PSStd(PSFormatBytes(pi.physicalMemory)).c_str(),
         (unsigned long)pi.activeProcessorCount);
  PS_LOG("app", "root: %s", PSStd(PSRoot()).c_str());
  PS_LOG("app", "run from LiveContainer: %s", PSInLiveContainer() ? "yes" : "no");
}
std::string PSStd(NSString* s) { return s ? std::string(s.fileSystemRepresentation) : std::string(); }
NSString* PSNS(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

NSString* PSAppVersion() {
  return NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"] ?: @"";
}

NSString* PSFormatBytes(uint64_t b) {
  return [NSByteCountFormatter stringFromByteCount:(long long)b countStyle:NSByteCountFormatterCountStyleFile];
}

static NSString* Dated(NSDate* d, NSString* format) {
  NSDateFormatter* f = [NSDateFormatter new];
  f.locale = NSLocale.currentLocale;
  [f setLocalizedDateFormatFromTemplate:format];
  return [f stringFromDate:d];
}
NSString* PSShortDate(NSDate* d) { return Dated(d, @"ddMMMyyyy"); }          // "01 Jan 2026" / "Jan 01, 2026"
NSString* PSShortDateTime(NSDate* d) { return Dated(d, @"ddMMMyyyyjmm"); }  // and the time, 24 hours or AM/PM

NSString* PSPlayTime(int64_t s) {
  int64_t m = s / 60;
  if (m < 60) return [NSString stringWithFormat:@"%lldmin", m];
  int64_t h = m / 60, r = m % 60;
  return r ? [NSString stringWithFormat:@"%lldhrs %lldmin", h, r] : [NSString stringWithFormat:@"%lldhrs", h];
}

@implementation PSSettings {
  NSMutableSet<NSString*>* _cheats;  // the ones that are on
  NSMutableDictionary<NSString*, NSString*>* _modOptions;
  NSString* _profileDir;             // whose own settings are in use; nil: nobody's
}

+ (NSDictionary<NSString*, NSArray<NSString*>*>*)modOptionValues {
  NSArray *part = @[ @"on", @"off" ], *extra = @[ @"off", @"on" ];
  return @{
    @"directorsCutLighting" : part, @"directorsCutHandling" : part, @"directorsCutCamera" : part, @"directorsCutPolice" : part,
    @"directorsCutRivals" : part, @"directorsCutRivalSpeed" : part, @"directorsCutSounds" : part,
    @"reformedLighting" : part, @"reformedHandling" : part, @"reformedCamera" : part, @"reformedPolice" : part,
    @"reformedRivals" : part, @"reformedTextures" : part, @"reformedCars" : part, @"reformedSounds" : part,
    // (its installer's on/off extras; those that are on here are what it has anyway)
    @"reformedPinkSlips" : part, @"reformedPatrols" : part, @"reformedShake" : part, @"reformedGearCamera" : part,
    @"reformedPauseLook" : part, @"reformedCrashDamage" : part, @"reformedWhine" : part,
    @"reformedCollisions" : extra, @"reformedPlayerDamage" : extra, @"reformedRivalDamage" : extra, @"reformedCopRewards" : extra,
    @"reformedPortCity" : extra, @"reformedFinishSmoke" : extra, @"reformedTransporter" : extra,
    // (Project Reformed's either/or choices: the first is what its installer picks; the others are names in mods.dat, packs or looks.h)
    @"reformedHandlingMode" : @[ @"mw", @"run" ],
    @"reformedDifficulty" : @[ @"normal", @"easy", @"hard" ],
    @"reformedLook" : @[ @"ucve", @"evolved", @"evowet", @"xenia", @"x360", @"game" ],
    @"reformedView" : @[ @"dynamic", @"static", @"run", @"special", @"game" ],
    @"reformedCloseFov" : @[ @"style", @"70", @"75", @"80", @"85", @"90", @"100" ],  // (each camera style has its own)
    @"reformedFarFov" : @[ @"style", @"70", @"75", @"80", @"85", @"90", @"100" ],
    @"reformedNitrous" : @[ @"game", @"flame", @"gold", @"candy", @"bluespark", @"blue", @"purple", @"violet", @"pink" ],
    @"reformedRoute" : @[ @"orange", @"purple", @"white", @"green", @"pink" ],
    @"reformedHud" : @[ @"reformed", @"gold", @"70", @"beta", @"game" ],
    @"reformedCops" : @[ @"51", @"70", @"game" ],
    @"reformedReshade" : @[ @"off", @"ucve", @"cinematic", @"sunny", @"sunny_cold", @"sunny_bloomy", @"noon", @"noon_wet" ],
    @"reformedCity" : part,  // (Retextured Tri-City)
    // Undercover Exposed: its installer's switches and choices; the first is what it picks.
    @"exposedCars" : part, @"exposedPresets" : part, @"exposedPhysics" : part, @"exposedRetunes" : part, @"exposedVisuals" : part,
    @"exposedShading" : part, @"exposedDamage" : part, @"exposedNitrousLook" : part, @"exposedCameras" : part, @"exposedDodge" : part,
    @"exposedHighway" : part, @"exposedDarkSmoke" : part, @"exposedUnlocks" : part, @"exposedRivalSkill" : part, @"exposedPolice" : part,
    @"exposedHeat" : part, @"exposedStarters" : part, @"exposedMusic" : part, @"exposedTuning" : part, @"exposedTraffic" : part,
    @"exposedTextures" : part, @"exposedLights" : part, @"exposedWorld" : part, @"exposedHints" : part, @"exposedChallenges" : extra,
    @"exposedBeams" : extra, @"exposedBeamShadows" : part, @"exposedRealLamps" : extra, @"exposedLampShadows" : part,
    @"exposedNoLimiters" : extra, @"exposedM3Engine" : extra, @"exposedPaint" : extra, @"exposedBosses" : extra, @"exposedNoPatrols" : extra,
    @"exposedDifficulty" : @[ @"medium", @"easy", @"hard" ],
    @"exposedTime" : @[ @"day", @"daynight", @"night", @"cycle", @"vanilla" ],
    @"exposedNight" : @[ @"normal", @"bright", @"dark" ],
    @"exposedLamps" : @[ @"own", @"brighter", @"bright" ],
    @"exposedBarriers" : @[ @"yellow", @"cyan", @"green", @"purple", @"red", @"exient" ],
    @"exposedTuningPage" : @[ @"default", @"vanilla", @"tranny1", @"tranny2", @"suspensiona", @"misc" ],
    @"exposedRoute" : @[ @"orange", @"blue", @"white", @"red", @"green", @"purple", @"vanilla" ],
    @"exposedNitrousShape" : @[ @"vanilla", @"puff", @"thin" ],
    @"exposedNitrousColour" : @[ @"vanilla", @"red", @"green", @"cyan", @"yellow", @"purple" ],
    @"exposedHud" : @[ @"exposed", @"legacy", @"game" ],
    @"exposedPlate" : @[ @"yellow", @"red", @"purple", @"white", @"game" ],
    @"mwRivals" : extra, @"mwPolice" : extra, @"mwRevLimiter" : part,
    @"proStreetViews" : part, @"proStreetShift" : part, @"proStreetSteering" : extra,
    @"proStreetHood" : extra,
    @"proStreetAbs" : part, @"proStreetStability" : part, @"proStreetTraction" : part,
    @"proStreetProfile" : @[ @"off", @"noob", @"sharp" ],
    @"noobAi" : @[ @"normal", @"hard", @"extreme" ],
    @"noobGrip" : @[ @"high", @"game" ],
    @"noobDamage" : @[ @"normal", @"hardcore" ],
    @"noobFastShift" : extra,
    @"hdUiButtons" : @[ @"xbox", @"playstation" ],
  };
}

- (NSString*)modOption:(NSString*)name {
  if (NSString* picked = _modOptions[name]) return picked;
  if ([name isEqualToString:@"hdUiButtons"] && PSPadIsPlayStation()) return @"playstation";
  if ([name isEqualToString:@"noobAi"]) return @"hard";  // (the mod's own default)
  return PSSettings.modOptionValues[name].firstObject;
}

- (BOOL)modOptionOn:(NSString*)name { return [[self modOption:name] isEqualToString:@"on"]; }

- (void)setModOption:(NSString*)name to:(NSString*)value {
  if (!_modOptions) _modOptions = [NSMutableDictionary dictionary];
  if ([PSSettings.modOptionValues[name] containsObject:value]) _modOptions[name] = value;
}

+ (BOOL)hdSupported {
  static BOOL supported;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    if (@available(iOS 16.4, *)) supported = MTLCreateSystemDefaultDevice().supportsBCTextureCompression;
  });
  return supported;
}

- (NSString*)usedOverhaul {
  NSDictionary* mods = @{@"directorsCut" : @(PSModDirectorsCut), @"reformed" : @(PSModReformed), @"exposed" : @(PSModExposed)};
  NSNumber* mod = mods[self.overhaul];
  return mod && PSBuiltModDir(PSMod(mod.integerValue)) ? self.overhaul : @"off";
}

- (BOOL)usesProStreet {
  return self.proStreet && !self.mwPhysics && [self.usedOverhaul isEqualToString:@"off"] && [PSSettings modFile:@"prostreet.dat"] != nil;
}

+ (NSString*)modFile:(NSString*)name {
  return [NSBundle.mainBundle pathForResource:name.stringByDeletingPathExtension ofType:name.pathExtension];
}

+ (NSArray<NSString*>*)cheatNames {
  return @[ @"infiniteCash", @"infiniteNitrous", @"infiniteSpeedbreaker", @"instantEvade", @"neverBusted", @"maxHeat",
            @"winRaces", @"freezeTimers", @"ghost", @"freeCars", @"unlockCars", @"unlockParts" ];
}

+ (NSArray<NSNumber*>*)cheatMultipliers { return @[ @1, @2, @3, @5, @10 ]; }  // (at most rt::kMostTimes)

- (BOOL)cheat:(NSString*)name { return [_cheats containsObject:name]; }

- (void)setCheat:(NSString*)name on:(BOOL)on {
  if (!_cheats) _cheats = [NSMutableSet set];
  if (on && [PSSettings.cheatNames containsObject:name]) [_cheats addObject:name];
  else [_cheats removeObject:name];
}

+ (NSArray<NSString*>*)overlayMetrics {
  return @[ @"Internal Resolution", @"MetalFX Upscaling", @"RAM Usage", @"Temperature",
            @"GPU Time", @"CPU Usage", @"FPS Counter", @"Frame Time", @"Frame Time Graph" ];
}

- (BOOL)showsOverlayMetric:(NSString*)metric {
  if ([self.performanceOverlay isEqualToString:@"custom"]) return ![self.hiddenOverlayMetrics containsObject:metric];
  if ([self.performanceOverlay isEqualToString:@"minimal"])
    return [@[ @"Temperature", @"FPS Counter", @"Frame Time" ] containsObject:metric];
  return [self.performanceOverlay isEqualToString:@"detailed"];
}

// The saved positions and sizes, without anything that isn't one.
static NSDictionary* TouchPositions(NSDictionary* saved) {
  NSMutableDictionary* all = [NSMutableDictionary dictionary];
  for (const char* id : touch::kItemIds) {
    NSArray* at = saved[@(id)];
    if (![at isKindOfClass:NSArray.class] || at.count != 2) continue;
    if ([at[0] isKindOfClass:NSNumber.class] && [at[1] isKindOfClass:NSNumber.class]) all[@(id)] = at;
  }
  return all;
}
static NSDictionary* TouchScales(NSDictionary* saved) {
  NSMutableDictionary* all = [NSMutableDictionary dictionary];
  for (const char* id : touch::kItemIds)
    if (NSNumber* own = saved[@(id)]; [own isKindOfClass:NSNumber.class] && own.doubleValue > 0) all[@(id)] = own;
  return all;
}

+ (instancetype)shared {
  static PSSettings* s;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    s = [PSSettings new];
    [s setDefaults];
    NSData* data = [NSData dataWithContentsOfFile:PSSettingsPath()];
    NSDictionary* d = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if ([d isKindOfClass:NSDictionary.class]) {
      [s readShared:d];
      [s readProfile:d];  // (there until a profile takes them: useProfile:of:)
    } else {
      [s save];
    }
  });
  return s;
}

// From settings.json, over the defaults.
- (void)readShared:(NSDictionary*)d {
  self.showFpsCounter = [d[@"showFpsCounter"] boolValue];
  if ([@[ @"left", @"right" ] containsObject:d[@"fpsCounterPosition"]]) self.fpsCounterPosition = d[@"fpsCounterPosition"];
  if ([@[ @"off", @"minimal", @"detailed", @"custom" ] containsObject:d[@"performanceOverlay"]])
    self.performanceOverlay = d[@"performanceOverlay"];
  if ([d[@"hiddenOverlayMetrics"] isKindOfClass:NSArray.class]) {
    NSMutableSet* hidden = [NSMutableSet setWithArray:PSSettings.overlayMetrics];
    NSMutableSet* saved = [NSMutableSet setWithArray:d[@"hiddenOverlayMetrics"]];
    if ([saved containsObject:@"MetalFX Upscaled"]) [saved addObject:@"MetalFX Upscaling"];  // (its name up to 0.0.9 b26)
    [hidden intersectSet:saved];
    self.hiddenOverlayMetrics = hidden;
  }
  NSDictionary* o = d[@"performanceOverlayPosition"];
  if ([o isKindOfClass:NSDictionary.class] && [o[@"x"] isKindOfClass:NSNumber.class] &&
      [o[@"y"] isKindOfClass:NSNumber.class]) {
    self.overlayMoved = YES;
    self.overlayOrigin = CGPointMake([o[@"x"] doubleValue], [o[@"y"] doubleValue]);
  }
  if ([d[@"overlayOpacity"] isKindOfClass:NSNumber.class])
    self.overlayOpacity = std::clamp<NSInteger>(lround([d[@"overlayOpacity"] doubleValue] / 5) * 5, 5, 100);
  if ([d[@"renderScale"] isKindOfClass:NSNumber.class]) {
    self.renderScale = std::clamp<NSInteger>(lround([d[@"renderScale"] doubleValue] / 5) * 5, 25, 200);
  } else if ([d[@"resolutionScale"] isKindOfClass:NSString.class]) {  // (the old setting: a factor, "game" or "native")
    NSString* v = d[@"resolutionScale"];
    double f = [v isEqualToString:@"game"] ? 1 : v.doubleValue;
    if ([v isEqualToString:@"native"]) {
      CGSize px = UIScreen.mainScreen.nativeBounds.size;
      f = std::min(px.width, px.height) / 720.0;
    }
    if (f > 0) self.renderScale = std::clamp<NSInteger>(lround(f * 100 / 5) * 5, 25, 200);
  }
  NSString* aa = d[@"antiAliasing"];
  if ([aa isEqual:@"game"]) aa = @"msaa2x";
  if ([PSSettings.antiAliasingModes containsObject:aa]) self.antiAliasing = aa;
  if ([PSSettings.anisotropicFilterings containsObject:d[@"anisotropicFiltering"]])
    self.anisotropicFiltering = d[@"anisotropicFiltering"];
  self.upscaling = [d[@"upscaling"] boolValue];
  if ([PSSettings.upscalingTargets containsObject:d[@"upscalingTarget"]]) self.upscalingTarget = d[@"upscalingTarget"];
  if ([@[ @300, @200, @100, @75, @50 ] containsObject:d[@"reflectionScale"]]) {
    self.reflectionScale = [d[@"reflectionScale"] integerValue];
  } else if ([d[@"reflectionResolution"] isKindOfClass:NSNumber.class]) {
    // (b15-b36: pixel caps) by intent: High (Game) -> Normal, Medium (1024) -> Low, Low (768) -> Very Low
    NSNumber* old = @{@0 : @100, @1024 : @75, @768 : @50}[d[@"reflectionResolution"]];
    if (old) self.reflectionScale = old.integerValue;
  }
  if ([@[ @200, @150, @100, @75, @50, @0 ] containsObject:d[@"shadowQuality"]]) {
    self.shadowQuality = [d[@"shadowQuality"] integerValue];
  } else if ([d[@"shadowResolution"] isKindOfClass:NSNumber.class]) {
    // (up to 0.0.9 b6: pixel caps) by intent: High (Game) -> Normal, Medium (1024) -> Low, Low (768) -> Very Low
    NSNumber* old = @{@0 : @100, @1024 : @75, @768 : @50}[d[@"shadowResolution"]];
    if (old) self.shadowQuality = old.integerValue;
  }
  if ([@[ @"game", @"fill" ] containsObject:d[@"aspectRatio"]]) self.aspectRatio = d[@"aspectRatio"];
  if ([@[ @30, @48, @60, @80, @120 ] containsObject:d[@"frameRate"]]) self.frameRate = [d[@"frameRate"] integerValue];
  else if ([d[@"frameRate"] isEqual:@40]) self.frameRate = 48;  // (the 40 fps limit before 0.1.2)
  if ([d[@"matchRefresh"] isKindOfClass:NSNumber.class]) self.matchRefresh = [d[@"matchRefresh"] boolValue];
  self.frameBuffer = [d[@"frameBuffer"] boolValue];
  self.tripleBuffer = [d[@"tripleBuffer"] boolValue];
  if ([d[@"motionBlur"] isKindOfClass:NSNumber.class]) self.motionBlur = [d[@"motionBlur"] boolValue];
  if ([d[@"extendMipmaps"] isKindOfClass:NSNumber.class]) self.extendMipmaps = [d[@"extendMipmaps"] boolValue];
  self.holdLateFrames = [d[@"holdLateFrames"] boolValue];
  if ([PSSettings.performancePresets containsObject:d[@"performancePreset"]]) self.performancePreset = d[@"performancePreset"];
  if ([@[ @0, @30, @48, @60 ] containsObject:d[@"customEcoresUpTo"]]) self.customEcoresUpTo = [d[@"customEcoresUpTo"] integerValue];
  if ([@[ @30, @48, @60, @0 ] containsObject:d[@"customReflectionRate"]])
    self.customReflectionRate = [d[@"customReflectionRate"] integerValue];
  if ([d[@"customMenus30"] isKindOfClass:NSNumber.class]) self.customMenus30 = [d[@"customMenus30"] boolValue];
  if ([@[ @0, @30, @48, @60 ] containsObject:d[@"customFairCap"]]) self.customFairCap = [d[@"customFairCap"] integerValue];
  if ([@[ @0, @30, @48 ] containsObject:d[@"customSeriousCap"]]) self.customSeriousCap = [d[@"customSeriousCap"] integerValue];
  if ([@[ @0, @30, @48, @60 ] containsObject:d[@"customBattery50Cap"]])
    self.customBattery50Cap = [d[@"customBattery50Cap"] integerValue];
  if ([@[ @0, @30, @48 ] containsObject:d[@"customBattery20Cap"]])
    self.customBattery20Cap = [d[@"customBattery20Cap"] integerValue];
  if ([@[ @"off", @"normal", @"debug" ] containsObject:d[@"logLevel"]]) self.logLevel = d[@"logLevel"];
}

// From a profile's file, over the defaults: the Game, Controls and Cheats tabs.
- (void)readProfile:(NSDictionary*)saved {
  // (it may come from a .zip: a value of another kind than the setting's is left out)
  NSDictionary* kinds = [self profileDictionary];
  NSMutableDictionary* d = [NSMutableDictionary dictionary];
  for (NSString* key in saved)
    for (Class kind in @[ NSNumber.class, NSString.class, NSArray.class, NSDictionary.class ])
      if ([kinds[key] isKindOfClass:kind] && [saved[key] isKindOfClass:kind]) d[key] = saved[key];
  self.skipStartupVideos = [d[@"skipStartupVideos"] boolValue];
  self.skipStartScreen = [d[@"skipStartScreen"] boolValue];
  self.skipCareerVideos = [d[@"skipCareerVideos"] boolValue];
  self.freeRoamMusic = [d[@"freeRoamMusic"] boolValue];
  if ([d[@"musicCard"] isKindOfClass:NSNumber.class]) self.musicCard = [d[@"musicCard"] boolValue];
  if ([@[ @"off", @"directorsCut", @"reformed", @"exposed" ] containsObject:d[@"overhaul"]]) self.overhaul = d[@"overhaul"];
  self.mwPhysics = [d[@"mwPhysics"] boolValue];
  self.proStreet = [d[@"proStreet"] boolValue];
  self.hdUi = [d[@"hdUi"] boolValue];
  if ([d[@"modOptions"] isKindOfClass:NSDictionary.class])
    for (NSString* name in PSSettings.modOptionValues) [self setModOption:name to:d[@"modOptions"][name]];
  if ([d[@"cheats"] isKindOfClass:NSArray.class])
    for (NSString* name in PSSettings.cheatNames) [self setCheat:name on:[d[@"cheats"] containsObject:name]];
  if ([PSSettings.cheatMultipliers containsObject:d[@"costToState"]]) self.costToState = [d[@"costToState"] integerValue];
  if ([PSSettings.cheatMultipliers containsObject:d[@"reputation"]]) self.reputation = [d[@"reputation"] integerValue];
  if ([d[@"setCash"] isKindOfClass:NSNumber.class] && [d[@"setCashProfile"] isKindOfClass:NSString.class]) {
    self.setCash = std::clamp<NSInteger>([d[@"setCash"] integerValue], -1, 99999999);
    self.setCashProfile = d[@"setCashProfile"];
  }
  if ([d[@"rumble"] isKindOfClass:NSNumber.class]) self.rumble = [d[@"rumble"] boolValue];
  if ([d[@"rumbleStrength"] isKindOfClass:NSNumber.class])
    self.rumbleStrength = std::clamp(round([d[@"rumbleStrength"] doubleValue] * 2) / 2, 0.0, 16.0);
  if ([PSSettings.deadzones containsObject:d[@"leftStickDeadzone"]]) self.leftStickDeadzone = d[@"leftStickDeadzone"];
  if ([PSSettings.deadzones containsObject:d[@"rightStickDeadzone"]]) self.rightStickDeadzone = d[@"rightStickDeadzone"];
  if ([d[@"gyroSteering"] isKindOfClass:NSNumber.class]) self.gyroSteering = [d[@"gyroSteering"] boolValue];
  if ([PSSettings.gyroRotations containsObject:d[@"gyroMaxRotation"]])  // (up to 0.1.2: 45..1080, gone)
    self.gyroMaxRotation = [d[@"gyroMaxRotation"] integerValue];
  if ([d[@"gyroDeadzone"] isKindOfClass:NSNumber.class])
    self.gyroDeadzone = std::clamp(round([d[@"gyroDeadzone"] doubleValue] * 10) / 10, 0.0, 2.0);
  if ([d[@"gyroRollOverlay"] isKindOfClass:NSNumber.class]) self.gyroRollOverlay = [d[@"gyroRollOverlay"] boolValue];
  if ([d[@"gyroCameraRoll"] isKindOfClass:NSNumber.class]) self.gyroCameraRoll = [d[@"gyroCameraRoll"] boolValue];
  if ([d[@"gyroCameraLook"] isKindOfClass:NSNumber.class]) self.gyroCameraLook = [d[@"gyroCameraLook"] boolValue];
  if ([PSSettings.touchSteerings containsObject:d[@"touchSteering"]]) self.touchSteering = d[@"touchSteering"];
  if ([d[@"phoneVibration"] isKindOfClass:NSNumber.class]) self.phoneVibration = [d[@"phoneVibration"] boolValue];
  if ([d[@"touchOpacity"] isKindOfClass:NSNumber.class])
    self.touchOpacity = std::clamp<NSInteger>(lround([d[@"touchOpacity"] doubleValue] / 5) * 5, 10, 100);
  if ([d[@"touchPositions"] isKindOfClass:NSDictionary.class]) self.touchPositions = TouchPositions(d[@"touchPositions"]);
  if ([d[@"touchScale"] isKindOfClass:NSNumber.class])
    self.touchScale = std::clamp<NSInteger>(lround([d[@"touchScale"] doubleValue] / touch::kStepPercent) * touch::kStepPercent,
                                            touch::kLeastPercent, touch::kMostPercent);
  if ([d[@"touchScales"] isKindOfClass:NSDictionary.class]) self.touchScales = TouchScales(d[@"touchScales"]);
  // (not "driveBinds": up to 0.1.0-11 that held ProStreet's defaults, which nobody could change)
  if ([d[@"driveControls"] isKindOfClass:NSDictionary.class]) {
    NSMutableDictionary* binds = [PSSettings.defaultDriveBinds mutableCopy];
    NSMutableSet* known = [NSMutableSet set];
    for (const rt::DriveControlInfo& c : rt::kDriveControls) [known addObject:@(c.id)];
    NSDictionary* controls = d[@"driveControls"];
    for (NSString* action in binds.allKeys)
      if ([known containsObject:controls[action]]) binds[action] = controls[action];
    for (NSString* action in binds.allKeys)  // (an action newer than these settings: its control may be another's by now)
      if (!controls[action])
        for (NSString* other in binds.allKeys)
          if (![other isEqualToString:action] && [binds[other] isEqualToString:binds[action]]) binds[action] = @"";
    self.driveBinds = binds;
  }
}

// What each setting is until it is changed. A new setting goes here too.
- (void)setDefaults {
  [self setSharedDefaults];
  [self setProfileDefaults];
}

- (void)setSharedDefaults {
  self.showFpsCounter = NO;
  self.fpsCounterPosition = @"left";
  self.performanceOverlay = @"off";
  self.overlayMoved = NO;
  self.overlayOrigin = CGPointZero;
  self.overlayOpacity = 75;
  self.hiddenOverlayMetrics = [NSSet set];
  self.renderScale = 100;
  self.antiAliasing = @"off";
  self.anisotropicFiltering = @"off";
  self.extendMipmaps = NO;
  self.upscaling = NO;
  self.upscalingTarget = @"quality";
  self.reflectionScale = 100;
  self.shadowQuality = 100;
  self.aspectRatio = @"game";
  self.motionBlur = YES;
  self.frameRate = 30;
  self.matchRefresh = NO;
  self.frameBuffer = NO;
  self.tripleBuffer = NO;
  self.holdLateFrames = NO;
  self.performancePreset = @"balanced";
  self.customEcoresUpTo = 60;
  self.customReflectionRate = 30;
  self.customMenus30 = YES;
  self.customFairCap = 48;
  self.customSeriousCap = 30;
  self.customBattery50Cap = 48;
  self.customBattery20Cap = 30;
  self.logLevel = @"normal";
}

// The settings each profile has its own of.
- (void)setProfileDefaults {
  self.skipStartupVideos = NO;
  self.skipStartScreen = NO;
  self.skipCareerVideos = NO;
  self.freeRoamMusic = NO;
  self.musicCard = YES;
  self.overhaul = @"off";
  self.mwPhysics = NO;
  self.proStreet = NO;
  self.hdUi = NO;
  _modOptions = nil;
  _cheats = nil;
  self.costToState = 1;
  self.reputation = 1;
  self.setCash = -1;
  self.setCashProfile = @"";
  self.rumble = YES;
  self.rumbleStrength = 1;
  self.leftStickDeadzone = @"default";
  self.rightStickDeadzone = @"default";
  self.gyroSteering = NO;
  self.gyroMaxRotation = 45;
  self.gyroDeadzone = 0.2;
  self.gyroRollOverlay = YES;
  self.gyroCameraRoll = NO;
  self.gyroCameraLook = NO;
  self.touchSteering = @"buttons";
  self.phoneVibration = YES;
  self.touchOpacity = 75;
  self.touchPositions = @{};
  self.touchScale = 100;
  self.touchScales = @{};
  self.driveBinds = PSSettings.defaultDriveBinds;
}

- (void)resetToDefaults {
  [self setDefaults];
  [self save];
}

- (NSDictionary*)dictionary {
  NSMutableDictionary* d = [[self sharedDictionary] mutableCopy];
  [d addEntriesFromDictionary:[self profileDictionary]];
  return d;
}

- (NSDictionary*)sharedDictionary {
  NSMutableDictionary* d = [@{
    @"showFpsCounter" : @(self.showFpsCounter),
    @"fpsCounterPosition" : self.fpsCounterPosition,
    @"performanceOverlay" : self.performanceOverlay,
    @"hiddenOverlayMetrics" : self.hiddenOverlayMetrics.allObjects,
    @"overlayOpacity" : @(self.overlayOpacity),
    @"renderScale" : @(self.renderScale),
    @"antiAliasing" : self.antiAliasing,
    @"anisotropicFiltering" : self.anisotropicFiltering,
    @"upscaling" : @(self.upscaling),
    @"upscalingTarget" : self.upscalingTarget,
    @"reflectionScale" : @(self.reflectionScale),
    @"shadowQuality" : @(self.shadowQuality),
    @"aspectRatio" : self.aspectRatio,
    @"motionBlur" : @(self.motionBlur),
    @"extendMipmaps" : @(self.extendMipmaps),
    @"frameRate" : @(self.frameRate),
    @"matchRefresh" : @(self.matchRefresh),
    @"frameBuffer" : @(self.frameBuffer),
    @"tripleBuffer" : @(self.tripleBuffer),
    @"holdLateFrames" : @(self.holdLateFrames),
    @"performancePreset" : self.performancePreset,
    @"customEcoresUpTo" : @(self.customEcoresUpTo),
    @"customReflectionRate" : @(self.customReflectionRate),
    @"customMenus30" : @(self.customMenus30),
    @"customFairCap" : @(self.customFairCap),
    @"customSeriousCap" : @(self.customSeriousCap),
    @"customBattery50Cap" : @(self.customBattery50Cap),
    @"customBattery20Cap" : @(self.customBattery20Cap),
    @"logLevel" : self.logLevel,
  } mutableCopy];
  if (self.overlayMoved)
    d[@"performanceOverlayPosition"] = @{@"x" : @(round(self.overlayOrigin.x)), @"y" : @(round(self.overlayOrigin.y))};
  return d;
}

// What goes in the profile's own file. A new setting of the Game, Controls or Cheats tab goes here,
// in setProfileDefaults and in readProfile: (which only reads what is here).
- (NSDictionary*)profileDictionary {
  return @{
    @"skipStartupVideos" : @(self.skipStartupVideos),
    @"skipStartScreen" : @(self.skipStartScreen),
    @"skipCareerVideos" : @(self.skipCareerVideos),
    @"freeRoamMusic" : @(self.freeRoamMusic),
    @"musicCard" : @(self.musicCard),
    @"overhaul" : self.overhaul,
    @"mwPhysics" : @(self.mwPhysics),
    @"proStreet" : @(self.proStreet),
    @"hdUi" : @(self.hdUi),
    @"modOptions" : _modOptions ?: @{},
    @"cheats" : [_cheats.allObjects sortedArrayUsingSelector:@selector(compare:)] ?: @[],
    @"costToState" : @(self.costToState),
    @"reputation" : @(self.reputation),
    @"setCash" : @(self.setCash),
    @"setCashProfile" : self.setCashProfile,
    @"rumble" : @(self.rumble),
    @"rumbleStrength" : @(self.rumbleStrength),
    @"leftStickDeadzone" : self.leftStickDeadzone,
    @"rightStickDeadzone" : self.rightStickDeadzone,
    @"gyroSteering" : @(self.gyroSteering),
    @"gyroMaxRotation" : @(self.gyroMaxRotation),
    @"gyroDeadzone" : @(self.gyroDeadzone),
    @"gyroRollOverlay" : @(self.gyroRollOverlay),
    @"gyroCameraRoll" : @(self.gyroCameraRoll),
    @"gyroCameraLook" : @(self.gyroCameraLook),
    @"touchSteering" : self.touchSteering,
    @"phoneVibration" : @(self.phoneVibration),
    @"touchOpacity" : @(self.touchOpacity),
    @"touchPositions" : self.touchPositions,
    @"touchScale" : @(self.touchScale),
    @"touchScales" : self.touchScales,
    @"driveControls" : self.driveBinds,
  };
}

+ (NSDictionary<NSString*, NSString*>*)defaultDriveBinds {
  NSMutableDictionary* d = [NSMutableDictionary dictionary];
  for (const rt::DriveActionInfo& a : rt::kDriveActions) d[@(a.id)] = @(rt::kDriveControls[size_t(a.config1)].id);
  return d;
}

// The Performance tab's presets (docs/MILESTONES.md, 0.1.3).
+ (NSArray<NSString*>*)performancePresets {
  return @[ @"optimized", @"balanced", @"high", @"custom" ];
}
+ (NSString*)performancePresetName:(NSString*)preset {
  return @{@"optimized" : @"Optimized", @"balanced" : @"Balanced", @"high" : @"High Performance", @"custom" : @"Custom"}[preset]
             ?: preset;
}
- (PSPerformance)performanceOf:(NSString*)preset {
  // (Not ported yet, src/runtime/unported.cpp: reflections/s. 30 in menus isn't shown or tried yet: it stays NO.)
  // {e-cores up to, reflections/s (0: every frame), 30 in menus, Fair, Serious, 50% battery, 20% battery}
  if ([preset isEqualToString:@"optimized"]) return {60, 30, NO, 48, 30, 48, 30};
  if ([preset isEqualToString:@"high"]) return {0, 0, NO, 0, 60, 0, 48};
  if ([preset isEqualToString:@"custom"])
    return {self.customEcoresUpTo, self.customReflectionRate, NO,                      self.customFairCap,
            self.customSeriousCap, self.customBattery50Cap,   self.customBattery20Cap};
  return {48, 48, NO, 48, 30, 48, 30};  // Balanced
}
- (PSPerformance)performance {
  return [self performanceOf:self.performancePreset];
}
- (NSString*)performancePresetHelp:(NSString*)preset {
  if ([preset isEqualToString:@"custom"]) return @"Choose each setting below.";
  const PSPerformance p = [self performanceOf:preset];
  NSString* (^cap)(NSInteger) = ^NSString*(NSInteger fps) {
    return fps ? [NSString stringWithFormat:@"%ld FPS", (long)fps] : @"No limit";
  };
  return [@[
    [NSString stringWithFormat:@"GPU thread on E-Cores: %@",
                               p.ecoresUpTo ? [NSString stringWithFormat:@"%ld FPS & below", (long)p.ecoresUpTo] : @"Never"],
    [NSString stringWithFormat:@"Fair Temp.: %@ · Serious Temp.: %@", cap(p.fairCap), cap(p.seriousCap)],
    [NSString stringWithFormat:@"50%% Battery: %@ · 20%% Battery: %@", cap(p.battery50Cap), cap(p.battery20Cap)],
  ] componentsJoinedByString:@"\n"];
}

+ (NSArray<NSString*>*)antiAliasingModes {
  return @[ @"off", @"bilinear", @"fxaa", @"taa", @"smaa", @"msaa2x", @"msaa4x" ];
}
+ (NSArray<NSString*>*)anisotropicFilterings {
  return @[ @"off", @"2", @"4", @"8", @"16" ];
}
+ (NSArray<NSString*>*)upscalingTargets {
  return @[ @"native", @"quality", @"balanced", @"performance", @"ultra" ];
}
+ (NSString*)upscalingTargetName:(NSString*)v {
  NSDictionary* n = @{@"native" : @"Native", @"quality" : @"Quality", @"balanced" : @"Balanced",
                      @"performance" : @"Performance", @"ultra" : @"Ultra Performance"};
  return n[v] ?: v;
}
+ (BOOL)upscalingSupported {
  static BOOL supported;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    supported = dev && [MTLFXSpatialScalerDescriptor supportsDevice:dev];
  });
  return supported;
}
- (BOOL)upscales { return self.upscaling && PSSettings.upscalingSupported; }
- (BOOL)canUseAntiAliasing:(NSString*)v { return !self.upscales || ![@[ @"bilinear", @"taa" ] containsObject:v]; }
- (NSString*)usedAntiAliasing { return [self canUseAntiAliasing:self.antiAliasing] ? self.antiAliasing : @"off"; }
// The usual factors of these targets, each way. Never below 25%, the lowest Render Scale.
- (double)drawnScale {
  double full = double(self.renderScale);
  if (!self.upscales) return full;
  NSDictionary* factors = @{@"native" : @1.0, @"quality" : @1.5, @"balanced" : @1.7, @"performance" : @2.0, @"ultra" : @3.0};
  return std::max(25.0, full / [factors[self.upscalingTarget] ?: @1.0 doubleValue]);
}
+ (NSArray<NSNumber*>*)gyroRotations { return @[ @25, @35, @45 ]; }
+ (NSArray<NSString*>*)touchSteerings { return @[ @"buttons", @"analogue" ]; }
+ (NSString*)touchSteeringName:(NSString*)mode { return [mode isEqualToString:@"analogue"] ? @"Analogue" : @"Buttons"; }
+ (NSArray<NSString*>*)deadzones {
  NSMutableArray* a = [@[ @"default", @"off" ] mutableCopy];
  for (int p = 5; p <= 50; p += 5) [a addObject:[NSString stringWithFormat:@"%d", p]];
  return a;
}
+ (NSString*)antiAliasingName:(NSString*)v {
  NSDictionary* n = @{@"off" : @"Off", @"bilinear" : @"Bilinear", @"taa" : @"TAA", @"fxaa" : @"FXAA", @"smaa" : @"SMAA",
                      @"msaa2x" : @"MSAA 2x (Game)", @"msaa4x" : @"MSAA 4x"};
  return n[v] ?: v;
}
+ (BOOL)screenIs120Hz { return UIScreen.mainScreen.maximumFramesPerSecond >= 120; }
+ (BOOL)frameRateSuits60Hz:(NSInteger)fps { return fps == 30 || fps == 60; }

+ (NSString*)screenRatioName {
  CGSize px = UIScreen.mainScreen.nativeBounds.size;
  double r = std::max(px.width, px.height) / std::max(1.0, double(std::min(px.width, px.height)));
  double x = std::round(r * 9 * 2) / 2;  // in halves: 19.5:9
  return [NSString stringWithFormat:@"%g:9", x];
}

+ (NSString*)anisotropicFilteringName:(NSString*)v {
  return [v isEqualToString:@"off"] ? @"Off" : [v stringByAppendingString:@"x"];
}
+ (NSString*)deadzoneName:(NSString*)v {
  if ([v isEqualToString:@"default"]) return @"Default";
  if ([v isEqualToString:@"off"]) return @"Off";
  return [v stringByAppendingString:@"%"];
}
+ (double)fillWidthFactor {
  CGSize px = UIScreen.mainScreen.nativeBounds.size;
  double r = std::max(px.width, px.height) / std::max(1.0, double(std::min(px.width, px.height)));
  return [PSSettings.shared.aspectRatio isEqualToString:@"fill"] && r > 16.0 / 9 + 0.01 ? r / (16.0 / 9) : 1.0;
}
// The size the game is drawn at: 16:9 at the render scale, or with Aspect
// Ratio "fill" that many more pixels across (the screen's shape; Metal
// renderer: MetalOptions::widthFactor).
+ (NSString*)renderSize:(double)percent {
  double k = PSSettings.fillWidthFactor;
  long w = lround(1280.0 * k * percent / 100), h = lround(720.0 * percent / 100);
  NSString* tag = k > 1 ? [NSString stringWithFormat:@" (%@)", PSSettings.screenRatioName] : percent == 100 ? @" (Game)" : @"";
  return [NSString stringWithFormat:@"%ld×%ld%@", w, h, tag];
}
+ (NSString*)renderScaleHelp:(NSInteger)percent {
  NSString* what = PSSettings.shared.upscales ? @"Upscaled resolution: " : @"Internal resolution: ";
  return [what stringByAppendingString:[self renderSize:percent]];
}
+ (double)deadzoneFraction:(NSString*)v {
  int p = v.intValue;  // (0 for "default" and "off")
  return std::clamp(p, 0, 50) / 100.0;
}

static BOOL WriteSettings(NSDictionary* d, NSString* path) {
  NSData* data = [NSJSONSerialization dataWithJSONObject:d
                                                 options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys
                                                   error:nil];
  const BOOL ok = [data writeToFile:path atomically:YES];
  if (!ok) PS_LOG("app", "error: the settings couldn't be written to %s", PSStd(path).c_str());
  return ok;
}
static NSString* ProfileSettings(NSString* dir) { return [dir stringByAppendingPathComponent:@(ps::kProfileSettings)]; }

- (void)save {
  if (!_profileDir) {
    WriteSettings([self dictionary], PSSettingsPath());
    return;
  }
  WriteSettings([self sharedDictionary], PSSettingsPath());
  WriteSettings([self profileDictionary], ProfileSettings(_profileDir));
}

- (void)useProfile:(NSString*)dir of:(NSArray<NSString*>*)all {
  if (!dir && !_profileDir) return;  // (still nobody: settings.json has them all)
  if (!_profileDir) {
    // The settings so far were nobody's own: each profile without a file of its own gets them. Only
    // once all have them do they go from settings.json, so that this can be done again.
    BOOL given = YES;
    for (NSString* each in all) {
      if ([NSFileManager.defaultManager fileExistsAtPath:ProfileSettings(each)]) continue;
      NSMutableDictionary* d = [[self profileDictionary] mutableCopy];
      if (![self.setCashProfile isEqualToString:each.lastPathComponent])  // (cash that waits is one profile's)
        [d removeObjectsForKeys:@[ @"setCash", @"setCashProfile" ]];
      const BOOL ok = WriteSettings(d, ProfileSettings(each));
      PS_LOG("profile", "%s has settings of its own now%s", each.lastPathComponent.UTF8String, ok ? "" : ": failed");
      given = given && ok;
    }
    if (!given) return;  // (as before, for everybody)
    WriteSettings([self sharedDictionary], PSSettingsPath());
  }
  const BOOL other = dir && ![dir isEqualToString:_profileDir];
  _profileDir = [dir copy];
  [self setProfileDefaults];
  NSData* data = dir ? [NSData dataWithContentsOfFile:ProfileSettings(dir)] : nil;
  NSDictionary* d = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
  if ([d isKindOfClass:NSDictionary.class]) [self readProfile:d];
  if (![self.setCashProfile isEqualToString:dir.lastPathComponent]) {  // (a file that came with another profile)
    self.setCash = -1;
    self.setCashProfile = @"";
  }
  if (other)  // (main.mm's line at the app's start has only the shared ones right)
    PS_LOG("app", "settings of %s: %s", dir.lastPathComponent.UTF8String, PSStd([self profileDictionary].description).c_str());
}
@end

#pragma mark - SVG

// What the icons use: <path d fill fill-rule> with M L H V C S Q Z commands, absolute
// and relative, inside the root viewBox.
static NSString* SvgAttr(NSString* tag, NSString* name) {
  NSString* pattern = [NSString stringWithFormat:@"\\s%@=\"([^\"]*)\"", name];
  NSRegularExpression* re = [NSRegularExpression regularExpressionWithPattern:pattern options:0 error:nil];
  NSTextCheckingResult* m = [re firstMatchInString:tag options:0 range:NSMakeRange(0, tag.length)];
  return m ? [tag substringWithRange:[m rangeAtIndex:1]] : nil;
}

static UIBezierPath* SvgPath(NSString* d) {
  UIBezierPath* p = [UIBezierPath bezierPath];
  const char* s = d.UTF8String;
  char cmd = 0;
  CGPoint cur = CGPointZero, start = CGPointZero, ctrl = CGPointZero;
  char prev = 0;
  auto skip = [&] { while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') s++; };
  auto num = [&](double* v) {
    skip();
    char* end = nullptr;
    *v = strtod(s, &end);
    if (end == s) return false;
    s = end;
    return true;
  };
  for (;;) {
    skip();
    if (!*s) break;
    if (isalpha((unsigned char)*s)) cmd = *s++;
    else if (!cmd) break;
    bool rel = islower((unsigned char)cmd);
    char C = (char)toupper((unsigned char)cmd);
    double v[6];
    auto pt = [&](double x, double y) { return rel ? CGPointMake(cur.x + x, cur.y + y) : CGPointMake(x, y); };
    if (C == 'Z') {
      [p closePath];
      cur = start;
      prev = 'Z';
      cmd = 0;  // a number straight after Z is malformed: stop there
      continue;
    }
    if (C == 'M' || C == 'L') {
      if (!num(&v[0]) || !num(&v[1])) break;
      cur = pt(v[0], v[1]);
      if (C == 'M') {
        [p moveToPoint:cur];
        start = cur;
        cmd = rel ? 'l' : 'L';  // further pairs are lines
      } else {
        [p addLineToPoint:cur];
      }
    } else if (C == 'H' || C == 'V') {
      if (!num(&v[0])) break;
      if (C == 'H') cur.x = rel ? cur.x + v[0] : v[0];
      else cur.y = rel ? cur.y + v[0] : v[0];
      [p addLineToPoint:cur];
    } else if (C == 'C') {
      for (int i = 0; i < 6; i++)
        if (!num(&v[i])) return p;
      CGPoint c1 = pt(v[0], v[1]), c2 = pt(v[2], v[3]), e = pt(v[4], v[5]);
      [p addCurveToPoint:e controlPoint1:c1 controlPoint2:c2];
      ctrl = c2;
      cur = e;
    } else if (C == 'S') {
      for (int i = 0; i < 4; i++)
        if (!num(&v[i])) return p;
      CGPoint c1 = (prev == 'C' || prev == 'S') ? CGPointMake(2 * cur.x - ctrl.x, 2 * cur.y - ctrl.y) : cur;
      CGPoint c2 = pt(v[0], v[1]), e = pt(v[2], v[3]);
      [p addCurveToPoint:e controlPoint1:c1 controlPoint2:c2];
      ctrl = c2;
      cur = e;
    } else if (C == 'Q') {
      for (int i = 0; i < 4; i++)
        if (!num(&v[i])) return p;
      CGPoint c = pt(v[0], v[1]), e = pt(v[2], v[3]);
      [p addQuadCurveToPoint:e controlPoint:c];
      cur = e;
    } else {
      break;  // unsupported command: draw what we have
    }
    prev = C;
  }
  return p;
}

// An element's opacity, as an attribute or in its style ("opacity: 0.5", "opacity: var(--name, 0.5)").
static CGFloat SvgOpacity(NSString* tag) {
  NSString* v = SvgAttr(tag, @"opacity");
  if (!v) {
    static NSRegularExpression* re = [NSRegularExpression
        regularExpressionWithPattern:@"(?:^|[;\\s])opacity:\\s*(?:var\\([^,)]*,\\s*)?([0-9.]+)" options:0 error:nil];
    NSString* style = SvgAttr(tag, @"style") ?: @"";
    NSTextCheckingResult* m = [re firstMatchInString:style options:0 range:NSMakeRange(0, style.length)];
    if (m) v = [style substringWithRange:[m rangeAtIndex:1]];
  }
  return v ? v.doubleValue : 1;
}

// <path> and <rect> (rounded with rx or ry) are drawn; <g> only gives its opacity.
static UIImage* SvgImage(NSString* name, CGFloat height, bool square) {
  NSString* path = [NSBundle.mainBundle pathForResource:name ofType:@"svg"];
  NSString* svg = path ? [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil] : nil;
  if (!svg) return nil;
  CGRect box = CGRectZero;
  NSMutableArray<UIBezierPath*>* paths = [NSMutableArray array];
  NSMutableArray<NSNumber*>* alphas = [NSMutableArray array];
  NSMutableArray<NSNumber*>* groups = [NSMutableArray array];  // the open <g>'s opacities
  NSRegularExpression* tags = [NSRegularExpression regularExpressionWithPattern:@"</?(svg|path|rect|g)\\b[^>]*>" options:0 error:nil];
  for (NSTextCheckingResult* m in [tags matchesInString:svg options:0 range:NSMakeRange(0, svg.length)]) {
    NSString* tag = [svg substringWithRange:m.range];
    if ([tag hasPrefix:@"<svg"]) {
      NSArray* vb = [SvgAttr(tag, @"viewBox") componentsSeparatedByCharactersInSet:
                                                  [NSCharacterSet characterSetWithCharactersInString:@" ,"]];
      if (vb.count == 4) box = CGRectMake([vb[0] doubleValue], [vb[1] doubleValue], [vb[2] doubleValue], [vb[3] doubleValue]);
      continue;
    }
    if ([tag hasPrefix:@"</g"]) {
      [groups removeLastObject];
      continue;
    }
    CGFloat alpha = SvgOpacity(tag) * (groups.count ? groups.lastObject.doubleValue : 1);
    if ([tag hasPrefix:@"<g"]) {
      [groups addObject:@(alpha)];
      continue;
    }
    UIBezierPath* p;
    if ([tag hasPrefix:@"<rect"]) {
      const CGRect r = CGRectMake(SvgAttr(tag, @"x").doubleValue, SvgAttr(tag, @"y").doubleValue,
                                  SvgAttr(tag, @"width").doubleValue, SvgAttr(tag, @"height").doubleValue);
      if (r.size.width <= 0 || r.size.height <= 0) continue;
      const CGFloat radius = (SvgAttr(tag, @"rx") ?: SvgAttr(tag, @"ry")).doubleValue;
      p = radius > 0 ? [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:radius] : [UIBezierPath bezierPathWithRect:r];
    } else {
      NSString* d = SvgAttr(tag, @"d");
      if (!d) continue;
      p = SvgPath(d);
    }
    p.usesEvenOddFillRule = [SvgAttr(tag, @"fill-rule") isEqualToString:@"evenodd"];
    [paths addObject:p];
    [alphas addObject:@(alpha)];
  }
  if (!paths.count || box.size.width <= 0 || box.size.height <= 0) return nil;
  const CGSize size = CGSizeMake(square ? height : height * box.size.width / box.size.height, height);
  UIGraphicsImageRenderer* r = [[UIGraphicsImageRenderer alloc] initWithSize:size];
  UIImage* img = [r imageWithActions:^(UIGraphicsImageRendererContext* ctx) {
    CGContextRef c = ctx.CGContext;
    CGFloat s = std::min(size.width / box.size.width, size.height / box.size.height);
    CGContextTranslateCTM(c, (size.width - box.size.width * s) / 2, (size.height - box.size.height * s) / 2);
    CGContextScaleCTM(c, s, s);
    CGContextTranslateCTM(c, -box.origin.x, -box.origin.y);
    for (NSUInteger i = 0; i < paths.count; i++) {
      [[UIColor colorWithWhite:1 alpha:alphas[i].doubleValue] setFill];
      [paths[i] fill];
    }
  }];
  return [img imageWithRenderingMode:UIImageRenderingModeAlwaysTemplate];
}

UIImage* PSSvgImage(NSString* name, CGFloat size) { return SvgImage(name, size, true); }
UIImage* PSSvgImageOfHeight(NSString* name, CGFloat height) { return SvgImage(name, height, false); }

UIImage* PSSymbol(NSString* name, CGFloat size, UIImageSymbolWeight weight) {
  UIImage* i = [UIImage systemImageNamed:name
                       withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:size weight:weight]];
  if (!i) PS_LOG("app", "error: the system has no icon '%s'", name.UTF8String);
  return i;
}

UIImage* PSPadGlyph(NSString* control, CGFloat size) {
  static NSDictionary<NSString*, NSString*>* names = @{
    @"a" : @"a.circle.fill",
    @"b" : @"b.circle.fill",
    @"x" : @"x.circle.fill",
    @"y" : @"y.circle.fill",
    @"lb" : @"lb.button.roundedbottom.horizontal.fill",
    @"rb" : @"rb.button.roundedbottom.horizontal.fill",
    @"lt" : @"lt.button.roundedtop.horizontal.fill",
    @"rt" : @"rt.button.roundedtop.horizontal.fill",
    @"view" : @"rectangle.fill.on.rectangle.fill.circle.fill",
    @"menu" : @"line.3.horizontal.circle.fill",
    @"l3" : @"l.joystick.press.down.fill",
    @"r3" : @"r.joystick.press.down.fill",
    @"dpad-up" : @"dpad.up.filled",
    @"dpad-down" : @"dpad.down.filled",
    @"dpad-left" : @"dpad.left.filled",
    @"dpad-right" : @"dpad.right.filled",
    @"rs-up" : @"r.joystick.tilt.up.fill",
    @"rs-down" : @"r.joystick.tilt.down.fill",
    @"rs-left" : @"r.joystick.tilt.left.fill",
    @"rs-right" : @"r.joystick.tilt.right.fill",
  };
  static NSDictionary<NSString*, NSString*>* playStation = @{
    @"a" : @"xmark.circle.fill",
    @"b" : @"circle.circle.fill",
    @"x" : @"square.circle.fill",
    @"y" : @"triangle.circle.fill",
    @"lb" : @"l1.button.roundedbottom.horizontal.fill",
    @"rb" : @"r1.button.roundedbottom.horizontal.fill",
    @"lt" : @"l2.button.roundedtop.horizontal.fill",
    @"rt" : @"r2.button.roundedtop.horizontal.fill",
    @"l3" : @"l3.button.angledbottom.horizontal.left.fill",
    @"r3" : @"r3.button.angledbottom.horizontal.right.fill",
  };
  if (!control.length) return nil;
  NSString* name = names[control];
  if (PSPadIsPlayStation()) {
    if ([control isEqualToString:@"view"] || [control isEqualToString:@"menu"]) {
      name = PSPadSystemSymbol(control);
      NSString* filled = [name stringByAppendingString:@".fill"];
      if (filled && [UIImage systemImageNamed:filled]) name = filled;  // (as the others)
    } else {
      name = playStation[control] ?: name;
    }
  }
  if (!name) return nil;
  return [PSSymbol(name, size, UIImageSymbolWeightRegular) imageWithTintColor:UIColor.whiteColor
                                                                renderingMode:UIImageRenderingModeAlwaysOriginal];
}
