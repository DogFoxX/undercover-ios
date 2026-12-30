#import "Game.h"

#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>
#import <mach/mach.h>
#import <os/proc.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <string>
#import <sys/resource.h>

#import "Audio.h"
#import "Gyro.h"
#import "ModOptions.h"
#import "Mods.h"
#import "PadNav.h"
#import "Remap.h"
#import "Shared.h"
#import "MenuTouch.h"
#import "TouchDrive.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <deque>
#include <vector>

#include "../core/content.h"
#include "../core/iso.h"
#include "../core/log.h"
#include "../core/profiles.h"
#include "../gpu/gpu.h"
#include "../gpu/phases.h"

namespace rt {
extern uint8_t* g_base;  // guest address space (runtime/memory.cpp)
}
#include "../runtime/aspect.h"
#include "../runtime/boot.h"
#include "../runtime/colour_tables.h"
#include "../runtime/files.h"
#include "../runtime/free_music.h"
#include "../runtime/car_lights.h"
#include "../runtime/night_lights.h"
#include "../runtime/hd_textures.h"
#include "../runtime/mods.h"
#include "../runtime/mw_physics.h"
#include "../runtime/prostreet.h"
#include "../runtime/game_speed.h"
#include "../runtime/gpu.h"
#include "../runtime/gyro.h"
#include "../runtime/input.h"
#include "../runtime/cheats.h"
#include "../runtime/pause.h"
#include "../runtime/profile.h"
#include "../runtime/driving.h"
#include "../runtime/remap.h"
#include "../runtime/shadow.h"
#include "../runtime/startup.h"
#include "../runtime/threads.h"
#include "../runtime/title_update.h"
#include "../runtime/touch_drive.h"
#include "../runtime/touch_ui.h"

// The cheats that are switched on (launcher's Cheats tab, in-game menu).
static void ReadCheatSwitches(PSSettings* st, rt::CheatChoice& cheats) {
  cheats.infiniteCash = [st cheat:@"infiniteCash"];
  cheats.infiniteNitrous = [st cheat:@"infiniteNitrous"];
  cheats.infiniteSpeedbreaker = [st cheat:@"infiniteSpeedbreaker"];
  cheats.instantEvade = [st cheat:@"instantEvade"];
  cheats.neverBusted = [st cheat:@"neverBusted"];
  cheats.maxHeat = [st cheat:@"maxHeat"];
  cheats.winRaces = [st cheat:@"winRaces"];
  cheats.freezeTimers = [st cheat:@"freezeTimers"];
  cheats.ghost = [st cheat:@"ghost"];
  cheats.freeCars = [st cheat:@"freeCars"];
  cheats.unlockCars = [st cheat:@"unlockCars"];
  cheats.unlockParts = [st cheat:@"unlockParts"];
  cheats.costToState = int(st.costToState);
  cheats.reputation = int(st.reputation);
}

// Shadow Quality as the renderer's scale ("Off" draws nothing into the maps: they stay at the game's size).
static float ShadowScale(PSSettings* st) { return st.shadowQuality > 0 ? float(st.shadowQuality) / 100.f : 1.f; }
// One of an overhaul's choices as the runtime names it, after `group`; "" for the first, which is what the mod has anyway.
static std::string PickedPart(PSSettings* st, NSString* name, const char* group) {
  NSString* v = [st modOption:name];
  return !v || [v isEqualToString:PSSettings.modOptionValues[name].firstObject] ? std::string() : group + PSStd(v);
}

// The overhaul that is on, as the runtime takes it.
struct ModSetup {
  rt::ModChoice choice;
  rt::TexturePacks packs;
  std::vector<std::string> files, without;  // (only as the game starts, as the next three)
  std::string barriers;  // the World Map Patch's, "" without it
  bool lights = false, cycle = false, night = false;  // Undercover Exposed's
  float lampLight = 1;
  rt::NightLights real;
  std::string colourTables;
  bool betaHud = false;
  std::string data;
  bool visuals = false;  // its colour tables are on
  std::string look, lookTable;  // a ReShade preset
};

// booted: as it was when the game started, for a change while it runs: what only comes then stays (rt::ChangeMods).
static ModSetup ReadMods(PSSettings* st, const ModSetup* booted) {
  ModSetup m;
  rt::ModChoice& mods = m.choice;
  rt::TexturePacks& packs = m.packs;
  auto on = [&](NSString* name) { return bool([st modOptionOn:name]); };
  auto picked = [&](NSString* name) { return PickedPart(st, name, ""); };
  PSMod built = PSModDirectorsCut;
  const BOOL any = PSOverhaulOn(&built);
  const BOOL reformed = any && built == PSModReformed, exposed = any && built == PSModExposed;
  if (exposed) {  // (all of its parts: what is off isn't in its table)
    mods.overhaul = rt::Overhaul::Exposed;
    mods.lighting = mods.handling = mods.camera = mods.police = mods.rivals = mods.sounds = true;
  } else if (any && !reformed) {
    mods.overhaul = rt::Overhaul::DirectorsCut;
    mods.lighting = on(@"directorsCutLighting"), mods.handling = on(@"directorsCutHandling");
    mods.camera = on(@"directorsCutCamera"), mods.police = on(@"directorsCutPolice");
    mods.rivals = on(@"directorsCutRivals"), mods.rivalSpeed = on(@"directorsCutRivalSpeed");
    mods.sounds = on(@"directorsCutSounds");
  } else if (reformed) {
    mods.overhaul = rt::Overhaul::Reformed;
    mods.lighting = on(@"reformedLighting"), mods.handling = on(@"reformedHandling");
    mods.camera = on(@"reformedCamera"), mods.police = on(@"reformedPolice");
    mods.rivals = booted ? booted->choice.rivals : on(@"reformedRivals");  // (its options go with what the game has)
    auto choice = [&](NSString* name, const char* group) { return PickedPart(st, name, group); };
    mods.handlingMode = choice(@"reformedHandlingMode", "handling."), mods.difficulty = choice(@"reformedDifficulty", "diff.");
    mods.look = choice(@"reformedLook", "look."), mods.view = choice(@"reformedView", "cam.");
    mods.closeFov = choice(@"reformedCloseFov", "close."), mods.farFov = choice(@"reformedFarFov", "far.");
    mods.nitrous = choice(@"reformedNitrous", "nos."), mods.route = choice(@"reformedRoute", "route.");
    mods.copDesign = choice(@"reformedCops", "cops.");
    // Its installer's extras: what is on by default there is left out by one of these, what is off is put in.
    auto extra = [&](bool wanted, const char* name) { if (wanted) mods.extras.push_back(std::string("x.") + name); };
    const std::string look = PickedPart(st, @"reformedLook", "");
    const bool beta = mods.lighting && (look == "xenia" || look == "x360");
    extra(on(@"reformedCollisions"), "collisions"), extra(on(@"reformedPlayerDamage"), "damage");
    extra(!on(@"reformedCrashDamage"), "plaindamage"), extra(!on(@"reformedPatrols"), "nopatrol");
    extra(on(@"reformedCopRewards"), "coprewards"), extra(mods.rivals && !on(@"reformedPinkSlips"), "nopink");
    extra(mods.rivals && on(@"reformedRivalDamage"), "aidamage"), extra(mods.rivals && on(@"reformedTransporter"), "transporter");
    extra(mods.camera && !on(@"reformedShake"), "noshake"), extra(mods.camera && !on(@"reformedGearCamera"), "nogearcam");
    extra(mods.lighting && !on(@"reformedPauseLook"), "nopause"), extra(!on(@"reformedWhine"), "nowhine");
    extra(beta && on(@"reformedPortCity"), "portcity"), extra(beta && on(@"reformedFinishSmoke"), "finishsmoke");
    mods.cars = on(@"reformedCars"), mods.engineSounds = on(@"reformedSounds");
  }
  auto file = [](BOOL wanted, NSString* name) -> std::string { return PSStd(wanted ? [PSSettings modFile:name] : nil); };
  auto mine = [&](const std::string& name) { return PSStd(PSBuiltModFile(built, PSNS(name))); };  // the overhaul's
  const BOOL hd = PSSettings.hdSupported;
  if (any) m.data = mine("mods.dat");
  if (reformed) {
    const BOOL textures = hd && on(@"reformedTextures");
    std::string hud = picked(@"reformedHud");
    m.betaHud = booted ? booted->betaHud : textures && hud == "beta" && !mine("hud_beta_screen.pak").empty();
    if (!booted) m.files = rt::ReformedFiles(mods, m.betaHud, mine);
    else if (hud == "beta" && !booted->betaHud) hud.clear();
    rt::AddReformedPacks(packs, textures, on(@"reformedLighting"), picked(@"reformedLook"), hud, picked(@"reformedCops"), mine);
    if (booted && booted->betaHud) packs.hud = booted->packs.hud;  // (its screen is another one)
    if (textures && on(@"reformedCity")) packs.city = PSStd(PSBuiltModFile(PSModTriCity, @"city.pak"));
    m.look = picked(@"reformedReshade"), m.lookTable = mine("looks.lut");
  } else if (exposed) {
    if (booted) {
      m.barriers = booted->barriers;
    } else {
      rt::ExposedParts parts;
      parts.cars = on(@"exposedCars"), parts.world = on(@"exposedWorld"), parts.barriers = PSStd([st modOption:@"exposedBarriers"]);
      const rt::ExposedFileList list = rt::ExposedFiles(mods, parts, mine);
      m.files = list.packs, m.without = list.without;
      if (list.world) m.barriers = parts.barriers;
    }
    m.visuals = on(@"exposedVisuals") && ![[st modOption:@"exposedTime"] isEqualToString:@"vanilla"];
    m.colourTables = mine("uce.lut");
    rt::AddExposedPacks(packs, hd && on(@"exposedTextures"), m.visuals, picked(@"exposedHud"), PSStd([st modOption:@"exposedPlate"]), m.barriers, mine);
    m.lights = on(@"exposedLights"), m.cycle = m.visuals && [[st modOption:@"exposedTime"] isEqualToString:@"cycle"];
    m.night = m.visuals && [[st modOption:@"exposedTime"] isEqualToString:@"night"];
    NSString* lamps = [st modOption:@"exposedLamps"];
    m.lampLight = [lamps isEqualToString:@"bright"] ? 4 : [lamps isEqualToString:@"brighter"] ? 2 : 1;
    // (the lamps are the World Map Patch's: that one is read as the game starts, and asked for as it is now)
    m.real.beams = m.lights && on(@"exposedBeams"), m.real.beamShadows = on(@"exposedBeamShadows");
    m.real.lamps = !m.barriers.empty() && on(@"exposedRealLamps"), m.real.lampShadows = on(@"exposedLampShadows");
  }
  NSString* buttons = [st modOption:@"hdUiButtons"];
  packs.buttons = file(hd && st.hdUi, [buttons isEqualToString:@"playstation"] ? @"buttons_ps.pak" : @"buttons_xbox.pak");
  packs.hdUi = file(hd && st.hdUi, @"hdui.pak");
  return m;
}

static gpu::AntiAliasing RendererAA(NSString* mode) {
  using AA = gpu::AntiAliasing;
  if ([mode isEqualToString:@"bilinear"]) return AA::kBilinear;
  if ([mode isEqualToString:@"fxaa"]) return AA::kFxaa;
  if ([mode isEqualToString:@"taa"]) return AA::kTaa;
  if ([mode isEqualToString:@"smaa"]) return AA::kSmaa;
  if ([mode isEqualToString:@"msaa2x"]) return AA::kGame;
  if ([mode isEqualToString:@"msaa4x"]) return AA::kMsaa4;
  return AA::kOff;
}

#pragma mark - Frame-time graph

// Frame time over the last 15 s, x by sample time; the scale grows to the
// largest sample (at least 16.7 ms). Gaps of more than 1 s break the line.
@interface PSGraph : UIView
@property(nonatomic, readonly) double maximum;
- (void)addSample:(double)ms atTime:(CFTimeInterval)time;
@end

@implementation PSGraph {
  std::deque<std::pair<CFTimeInterval, double>> _samples;
}
- (void)addSample:(double)ms atTime:(CFTimeInterval)time {
  while (!_samples.empty() && time - _samples.front().first > 15) _samples.pop_front();
  _samples.emplace_back(time, ms);
  _maximum = 16.7;
  for (auto& s : _samples) _maximum = std::max(_maximum, s.second);
  [self setNeedsDisplay];
}
- (void)drawRect:(CGRect)r {
  CGFloat w = self.bounds.size.width, h = self.bounds.size.height;
  UIBezierPath* grid = [UIBezierPath bezierPath];
  for (int i = 0; i < 3; i++) {
    CGFloat y = 1 + (h - 2) * i / 2;
    [grid moveToPoint:CGPointMake(0, y)];
    [grid addLineToPoint:CGPointMake(w, y)];
  }
  [[UIColor colorWithWhite:1 alpha:0.18] setStroke];
  [grid stroke];
  if (_samples.empty()) return;
  UIBezierPath* line = [UIBezierPath bezierPath];
  double end = _samples.back().first, last = 0;
  for (auto& [t, ms] : _samples) {
    if (ms <= 0) {
      last = 0;
      continue;
    }
    CGPoint p = CGPointMake(w * (1 - (end - t) / 15), h - 1 - (h - 2) * ms / _maximum);
    if (last > 0 && t - last <= 1) [line addLineToPoint:p];
    else [line moveToPoint:p];
    last = t;
  }
  line.lineWidth = 2;
  [PS_PRIMARY setStroke];
  [line stroke];
}
@end

#pragma mark - Overlay

// Everything drawn over the game sits on this flat #1e1e1e. (Glass and blur
// re-read and filter the moving picture behind them on every frame.) How much
// of the game shows through is each one's own: the FPS counter and performance
// overlay follow the Background Opacity setting, the gear (while its menu is
// closed) fades as a whole, the temperature warning's is see-through, the menu's
// and the other messages' opaque.
static UIColor* PSOverlayBackground(CGFloat opacity) {
  return [UIColor colorWithRed:0x1e / 255.0 green:0x1e / 255.0 blue:0x1e / 255.0 alpha:opacity];
}
static const CGFloat kHeatOpacity = 0.6;     // the temperature warning's background
// The frame rate in use and what limits it ("48", "30 (Serious Temp.)"), for the in-game menu (applyFrameRate).
static NSString* g_frameRateShown = @"30";
// Gyro steering's Max. Rotation and Deadzone (degrees), read at each reading; and its last steering,
// for the roll overlay.
static std::atomic<float> g_gyroMax{45}, g_gyroDeadzone{0.2f}, g_gyroShown{0};
static const CGFloat kGearDimmed = 0.4;      // the gear, 5 s after it came up

static NSString* ThermalName() {
  switch (NSProcessInfo.processInfo.thermalState) {
    case NSProcessInfoThermalStateNominal: return @"Nominal";
    case NSProcessInfoThermalStateFair: return @"Fair";
    case NSProcessInfoThermalStateSerious: return @"Serious";
    case NSProcessInfoThermalStateCritical: return @"Critical";
  }
  return @"Unavailable";
}

// [perf] log: what besides the game decides how warm the device gets, so runs
// can be compared: charging, battery level, screen brightness, Low Power Mode
// (which also holds the screen to 60 Hz) and the rate the screen runs at.
static std::string DeviceConditions(CADisplayLink* link) {
  UIDevice* dev = UIDevice.currentDevice;
  const char* power = "power unknown";
  switch (dev.batteryState) {
    case UIDeviceBatteryStateUnplugged: power = "on battery"; break;
    case UIDeviceBatteryStateCharging: power = "charging"; break;
    case UIDeviceBatteryStateFull: power = "plugged in, full"; break;
    case UIDeviceBatteryStateUnknown: break;
  }
  char b[200];
  int n = snprintf(b, sizeof b, "%s, battery %.0f%%, brightness %.0f%%, Low Power Mode %s, screen up to %ld Hz", power,
                   dev.batteryLevel * 100.0, UIScreen.mainScreen.brightness * 100.0,
                   NSProcessInfo.processInfo.lowPowerModeEnabled ? "on" : "off", (long)UIScreen.mainScreen.maximumFramesPerSecond);
  const double step = link.targetTimestamp - link.timestamp;
  if (step > 0) snprintf(b + n, sizeof b - n, ", display link at %.0f Hz", 1.0 / step);
  return b;
}

// The overlay's plain-word version of iOS's thermal state (iOS gives no
// temperature, only these four states) and its colour.
static NSString* ThermalLabel(UIColor** color) {
  switch (NSProcessInfo.processInfo.thermalState) {
    case NSProcessInfoThermalStateNominal:
      *color = [UIColor colorWithRed:0xC1 / 255.0 green:0xD7 / 255.0 blue:0x2E / 255.0 alpha:1];  // green (ProStreet's, not the accent)
      return @"Normal";
    case NSProcessInfoThermalStateFair:
      *color = [UIColor colorWithRed:1.0 green:0.84 blue:0.25 alpha:1];  // yellow
      return @"Warm";
    case NSProcessInfoThermalStateSerious:
      *color = [UIColor colorWithRed:1.0 green:0.55 blue:0.15 alpha:1];  // orange
      return @"Hot (Throttling)";
    case NSProcessInfoThermalStateCritical:
      *color = [UIColor colorWithRed:1.0 green:0.27 blue:0.23 alpha:1];  // red
      return @"Critical";
  }
  *color = nil;
  return @"—";
}

static double FootprintMiB() {
  task_vm_info_data_t vm{};
  mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &n) != KERN_SUCCESS || n < TASK_VM_INFO_REV1_COUNT)
    return -1;
  return vm.phys_footprint / 1048576.0;
}

static double ProcessCpuSeconds() {
  rusage u{};
  if (getrusage(RUSAGE_SELF, &u) != 0) return -1;
  return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}

// The performance overlay (DESIGN.md: Performance overlay; the design:
// overlay-example.png, drawn on a 1311x603 screenshot = 1.5x the phone's
// 874x402 points, so its sizes are design pixels x 2/3). Monospaced
// text. Minimal: temperature, FPS (with the session's min/max/avg) and frame
// time. Detailed adds the render size, upscaling, memory, GPU time
// and CPU use, and the frame-time graph. FPS and frame time are over the last
// second, as the frame count and the average spacing of the frames shown in
// it. Held (half a second, the system's long press), it can be dragged.
// Text: 11 design pixels (7.3 pt), the FPS 18 (12 pt); the heights are the design's.
static const CGFloat kOv = 2.0 / 3.0;  // design pixels to points

static UILabel* OverlayLabel(CGFloat designPx, UIFontWeight weight, UIColor* color, NSTextAlignment align) {
  UILabel* l = [UILabel new];
  l.font = [UIFont monospacedSystemFontOfSize:designPx * kOv weight:weight];
  l.textColor = color;
  l.textAlignment = align;
  return l;
}

static NSString* GiB(double bytes) {
  return [NSString stringWithFormat:@"%.2f", bytes / 1073741824.0];
}

@implementation PSPerfOverlay {
  __weak UIView* _host;
  UILabel* _counter;
  UIView* _panel;
  UILabel* _dragHint;
  NSArray<NSString*>* _keys;  // Visible stat rows in display order.
  NSMutableArray<UILabel*>* _names;
  NSMutableArray<UILabel*>* _values;
  UILabel* _fps;
  NSMutableArray<UILabel*>* _rangeNames;   // Min, Max, Avg
  NSMutableArray<UILabel*>* _rangeValues;
  UILabel* _ftName;
  UILabel* _ftValue;
  PSGraph* _graph;
  NSString* _resolution;
  NSString* _upscaled;  // nil: upscaling is off
  NSTimer* _timer;
  NSArray<NSLayoutConstraint*>* _counterPlace;
  BOOL _anchorRight, _dragged;
  CGPoint _want;  // dragged (or saved) origin; the shown frame is clamped on screen
  CGPoint _grab;  // while dragging: the finger's place in the panel
  std::deque<CFTimeInterval> _stamps;  // presentation times within the last second
  CFTimeInterval _lastSample;
  double _lastCpu;
  uint64_t _lastGpuUs, _lastGpuFrames;
  double _minFps, _maxFps;  // Session extrema; Avg uses only the current refresh interval.
}

- (instancetype)initInView:(UIView*)host {
  return [self initInView:host below:nil];
}

- (instancetype)initInView:(UIView*)host below:(UIView*)below {
  if (!(self = [super initWithFrame:CGRectZero])) return nil;
  _host = host;
  _lastCpu = -1;
  PSSettings* s = PSSettings.shared;
  NSString* mode = s.performanceOverlay;
  _anchorRight = [s.fpsCounterPosition isEqualToString:@"right"];
  _dragged = s.overlayMoved;  // a dragged position is kept between sessions
  UIView* add = nil;

  if (![mode isEqualToString:@"off"]) {
    BOOL graph = [s showsOverlayMetric:@"Frame Time Graph"];
    BOOL frameTime = [s showsOverlayMetric:@"Frame Time"];
    NSMutableArray* rows = [NSMutableArray array];
    for (NSString* metric in @[ @"Internal Resolution", @"MetalFX Upscaling", @"RAM Usage",
                                @"Temperature", @"GPU Time", @"CPU Usage" ]) {
      if ([s showsOverlayMetric:metric]) [rows addObject:metric];
      if ([metric isEqualToString:@"Temperature"] && frameTime && !graph) [rows addObject:@"Frame Time"];
    }
    _keys = rows;
    [self readSizes];
    _panel = [UIView new];
    _panel.layer.cornerRadius = 12 * kOv;
    _panel.clipsToBounds = YES;
    UIView* c = _panel;
    _names = [NSMutableArray array];
    _values = [NSMutableArray array];
    for (NSString* k in _keys) {
      UILabel* n = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentLeft);
      n.text = k;
      UILabel* v = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentRight);
      [c addSubview:n];
      [c addSubview:v];
      [_names addObject:n];
      [_values addObject:v];
    }
    if ([s showsOverlayMetric:@"FPS Counter"]) {
      _fps = OverlayLabel(18, UIFontWeightSemibold, PS_PRIMARY, NSTextAlignmentLeft);
      [c addSubview:_fps];
      _rangeNames = [NSMutableArray array];
      _rangeValues = [NSMutableArray array];
      for (NSString* t in @[ @"Min", @"Max", @"Avg" ]) {
        UILabel* n = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentLeft);
        n.text = t;
        UILabel* v = OverlayLabel(11, UIFontWeightRegular, PS_PRIMARY, NSTextAlignmentLeft);
        [c addSubview:n];
        [c addSubview:v];
        [_rangeNames addObject:n];
        [_rangeValues addObject:v];
      }
    }
    if (frameTime && graph) {
      _ftName = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentLeft);
      _ftName.text = @"Frame Time";
      _ftValue = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentRight);
      [c addSubview:_ftName];
      [c addSubview:_ftValue];
    }
    if (graph) {
      _graph = [PSGraph new];
      _graph.backgroundColor = UIColor.clearColor;
      [c addSubview:_graph];
    }
    _dragHint = OverlayLabel(11, UIFontWeightRegular, UIColor.whiteColor, NSTextAlignmentCenter);
    _dragHint.text = @"Hold to drag";
    [c addSubview:_dragHint];
    add = _panel;
    UILongPressGestureRecognizer* hold = [[UILongPressGestureRecognizer alloc] initWithTarget:self
                                                                                        action:@selector(drag:)];
    hold.minimumPressDuration = 0.5;  // (the system's long-press time, as in Photos; a tap or swipe doesn't move it)
    [_panel addGestureRecognizer:hold];
    if (_dragged) {  // the saved origin, clamped on screen by the first update
      _anchorRight = NO;
      _want = s.overlayOrigin;
    }
  } else if (s.showFpsCounter) {
    _counter = [UILabel new];
    _counter.font = [UIFont monospacedDigitSystemFontOfSize:12 weight:UIFontWeightSemibold];
    _counter.textColor = UIColor.whiteColor;
    _counter.textAlignment = NSTextAlignmentCenter;
    _counter.layer.cornerRadius = 6;
    _counter.clipsToBounds = YES;
    _counter.translatesAutoresizingMaskIntoConstraints = NO;
    add = _counter;
  }
  [self applyBackgroundOpacity];
  if (add) {
    if (below.superview == host) [host insertSubview:add belowSubview:below];
    else [host addSubview:add];
  }
  if (_counter) {
    UILayoutGuide* g = host.safeAreaLayoutGuide;
    _counterPlace = @[
      [_counter.topAnchor constraintEqualToAnchor:g.topAnchor constant:8],
      _anchorRight ? [_counter.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-8]
                   : [_counter.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:8],
    ];
    [NSLayoutConstraint activateConstraints:_counterPlace];
    [NSLayoutConstraint activateConstraints:@[
      [_counter.widthAnchor constraintEqualToConstant:64],
      [_counter.heightAnchor constraintEqualToConstant:22],
    ]];
  }
  [self update];
  _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(update) userInfo:nil repeats:YES];
  return self;
}

