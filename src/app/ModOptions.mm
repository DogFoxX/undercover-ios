#import "ModOptions.h"

#import "Shared.h"

@implementation PSModRow
@end

// Rows as they are put together.
@interface PSModRowList : NSObject
@property(nonatomic, readonly) NSMutableArray<PSModRow*>* rows;
@end

@implementation PSModRowList
- (instancetype)init {
  if ((self = [super init])) _rows = [NSMutableArray array];
  return self;
}
- (PSModRow*)add:(PSModRowKind)kind title:(NSString*)title help:(NSString*)help name:(NSString*)name {
  PSModRow* r = [PSModRow new];
  r.kind = kind, r.title = title, r.help = help, r.name = name, r.enabled = YES;
  [_rows addObject:r];
  return r;
}
- (void)on:(NSString*)title help:(NSString*)help name:(NSString*)name { [self add:PSModRowSwitch title:title help:help name:name]; }
- (void)part:(NSString*)title help:(NSString*)help name:(NSString*)name {
  [self add:PSModRowSwitch title:title help:help name:name].part = YES;
}
- (void)pick:(NSString*)title name:(NSString*)name names:(NSArray<NSString*>*)names {
  [self add:PSModRowChoice title:title help:nil name:name].names = names;
}
- (void)note:(NSString*)text { [self add:PSModRowNote title:nil help:text name:nil]; }
- (void)get:(PSMod)mod help:(NSString*)help { [self add:PSModRowGet title:nil help:help name:nil].mod = mod; }
- (void)remove:(PSMod)mod { [self add:PSModRowRemove title:nil help:nil name:nil].mod = mod; }
- (void)greyIf:(BOOL)grey {
  if (grey) _rows.lastObject.enabled = NO;
}
- (void)atPlay { _rows.lastObject.atPlay = YES; }  // (rt::ChangeMods leaves it)
@end

BOOL PSOverhaulOn(PSMod* mod) {
  NSString* used = PSSettings.shared.usedOverhaul;
  if ([used isEqualToString:@"off"]) return NO;
  *mod = [used isEqualToString:@"reformed"] ? PSModReformed : [used isEqualToString:@"exposed"] ? PSModExposed : PSModDirectorsCut;
  return YES;
}

// (mw: the mods' own handling has no say while MW Physics is on)
static void DirectorsCut(PSModRowList* r, BOOL mw) {
  [r on:@"Lighting" help:nil name:@"directorsCutLighting"];
  [r on:@"Handling" help:nil name:@"directorsCutHandling"];
  [r greyIf:mw];
  [r on:@"Camera" help:@"The close view" name:@"directorsCutCamera"];
  [r on:@"Police" help:nil name:@"directorsCutPolice"];
  [r on:@"Rival Cars" help:@"Other cars for rivals and bosses" name:@"directorsCutRivals"];
  [r on:@"Rival Speed" help:@"Twice the top speed and acceleration" name:@"directorsCutRivalSpeed"];
  [r on:@"Engine Sounds" help:@"Other engine sounds for some cars" name:@"directorsCutSounds"];
}

