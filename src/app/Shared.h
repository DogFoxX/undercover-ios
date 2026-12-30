#pragma once
#import <UIKit/UIKit.h>

#include <string>

// ---- Theme (docs/DESIGN.md) ----
#define PS_RGB(hex) [UIColor colorWithRed:((hex >> 16) & 0xFF) / 255.0 green:((hex >> 8) & 0xFF) / 255.0 blue:(hex & 0xFF) / 255.0 alpha:1]
#define PS_PRIMARY PS_RGB(0xECBC2A)  // over the game: its overlays, menu and load screen
#define PS_ACCENT PS_RGB(0xECBC2A)   // the launcher
#define PS_CAPTION PS_RGB(0xACB4BE)  // the launcher's captions ("LAST PLAYED")
#define PS_BG PS_RGB(0x1e1e1e)
#define PS_BG2 PS_RGB(0x2F3541)

UIButton* PSPrimaryButton(NSString* title);
UIButton* PSSecondaryButton(NSString* title);
void PSStyleChoice(UIButton* b, BOOL selected);  // primary when selected, secondary otherwise
UILabel* PSHeader(NSString* text);
UILabel* PSSubheader(NSString* text);
UILabel* PSHelp(NSString* text);
UILabel* PSBody(NSString* text);
UIStackView* PSOverlayOpacityControl(void (^changed)(void));

// A bundled icons/<name>.svg drawn into a template image `size` points square
// (tint it), centred; nil if it isn't there. Half-clear parts (opacity) stay so.
UIImage* PSSvgImage(NSString* name, CGFloat size);
// The same `height` points high and as wide as its shape (a 32x24 icon is 4/3 as wide).
UIImage* PSSvgImageOfHeight(NSString* name, CGFloat height);
// One of the system's own icons (SF Symbols), `size` as a font's: takes the tint.
UIImage* PSSymbol(NSString* name, CGFloat size, UIImageSymbolWeight weight);
// The system's glyph for a control of the connected controller (Xbox's or PlayStation's), always
// white. `control`: remap.h's ids ("a", "lb", "rs-up", "view" ...) and "menu". Nil if it has none:
// show its name then. An icon that stays on screen: set it in PSPadKeepIcon (PadNav.h).
UIImage* PSPadGlyph(NSString* control, CGFloat size);

// ---- Paths (everything lives in the app's root = Documents, visible in Files) ----
NSString* PSRoot();
NSString* PSDlcDir();
NSString* PSSaveDir();  // the profiles' folders (src/core/profiles.h)
// Title Update 3 as applied from Files (Library, not Documents; src/runtime/title_update.h).
NSString* PSAppliedTuDir();
NSString* PSSettingsPath();
NSString* PSLogPath();
// Starts log.txt afresh with the app, device and iOS versions: at launch and
// each time the game starts (so a log holds one game session).
// Opens log.txt: at app launch it carries on (a crashed session's log stays);
// a game session moves it to log.prev.txt first (PSLogPrevPath) and starts anew.
void PSLogStart(BOOL gameSession);
// The Log Level setting (src/core/log.h) to the log; PSLogStart does it too.
void PSApplyLogLevel();
NSString* PSLogPrevPath();
std::string PSStd(NSString* s);
NSString* PSNS(const std::string& s);

NSString* PSAppVersion();  // "0.1.0" (version.yml)
NSString* PSFormatBytes(uint64_t bytes);
NSString* PSShortDate(NSDate* d);
NSString* PSShortDateTime(NSDate* d);
NSString* PSPlayTime(int64_t seconds);