// The menu's gear. The counter at the left goes beside it, as far from it as the menu is, and level with its middle
// (the overlay's panel: update).
- (void)setClearOf:(UIView*)gear {
  _clearOf = gear;
  if (!_counter || _anchorRight || !gear || gear.superview != _counter.superview) return;
  [NSLayoutConstraint deactivateConstraints:_counterPlace];
  _counterPlace = @[
    [_counter.leadingAnchor constraintEqualToAnchor:gear.trailingAnchor constant:8],
    [_counter.centerYAnchor constraintEqualToAnchor:gear.centerYAnchor],
  ];
  [NSLayoutConstraint activateConstraints:_counterPlace];
}

// The drawn and the upscaled size (again when upscaling is changed in game).
- (void)readSizes {
  PSSettings* s = PSSettings.shared;
  _resolution = [PSSettings renderSize:s.drawnScale];
  _upscaled = s.upscales ? [PSSettings renderSize:s.renderScale] : nil;
}

// (the background only: the text stays opaque)
- (void)applyBackgroundOpacity {
  UIColor* background = PSOverlayBackground(PSSettings.shared.overlayOpacity / 100.0);
  _panel.backgroundColor = background;
  _counter.backgroundColor = background;
}

// Held, the overlay follows the finger; where it is let go is kept.
- (void)drag:(UILongPressGestureRecognizer*)g {
  CGPoint p = [g locationInView:_host];
  CGRect f = _panel.frame;
  if (g.state == UIGestureRecognizerStateBegan) {
    _grab = CGPointMake(p.x - f.origin.x, p.y - f.origin.y);
    _dragged = YES;
    _anchorRight = NO;  // from now on the dragged origin is the position
    [[[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight] impactOccurred];
    return;
  }
  f.origin.x = std::clamp(p.x - _grab.x, 0.0, std::max(0.0, _host.bounds.size.width - f.size.width));
  f.origin.y = std::clamp(p.y - _grab.y, 0.0, std::max(0.0, _host.bounds.size.height - f.size.height));
  _panel.frame = f;
  _want = f.origin;
  if (g.state == UIGestureRecognizerStateEnded || g.state == UIGestureRecognizerStateCancelled) {
    PSSettings* s = PSSettings.shared;
    s.overlayMoved = YES;
    s.overlayOrigin = f.origin;
    [s save];
  }
}

- (void)frameRendered:(CFTimeInterval)frameSeconds {
  CFTimeInterval now = CACurrentMediaTime();
  _stamps.push_back(now);
  while (!_stamps.empty() && now - _stamps.front() > 1.0) _stamps.pop_front();
}

- (void)update {
  CFTimeInterval now = CACurrentMediaTime();
  while (!_stamps.empty() && now - _stamps.front() > 1.0) _stamps.pop_front();
  double fps = (double)_stamps.size();
  double frameMs = _stamps.size() > 1 ? (_stamps.back() - _stamps.front()) * 1000.0 / (double)(_stamps.size() - 1) : 0;
  if (_counter) _counter.text = [NSString stringWithFormat:@"%.0f FPS", fps];
  if (!_panel) return;

  if (_fps && fps > 0 && _stamps.size() > 1) {  // only while the game presents frames
    _minFps = _maxFps > 0 ? std::min(_minFps, fps) : fps;
    _maxFps = std::max(_maxFps, fps);
  }
  // CPU: the process's share of all the cores (100% = every core busy), and
  // the GPU's busy time per frame, both since the last update.
  double elapsed = now - _lastSample;
  double cpu = [_keys containsObject:@"CPU Usage"] ? ProcessCpuSeconds() : -1;
  NSString* cpuText = @"—";
  if (_lastSample > 0 && _lastCpu >= 0 && cpu >= _lastCpu && elapsed > 0) {
    double cores = double(std::max<NSUInteger>(1, NSProcessInfo.processInfo.activeProcessorCount));
    cpuText = [NSString stringWithFormat:@"%.0f%%", std::min(100.0, 100 * (cpu - _lastCpu) / elapsed / cores)];
  }
  NSString* gpuText = @"—";
  double intervalFps = -1;
  if (_fps || [_keys containsObject:@"GPU Time"]) {
    gpu::MetalPresentStats st = gpu::GetMetalStats();
    if (_lastSample > 0 && elapsed > 0 && st.frames >= _lastGpuFrames)
      intervalFps = double(st.frames - _lastGpuFrames) / elapsed;
    if ([_keys containsObject:@"GPU Time"] && _lastSample > 0 && st.frames > _lastGpuFrames && st.gpuBusyUs >= _lastGpuUs)
      gpuText = [NSString stringWithFormat:@"%.2f ms", (st.gpuBusyUs - _lastGpuUs) / 1000.0 / double(st.frames - _lastGpuFrames)];
    _lastGpuUs = st.gpuBusyUs;
    _lastGpuFrames = st.frames;
  }
  _lastCpu = cpu;
  _lastSample = now;

  NSString* frameTimeText = frameMs > 0 ? [NSString stringWithFormat:@"%.2f ms", frameMs] : @"—";
  for (NSUInteger i = 0; i < _keys.count; i++) {
    NSString* k = _keys[i];
    UILabel* v = _values[i];
    v.textColor = UIColor.whiteColor;
    if ([k isEqualToString:@"Internal Resolution"]) {
      v.text = _resolution;
    } else if ([k isEqualToString:@"MetalFX Upscaling"]) {
      v.text = !_upscaled ? @"Disabled" : gpu::GetMetalStats().upscalingFailed ? @"Unavailable" : _upscaled;
    } else if ([k isEqualToString:@"RAM Usage"]) {
      // Used: the app's footprint (what iOS counts against it); available:
      // that plus what iOS still lets it take before it's stopped.
      double used = FootprintMiB() * 1048576.0;
      double limit = used + double(os_proc_available_memory());
      v.text = used >= 0 ? [NSString stringWithFormat:@"%@/%@ GB", GiB(used), GiB(limit)] : @"—";
    } else if ([k isEqualToString:@"Temperature"]) {
      UIColor* color = nil;
      v.text = ThermalLabel(&color);
      v.textColor = color ?: PS_PRIMARY;
    } else if ([k isEqualToString:@"GPU Time"]) {
      v.text = gpuText;
    } else if ([k isEqualToString:@"Frame Time"]) {
      v.text = frameTimeText;
    } else if ([k isEqualToString:@"CPU Usage"]) {
      v.text = cpuText;
    }
  }
  _fps.text = [NSString stringWithFormat:@"%.0f FPS", fps];
  if (_maxFps > 0) {
    _rangeValues[0].text = [NSString stringWithFormat:@"%.0f", _minFps];
    _rangeValues[1].text = [NSString stringWithFormat:@"%.0f", _maxFps];
  } else {
    for (UILabel* l in _rangeValues) l.text = @"—";
  }
  _rangeValues[2].text = intervalFps >= 0 ? [NSString stringWithFormat:@"%.1f", intervalFps] : @"\u2014";
  _ftValue.text = frameTimeText;
  if (_graph) [_graph addSample:frameMs atTime:now];

  // Layout, in design pixels x kOv: 330 wide, 15 padding; rows 16 high; the
  // FPS block 42 (Min/Max/Avg columns at 108, 138, 168); the graph 56.
  CGFloat pad = 15 * kOv, w = 330 * kOv, row = 16 * kOv, inner = w - 2 * pad;
  CGFloat y = pad;
  for (NSUInteger i = 0; i < _keys.count; i++) {
    _names[i].frame = CGRectMake(pad, y, inner, row);
    _values[i].frame = CGRectMake(pad, y, inner, row);
    y += row;
  }
  if (_fps) {
    _fps.frame = CGRectMake(pad, y, 90 * kOv, 42 * kOv);
    const CGFloat cols[3] = {108, 138, 168};
    for (int i = 0; i < 3; i++) {
      CGFloat cw = (i < 2 ? 30 : 60) * kOv;  // (Avg, the last, may be "119.5")
      _rangeNames[i].frame = CGRectMake(cols[i] * kOv, y + 1 * kOv, cw, row);
      _rangeValues[i].frame = CGRectMake(cols[i] * kOv, y + 20 * kOv, cw, row);
    }
    y += 42 * kOv;
  }
  if (_ftName) {
    _ftName.frame = CGRectMake(pad, y, inner, row);
    _ftValue.frame = CGRectMake(pad, y, inner, row);
    y += row;
  }
  if (_graph) {
    _graph.frame = CGRectMake(pad, y, inner, 56 * kOv);
    y += 56 * kOv;
  }
  y += pad;  // Match the inset below the hint.
  _dragHint.frame = CGRectMake(pad, y, inner, row);
  y += row;
  UIView* host = _host;
  CGRect f = _panel.frame;
  f.size = CGSizeMake(w, y + pad);
  if (!_dragged) {  // keep to the chosen corner until the player moves it
    UIEdgeInsets safe = host.safeAreaInsets;
    f.origin.y = safe.top + 8;
    f.origin.x = _anchorRight ? host.bounds.size.width - safe.right - 8 - f.size.width : safe.left + 8;
    UIView* gear = self.clearOf;
    if (!_anchorRight && gear) f.origin.x = std::max(f.origin.x, CGRectGetMaxX(gear.frame) + 8);
  } else {
    f.origin = _want;
    f.origin.x = std::clamp(f.origin.x, 0.0, std::max(0.0, host.bounds.size.width - f.size.width));
    f.origin.y = std::clamp(f.origin.y, 0.0, std::max(0.0, host.bounds.size.height - f.size.height));
  }
  _panel.frame = f;
}

- (void)stop {
  [_timer invalidate];
  _timer = nil;
  [_panel removeFromSuperview];
  [_counter removeFromSuperview];
}
@end

#pragma mark - Controllers

// Controller snapshot, refreshed on the main thread every display tick and
// read by the game's XInput calls.
static std::mutex g_padMu;
static rt::PadState g_pads[4];

// While Remap Controls is open over the game the game's controllers are there but nothing is pressed
// on them; after it, until everything is let go (the B that closed it isn't the game's).
enum class PadsTo { Game, App, GameOnceLetGo };
static PadsTo g_padsTo = PadsTo::Game;  // (g_padMu)

static rt::PadState PadProvider(uint32_t user) {
  std::lock_guard<std::mutex> l(g_padMu);
  if (g_padsTo == PadsTo::Game) return g_pads[user & 3];
  rt::PadState idle;
  idle.connected = g_pads[user & 3].connected;
  return idle;
}

static int16_t StickAxis(float v) {
  return (int16_t)std::clamp((int)lroundf(v * 32767.f), -32768, 32767);
}

// Controls settings, read when the session starts and when the in-game menu changes them.
static float g_leftDeadzone = 0, g_rightDeadzone = 0;  // fractions of full tilt (0: none added); input queue
static float g_rumbleScale = 1;                        // 0: rumble off; main queue

// A radial deadzone: tilt inside it reads as centred, and the rest of the
// range is stretched so full tilt still reads full.
static void Deadzone(float& x, float& y, float dz) {
  if (dz <= 0) return;
  float m = hypotf(x, y);
  if (m <= dz) {
    x = y = 0;
    return;
  }
  float k = std::min(1.f, (m - dz) / (1.f - dz)) / m;
  x *= k;
  y *= k;
}

// Returns true while any controller holds Select (Back/Options) and Start (Menu).
// `store`: what the game reads is updated too (only on the input queue, so an
// older reading never lands after a newer one).
static bool PollControllers(bool store = true) {
  rt::PadState next[4];
  int n = 0;
  bool quitCombo = false;
  for (GCController* c in GCController.controllers) {
    GCExtendedGamepad* g = c.extendedGamepad;
    if (!g || n >= 4) continue;
    rt::PadState& s = next[n++];
    s.connected = true;
    uint16_t b = 0;
    if (g.buttonA.pressed) b |= rt::kPadA;
    if (g.buttonB.pressed) b |= rt::kPadB;
    if (g.buttonX.pressed) b |= rt::kPadX;
    if (g.buttonY.pressed) b |= rt::kPadY;
    if (g.leftShoulder.pressed) b |= rt::kPadLShoulder;
    if (g.rightShoulder.pressed) b |= rt::kPadRShoulder;
    if (g.dpad.up.pressed) b |= rt::kPadUp;
    if (g.dpad.down.pressed) b |= rt::kPadDown;
    if (g.dpad.left.pressed) b |= rt::kPadLeft;
    if (g.dpad.right.pressed) b |= rt::kPadRight;
    if (g.buttonMenu.pressed) b |= rt::kPadStart;
    if (g.buttonOptions.pressed) b |= rt::kPadBack;
    if (g.buttonOptions.pressed && g.buttonMenu.pressed) quitCombo = true;
    if (g.leftThumbstickButton.pressed) b |= rt::kPadLThumb;
    if (g.rightThumbstickButton.pressed) b |= rt::kPadRThumb;
    s.buttons = b;
    s.leftTrigger = (uint8_t)lroundf(g.leftTrigger.value * 255.f);
    s.rightTrigger = (uint8_t)lroundf(g.rightTrigger.value * 255.f);
    float lx = g.leftThumbstick.xAxis.value, ly = g.leftThumbstick.yAxis.value;
    float rx = g.rightThumbstick.xAxis.value, ry = g.rightThumbstick.yAxis.value;
    Deadzone(lx, ly, g_leftDeadzone);
    Deadzone(rx, ry, g_rightDeadzone);
    s.lx = StickAxis(lx);
    s.ly = StickAxis(ly);
    s.rx = StickAxis(rx);
    s.ry = StickAxis(ry);
  }
  if (!store) return quitCombo;
  std::lock_guard<std::mutex> l(g_padMu);
  bool held = false;
  for (int i = 0; i < 4; i++) {
    g_pads[i] = next[i];
    held |= next[i].buttons || next[i].leftTrigger > 30 || next[i].rightTrigger > 30;  // (XInput's own threshold)
  }
  if (g_padsTo == PadsTo::GameOnceLetGo && !held) g_padsTo = PadsTo::Game;
  return quitCombo;
}

// Controller changes as they happen, on a queue of their own (not the main
// thread's): the game reads the newest state, not one from the last screen
// refresh (up to 8 ms old at 120 Hz, 17 at 60, more while UIKit was busy).
static dispatch_queue_t InputQueue() {
  static dispatch_queue_t q = dispatch_queue_create(
      "ps.input", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
  return q;
}
static void WatchController(GCController* c) {
  c.handlerQueue = InputQueue();
  c.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad*, GCControllerElement*) { PollControllers(); };
}
static void UnwatchController(GCController* c) {
  c.extendedGamepad.valueChangedHandler = nil;
  c.handlerQueue = dispatch_get_main_queue();
}
static void RefreshPads() {  // (connected, disconnected, started)
  dispatch_async(InputQueue(), ^{ PollControllers(); });
}
static void GivePads(PadsTo to) {
  {
    std::lock_guard<std::mutex> l(g_padMu);
    g_padsTo = to;
  }
  RefreshPads();
}

static void ApplyDeadzones() {
  PSSettings* st = PSSettings.shared;
  const float left = float([PSSettings deadzoneFraction:st.leftStickDeadzone]);
  const float right = float([PSSettings deadzoneFraction:st.rightStickDeadzone]);
  dispatch_async(InputQueue(), ^{
    g_leftDeadzone = left;
    g_rightDeadzone = right;
    PollControllers();
  });
}

#pragma mark - Game session

// ---- rumble: the game's two motor speeds as controller haptics ----
// The 360 pad has a heavy low-frequency motor (left) and a light
// high-frequency one (right). Each plays on its grip, as one continuous haptic
// whose intensity follows the motor speed; a controller without grip haptics
// plays the stronger of the two on the whole controller.
@interface PSRumbleMotor : NSObject
- (instancetype)initWithController:(GCController*)c locality:(GCHapticsLocality)loc;
- (instancetype)initForPhone;  // the phone's own haptics (Phone Vibration)
- (void)setLevel:(float)level;  // 0..1
- (void)stop;
@end

// One motor: an engine on one part of the controller, started when made, and
// a player of one endless continuous haptic whose intensity is the motor's
// speed (the way that worked with this controller in the earlier port).
@implementation PSRumbleMotor {
  CHHapticEngine* _engine;
  id<CHHapticPatternPlayer> _player;
  BOOL _active;
  BOOL _phone;
  BOOL _stopped;  // the engine: by the system (the app was away, the controller slept)
  int _errors;
}
static void LogRumbleError(const char* what, NSError* err) {
  PS_LOG("input", "rumble: %s failed: %s", what, err ? err.localizedDescription.UTF8String : "no reason given");
}
- (instancetype)initWithController:(GCController*)c locality:(GCHapticsLocality)loc {
  if (!(self = [super init])) return nil;
  _engine = [c.haptics createEngineWithLocality:loc];
  if (!_engine) {
    PS_LOG("input", "rumble: no haptics engine for %s", loc.UTF8String);
    return nil;
  }
  return [self startEngine] ? self : nil;
}
- (instancetype)initForPhone {
  if (!(self = [super init])) return nil;
  _phone = YES;
  NSError* err = nil;
  _engine = [[CHHapticEngine alloc] initAndReturnError:&err];
  if (!_engine) {
    LogRumbleError("making the phone's haptics engine", err);
    return nil;
  }
  _engine.playsHapticsOnly = YES;  // (the game's sound has its own session)
  return [self startEngine] ? self : nil;
}
- (BOOL)startEngine {
  NSError* err = nil;
  if (![_engine startAndReturnError:&err]) {
    LogRumbleError("starting the haptics engine", err);
    return NO;
  }
  __weak PSRumbleMotor* weak = self;
  _engine.stoppedHandler = ^(CHHapticEngineStoppedReason reason) {
    PS_LOG("input", "rumble: haptics engine stopped (reason %ld)", (long)reason);
    dispatch_async(dispatch_get_main_queue(), ^{ [weak lost]; });  // (these come on a thread of the engine's)
  };
  _engine.resetHandler = ^{
    dispatch_async(dispatch_get_main_queue(), ^{ [weak lost]; });
  };
  return YES;
}
// The engine and its player are gone: made again at the next rumble.
- (void)lost {
  _player = nil;
  _active = NO;
  _stopped = YES;
  _errors = 0;
}
- (void)setLevel:(float)level {
  if (!_engine || _errors > 8) return;
  NSError* err = nil;
  if (level <= 0.f) {
    if (_player && _active) [_player stopAtTime:0 error:nil];
    _active = NO;
    return;
  }
  if (_stopped) {
    if (![_engine startAndReturnError:&err]) {
      _errors++;
      LogRumbleError("starting the haptics engine again", err);
      return;
    }
    _stopped = NO;
  }
  if (!_player) {
    CHHapticEventParameter* p = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                                              value:1.f];
    CHHapticEvent* ev = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
                                                      parameters:@[ p ]
                                                    relativeTime:0
                                                        duration:_phone ? 20 : GCHapticDurationInfinite];
    CHHapticPattern* pat = [[CHHapticPattern alloc] initWithEvents:@[ ev ] parameters:@[] error:&err];
    if (!pat) {
      _errors++;
      LogRumbleError("making the haptic pattern", err);
      return;
    }
    if (_phone) {  // (the phone plays an event for 30 s at most: this one starts again by itself)
      id<CHHapticAdvancedPatternPlayer> loop = [_engine createAdvancedPlayerWithPattern:pat error:&err];
      loop.loopEnabled = YES;
      _player = loop;
    } else {
      _player = [_engine createPlayerWithPattern:pat error:&err];
    }
    if (!_player) {
      _errors++;
      LogRumbleError("making the haptic player", err);
      _stopped = YES;  // (start it again next time)
      return;
    }
    _active = NO;
  }
  CHHapticDynamicParameter* d = [[CHHapticDynamicParameter alloc]
      initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl value:level relativeTime:0];
  if (![_player sendParameters:@[ d ] atTime:0 error:&err]) {
    _errors++;
    LogRumbleError("setting the intensity", err);
  }
  if (!_active) {
    if ([_player startAtTime:0 error:&err]) {
      _active = YES;
      _errors = 0;
    } else {
      _errors++;
      LogRumbleError("starting the player", err);
    }
  }
}
- (void)stop {
  if (_player && _active) [_player stopAtTime:0 error:nil];
  _active = NO;
  _player = nil;
  [_engine stopWithCompletionHandler:nil];
  _engine = nil;
}
@end

// Motors per controller, created on first use; touched on the main queue only.
static NSMapTable<GCController*, NSArray<PSRumbleMotor*>*>* g_rumbleMotors;
static std::mutex g_rumbleMu;
// A controller whose haptics didn't start: when to try again, and how often it was tried.
static NSMapTable<GCController*, NSArray<NSNumber*>*>* g_rumbleRetry;
static PSRumbleMotor* g_phoneMotor;  // Phone Vibration (nil: not used yet)
static bool g_phoneRumble = false;   // the setting, on a phone that has haptics
static int g_phoneTries = 0;
static uint32_t g_rumbleWant[4];  // (left << 16) | right, as the game last sent
static bool g_rumbleQueued = false;

static GCController* PadController(uint32_t user) {  // as PollControllers numbers them
  uint32_t n = 0;
  for (GCController* c in GCController.controllers) {
    if (!c.extendedGamepad) continue;
    if (n++ == user) return c;
  }
  return nil;
}