static void Reformed(PSModRowList* r, BOOL mw) {
  PSSettings* st = PSSettings.shared;
  const BOOL hd = PSSettings.hdSupported;
  // (a part's choices are under it while it is on)
  if (PSBuiltModFile(PSModReformed, @"reformed_cars.pak")) {
    [r on:@"New Cars"
        help:@"16 more cars in the shop and for rivals. Turned off, the ones you own leave your garage for good"
        name:@"reformedCars"];
    [r atPlay];
  }
  if (PSBuiltModFile(PSModReformed, @"reformed_sounds.pak")) {
    [r on:@"Engine Sounds" help:@"Other engine sounds for most cars" name:@"reformedSounds"];
    [r atPlay];
  }
  [r part:@"Handling" help:nil name:@"reformedHandling"];
  [r greyIf:mw];
  if ([st modOptionOn:@"reformedHandling"] && !mw)
    [r pick:@"Handling Mode" name:@"reformedHandlingMode" names:@[ @"Most Wanted", @"The Run" ]];
  [r on:@"Player Damage"
      help:@"Your car takes damage outside missions too, and can be wrecked"
      name:@"reformedPlayerDamage"];
  [r on:@"Stronger Crash Damage" help:@"Cars look more battered, like in the beta" name:@"reformedCrashDamage"];
  [r on:@"Police" help:nil name:@"reformedPolice"];
  [r on:@"Police Patrols" help:@"In free roam and races" name:@"reformedPatrols"];
  [r on:@"Most Wanted Collisions"
      help:@"Crashes with the police feel more like in Most Wanted and Carbon"
      name:@"reformedCollisions"];
  [r on:@"Police Event Rewards"
      help:@"Cash for police events, but cooldown spots and pursuit breakers aren't shown on the map"
      name:@"reformedCopRewards"];
  [r part:@"Events and Rivals" help:@"Races, prizes, car prices and racers' names" name:@"reformedRivals"];
  [r atPlay];
  if ([st modOptionOn:@"reformedRivals"]) {
    [r pick:@"Difficulty" name:@"reformedDifficulty" names:@[ @"Normal", @"Easy", @"Hard" ]];
    [r on:@"Pink Slips"
        help:@"Win rivals' cars. The mod's makers say to start a new career after changing this, or it may crash"
        name:@"reformedPinkSlips"];
    [r atPlay];
    [r on:@"Rival Damage" help:@"Rivals take damage outside missions too" name:@"reformedRivalDamage"];
    [r on:@"Transporter Mission Fix"
        help:@"Only if the game crashes in that mission"
        name:@"reformedTransporter"];
  }
  [r part:@"Camera" help:nil name:@"reformedCamera"];
  if ([st modOptionOn:@"reformedCamera"]) {
    [r pick:@"Camera Style"
        name:@"reformedView"
        names:@[ @"Dynamic", @"Static", @"The Run", @"Speed Freak", @"Vanilla" ]];
    NSArray* degrees = @[ @"Camera Style's", @"70°", @"75°", @"80°", @"85°", @"90°", @"100°" ];
    [r pick:@"Close Field of View" name:@"reformedCloseFov" names:degrees];
    [r pick:@"Far Field of View" name:@"reformedFarFov" names:degrees];
    [r on:@"Camera Shake" help:nil name:@"reformedShake"];
    [r on:@"Gear Change Movement" help:@"The camera moves as the car changes gear" name:@"reformedGearCamera"];
  }
  [r part:@"Lighting and Skies" help:nil name:@"reformedLighting"];
  if ([st modOptionOn:@"reformedLighting"]) {
    [r pick:@"Visual Style"
        name:@"reformedLook"
        names:@[ @"UCVE", @"Evolved 2.0", @"Evolved 2.0 Wet", @"Beta (Xenia)", @"Beta (Xbox 360)", @"Vanilla" ]];
    [r on:@"Pause Effect" help:@"The picture changes colour while paused" name:@"reformedPauseLook"];
    [r on:@"City Light in Port Crescent" help:@"Only for the Beta styles" name:@"reformedPortCity"];
    [r on:@"Simple Finish Line Smoke" help:@"Only for the Beta styles" name:@"reformedFinishSmoke"];
  }
  [r part:@"Textures"
      help:hd ? @"Roads, plants, billboards, map, HUD and police cars" : @"Needs an A17 Pro chip or newer"
      name:@"reformedTextures"];
  [r greyIf:!hd];
  if (hd && [st modOptionOn:@"reformedTextures"]) {
    [r pick:@"HUD Style" name:@"reformedHud" names:@[ @"Unified", @"Unified Gold", @"Reformed 7.0", @"Beta", @"Vanilla" ]];
    [r pick:@"Police Design" name:@"reformedCops" names:@[ @"Reformed 5.1", @"Reformed 7.0", @"Vanilla" ]];
    if (PSBuiltModDir(PSModTriCity)) {
      [r on:@"Retextured Tri-City" help:@"New roads and pavements" name:@"reformedCity"];
      [r remove:PSModTriCity];
    } else {
      [r get:PSModTriCity
          help:[NSString stringWithFormat:@"The mod's new roads are a download of their own, Retextured Tri-City (%@). Add it as you added the mod",
                                          PSModDownload(PSModTriCity)]];
    }
  }
  [r on:@"Transmission Whine" help:@"Of fully upgraded cars" name:@"reformedWhine"];
  [r pick:@"Nitrous Colour"
      name:@"reformedNitrous"
      names:@[ @"Vanilla", @"80s Flame", @"Gold Flame", @"Cotton Candy", @"Blue Spark", @"Blue", @"Purple", @"Blooming Violet", @"Pink" ]];
  [r pick:@"Route Colour" name:@"reformedRoute" names:@[ @"Orange", @"Purple", @"White", @"Green", @"Pink" ]];
  [r pick:@"ReShade Preset"
      name:@"reformedReshade"
      names:@[ @"Off", @"UCVE", @"Evolved Cinematic", @"Evolved Sunny", @"Evolved Sunny Cold", @"Evolved Sunny Bloomy",
      @"Experimental Noon", @"Experimental Noon Wet" ]];
  [r note:@"Colours, bloom and sharpness over the whole picture, menus too. More work for the GPU, so more heat. "
      @"Without the presets' ray traced light (RTGI), which can't be included"];
}