// ---- settings.json ----
// The Game, Controls and Cheats tabs' settings are the active profile's own, in <its folder>/settings.json;
// the others are for all, in PSSettingsPath(). Without a profile that has them all, for the first one.
@interface PSSettings : NSObject
@property(nonatomic) BOOL showFpsCounter;
@property(nonatomic, copy) NSString* fpsCounterPosition;   // "left" | "right"
@property(nonatomic, copy) NSString* performanceOverlay;   // "off" | "minimal" | "detailed" | "custom"
// Where the performance overlay was dragged to (points from the game view's
// top-left); not set until the player drags it, so it follows fpsCounterPosition.
@property(nonatomic) BOOL overlayMoved;
@property(nonatomic) CGPoint overlayOrigin;
// The FPS counter's and performance overlay's background opacity: percent, 5..100 in steps of 5 (default 75).
@property(nonatomic) NSInteger overlayOpacity;
@property(nonatomic, copy) NSSet<NSString*>* hiddenOverlayMetrics;
+ (NSArray<NSString*>*)overlayMetrics;
- (BOOL)showsOverlayMetric:(NSString*)metric;
@property(nonatomic) BOOL skipStartupVideos;
@property(nonatomic) BOOL skipStartScreen;
@property(nonatomic) BOOL skipCareerVideos;
@property(nonatomic) BOOL freeRoamMusic;  // src/runtime/free_music.h
@property(nonatomic) BOOL musicCard;      // with it: the song's name on screen
// Mods (src/runtime/mods.h, hd_textures.h), used from the next Play.
@property(nonatomic, copy) NSString* overhaul;  // "off" | "directorsCut" | "reformed" | "exposed" (the one picked)
- (NSString*)usedOverhaul;                       // the same, "off" while its files aren't built (Mods.h)
// Most Wanted's driving physics (src/runtime/mw/): in place of the game's, whatever the overhaul.
@property(nonatomic) BOOL mwPhysics;
@property(nonatomic) BOOL proStreet;  // as picked
- (BOOL)usesProStreet;                             // the same, off with an overhaul or MW Physics, or in an app built without it
@property(nonatomic) BOOL hdUi;
// Their options: each one's values, the default first (hdUiButtons: the connected controller's, until one is picked).
+ (NSDictionary<NSString*, NSArray<NSString*>*>*)modOptionValues;
- (NSString*)modOption:(NSString*)name;
- (BOOL)modOptionOn:(NSString*)name;
- (void)setModOption:(NSString*)name to:(NSString*)value;
// The GPU reads the mods' compressed pictures (an A17 Pro or newer); unpacked they would take too much memory.
@property(class, nonatomic, readonly) BOOL hdSupported;
// A file the build put in for HD UI (tools/build_ipa.py), nil if it was built without it.
+ (NSString*)modFile:(NSString*)name;
// Cheats (src/runtime/cheats.h); from the launcher at Play, from the in-game menu at once.
+ (NSArray<NSString*>*)cheatNames;  // the switches, all off by default
- (BOOL)cheat:(NSString*)name;
- (void)setCheat:(NSString*)name on:(BOOL)on;
+ (NSArray<NSNumber*>*)cheatMultipliers;  // 1, the default, is the game's own
@property(nonatomic) NSInteger costToState;
@property(nonatomic) NSInteger reputation;
// Set Cash: what the Career of the profile in this folder gets when it is next
// driven; the game's session clears it then. -1: nothing waits.
@property(nonatomic) NSInteger setCash;
@property(nonatomic, copy) NSString* setCashProfile;
// Graphics. renderScale: percent of the game's 1280x720, 25..200 in steps of 5
// (100 = the Xbox 360's own resolution).
// antiAliasing: "off" | "bilinear" | "fxaa" | "taa" | "smaa" | "msaa2x" | "msaa4x".
// anisotropicFiltering: "off" | "2" | "4" | "8" | "16".
@property(nonatomic) NSInteger renderScale;
@property(nonatomic, copy) NSString* antiAliasing;
@property(nonatomic, copy) NSString* anisotropicFiltering;
// Extended Mipmaps: textures get the smaller mip levels the game leaves out
// (gpu::MetalOptions::extendMipmaps). Off: as the console.
@property(nonatomic) BOOL extendMipmaps;
// MetalFX Upscaling: the game is drawn smaller than renderScale by the target's
// factor (1 to 3) and upscaled to it.
// Anti-aliasing comes before it; Bilinear and TAA can't be used with it (the
// choice is kept: usedAntiAliasing).
@property(nonatomic) BOOL upscaling;
@property(nonatomic, copy) NSString* upscalingTarget;  // "native" | "quality" | "balanced" | "performance" | "ultra"
@property(class, nonatomic, readonly) BOOL upscalingSupported;
@property(nonatomic, readonly) BOOL upscales;                 // on, and the device has it
@property(nonatomic, readonly) double drawnScale;             // percent the game is drawn at: renderScale unless it upscales
@property(nonatomic, readonly) NSString* usedAntiAliasing;    // antiAliasing, or "off" if that can't be used now
- (BOOL)canUseAntiAliasing:(NSString*)v;
+ (NSArray<NSString*>*)upscalingTargets;
+ (NSString*)upscalingTargetName:(NSString*)v;
// reflectionScale: percent of the game's own size of the car's reflections (two round
// maps of 256x256): 300 (Ultra), 200 (High), 100 (Normal, the game's), 75 (Low), 50 (Very Low).
@property(nonatomic) NSInteger reflectionScale;
// shadowQuality: percent of the game's own three 1024x1024 shadow maps: 200 (Ultra), 150
// (High), 100 (Normal, the game's), 75 (Low), 50 (Very Low); 0: no shadows.
@property(nonatomic) NSInteger shadowQuality;
// aspectRatio: "game" (16:9, bars at the sides) | "fill" (the screen's own shape).
@property(nonatomic, copy) NSString* aspectRatio;
// Frame Rate: 30 (the console's), 48, 60, 80 or 120 frames a second (48 was 40 before 0.1.2).
@property(nonatomic) BOOL motionBlur;
@property(nonatomic) NSInteger frameRate;
// The screen refreshes at 48 or 30 Hz when the game runs at 48 or 30 fps (120 Hz screens).
@property(nonatomic) BOOL matchRefresh;
// Frame pacing (src/gpu/frame_pacer.h); tripleBuffer only counts with frameBuffer on.
@property(nonatomic) BOOL frameBuffer;
@property(nonatomic) BOOL tripleBuffer;
@property(nonatomic) BOOL holdLateFrames;
// Performance tab (0.1.3): a preset, or Custom with the custom* values (kept whatever preset is
// chosen). `performance` gives the values in use. Frame rates: 0 is "Off" (no cap) or "Never".
@property(nonatomic, copy) NSString* performancePreset;  // "optimized" | "balanced" (default) | "high" | "custom"
@property(nonatomic) NSInteger customEcoresUpTo;         // GPU thread on the efficiency cores at this rate and below: 0, 30, 48, 60
@property(nonatomic) NSInteger customReflectionRate;     // 30, 48, 60; 0: follows the frame rate (every frame)
@property(nonatomic) BOOL customMenus30;                 // 30 fps whenever no race is driven
@property(nonatomic) NSInteger customFairCap;            // 0, 30, 48, 60
@property(nonatomic) NSInteger customSeriousCap;         // 0, 30, 48
@property(nonatomic) NSInteger customBattery50Cap;       // 0, 30, 48, 60 (at 50% battery or less, not charging)
@property(nonatomic) NSInteger customBattery20Cap;       // 0, 30, 48 (at 20% or less)
typedef struct {
  NSInteger ecoresUpTo, reflectionRate;
  BOOL menus30;
  NSInteger fairCap, seriousCap, battery50Cap, battery20Cap;
} PSPerformance;
@property(nonatomic, readonly) PSPerformance performance;
- (PSPerformance)performanceOf:(NSString*)preset;
+ (NSArray<NSString*>*)performancePresets;
+ (NSString*)performancePresetName:(NSString*)preset;
// What a preset sets, for its help text (Custom: what Custom is).
- (NSString*)performancePresetHelp:(NSString*)preset;
// Log Level (System tab, src/core/log.h): "off" | "normal" (default) | "debug".
@property(nonatomic, copy) NSString* logLevel;
// Controls. Deadzones: "default" | "off" | "5" .. "50" (percent, steps of 5).
@property(nonatomic) BOOL rumble;
@property(nonatomic) double rumbleStrength;  // 0..16, steps of 0.5; 1 = the game's own strength (Game.mm)
@property(nonatomic, copy) NSString* leftStickDeadzone;
@property(nonatomic, copy) NSString* rightStickDeadzone;
// Gyro steering (Controls tab, "Gyro Settings"; in-game menu Controls > Gyro Settings; src/app/Gyro.h).
// gyroMaxRotation: degrees to full lock, each way: 25, 35 or 45. gyroDeadzone: degrees each way
// from level that don't steer, 0..2 in steps of 0.1. gyroRollOverlay: the roll line over the game in a race.
// gyroCameraRoll: the driving camera rolls with the phone. gyroCameraLook: the hood and bumper cameras look into the corner.
@property(nonatomic) BOOL gyroSteering;
@property(nonatomic) NSInteger gyroMaxRotation;
@property(nonatomic) double gyroDeadzone;
@property(nonatomic) BOOL gyroRollOverlay;
@property(nonatomic) BOOL gyroCameraRoll;
@property(nonatomic) BOOL gyroCameraLook;
+ (NSArray<NSNumber*>*)gyroRotations;  // 25, 35, 45
// Touch driving controls (Controls tab, "Touch Controls"; src/app/TouchDrive.h): there while the car is
// driven without a controller. touchSteering: "buttons" (default) | "analogue". phoneVibration: the
// game's rumble on the phone's own haptics, without a controller.
@property(nonatomic, copy) NSString* touchSteering;
@property(nonatomic) BOOL phoneVibration;
@property(nonatomic) NSInteger touchOpacity;  // 10..100 in steps of 5: the controls (the speedometer: its background)
// "Edit Positions" (src/app/TouchEdit.h): where the controls were moved to: a control's id (touch_layout.h) to its
// middle, x from the middle of the screen and y from its top, in design pixels. What isn't in it is where it is by
// default. touchScale: the size of them all, 50..200% in steps of 5; touchScales: a control's own size on top of that
// (its id to a factor), what isn't in it is 1.
@property(nonatomic, copy) NSDictionary<NSString*, NSArray<NSNumber*>*>* touchPositions;
@property(nonatomic) NSInteger touchScale;
@property(nonatomic, copy) NSDictionary<NSString*, NSNumber*>* touchScales;
+ (NSArray<NSString*>*)touchSteerings;
+ (NSString*)touchSteeringName:(NSString*)mode;
// Remapped driving controls (Controls tab, "Remap Controls"; src/runtime/remap.h): each driving
// action's id to its control's id ("" unbound), for every action. The game's controller must be
// set to Configuration 1: the actions are given to the game on its Configuration 1 controls.
@property(nonatomic, copy) NSDictionary<NSString*, NSString*>* driveBinds;
+ (NSDictionary<NSString*, NSString*>*)defaultDriveBinds;
+ (instancetype)shared;
+ (NSArray<NSString*>*)antiAliasingModes;
+ (NSArray<NSString*>*)anisotropicFilterings;
+ (NSArray<NSString*>*)deadzones;
+ (NSString*)antiAliasingName:(NSString*)v;
+ (NSString*)anisotropicFilteringName:(NSString*)v;  // "Off", "2x", ...
+ (NSString*)screenRatioName;  // the screen's shape, e.g. "19.5:9"
+ (BOOL)screenIs120Hz;          // ProMotion: 48, 80 and 120 fps need it (even pacing)
+ (BOOL)frameRateSuits60Hz:(NSInteger)fps;  // 30 and 60: shown evenly without it
+ (NSString*)deadzoneName:(NSString*)v;
// Help text for a render scale: "Internal resolution: 960x540" ("... (Game)" at 100%);
// "Upscaled resolution: ..." with upscaling on.
+ (NSString*)renderScaleHelp:(NSInteger)percent;
// The size the game is drawn at: "1565×720 (19.5:9)", "1280×720 (Game)", "960×540".
+ (NSString*)renderSize:(double)percent;
// Aspect Ratio "fill" on a screen wider than 16:9: how many times more pixels
// the game is drawn across (screen / 16:9; 1 otherwise).
+ (double)fillWidthFactor;
// A stick deadzone as a fraction (0 for default and off).
+ (double)deadzoneFraction:(NSString*)v;
- (void)save;
// The active profile's folder (nil: there is none) and all of them. Reads its own settings: at the launcher's
// start and whenever the profiles may have changed. Not while the game runs.
- (void)useProfile:(NSString*)dir of:(NSArray<NSString*>*)all;
// Every setting back to its default (mods and cheats too), and saved; of the profiles' own only the
// active one's. Nothing else: the profiles, saves, game, update and DLC aren't settings.
- (void)resetToDefaults;
- (NSDictionary*)dictionary;
@end