// Phone Vibration, at the start and from the in-game menu.
static void ApplyTouchSettings() {
  PSSettings* st = PSSettings.shared;
  g_phoneRumble = st.phoneVibration && CHHapticEngine.capabilitiesForHardware.supportsHaptics;
  if (!g_phoneRumble) {
    [g_phoneMotor stop];
    g_phoneMotor = nil;
  }
}

static void ApplyRumble() {
  uint32_t want[4];
  {
    std::lock_guard<std::mutex> l(g_rumbleMu);
    memcpy(want, g_rumbleWant, sizeof want);
    g_rumbleQueued = false;
  }
  if (!g_rumbleMotors) g_rumbleMotors = [NSMapTable weakToStrongObjectsMapTable];
  if (!g_rumbleRetry) g_rumbleRetry = [NSMapTable weakToStrongObjectsMapTable];
  if (g_phoneRumble) {  // player 1 by touch: the phone, with the stronger of the two motors
    const float speed = float(std::max(want[0] >> 16, want[0] & 0xFFFF)) / 65535.f;
    const float level = !rt::PlayedByTouch() ? 0.f : std::sqrt(std::min(1.f, speed));
    if (level > 0 && !g_phoneMotor && g_phoneTries < 5) {
      g_phoneTries++;
      g_phoneMotor = [[PSRumbleMotor alloc] initForPhone];
      PS_INFO("input", "rumble: the phone's haptics %s", g_phoneMotor ? "in use" : "failed to start");
    }
    [g_phoneMotor setLevel:level];
  }
  for (uint32_t u = 0; u < 4; u++) {
    GCController* c = PadController(u);
    if (!c || !c.haptics) continue;
    NSArray<PSRumbleMotor*>* motors = [g_rumbleMotors objectForKey:c];
    if (!motors) {
      NSArray<NSNumber*>* retry = [g_rumbleRetry objectForKey:c];
      const int tries = retry[1].intValue;
      if (retry && (tries >= 5 || CACurrentMediaTime() < retry[0].doubleValue)) continue;
      NSSet<GCHapticsLocality>* where = c.haptics.supportedLocalities;
      PSRumbleMotor *l = nil, *r = nil;
      if ([where containsObject:GCHapticsLocalityLeftHandle] && [where containsObject:GCHapticsLocalityRightHandle]) {
        l = [[PSRumbleMotor alloc] initWithController:c locality:GCHapticsLocalityLeftHandle];
        r = [[PSRumbleMotor alloc] initWithController:c locality:GCHapticsLocalityRightHandle];
      }
      if (l && r) {
        motors = @[ l, r ];
      } else {
        [l stop];
        [r stop];
        PSRumbleMotor* all = [[PSRumbleMotor alloc] initWithController:c locality:GCHapticsLocalityDefault];
        motors = all ? @[ all ] : @[];
      }
      PS_INFO("input", "rumble: %s, %s", c.vendorName.UTF8String ?: "controller",
              motors.count == 2 ? "left and right grips" : motors.count ? "whole controller" : "haptics failed to start");
      if (!motors.count) {
        [g_rumbleRetry setObject:@[ @(CACurrentMediaTime() + 3), @(tries + 1) ] forKey:c];
        continue;
      }
      [g_rumbleMotors setObject:motors forKey:c];
      [g_rumbleRetry removeObjectForKey:c];
    }
    // The game asks for motor speeds (0..65535; Undercover uses about 5-30%),
    // which a 360 pad turns into motor drive directly. Core Haptics intensity
    // is perceptual instead: the controller's amplitude grows about with its
    // square, so a speed passed through as intensity felt far weaker than on
    // the console. The square root gives the motors the speed the game asked
    // for: Rumble strength 1 is the game's own rumble, and the setting
    // multiplies the speed (0 when Rumble is off).
    float left = std::sqrt(std::min(1.f, float(want[u] >> 16) / 65535.f * g_rumbleScale));
    float right = std::sqrt(std::min(1.f, float(want[u] & 0xFFFF) / 65535.f * g_rumbleScale));
    if (motors.count == 2) {
      [motors[0] setLevel:left];
      [motors[1] setLevel:right];
    } else if (motors.count == 1) {
      [motors[0] setLevel:std::max(left, right)];
    }
  }
}

// Whose values its cars drive with: only from the next Play.
static std::string ProStreetProfile(PSSettings* st) {
  NSString* p = [st modOption:@"proStreetProfile"];
  if ([p isEqualToString:@"noob"]) return [st modOptionOn:@"noobFastShift"] ? "noob-fast" : "noob";
  return [p isEqualToString:@"sharp"] ? "sharp" : "";
}
static BOOL g_noobsHandling;  // (since this Play)

// What of the ProStreet handling changes at once.
static void ApplyProStreetOptions(PSSettings* st) {
  const BOOL on = st.usesProStreet;
  rt::SetProStreetCameras(on && [st modOptionOn:@"proStreetViews"], on && [st modOptionOn:@"proStreetShift"], [st modOptionOn:@"proStreetHood"]);
  rt::SetProStreetSteeringFix(on && [st modOptionOn:@"proStreetSteering"]);
  rt::SetProStreetAids([st modOptionOn:@"proStreetAbs"], [st modOptionOn:@"proStreetStability"], [st modOptionOn:@"proStreetTraction"]);
  const BOOL noob = on && g_noobsHandling;
  NSString* ai = [st modOption:@"noobAi"];
  rt::SetProStreetNoob(!noob ? 0 : [ai isEqualToString:@"extreme"] ? 2 : [ai isEqualToString:@"hard"] ? 1 : 0,
                       noob && [[st modOption:@"noobGrip"] isEqualToString:@"game"], noob && [[st modOption:@"noobDamage"] isEqualToString:@"hardcore"]);
}

// Rumble and its strength, for what the motors do now too. Main queue.
static void ApplyRumbleSettings() {
  PSSettings* st = PSSettings.shared;
  g_rumbleScale = st.rumble ? float(st.rumbleStrength) : 0.f;
  ApplyRumble();
}

// Called on the game's thread: keep the latest speeds, apply them on the main queue.
static void RumbleSink(uint32_t user, uint16_t left, uint16_t right) {
  std::lock_guard<std::mutex> l(g_rumbleMu);
  g_rumbleWant[user & 3] = (uint32_t(left) << 16) | right;
  if (g_rumbleQueued) return;
  g_rumbleQueued = true;
  dispatch_async(dispatch_get_main_queue(), ^{ ApplyRumble(); });
}

static void StopRumble() {  // main queue
  {
    std::lock_guard<std::mutex> l(g_rumbleMu);
    memset(g_rumbleWant, 0, sizeof g_rumbleWant);
  }
  for (GCController* c in g_rumbleMotors.keyEnumerator)
    for (PSRumbleMotor* m in [g_rumbleMotors objectForKey:c]) [m stop];
  [g_rumbleMotors removeAllObjects];
  [g_phoneMotor stop];
  g_phoneMotor = nil;
  g_phoneTries = 0;
  [g_rumbleRetry removeAllObjects];
}

// Xbox and PlayStation controllers come the same way on iOS (GameController for the buttons, Core
// Haptics for the motors): what kind it is, and which parts of it can rumble.
static void LogController(const char* what, GCController* c) {
  NSArray* where = [c.haptics.supportedLocalities.allObjects sortedArrayUsingSelector:@selector(compare:)];
  GCExtendedGamepad* g = c.extendedGamepad;
  PS_INFO("input", "%s: %s (%s), haptics: %s, icons of A, options, menu: %s, %s, %s", what,
          c.vendorName.UTF8String ?: "unnamed", c.productCategory.UTF8String ?: "unknown kind",
          c.haptics ? [where componentsJoinedByString:@", "].UTF8String : "none",
          g.buttonA.unmappedSfSymbolsName.UTF8String ?: "none", g.buttonOptions.unmappedSfSymbolsName.UTF8String ?: "none",
          g.buttonMenu.unmappedSfSymbolsName.UTF8String ?: "none");
}

// Full-screen view whose layer the Metal renderer presents into.
@interface PSMetalView : UIView
@end
@implementation PSMetalView
+ (Class)layerClass {
  return CAMetalLayer.class;
}
// The drawable is as tall as the game's frame (720 rows times the render
// scale), not the screen's ~1206: the present pass upscaled the frame to the
// screen's pixels every frame (~1.1 ms of GPU, ~12.6 MB written at native
// size), and the screen scales the layer once instead. Same bilinear upscale,
// done once either way; never above the screen's own size. (With MetalFX
// Upscaling the render scale is the upscaled frame's size.)
- (void)layoutSubviews {
  [super layoutSubviews];
  CAMetalLayer* l = (CAMetalLayer*)self.layer;
  CGFloat s = self.window.screen.nativeScale ?: UIScreen.mainScreen.nativeScale;
  l.contentsScale = s;
  CGFloat w = self.bounds.size.width * s, h = self.bounds.size.height * s;
  CGFloat frameRows = std::ceil(720.0 * double(PSSettings.shared.renderScale) / 100.0);
  CGFloat k = (w > 0 && h > 0) ? std::min<CGFloat>(1.0, frameRows / std::min(w, h)) : 1.0;
  CGSize size = CGSizeMake(std::round(w * k), std::round(h * k));
  if (!CGSizeEqualToSize(size, l.drawableSize)) {
    l.drawableSize = size;
    PS_LOG("game", "drawable %.0fx%.0f (screen %.0fx%.0f)", size.width, size.height, w, h);
  }
}
@end

#pragma mark - In-game menu

// The in-game menu (DESIGN.md: In-game overlay menu): a round gear button at
// the top middle while the game runs; it opens a panel with the settings that
// can change while playing. A choice is saved and takes effect from the next
// frame (`apply` gets which one).

// A message over the game (hold-to-quit, the heat warning, the
// load screen): the overlay background at `opacity`, rounded, with `content`
// inside the margins.
// The in-game menu's Reflections and Shadows: as the launcher's Display tab has them.
struct SizeChoice {
  NSInteger value;
  NSString* name;
};
static const SizeChoice kReflectionSizes[] = {
    {300, @"Ultra"}, {200, @"High"}, {100, @"Normal (Game)"}, {75, @"Low"}, {50, @"Very Low"}};
static const SizeChoice kShadowSizes[] = {
    {200, @"Ultra"}, {150, @"High"}, {100, @"Normal (Game)"}, {75, @"Low"}, {50, @"Very Low"}, {0, @"Off"}};
template <size_t N>
static NSString* Named(const SizeChoice (&all)[N], NSInteger value) {
  for (const SizeChoice& c : all)
    if (c.value == value) return c.name;
  return @"Normal (Game)";
}

// A controller that can play is connected.
static BOOL PadConnected() {
  for (GCController* c in GCController.controllers)
    if (c.extendedGamepad) return YES;
  return NO;
}

static const CFTimeInterval kStartFade = 0.5, kStartMessage = 3;  // the start message: each fade, and between them

// "Hold [View] + [Menu] to quit the game", with the connected controller's icons (Xbox's without one).
static NSAttributedString* HoldToQuitText() {
  UIFont* font = [UIFont systemFontOfSize:17];
  NSDictionary* attrs = @{NSFontAttributeName : font, NSForegroundColorAttributeName : UIColor.whiteColor};
  NSMutableAttributedString* text = [[NSMutableAttributedString alloc] initWithString:@"Hold " attributes:attrs];
  auto icon = ^(NSString* control, NSString* fallback) {
    UIImage* img = PSPadGlyph(control, font.pointSize * 1.15);
    if (!img) {
      [text appendAttributedString:[[NSAttributedString alloc] initWithString:fallback attributes:attrs]];
      return;
    }
    NSTextAttachment* a = [NSTextAttachment new];
    a.image = img;
    a.bounds = CGRectMake(0, (font.capHeight - img.size.height) / 2, img.size.width, img.size.height);  // centred on the capitals
    [text appendAttributedString:[NSAttributedString attributedStringWithAttachment:a]];
  };
  icon(@"view", PSPadPlayStationTitle(@"view") ?: @"View");
  [text appendAttributedString:[[NSAttributedString alloc] initWithString:@" + " attributes:attrs]];
  icon(@"menu", PSPadPlayStationTitle(@"menu") ?: @"Menu");
  [text appendAttributedString:[[NSAttributedString alloc] initWithString:@" to quit the game" attributes:attrs]];
  return text;
}

static UIView* PSMessageBox(UIView* content, UIEdgeInsets m, CGFloat opacity) {
  UIView* box = [UIView new];
  box.backgroundColor = PSOverlayBackground(opacity);
  box.layer.cornerRadius = 14;
  box.clipsToBounds = YES;
  box.translatesAutoresizingMaskIntoConstraints = NO;
  content.translatesAutoresizingMaskIntoConstraints = NO;
  [box addSubview:content];
  [NSLayoutConstraint activateConstraints:@[
    [content.topAnchor constraintEqualToAnchor:box.topAnchor constant:m.top],
    [content.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-m.bottom],
    [content.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:m.left],
    [content.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-m.right],
  ]];
  return box;
}

UIView* PSHoldNotice(NSString* text, UIColor* color, UIProgressView* bar) {
  UILabel* label = [UILabel new];
  label.text = text;
  label.textColor = UIColor.whiteColor;
  label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
  label.textAlignment = NSTextAlignmentCenter;
  bar.progressTintColor = color;
  bar.trackTintColor = [UIColor colorWithWhite:1 alpha:0.2];
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ label, bar ]];
  content.axis = UILayoutConstraintAxisVertical;
  content.spacing = 8;
  UIView* box = PSMessageBox(content, UIEdgeInsetsMake(10, 16, 12, 16), 1);
  box.userInteractionEnabled = NO;
  [box.widthAnchor constraintGreaterThanOrEqualToConstant:240].active = YES;
  return box;
}

// Menu rows are UIControls: let a vertical drag starting on a row scroll
// instead of activating it. Leave tracking of the opacity slider to UIKit.
@interface PSMenuScrollView : UIScrollView
@end

@implementation PSMenuScrollView
- (BOOL)touchesShouldCancelInContentView:(UIView*)view {
  for (UIView* child = view; child && child != self; child = child.superview)
    if ([child isKindOfClass:UISlider.class]) return NO;
  return YES;
}
@end

@interface PSGameMenu : NSObject
- (instancetype)initInView:(UIView*)host apply:(void (^)(NSString* what))apply;
- (void)refreshIfOpen;
@property(nonatomic) BOOL available;  // the game runs: the gear shows
@property(nonatomic, readonly) UIView* gear;
// The gear's place and size, at the screen's left edge: the top of the touch driving controls' column, whether or not
// those show.
- (void)placeGear:(CGPoint)center size:(CGFloat)size;
@property(nonatomic) BOOL dimmed;  // the gear at kGearDimmed while the menu is closed (5 s after it came up)
@end

static const CGFloat kGearSize = 40;  // (44, the usual touch target, less 10%)

// The gear takes touches around it too once it is made small ("Edit Positions"): at least as large as it is at 100%.
@interface PSGearButton : UIButton
@end
@implementation PSGearButton
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent*)event {
  const CGFloat more = std::max<CGFloat>(0, (kGearSize - self.bounds.size.width) / 2);
  return CGRectContainsPoint(CGRectInset(self.bounds, -more, -more), p);
}
@end

// The Performance Overlay page's choices. The FPS counter is the Display
// tab's setting, which shows only while the overlay itself is off.
static NSArray<NSString*>* PSOverlayChoices(void) {
  return @[ @"Off", @"FPS Counter", @"Minimal", @"Detailed", @"Custom" ];
}
static NSUInteger PSOverlayChoice(PSSettings* s) {
  NSUInteger i = [@[ @"minimal", @"detailed", @"custom" ] indexOfObject:s.performanceOverlay];
  return i != NSNotFound ? i + 2 : s.showFpsCounter ? 1 : 0;
}

// A slider in the in-game menu: "<title> <value>" over it. `set` while it moves; saved when let go.
static UIStackView* MenuSlider(NSString* name, NSString* format, double min, double max, double step, double value,
                               void (^set)(double)) {
  NSString* (^title)(double) = ^(double v) {
    return [NSString stringWithFormat:@"%@ %@", name, [NSString stringWithFormat:format, v]];
  };
  UILabel* label = PSBody(title(value));
  [label setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisVertical];
  UISlider* slider = [UISlider new];
  [slider.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
  __weak UISlider* weakSlider = slider;
  slider.accessibilityLabel = name;
  slider.minimumValue = float(min);
  slider.maximumValue = float(max);
  slider.value = float(value);
  slider.minimumTrackTintColor = PS_PRIMARY;
  slider.thumbTintColor = UIColor.whiteColor;
  __block double now = value;
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
    UISlider* sender = weakSlider;
    const double v = std::clamp(std::round(double(sender.value) / step) * step, min, max);
    if (!sender.tracking) sender.value = float(v);
    if (std::fabs(now - v) < step / 10) return;
    now = v;
    label.text = title(v);
    set(v);
    if (!sender.tracking) [PSSettings.shared save];  // (Accessibility adjustments have no touch-up)
  }] forControlEvents:UIControlEventValueChanged];
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
    weakSlider.value = float(now);
    [PSSettings.shared save];
  }] forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  UIStackView* control = [[UIStackView alloc] initWithArrangedSubviews:@[ label, slider ]];
  control.axis = UILayoutConstraintAxisVertical;
  control.spacing = 10;
  control.layoutMarginsRelativeArrangement = YES;
  control.layoutMargins = UIEdgeInsetsMake(4, 14, 4, 14);
  return control;
}

// Of Noob's Handling, what changes while the game runs: title, setting, names (as in the launcher).
static NSArray<NSArray*>* NoobChoices() {
  return @[ @[ @"AI Difficulty", @"noobAi", @[ @"Normal", @"Hard", @"Extreme" ] ], @[ @"Surface Grip", @"noobGrip", @[ @"1.1", @"1.0 (Game)" ] ],
            @[ @"Damage", @"noobDamage", @[ @"Normal", @"Hardcore" ] ] ];
}

@implementation PSGameMenu {
  __weak UIView* _host;
  void (^_apply)(NSString*);
  UIButton* _gearBox;
  UIView* _dismiss;              // catches taps outside the panel while it is open
  UIView* _panel;
  CGPoint _modOffset;            // the overhaul's page, scrolled, before one of its choices was opened
  UIScrollView* _scroll;         // the options (scrolls when the panel is at its height limit)
  UIStackView* _rows;
  UIColor* _titleColor;          // row: title colour (nil: white)
  NSArray<NSLayoutConstraint*>* _gearPlace;  // centre x, centre y, width, height
  CGPoint _gearAt;
  CGFloat _gearAtSize;           // (0: not placed yet)
  NSString* _page;               // nil: the main list; "aa", "aniso", "fps", "buffer", "upscaling", "overlay", "cheats", "costToState", "reputation"
}

- (instancetype)initInView:(UIView*)host apply:(void (^)(NSString*))apply {
  if (!(self = [super init])) return nil;
  _host = host;
  _apply = apply;
  UIImage* gear = PSSymbol(@"gearshape.fill", 18, UIImageSymbolWeightRegular);
  UIButton* b = [PSGearButton buttonWithType:UIButtonTypeSystem];
  [b setImage:gear forState:UIControlStateNormal];
  b.tintColor = UIColor.whiteColor;
  b.backgroundColor = PSOverlayBackground(1);
  b.layer.cornerRadius = kGearSize / 2;
  b.clipsToBounds = YES;
  _gearBox = b;
  __weak PSGameMenu* weak = self;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) { [weak toggle]; }] forControlEvents:UIControlEventTouchUpInside];
  _gearBox.translatesAutoresizingMaskIntoConstraints = NO;
  _gearBox.hidden = YES;
  [host addSubview:_gearBox];
  _gearPlace = @[
    [_gearBox.centerXAnchor constraintEqualToAnchor:host.safeAreaLayoutGuide.leadingAnchor constant:12 + kGearSize / 2],
    [_gearBox.centerYAnchor constraintEqualToAnchor:host.topAnchor constant:10 + kGearSize / 2],
    [_gearBox.widthAnchor constraintEqualToConstant:kGearSize],
    [_gearBox.heightAnchor constraintEqualToConstant:kGearSize],
  ];
  [NSLayoutConstraint activateConstraints:_gearPlace];
  return self;
}

- (UIView*)gear {
  return _gearBox;
}

- (void)setAvailable:(BOOL)available {
  _available = available;
  _gearBox.hidden = !available;
  if (!available) [self close];
}

- (void)placeGear:(CGPoint)center size:(CGFloat)size {
  if (size <= 0 || (size == _gearAtSize && CGPointEqualToPoint(center, _gearAt))) return;
  if (_panel) return;  // (once the menu is closed: it is placed beside the gear)
  UIView* host = _host;
  if (!host) return;
  _gearAt = center;
  _gearAtSize = size;
  [NSLayoutConstraint deactivateConstraints:_gearPlace];
  _gearPlace = @[
    [_gearBox.centerXAnchor constraintEqualToAnchor:host.leadingAnchor constant:center.x],
    [_gearBox.centerYAnchor constraintEqualToAnchor:host.topAnchor constant:center.y],
    [_gearBox.widthAnchor constraintEqualToConstant:size],
    [_gearBox.heightAnchor constraintEqualToConstant:size],
  ];
  [NSLayoutConstraint activateConstraints:_gearPlace];
  _gearBox.layer.cornerRadius = size / 2;
  [_gearBox setImage:PSSymbol(@"gearshape.fill", 18 * size / kGearSize, UIImageSymbolWeightRegular) forState:UIControlStateNormal];
}

- (void)setDimmed:(BOOL)dimmed {
  _dimmed = dimmed;
  [self updateGear];
}

- (void)updateGear {
  CGFloat a = _dimmed && !_panel ? kGearDimmed : 1;
  UIView* gear = _gearBox;
  [UIView animateWithDuration:0.3 animations:^{ gear.alpha = a; }];
}

- (void)toggle {
  if (_panel) [self close];
  else [self open];
}