// Its installer's own names and texts, shortened.
static void Exposed(PSModRowList* r, BOOL mw) {
  PSSettings* st = PSSettings.shared;
  const BOOL hd = PSSettings.hdSupported;
  [r part:@"New Cars"
      help:@"New and changed cars, with their parts and vinyls. Turned off, the ones you own leave your garage for good"
      name:@"exposedCars"];
  [r atPlay];
  if ([st modOptionOn:@"exposedCars"]) {
    [r on:@"New Rivals" help:@"Rivals in the new cars" name:@"exposedPresets"];
    [r atPlay];
  }
  [r on:@"Boss Cars" help:@"Bosses' cars as strong as the mod's rivals. From the next race" name:@"exposedBosses"];
  [r on:@"Physics" help:@"Surfaces, and collisions between cars" name:@"exposedPhysics"];
  [r greyIf:mw];
  [r on:@"Performance" help:@"New performance for all cars. Best with Physics" name:@"exposedRetunes"];
  [r greyIf:mw];
  [r on:@"No Speed Limiters" help:@"On upgraded cars. Experimental" name:@"exposedNoLimiters"];
  [r greyIf:mw];
  [r on:@"M3 GTR Engine" help:@"For the BMW M3 E46 when upgraded. Experimental" name:@"exposedM3Engine"];
  [r greyIf:mw];
  [r part:@"Advanced Tuning" help:nil name:@"exposedTuning"];
  [r greyIf:mw];
  if ([st modOptionOn:@"exposedTuning"] && !mw)
    [r pick:@"Tuning Page"
        name:@"exposedTuningPage"
        names:@[ @"Default", @"Vanilla", @"Gear Ratios", @"Final Drive", @"Suspension", @"Brakes and Tyres" ]];
  [r part:@"Rival Difficulty" help:nil name:@"exposedRivalSkill"];
  if ([st modOptionOn:@"exposedRivalSkill"]) [r pick:@"Difficulty" name:@"exposedDifficulty" names:@[ @"Medium", @"Easy", @"Hard" ]];
  [r on:@"Police" help:@"A little more aggressive when they box you in" name:@"exposedPolice"];
  [r on:@"Heat" help:@"How the police react to what you do" name:@"exposedHeat"];
  [r on:@"No Police Patrols" help:@"None in free roam and races. Those already there stay" name:@"exposedNoPatrols"];
  [r on:@"Traffic" help:@"More kinds of cars in free roam, as new ones come along" name:@"exposedTraffic"];
  [r on:@"Unlocks" help:@"Various things in the shops are unlocked, from your next visit" name:@"exposedUnlocks"];
  [r on:@"Starter Cars" help:@"A choice of cars for a new career" name:@"exposedStarters"];
  [r atPlay];
  [r on:@"More Race Songs" help:@"Five more, from the next race" name:@"exposedMusic"];
  const BOOL dlc = PSChallengeDlc() != nil;
  [r on:@"Challenge Series" help:!dlc ? @"Needs the Challenge Series Expansion DLC" : @"Other cars and rules in its events. Needs New Cars" name:@"exposedChallenges"];
  [r greyIf:!dlc || ![st modOptionOn:@"exposedCars"]];
  [r atPlay];
  [r on:@"Hints and Tips" help:@"The mod's own pages in the pause menu" name:@"exposedHints"];
  [r part:@"Visuals" help:@"Lighting, skies and colours" name:@"exposedVisuals"];
  if ([st modOptionOn:@"exposedVisuals"]) {
    [r pick:@"Time of Day" name:@"exposedTime" names:@[ @"Day", @"Day and Night", @"Night", @"24-Minute Cycle", @"Vanilla" ]];
    [r note:@"Day and Night: each district has its own. 24-Minute Cycle: a whole day passes in 24 minutes of driving"];
    if ([@[ @"daynight", @"night", @"cycle" ] containsObject:[st modOption:@"exposedTime"]]) {
      [r pick:@"Night Brightness" name:@"exposedNight" names:@[ @"Normal", @"Bright", @"Dark" ]];
      [r note:@"How light the world and the cars are by night. Normal is as the mod has it where a career starts"];
    }
  }
  [r part:@"Car Lights" help:@"Headlights and tail lights go on by themselves when it gets dark, and light the road" name:@"exposedLights"];
  if ([st modOptionOn:@"exposedLights"]) {
    [r part:@"Real Headlights" help:@"Yours light up walls, signs and other cars, not only the road. Makes the phone warmer" name:@"exposedBeams"];
    if ([st modOptionOn:@"exposedBeams"]) [r on:@"Headlight Shadows" help:@"What they light throws a shadow" name:@"exposedBeamShadows"];
  }
  [r part:@"World Map Patch" help:@"Lit windows, signs and new race barriers" name:@"exposedWorld"];
  [r atPlay];
  if ([st modOptionOn:@"exposedWorld"]) {
    [r pick:@"Race Barriers" name:@"exposedBarriers" names:@[ @"Yellow Neon", @"Cyan Neon", @"Green Neon", @"Purple Neon", @"Red Neon", @"Exient" ]];
    [r atPlay];
    [r pick:@"Street Lamp Light" name:@"exposedLamps" names:@[ @"Mod's Own", @"Brighter", @"Bright" ]];
    [r note:@"By night. The mod's own is hardly seen: Brighter is twice, Bright four times as strong"];
    [r part:@"Real Street Lamps" help:@"By night they light up the road, walls and cars around them. Makes the phone warmer" name:@"exposedRealLamps"];
    if ([st modOptionOn:@"exposedRealLamps"])
      [r on:@"Street Lamp Shadows" help:@"From the four nearest lamps in view. Costs the most" name:@"exposedLampShadows"];
  }
  [r on:@"Shading" help:nil name:@"exposedShading"];
  [r on:@"Paint and Metal" help:nil name:@"exposedPaint"];
  [r on:@"Dark Smoke" help:@"Tyre smoke that suits the night" name:@"exposedDarkSmoke"];
  [r on:@"Damage" help:nil name:@"exposedDamage"];
  [r part:@"Cameras" help:@"With more sense of speed" name:@"exposedCameras"];
  if ([st modOptionOn:@"exposedCameras"]) {
    [r on:@"Dodge Effect" help:@"As you just miss a car" name:@"exposedDodge"];
    [r on:@"Your View in Highway Battles" help:@"They don't switch to the bumper view. From the next one" name:@"exposedHighway"];
  }
  [r part:@"Nitrous Effect" help:@"Like in Carbon" name:@"exposedNitrousLook"];
  if ([st modOptionOn:@"exposedNitrousLook"]) {
    [r pick:@"Nitrous Shape" name:@"exposedNitrousShape" names:@[ @"Small", @"Puff", @"Thin" ]];
    [r pick:@"Nitrous Colour" name:@"exposedNitrousColour" names:@[ @"Default", @"Red", @"Green", @"Cyan", @"Yellow", @"Purple" ]];
  }
  [r pick:@"Route Colour"
      name:@"exposedRoute"
      names:@[ @"Orange", @"Blue", @"White", @"Red", @"Green", @"Purple", @"Vanilla" ]];
  [r note:@"The line on the map while a route is set, and in races"];
  [r part:@"Textures"
      help:hd ? @"HUD, map, number plates and the cars' badges" : @"Needs an A17 Pro chip or newer"
      name:@"exposedTextures"];
  [r greyIf:!hd];
  if (hd && [st modOptionOn:@"exposedTextures"]) {
    [r pick:@"HUD Style" name:@"exposedHud" names:@[ @"Exposed", @"Legacy", @"Vanilla" ]];
    [r pick:@"Number Plates" name:@"exposedPlate" names:@[ @"Yellow", @"Red", @"Purple", @"White", @"Vanilla" ]];
  }
}

NSArray<PSModRow*>* PSModRows(PSMod overhaul) {
  PSModRowList* r = [PSModRowList new];
  const BOOL mw = PSSettings.shared.mwPhysics;
  if (overhaul == PSModDirectorsCut) DirectorsCut(r, mw);
  else if (overhaul == PSModReformed) Reformed(r, mw);
  else if (overhaul == PSModExposed) Exposed(r, mw);
  return r.rows;
}