- (void)open {
  UIView* host = _host;
  if (!host || _panel) return;
  _page = nil;
  _dismiss = [[UIView alloc] initWithFrame:host.bounds];
  _dismiss.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  __weak PSGameMenu* weak = self;
  UITapGestureRecognizer* tap = [[UITapGestureRecognizer alloc] init];
  [tap addTarget:self action:@selector(close)];
  [_dismiss addGestureRecognizer:tap];
  [host insertSubview:_dismiss belowSubview:_gearBox];
  _panel = [UIView new];
  _panel.backgroundColor = PSOverlayBackground(1);
  _panel.layer.cornerRadius = 20;
  _panel.clipsToBounds = YES;
  _panel.translatesAutoresizingMaskIntoConstraints = NO;
  // Fixed viewport on every page; only the content stack grows with the rows.
  _scroll = [PSMenuScrollView new];
  _scroll.translatesAutoresizingMaskIntoConstraints = NO;
  _scroll.delaysContentTouches = NO;
  _scroll.directionalLockEnabled = YES;
  _scroll.showsHorizontalScrollIndicator = NO;
  _scroll.indicatorStyle = UIScrollViewIndicatorStyleWhite;
  _rows = [UIStackView new];
  _rows.axis = UILayoutConstraintAxisVertical;
  _rows.translatesAutoresizingMaskIntoConstraints = NO;
  [_scroll addSubview:_rows];
  [_panel addSubview:_scroll];
  [host addSubview:_panel];
  UIView* c = _panel;
  NSLayoutConstraint* narrow = [_panel.widthAnchor constraintEqualToConstant:0];  // (as narrow as it can be)
  narrow.priority = UILayoutPriorityDefaultLow - 50;
  [NSLayoutConstraint activateConstraints:@[
    // Beside the gear, its top level with the gear's (so it also leaves the touch controls under the gear alone).
    [_panel.leadingAnchor constraintEqualToAnchor:_gearBox.trailingAnchor constant:8],
    [_panel.topAnchor constraintEqualToAnchor:_gearBox.topAnchor],
    // As wide as its rows need, within these: a long title makes it wider, up to the screen's edges.
    [_panel.widthAnchor constraintGreaterThanOrEqualToConstant:320],
    [_panel.trailingAnchor constraintLessThanOrEqualToAnchor:host.safeAreaLayoutGuide.trailingAnchor constant:-12],
    narrow,
    [_panel.heightAnchor constraintEqualToAnchor:host.heightAnchor multiplier:0.5],
    [_scroll.topAnchor constraintEqualToAnchor:c.topAnchor constant:8],
    [_scroll.leadingAnchor constraintEqualToAnchor:c.leadingAnchor],
    [_scroll.trailingAnchor constraintEqualToAnchor:c.trailingAnchor],
    [_rows.topAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.topAnchor],
    [_rows.bottomAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.bottomAnchor],
    [_rows.leadingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.leadingAnchor],
    [_rows.trailingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.trailingAnchor],
    [_rows.widthAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.widthAnchor],
    [_scroll.bottomAnchor constraintEqualToAnchor:c.bottomAnchor constant:-8],
  ]];
  [self build];
  [self updateGear];
  _panel.alpha = 0;
  _panel.transform = CGAffineTransformMakeScale(0.92, 0.92);
  [UIView animateWithDuration:0.18 animations:^{
    PSGameMenu* me = weak;
    if (!me) return;
    me->_panel.alpha = 1;
    me->_panel.transform = CGAffineTransformIdentity;
  }];
}

- (void)close {
  [_dismiss removeFromSuperview];
  _dismiss = nil;
  UIView* panel = _panel;
  if (panel) {
    _panel = nil;
    [self updateGear];
  }
  _rows = nil;
  _scroll = nil;
  [UIView animateWithDuration:0.15
      animations:^{ panel.alpha = 0; }
      completion:^(BOOL) { [panel removeFromSuperview]; }];
}

// One row: a check slot (for options), the title, a detail and/or a chevron.
- (void)row:(NSString*)title
     detail:(NSString*)detail
    checked:(BOOL)checked
  checkSlot:(BOOL)slot
    chevron:(NSString*)chevron
    enabled:(BOOL)enabled
       bold:(BOOL)bold
     action:(void (^)(void))action {
  UIControl* r = [UIControl new];
  r.enabled = enabled;
  r.alpha = enabled ? 1 : 0.4;
  UIStackView* h = [UIStackView new];
  h.axis = UILayoutConstraintAxisHorizontal;
  h.alignment = UIStackViewAlignmentCenter;
  h.spacing = 8;
  h.userInteractionEnabled = NO;
  h.translatesAutoresizingMaskIntoConstraints = NO;
  if (slot || [chevron isEqualToString:@"chevron.left"]) {
    UIImageView* mark = [[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:slot ? @"checkmark" : chevron
                              withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:13
                                                                                                   weight:UIImageSymbolWeightSemibold]]];
    mark.tintColor = UIColor.whiteColor;
    mark.contentMode = UIViewContentModeCenter;
    mark.hidden = slot && !checked;
    UIView* box = [UIView new];
    [box addSubview:mark];
    mark.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
      [box.widthAnchor constraintEqualToConstant:18],
      [mark.leadingAnchor constraintEqualToAnchor:box.leadingAnchor],  // (at the section header's left edge)
      [mark.centerYAnchor constraintEqualToAnchor:box.centerYAnchor], [box.heightAnchor constraintEqualToConstant:20],
    ]];
    [h addArrangedSubview:box];
  }
  UILabel* t = PSBody(title);
  t.font = [UIFont systemFontOfSize:14 weight:bold ? UIFontWeightSemibold : UIFontWeightRegular];
  t.textColor = _titleColor ?: UIColor.whiteColor;
  [t setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
  [h addArrangedSubview:t];
  if (detail) {
    UILabel* d = PSBody(detail);
    d.font = [UIFont systemFontOfSize:13];
    d.textColor = [UIColor colorWithWhite:1 alpha:0.75];
    [d setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [h addArrangedSubview:d];
  }
  if ([chevron isEqualToString:@"chevron.right"]) {
    UIImageView* c = [[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:chevron
                              withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:11
                                                                                                   weight:UIImageSymbolWeightSemibold]]];
    c.tintColor = [UIColor colorWithWhite:1 alpha:0.75];
    [c setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [h addArrangedSubview:c];
  }
  [r addSubview:h];
  [NSLayoutConstraint activateConstraints:@[
    [r.heightAnchor constraintGreaterThanOrEqualToConstant:38],
    [h.leadingAnchor constraintEqualToAnchor:r.leadingAnchor constant:14],
    [h.trailingAnchor constraintEqualToAnchor:r.trailingAnchor constant:-14],
    [h.topAnchor constraintEqualToAnchor:r.topAnchor constant:9],
    [h.bottomAnchor constraintEqualToAnchor:r.bottomAnchor constant:-9],
  ]];
  if (action)
    [r addAction:[UIAction actionWithHandler:^(UIAction*) { action(); }] forControlEvents:UIControlEventTouchUpInside];
  [_rows addArrangedSubview:r];
}

// A thin line between the sections and Quit Game.
- (void)divider {
  UIView* line = [UIView new];
  line.backgroundColor = [UIColor colorWithWhite:1 alpha:0.15];
  line.translatesAutoresizingMaskIntoConstraints = NO;
  UIView* v = [UIView new];
  [v addSubview:line];
  [NSLayoutConstraint activateConstraints:@[
    [line.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:14],
    [line.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-14],
    [line.topAnchor constraintEqualToAnchor:v.topAnchor constant:4],
    [line.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-4],
    [line.heightAnchor constraintEqualToConstant:1.0 / UIScreen.mainScreen.scale],
  ]];
  [_rows addArrangedSubview:v];
}

// A section's title over its options.
- (void)header:(NSString*)title {
  UILabel* t = PSBody(title);
  t.numberOfLines = 1;
  t.font = [UIFont systemFontOfSize:12 weight:UIFontWeightSemibold];
  t.textColor = [UIColor colorWithWhite:1 alpha:0.6];
  t.translatesAutoresizingMaskIntoConstraints = NO;
  UIView* v = [UIView new];
  [v addSubview:t];
  [NSLayoutConstraint activateConstraints:@[
    [t.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:14],
    [t.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-14],
    [t.topAnchor constraintEqualToAnchor:v.topAnchor constant:4],
    [t.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-2],
  ]];
  [_rows addArrangedSubview:v];
}

// The page again a little later, for what the game does at its next frames.
- (void)buildSoon {
  NSString* page = _page;
  __weak PSGameMenu* weak = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 400 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    PSGameMenu* menu = weak;
    if (menu && [menu->_page isEqualToString:page]) [menu build];
  });
}

// A small grey line under some options, lined up with their titles.
- (void)note:(NSString*)text {
  UILabel* t = PSBody(text);
  t.font = [UIFont systemFontOfSize:12];
  t.textColor = [UIColor colorWithWhite:1 alpha:0.6];
  t.translatesAutoresizingMaskIntoConstraints = NO;
  UIView* v = [UIView new];
  [v addSubview:t];
  [NSLayoutConstraint activateConstraints:@[
    [t.leadingAnchor constraintEqualToAnchor:v.leadingAnchor constant:14 + 18 + 8],  // (past the check slot)
    [t.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-14],
    [t.topAnchor constraintEqualToAnchor:v.topAnchor constant:0],
    [t.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-6],
  ]];
  [_rows addArrangedSubview:v];
}

// Which of a choice's values can't be picked while the game runs: the Beta HUD has a screen of its own, loaded as the game
// starts. With it on there is nothing else to pick.
static BOOL OnlyAtPlay(NSString* name, NSString* value) { return [name isEqualToString:@"reformedHud"] && [value isEqualToString:@"beta"]; }

// The overhaul's Extra Options, as in the launcher (ModOptions.h), but for those that can't change while the game runs.
- (void)modPage {
  PSMod mod = PSModDirectorsCut;
  if (!PSOverhaulOn(&mod)) return;
  PSSettings* st = PSSettings.shared;
  __weak PSGameMenu* weak = self;
  void (^apply)(NSString*) = _apply;
  [self row:PSModName(mod) detail:nil checked:NO checkSlot:NO chevron:@"chevron.left" enabled:YES bold:YES action:^{ [weak go:@"game"]; }];
  BOOL left = NO;  // (a row that isn't here: nor is a note under it)
  for (PSModRow* r in PSModRows(mod)) {
    if (r.kind != PSModRowNote) left = r.atPlay || r.kind == PSModRowGet || r.kind == PSModRowRemove || OnlyAtPlay(r.name, [st modOption:r.name]);
    if (left) continue;
    if (r.kind == PSModRowSwitch) {
      [self row:r.title detail:nil checked:[st modOptionOn:r.name] && r.enabled checkSlot:YES chevron:nil enabled:r.enabled bold:NO action:^{
        [st setModOption:r.name to:[st modOptionOn:r.name] ? @"off" : @"on"];
        [st save];
        apply(@"mods");
        [weak build];
      }];
    } else if (r.kind == PSModRowChoice) {
      const NSUInteger now = [PSSettings.modOptionValues[r.name] indexOfObject:[st modOption:r.name]];
      [self row:r.title detail:now < r.names.count ? r.names[now] : nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:r.enabled
           bold:NO action:^{
             PSGameMenu* me = weak;
             if (!me) return;
             me->_modOffset = me->_scroll.contentOffset;
             [me go:[@"mod:" stringByAppendingString:r.name]];
           }];
    }
    if (r.help) [self wrappedNote:r.help];
  }
}

- (void)modChoicePage:(NSString*)name {
  PSMod mod = PSModDirectorsCut;
  if (!PSOverhaulOn(&mod)) return;
  PSSettings* st = PSSettings.shared;
  __weak PSGameMenu* weak = self;
  void (^apply)(NSString*) = _apply;
  for (PSModRow* r in PSModRows(mod)) {
    if (r.kind != PSModRowChoice || ![r.name isEqualToString:name]) continue;
    [self row:r.title detail:nil checked:NO checkSlot:NO chevron:@"chevron.left" enabled:YES bold:YES action:^{
      PSGameMenu* me = weak;
      if (!me) return;
      [me go:@"mod"];
      [me->_scroll setContentOffset:me->_modOffset animated:NO];  // (a long page: back to the row)
    }];
    NSArray<NSString*>* values = PSSettings.modOptionValues[name];
    for (NSUInteger i = 0; i < values.count && i < r.names.count; i++) {
      if (OnlyAtPlay(name, values[i])) continue;
      [self row:r.names[i] detail:nil checked:[[st modOption:name] isEqualToString:values[i]] checkSlot:YES chevron:nil enabled:YES bold:NO
          action:^{
            [st setModOption:name to:values[i]];
            [st save];
            apply(@"mods");
            [weak build];
          }];
    }
    return;
  }
}

// (the page isn't made wider for it)
- (void)wrappedNote:(NSString*)text {
  [self note:text];
  for (UIView* v in _rows.arrangedSubviews.lastObject.subviews)
    [v setContentCompressionResistancePriority:UILayoutPriorityDefaultLow - 100 forAxis:UILayoutConstraintAxisHorizontal];
}

- (void)refreshIfOpen {
  if (_panel) [self build];
}

- (void)go:(NSString*)page {
  _page = page;
  [self build];
  [_panel.superview layoutIfNeeded];  // (its width is the new page's at once)
  [_scroll setContentOffset:CGPointZero animated:NO];
}

- (void)build {
  for (UIView* v in _rows.arrangedSubviews) [v removeFromSuperview];
  PSSettings* st = PSSettings.shared;
  __weak PSGameMenu* weak = self;
  void (^apply)(NSString*) = _apply;
  auto back = ^(NSString* title, NSString* to) {  // (`to`: the page it is in; nil: the main one)
    [self row:title detail:nil checked:NO checkSlot:NO chevron:@"chevron.left" enabled:YES bold:YES
        action:^{ [weak go:to]; }];
  };
  // The main page: the sections, each after a divider and without a header, then Quit Game,
  // always the last item (new sections go above it).
  if (!_page) {
    // (Every row keeps the check slot, ticked or not, so the titles line up.)
    [self row:@"Graphics" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"graphics"]; }];
    [self divider];
    [self row:@"Game" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"game"]; }];
    [self divider];
    [self row:@"Upscaling" detail:st.upscales ? [PSSettings upscalingTargetName:st.upscalingTarget] : @"Off"
        checked:NO checkSlot:YES chevron:@"chevron.right" enabled:PSSettings.upscalingSupported bold:NO
        action:^{ [weak go:@"upscaling"]; }];
    [self divider];
    [self row:@"Overlay" detail:PSOverlayChoices()[PSOverlayChoice(st)] checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"overlay"]; }];
    [self divider];
    [self row:@"Controls" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"controls"]; }];
    [self divider];
    [self row:@"Cheats" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"cheats"]; }];
    // -- (new sections here, each after a divider)
    // Quit Game: last, without a header.
    [self divider];
    _titleColor = UIColor.systemRedColor;
    [self row:@"Quit Game" detail:nil checked:NO checkSlot:YES chevron:nil enabled:YES bold:YES action:^{
      [weak close];
      apply(@"quit");  // (asks first; Cancel opens the menu again)
    }];
    _titleColor = nil;
  } else if ([_page isEqualToString:@"graphics"]) {
    back(@"Graphics", nil);
    [self row:@"Frame Rate" detail:g_frameRateShown checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"fps"]; }];
    [self row:@"Anti-Aliasing" detail:[PSSettings antiAliasingName:st.usedAntiAliasing] checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"aa"]; }];
    [self row:@"Anisotropic Filtering" detail:[PSSettings anisotropicFilteringName:st.anisotropicFiltering] checked:NO
        checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"aniso"]; }];
    [self row:@"Extended Mipmaps" detail:nil checked:st.extendMipmaps checkSlot:YES chevron:nil enabled:YES bold:NO
       action:^{
         st.extendMipmaps = !st.extendMipmaps;
         [st save];
         apply(@"mipmaps");
         [weak build];
       }];
    [self row:@"Reflections" detail:Named(kReflectionSizes, st.reflectionScale) checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"reflections"]; }];
    [self row:@"Shadows" detail:Named(kShadowSizes, st.shadowQuality) checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"shadows"]; }];
    [self row:@"Motion Blur" detail:nil checked:st.motionBlur checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
      st.motionBlur = !st.motionBlur;
      [st save];
      apply(@"motionBlur");
      [weak build];
    }];
  } else if ([_page isEqualToString:@"game"]) {  // (of the launcher's Game tab)
    back(@"Game", nil);
    if (PSMod mod; PSOverhaulOn(&mod))
      [self row:PSModName(mod) detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
          action:^{ [weak go:@"mod"]; }];
    if (st.usesProStreet)
      [self row:@"ProStreet Handling" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
          action:^{ [weak go:@"proStreet"]; }];
    [self row:@"Music in Free Roam" detail:st.freeRoamMusic ? @"On" : @"Off" checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES
         bold:NO action:^{ [weak go:@"music"]; }];
  } else if ([_page isEqualToString:@"proStreet"]) {
    back(@"ProStreet Handling", @"game");
    for (NSArray<NSString*>* o in @[ @[ @"Camera Views", @"proStreetViews" ], @[ @"Centered Hood Cam", @"proStreetHood" ], @[ @"Shift Camera", @"proStreetShift" ],
                                        @[ @"Steering Input Fix", @"proStreetSteering" ], @[ @"ABS", @"proStreetAbs" ],
                                        @[ @"Stability Control", @"proStreetStability" ], @[ @"Traction Control", @"proStreetTraction" ] ])
      [self row:o[0] detail:nil checked:[st modOptionOn:o[1]] checkSlot:YES chevron:nil
          enabled:![o[1] isEqualToString:@"proStreetHood"] || [st modOptionOn:@"proStreetViews"] bold:NO action:^{
        [st setModOption:o[1] to:[st modOptionOn:o[1]] ? @"off" : @"on"];
        [st save];
        apply(@"proStreet");
        [weak build];
      }];
    if (g_noobsHandling) {  // (its other options are the launcher's: they need a new start)
      [self divider];
      for (NSArray* c in NoobChoices())
        [self row:c[0] detail:c[2][[PSSettings.modOptionValues[c[1]] indexOfObject:[st modOption:c[1]]]] checked:NO checkSlot:YES chevron:@"chevron.right"
            enabled:YES bold:NO action:^{ [weak go:[@"noob:" stringByAppendingString:c[1]]]; }];
    }
  } else if ([_page hasPrefix:@"noob:"]) {
    for (NSArray* c in NoobChoices()) {
      if (![c[1] isEqualToString:[_page substringFromIndex:5]]) continue;
      back(c[0], @"proStreet");
      NSArray<NSString*>* values = PSSettings.modOptionValues[c[1]];
      for (NSUInteger i = 0; i < values.count; i++)
        [self row:c[2][i] detail:nil checked:[[st modOption:c[1]] isEqualToString:values[i]] checkSlot:YES chevron:nil enabled:YES bold:NO
            action:^{
              [st setModOption:c[1] to:values[i]];
              [st save];
              apply(@"proStreet");
              [weak build];
            }];
      if ([c[1] isEqualToString:@"noobAi"]) [self note:@"From the next race on"];
    }
  } else if ([_page isEqualToString:@"music"]) {
    back(@"Music in Free Roam", @"game");
    [self row:@"Enable" detail:nil checked:st.freeRoamMusic checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
      st.freeRoamMusic = !st.freeRoamMusic;
      [st save];
      apply(@"music");
      [weak build];
    }];
    [self row:@"Show Music Card" detail:nil checked:st.freeRoamMusic && st.musicCard checkSlot:YES chevron:nil enabled:st.freeRoamMusic
         bold:NO action:^{
           st.musicCard = !st.musicCard;
           [st save];
           apply(@"music");
           [weak build];
         }];
  } else if ([_page isEqualToString:@"mod"]) {
    [self modPage];
  } else if ([_page hasPrefix:@"mod:"]) {
    [self modChoicePage:[_page substringFromIndex:4]];
  } else if ([_page isEqualToString:@"reflections"]) {
    back(@"Reflections", @"graphics");
    for (const auto& q : kReflectionSizes)
      [self row:q.name detail:nil checked:st.reflectionScale == q.value checkSlot:YES chevron:nil enabled:YES bold:NO
          action:^{
            st.reflectionScale = q.value;
            [st save];
            apply(@"reflections");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"shadows"]) {
    back(@"Shadows", @"graphics");
    for (const auto& q : kShadowSizes)
      [self row:q.name detail:nil checked:st.shadowQuality == q.value checkSlot:YES chevron:nil enabled:YES bold:NO
          action:^{
            st.shadowQuality = q.value;
            [st save];
            apply(@"shadows");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"overlay"]) {
    back(@"Overlay", nil);
    UIStackView* opacity = PSOverlayOpacityControl(^{ apply(@"opacity"); });
    opacity.layoutMarginsRelativeArrangement = YES;
    opacity.layoutMargins = UIEdgeInsetsMake(4, 14, 4, 14);
    [_rows addArrangedSubview:opacity];
    [self divider];
    NSArray<NSString*>* modes = @[ @"off", @"off", @"minimal", @"detailed", @"custom" ];
    for (NSUInteger i = 0; i < modes.count; i++) {
      [self row:PSOverlayChoices()[i] detail:nil checked:PSOverlayChoice(st) == i
          checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
            st.performanceOverlay = modes[i];
            if (i < 2) st.showFpsCounter = i == 1;  // (the others leave the Display tab's counter setting alone)
            [st save];
            apply(@"overlay");
            [weak build];
          }];
    }
  } else if ([_page isEqualToString:@"controls"]) {
    back(@"Controls", nil);
    [self row:@"Controller" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"controller"]; }];
    [self row:@"Touch Controls" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"touch"]; }];
    [self row:@"Gyro Settings" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
        action:^{ [weak go:@"gyro"]; }];
  } else if ([_page isEqualToString:@"controller"]) {  // (as the launcher's Controller section)
    back(@"Controller", @"controls");
    [self row:@"Remap Controls" detail:nil checked:NO checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO
       action:^{
         [weak close];
         apply(@"remap");  // (the game goes to its pause menu; the launcher's sheet opens over it)
       }];
    [self note:@"Set in-game controls to Configuration 1"];
    [self row:@"Rumble" detail:nil checked:st.rumble checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
      st.rumble = !st.rumble;
      [st save];
      apply(@"rumble");
      [weak build];
    }];
    if (st.rumble)
      [_rows addArrangedSubview:MenuSlider(@"Rumble strength", @"%g", 0, 16, 0.5, st.rumbleStrength, ^(double v) {
               st.rumbleStrength = v;
               apply(@"rumble");
             })];
    [self row:@"Left stick deadzone" detail:[PSSettings deadzoneName:st.leftStickDeadzone] checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"leftDeadzone"]; }];
    [self row:@"Right stick deadzone" detail:[PSSettings deadzoneName:st.rightStickDeadzone] checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"rightDeadzone"]; }];
  } else if ([_page isEqualToString:@"leftDeadzone"] || [_page isEqualToString:@"rightDeadzone"]) {
    const BOOL left = [_page isEqualToString:@"leftDeadzone"];
    back(left ? @"Left stick deadzone" : @"Right stick deadzone", @"controller");
    NSString* now = left ? st.leftStickDeadzone : st.rightStickDeadzone;
    for (NSString* v in PSSettings.deadzones)
      [self row:[PSSettings deadzoneName:v] detail:nil checked:[now isEqualToString:v] checkSlot:YES chevron:nil
          enabled:YES bold:NO action:^{
            if (left) st.leftStickDeadzone = v;
            else st.rightStickDeadzone = v;
            [st save];
            apply(@"deadzone");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"touch"]) {  // (as the launcher's Touch Controls)
    back(@"Touch Controls", @"controls");
    [self row:@"Steering Mode" detail:[PSSettings touchSteeringName:st.touchSteering] checked:NO checkSlot:YES
        chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"touchSteering"]; }];
    [_rows addArrangedSubview:MenuSlider(@"Opacity", @"%.0f%%", 10, 100, 5, st.touchOpacity, ^(double v) {
             st.touchOpacity = lround(v);
             apply(@"touch");
           })];
    const BOOL haptics = CHHapticEngine.capabilitiesForHardware.supportsHaptics;
    [self row:@"Phone Vibration" detail:nil checked:st.phoneVibration && haptics checkSlot:YES chevron:nil enabled:haptics
         bold:NO action:^{
           st.phoneVibration = !st.phoneVibration;
           [st save];
           apply(@"touch");
           [weak build];
         }];
  } else if ([_page isEqualToString:@"touchSteering"]) {
    back(@"Steering Mode", @"touch");
    for (NSString* mode in PSSettings.touchSteerings)
      [self row:[PSSettings touchSteeringName:mode] detail:nil checked:[st.touchSteering isEqualToString:mode]
          checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
            st.touchSteering = mode;
            [st save];
            apply(@"touch");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"gyro"]) {  // (as the launcher's Gyro Settings)
    back(@"Gyro Settings", @"controls");
    const BOOL has = PSGyro.available, on = st.gyroSteering && has;
    [self row:@"Enable Gyro Steering" detail:nil checked:on checkSlot:YES chevron:nil enabled:has bold:NO action:^{
      st.gyroSteering = !st.gyroSteering;
      [st save];
      apply(@"gyro");
      [weak build];
    }];
    if (!has) [self note:@"This device has no gyroscope"];
    if (on) {
      [self row:@"Max. Rotation" detail:[NSString stringWithFormat:@"%ld°", (long)st.gyroMaxRotation] checked:NO
          checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"gyroRotation"]; }];
      [_rows addArrangedSubview:MenuSlider(@"Deadzone", @"%.1f°", 0, 2, 0.1, st.gyroDeadzone, ^(double v) {
               st.gyroDeadzone = v;
               apply(@"gyroTune");
             })];
      [self row:@"Roll Overlay" detail:nil checked:st.gyroRollOverlay checkSlot:YES chevron:nil enabled:YES bold:NO
         action:^{
           st.gyroRollOverlay = !st.gyroRollOverlay;
           [st save];
           [weak build];
         }];
      [self row:@"Camera Roll" detail:nil checked:st.gyroCameraRoll checkSlot:YES chevron:nil enabled:YES bold:NO
         action:^{
           st.gyroCameraRoll = !st.gyroCameraRoll;
           [st save];
           apply(@"gyroTune");
           [weak build];
         }];
      [self row:@"Look Into Corners" detail:nil checked:st.gyroCameraLook checkSlot:YES chevron:nil enabled:YES bold:NO
         action:^{
           st.gyroCameraLook = !st.gyroCameraLook;
           [st save];
           apply(@"gyroTune");
           [weak build];
         }];
    }
  } else if ([_page isEqualToString:@"gyroRotation"]) {
    back(@"Max. Rotation", @"gyro");
    for (NSNumber* n in PSSettings.gyroRotations)
      [self row:[n.stringValue stringByAppendingString:@"°"] detail:nil checked:st.gyroMaxRotation == n.integerValue
          checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
            st.gyroMaxRotation = n.integerValue;
            [st save];
            apply(@"gyroTune");
            [weak build];
          }];
    [self note:@"How far the phone turns to full steering lock"];
  } else if ([_page isEqualToString:@"cheats"]) {  // (as the launcher's Cheats tab, but for Set Cash)
    back(@"Cheats", nil);
    for (NSArray<NSString*>* c in @[
           @[ @"infiniteCash", @"Infinite Cash" ], @[ @"infiniteNitrous", @"Infinite Nitrous" ],
           @[ @"infiniteSpeedbreaker", @"Infinite Speedbreaker" ], @[ @"instantEvade", @"Instant Evade" ],
           @[ @"neverBusted", @"Never Get Busted" ], @[ @"maxHeat", @"Max Heat" ], @[ @"costToState", @"Cost-to-State" ],
           @[ @"winRaces", @"Win Every Race" ], @[ @"freezeTimers", @"Freeze Timers" ], @[ @"reputation", @"Reputation" ],
           @[ @"ghost", @"Ghost Mode" ], @[ @"freeCars", @"Free Cars & Upgrades" ], @[ @"unlockCars", @"Unlock All Cars" ],
           @[ @"unlockParts", @"Unlock All Parts" ],
         ]) {
      if (![PSSettings.cheatNames containsObject:c[0]]) {  // a multiplier: a page of its own
        NSNumber* times = [st valueForKey:c[0]];
        [self row:c[1] detail:[times.stringValue stringByAppendingString:@"x"] checked:NO checkSlot:YES
            chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:c[0]]; }];
        continue;
      }
      [self row:c[1] detail:nil checked:[st cheat:c[0]] checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
        [st setCheat:c[0] on:![st cheat:c[0]]];
        [st save];
        apply(@"cheats");
        [weak build];
      }];
    }
  } else if ([_page isEqualToString:@"costToState"] || [_page isEqualToString:@"reputation"]) {
    NSString* which = _page;
    back([which isEqualToString:@"reputation"] ? @"Reputation" : @"Cost-to-State", @"cheats");
    for (NSNumber* n in PSSettings.cheatMultipliers)
      [self row:[n.stringValue stringByAppendingString:@"x"] detail:nil checked:[[st valueForKey:which] isEqual:n]
          checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
            [st setValue:n forKey:which];
            [st save];
            apply(@"cheats");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"aa"]) {
    back(@"Anti-Aliasing", @"graphics");
    for (NSString* v in PSSettings.antiAliasingModes)
      [self row:[PSSettings antiAliasingName:v] detail:nil checked:[st.usedAntiAliasing isEqualToString:v] checkSlot:YES
          chevron:nil enabled:[st canUseAntiAliasing:v] bold:NO action:^{
            st.antiAliasing = v;
            [st save];
            apply(@"aa");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"upscaling"]) {
    back(@"Upscaling", nil);
    [self row:@"Enable" detail:nil checked:st.upscales checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
      st.upscaling = !st.upscaling;
      [st save];
      apply(@"upscaling");
      [weak build];
    }];
    [self divider];
    for (NSString* v in PSSettings.upscalingTargets)
      [self row:[PSSettings upscalingTargetName:v] detail:nil checked:[st.upscalingTarget isEqualToString:v] checkSlot:YES
          chevron:nil enabled:st.upscales bold:NO action:^{
            st.upscalingTarget = v;
            [st save];
            apply(@"upscaling");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"aniso"]) {
    back(@"Anisotropic Filtering", @"graphics");
    for (NSString* v in PSSettings.anisotropicFilterings)
      [self row:[PSSettings anisotropicFilteringName:v] detail:nil checked:[st.anisotropicFiltering isEqualToString:v]
          checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
            st.anisotropicFiltering = v;
            [st save];
            apply(@"aniso");
            [weak build];
          }];
  } else if ([_page isEqualToString:@"fps"]) {
    back(@"Frame Rate", @"graphics");
    BOOL hz120 = PSSettings.screenIs120Hz;
    for (NSNumber* n in @[ @30, @48, @60, @80, @120 ])
      [self row:n.stringValue detail:nil checked:st.frameRate == n.integerValue checkSlot:YES chevron:nil
          enabled:hz120 || [PSSettings frameRateSuits60Hz:n.integerValue] bold:NO action:^{
            st.frameRate = n.integerValue;
            [st save];
            apply(@"fps");
            [weak build];
          }];
    [self divider];
    [self row:@"Match Refresh Rate" detail:nil checked:st.matchRefresh && hz120 checkSlot:YES chevron:nil
        enabled:hz120 bold:NO action:^{
          st.matchRefresh = !st.matchRefresh;
          [st save];
          apply(@"refresh");
          [weak build];
        }];
    [self row:@"Frame Buffer" detail:st.frameBuffer ? (st.tripleBuffer ? @"Triple" : @"On") : @"Off" checked:NO
        checkSlot:YES chevron:@"chevron.right" enabled:YES bold:NO action:^{ [weak go:@"buffer"]; }];
    [self row:@"Hold Frames" detail:nil checked:st.holdLateFrames checkSlot:YES chevron:nil enabled:YES bold:NO
        action:^{
          st.holdLateFrames = !st.holdLateFrames;
          [st save];
          apply(@"pacing");
          [weak build];
        }];
  } else if ([_page isEqualToString:@"buffer"]) {
    back(@"Frame Buffer", @"fps");
    [self row:@"Enable" detail:nil checked:st.frameBuffer checkSlot:YES chevron:nil enabled:YES bold:NO action:^{
      st.frameBuffer = !st.frameBuffer;
      [st save];
      apply(@"pacing");
      [weak build];
    }];
    [self row:@"Triple Buffer" detail:nil checked:st.frameBuffer && st.tripleBuffer checkSlot:YES chevron:nil
        enabled:st.frameBuffer bold:NO action:^{
          st.tripleBuffer = !st.tripleBuffer;
          [st save];
          apply(@"pacing");
          [weak build];
        }];
  }
}
@end

#pragma mark - The game's keyboard

// The game's on-screen keyboard (DESIGN.md: Touch on the game's own screens): a text field of our
// own over it, with the system keyboard. It opens by itself without a controller, and with one on
// a tap on the game's keyboard. Done puts the text in the game's box and presses START, Cancel
// presses B: the game then checks it and goes on as with its own keys (rt::KeyboardDone).
@interface PSKeyboardOverlay : NSObject <UITextFieldDelegate>
- (instancetype)initWithHost:(UIView*)host;
- (void)tickWithPad:(BOOL)pad;  // each display refresh
- (void)close;
@end

@implementation PSKeyboardOverlay {
  __weak UIView* _host;
  UIView* _cover;  // over everything: taps beside the box don't reach the game
  UITextField* _field;
  UILabel* _count;
  UIButton* _done;
  rt::GameKeyboard _game;      // what the game's keyboard has and takes
  uint32_t _opened, _asked;    // the counts last seen
}

- (instancetype)initWithHost:(UIView*)host {
  if ((self = [super init])) _host = host;
  return self;
}

- (void)tickWithPad:(BOOL)pad {
  const rt::GameKeyboard k = rt::KeyboardState();
  const bool opened = k.opened != _opened, asked = k.asked != _asked;
  _opened = k.opened;
  _asked = k.asked;
  if (!k.open) {  // (the game closed it: its own keys, a controller)
    [self close];
    return;
  }
  if (!_cover && ((opened && !pad) || asked)) [self show:k];
}

- (void)show:(const rt::GameKeyboard&)k {
  UIView* host = _host;
  if (!host) return;
  _game = k;
  _cover = [[UIView alloc] initWithFrame:host.bounds];
  _cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  _cover.backgroundColor = [UIColor colorWithWhite:0 alpha:0.35];

  _field = [UITextField new];
  _field.delegate = self;
  _field.text = [self allowed:[NSString stringWithUTF8String:k.text.c_str()] ?: @""];
  _field.textColor = UIColor.whiteColor;
  _field.tintColor = PS_PRIMARY;
  _field.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
  _field.backgroundColor = [UIColor colorWithWhite:1 alpha:0.12];
  _field.layer.cornerRadius = 10;
  _field.layer.cornerCurve = kCACornerCurveContinuous;
  _field.leftView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 12, 10)];
  _field.leftViewMode = UITextFieldViewModeAlways;
  _count = [UILabel new];
  _count.textColor = [UIColor colorWithWhite:1 alpha:0.6];
  _count.font = [UIFont monospacedDigitSystemFontOfSize:13 weight:UIFontWeightRegular];
  _count.textAlignment = NSTextAlignmentRight;
  _count.frame = CGRectMake(0, 0, 56, 20);
  _field.rightView = _count;
  _field.rightViewMode = UITextFieldViewModeAlways;
  _field.attributedPlaceholder = [[NSAttributedString alloc]
      initWithString:@"Type here"
          attributes:@{NSForegroundColorAttributeName : [UIColor colorWithWhite:1 alpha:0.35]}];
  // Only what the game takes: no corrections, suggestions or smart punctuation.
  _field.keyboardType = UIKeyboardTypeASCIICapable;
  _field.keyboardAppearance = UIKeyboardAppearanceDark;
  _field.autocapitalizationType = k.capitals ? UITextAutocapitalizationTypeAllCharacters : UITextAutocapitalizationTypeNone;
  _field.autocorrectionType = UITextAutocorrectionTypeNo;
  _field.spellCheckingType = UITextSpellCheckingTypeNo;
  _field.smartQuotesType = UITextSmartQuotesTypeNo;
  _field.smartDashesType = UITextSmartDashesTypeNo;
  _field.smartInsertDeleteType = UITextSmartInsertDeleteTypeNo;
  if (@available(iOS 17.0, *)) _field.inlinePredictionType = UITextInlinePredictionTypeNo;
  _field.returnKeyType = UIReturnKeyDone;
  _field.enablesReturnKeyAutomatically = YES;
  [_field.heightAnchor constraintEqualToConstant:44].active = YES;

  __weak PSKeyboardOverlay* weak = self;
  auto button = ^UIButton*(NSString* title, UIColor* back, UIColor* text, SEL action) {
    UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
    [b setTitle:title forState:UIControlStateNormal];
    [b setTitleColor:text forState:UIControlStateNormal];
    [b setTitleColor:[text colorWithAlphaComponent:0.4] forState:UIControlStateDisabled];
    b.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    b.backgroundColor = back;
    b.layer.cornerRadius = 10;
    b.layer.cornerCurve = kCACornerCurveContinuous;
    [b.heightAnchor constraintEqualToConstant:40].active = YES;
    [b addTarget:weak action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
  };
  UIButton* cancel = button(@"Cancel", [UIColor colorWithWhite:1 alpha:0.15], UIColor.whiteColor, @selector(cancelTapped));
  _done = button(@"Done", PS_PRIMARY, PS_BG2, @selector(doneTapped));
  UIStackView* buttons = [[UIStackView alloc] initWithArrangedSubviews:@[ cancel, _done ]];
  buttons.distribution = UIStackViewDistributionFillEqually;
  buttons.spacing = 10;
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ _field, buttons ]];
  content.axis = UILayoutConstraintAxisVertical;
  content.spacing = 12;
  UIView* box = PSMessageBox(content, UIEdgeInsetsMake(14, 14, 14, 14), 1);
  [_cover addSubview:box];
  // At the top: the system keyboard takes the bottom of the screen.
  NSLayoutConstraint* wide = [box.widthAnchor constraintEqualToConstant:360];
  wide.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [box.centerXAnchor constraintEqualToAnchor:_cover.centerXAnchor],
    [box.topAnchor constraintEqualToAnchor:_cover.safeAreaLayoutGuide.topAnchor constant:12],
    [box.widthAnchor constraintLessThanOrEqualToAnchor:_cover.widthAnchor constant:-32],
    wide,
  ]];
  [host addSubview:_cover];
  [self changed];
  _cover.alpha = 0;
  [UIView animateWithDuration:0.15 animations:^{ self->_cover.alpha = 1; }];
  [_field becomeFirstResponder];
  PS_LOG("game", "keyboard over the game opened");
}

- (void)close {
  if (!_cover) return;
  [_field resignFirstResponder];
  UIView* cover = _cover;
  _cover = nil;
  _field = nil;
  [UIView animateWithDuration:0.15 animations:^{ cover.alpha = 0; } completion:^(BOOL) { [cover removeFromSuperview]; }];
}

// `s` as the game takes it: capitals if it makes them, only what it takes, no longer than it allows.
- (NSString*)allowed:(NSString*)s {
  NSMutableString* out = [NSMutableString string];
  for (NSUInteger i = 0; i < s.length; i++) {
    unichar c = [s characterAtIndex:i];
    if (_game.capitals && c >= 'a' && c <= 'z') c -= 32;
    if (c < 128 && _game.Takes(char(c))) [out appendFormat:@"%C", c];
  }
  return out;
}

- (BOOL)textField:(UITextField*)field shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString*)string {
  NSString* add = [self allowed:string];
  const NSUInteger room = _game.longest - std::min<NSUInteger>(_game.longest, field.text.length - range.length);
  if (add.length > room) add = [add substringToIndex:room];
  if ([add isEqualToString:string]) {
    dispatch_async(dispatch_get_main_queue(), ^{ [self changed]; });
    return YES;
  }
  field.text = [field.text stringByReplacingCharactersInRange:range withString:add];
  UITextPosition* at = [field positionFromPosition:field.beginningOfDocument offset:range.location + add.length];
  if (at) field.selectedTextRange = [field textRangeFromPosition:at toPosition:at];
  [self changed];
  return NO;
}

- (void)changed {
  _count.text = [NSString stringWithFormat:@"%lu/%u  ", (unsigned long)_field.text.length, _game.longest];
  _done.enabled = _field.text.length > 0;  // (the game takes no empty text)
}

- (BOOL)textFieldShouldReturn:(UITextField*)field {
  [self doneTapped];
  return NO;
}

- (void)doneTapped {
  if (!_cover || _field.text.length == 0) return;
  rt::KeyboardDone(_field.text.UTF8String ?: "");
  [self close];
}

- (void)cancelTapped {
  if (!_cover) return;
  rt::KeyboardCancel();
  [self close];
}
@end

@implementation PSGame {
  NSString* _isoPath;
  ModSetup _mods;                   // the overhaul as the game started
  dispatch_queue_t _modQueue;       // changes of its options, one after another
  std::atomic<uint32_t> _modSerial;
  NSUInteger _dlc;
  UILabel* _status;
  PSMetalView* _metal;
  uint64_t _shownFrames;
  uint64_t _sessionFrames0;  // the renderer's frame count when this session started (it counts across sessions)
  CADisplayLink* _link;
  BOOL _matchedRefresh;  // Match Screen Refresh Rate applies (30 or 48 fps)
  int _matchStep;        // at 48 fps: 0 watching whether 48 Hz is given, 1 told (even or not), and watched no more
  int _matchTicks, _matchUnevenWindows;
  int _askedHz;          // the rate last asked of iOS for the screen (0: none yet)
  int _askWay, _askSerial;  // how 48 Hz was asked for (askFor48), and which time
  CFTimeInterval _matchStart;
  uint64_t _matchEven, _matchUneven;
  PSPerfOverlay* _overlay;
  PSGameMenu* _menu;  // the gear button's settings (DESIGN.md: In-game overlay menu)
  NSDate* _start;
  ps::Profile _profile;  // who plays this session
  BOOL _running;     // the recompiled game has been started
  BOOL _quitting;
  BOOL _paused;      // the app is out of the foreground: the game is paused
  BOOL _firstFrame;  // the game has presented a frame
  int _ticks;
  dispatch_queue_t _queue;    // boot, then stop: in order
  gpu::Renderer* _renderer;   // used by the game's GPU thread; deleted after the stop
  CFTimeInterval _holdStart;  // Select + Start held since (0 = not held)
  UIView* _quitNotice;
  UIProgressView* _quitProgress;
  UIView *_startMessage, *_startContent;  // the start message: black over everything, and what is on it
  rt::Startup _startUntil;             // how far the game's start is to be for it to go (Loading: any)
  CFTimeInterval _startShown, _startReady;  // seconds it has been there, and since the game got that far
  uint64_t _startReadyFrames;
  BOOL _startLeaving;                  // it fades out
  dispatch_semaphore_t _startGone;     // the game's boot waits for it to go
  CFTimeInterval _lastTick;
  UIView* _quitAsk;   // "Are you sure you want to quit?", from the in-game menu's Quit Game
  UIStackView* _toasts;  // the messages under the gear, top to bottom (hold-to-quit)
  UIView* _heatWarning;  // "Temperature Warning" at the bottom, while the device is throttling
  NSString* _frameRateNote;   // the frame rate in use and its caps, as last logged (applyFrameRate)
  NSInteger _heatCap;        // the frame rate the heat holds the game to (0: none lower than the limit)
  BOOL _driving;             // a race is driven (rt::Driving), as the menus' cap sees it
  CFTimeInterval _drivingSince;  // when rt::Driving first differed from _driving (0: it doesn't)
  BOOL _heatDismissed;       // the player closed the warning: not again until the device cools down
  UIView* _loadBox;  // "Building/Loading #/# pipelines" (DESIGN.md: Load screen)
  PSKeyboardOverlay* _keyboard;  // a text field over the game's on-screen keyboard
  PSPadNav* _remapPad;           // the controller in Remap Controls over the game (nil: not open)
  NSOperationQueue* _gyroQueue;   // gyro steering's readings (nil: off)
  PSTouchDrive* _touch;           // the touch driving controls (hidden but while the car is driven without a controller)
  PSMenuTouch* _menuTouch;        // the fingers on the game's menus and its map
  NSLayoutConstraint* _rollBottom;  // the roll bar's: above Look Back while those show
  PSGyroRollBar* _rollBar;        // the roll over the game (nil: gyro steering off)
  UIInterfaceOrientation _gyroLandscape;
  UILabel* _loadLabel;
  UIProgressView* _loadBar;
  std::atomic<uint64_t> _loadProgress;  // (done << 33) | (total << 1) | loading, from the prebuild's threads
  std::atomic<bool> _loadQueued;
  NSMutableArray* _observers;
  // [perf] log line: the previous sample
  CFTimeInterval _perfT;
  double _perfCpu;
  uint64_t _perfSwaps, _perfFrames, _perfBusyUs, _perfWaitUs;
  gpu::MetalPresentStats _perfWork;  // the GPU thread's work counters at the window's start
  uint64_t _perfPhase[gpu::kPhaseCount];  // the GPU thread's phase times (ns) at the window's start
  uint64_t _perfMemWaits, _perfMemWaitsOnGpu;
  uint64_t _perfTicks, _perfGameFrames;  // the game's own time (game_speed.h)
}

- (instancetype)initWithIsoPath:(NSString*)isoPath dlc:(NSUInteger)dlcCount {
  if ((self = [super init])) {
    _isoPath = isoPath;
    _dlc = dlcCount;
  }
  return self;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskLandscape;
}
- (BOOL)prefersStatusBarHidden {
  return YES;
}
// Not hidden: iOS ignores the edge protection below while the home indicator
// is auto-hidden (b7: a swipe up left the game at once). It stays dimmed, as
// in games that have edge protection.
- (BOOL)prefersHomeIndicatorAutoHidden {
  return NO;
}
// Edge protection, as games have: a swipe up from the bottom (home, app
// switcher) or down from the top (Notification / Control Center) first only
// shows its handle; a second swipe is needed, so a grip on the phone's edge
// doesn't leave the game mid-race. (The launcher passes these questions on
// to this screen while it is presented.)
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures {
  return UIRectEdgeBottom | UIRectEdgeTop;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = UIColor.blackColor;
  _metal = [[PSMetalView alloc] initWithFrame:self.view.bounds];
  _metal.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  _metal.backgroundColor = UIColor.blackColor;
  [self.view addSubview:_metal];
  _menuTouch = [[PSMenuTouch alloc] initWithFrame:self.view.bounds];
  _menuTouch.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  _menuTouch.userInteractionEnabled = NO;  // (until the game runs)
  __weak PSGame* weakGame = self;
  _menuTouch.message = ^(NSString* text) { [weakGame showMessage:text]; };
  [self.view addSubview:_menuTouch];
  _touch = [[PSTouchDrive alloc] initWithFrame:self.view.bounds];  // (under everything else over the game)
  _touch.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  _touch.dimmedOpacity = kGearDimmed;
  [self.view addSubview:_touch];
  _keyboard = [[PSKeyboardOverlay alloc] initWithHost:self.view];
  // Errors and "Quitting…" only: the load screen is the pipeline prebuild's.
  _status = PSBody(@"");
  _status.hidden = YES;
  _status.textAlignment = NSTextAlignmentCenter;
  _status.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:_status];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [_status.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [_status.centerYAnchor constraintEqualToAnchor:g.centerYAnchor],
    [_status.widthAnchor constraintLessThanOrEqualToAnchor:g.widthAnchor constant:-40],
  ]];
}

// Load screen (DESIGN.md): the hold-to-quit notice's text and progress bar,
// centred, while the pipelines are built or loaded before the game starts.
- (void)showLoadScreen {
  if (_loadBox) return;
  _loadLabel = [UILabel new];
  _loadLabel.textColor = UIColor.whiteColor;
  _loadLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
  _loadLabel.textAlignment = NSTextAlignmentCenter;
  _loadBar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  _loadBar.progressTintColor = PS_PRIMARY;
  _loadBar.trackTintColor = [UIColor colorWithWhite:1 alpha:0.2];
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ _loadLabel, _loadBar ]];
  content.axis = UILayoutConstraintAxisVertical;
  content.spacing = 8;
  UIView* box = PSMessageBox(content, UIEdgeInsetsMake(10, 16, 12, 16), 1);
  box.userInteractionEnabled = NO;
  [self.view addSubview:box];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [box.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [box.centerYAnchor constraintEqualToAnchor:g.centerYAnchor],
    [box.widthAnchor constraintGreaterThanOrEqualToConstant:260],
  ]];
  _loadBox = box;
}

- (void)updateLoadScreen {
  _loadQueued = false;
  uint64_t v = _loadProgress.load();
  uint32_t done = uint32_t(v >> 33), total = uint32_t((v >> 1) & 0xFFFFFFFF);
  BOOL loading = v & 1;
  if (!total) return;  // (nothing to build: no screen)
  [self showLoadScreen];
  _loadLabel.text = [NSString stringWithFormat:@"%@ %u/%u pipelines", loading ? @"Loading" : @"Building", done, total];
  [_loadBar setProgress:float(done) / float(total) animated:NO];
}

- (void)hideLoadScreen {
  [_loadBox removeFromSuperview];
  _loadBox = nil;
}

// Start message (DESIGN.md): "best experienced with a controller" and how to quit, white on black over all of
// the screen. `until`: it also covers the game until its start is that far (Loading: it doesn't wait for the game).
- (void)showStartMessage:(rt::Startup)until {
  [self removeStartMessage];
  UIView* cover = [[UIView alloc] initWithFrame:self.view.bounds];  // (it takes the touches too)
  cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  cover.backgroundColor = UIColor.blackColor;
  UIImageView* controller = [[UIImageView alloc] initWithImage:PSSvgImageOfHeight(@"controller", 98)];
  controller.tintColor = UIColor.whiteColor;
  UILabel* best = [UILabel new];
  best.text = @"This game is best experienced with a controller";
  best.font = [UIFont systemFontOfSize:22 weight:UIFontWeightBold];
  best.textColor = UIColor.whiteColor;
  best.textAlignment = NSTextAlignmentCenter;
  best.adjustsFontSizeToFitWidth = YES;
  UILabel* hold = [UILabel new];
  hold.textAlignment = NSTextAlignmentCenter;
  __weak UILabel* weakHold = hold;
  PSPadKeepIcon(hold, ^{ weakHold.attributedText = HoldToQuitText(); });
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ controller, best, hold ]];
  content.axis = UILayoutConstraintAxisVertical;
  content.alignment = UIStackViewAlignmentCenter;
  [content setCustomSpacing:24 afterView:controller];
  [content setCustomSpacing:12 afterView:best];
  if (PSSettings.shared.skipStartupVideos) {  // "Loading" and the system's spinner
    UILabel* loading = [UILabel new];
    loading.text = @"Loading";
    loading.font = [UIFont systemFontOfSize:17];
    loading.textColor = UIColor.whiteColor;
    UIActivityIndicatorView* spinner =
        [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    spinner.color = UIColor.whiteColor;
    [spinner startAnimating];
    UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:@[ loading, spinner ]];
    row.alignment = UIStackViewAlignmentCenter;
    row.spacing = 8;
    [content addArrangedSubview:row];
    [content setCustomSpacing:24 afterView:hold];
  }
  content.translatesAutoresizingMaskIntoConstraints = NO;
  [cover addSubview:content];
  [NSLayoutConstraint activateConstraints:@[
    [content.centerXAnchor constraintEqualToAnchor:cover.centerXAnchor],
    [content.centerYAnchor constraintEqualToAnchor:cover.centerYAnchor],
    [content.widthAnchor constraintLessThanOrEqualToAnchor:cover.widthAnchor constant:-80],
  ]];
  [self.view insertSubview:cover belowSubview:_toasts];  // (hold-to-quit shows over it)
  _startMessage = cover;
  _startContent = content;
  _startUntil = until;
  _startShown = _startReady = 0;
  _menu.available = NO;
  if (until != rt::Startup::Loading) {  // what is pressed or heard behind it isn't the player's
    [_touch releaseAll];
    [_menuTouch releaseAll];
    GivePads(PadsTo::App);
    PSAudioMute(true);
  }
  PS_LOG("app", "start message%s", until == rt::Startup::Loading ? "" : ", over the game as it starts");
  content.alpha = 0;
  [UIView animateWithDuration:kStartFade animations:^{ content.alpha = 1; }];
}

// Each refresh: whether the start message has been there long enough. (Counted here, so not while the app is
// in the background.)
- (void)startMessageTick:(CFTimeInterval)elapsed frames:(uint64_t)frames {
  if (!_startMessage || _startLeaving) return;
  elapsed = std::clamp(elapsed, 0.0, 0.1);
  _startShown += elapsed;
  if (_startUntil != rt::Startup::Loading) {
    if (rt::StartupReached() < _startUntil) {
      if (_startShown < 60) return;
      PS_LOG("app", "error: the start message waited too long for the game");
    } else {  // what it waited for is there; a moment more, for it to be drawn
      if (_startReady == 0) _startReadyFrames = frames;
      _startReady += elapsed;
      if (_startReady < 0.4 || frames < _startReadyFrames + 3) return;
    }
  }
  if (_startShown < kStartFade + kStartMessage) return;
  _startLeaving = YES;
  UIView *cover = _startMessage, *content = _startContent;
  const BOOL over = _startUntil != rt::Startup::Loading;
  __weak PSGame* weakSelf = self;
  [UIView animateWithDuration:kStartFade
      animations:^{ content.alpha = 0; }
      completion:^(BOOL) {
        PSGame* me = weakSelf;
        if (!me || me->_startMessage != cover) return;
        if (!over) return [me removeStartMessage];
        PSAudioMute(false);
        [UIView animateWithDuration:0.3
            animations:^{ cover.alpha = 0; }
            completion:^(BOOL) {
              PSGame* self2 = weakSelf;
              if (self2 && self2->_startMessage == cover) [self2 removeStartMessage];
            }];
      }];
}

// Gone at once; the game is the player's again, or starts now if it waited for this.
- (void)removeStartMessage {
  if (_startMessage && _startUntil != rt::Startup::Loading) {
    PSAudioMute(false);
    GivePads(PadsTo::GameOnceLetGo);
  }
  [_startMessage removeFromSuperview];
  _startMessage = _startContent = nil;
  _startLeaving = NO;
  if (_startGone) dispatch_semaphore_signal(_startGone);
  _startGone = nil;
}

// The gear shows once the game does, and stays out of the way (dimmed) after 5 seconds.
- (void)showGear {
  _menu.available = YES;
  __weak PSGame* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    PSGame* me = weakSelf;
    if (me) me->_menu.dimmed = YES;
  });
}

// Quit Game in the in-game menu (DESIGN.md): asks first, in the middle of the screen. The menu is
// closed meanwhile; Cancel opens it again. (Holding Select + Start doesn't ask.)
- (void)askQuit {
  if (_quitAsk || _quitting) return;
  UIView* cover = [[UIView alloc] initWithFrame:self.view.bounds];  // (taps beside it don't reach the game)
  cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  UILabel* text = [UILabel new];
  text.text = @"Are you sure you want to quit? Any unsaved progress will be lost.";
  text.textColor = UIColor.whiteColor;
  text.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];  // (as the other messages)
  text.textAlignment = NSTextAlignmentCenter;
  text.numberOfLines = 0;
  __weak PSGame* weakSelf = self;
  auto button = ^UIButton*(NSString* title, UIColor* back, void (^tapped)(PSGame*)) {
    UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
    [b setTitle:title forState:UIControlStateNormal];
    [b setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
    b.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    b.backgroundColor = back;
    b.layer.cornerRadius = 10;
    b.layer.cornerCurve = kCACornerCurveContinuous;
    [b.heightAnchor constraintEqualToConstant:40].active = YES;
    [b addAction:[UIAction actionWithHandler:^(UIAction*) {
         PSGame* me = weakSelf;
         if (!me || !me->_quitAsk) return;
         UIView* ask = me->_quitAsk;
         me->_quitAsk = nil;
         [ask removeFromSuperview];
         tapped(me);
       }]
        forControlEvents:UIControlEventTouchUpInside];
    return b;
  };
  UIButton* cancel = button(@"Cancel", [UIColor colorWithWhite:1 alpha:0.15], ^(PSGame* me) { [me->_menu open]; });
  UIButton* quit = button(@"Quit", UIColor.systemRedColor, ^(PSGame* me) { [me quit]; });
  UIStackView* buttons = [[UIStackView alloc] initWithArrangedSubviews:@[ cancel, quit ]];
  buttons.distribution = UIStackViewDistributionFillEqually;
  buttons.spacing = 10;
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ text, buttons ]];
  content.axis = UILayoutConstraintAxisVertical;
  content.spacing = 16;
  UIView* box = PSMessageBox(content, UIEdgeInsetsMake(18, 18, 18, 18), 1);
  [cover addSubview:box];
  NSLayoutConstraint* wide = [box.widthAnchor constraintEqualToConstant:300];
  wide.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [box.centerXAnchor constraintEqualToAnchor:cover.centerXAnchor],
    [box.centerYAnchor constraintEqualToAnchor:cover.centerYAnchor],
    [box.widthAnchor constraintLessThanOrEqualToAnchor:cover.widthAnchor constant:-32],
    wide,
  ]];
  [self.view addSubview:cover];  // (over everything, the gear too)
  _quitAsk = cover;
  box.alpha = 0;
  [UIView animateWithDuration:0.15 animations:^{ box.alpha = 1; }];
}

// "Quit game" (DESIGN.md): top-middle, background primary, rounded corners,
// with a progress bar for the 3-second hold.
- (void)showQuitNotice {
  if (_quitNotice) return;
  _quitProgress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  UIView* box = PSHoldNotice(@"Keep holding to quit game", PS_PRIMARY, _quitProgress);
  [_toasts insertArrangedSubview:box atIndex:0];
  _quitNotice = box;
}

// A line at the top for a moment.
- (void)showMessage:(NSString*)text {
  if (_quitting) return;
  UILabel* label = [UILabel new];
  label.text = text;
  label.textColor = UIColor.whiteColor;
  label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
  label.textAlignment = NSTextAlignmentCenter;
  label.numberOfLines = 0;
  UIView* box = PSMessageBox(label, UIEdgeInsetsMake(10, 16, 10, 16), 1);
  box.userInteractionEnabled = NO;
  [_toasts addArrangedSubview:box];
  [UIView animateWithDuration:0.3 delay:2.5 options:0 animations:^{ box.alpha = 0; } completion:^(BOOL) { [box removeFromSuperview]; }];
}

// Show once per hot period, on the thermal notification or an already-hot launch.
- (void)checkHeat {
  if (NSProcessInfo.processInfo.thermalState < NSProcessInfoThermalStateSerious) {
    [_heatWarning removeFromSuperview];
    _heatWarning = nil;
    _heatDismissed = NO;  // (cooled down: it may warn again)
    return;
  }
  if (!_heatDismissed && !_heatWarning && !_quitting) [self showHeatWarning];
}

- (void)showHeatWarning {
  UIFont* font = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleSubheadline]
      scaledFontForFont:[UIFont systemFontOfSize:14 weight:UIFontWeightRegular]];
  UIFont* bold = [UIFont systemFontOfSize:font.pointSize weight:UIFontWeightSemibold];
  UIImageView* iconView = [[UIImageView alloc]
      initWithImage:[[UIImage systemImageNamed:@"thermometer.sun.fill"
                                 withConfiguration:[UIImageSymbolConfiguration configurationWithFont:bold
                                                                                               scale:UIImageSymbolScaleMedium]]
                        imageWithTintColor:[UIColor colorWithRed:1.0 green:0.55 blue:0.15 alpha:1]  // (the overlay's "Hot" orange)
                             renderingMode:UIImageRenderingModeAlwaysOriginal]];
  UILabel* title = [UILabel new];
  title.text = @"Temperature Warning";
  title.font = bold;
  title.textColor = UIColor.whiteColor;
  UILabel* sub = [UILabel new];
  sub.text = _heatCap ? [NSString stringWithFormat:@"Game is throttled to %ldFPS. Restoring once thermals improve.", (long)_heatCap]
                     : @"The device is hot. Its performance may drop until it cools down.";
  sub.font = font;
  sub.textColor = [UIColor colorWithWhite:1 alpha:0.9];
  UIStackView* text = [[UIStackView alloc] initWithArrangedSubviews:@[ title, sub ]];
  text.axis = UILayoutConstraintAxisVertical;
  // Preserve the single-line font sizes. Only very narrow windows / large type
  // need to scroll the text; normally the box grows to the complete message.
  UIScrollView* textViewport = [UIScrollView new];
  text.translatesAutoresizingMaskIntoConstraints = NO;
  [textViewport addSubview:text];
  NSLayoutConstraint* naturalWidth = [textViewport.widthAnchor constraintEqualToAnchor:text.widthAnchor];
  naturalWidth.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [text.leadingAnchor constraintEqualToAnchor:textViewport.contentLayoutGuide.leadingAnchor],
    [text.trailingAnchor constraintEqualToAnchor:textViewport.contentLayoutGuide.trailingAnchor],
    [text.topAnchor constraintEqualToAnchor:textViewport.contentLayoutGuide.topAnchor],
    [text.bottomAnchor constraintEqualToAnchor:textViewport.contentLayoutGuide.bottomAnchor],
    [text.widthAnchor constraintEqualToConstant:ceil(MAX(title.intrinsicContentSize.width, sub.intrinsicContentSize.width))],
    [textViewport.heightAnchor constraintEqualToAnchor:text.heightAnchor],
    naturalWidth,
  ]];
  [iconView setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [iconView setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UIButtonConfiguration* c = [UIButtonConfiguration filledButtonConfiguration];
  c.attributedTitle = [[NSAttributedString alloc] initWithString:@"Dismiss" attributes:@{NSFontAttributeName : bold}];
  c.baseBackgroundColor = [UIColor colorWithWhite:1 alpha:0.2];
  c.baseForegroundColor = UIColor.whiteColor;
  c.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  c.contentInsets = NSDirectionalEdgeInsetsMake(4, 14, 4, 14);
  UIButton* dismiss = [UIButton buttonWithConfiguration:c primaryAction:nil];
  [dismiss setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [dismiss setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  __weak PSGame* weakSelf = self;
  [dismiss addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf dismissHeatWarning]; }]
      forControlEvents:UIControlEventTouchUpInside];
  UIStackView* content = [[UIStackView alloc] initWithArrangedSubviews:@[ iconView, textViewport, dismiss ]];
  content.alignment = UIStackViewAlignmentCenter;
  content.spacing = 20;
  UIView* box = PSMessageBox(content, UIEdgeInsetsMake(10, 14, 10, 12), kHeatOpacity);
  [self.view addSubview:box];
  [NSLayoutConstraint activateConstraints:@[
    [box.centerXAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.centerXAnchor],
    [box.bottomAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.bottomAnchor constant:-12],
    [box.widthAnchor constraintLessThanOrEqualToAnchor:self.view.safeAreaLayoutGuide.widthAnchor constant:-24],
  ]];
  _heatWarning = box;
  box.alpha = 0;
  [UIView animateWithDuration:0.2 animations:^{ box.alpha = 1; }];
  PS_INFO("perf", "heat warning shown (thermal state %s)", ThermalName().UTF8String);
}

- (void)dismissHeatWarning {
  UIView* box = _heatWarning;
  if (!box) return;
  _heatWarning = nil;
  _heatDismissed = YES;
  box.userInteractionEnabled = NO;
  PS_INFO("perf", "heat warning dismissed");
  [UIView animateWithDuration:0.2
      animations:^{
        box.alpha = 0;
      }
      completion:^(BOOL) { [box removeFromSuperview]; }];
}

- (void)hideQuitNotice {
  [_quitNotice removeFromSuperview];
  _quitNotice = nil;
  _quitProgress = nil;
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [self setNeedsUpdateOfHomeIndicatorAutoHidden];
  UIViewController* root = self.view.window.rootViewController;  // (the launcher: it answers for this screen)
  [root setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [root setNeedsUpdateOfHomeIndicatorAutoHidden];
  if (@available(iOS 16.0, *)) {
    [self setNeedsUpdateOfSupportedInterfaceOrientations];
    UIWindowSceneGeometryPreferencesIOS* p =
        [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
    [self.view.window.windowScene requestGeometryUpdateWithPreferences:p errorHandler:nil];
  }
  if (_start) return;
  _start = NSDate.date;
  _profile = ps::ActiveProfile(PSStd(PSSaveDir()));
  UIApplication.sharedApplication.idleTimerDisabled = YES;
  _overlay = [[PSPerfOverlay alloc] initInView:self.view];
  __weak PSGame* weakMenuSelf = self;
  _menu = [[PSGameMenu alloc] initInView:self.view apply:^(NSString* what) { [weakMenuSelf applyLive:what]; }];
  _overlay.clearOf = _menu.gear;
  // The messages at the top middle, stacked so they never cover each other.
  _toasts = [UIStackView new];
  _toasts.axis = UILayoutConstraintAxisVertical;
  _toasts.alignment = UIStackViewAlignmentCenter;
  _toasts.spacing = 8;
  _toasts.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:_toasts];
  [NSLayoutConstraint activateConstraints:@[
    [_toasts.topAnchor constraintEqualToAnchor:self.view.topAnchor constant:10],
    [_toasts.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
    [_toasts.widthAnchor constraintLessThanOrEqualToAnchor:self.view.widthAnchor constant:-40],
  ]];
  _shownFrames = gpu::GetMetalStats().frames;  // counts on from an earlier session
  _sessionFrames0 = _shownFrames;
  _queue = dispatch_queue_create("ps.game", DISPATCH_QUEUE_SERIAL);
  _observers = [NSMutableArray array];
  PSSettings* settings = PSSettings.shared;
  ApplyDeadzones();
  g_rumbleScale = settings.rumble ? float(settings.rumbleStrength) : 0.f;
  ApplyTouchSettings();
  GivePads(PadsTo::Game);
  rt::InputSetProvider(PadProvider);
  for (GCController* c in GCController.controllers) WatchController(c);
  RefreshPads();
  rt::InputSetRumbleSink(RumbleSink);
  [self startGyro];
  for (GCController* c in GCController.controllers)
    LogController("controller", c);
  [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:GCControllerDidConnectNotification
                                                                         object:nil queue:nil
                                                                     usingBlock:^(NSNotification* n) {
    GCController* c = n.object;
    LogController("controller connected", c);
    WatchController(c);
    RefreshPads();
  }]];
  [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:GCControllerDidDisconnectNotification
                                                                         object:nil queue:nil
                                                                     usingBlock:^(NSNotification* n) {
    GCController* c = n.object;
    PS_LOG("input", "controller disconnected: %s", c.vendorName.UTF8String ?: "unnamed");
    for (PSRumbleMotor* m in [g_rumbleMotors objectForKey:c]) [m stop];
    [g_rumbleMotors removeObjectForKey:c];
    RefreshPads();
  }]];
  __weak PSGame* weakSelf = self;
  PS_INFO("perf", "thermal state: %s", ThermalName().UTF8String);
  UIDevice.currentDevice.batteryMonitoringEnabled = YES;  // (or it reports no level and no charging state)
  PS_INFO("perf", "device: %s", DeviceConditions(nil).c_str());
  [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:NSProcessInfoThermalStateDidChangeNotification
                                                                         object:nil queue:NSOperationQueue.mainQueue
                                                                     usingBlock:^(NSNotification* n) {
    PS_INFO("perf", "thermal state: %s", ThermalName().UTF8String);
    [weakSelf applyFrameRate];
    [weakSelf checkHeat];
  }]];
  // The Performance tab's battery caps (50% and 20%, while not charging).
  for (NSNotificationName name in @[ UIDeviceBatteryLevelDidChangeNotification, UIDeviceBatteryStateDidChangeNotification ])
    [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:name
                                                                           object:nil
                                                                            queue:NSOperationQueue.mainQueue
                                                                       usingBlock:^(NSNotification* n) {
      [weakSelf applyFrameRate];
    }]];
  // Background pause: the app (or its scene) leaves the foreground when the
  // player pulls up to the home screen, switches apps, opens Control Center
  // or takes a call. Both notifications of each kind may arrive: pause and
  // resume ignore repeats.
  for (NSNotificationName name in @[ UIApplicationWillResignActiveNotification, UISceneWillDeactivateNotification ])
    [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:name
                                                                           object:nil
                                                                            queue:NSOperationQueue.mainQueue
                                                                       usingBlock:^(NSNotification* n) {
      [weakSelf pauseGame];
    }]];
  // Debug: a screenshot marks a moment in the log (what flickers is told in lines of its own).
  [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:UIApplicationUserDidTakeScreenshotNotification
                                                                        object:nil
                                                                         queue:nil
                                                                    usingBlock:^(NSNotification*) {
                                                                      PS_DEBUG("app", "screenshot taken: %s", rt::WhereNow().c_str());
                                                                    }]];
  for (NSNotificationName name in @[ UIApplicationDidBecomeActiveNotification, UISceneDidActivateNotification ])
    [_observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:name
                                                                           object:nil
                                                                            queue:NSOperationQueue.mainQueue
                                                                       usingBlock:^(NSNotification* n) {
      [weakSelf resumeGame];
    }]];
  _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
  [self applyFrameRate];
  [self checkHeat];
  [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
  PS_LOG("game", "session start: %s (DLC packages: %lu)", _isoPath.fileSystemRepresentation, (unsigned long)_dlc);

  NSString* iso = _isoPath;
  dispatch_async(_queue, ^{
    NSString* text = [self mountIso:iso];
    if (text) {
      dispatch_async(dispatch_get_main_queue(), ^{
        self->_status.text = text;
        self->_status.hidden = NO;
      });
      return;
    }
    // Pipelines the game made in earlier sessions, before it starts.
    // Kept in Documents/cache (pipelines.bin, .metalar, .stamp), which the
    // game also sees as its cache drive.
    NSFileManager* fm = NSFileManager.defaultManager;
    NSString* pipeDir = [PSRoot() stringByAppendingPathComponent:@"cache"];
    [fm createDirectoryAtPath:pipeDir withIntermediateDirectories:YES attributes:nil error:nil];
    {  // (0.0.7 kept them in Application Support/pipelines: the record moves over once)
      NSString* support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
      NSString* oldDir = [support stringByAppendingPathComponent:@"pipelines"];
      NSString* oldRec = [oldDir stringByAppendingPathComponent:@"pipelines.bin"];
      NSString* newRec = [pipeDir stringByAppendingPathComponent:@"pipelines.bin"];
      if ([fm fileExistsAtPath:oldRec] && ![fm fileExistsAtPath:newRec]) {
        NSError* moveErr = nil;
        if ([fm moveItemAtPath:oldRec toPath:newRec error:&moveErr])
          PS_LOG("metal", "prebuild: pipeline record moved to %s", newRec.fileSystemRepresentation);
        else
          PS_LOG("metal", "prebuild: pipeline record not moved: %s", moveErr.localizedDescription.UTF8String);
      }
      if ([fm fileExistsAtPath:oldDir]) [fm removeItemAtPath:oldDir error:nil];  // (its archive was never written)
    }
    __weak PSGame* weakSelf = self;
    PSSettings* settings = PSSettings.shared;
    gpu::MetalOptions metal;
    metal.resolutionScale = float(settings.drawnScale / 100);  // (percent of the game's 1280x720)
    metal.metalFx = settings.upscales;
    metal.outputScale = float(settings.renderScale) / 100.f;
    metal.widthFactor = float(PSSettings.fillWidthFactor);  // (Aspect Ratio "fill": the screen's shape, drawn wider)
    metal.aa = RendererAA(settings.usedAntiAliasing);
    metal.anisotropy = uint32_t(std::max(1, settings.anisotropicFiltering.intValue));  // ("off": 1)
    metal.extendMipmaps = settings.extendMipmaps;
    metal.shadowScale = ShadowScale(settings);
    metal.reflectionScale = float(settings.reflectionScale) / 100.f;
    metal.frameBuffer = settings.frameBuffer;
    metal.tripleBuffer = settings.frameBuffer && settings.tripleBuffer;
    metal.holdLate = settings.holdLateFrames;
    {
      const ModSetup m = ReadMods(settings, nullptr);
      metal.look = m.look, metal.lookTable = m.lookTable;
    }
    NSString* shipped = [NSBundle.mainBundle pathForResource:@"pipelines" ofType:@"bin"];
    gpu::PrebuildMetalPipelines(PSStd(pipeDir), shipped ? PSStd(shipped) : std::string(), metal.aa, [weakSelf](uint32_t done, uint32_t total, bool loading) {
      PSGame* me = weakSelf;
      if (!me) return;
      me->_loadProgress = (uint64_t(done) << 33) | (uint64_t(total) << 1) | (loading ? 1 : 0);
      if (me->_loadQueued.exchange(true)) return;  // (one update queued at a time)
      dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf updateLoadScreen]; });
    });
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf hideLoadScreen]; });
    if (self->_quitting) return;

    std::string err;
    PSSettings* st = PSSettings.shared;
    // The start message. With the startup videos skipped the game starts behind it, and it goes once the Start
    // screen is there; else it comes first, and the game waits for it (below).
    __block dispatch_semaphore_t gone = nil;
    dispatch_sync(dispatch_get_main_queue(), ^{
      if (self->_quitting) return;
      [self showStartMessage:st.skipStartupVideos ? rt::Startup::StartScreen : rt::Startup::Loading];
      if (!st.skipStartupVideos) gone = self->_startGone = dispatch_semaphore_create(0);
    });
    rt::GpuSetEfficientUpTo(uint32_t(st.performance.ecoresUpTo));
    rt::SetShadows(st.shadowQuality > 0);
    rt::SetAppliedTitleUpdateDir(PSStd(PSAppliedTuDir()));
    rt::SetMotionBlur(st.motionBlur);
    rt::SetMovieSkips(st.skipStartupVideos, st.skipCareerVideos);
    rt::SetSkipStartScreen(st.skipStartScreen);
    rt::SetFreeRoamMusic(st.freeRoamMusic, st.musicCard);
    {  // Mods
      if ([st.usedOverhaul isEqualToString:@"exposed"]) PSApplyExposedOptions(iso, NO);
      const ModSetup m = self->_mods = ReadMods(st, nullptr);
      rt::SetModFiles(m.files, m.without);
      rt::SetMods(m.choice, m.data);
      rt::SetColourTables(m.colourTables, m.visuals);
      rt::SetMwPhysics(st.mwPhysics, [st modOptionOn:@"mwRivals"], [st modOptionOn:@"mwPolice"], [st modOptionOn:@"mwRevLimiter"]);
      rt::SetProStreet(st.usesProStreet, PSStd([PSSettings modFile:@"prostreet.dat"] ?: @""), ProStreetProfile(st));
      g_noobsHandling = [[st modOption:@"proStreetProfile"] isEqualToString:@"noob"];
      ApplyProStreetOptions(st);
      rt::SetHdTextures(m.packs, m.choice.overhaul != rt::Overhaul::Off);
      rt::SetCarLights(m.lights), rt::SetDayCycle(m.cycle), rt::SetAlwaysNight(m.night), rt::SetLampLight(m.lampLight), rt::CarLightsReset();
      rt::NightLightsReset(), rt::SetNightLights(m.real);
      rt::SetKitHeights(m.choice.overhaul == rt::Overhaul::Exposed), rt::SetCentredCamera(m.choice.overhaul == rt::Overhaul::Exposed);
    }
    PSApplyDriveBinds();  // Remapped driving controls (Controls tab, "Remap Controls")
    {  // Cheats
      rt::CheatChoice cheats;
      ReadCheatSwitches(st, cheats);
      rt::SetCheats(cheats);
      const BOOL mine = !self->_profile.folder.empty() && [st.setCashProfile isEqualToString:PSNS(self->_profile.folder)];
      rt::SetCashOnce(mine ? int32_t(st.setCash) : -1);
    }
    {  // Aspect Ratio: "fill" widens the game's view to the screen's shape
      CGSize px = UIScreen.mainScreen.nativeBounds.size;
      double screen = std::max(px.width, px.height) / std::max(1.0, double(std::min(px.width, px.height)));
      rt::SetAspectFill([st.aspectRatio isEqualToString:@"fill"] ? screen : 0);
    }
    {  // Who plays: the launcher's active profile, with its own saves
      const ps::Profile& active = self->_profile;
      rt::Profile who;
      if (!active.folder.empty()) who.gamertag = active.name, who.xuid = active.xuid, who.saveDir = active.dir;
      rt::SetProfile(who);
    }
    if (gone) dispatch_semaphore_wait(gone, DISPATCH_TIME_FOREVER);  // (also signalled when quitting)
    if (self->_quitting) return;
    bool ok = rt::Boot(PSStd(iso), PSStd(PSRoot()), &err);
    if (!ok) PS_LOG("game", "boot failed: %s", err.c_str());
    if (ok) {
      PSAudioStart();
      __block void* layer = nullptr;
      dispatch_sync(dispatch_get_main_queue(), ^{ layer = (__bridge void*)self->_metal.layer; });
      self->_renderer = gpu::CreateMetalRenderer(gpu::Memory{rt::g_base}, layer, metal);
      rt::GpuSetRenderer(self->_renderer);
      self->_running = YES;  // read by the stop, which runs after this on the same queue
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_quitting) return;
      if (!ok) {
        [self removeStartMessage];
        self->_status.text = [NSString stringWithFormat:@"The game could not start: %@", PSNS(err)];
        self->_status.hidden = NO;
      }
    });
  });
}

// Mounts the disc and checks the files the game needs first.
- (NSString*)mountIso:(NSString*)path {
  std::string err;
  auto img = ps::XdvdfsImage::Open(PSStd(path), &err);
  if (!img) {
    PS_LOG("game", "ISO mount failed: %s", err.c_str());
    return [NSString stringWithFormat:@"Could not mount the ISO: %@", PSNS(err)];
  }
  ps::XdvdfsImage::Entry xex;
  if (!img->Find("default.xex", &xex)) return @"default.xex is missing from the disc.";
  std::vector<uint8_t> hdr(std::min<uint32_t>(xex.size, 0x10000));
  img->Read(xex, 0, hdr.data(), hdr.size());
  uint32_t tid = 0, mid = 0, region = 0, ep = 0, base = 0;
  ps::ParseXexIds(hdr.data(), hdr.size(), &tid, &mid, &region, &ep, &base);

  // Count every file on the disc (also exercises the directory reader).
  size_t files = 0, dirs = 0;
  uint64_t bytes = 0;
  std::vector<ps::XdvdfsImage::Entry> stack{img->Root()};
  while (!stack.empty()) {
    auto d = stack.back();
    stack.pop_back();
    for (const auto& e : img->List(d)) {
      if (e.isDir()) { dirs++; stack.push_back(e); }
      else { files++; bytes += e.size; }
    }
  }
  const char* required[] = {"Movies/ea_bumper_english_ntsc.vp6", "Movies/attract_english_ntsc.vp6", "NFS"};
  int missing = 0;
  for (const char* r : required) {
    ps::XdvdfsImage::Entry e;
    if (!img->Find(r, &e)) {
      PS_LOG("game", "missing on disc: %s", r);
      missing++;
    }
  }
  PS_LOG("game", "ISO mounted at 0x%llx: default.xex %u bytes, title %08X media %08X entry %08X base %08X; %zu files, %zu dirs, %llu bytes; %d required missing",
         (unsigned long long)img->partitionBase(), xex.size, tid, mid, ep, base, files, dirs,
         (unsigned long long)bytes, missing);
  if (missing) return @"Some required game files are missing from the ISO.";
  return nil;  // ready to boot
}

// The Frame Rate setting: the game's swaps are paced to it, and the screen
// refreshes at a rate it divides (120 fps: 120 Hz; 80 fps: 80 Hz; 48 fps: 48 Hz, with Match
// Screen Refresh Rate). The Performance tab's caps (0.1.3) lower it: heat (Fair;
// Serious and Critical), battery (50% and 20% or less, while not charging) and
// menus (no race driven). Each holds from its point on: at Serious the Fair cap
// counts too, at 20% the 50% one. The lowest wins.
- (void)applyFrameRate {
  if (!_link || _quitting) return;
  PSSettings* st = PSSettings.shared;
  const PSPerformance perf = st.performance;
  const NSInteger limit = PSSettings.screenIs120Hz || [PSSettings frameRateSuits60Hz:st.frameRate] ? st.frameRate : 60;
  NSInteger fps = limit;
  NSString* why = nil;
  auto cap = [&](NSInteger to, NSString* reason) {
    if (to > 0 && to < fps) fps = to, why = reason;
  };
  const NSProcessInfoThermalState heat = NSProcessInfo.processInfo.thermalState;
  if (heat >= NSProcessInfoThermalStateFair) cap(perf.fairCap, @"Fair Temp.");
  if (heat >= NSProcessInfoThermalStateSerious) cap(perf.seriousCap, @"Serious Temp.");
  _heatCap = why ? fps : 0;
  UIDevice* dev = UIDevice.currentDevice;
  const float battery = dev.batteryLevel;  // (-1: not known)
  if (dev.batteryState == UIDeviceBatteryStateUnplugged && battery >= 0) {
    if (battery <= 0.505f) cap(perf.battery50Cap, @"50% Battery");
    if (battery <= 0.205f) cap(perf.battery20Cap, @"20% Battery");
  }
  if (perf.menus30 && !_driving) cap(30, @"Menus");
  if (!PSSettings.screenIs120Hz && fps == 48) fps = 30;  // (48 fps needs a 120 Hz screen to be even)
  if (_heatCap && _heatCap != fps) _heatCap = fps;  // (heat still holds it there, with a lower cap on top)
  NSString* shown = why ? [NSString stringWithFormat:@"%ld (%@)", (long)fps, why] : [NSString stringWithFormat:@"%ld", (long)fps];
  if (![shown isEqualToString:_frameRateNote]) {
    _frameRateNote = shown;
    g_frameRateShown = shown;
    PS_INFO("perf", "frame rate: %ld fps (limit %ld%s%s, preset %s)", (long)fps, (long)limit, why ? "; capped by " : "",
            why ? why.UTF8String : "", st.performancePreset.UTF8String);
    [_menu refreshIfOpen];
  }
  rt::GpuSetFrameRate(uint32_t(fps));
  // Match Screen Refresh Rate: iOS may run the screen as slowly as is asked for
  // here, but picks the rate itself, from 240 divided by a whole number (seen:
  // 120, 80, 60, 48, 30). It never gave 40 (b21 to 0.1.1, asked three ways: it
  // ran at 60, 33 and 17 ms frames by turns), so the 40 fps limit became 48
  // (0.1.2). Whether 48 Hz is given is watched and logged (judgeMatch).
  _matchedRefresh = PSSettings.shared.matchRefresh && PSSettings.screenIs120Hz && (fps == 30 || fps == 48);
  _matchStart = 0;
  const int askedHz = _askedHz;
  _askedHz = _matchedRefresh ? int(fps) : -int(fps);  // (below 0: not matched)
  if (_askedHz == 48) {
    // Asked for first thing, 48 Hz is given; at 60 when the heat cap came it wasn't, both times (0.1.1, 0.1.1-1).
    if (askedHz != 48) [self askFor48:askedHz ? 1 : 0];
    return;
  }
  _askSerial++;
  if (_matchedRefresh && fps == 30) _link.preferredFrameRateRange = CAFrameRateRangeMake(30, 30, 30);
  else if (fps == 48 || fps == 120) _link.preferredFrameRateRange = CAFrameRateRangeMake(80, 120, 120);
  else if (fps == 60) _link.preferredFrameRateRange = CAFrameRateRangeMake(60, 60, 60);
  else if (fps == 80) _link.preferredFrameRateRange = CAFrameRateRangeMake(80, 80, 80);  // (no other rate shows it evenly; 0.1.1 was given it)
  else _link.preferredFrameRateRange = CAFrameRateRangeMake(30, 60, 60);
}

// Asks for 48 Hz: 0 as it is, 1 after a second at 120 (ProStreet's screen went from 120 to 48), 2 with a new
// display link, 3 after a second at 30. judgeMatch goes on to the next way when one isn't given.
- (void)askFor48:(int)way {
  static const char* const kWays[] = {"as it is", "after 1 s at 120 Hz", "with a new display link", "after 1 s at 30 Hz"};
  _askWay = way;
  const int serial = ++_askSerial;
  _matchStep = _matchUnevenWindows = 0;
  _matchStart = 0;
  PS_LOG("perf", "screen rate: asking for 48 Hz, %s", kWays[way]);
  const CAFrameRateRange want = CAFrameRateRangeMake(48, 48, 48);
  if (way == 2) {
    [_link invalidate];
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
    _link.preferredFrameRateRange = want;
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    return;
  }
  if (way == 0) {
    _link.preferredFrameRateRange = want;
    return;
  }
  _link.preferredFrameRateRange = way == 1 ? CAFrameRateRangeMake(120, 120, 120) : CAFrameRateRangeMake(30, 30, 30);
  __weak PSGame* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    PSGame* me = weakSelf;
    if (!me || me->_quitting || !me->_link || me->_askSerial != serial) return;  // (another rate since)
    me->_link.preferredFrameRateRange = want;
    me->_matchUnevenWindows = 0;
    me->_matchStart = 0;
  });
}

// Match Screen Refresh Rate at 48 fps, and 80 fps: whether the frames come evenly, in
// windows of 4 s, logged once (two in a row the same). No other rate shows them evenly
// (60, 80 and 120 Hz don't divide by 48, nor 60 and 120 by 80), so it stays asked for.
- (void)judgeMatch:(const gpu::MetalPresentStats&)st at:(CFTimeInterval)now {
  const uint32_t fps = rt::GpuFrameRate();
  if (!(fps == 80 || (_matchedRefresh && fps == 48)) || _matchStep >= 1 || _paused) {
    _matchStart = 0;
    return;
  }
  const uint64_t even = st.paceEven, uneven = st.paceLonger + st.paceShorter;
  _matchTicks++;
  const double secs = now - _matchStart;
  if (_matchStart > 0 && secs < 4) return;
  const uint64_t e = even - _matchEven, u = uneven - _matchUneven;
  const bool whole = _matchStart > 0 && secs < 6 && e + u >= 100;  // (not over a pause or a load)
  const double hz = secs > 0 ? _matchTicks / secs : 0;
  _matchStart = now, _matchTicks = 0, _matchEven = even, _matchUneven = uneven;
  if (!whole) return;
  // (_matchUnevenWindows: +n for n even windows in a row, -n uneven)
  const bool isEven = e >= u;
  _matchUnevenWindows = isEven ? std::max(_matchUnevenWindows, 0) + 1 : std::min(_matchUnevenWindows, 0) - 1;
  if (std::abs(_matchUnevenWindows) < 2) return;
  PS_LOG("perf", "screen rate: asked for %u Hz, the display link ran at %.0f Hz and %.0f%% of frames were even%s", fps, hz,
         100.0 * e / (e + u), isEven ? "" : ": iOS doesn't give that here");
  _matchStep = 1;
  if (!isEven && fps == 48 && _askWay < 3) {  // (after this call: the link it came from may go)
    const int serial = _askSerial, way = _askWay + 1;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!self->_quitting && self->_link && self->_askSerial == serial) [self askFor48:way];
    });
  }
}

// The in-game menu changed a setting: it takes effect from the next frame.
- (void)applyLive:(NSString*)what {
  PSSettings* st = PSSettings.shared;
  PS_LOG("game", "in-game menu: %s", what.UTF8String);
  if ([what isEqualToString:@"quit"]) {
    [self askQuit];
  } else if ([what isEqualToString:@"fps"] || [what isEqualToString:@"refresh"]) {
    _matchStep = _matchUnevenWindows = 0;
    [self applyFrameRate];
  } else if ([what isEqualToString:@"opacity"]) {
    [_overlay applyBackgroundOpacity];
  } else if ([what isEqualToString:@"overlay"]) {  // shown afresh, under the menu
    [_overlay stop];
    _overlay = [[PSPerfOverlay alloc] initInView:self.view below:_menu.gear];
    _overlay.clearOf = _menu.gear;
  } else if ([what isEqualToString:@"pacing"]) {
    gpu::SetLivePacing(st.frameBuffer, st.frameBuffer && st.tripleBuffer, st.holdLateFrames);
  } else if ([what isEqualToString:@"aniso"]) {
    gpu::SetLiveAnisotropy(uint32_t(std::max(1, st.anisotropicFiltering.intValue)));
  } else if ([what isEqualToString:@"upscaling"]) {
    gpu::SetLiveUpscaling(st.upscales, float(st.drawnScale / 100));
    gpu::SetLiveAntiAliasing(RendererAA(st.usedAntiAliasing));  // (Bilinear and TAA go off with it, and come back)
    [_overlay readSizes];
  } else if ([what isEqualToString:@"aa"]) {
    gpu::SetLiveAntiAliasing(RendererAA(st.usedAntiAliasing));
  } else if ([what isEqualToString:@"motionBlur"]) {
    rt::SetMotionBlur(st.motionBlur);
  } else if ([what isEqualToString:@"mipmaps"]) {
    gpu::SetLiveMipmaps(st.extendMipmaps);
  } else if ([what isEqualToString:@"reflections"]) {
    gpu::SetLiveReflectionScale(float(st.reflectionScale) / 100.f);
  } else if ([what isEqualToString:@"shadows"]) {
    rt::SetShadows(st.shadowQuality > 0);
    gpu::SetLiveShadowScale(ShadowScale(st));
  } else if ([what isEqualToString:@"gyro"]) {  // on or off
    [self stopGyro];
    [self startGyro];
  } else if ([what isEqualToString:@"remap"]) {
    [self showRemap];
  } else if ([what isEqualToString:@"rumble"]) {
    ApplyRumbleSettings();
  } else if ([what isEqualToString:@"deadzone"]) {
    ApplyDeadzones();
  } else if ([what isEqualToString:@"touch"]) {
    [_touch settingsChanged];
    ApplyTouchSettings();
  } else if ([what isEqualToString:@"gyroTune"]) {
    [self tuneGyro];
  } else if ([what isEqualToString:@"cheats"]) {
    rt::CheatChoice cheats;
    ReadCheatSwitches(st, cheats);
    rt::ChangeCheats(cheats);
  } else if ([what isEqualToString:@"music"]) {
    rt::SetFreeRoamMusic(st.freeRoamMusic, st.musicCard);
  } else if ([what isEqualToString:@"proStreet"]) {
    ApplyProStreetOptions(st);
  } else if ([what isEqualToString:@"mods"]) {
    [self changeMods];
  }
}

// Another choice of the overhaul's options. Undercover Exposed's are made anew first, from its files.
- (void)changeMods {
  if (!_modQueue) _modQueue = dispatch_queue_create("mods", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
  const uint32_t serial = ++_modSerial;
  __weak PSGame* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150 * NSEC_PER_MSEC), _modQueue, ^{
    PSGame* me = weakSelf;
    if (!me || me->_quitting || me->_modSerial != serial) return;  // (tapped again since)
    if (me->_mods.choice.overhaul == rt::Overhaul::Exposed) PSApplyExposedOptions(me->_isoPath, YES);
    const ModSetup m = ReadMods(PSSettings.shared, &me->_mods);
    if (me->_quitting) return;
    gpu::SetLiveLook(m.look, m.lookTable);
    rt::ChangeMods(m.choice, m.data, m.packs, m.visuals);
    rt::SetCarLights(m.lights), rt::SetDayCycle(m.cycle), rt::SetAlwaysNight(m.night), rt::SetLampLight(m.lampLight);
    rt::SetNightLights(m.real);
  });
}

// Remap Controls from the in-game menu: the launcher's own sheet. A car that is driven goes to the
// game's pause menu and is still there after it. The controller is the sheet's meanwhile (PSPadNav, as in the
// launcher), not the game's.
- (void)showRemap {
  if (!_running || _quitting || self.presentedViewController) return;
  rt::HoldRacePaused(true);
  [_touch releaseAll];
  [_menuTouch releaseAll];
  GivePads(PadsTo::App);
  PSSheet* sheet = PSRemapSheet();
  __weak PSGame* weakSelf = self;
  sheet.closed = ^{ [weakSelf remapClosed]; };
  [self presentViewController:sheet animated:YES completion:nil];
  _remapPad = [[PSPadNav alloc] initWithRoot:self];
  [_remapPad start];
}

- (void)remapClosed {
  [_remapPad stop];
  _remapPad = nil;
  rt::HoldRacePaused(false);
  GivePads(PadsTo::GameOnceLetGo);
}

- (void)tick:(CADisplayLink*)l {
  if (rt::CashWasSet()) {  // (Set Cash: once)
    PSSettings.shared.setCash = -1;
    PSSettings.shared.setCashProfile = @"";
    [PSSettings.shared save];
  }
  // The menus' 30 fps cap: on 1 s after the race stops being driven (a moment between
  // screens doesn't count), off as soon as it is driven again.
  if (const BOOL driving = rt::Driving(); driving != _driving) {
    if (_drivingSince == 0) _drivingSince = l.timestamp;
    if (driving || l.timestamp - _drivingSince >= 1.0) {
      _driving = driving;
      _drivingSince = 0;
      if (PSSettings.shared.performance.menus30) [self applyFrameRate];
    }
  } else {
    _drivingSince = 0;
  }
  // The grid frames are timed on is the panel's finest, however rarely this
  // link is called (Match Screen Refresh Rate: each 25 or 33 ms); at 80 Hz it
  // is that rate's own.
  double refresh = l.duration;
  const double step = l.targetTimestamp - l.timestamp;
  if ((_matchedRefresh || rt::GpuFrameRate() == 80) && step > 0.0115 && step < 0.0135)
    refresh = 1.0 / 80;
  else if (_matchedRefresh && step > 0.02)
    refresh = 1.0 / (NSProcessInfo.processInfo.lowPowerModeEnabled ? 60 : std::max<NSInteger>(60, UIScreen.mainScreen.maximumFramesPerSecond));
  gpu::SetDisplayTiming(l.timestamp, refresh);  // (frame pacing lines frames up with the screen's refreshes)
  {  // the guest's vblanks keep in step with the screen (same refresh, on the runtime's clock)
    double steady = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    rt::GpuSetDisplayVsync(l.timestamp + (steady - CACurrentMediaTime()), refresh);
  }
  // Hold Select + Start for 3 seconds to quit to the launcher (no confirmation).
  if (PollControllers(false) && !_remapPad) {
    CFTimeInterval now = CACurrentMediaTime();
    if (_holdStart == 0) {
      _holdStart = now;
      [self showQuitNotice];
    }
    float p = (float)((now - _holdStart) / 3.0);
    [_quitProgress setProgress:std::min(p, 1.f) animated:NO];
    if (p >= 1) {
      [self quit];
      return;
    }
  } else if (_holdStart != 0) {
    _holdStart = 0;
    [self hideQuitNotice];
  }
  // The overlay counts frames the game presented, not display refreshes.
  gpu::MetalPresentStats st = gpu::GetMetalStats();
  if (st.frames != _shownFrames) {
    if (!_firstFrame) _status.hidden = YES;
    _firstFrame = YES;
    // (several since the last call, when the link runs as slowly as the game)
    for (uint64_t n = std::min<uint64_t>(st.frames - _shownFrames, 4); n; n--)
      [_overlay frameRendered:l.targetTimestamp - l.timestamp];
    _shownFrames = st.frames;
  }
  [self startMessageTick:_lastTick > 0 ? l.timestamp - _lastTick : 0 frames:st.frames];
  _lastTick = l.timestamp;
  if (_firstFrame && !_quitting && !_startMessage && !_menu.available) [self showGear];
  if (_running) [self judgeMatch:st at:l.timestamp];
  if (_running && !_quitting) [_keyboard tickWithPad:PadConnected()];
  if (_running && !_quitting) {
    [_touch tick];
    _menuTouch.userInteractionEnabled = YES;
    [_menuTouch tick:!_touch.shown && !_startMessage];
    [_menu placeGear:_touch.gearCenter size:_touch.gearSize];
    _touch.dimmed = _menu.dimmed;  // (Pause, Change View and Reset Car, with the gear)
    if (_rollBar) {
      const CGFloat over = _touch.shown ? std::min<CGFloat>(-10, _touch.lookBackTop - 6 - CGRectGetMaxY(self.view.safeAreaLayoutGuide.layoutFrame)) : -10;
      if (std::fabs(_rollBottom.constant - over) > 0.5) _rollBottom.constant = over;
    }
  }
  if (_rollBar) {  // (only in a race, and not under the in-game menu's pages)
    _rollBar.hidden = !(PSSettings.shared.gyroRollOverlay && rt::Driving());
    if (!_rollBar.hidden) _rollBar.value = g_gyroShown.load();
  }
  if (_gyroQueue) {  // (the phone turned over: level is the other way)
    const UIInterfaceOrientation o = self.view.window.windowScene.interfaceOrientation;
    if (o != _gyroLandscape) {
      _gyroLandscape = o;
      [PSGyro setLandscape:o];
    }
  }
  if (!_running || ++_ticks % 30) return;
  unsigned long long swaps = rt::GpuSwapCount();
  static const bool dumpThreads = getenv("PS_GPU_DIAGNOSTICS") != nullptr;
  if (dumpThreads && _ticks % 600 == 0) {
    PS_LOG("game", "running %.0fs, %llu swaps, %llu presented, gpu %.2f ms", -_start.timeIntervalSinceNow, swaps,
           (unsigned long long)(st.frames - _sessionFrames0), st.gpuMs);
    rt::DumpThreads();
  }
  if (ps::LogDebug()) [self logPerf:st swaps:swaps];  // (Log Level Debug: its figures are gathered only for it)
}

// Gyro steering (Gyro.h): the phone's steering goes to the game 100 times a second, from a queue of
// its own; the game adds it to the left stick in a race (src/runtime/gyro.h). Max. Rotation and
// Deadzone are read at each reading, so the in-game menu changes them at once.
- (void)startGyro {
  PSSettings* st = PSSettings.shared;
  rt::SetGyroSteering(false, 0);
  g_gyroShown = 0;
  [self tuneGyro];
  if (!st.gyroSteering) return;
  if (!PSGyro.available) {
    PS_LOG("gyro", "steering is on but this device has no gyroscope");
    return;
  }
  _gyroQueue = [NSOperationQueue new];
  _gyroQueue.name = @"ps.gyro";
  _gyroQueue.maxConcurrentOperationCount = 1;
  _gyroQueue.qualityOfService = NSQualityOfServiceUserInteractive;
  _gyroLandscape = self.view.window.windowScene.interfaceOrientation;  // (none yet: tick: gives it)
  [PSGyro startOn:_gyroQueue
        landscape:_gyroLandscape
          reading:^(PSGyroReading r) {
            const float steer = float([PSGyro steering:r.roll maxRotation:g_gyroMax.load() deadzone:g_gyroDeadzone.load()]);
            g_gyroShown = steer;
            rt::SetGyroSteering(true, steer, float([PSGyro cameraRoll:r]));
          }];
  // The roll overlay: a line at the bottom middle, under the menu's gear; shown by tick: in a race.
  _rollBar = [PSGyroRollBar new];
  _rollBar.hidden = YES;
  _rollBar.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view insertSubview:_rollBar belowSubview:_menu.gear];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  _rollBottom = [_rollBar.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-10];
  [NSLayoutConstraint activateConstraints:@[
    [_rollBar.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
    [_rollBar.widthAnchor constraintEqualToAnchor:self.view.widthAnchor multiplier:0.3],
    _rollBottom,
  ]];
  PS_LOG("gyro", "steering on: max rotation %ld, deadzone %.1f, roll overlay %s, camera roll %s, look into corners %s",
         (long)st.gyroMaxRotation, st.gyroDeadzone, st.gyroRollOverlay ? "on" : "off", st.gyroCameraRoll ? "on" : "off",
         st.gyroCameraLook ? "on" : "off");
}

- (void)tuneGyro {  // Max. Rotation, Deadzone and the camera, from the settings
  rt::SetGyroCamera(PSSettings.shared.gyroCameraRoll, PSSettings.shared.gyroCameraLook);
  g_gyroMax = float(PSSettings.shared.gyroMaxRotation);
  g_gyroDeadzone = float(PSSettings.shared.gyroDeadzone);
}

- (void)stopGyro {
  [_rollBar removeFromSuperview];
  _rollBar = nil;
  if (!_gyroQueue) return;
  [PSGyro stop];
  [_gyroQueue cancelAllOperations];
  _gyroQueue = nil;
  rt::SetGyroSteering(false, 0);
}

// Leaving the foreground: no GPU work may be submitted from the background,
// and the game should not see the time away pass. The GPU thread finishes the
// work in flight and holds (rt::PauseGame waits for that, up to 1 s).
- (void)pauseGame {
  if (_paused || _quitting) return;
  _paused = YES;
  [_touch releaseAll];
  [_menuTouch releaseAll];
  PS_LOG("game", "app leaving the foreground: pausing the game");
  // (while still booting there may be no GPU thread to wait for yet: it holds
  // as soon as it starts)
  rt::PauseGame(std::chrono::milliseconds(_running ? 1000 : 50));
  PSAudioPause();
  StopRumble();
}

- (void)resumeGame {
  if (!_paused) return;
  _paused = NO;
  PS_LOG("game", "app back in the foreground: resuming the game");
  PSAudioResume();
  rt::ResumeGame();
  _perfT = 0;  // (the [perf] line restarts its window: the time away is not frame time)
}

// Every 10 s: frame rate, where the time goes (CPU per thread, GPU) and the
// thermal state, for checking headroom.
- (void)logPerf:(const gpu::MetalPresentStats&)st swaps:(uint64_t)swaps {
  CFTimeInterval now = CACurrentMediaTime();
  if (_perfT == 0) {
    _perfT = now;
    _perfCpu = ProcessCpuSeconds();
    _perfSwaps = swaps;
    _perfFrames = st.frames;
    _perfBusyUs = st.gpuBusyUs;
    _perfWaitUs = st.gpuWaitUs;
    _perfWork = st;
    for (uint32_t i = 0; i < gpu::kPhaseCount; i++) _perfPhase[i] = gpu::g_phaseNs[i].load();
    _perfMemWaits = gpu::g_memWaits.load();
    _perfMemWaitsOnGpu = gpu::g_memWaitsOnGpu.load();
    rt::GameTicks(&_perfTicks, &_perfGameFrames);
    rt::GpuWaitReport(0);  // (starts its window)
    rt::GuestThreadCpuReport(0, 0, nullptr);  // (starts its window)
    rt::ObjectWaitReport(0);  // (starts its window)
    return;
  }
  double secs = now - _perfT;
  if (secs < 10) return;
  double cpu = ProcessCpuSeconds();
  uint64_t frames = st.frames - _perfFrames;
  double fps = frames / secs;
  double gpuMs = frames ? (st.gpuBusyUs - _perfBusyUs) / 1000.0 / frames : 0;
  double waitMs = frames ? (st.gpuWaitUs - _perfWaitUs) / 1000.0 / frames : 0;
  double guestTotal = 0;
  std::string threads = rt::GuestThreadCpuReport(secs, 6, &guestTotal);
  double procPct = cpu >= 0 && _perfCpu >= 0 ? 100.0 * (cpu - _perfCpu) / secs : -1;
  uint64_t ticks, tickFrames;
  rt::GameTicks(&ticks, &tickFrames);
  PS_LOG("perf", "%.1f fps (%.1f game frames/s, cap %u), gpu %.1f ms/frame busy, gpu thread waits %.1f ms/frame; "
         "cpu %.0f%% (guest threads %.0f%%: %s); thermal %s; %.0f MiB (Metal %.0f MiB); game speed %.3fx",
         fps, (swaps - _perfSwaps) / secs, rt::GpuFrameRate(), gpuMs, waitMs, procPct, guestTotal, threads.c_str(),
         ThermalName().UTF8String, FootprintMiB(), st.metalBytes / 1048576.0,
         tickFrames > _perfGameFrames ? (ticks - _perfTicks) / 3600.0 / secs : 0.0);
  {  // frame pacing: how evenly frames came on screen (Frame Buffer, Hold frames when late)
    const gpu::MetalPresentStats& p = _perfWork;
    uint64_t even = st.paceEven - p.paceEven, longer = st.paceLonger - p.paceLonger;
    uint64_t shorter = st.paceShorter - p.paceShorter, shown = even + longer + shorter;
    uint64_t lf = st.latencyFrames - p.latencyFrames;
    PSSettings* set = PSSettings.shared;
    PS_LOG("perf", "pacing (frame buffer %s, triple %s, hold %s): %.1f%% of %llu frames even, %llu longer, %llu shorter; "
           "%llu held for the next slot, %llu shown late, %llu slots dropped; handed over to on screen %.1f ms; "
           "controller read to on screen %.1f ms",
           set.frameBuffer ? "on" : "off", set.frameBuffer && set.tripleBuffer ? "on" : "off",
           set.holdLateFrames ? "on" : "off", shown ? 100.0 * even / shown : 0.0, (unsigned long long)shown,
           (unsigned long long)longer, (unsigned long long)shorter, (unsigned long long)(st.paceHeld - p.paceHeld),
           (unsigned long long)(st.paceLate - p.paceLate), (unsigned long long)(st.paceEarly - p.paceEarly),
           lf ? (st.latencyUs - p.latencyUs) / 1000.0 / lf : 0.0,
           st.inputFrames > p.inputFrames ? (st.inputUs - p.inputUs) / 1000.0 / (st.inputFrames - p.inputFrames) : 0.0);
  }
  if (frames) {  // what each frame took on the GPU thread, to see what grows when the frame rate drops
    const gpu::MetalPresentStats& p = _perfWork;
    double n = double(frames);
    PS_LOG("perf", "gpu work a frame: %.0f draws (%.0f indexed; %.1f index buffers converted, %.0f KiB), %.1f passes (%.1f of the 3D view), %.1f resolves (%.1f handed over and %.1f done in their pass, not copied, %.1f of them with the 4x image not stored; %.1f done in a pass unused), clears %.1f on load %.1f drawn %.1f in a pass of their own, depth kept for %.1f draws and %.1f not stored, colour kept for %.1f draws, %.1f command buffers (%.1f syncs: "
           "%.1f texture, %.2f upload arena), %.1f fences without a wait (%.1f held to their pass's end), %.1f texture uploads (%.0f KiB); present %.2f ms (%.2f beside the frame's own work); "
           "GPU clock probe %.3f ms (%llu); %.0f constant uploads (%.0f KiB), texture slots %.0f cached / %.0f looked up, "
           "%.0f binds skipped, %.0f already-bound cache hits/frame; %.2f crop blits avoided/frame; "
           "%.0f memory hashes (%.1f MiB); %.0f state calls skipped; write watch: %.0f hashes "
           "skipped, %.1f write faults, %.1f file reads, %.1f pages protected (%llu read-only now)",
           (st.draws - p.draws) / n, (st.indexedDraws - p.indexedDraws) / n, (st.indexConverts - p.indexConverts) / n,
           (st.indexBytes - p.indexBytes) / n / 1024.0, (st.passes - p.passes) / n, (st.racePasses - p.racePasses) / n, (st.resolves - p.resolves) / n,
           (st.handedOver - p.handedOver) / n, (st.resolvedInPass - p.resolvedInPass) / n, (st.colourUnstored - p.colourUnstored) / n, (st.inPassUnused - p.inPassUnused) / n,
           (st.clearsLoaded - p.clearsLoaded) / n, (st.clearsDrawn - p.clearsDrawn) / n, (st.clearPasses - p.clearPasses) / n,
           (st.depthKept - p.depthKept) / n, (st.depthUnstored - p.depthUnstored) / n, (st.colorKept - p.colorKept) / n,
           (st.commits - p.commits) / n, (st.syncs - p.syncs) / n, (st.texSyncs - p.texSyncs) / n,
           (st.uploadSyncs - p.uploadSyncs) / n, (st.signals - p.signals) / n, (st.heldSignals - p.heldSignals) / n, (st.texUploads - p.texUploads) / n,
           (st.texUploadBytes - p.texUploadBytes) / n / 1024.0, (st.presentUs - p.presentUs) / n / 1000.0,
           (st.presentBesideUs - p.presentBesideUs) / n / 1000.0,
           st.probes > p.probes ? (st.probeNs - p.probeNs) / 1e6 / double(st.probes - p.probes) : 0.0,
           (unsigned long long)(st.probes - p.probes), (st.constUploads - p.constUploads) / n,
           (st.constUploadBytes - p.constUploadBytes) / n / 1024.0,
           (st.texSlotHits - p.texSlotHits) / n, (st.texSlotLookups - p.texSlotLookups) / n,
           (st.texBindsSkipped - p.texBindsSkipped) / n, (st.alreadyBoundCacheHits - p.alreadyBoundCacheHits) / n,
           (st.cropBlitsAvoided - p.cropBlitsAvoided) / n, (st.hashes - p.hashes) / n,
           (st.hashBytes - p.hashBytes) / n / (1024.0 * 1024.0), (st.stateSkips - p.stateSkips) / n,
           (st.watchSkips - p.watchSkips) / n, (st.watchFaults - p.watchFaults) / n,
           (st.watchHostWrites - p.watchHostWrites) / n, (st.watchProtects - p.watchProtects) / n,
           (unsigned long long)st.watchPages);
    PS_LOG("perf", "shadow maps a frame: %.2f drawn in place (given up %llu times; %.2f copies for a filter); world geometry: %.1f draws, %.1f left out whole, "
           "%.0f of %.0f indices drawn (%.0f%%), %.1f draws not judged",
           (st.shadowsInPlace - p.shadowsInPlace) / n, (unsigned long long)st.shadowBreaks, (st.shadowCopies - p.shadowCopies) / n, (st.worldDraws - p.worldDraws) / n,
           (st.worldLeftOut - p.worldLeftOut) / n, (st.worldDrawn - p.worldDrawn) / n, (st.worldIndices - p.worldIndices) / n,
           st.worldIndices > p.worldIndices ? 100.0 * (st.worldDrawn - p.worldDrawn) / (st.worldIndices - p.worldIndices) : 0.0,
           (st.worldUnjudged - p.worldUnjudged) / n);
    if (st.nightLit > p.nightLit || st.nightLost > p.nightLost)
      PS_LOG("perf", "headlights and lamps: lit in %llu of %.0f frames (%llu late, %llu not); a lit frame: %.1f draws for shadows, %.1f maps, %.1f draws without a pipeline yet",
             (unsigned long long)(st.nightLit - p.nightLit), n, (unsigned long long)(st.nightLate - p.nightLate), (unsigned long long)(st.nightLost - p.nightLost),
             (st.nightCasters - p.nightCasters) / std::max<double>(1, st.nightLit - p.nightLit), (st.nightMaps - p.nightMaps) / std::max<double>(1, st.nightLit - p.nightLit),
             (st.nightWaiting - p.nightWaiting) / std::max<double>(1, st.nightLit - p.nightLit));
  }
  uint64_t gameFrames = swaps - _perfSwaps;
  if (gameFrames) {  // where the GPU thread's time went, per game frame
    double ph[gpu::kPhaseCount];
    for (uint32_t i = 0; i < gpu::kPhaseCount; i++) {
      uint64_t v = gpu::g_phaseNs[i].load();
      ph[i] = (v - _perfPhase[i]) / 1e6 / double(gameFrames);
      _perfPhase[i] = v;
    }
    using namespace gpu;
    double work = ph[kPhaseBusy] - ph[kPhasePace] - ph[kPhaseWaitMem];
    double other = work - ph[kPhaseHooks] - ph[kPhaseDraws] - ph[kPhaseResolves] - ph[kPhaseSignals] - ph[kPhaseSwap];
    uint64_t mw = gpu::g_memWaits.load(), mwg = gpu::g_memWaitsOnGpu.load();
    double waits = (mw - _perfMemWaits) / double(gameFrames), waitsGpu = (mwg - _perfMemWaitsOnGpu) / double(gameFrames);
    _perfMemWaits = mw;
    _perfMemWaitsOnGpu = mwg;
    PS_LOG("perf", "gpu thread a frame: %.1f ms working (+ %.1f pacing, %.1f waiting on memory: %.1f waits, "
           "%.1f of them %.1f ms on the GPU's own fences): draws %.1f "
           "(shaders %.1f, textures %.1f, constants %.1f, rest %.1f), resolves %.1f, fences %.1f, swap %.1f "
           "(drawable %.1f), probes %.1f, command parsing %.1f; hashing guest memory %.1f (in textures and resolves)",
           work, ph[kPhasePace], ph[kPhaseWaitMem], waits, waitsGpu, ph[kPhaseWaitGpu], ph[kPhaseDraws], ph[kPhaseShaders], ph[kPhaseTextures],
           ph[kPhaseConstants], ph[kPhaseDraws] - ph[kPhaseShaders] - ph[kPhaseTextures] - ph[kPhaseConstants],
           ph[kPhaseResolves], ph[kPhaseSignals], ph[kPhaseSwap], ph[kPhaseDrawable], ph[kPhaseHooks], other, ph[kPhaseHash]);
  }
  for (const std::string& w : rt::GpuWaitReport(gameFrames)) PS_LOG("perf", "gpu waits on %s", w.c_str());
  PS_LOG("perf", "guest waits: %s", rt::ObjectWaitReport(secs).c_str());
  PS_LOG("perf", "device: %s", DeviceConditions(_link).c_str());
  _perfWork = st;
  _perfTicks = ticks;
  _perfGameFrames = tickFrames;
  _perfT = now;
  _perfCpu = cpu;
  _perfSwaps = swaps;
  _perfFrames = st.frames;
  _perfBusyUs = st.gpuBusyUs;
  _perfWaitUs = st.gpuWaitUs;
}

- (void)quit {
  if (_quitting) return;
  [self resumeGame];  // (a paused game stops too, but audio and clocks are put back first)
  _quitting = YES;
  [_keyboard close];
  [_touch releaseAll];
  [_menuTouch releaseAll];
  _touch.hidden = YES;
  _menuTouch.userInteractionEnabled = NO;
  [_link invalidate];
  _link = nil;
  [_overlay stop];
  _menu.available = NO;
  for (GCController* c in GCController.controllers) UnwatchController(c);
  rt::InputSetRumbleSink(nullptr);
  StopRumble();
  [self stopGyro];
  [self hideQuitNotice];
  [_toasts removeFromSuperview];
  _toasts = nil;
  [_heatWarning removeFromSuperview];
  _heatWarning = nil;
  [self removeStartMessage];
  [_quitAsk removeFromSuperview];
  _quitAsk = nil;
  for (id o in _observers) [NSNotificationCenter.defaultCenter removeObserver:o];
  [_observers removeAllObjects];
  UIApplication.sharedApplication.idleTimerDisabled = NO;
  int64_t secs = (int64_t)-[_start timeIntervalSinceNow];
  ps::AppendPlaySession(_profile, (int64_t)_start.timeIntervalSince1970, secs);
  PS_LOG("game", "session end after %llds", (long long)secs);
  _status.text = @"Quitting…";
  _status.hidden = NO;
  _metal.hidden = YES;
  // After the boot on the same queue: stop the game, then release the renderer.
  dispatch_async(_queue, ^{
    if (self->_running) {
      PSAudioStop();
      gpu::Renderer* r = self->_renderer;
      rt::Shutdown([r] {
        rt::GpuSetRenderer(nullptr);
        if (r) r->WaitIdle();  // no GPU work may read guest memory once it is released
        delete r;
      });
      self->_renderer = nullptr;
      self->_running = NO;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      UIViewController* root = self.view.window.rootViewController;
      [self dismissViewControllerAnimated:YES
                               completion:^{  // (the launcher's own edges and home indicator again)
                                 [root setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
                                 [root setNeedsUpdateOfHomeIndicatorAutoHidden];
                               }];
    });
  });
}
@end
