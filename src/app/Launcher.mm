#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "Launcher.h"
#import "Alert.h"
#import "CardList.h"
#import "CheckList.h"
#import "Fold.h"
#import "Game.h"
#import "Gyro.h"
#import "LiveContainer.h"
#import "ModOptions.h"
#import "Mods.h"
#import "PadNav.h"
#import "Remap.h"
#import "Shared.h"
#import "Sheet.h"
#import "TouchEdit.h"

#include <copyfile.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

#include "../core/content.h"
#include "../core/iso.h"
#include "../core/log.h"
#include "../core/profiles.h"
#include "../core/known_dlc.h"
#include "../gpu/gpu.h"
#include "../runtime/title_update.h"

typedef NS_ENUM(NSInteger, PSPick) { PSPickIso, PSPickDlc, PSPickProfiles, PSPickTu, PSPickMod, PSPickModFolder };

// The tab carousel: pages follow the finger and snap to the nearest. A drag
// that starts on a button, toggle or dropdown still pages; one on a slider
// stays the slider's.
@interface PSPager : UIScrollView
@property(nonatomic) NSInteger page;  // the one to stay on when the width changes
- (void)slideTo:(NSInteger)page;
@property(nonatomic, copy) void (^resized)(void);
@end
@implementation PSPager {
  CGFloat _width;
  BOOL _hold;  // since it got another width: nothing has moved it on purpose yet
}
- (void)slideTo:(NSInteger)page {
  _page = page;
  _hold = NO;
  [self setContentOffset:CGPointMake(CGFloat(page) * self.bounds.size.width, 0) animated:YES];
}
// Turning the phone changes the width, and the offset that was right for the old one is between two
// pages then. It is put right here and not when the sheet is laid out: what is in the sheet gets its
// new size only after that. And each time until it is moved again, as iOS moves it too while it turns.
- (void)layoutSubviews {
  [super layoutSubviews];
  const CGFloat w = self.bounds.size.width;
  if (w <= 0) return;
  if (w != _width) {
    _width = w;
    _hold = YES;
    if (self.resized) self.resized();
  } else if (self.tracking || self.dragging || self.decelerating) {
    _hold = NO;
  }
  const CGFloat x = CGFloat(_page) * w;
  if (_hold && std::fabs(self.contentOffset.x - x) > 0.5) self.contentOffset = CGPointMake(x, 0);
}
- (BOOL)touchesShouldCancelInContentView:(UIView*)view {
  for (UIView* v = view; v && v != self; v = v.superview)
    if ([v isKindOfClass:UISlider.class]) return NO;
  return YES;
}
@end

static NSString* PSCash(int64_t cash);  // "$1,000"

@interface PSLauncher () <UIDocumentPickerDelegate, UIScrollViewDelegate>
@end

// The Settings sheet's tabs, in _tabNames' order.
enum PSTab : NSInteger { kTabDisplay, kTabPerformance, kTabGame, kTabControls, kTabCheats, kTabSystem };

@implementation PSLauncher (EdgeProtection)
// The game screen is presented over the launcher, the window's root: iOS asks
// the root about edge gestures and the home indicator, so pass those to it.
- (UIViewController*)childViewControllerForScreenEdgesDeferringSystemGestures {
  return [self wholeScreen];
}
- (UIViewController*)childViewControllerForHomeIndicatorAutoHidden {
  return [self wholeScreen];
}
- (UIViewController*)wholeScreen {  // the game, or "Edit Positions" (over the Settings sheet)
  UIViewController* top = self.presentedViewController;
  while (top.presentedViewController && !top.presentedViewController.isBeingDismissed) top = top.presentedViewController;
  if ([top isKindOfClass:PSTouchEditor.class]) return top;
  return [self.presentedViewController isKindOfClass:PSGame.class] ? self.presentedViewController : nil;
}
@end

@implementation PSLauncher {
  // The home screen: two columns, one above the other, or side by side in landscape.
  UIStackView* _columns;
  UIStackView* _foot;  // the version and the project's page
  NSArray<NSLayoutConstraint*>* _upright;
  NSArray<NSLayoutConstraint*>* _sideways;
  UIStackView* _facts;  // Last Played, Play Time
  UILabel* _lastPlayed;
  UILabel* _playTime;
  UIStackView* _playRow;  // Play, Settings
  UIButton* _play;
  UILabel* _missing;    // what Play still needs
  UIStackView* _card;   // the active profile, or "No profile yet"

  // Its sheets, while they are open.
  __weak PSSheet* _settings;
  __weak PSSheet* _manager;
  __weak PSCardList* _managerList;
  BOOL _managerWide;  // its cards are wide and low (landscape)

  PSPadNav* _pad;  // the launcher with a controller
  UIStackView* _tabs;
  NSArray<UIView*>* _tabKeys;             // LB and RB, at the tabs' ends while a controller is connected
  UIScrollView* _tabScroll;
  PSPager* _pager;                       // one page per tab, side by side
  NSMutableArray<UIScrollView*>* _pages;  // each tab's own vertical scroll
  NSMutableArray<UIView*>* _sections;     // each page's content: section headers and cards
  NSArray<NSString*>* _tabNames;
  NSInteger _tab;
  __weak UILabel* _drawnHelp;  // Upscaling: the size the game is drawn at (follows the Render Scale slider)
  BOOL _dlcExpanded;
  NSMutableSet<NSString*>* _openOptions;  // the mods whose "Extra Options" are open
  NSString* _flipped;                     // the switch that is being used right now
  PSPick _pick;
  UIView* _hud;
  UILabel* _hudLabel;
  UIProgressView* _hudBar;
  UIVisualEffectView* _returnCover;  // B is held to return to LiveContainer
  UIProgressView* _returnBar;
  BOOL _returning;
  UIImageView* _hero;
  UIButton* _hudStop;         // while mods are built

  ps::GameIsoInfo _iso;
  std::vector<ps::GameIsoInfo> _rejected;
  std::vector<ps::DlcPackage> _dlc;
  std::vector<ps::Profile> _profiles;
  ps::Profile _active;        // whose saves the game and Set Cash use; no folder: there is none
  std::string _tuPath;        // TU3.zip or a TU package in the app's root (required; applied at launch)
  rt::AppliedTitleUpdate _applied;  // the one applied from Files (PSAppliedTuDir), used before _tuPath
  BOOL _appliedUsed;          // it is for the loaded ISO
  BOOL _copyingIso;           // (its .part file is in use)
  BOOL _applyingTu;
  NSArray<PSFoundMod*>* _found;  // the overhauls' downloads that are there (Mods.h)
  NSArray<NSString*>* _odd;      // and other archives beside them
  NSMutableDictionary<NSString*, NSString*>* _modErrors;  // by download (its mark): why it wasn't built
  BOOL _buildingMods;
  std::atomic<bool> _stopBuilding;
  std::string _tuAutoTried;   // a file in Documents applied by itself (once a launch, even if it fails)
  rt::TitleUpdateCheck _tu;   // whether there is an update for the loaded ISO (applied, or _tuPath)
}

- (UIStatusBarStyle)preferredStatusBarStyle {
  return UIStatusBarStyleLightContent;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = PS_BG;
  _tabNames = @[ @"Display", @"Performance", @"Game", @"Controls", @"Cheats", @"System" ];  // (PSTab)
  [self buildHome];
  _pad = [[PSPadNav alloc] initWithRoot:self];
  if (PSInLiveContainer()) {
    __weak PSLauncher* weakSelf = self;
    _pad.holdB = ^(double seconds) { [weakSelf heldToReturn:seconds]; };
  }
  PSClearModLeftovers();

  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(refresh)
                                             name:UIApplicationWillEnterForegroundNotification
                                           object:nil];
  // The Controls tab shows the connected controller.
  for (NSNotificationName n in @[ GCControllerDidConnectNotification, GCControllerDidDisconnectNotification ])
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(controllersChanged) name:n object:nil];
  [self refresh];
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  [self refresh];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [_pad start];
}

- (void)viewIsAppearing:(BOOL)animated {
  [super viewIsAppearing:animated];
  [self arrangeHome];  // (the screen's shape is known by now)
}

#pragma mark - Home

// Every link is made with this. It is for touch only: the trait keeps a controller from it (PadNav.mm).
static UIButton* PSLink(NSString* text, NSString* address) {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  [b setTitle:text forState:UIControlStateNormal];
  [b setTitleColor:PS_ACCENT forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:13];
  b.accessibilityTraits = UIAccessibilityTraitLink;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) {
       [UIApplication.sharedApplication openURL:[NSURL URLWithString:address] options:@{} completionHandler:nil];
     }]
      forControlEvents:UIControlEventTouchUpInside];
  return b;
}

// "LAST PLAYED", "CASH": what the value under it is.
static UILabel* PSCaption(NSString* text) {
  UILabel* l = PSBody(text.uppercaseString);
  l.accessibilityLabel = text;
  l.font = [UIFont systemFontOfSize:13 weight:UIFontWeightSemibold];
  l.textColor = PS_CAPTION;
  return l;
}

static UIStackView* PSFact(NSString* caption, UILabel* value) {
  value.textColor = PS_ACCENT;
  UIStackView* s = [[UIStackView alloc] initWithArrangedSubviews:@[ PSCaption(caption), value ]];
  s.axis = UILayoutConstraintAxisVertical;
  s.spacing = 3;
  return s;
}

// The picture on top: the overhaul's own while one is on (all are of one size).
- (void)showHero {
  NSString* name = @{ @"directorsCut" : @"director-hero", @"reformed" : @"reformed-hero", @"exposed" : @"uce-hero" }[PSSettings.shared.usedOverhaul];
  _hero.image = (name ? [UIImage imageNamed:name] : nil) ?: [UIImage imageNamed:@"hero"];
}

- (void)buildHome {
  UIImage* image = [UIImage imageNamed:@"hero"];
  UIImageView* hero = _hero = [[UIImageView alloc] initWithImage:image];
  hero.contentMode = UIViewContentModeScaleAspectFit;
  hero.isAccessibilityElement = YES;
  hero.accessibilityLabel = @"Need for Speed Undercover";
  if (image) [hero.heightAnchor constraintEqualToAnchor:hero.widthAnchor multiplier:image.size.height / image.size.width].active = YES;

  _lastPlayed = PSBody(@"");
  _playTime = PSBody(@"");
  for (UILabel* l in @[ _lastPlayed, _playTime ]) l.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
  UIStackView* played = PSFact(@"Last Played", _lastPlayed);
  UIStackView* time = PSFact(@"Play Time", _playTime);
  played.alignment = UIStackViewAlignmentLeading;
  time.alignment = UIStackViewAlignmentTrailing;
  for (UIStackView* s in @[ played, time ])
    for (UILabel* l in s.arrangedSubviews) {  // on one line each, however the stack shares out the width
      l.numberOfLines = 1;
      [l setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    }
  _facts = [[UIStackView alloc] initWithArrangedSubviews:@[ played, time ]];
  _facts.distribution = UIStackViewDistributionEqualSpacing;

  _play = PSPrimaryButton(@"PLAY");
  _play.accessibilityLabel = @"Play";
  _play.padFirst = YES;
  _play.titleLabel.font = [UIFont systemFontOfSize:18 weight:UIFontWeightBold];
  UIImage* icon = PSSymbol(@"play.fill", 18, UIImageSymbolWeightRegular);
  [_play setImage:icon forState:UIControlStateNormal];
  [_play setImage:icon forState:UIControlStateDisabled];
  _play.tintColor = PS_BG2;
  _play.imageEdgeInsets = UIEdgeInsetsMake(0, -6, 0, 6);
  _play.titleEdgeInsets = UIEdgeInsetsMake(0, 6, 0, -6);
  [_play.heightAnchor constraintEqualToConstant:52].active = YES;
  [_play addTarget:self action:@selector(play) forControlEvents:UIControlEventTouchUpInside];

  UIButton* settings = [UIButton buttonWithType:UIButtonTypeCustom];
  [settings setImage:PSSymbol(@"slider.horizontal.3", 26, UIImageSymbolWeightMedium) forState:UIControlStateNormal];
  settings.tintColor = PS_ACCENT;
  settings.accessibilityLabel = @"Settings";
  [settings.widthAnchor constraintEqualToConstant:60].active = YES;
  [settings addTarget:self action:@selector(openSettings) forControlEvents:UIControlEventTouchUpInside];
  _playRow = [[UIStackView alloc] initWithArrangedSubviews:@[ _play, settings ]];
  _playRow.spacing = 12;

  _missing = PSHelp(@"");
  _missing.textAlignment = NSTextAlignmentCenter;

  UIStackView* left = [[UIStackView alloc] initWithArrangedSubviews:@[ hero, _facts, _playRow, _missing ]];
  left.axis = UILayoutConstraintAxisVertical;
  left.spacing = 28;
  [left setCustomSpacing:36 afterView:hero];
  [left setCustomSpacing:10 afterView:_playRow];
  _card = [UIStackView new];
  _card.axis = UILayoutConstraintAxisVertical;
  _columns = [[UIStackView alloc] initWithArrangedSubviews:@[ left, _card ]];

  NSString* v = [NSString stringWithFormat:@"Version: %@", PSAppVersion()];
  UILabel* version = PSHelp(v);
  version.font = [UIFont systemFontOfSize:13 weight:UIFontWeightMedium];
  version.textColor = [UIColor colorWithWhite:1 alpha:0.4];
  NSString* address = @"https://github.com/DogFoxX/undercover-ios";
  UIButton* link = PSLink(address, address);
  link.titleLabel.font = [UIFont systemFontOfSize:13 weight:UIFontWeightMedium];
  _foot = [[UIStackView alloc] initWithArrangedSubviews:@[ version, link ]];
  _foot.alignment = UIStackViewAlignmentCenter;

  // Only when LiveContainer runs the app: at the very top left, above all else.
  UIButton* back = PSInLiveContainer() ? [self liveContainerButton] : nil;
  if (back) [self.view addSubview:back];

  // It scrolls on a screen too small for it.
  UIScrollView* scroll = [UIScrollView new];
  UIView* room = [UIView new];
  [room addSubview:_columns];
  [scroll addSubview:room];
  [self.view addSubview:scroll];
  [self.view addSubview:_foot];
  for (UIView* u in @[ scroll, room, _columns, _foot ]) u.translatesAutoresizingMaskIntoConstraints = NO;
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  NSLayoutConstraint* wide = [_columns.widthAnchor constraintEqualToAnchor:room.widthAnchor constant:-48];
  wide.priority = UILayoutPriorityDefaultHigh;
  NSLayoutConstraint* high = [room.heightAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.heightAnchor];
  high.priority = UILayoutPriorityDefaultLow;
  [NSLayoutConstraint activateConstraints:@[
    [scroll.topAnchor constraintEqualToAnchor:back ? back.bottomAnchor : g.topAnchor],
    [scroll.leadingAnchor constraintEqualToAnchor:g.leadingAnchor],
    [scroll.trailingAnchor constraintEqualToAnchor:g.trailingAnchor],
    [scroll.bottomAnchor constraintEqualToAnchor:_foot.topAnchor constant:-4],
    [room.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
    [room.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
    [room.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
    [room.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
    [room.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
    [room.heightAnchor constraintGreaterThanOrEqualToAnchor:scroll.frameLayoutGuide.heightAnchor],
    [_columns.centerXAnchor constraintEqualToAnchor:room.centerXAnchor],
    [_columns.widthAnchor constraintLessThanOrEqualToAnchor:room.widthAnchor constant:-48],
    [_columns.topAnchor constraintGreaterThanOrEqualToAnchor:room.topAnchor constant:12],
    [_columns.bottomAnchor constraintLessThanOrEqualToAnchor:room.bottomAnchor constant:-12],
    wide, high,
    [_foot.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [_foot.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-4],
  ]];
  if (back)
    [NSLayoutConstraint activateConstraints:@[
      [back.topAnchor constraintEqualToAnchor:g.topAnchor],
      [back.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:16],
    ]];
  _upright = @[
    [_columns.widthAnchor constraintLessThanOrEqualToConstant:420],
    [_columns.topAnchor constraintEqualToAnchor:room.topAnchor constant:28],
  ];
  _sideways = @[
    [_columns.widthAnchor constraintLessThanOrEqualToConstant:800],
    [_columns.centerYAnchor constraintEqualToAnchor:room.centerYAnchor],
  ];
  [self arrangeHome];
  [self registerForTraitChanges:@[ UITraitVerticalSizeClass.class ] withAction:@selector(arrangeHome)];
}

- (UIButton*)liveContainerButton {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  b.translatesAutoresizingMaskIntoConstraints = NO;
  [b setTitle:@"Return to LiveContainer" forState:UIControlStateNormal];
  [b setImage:PSSymbol(@"chevron.backward", 15, UIImageSymbolWeightSemibold) forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
  b.tintColor = PS_ACCENT;  // (the text too)
  b.padSkip = YES;          // for touch only
  b.contentEdgeInsets = UIEdgeInsetsMake(0, 8, 0, 14);
  b.titleEdgeInsets = UIEdgeInsetsMake(0, 6, 0, -6);
  [b.heightAnchor constraintEqualToConstant:44].active = YES;
  [b addTarget:self action:@selector(returnToLiveContainer) forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (void)returnToLiveContainer {
  if (self.presentedViewController || _pad.blocked) return;  // (something is being copied or imported)
  if (!PSReturnToLiveContainer()) [self returnFailed];
}

// B held for 3 seconds on the home screen (PadNav.h, holdB): as holding Select + Start quits the game,
// but in the middle and with everything behind it blurred.
- (void)heldToReturn:(double)seconds {
  if (_returning) return;
  if (seconds < 0) {
    [self hideReturnNotice];
    return;
  }
  if (seconds < 0.2) return;  // (only pressed)
  if (!_returnCover) [self showReturnNotice];
  [_returnBar setProgress:(float)std::min(seconds / 3, 1.0) animated:NO];
  if (seconds < 3) return;
  _returning = YES;  // the notice stays until LiveContainer has closed the app
  if (!PSReturnToLiveContainer()) {
    [self returnFailed];
    return;
  }
  __weak PSLauncher* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [weakSelf returnFailed]; });
}

- (void)returnFailed {
  _returning = NO;
  [self hideReturnNotice];
  [self alert:@"Couldn't return to LiveContainer" message:@"Close the app and open LiveContainer from the Home Screen."];
}

- (void)showReturnNotice {
  UIVisualEffectView* cover = [[UIVisualEffectView alloc] initWithEffect:nil];
  cover.translatesAutoresizingMaskIntoConstraints = NO;
  _returnBar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  UIView* box = PSHoldNotice(@"Keep holding to return to LiveContainer", PS_ACCENT, _returnBar);
  [cover.contentView addSubview:box];
  [self.view addSubview:cover];
  [NSLayoutConstraint activateConstraints:@[
    [cover.topAnchor constraintEqualToAnchor:self.view.topAnchor],
    [cover.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
    [cover.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
    [cover.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
    [box.centerXAnchor constraintEqualToAnchor:cover.centerXAnchor],
    [box.centerYAnchor constraintEqualToAnchor:cover.centerYAnchor],
    [box.widthAnchor constraintLessThanOrEqualToAnchor:cover.widthAnchor constant:-32],
  ]];
  _returnCover = cover;
  box.alpha = 0;
  [UIView animateWithDuration:0.2 animations:^{
    cover.effect = [UIBlurEffect effectWithStyle:UIBlurEffectStyleDark];  // (a blur fades by its effect, not by alpha)
    box.alpha = 1;
  }];
}

- (void)hideReturnNotice {
  UIVisualEffectView* cover = _returnCover;
  if (!cover) return;
  _returnCover = nil;
  _returnBar = nil;
  cover.userInteractionEnabled = NO;
  [UIView animateWithDuration:0.2
      animations:^{
        cover.effect = nil;
        cover.contentView.alpha = 0;
      }
      completion:^(BOOL) { [cover removeFromSuperview]; }];
}

- (void)arrangeHome {
  const BOOL sideways = self.traitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
  [NSLayoutConstraint deactivateConstraints:sideways ? _upright : _sideways];
  [NSLayoutConstraint activateConstraints:sideways ? _sideways : _upright];
  _columns.axis = sideways ? UILayoutConstraintAxisHorizontal : UILayoutConstraintAxisVertical;
  _columns.alignment = sideways ? UIStackViewAlignmentCenter : UIStackViewAlignmentFill;
  _columns.distribution = sideways ? UIStackViewDistributionFillEqually : UIStackViewDistributionFill;
  _columns.spacing = sideways ? 48 : 36;
  _foot.axis = sideways ? UILayoutConstraintAxisHorizontal : UILayoutConstraintAxisVertical;
  _foot.spacing = sideways ? 20 : 0;
}

// Who plays, when they last did, and whether Play has what it needs.
- (void)showHome {
  const BOOL someone = !_active.folder.empty();
  _facts.hidden = _playRow.hidden = !someone;
  ps::PlayHistory h = ps::ReadPlayHistory(_active);
  _lastPlayed.text = h.lastPlayed ? PSShortDate([NSDate dateWithTimeIntervalSince1970:h.lastPlayed]) : @"—";
  _playTime.text = h.lastPlayed ? PSPlayTime(h.totalSeconds) : @"—";

  // The game runs with Title Update 3 applied: Play needs the US ISO and a TU3 for it.
  const BOOL playable = _iso.isUS && _tu.ok;
  _play.enabled = playable;
  _play.alpha = playable ? 1 : 0.45;
  _missing.text = !_iso.isUS ? @"Choose the game's ISO in Settings, under System" : @"Choose Title Update 3 in Settings, under System";
  _missing.hidden = playable || !someone;

  for (UIView* v in _card.arrangedSubviews) [v removeFromSuperview];
  if (someone) {
    UIButton* change = PSSecondaryButton(@"Switch");
    [self giveProfiles:change];
    UIView* choices = [self choices:change action:nil primary:PSPrimaryButton(@"Profile Manager") action:@selector(openManager)];
    [self profileCard:_active lastSaved:NO wide:NO bottom:choices in:_card];
  } else {
    UIStackView* s = [self card:nil in:_card];
    [s addArrangedSubview:PSCaption(@"No profile yet")];
    [s addArrangedSubview:[self choices:PSSecondaryButton(@"Import") action:@selector(pickProfiles)
                                primary:PSPrimaryButton(@"New Profile") action:@selector(newProfile)]];
  }
}

// A card's two buttons, half of it each.
- (UIView*)choices:(UIButton*)a action:(SEL)first primary:(UIButton*)b action:(SEL)second {
  if (first) [a addTarget:self action:first forControlEvents:UIControlEventTouchUpInside];
  [b addTarget:self action:second forControlEvents:UIControlEventTouchUpInside];
  b.contentEdgeInsets = UIEdgeInsetsMake(8, 10, 8, 10);
  for (UIButton* x in @[ a, b ]) {
    x.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    x.titleLabel.adjustsFontSizeToFitWidth = YES;
    [x.heightAnchor constraintEqualToConstant:44].active = YES;
  }
  UIStackView* s = [[UIStackView alloc] initWithArrangedSubviews:@[ a, b ]];
  s.distribution = UIStackViewDistributionFillEqually;
  s.spacing = 8;
  return s;
}

// A profile's card: its name, what its save holds or only when it was saved (`lastSaved`), and
// `bottom`. `wide`: the first two in one line.
- (void)profileCard:(const ps::Profile&)p
          lastSaved:(BOOL)lastSaved
               wide:(BOOL)wide
             bottom:(UIView*)bottom
                 in:(UIStackView*)page {
  UIStackView* s = [self card:nil in:page];
  UILabel* name = PSBody(PSNS(p.name));
  name.font = [UIFont systemFontOfSize:26 weight:UIFontWeightBold];
  name.numberOfLines = 1;
  name.adjustsFontSizeToFitWidth = YES;
  UIStackView* info = [UIStackView new];
  info.axis = UILayoutConstraintAxisVertical;
  info.spacing = 8;
  ps::SaveSummary sv = ps::ReadSaveSummary(p.dir);
  if (!sv.exists) {
    UILabel* none = PSCaption(@"No save yet");
    none.textAlignment = NSTextAlignmentCenter;
    [info addArrangedSubview:none];
  } else if (lastSaved) {
    NSDate* when = [NSDate dateWithTimeIntervalSince1970:sv.lastModified];
    [info addArrangedSubview:PSFact(@"Last Saved:", PSBody(PSShortDateTime(when)))];
  } else {
    [info addArrangedSubview:PSFact(@"Cash", PSBody(sv.cash >= 0 ? PSCash(sv.cash) : @"—"))];
    [info addArrangedSubview:PSFact(@"Wheelman Level", PSBody(sv.level > 0 ? [NSString stringWithFormat:@"%d", sv.level] : @"—"))];
  }
  if (wide) {
    info.axis = UILayoutConstraintAxisHorizontal;
    info.alignment = sv.exists ? UIStackViewAlignmentTop : UIStackViewAlignmentCenter;
    info.distribution = UIStackViewDistributionFillEqually;
    info.spacing = 24;
    [info insertArrangedSubview:PSFact(@"Profile", name) atIndex:0];
    [s addArrangedSubview:info];
    [s addArrangedSubview:bottom];
    return;
  }
  [s addArrangedSubview:PSFact(@"Profile", name)];
  UIView* box = [UIView new];  // (as high without a save as with one)
  info.translatesAutoresizingMaskIntoConstraints = NO;
  [box addSubview:info];
  const CGFloat least = lastSaved ? 42 : 92;
  NSLayoutConstraint* high = [box.heightAnchor constraintEqualToConstant:least];
  high.priority = UILayoutPriorityDefaultLow;
  [NSLayoutConstraint activateConstraints:@[
    [info.leadingAnchor constraintEqualToAnchor:box.leadingAnchor],
    [info.trailingAnchor constraintEqualToAnchor:box.trailingAnchor],
    sv.exists ? [info.topAnchor constraintEqualToAnchor:box.topAnchor]
              : [info.centerYAnchor constraintEqualToAnchor:box.centerYAnchor],
    [info.bottomAnchor constraintLessThanOrEqualToAnchor:box.bottomAnchor],
    [box.heightAnchor constraintGreaterThanOrEqualToConstant:least],
    high,
  ]];
  [s addArrangedSubview:box];
  [s addArrangedSubview:bottom];
}

#pragma mark - Settings

- (void)openSettings {
  if (self.presentedViewController) return;  // (tapped twice)
  __weak PSLauncher* weakSelf = self;
  PSSheet* sheet = [[PSSheet alloc] initWithTitle:@"Settings"
                                          actions:@[ PSSheetHeaderButton(nil, @"Defaults", PSPadX, @"Defaults",
                                                                        ^{ [weakSelf confirmDefaults]; }) ]
                                          content:[self settingsView]];
  _settings = sheet;
  [self buildTab];
  [self show:sheet];
}

- (void)confirmDefaults {
  PSAlert* a = [[PSAlert alloc] initWithTitle:@"Reset all settings?"
                                      message:@"Every tab goes back to its defaults, with mods and cheats off. Other profiles keep their Game, "
                               @"Controls and Cheats settings. Your profiles, saves, game, update and DLC stay as they are."];
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  __weak PSLauncher* weakSelf = self;
  [a add:@"Reset" style:UIAlertActionStyleDestructive handler:^{
       [PSSettings.shared resetToDefaults];
       PS_LOG("launcher", "settings reset to the defaults");
       [weakSelf buildTab];
     }];
  [self show:a.controller];
}

// The tabs, and their pages under them.
- (UIView*)settingsView {
  UIView* view = [UIView new];
  UIScrollView* tabScroll = [UIScrollView new];
  tabScroll.showsHorizontalScrollIndicator = NO;
  tabScroll.alwaysBounceHorizontal = YES;
  _tabs = [UIStackView new];
  _tabs.axis = UILayoutConstraintAxisHorizontal;
  _tabs.spacing = 6;
  for (NSUInteger i = 0; i < _tabNames.count; i++) {
    UIButton* b = PSSecondaryButton(_tabNames[i]);
    b.tag = (NSInteger)i;
    [b addTarget:self action:@selector(tabTapped:) forControlEvents:UIControlEventTouchUpInside];
    [_tabs addArrangedSubview:b];
  }
  [tabScroll addSubview:_tabs];
  _tabScroll = tabScroll;
  _tabs.padSkip = YES;  // (a controller has LB and RB for them)
  UIButton* before = [self tabKey:PSPadLB label:@"Previous tab" by:-1];
  UIButton* after = [self tabKey:PSPadRB label:@"Next tab" by:1];
  _tabKeys = @[ before, after ];
  UIStackView* tabRow = [[UIStackView alloc] initWithArrangedSubviews:@[ before, tabScroll, after ]];

  // Tab content as a carousel (DESIGN.md): drag left/right between tabs.
  _pager = [PSPager new];
  _pager.pagingEnabled = YES;
  _pager.showsHorizontalScrollIndicator = NO;
  _pager.alwaysBounceHorizontal = YES;
  _pager.directionalLockEnabled = YES;
  _pager.canCancelContentTouches = YES;
  _pager.delegate = self;
  _pager.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;  // (its pages do it)
  UIStackView* strip = [UIStackView new];
  strip.axis = UILayoutConstraintAxisHorizontal;
  strip.translatesAutoresizingMaskIntoConstraints = NO;
  [_pager addSubview:strip];
  _pages = [NSMutableArray array];
  _sections = [NSMutableArray array];
  NSMutableArray<NSLayoutConstraint*>* pageConstraints = [NSMutableArray array];
  for (NSUInteger i = 0; i < _tabNames.count; i++) {
    UIScrollView* pg = [UIScrollView new];
    pg.alwaysBounceVertical = YES;
    pg.showsHorizontalScrollIndicator = NO;
    pg.keyboardDismissMode = UIScrollViewKeyboardDismissModeOnDrag;  // (Set Cash)
    UIView* sec = [UIView new];
    sec.translatesAutoresizingMaskIntoConstraints = NO;
    [pg addSubview:sec];
    [strip addArrangedSubview:pg];
    [pageConstraints addObjectsFromArray:@[
      [pg.widthAnchor constraintEqualToAnchor:_pager.frameLayoutGuide.widthAnchor],
      [pg.heightAnchor constraintEqualToAnchor:_pager.frameLayoutGuide.heightAnchor],
      [sec.topAnchor constraintEqualToAnchor:pg.contentLayoutGuide.topAnchor],
      [sec.bottomAnchor constraintEqualToAnchor:pg.contentLayoutGuide.bottomAnchor constant:-16],
      [sec.leadingAnchor constraintEqualToAnchor:pg.frameLayoutGuide.leadingAnchor constant:16],
      [sec.trailingAnchor constraintEqualToAnchor:pg.frameLayoutGuide.trailingAnchor constant:-16],
    ]];
    [_pages addObject:pg];
    [_sections addObject:sec];
  }
  [pageConstraints addObjectsFromArray:@[
    [strip.topAnchor constraintEqualToAnchor:_pager.contentLayoutGuide.topAnchor],
    [strip.bottomAnchor constraintEqualToAnchor:_pager.contentLayoutGuide.bottomAnchor],
    [strip.leadingAnchor constraintEqualToAnchor:_pager.contentLayoutGuide.leadingAnchor],
    [strip.trailingAnchor constraintEqualToAnchor:_pager.contentLayoutGuide.trailingAnchor],
    [strip.heightAnchor constraintEqualToAnchor:_pager.frameLayoutGuide.heightAnchor],
  ]];
  [NSLayoutConstraint activateConstraints:pageConstraints];

  for (UIView* v in @[ tabRow, _pager ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [view addSubview:v];
  }
  _tabs.translatesAutoresizingMaskIntoConstraints = NO;
  _pager.page = _tab;
  __weak PSLauncher* weakSelf = self;
  _pager.resized = ^{  // (once the tabs have their new width too)
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf showTabButton:NO]; });
  };
  [NSLayoutConstraint activateConstraints:@[
    [tabRow.topAnchor constraintEqualToAnchor:view.topAnchor],
    [tabRow.leadingAnchor constraintEqualToAnchor:view.leadingAnchor],
    [tabRow.trailingAnchor constraintEqualToAnchor:view.trailingAnchor],
    [tabScroll.heightAnchor constraintEqualToAnchor:_tabs.heightAnchor],
    [_tabs.topAnchor constraintEqualToAnchor:tabScroll.contentLayoutGuide.topAnchor],
    [_tabs.bottomAnchor constraintEqualToAnchor:tabScroll.contentLayoutGuide.bottomAnchor],
    [_tabs.leadingAnchor constraintEqualToAnchor:tabScroll.contentLayoutGuide.leadingAnchor constant:14],
    [_tabs.trailingAnchor constraintEqualToAnchor:tabScroll.contentLayoutGuide.trailingAnchor constant:-14],
    [_pager.topAnchor constraintEqualToAnchor:tabRow.bottomAnchor constant:12],
    [_pager.leadingAnchor constraintEqualToAnchor:view.leadingAnchor],
    [_pager.trailingAnchor constraintEqualToAnchor:view.trailingAnchor],
    [_pager.bottomAnchor constraintEqualToAnchor:view.bottomAnchor],
  ]];
  return view;
}

- (UIButton*)tabKey:(PSPadKey)key label:(NSString*)label by:(NSInteger)by {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
  __weak UIButton* weakKey = b;
  PSPadKeepIcon(b, ^{ [weakKey setImage:PSPadIcon(key, 24) forState:UIControlStateNormal]; });
  b.adjustsImageWhenHighlighted = NO;
  b.tintColor = UIColor.whiteColor;
  b.accessibilityLabel = label;
  b.padKey = key;
  b.padSkip = YES;
  b.hidden = !PSPadConnected();
  [b.widthAnchor constraintEqualToConstant:48].active = YES;
  __weak PSLauncher* weakSelf = self;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) {
       PSLauncher* me = weakSelf;
       if (me) [me selectTab:me->_tab + by];
     }]
      forControlEvents:UIControlEventTouchUpInside];
  return b;
}

#pragma mark - State

static std::string fs_name(const std::string& path) {
  size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

- (void)refresh {
  // ISO: first US .iso at the top level of the app's root wins.
  _iso = ps::GameIsoInfo();
  _rejected.clear();
  NSArray* items = [NSFileManager.defaultManager contentsOfDirectoryAtPath:PSRoot() error:nil];
  for (NSString* name in [items sortedArrayUsingSelector:@selector(localizedStandardCompare:)]) {
    if (!_copyingIso && [name.lowercaseString hasSuffix:@".iso.part"])  // (a copy the app was closed during)
      [NSFileManager.defaultManager removeItemAtPath:[PSRoot() stringByAppendingPathComponent:name] error:nil];
    if (![name.pathExtension.lowercaseString isEqualToString:@"iso"]) continue;
    ps::GameIsoInfo info = ps::InspectGameIso(PSStd([PSRoot() stringByAppendingPathComponent:name]));
    if (info.isUS && !_iso.isUS) _iso = info;
    else _rejected.push_back(info);
  }
  // (The running game has its saves open: coming back to it mustn't move any.)
  if (![self.presentedViewController isKindOfClass:PSGame.class]) ps::PrepareProfiles(PSStd(PSSaveDir()));
  _profiles = ps::ListProfiles(PSStd(PSSaveDir()));
  _active = ps::ActiveProfile(PSStd(PSSaveDir()));
  if (![self.presentedViewController isKindOfClass:PSGame.class]) {
    NSMutableArray<NSString*>* dirs = [NSMutableArray array];
    for (const ps::Profile& p : _profiles) [dirs addObject:PSNS(p.dir)];
    [PSSettings.shared useProfile:_active.folder.empty() ? nil : PSNS(_active.dir) of:dirs];
  }
  [self showHero];  // (the overhaul is the profile's)
  _dlc = ps::ScanDlc(PSStd(PSDlcDir()));
  _tuPath = rt::FindTitleUpdateFile(PSStd(PSRoot()));
  _applied = rt::ReadAppliedTitleUpdate(PSStd(PSAppliedTuDir()));
  _appliedUsed = _applied.found && _iso.readable && _applied.mediaId == _iso.mediaId;
  _tu = {};
  if (_appliedUsed) {
    _tu.ok = true;
    _tu.name = _applied.name;
  } else if (!_tuPath.empty() && _iso.readable) {
    _tu = rt::CheckTitleUpdate(_tuPath, _iso.mediaId);
  }
  // A TU3 file in Documents for the ISO there (or just chosen) is applied by
  // itself, as one chosen from Files is. Not while the game runs: it reads the update.
  if (!_appliedUsed && _tu.ok && !_applyingTu && _tuAutoTried != _tuPath &&
      ![self.presentedViewController isKindOfClass:PSGame.class]) {
    _tuAutoTried = _tuPath;
    PS_LOG("launcher", "TU3 in Documents: %s, applying it", _tuPath.c_str());
    dispatch_async(dispatch_get_main_queue(), ^{ [self applyTu:PSNS(self->_tuAutoTried) url:nil]; });
  }

  [self showHome];
  [self showManager];
  [self buildTab];
  [self findMods];
}

- (void)controllersChanged {
  dispatch_async(dispatch_get_main_queue(), ^{
    for (UIView* v in self->_tabKeys) v.hidden = !PSPadConnected();
    [self buildPage:kTabControls];
    [self buildPage:kTabGame];  // (HD UI's Button Icons)
  });
}

- (void)tabTapped:(UIButton*)b {
  [self selectTab:b.tag];
}

// Tapping a tab slides the carousel to its page.
- (void)selectTab:(NSInteger)tab {
  if (tab < 0 || tab >= (NSInteger)_tabNames.count) return;
  [self setCurrentTab:tab];
  [_pager slideTo:tab];
}

// The tab shown: its button highlighted and scrolled into view.
- (void)setCurrentTab:(NSInteger)tab {
  if (tab == _tab) return;
  _tab = _pager.page = tab;
  for (NSUInteger i = 0; i < _tabs.arrangedSubviews.count; i++)
    PSStyleChoice((UIButton*)_tabs.arrangedSubviews[i], (NSInteger)i == _tab);
  [self showTabButton:YES];
  [self keepPadOnPage];
}

- (void)keepPadOnPage {
  for (NSUInteger i = 0; i < _pages.count; i++) _pages[i].padSkip = (NSInteger)i != _tab;
}

- (void)showTabButton:(BOOL)animated {
  UIView* b = _tabs.arrangedSubviews[(NSUInteger)_tab];
  [_tabScroll scrollRectToVisible:CGRectInset([b convertRect:b.bounds toView:_tabScroll], -14, 0) animated:animated];
}

// While dragging: the tab whose page covers most of the screen is the current one.
- (void)scrollViewDidScroll:(UIScrollView*)sv {
  if (sv != _pager || !_pager.bounds.size.width) return;
  if (!_pager.dragging && !_pager.decelerating) return;  // (a tap's animation already set it)
  NSInteger page = (NSInteger)lround(_pager.contentOffset.x / _pager.bounds.size.width);
  [self setCurrentTab:std::clamp<NSInteger>(page, 0, (NSInteger)_tabNames.count - 1)];
}

#pragma mark - Tab content

// Builds every tab's page (the carousel shows its neighbours while dragging).
- (void)buildTab {
  if (!_settings) return;
  for (NSUInteger i = 0; i < _tabs.arrangedSubviews.count; i++)
    PSStyleChoice((UIButton*)_tabs.arrangedSubviews[i], (NSInteger)i == _tab);
  [self showHero];
  for (NSUInteger i = 0; i < _sections.count; i++) [self buildPage:(NSInteger)i];
  [self keepPadOnPage];
}

// After a change in the tab shown: as buildTab, but what comes or goes there opens or closes smoothly.
- (void)changeTab {
  if (!_settings) return;
  UIView* section = _sections[(NSUInteger)_tab];
  UIStackView* was = section.subviews.firstObject;
  [self buildTab];
  PSFoldChanges(was, section.subviews.firstObject, _pages[(NSUInteger)_tab], _flipped);
}

- (void)buildPage:(NSInteger)tab {
  if (!_settings) return;
  UIView* section = _sections[(NSUInteger)tab];
  for (UIView* v in section.subviews) [v removeFromSuperview];

  UIStackView* page = [UIStackView new];
  page.axis = UILayoutConstraintAxisVertical;
  page.spacing = 8;
  page.translatesAutoresizingMaskIntoConstraints = NO;
  [section addSubview:page];
  [NSLayoutConstraint activateConstraints:@[
    [page.topAnchor constraintEqualToAnchor:section.topAnchor],
    [page.bottomAnchor constraintEqualToAnchor:section.bottomAnchor],
    [page.leadingAnchor constraintEqualToAnchor:section.leadingAnchor],
    [page.trailingAnchor constraintEqualToAnchor:section.trailingAnchor],
  ]];

  switch (tab) {
    case kTabDisplay: [self buildDisplay:page]; break;
    case kTabPerformance: [self buildPerformance:page]; break;
    case kTabGame: [self buildGame:page]; break;
    case kTabControls: [self buildControls:page]; break;
    case kTabCheats: [self buildCheats:page]; break;
    default: [self buildSystem:page]; break;
  }
}

- (UIStackView*)card:(NSString*)header in:(UIStackView*)page {
  if (page.arrangedSubviews.count) [page setCustomSpacing:20 afterView:page.arrangedSubviews.lastObject];
  if (header) {
    UILabel* h = PSHeader(header);
    UIStackView* inset = [[UIStackView alloc] initWithArrangedSubviews:@[ h ]];
    inset.layoutMargins = UIEdgeInsetsMake(0, 4, 0, 4);
    inset.layoutMarginsRelativeArrangement = YES;
    [page addArrangedSubview:inset];
  }
  UIView* card = [UIView new];
  // The home screen's card is on its own background; in a pop-up the glass shows through.
  card.backgroundColor = page == _card ? PS_BG2 : [PS_BG colorWithAlphaComponent:0.5];
  card.layer.cornerRadius = 16;
  card.layer.cornerCurve = kCACornerCurveContinuous;
  UIStackView* s = [UIStackView new];
  s.axis = UILayoutConstraintAxisVertical;
  s.spacing = 14;
  s.translatesAutoresizingMaskIntoConstraints = NO;
  [card addSubview:s];
  [NSLayoutConstraint activateConstraints:@[
    [s.topAnchor constraintEqualToAnchor:card.topAnchor constant:16],
    [s.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-16],
    [s.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:18],
    [s.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-18],
  ]];
  [page addArrangedSubview:card];
  return s;
}

// "Label: value" with the label in white and the value in the primary colour.
- (UILabel*)field:(NSString*)label value:(NSString*)value size:(CGFloat)size {
  UILabel* l = PSBody(@"");
  NSMutableAttributedString* t = [[NSMutableAttributedString alloc]
      initWithString:[label stringByAppendingString:@" "]
          attributes:@{NSForegroundColorAttributeName : UIColor.whiteColor, NSFontAttributeName : [UIFont systemFontOfSize:size]}];
  [t appendAttributedString:[[NSAttributedString alloc]
                                initWithString:value
                                    attributes:@{NSForegroundColorAttributeName : PS_ACCENT,
                                                 NSFontAttributeName : [UIFont systemFontOfSize:size]}]];
  l.attributedText = t;
  return l;
}

// Career cash as DESIGN.md has it: "$1,000" (commas whatever the locale).
static NSString* PSCash(int64_t cash) {
  NSNumberFormatter* f = [NSNumberFormatter new];
  f.numberStyle = NSNumberFormatterDecimalStyle;
  f.usesGroupingSeparator = YES;
  f.groupingSeparator = @",";
  f.groupingSize = 3;
  f.maximumFractionDigits = 0;
  return [@"$" stringByAppendingString:[f stringFromNumber:@(cash)] ?: @"0"];
}

- (void)onSwitch:(UIView*)row do:(void (^)(BOOL))change {
  for (UIView* v in row.subviews)
    if ([v isKindOfClass:UISwitch.class])
      [(UISwitch*)v addAction:[UIAction actionWithHandler:^(UIAction* a) { change(((UISwitch*)a.sender).on); }]
             forControlEvents:UIControlEventValueChanged];
}

- (UIView*)toggle:(NSString*)title help:(NSString*)help on:(BOOL)on action:(SEL)action {
  UIStackView* text = [UIStackView new];
  text.axis = UILayoutConstraintAxisVertical;
  text.spacing = 2;
  UILabel* t = PSBody(title);
  t.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  [text addArrangedSubview:t];
  if (help) [text addArrangedSubview:PSHelp(help)];
  UISwitch* sw = [UISwitch new];
  sw.accessibilityLabel = title;
  sw.on = on;
  sw.onTintColor = PS_ACCENT;
  sw.thumbTintColor = UIColor.whiteColor;
  __weak PSLauncher* weakSelf = self;
  [sw addAction:[UIAction actionWithHandler:^(UIAction*) {  // (before what it does, which may build the tab again)
        PSLauncher* me = weakSelf;
        if (!me) return;
        me->_flipped = title;
        dispatch_async(dispatch_get_main_queue(), ^{ me->_flipped = nil; });
      }]
      forControlEvents:UIControlEventValueChanged];
  if (action) [sw addTarget:self action:action forControlEvents:UIControlEventValueChanged];
  [sw setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:@[ text, sw ]];
  row.alignment = UIStackViewAlignmentCenter;
  row.spacing = 12;
  return row;
}

// A setting chosen from a menu: the title on the left, the current choice on
// the right. The whole row is the button that opens the menu. Options `enabled`
// rejects are listed but greyed out, with `why` under them.
- (PSMenuButton*)dropdown:(NSString*)title
             values:(NSArray<NSString*>*)values
              names:(NSArray<NSString*>*)names
           selected:(NSString*)selected
            enabled:(BOOL (^)(NSString*))enabled
             onPick:(void (^)(NSString*))pick {
  return [self dropdown:title values:values names:names selected:selected enabled:enabled why:@"Not available yet" onPick:pick];
}
- (PSMenuButton*)dropdown:(NSString*)title
             values:(NSArray<NSString*>*)values
              names:(NSArray<NSString*>*)names
           selected:(NSString*)selected
            enabled:(BOOL (^)(NSString*))enabled
                why:(NSString*)why
             onPick:(void (^)(NSString*))pick {
  UILabel* t = PSBody(title);
  t.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  NSUInteger sel = [values indexOfObject:selected];
  UILabel* choice = PSBody(sel == NSNotFound ? @"—" : names[sel]);  // the selected option, next to the setting (DESIGN.md)
  choice.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
  choice.textColor = PS_ACCENT;
  choice.numberOfLines = 1;
  UIImage* chevron = [UIImage systemImageNamed:@"chevron.up.chevron.down"
                             withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:12
                                                                                               weight:UIImageSymbolWeightSemibold]];
  UIImageView* arrows = [[UIImageView alloc]
      initWithImage:[chevron imageWithTintColor:UIColor.whiteColor renderingMode:UIImageRenderingModeAlwaysOriginal]];
  for (UIView* v in @[ choice, arrows ]) {
    [v setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [v setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  }
  UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:@[ t, choice, arrows ]];
  row.alignment = UIStackViewAlignmentCenter;
  row.spacing = 12;
  [row setCustomSpacing:6 afterView:choice];
  [row.heightAnchor constraintGreaterThanOrEqualToConstant:32].active = YES;
  PSMenuButton* b = [[PSMenuButton alloc] initWithRow:row];
  b.isAccessibilityElement = YES;
  b.accessibilityLabel = title;
  b.accessibilityValue = choice.text;
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  __weak PSLauncher* weakSelf = self;
  for (NSUInteger i = 0; i < values.count; i++) {
    NSString* v = values[i];
    UIAction* a = [UIAction actionWithTitle:names[i] image:nil identifier:nil handler:^(UIAction*) {
      pick(v);
      [weakSelf changeTab];
    }];
    a.state = i == sel ? UIMenuElementStateOn : UIMenuElementStateOff;
    if (enabled && !enabled(v)) {
      a.attributes = UIMenuElementAttributesDisabled;
      a.subtitle = why;
    }
    [items addObject:a];
  }
  b.menu = [UIMenu menuWithTitle:@"" children:items];
  b.showsMenuAsPrimaryAction = YES;
  return b;
}

// A setting that can't be changed now: its switch or dropdown off-limits and its text dimmed.
- (void)grey:(UIView*)row {
  if ([row isKindOfClass:PSMenuButton.class]) {
    ((PSMenuButton*)row).enabled = NO;
    row.alpha = 0.4;
    return;
  }
  for (UIView* v in row.subviews) {
    if ([v isKindOfClass:UISwitch.class]) {
      ((UISwitch*)v).enabled = NO;
      continue;
    }
    v.alpha = 0.4;
  }
}

- (NSArray<NSString*>*)names:(NSArray<NSString*>*)values with:(NSString* (^)(NSString*))name {
  NSMutableArray* a = [NSMutableArray array];
  for (NSString* v in values) [a addObject:name(v)];
  return a;
}

- (UIButton*)filePicker:(NSString*)title action:(SEL)action {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];  // default text color
  [b setTitle:title forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:16];
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (UIView*)divider {
  UIView* v = [UIView new];
  v.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
  [v.heightAnchor constraintEqualToConstant:1].active = YES;
  return v;
}

- (void)buildDisplay:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Graphics" in:page];
  // Aspect Ratio: the game's 16:9, or the screen's own shape (src/runtime/aspect.h).
  {
    CGSize px = UIScreen.mainScreen.nativeBounds.size;
    BOOL wider = std::max(px.width, px.height) / std::max(1.0, double(std::min(px.width, px.height))) > 16.0 / 9 + 0.01;
    PSMenuButton* ar = [self dropdown:@"Aspect Ratio"
                               values:@[ @"game", @"fill" ]
                                names:@[ @"16:9 (Game)", PSSettings.screenRatioName ]
                             selected:st.aspectRatio
                              enabled:^BOOL(NSString* v) { return [v isEqualToString:@"game"] || wider; }
                               onPick:^(NSString* v) {
                                 st.aspectRatio = v;
                                 [st save];
                               }];
    [ar addHelp:PSHelp(@"HUD & Menu elements keep 16:9 position")];
    [s addArrangedSubview:ar];
    [s addArrangedSubview:[self divider]];
  }
  // Render scale: a slider in percent of the game's 1280x720 (25-200%, steps of 5).
  UIStackView* res = [UIStackView new];
  res.axis = UILayoutConstraintAxisVertical;
  res.spacing = 10;
  UILabel* scaleValue = PSBody([NSString stringWithFormat:@"Render Scale %ld%%", (long)st.renderScale]);
  UISlider* scale = [UISlider new];
  scale.minimumValue = 25;
  scale.maximumValue = 200;
  scale.value = float(st.renderScale);
  scale.padStep = 5;
  scale.minimumTrackTintColor = PS_ACCENT;
  scale.thumbTintColor = UIColor.whiteColor;
  UILabel* scaleHelp = PSHelp([PSSettings renderScaleHelp:st.renderScale]);
  __weak PSLauncher* weak = self;
  [scale addAction:[UIAction actionWithHandler:^(UIAction*) {
           NSInteger v = lroundf(scale.value / 5) * 5;  // steps of 5%
           scale.value = float(v);
           scaleValue.text = [NSString stringWithFormat:@"Render Scale %ld%%", (long)v];
           scaleHelp.text = [PSSettings renderScaleHelp:v];
           st.renderScale = v;
           [weak showDrawnSize];
         }]
   forControlEvents:UIControlEventValueChanged];
  [scale addAction:[UIAction actionWithHandler:^(UIAction*) { [st save]; }]
   forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  [res addArrangedSubview:scaleValue];
  [res addArrangedSubview:scale];
  [res setCustomSpacing:4 afterView:scale];
  [res addArrangedSubview:scaleHelp];
  [s addArrangedSubview:res];
  [s addArrangedSubview:[self divider]];
  NSArray* modes = PSSettings.antiAliasingModes;
  [s addArrangedSubview:[self dropdown:@"Anti-Aliasing"
                                 values:modes
                                  names:[self names:modes with:^(NSString* v) { return [PSSettings antiAliasingName:v]; }]
                               selected:st.usedAntiAliasing
                                enabled:^BOOL(NSString* v) { return [st canUseAntiAliasing:v]; }
                                    why:@"Not with MetalFX Upscaling"
                                 onPick:^(NSString* v) {
                                   st.antiAliasing = v;
                                   [st save];
                                 }]];
  [s addArrangedSubview:[self divider]];
  NSArray* anisos = PSSettings.anisotropicFilterings;
  [s addArrangedSubview:[self dropdown:@"Anisotropic Filtering"
                                values:anisos
                                 names:[self names:anisos with:^(NSString* v) { return [PSSettings anisotropicFilteringName:v]; }]
                              selected:st.anisotropicFiltering
                               enabled:nil
                                onPick:^(NSString* v) {
                                  st.anisotropicFiltering = v;
                                  [st save];
                                }]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Extended Mipmaps"
                                help:@"Adds the smaller texture sizes the game leaves out, so thin lines far away (fences, "
                                     @"barriers, road markings) shimmer less. Far-off textures look a little softer than "
                                     @"on the console."
                                  on:st.extendMipmaps
                              action:@selector(mipmapsChanged:)]];
  [s addArrangedSubview:[self divider]];
  {  // Reflection Quality: a multiple of the game's own round maps (256x256)
    PSMenuButton* refl = [self dropdown:@"Reflection Quality"
                                 values:@[ @"300", @"200", @"100", @"75", @"50" ]
                                  names:@[ @"Ultra", @"High", @"Normal (Game)", @"Low", @"Very Low" ]
                               selected:[NSString stringWithFormat:@"%ld", (long)st.reflectionScale]
                                enabled:nil
                                 onPick:^(NSString* v) {
                                   st.reflectionScale = v.integerValue;
                                   [st save];
                                 }];
    [refl addHelp:PSHelp(@"The reflections on cars. Normal is the game's own (recommended). High and Ultra increase battery "
                         @"usage and heat.")];
    [s addArrangedSubview:refl];
  }
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self dropdown:@"Shadow Quality"
                                 values:@[ @"200", @"150", @"100", @"75", @"50", @"0" ]
                                  names:@[ @"Ultra", @"High", @"Normal (Game)", @"Low", @"Very Low", @"Off" ]
                               selected:[NSString stringWithFormat:@"%ld", (long)st.shadowQuality]
                                enabled:nil
                                 onPick:^(NSString* v) {
                                   st.shadowQuality = v.integerValue;
                                   [st save];
                                 }]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Motion Blur" help:nil on:st.motionBlur action:@selector(motionBlurChanged:)]];

  s = [self card:@"Upscaling" in:page];
  {  // MetalFX: the game drawn smaller, then upscaled to the Render Scale's size
    UIView* fx = [self toggle:@"MetalFX Upscaling"
                         help:@"Draws the game at a lower resolution and upscales it to the Render Scale's. Native "
                              @"draws at the full resolution, so it increases battery usage and heat. Works best with "
                              @"Anti-Aliasing on; Bilinear and TAA can't be used with it."
                           on:st.upscales
                       action:@selector(upscalingChanged:)];
    if (!PSSettings.upscalingSupported) [self grey:fx];
    [s addArrangedSubview:fx];
    [s addArrangedSubview:[self divider]];
    NSArray* targets = PSSettings.upscalingTargets;
    PSMenuButton* pick = [self dropdown:@"Upscaling Target"
                                 values:targets
                                  names:[self names:targets with:^(NSString* v) { return [PSSettings upscalingTargetName:v]; }]
                               selected:st.upscalingTarget
                                enabled:nil
                                 onPick:^(NSString* v) {
                                   st.upscalingTarget = v;
                                   [st save];
                                 }];
    if (st.upscales) {
      UILabel* drawn = PSHelp(@"");
      _drawnHelp = drawn;
      [self showDrawnSize];
      [pick addHelp:drawn];
    } else {
      [self grey:pick];
    }
    [s addArrangedSubview:pick];
  }

  s = [self card:@"Frame Rate" in:page];
  {  // Frame Rate: 30 (default) to 120; 48, 80 and 120 need a 120 Hz screen to be paced evenly
    BOOL hz120 = PSSettings.screenIs120Hz;
    UIStackView* fr = [UIStackView new];
    fr.axis = UILayoutConstraintAxisVertical;
    fr.spacing = 4;
    [fr addArrangedSubview:[self dropdown:@"Frame Rate Limit"
                                   values:@[ @"30", @"48", @"60", @"80", @"120" ]
                                    names:@[ @"30", @"48", @"60", @"80", @"120" ]
                                 selected:[NSString stringWithFormat:@"%ld", (long)st.frameRate]
                                  enabled:^BOOL(NSString* v) { return hz120 || [PSSettings frameRateSuits60Hz:v.integerValue]; }
                                   onPick:^(NSString* v) {
                                     st.frameRate = v.integerValue;
                                     [st save];
                                   }]];
    [s addArrangedSubview:fr];
  }
  [s addArrangedSubview:[self divider]];
  UIView* match = [self toggle:@"Match Screen Refresh Rate"
                          help:@"Sets the device's screen refresh rate to match the Frame Rate Limit. Above 60Hz only on "
                               @"devices that support it."
                            on:st.matchRefresh
                        action:@selector(matchRefreshChanged:)];
  if (!PSSettings.screenIs120Hz) [self grey:match];
  [s addArrangedSubview:match];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Frame Buffer"
                                help:@"Adds one frame of latency to the display to smooth out frames"
                                  on:st.frameBuffer
                              action:@selector(frameBufferChanged:)]];
  if (st.frameBuffer)
    [s addArrangedSubview:[self toggle:@"Triple Buffer"
                                  help:@"Queues a second frame: absorbs slow frames, adds another frame of latency"
                                    on:st.tripleBuffer
                                action:@selector(tripleBufferChanged:)]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Hold frames when late"
                                help:@"A late frame waits for the next frame slot, keeping an even pace; the frame before "
                                     @"it stays on screen a little longer"
                                  on:st.holdLateFrames
                              action:@selector(holdLateChanged:)]];

  s = [self card:@"Stats Overlay" in:page];
  // The performance overlay shows FPS itself: while it is on, the counter's
  // switch is greyed out (kept, not hidden).
  BOOL overlayOn = ![st.performanceOverlay isEqualToString:@"off"];
  UIView* fps = [self toggle:@"Show FPS Counter" help:nil on:st.showFpsCounter action:@selector(fpsChanged:)];
  if (overlayOn) [self grey:fps];
  [s addArrangedSubview:fps];
  if (st.showFpsCounter || overlayOn)  // (the overlay starts in the same corner)
    [s addArrangedSubview:[self dropdown:@"Position"
                                  values:@[ @"left", @"right" ]
                                   names:@[ @"Left", @"Right" ]
                                selected:st.fpsCounterPosition
                                 enabled:nil
                                  onPick:^(NSString* v) {
                                    st.fpsCounterPosition = v;
                                    st.overlayMoved = NO;  // (dragged elsewhere before: it goes there now)
                                    [st save];
                                  }]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self dropdown:@"Performance Overlay"
                                   values:@[ @"off", @"minimal", @"detailed", @"custom" ]
                                    names:@[ @"Off", @"Minimal", @"Detailed", @"Custom" ]
                                 selected:st.performanceOverlay
                                  enabled:nil
                                   onPick:^(NSString* v) {
                                     st.performanceOverlay = v;
                                     [st save];
                                   }]];
  if ([st.performanceOverlay isEqualToString:@"custom"]) {
    for (NSString* metric in PSSettings.overlayMetrics)
      [s addArrangedSubview:[self toggle:metric help:nil on:[st showsOverlayMetric:metric]
                                  action:@selector(overlayMetricChanged:)]];
  }
  [s addArrangedSubview:[self divider]];
  // Opacity of the FPS counter and the performance overlay: 5-100%, steps of 5.
  UIStackView* opacity = PSOverlayOpacityControl(nil);
  for (UIView* v in opacity.arrangedSubviews)  // (shared with the in-game menu, which keeps its own colour)
    if ([v isKindOfClass:UISlider.class]) ((UISlider*)v).minimumTrackTintColor = PS_ACCENT;
  [s addArrangedSubview:opacity];
}

// Performance (0.1.3, docs/MILESTONES.md): a preset, or each of its settings (Custom). They take
// effect at the next Play (Game.mm: applyFrameRate, and before boot).
- (void)buildPerformance:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Performance" in:page];
  NSArray* presets = PSSettings.performancePresets;
  PSMenuButton* preset = [self dropdown:@"Preset"
                                 values:presets
                                  names:[self names:presets with:^(NSString* v) { return [PSSettings performancePresetName:v]; }]
                               selected:st.performancePreset
                                enabled:nil
                                 onPick:^(NSString* v) {
                                   st.performancePreset = v;
                                   [st save];
                                 }];
  [preset addHelp:PSHelp([st performancePresetHelp:st.performancePreset])];
  [s addArrangedSubview:preset];
  if (![st.performancePreset isEqualToString:@"custom"]) return;

  s = [self card:@"Custom" in:page];
  NSString* (^num)(NSInteger) = ^(NSInteger v) { return [NSString stringWithFormat:@"%ld", (long)v]; };
  // A frame rate dropdown: "0" is Off.
  PSMenuButton* (^fpsCap)(NSString*, NSArray<NSString*>*, NSInteger, void (^)(NSInteger)) =
      ^(NSString* title, NSArray<NSString*>* values, NSInteger now, void (^set)(NSInteger)) {
        NSMutableArray* names = [NSMutableArray array];
        for (NSString* v in values) [names addObject:v.integerValue ? v : @"Off"];
        return [self dropdown:title values:values names:names selected:num(now) enabled:nil onPick:^(NSString* v) {
          set(v.integerValue);
          [st save];
        }];
      };
  PSMenuButton* ecores = [self dropdown:@"GPU Thread on E-Cores at"
                                 values:@[ @"0", @"30", @"48", @"60" ]
                                  names:@[ @"Never", @"30FPS", @"48FPS & below", @"60FPS & below" ]
                               selected:num(st.customEcoresUpTo)
                                enabled:nil
                                 onPick:^(NSString* v) {
                                   st.customEcoresUpTo = v.integerValue;
                                   [st save];
                                 }];
  [ecores addHelp:PSHelp(@"The game's GPU work runs on the power-saving cores at this frame rate and below: less "
                         @"battery usage and heat, a little more latency")];
  [s addArrangedSubview:ecores];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:fpsCap(@"FPS Limit at Fair Temp.", @[ @"0", @"30", @"48", @"60" ], st.customFairCap,
                               ^(NSInteger v) { st.customFairCap = v; })];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:fpsCap(@"FPS Limit at Serious Temp.", @[ @"0", @"30", @"48" ], st.customSeriousCap,
                               ^(NSInteger v) { st.customSeriousCap = v; })];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:fpsCap(@"FPS Limit at 50% Battery", @[ @"0", @"30", @"48", @"60" ], st.customBattery50Cap,
                               ^(NSInteger v) { st.customBattery50Cap = v; })];
  [s addArrangedSubview:[self divider]];
  PSMenuButton* low = fpsCap(@"FPS Limit at 20% Battery", @[ @"0", @"30", @"48" ], st.customBattery20Cap,
                             ^(NSInteger v) { st.customBattery20Cap = v; });
  [low addHelp:PSHelp(@"Battery limits apply while the device isn't charging. The lowest limit that applies is used")];
  [s addArrangedSubview:low];
}

- (void)showDrawnSize {
  PSSettings* st = PSSettings.shared;
  _drawnHelp.text = [@"Internal resolution: " stringByAppendingString:[PSSettings renderSize:st.drawnScale]];
}

- (void)overlayMetricChanged:(UISwitch*)sender {
  PSSettings* st = PSSettings.shared;
  NSMutableSet* hidden = [st.hiddenOverlayMetrics mutableCopy];
  if (sender.on) [hidden removeObject:sender.accessibilityLabel];
  else [hidden addObject:sender.accessibilityLabel];
  st.hiddenOverlayMetrics = hidden;
  [st save];
}

- (void)buildControls:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Controller" in:page];
  GCController* pad = nil;
  for (GCController* c in GCController.controllers)
    if (c.extendedGamepad) {
      pad = c;
      break;
    }
  if (pad) {
    [s addArrangedSubview:[self field:@"Connected:" value:pad.vendorName ?: @"Controller" size:16]];
  } else {
    UILabel* none = PSBody(@"Connected: None");
    none.font = [UIFont systemFontOfSize:16];
    [s addArrangedSubview:none];
  }
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self remapRow]];
  [s addArrangedSubview:[self divider]];

  UIStackView* rumble = [UIStackView new];
  rumble.axis = UILayoutConstraintAxisVertical;
  rumble.spacing = 10;
  [rumble addArrangedSubview:[self toggle:@"Rumble" help:nil on:st.rumble action:@selector(rumbleChanged:)]];
  if (st.rumble) {
    UILabel* value = PSBody([NSString stringWithFormat:@"Rumble strength %g", st.rumbleStrength]);
    UISlider* slider = [UISlider new];
    slider.minimumValue = 0;
    slider.maximumValue = 16;
    slider.value = float(st.rumbleStrength);
    slider.padStep = 0.5;
    slider.minimumTrackTintColor = PS_ACCENT;
    slider.thumbTintColor = UIColor.whiteColor;
    [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
              float v = roundf(slider.value * 2) / 2;  // steps of 0.5
              slider.value = v;
              value.text = [NSString stringWithFormat:@"Rumble strength %g", double(v)];
              st.rumbleStrength = v;
            }]
     forControlEvents:UIControlEventValueChanged];
    [slider addAction:[UIAction actionWithHandler:^(UIAction*) { [st save]; }]
     forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
    [rumble addArrangedSubview:value];
    [rumble addArrangedSubview:slider];
  }
  [s addArrangedSubview:rumble];
  [s addArrangedSubview:[self divider]];

  NSArray* zones = PSSettings.deadzones;
  NSArray* zoneNames = [self names:zones with:^(NSString* v) { return [PSSettings deadzoneName:v]; }];
  [s addArrangedSubview:[self dropdown:@"Left stick deadzone"
                                values:zones
                                 names:zoneNames
                              selected:st.leftStickDeadzone
                               enabled:nil
                                onPick:^(NSString* v) {
                                  st.leftStickDeadzone = v;
                                  [st save];
                                }]];
  [s addArrangedSubview:[self dropdown:@"Right stick deadzone"
                                values:zones
                                 names:zoneNames
                              selected:st.rightStickDeadzone
                               enabled:nil
                                onPick:^(NSString* v) {
                                  st.rightStickDeadzone = v;
                                  [st save];
                                }]];
  [self gyroSettings:page];
  [self touchSettings:page];
}

// "Remap Controls": a row that opens its sheet (Remap.h).
- (UIView*)remapRow {
  return [self row:@"Remap Controls" help:@"Set in-game controls to Configuration 1" opens:^UIViewController* { return PSRemapSheet(); }];
}

// A row that opens a screen of its own.
- (UIView*)row:(NSString*)title help:(NSString*)help opens:(UIViewController* (^)(void))screen {
  UIButton* row = [UIButton buttonWithType:UIButtonTypeCustom];
  row.accessibilityLabel = title;
  UILabel* t = PSBody(title);
  t.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  UIStackView* text = [[UIStackView alloc] initWithArrangedSubviews:@[ t, PSHelp(help) ]];
  text.axis = UILayoutConstraintAxisVertical;
  text.spacing = 2;
  UIImageView* chevron = [[UIImageView alloc]
      initWithImage:[UIImage systemImageNamed:@"chevron.right"
                            withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:14 weight:UIImageSymbolWeightSemibold]]];
  chevron.tintColor = [UIColor colorWithWhite:1 alpha:0.55];
  [chevron setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UIStackView* line = [[UIStackView alloc] initWithArrangedSubviews:@[ text, chevron ]];
  line.spacing = 10;
  line.alignment = UIStackViewAlignmentCenter;
  line.userInteractionEnabled = NO;
  line.translatesAutoresizingMaskIntoConstraints = NO;
  [row addSubview:line];
  [NSLayoutConstraint activateConstraints:@[
    [line.topAnchor constraintEqualToAnchor:row.topAnchor],
    [line.bottomAnchor constraintEqualToAnchor:row.bottomAnchor],
    [line.leadingAnchor constraintEqualToAnchor:row.leadingAnchor],
    [line.trailingAnchor constraintEqualToAnchor:row.trailingAnchor],
  ]];
  __weak PSLauncher* weakSelf = self;
  [row addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf show:screen()]; }]
      forControlEvents:UIControlEventTouchUpInside];
  return row;
}

// "Gyro Settings": steering with the phone turned like a wheel (Gyro.h). The rest only shows while
// it is on, as Rumble strength does. The in-game menu has the same (Controls > Gyro Settings).
- (void)gyroSettings:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Gyro Settings" in:page];
  const BOOL has = PSGyro.available;
  UIView* enable = [self toggle:@"Enable Gyro Steering"
                           help:has ? @"Enables your phone's gyro to steer the car. Only while you drive; menus are not "
                                      @"affected"
                                    : @"This device has no gyroscope"
                             on:st.gyroSteering && has
                         action:@selector(gyroChanged:)];
  if (!has) [self grey:enable];
  [s addArrangedSubview:enable];
  if (!st.gyroSteering || !has) return;
  [s addArrangedSubview:[self divider]];
  NSMutableArray<NSString*>* values = [NSMutableArray array];
  NSMutableArray<NSString*>* names = [NSMutableArray array];
  for (NSNumber* n in PSSettings.gyroRotations) {
    [values addObject:n.stringValue];
    [names addObject:[n.stringValue stringByAppendingString:@"°"]];
  }
  PSMenuButton* rotation = [self dropdown:@"Max. Rotation"
                                   values:values
                                    names:names
                                 selected:[NSString stringWithFormat:@"%ld", (long)st.gyroMaxRotation]
                                  enabled:nil
                                   onPick:^(NSString* v) {
                                     st.gyroMaxRotation = v.integerValue;
                                     [st save];
                                   }];
  [rotation addHelp:PSHelp(@"How far the phone turns to full steering lock")];
  [s addArrangedSubview:rotation];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self gyroSlider:@"Deadzone"
                                    help:@"How far the phone turns from straight before it steers"
                                     min:0
                                     max:2
                                    step:0.1
                                   value:st.gyroDeadzone
                                  format:@"%.1f°"
                                  change:^(double v) { st.gyroDeadzone = v; }]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Roll Overlay"
                                help:@"Shows how far your phone is turned, while you drive"
                                  on:st.gyroRollOverlay
                              action:@selector(gyroOverlayChanged:)]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Camera Roll"
                                help:@"The game's camera rolls with your phone, so the horizon stays level"
                                  on:st.gyroCameraRoll
                              action:@selector(gyroCameraRollChanged:)]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Look Into Corners"
                                help:@"Turns the view a little into the corner as you steer with your phone. Only in the "
                                     @"game's hood and bumper cameras"
                                  on:st.gyroCameraLook
                              action:@selector(gyroCameraLookChanged:)]];
}

// "<title> <value>", the help text and the slider in steps of `step`; saved when let go.
- (UIView*)gyroSlider:(NSString*)title
                 help:(NSString*)help
                  min:(double)min
                  max:(double)max
                 step:(double)step
                value:(double)value
               format:(NSString*)format
               change:(void (^)(double v))change {
  NSString* (^text)(double) = ^(double v) {
    return [NSString stringWithFormat:@"%@ %@", title, [NSString stringWithFormat:format, v]];
  };
  UILabel* label = PSBody(text(value));
  label.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  UISlider* slider = [UISlider new];
  slider.accessibilityLabel = title;
  slider.minimumValue = float(min);
  slider.maximumValue = float(max);
  slider.value = float(value);
  slider.padStep = float(step);
  slider.minimumTrackTintColor = PS_ACCENT;
  slider.thumbTintColor = UIColor.whiteColor;
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) {
            const double v = std::clamp(std::round(double(slider.value) / step) * step, min, max);
            slider.value = float(v);
            label.text = text(v);
            change(v);
          }]
   forControlEvents:UIControlEventValueChanged];
  [slider addAction:[UIAction actionWithHandler:^(UIAction*) { [PSSettings.shared save]; }]
   forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  UIStackView* v = [[UIStackView alloc] initWithArrangedSubviews:@[ label, PSHelp(help), slider ]];
  v.axis = UILayoutConstraintAxisVertical;
  v.spacing = 10;
  [v setCustomSpacing:2 afterView:label];
  return v;
}

// "Touch Controls": driving with the fingers, without a controller (TouchDrive.h).
- (void)touchSettings:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Touch Controls" in:page];
  NSArray<NSString*>* modes = PSSettings.touchSteerings;
  PSMenuButton* mode = [self dropdown:@"Steering Mode"
                               values:modes
                                names:[self names:modes with:^(NSString* v) { return [PSSettings touchSteeringName:v]; }]
                             selected:st.touchSteering
                              enabled:nil
                               onPick:^(NSString* v) {
                                 st.touchSteering = v;
                                 [st save];
                               }];
  [mode addHelp:PSHelp(@"Touch controls show while you drive when no controller is connected, or when you tap the screen. Set "
                       @"in-game controls to Configuration 1")];
  [s addArrangedSubview:mode];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self row:@"Edit Positions"
                             help:@"Move the touch controls where you want them, and change their size"
                            opens:^UIViewController* { return [PSTouchEditor new]; }]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self gyroSlider:@"Opacity"
                                    help:@"How solid the touch controls look. For the speedometer, only its background changes"
                                     min:10
                                     max:100
                                    step:5
                                   value:st.touchOpacity
                                  format:@"%.0f%%"
                                  change:^(double v) { st.touchOpacity = lround(v); }]];
  [s addArrangedSubview:[self divider]];
  const BOOL haptics = CHHapticEngine.capabilitiesForHardware.supportsHaptics;
  UIView* vibration = [self toggle:@"Phone Vibration"
                              help:haptics ? @"Vibrates your phone where a controller would rumble"
                                           : @"This device has no haptics"
                                on:st.phoneVibration && haptics
                            action:@selector(phoneVibrationChanged:)];
  if (!haptics) [self grey:vibration];
  [s addArrangedSubview:vibration];
}

- (void)phoneVibrationChanged:(UISwitch*)sw {
  PSSettings.shared.phoneVibration = sw.on;
  [PSSettings.shared save];
}

- (void)gyroOverlayChanged:(UISwitch*)sw {
  PSSettings.shared.gyroRollOverlay = sw.on;
  [PSSettings.shared save];
}

- (void)gyroCameraRollChanged:(UISwitch*)sw {
  PSSettings.shared.gyroCameraRoll = sw.on;
  [PSSettings.shared save];
}

- (void)gyroCameraLookChanged:(UISwitch*)sw {
  PSSettings.shared.gyroCameraLook = sw.on;
  [PSSettings.shared save];
}

- (void)gyroChanged:(UISwitch*)sw {
  PSSettings.shared.gyroSteering = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}

// Of something that opens: to the right while it is closed, down while it is open.
static UIImage* PSChevron(BOOL open) {
  UIImage* i = [UIImage systemImageNamed:open ? @"chevron.down" : @"chevron.right"
                       withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:12
                                                                                         weight:UIImageSymbolWeightSemibold]];
  return [i imageWithTintColor:PS_ACCENT renderingMode:UIImageRenderingModeAlwaysOriginal];
}

// A built-in mod: its switch, and below it who made it, a link to its page. With `link` only that text is the link
// (for an address too long to show).
- (UIView*)mod:(NSString*)title
          help:(NSString*)help
          from:(NSString*)from
          page:(NSString*)page
          link:(NSString*)link
            on:(BOOL)on
       enabled:(BOOL)enabled
      onChange:(void (^)(BOOL))change {
  UIView* row = [self toggle:title help:help on:on action:nil];
  __weak PSLauncher* weakSelf = self;
  [self onSwitch:row do:^(BOOL on) {
    change(on);
    [PSSettings.shared save];
    [weakSelf changeTab];
  }];
  if (!enabled) [self grey:row];
  UIButton* who = PSLink(link ?: [NSString stringWithFormat:@"By %@ · %@", from, page], [@"https://" stringByAppendingString:page]);
  who.titleLabel.adjustsFontSizeToFitWidth = YES;
  who.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  who.accessibilityHint = @"Opens the mod's page";
  UIView* credit = who;
  if (link) {
    UILabel* by = PSBody([NSString stringWithFormat:@"By %@ ·", from]);
    by.font = [UIFont systemFontOfSize:13];
    by.textColor = PS_ACCENT;
    [by setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    UIStackView* line = [[UIStackView alloc] initWithArrangedSubviews:@[ by, who ]];
    line.alignment = UIStackViewAlignmentCenter;
    line.spacing = 4;
    credit = line;
  }
  UIStackView* all = [[UIStackView alloc] initWithArrangedSubviews:@[ row, credit ]];
  all.axis = UILayoutConstraintAxisVertical;
  all.spacing = 2;
  return all;
}

// "Extra Options" under a mod that is on: closed at first, a tap opens or closes
// it. The stack its options go into, or nil while it is closed.
- (UIStackView*)extraOptions:(NSString*)mod in:(UIStackView*)s {
  if (!_openOptions) _openOptions = [NSMutableSet set];
  BOOL open = [_openOptions containsObject:mod];
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  [b setTitle:@"Extra Options" forState:UIControlStateNormal];
  [b setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  [b setImage:PSChevron(open) forState:UIControlStateNormal];
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  b.titleEdgeInsets = UIEdgeInsetsMake(0, 8, 0, -8);
  b.contentEdgeInsets = UIEdgeInsetsMake(0, 0, 0, 8);
  b.accessibilityValue = open ? @"Expanded" : @"Collapsed";
  [b.heightAnchor constraintGreaterThanOrEqualToConstant:32].active = YES;
  __weak PSLauncher* weakSelf = self;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) {
       PSLauncher* me = weakSelf;
       if (!me) return;
       if (open) [me->_openOptions removeObject:mod];
       else [me->_openOptions addObject:mod];
       [me changeTab];
     }]
      forControlEvents:UIControlEventTouchUpInside];
  [s addArrangedSubview:b];
  if (!open) return nil;
  UIStackView* o = [UIStackView new];
  o.axis = UILayoutConstraintAxisVertical;
  o.spacing = 14;
  o.layoutMargins = UIEdgeInsetsMake(0, 20, 0, 0);  // (under the title, not the chevron)
  o.layoutMarginsRelativeArrangement = YES;
  [s addArrangedSubview:o];
  return o;
}

// Options of a mod, in its "Extra Options" (PSSettings modOption:).
- (PSMenuButton*)option:(NSString*)title name:(NSString*)name names:(NSArray<NSString*>*)names in:(UIStackView*)s {
  PSSettings* st = PSSettings.shared;
  PSMenuButton* b = [self dropdown:title
                            values:PSSettings.modOptionValues[name]
                             names:names
                          selected:[st modOption:name]
                           enabled:nil
                            onPick:^(NSString* v) {
                              [st setModOption:name to:v];
                              [st save];
                            }];
  [s addArrangedSubview:b];
  return b;
}

// One with choices under it: the page is built again, to show or hide them.
- (void)partToggle:(NSString*)title help:(NSString*)help name:(NSString*)name in:(UIStackView*)s {
  UIView* row = [self toggle:title help:help on:[PSSettings.shared modOptionOn:name] action:nil];
  __weak PSLauncher* weakSelf = self;
  [self onSwitch:row do:^(BOOL on) {
    [PSSettings.shared setModOption:name to:on ? @"on" : @"off"];
    [PSSettings.shared save];
    [weakSelf changeTab];
  }];
  [s addArrangedSubview:row];
}

- (void)optionToggle:(NSString*)title help:(NSString*)help name:(NSString*)name in:(UIStackView*)s {
  PSSettings* st = PSSettings.shared;
  UIView* row = [self toggle:title help:help on:[[st modOption:name] isEqualToString:@"on"] action:nil];
  [self onSwitch:row do:^(BOOL on) {
    [st setModOption:name to:on ? @"on" : @"off"];
    [st save];
  }];
  [s addArrangedSubview:row];
}

// ---- the overhauls: the player's own downloads (Mods.h) ----

static NSString* PSModSetting(PSMod mod) { return @[ @"directorsCut", @"reformed", @"exposed", @"" ][NSUInteger(mod)]; }

- (void)buildOverhauls:(UIStackView*)page {
  UIStackView* s = [self card:@"Overhauls" in:page];
  BOOL any = NO;
  for (NSInteger i = 0; i < kPSModCount; i++) any |= PSBuiltModDir(PSMod(i)) != nil || [self foundMod:PSMod(i)] != nil;
  if (!any) {
    [s addArrangedSubview:PSSubheader(@"No mods found")];
    [s addArrangedSubview:PSHelp([NSString stringWithFormat:
        @"These mods are supported. Put a mod's download, as it is, in the \"mods\" folder: in Files, On My %@ › Undercover › mods. "
        @"Or choose it below. The app then installs it, made over for this version of the game. You can have one of them, or all.",
        UIDevice.currentDevice.model])];
  }
  // (only one can be on: while one is, the others are greyed out)
  [self overhaul:PSModDirectorsCut
            help:@"New lighting, handling and camera, tougher police and faster rivals"
            from:@"5PKDrive"
            page:@"nfsmods.xyz/mod/7696"
              in:s];
  [s addArrangedSubview:[self divider]];
  [self overhaul:PSModReformed
            help:@"New cars, sounds, handling, lighting, skies, races and rivals"
            from:@"LegSolo and the Reformed team"
            page:@"nfsmods.xyz/mod/1998"
              in:s];
  [s addArrangedSubview:[self divider]];
  [self overhaul:PSModExposed
            help:@"New cars, rivals, handling, visuals, HUD and police"
            from:@"needeka, dark55588 and the UCE team"
            page:@"nfsmods.xyz/mod/4014"
              in:s];
  [s addArrangedSubview:[self divider]];
  for (NSString* line in _odd) [s addArrangedSubview:PSHelp(line)];
  [s addArrangedSubview:[self picker:@"Choose Mod from Files"
                                help:@"Accepts the download of one of these mods (.zip, .7z or .rar), whatever its name"
                              action:@selector(pickMod)]];
  if (NSURL* other = PSOtherModsFolder())
    [s addArrangedSubview:[self picker:@"Stop Using the Other Folder"
                                  help:[NSString stringWithFormat:@"The app also looks for mods in \"%@\"", other.lastPathComponent]
                                action:@selector(dropModFolder)]];
  else
    [s addArrangedSubview:[self picker:@"Use Another Folder"
                                  help:@"A \"mods\" folder in Downloads, for example. iOS lets the app look there once you have chosen it"
                                action:@selector(pickModFolder)]];
}

- (PSFoundMod*)foundMod:(PSMod)mod {
  for (PSFoundMod* f in _found)
    if (f.mod == mod) return f;
  return nil;
}

// One of them: its switch and options once it is built, else what is missing.
- (void)overhaul:(PSMod)mod help:(NSString*)help from:(NSString*)from page:(NSString*)page in:(UIStackView*)s {
  PSSettings* st = PSSettings.shared;
  NSString *name = PSModSetting(mod), *used = st.usedOverhaul;
  if (PSBuiltModDir(mod)) {
    const BOOL on = [used isEqualToString:name];
    UIStackView* row = (UIStackView*)[self mod:PSModName(mod)
                                          help:help
                                          from:from
                                          page:page
                                          link:nil
                                            on:on
                                       enabled:on || [used isEqualToString:@"off"]
                                      onChange:^(BOOL on) { st.overhaul = on ? name : @"off"; }];
    [row addArrangedSubview:[self removeButton:mod]];
    [s addArrangedSubview:row];
    if (UIStackView* o = on ? [self extraOptions:name in:s] : nil) [self rowsOf:mod in:o];
    return;
  }
  UIStackView* row = [UIStackView new];
  row.axis = UILayoutConstraintAxisVertical;
  row.spacing = 2;
  UILabel* title = PSBody(PSModName(mod));
  title.textColor = [UIColor colorWithWhite:1 alpha:0.4];
  [row addArrangedSubview:title];
  [row addArrangedSubview:PSHelp(help)];
  PSFoundMod* found = [self foundMod:mod];
  NSString* state = [NSString stringWithFormat:@"Not found: %@", PSModDownload(mod)];
  if (found) {
    NSString* file = found.url.lastPathComponent;
    NSString* error = _modErrors[found.mark];
    state = error ? [NSString stringWithFormat:@"%@ wasn't installed: %@", file, error]
            : _iso.isUS ? [NSString stringWithFormat:@"Found: %@", file]
                        : [NSString stringWithFormat:@"Found: %@. It is installed once the game's ISO is loaded", file];
  } else if (PSModIsOutdated(mod)) {
    state = [NSString stringWithFormat:@"This version of the app has to install it again: add %@ once more", PSModDownload(mod)];
  }
  [row addArrangedSubview:PSHelp(state)];
  UIButton* who = PSLink([NSString stringWithFormat:@"By %@ · %@", from, page], [@"https://" stringByAppendingString:page]);
  who.titleLabel.adjustsFontSizeToFitWidth = YES;
  who.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  who.accessibilityHint = @"Opens the mod's page";
  [row addArrangedSubview:who];
  if (found && _iso.isUS) {
    __weak PSLauncher* weakSelf = self;
    [row addArrangedSubview:[self smallButton:@"Install" color:UIColor.systemBlueColor do:^{ [weakSelf buildMods:@[ found ]]; }]];
  }
  [s addArrangedSubview:row];
}

- (UIButton*)smallButton:(NSString*)title color:(UIColor*)color do:(void (^)(void))action {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  [b setTitle:title forState:UIControlStateNormal];
  [b setTitleColor:color forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:14];
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  [b.heightAnchor constraintGreaterThanOrEqualToConstant:30].active = YES;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) { action(); }] forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (UIButton*)removeButton:(PSMod)mod {
  __weak PSLauncher* weakSelf = self;
  UIButton* b = [self smallButton:[NSString stringWithFormat:@"Remove (%@)", PSFormatBytes(PSBuiltModBytes(mod))]
                            color:UIColor.systemRedColor
                               do:^{ [weakSelf askRemoveMod:mod]; }];
  b.accessibilityLabel = [NSString stringWithFormat:@"Remove %@, %@", PSModName(mod), PSFormatBytes(PSBuiltModBytes(mod))];
  return b;
}

- (void)askRemoveMod:(PSMod)mod {
  UIViewController* over = [self front];
  if (over != self && ![over isKindOfClass:PSSheet.class]) return;  // (tapped twice)
  PSAlert* a = [[PSAlert alloc] initWithTitle:[NSString stringWithFormat:@"Remove %@?", PSModName(mod)]
                                      message:[NSString stringWithFormat:@"What the app installed for it (%@) is deleted. The mod's download, your saves and the "
                                                                         @"game stay as they are.",
                                                                         PSFormatBytes(PSBuiltModBytes(mod))]];
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  __weak PSLauncher* weakSelf = self;
  [a add:@"Remove" style:UIAlertActionStyleDestructive handler:^{
    PSLauncher* me = weakSelf;
    if (!me) return;
    for (PSFoundMod* f in me->_found)  // (or it would be built again at once)
      if (f.mod == mod) PSPassOverMod(f.mark, YES);
    PSRemoveMod(mod);
    PSSettings* st = PSSettings.shared;
    if ([st.overhaul isEqualToString:PSModSetting(mod)]) {
      st.overhaul = @"off";
      [st save];
    }
    [me changeTab];
  }];
  [self show:a.controller];
}

// An overhaul's options (ModOptions.h).
- (void)rowsOf:(PSMod)overhaul in:(UIStackView*)o {
  for (PSModRow* r in PSModRows(overhaul)) {
    UIView* above = o.arrangedSubviews.lastObject;
    if (r.kind == PSModRowSwitch) {
      if (r.part) [self partToggle:r.title help:r.help name:r.name in:o];
      else [self optionToggle:r.title help:r.help name:r.name in:o];
    } else if (r.kind == PSModRowChoice) {
      [self option:r.title name:r.name names:r.names in:o];
    } else {
      if (above && r.kind != PSModRowGet) [o setCustomSpacing:2 afterView:above];
      [o addArrangedSubview:r.kind == PSModRowRemove ? [self removeButton:r.mod] : PSHelp(r.help)];
    }
    if (!r.enabled) [self grey:o.arrangedSubviews.lastObject];
  }
}

// Mods of the driving itself (src/runtime/mw_physics.h), in the app.
- (void)buildHandling:(UIStackView*)page {
  PSSettings* st = PSSettings.shared;
  UIStackView* s = [self card:@"Handling" in:page];
  [s addArrangedSubview:[self mod:@"MW Physics"
                             help:@"Your car drives as in Need for Speed Most Wanted (2005): its engine, gearbox, suspension and tyres. It replaces "
                                  @"the overhauls' handling. Cars that it has no data for keep the game's own"
                             from:@"gaycoderprincess"
                             page:@"nfsmods.xyz/mod/7339"
                             link:nil
                               on:st.mwPhysics
                          enabled:!st.usesProStreet
                         onChange:^(BOOL on) { st.mwPhysics = on; }]];
  if (UIStackView* o = st.mwPhysics ? [self extraOptions:@"mwPhysics" in:s] : nil) {
    [self optionToggle:@"Rivals Too" help:nil name:@"mwRivals" in:o];
    [self optionToggle:@"Police Too" help:nil name:@"mwPolice" in:o];
    [self optionToggle:@"Rev Limiter" help:@"The engine cuts out at the red line, as in Most Wanted" name:@"mwRevLimiter" in:o];
  }
  if (![PSSettings modFile:@"prostreet.dat"]) return;  // (tools/gen_prostreet.py; src/runtime/prostreet.h)
  [s addArrangedSubview:[self divider]];
  const BOOL overhaul = ![st.usedOverhaul isEqualToString:@"off"], on = st.usesProStreet;
  UIView* row = [self toggle:@"ProStreet"
                        help:overhaul ? @"Your car, rivals and the police drive as in Need for Speed ProStreet. Not together with an overhaul"
                                      : @"Your car, rivals and the police drive as in Need for Speed ProStreet: its engine, gearbox, suspension, steering and tyres. For the "
                                        @"game's own and the DLC's cars. A few cars that ProStreet has nothing for keep the game's own handling"
                          on:on
                      action:nil];
  __weak PSLauncher* weakSelf = self;
  [self onSwitch:row do:^(BOOL picked) {
    st.proStreet = picked;
    [st save];
    [weakSelf changeTab];
  }];
  if (overhaul || st.mwPhysics) [self grey:row];
  [s addArrangedSubview:row];
  if (UIStackView* o = on ? [self extraOptions:@"proStreet" in:s] : nil) {
    const BOOL views = [st modOptionOn:@"proStreetViews"];
    UIView* cameras = [self toggle:@"Camera Views" help:@"ProStreet's camera angles, with its sense of speed" on:views action:nil];
    [self onSwitch:cameras do:^(BOOL picked) {
      [st setModOption:@"proStreetViews" to:picked ? @"on" : @"off"];
      [st save];
      [weakSelf changeTab];
    }];
    [o addArrangedSubview:cameras];
    if (views)
      [o addArrangedSubview:[self mod:@"Centered Hood Cam"
                                 help:@"Puts the hood camera in the middle of the car. ProStreet has it at the driver's side"
                                 from:@"ArdaCsknn"
                                 page:@"nfsmods.xyz/mod/1127"
                                 link:nil
                                   on:[st modOptionOn:@"proStreetHood"]
                              enabled:YES
                             onChange:^(BOOL hood) { [st setModOption:@"proStreetHood" to:hood ? @"on" : @"off"]; }]];
    [self optionToggle:@"Shift Camera" help:@"The camera moves closer and falls back as the car changes gear" name:@"proStreetShift" in:o];
    [o addArrangedSubview:[self mod:@"Steering Input Fix"
                               help:@"The wheels follow the stick evenly and at once. ProStreet's own steering is softer near the middle"
                               from:@"Jammygamer"
                               page:@"nfsmods.xyz/mod/7420"
                               link:nil
                                 on:[st modOptionOn:@"proStreetSteering"]
                            enabled:YES
                           onChange:^(BOOL fix) { [st setModOption:@"proStreetSteering" to:fix ? @"on" : @"off"]; }]];
    // ProStreet's driving aids, for the player's car.
    [self optionToggle:@"ABS" help:@"Keeps the wheels from locking as you brake" name:@"proStreetAbs" in:o];
    [self optionToggle:@"Stability Control" help:@"Holds the car back from spinning" name:@"proStreetStability" in:o];
    [self optionToggle:@"Traction Control" help:@"Keeps the wheels from spinning as you accelerate" name:@"proStreetTraction" in:o];
    // Two mods' values for the cars, one at a time.
    NSString* profile = [st modOption:@"proStreetProfile"];
    const BOOL noob = [profile isEqualToString:@"noob"], sharp = [profile isEqualToString:@"sharp"];
    [o addArrangedSubview:[self divider]];
    [o addArrangedSubview:[self mod:@"Noob's Handling"
                               help:@"Faster, more precise steering and more grip. Its author drives it without stability and traction control"
                               from:@"NoobSolid26"
                               page:@"nfsmods.xyz/mod/6557"
                               link:nil
                                 on:noob
                            enabled:!sharp
                           onChange:^(BOOL pick) { [st setModOption:@"proStreetProfile" to:pick ? @"noob" : @"off"]; }]];
    if (UIStackView* n = noob ? [self extraOptions:@"noob" in:o] : nil) {
      [self option:@"AI Difficulty" name:@"noobAi" names:@[ @"Normal", @"Hard", @"Extreme" ] in:n];
      [n addArrangedSubview:PSHelp(@"How well tuned rivals' cars are at least. Extreme: fully")];
      [self option:@"Surface Grip" name:@"noobGrip" names:@[ @"1.1", @"1.0 (Game)" ] in:n];
      [self option:@"Damage" name:@"noobDamage" names:@[ @"Normal", @"Hardcore" ] in:n];
      [n addArrangedSubview:PSHelp(@"How much a battered car loses speed and grip")];
      [self optionToggle:@"2x Faster Shifting" help:nil name:@"noobFastShift" in:n];
    }
    [o addArrangedSubview:[self divider]];
    [o addArrangedSubview:[self mod:@"Sharp Driving"
                               help:@"Cars turn in at once and feel more nervous. Drifts need careful steering"
                               from:@"Silver Racer"
                               page:@"nfsmods.xyz/mod/2175"
                               link:nil
                                 on:sharp
                            enabled:!noob
                           onChange:^(BOOL pick) { [st setModOption:@"proStreetProfile" to:pick ? @"sharp" : @"off"]; }]];
  }
}

- (void)buildGame:(UIStackView*)page {
  UIStackView* s = [self card:@"Skip Startup and Cutscenes" in:page];
  PSSettings* st = PSSettings.shared;
  [s addArrangedSubview:[self toggle:@"Skip Startup Videos"
                                help:@"Load straight to the START screen"
                                  on:st.skipStartupVideos
                              action:@selector(skipStartup:)]];
  [s addArrangedSubview:[self divider]];
  [s addArrangedSubview:[self toggle:@"Skip Career Videos"
                                help:@"Skips the story's videos"
                                  on:st.skipCareerVideos
                              action:@selector(skipCareer:)]];

  [self buildOverhauls:page];
  [self buildHandling:page];

  const BOOL hd = PSSettings.hdSupported;
  s = [self card:@"Misc" in:page];
  if ([PSSettings modFile:@"hdui.pak"]) {
    const BOOL hdUi = hd && st.hdUi;
    [s addArrangedSubview:[self mod:@"HD UI"
                               help:hd ? @"Sharper menus, HUD, icons and fonts"
                                       : @"Sharper menus, HUD, icons and fonts. Needs an A17 Pro chip or newer"
                               from:@"Gxbbykko"
                               page:@"github.com/Gxbbykko/Undercover-HD-User-Interface-Package"
                               link:@"Github Source"
                                 on:hdUi
                            enabled:hd
                           onChange:^(BOOL on) { st.hdUi = on; }]];
    if (UIStackView* o = hdUi ? [self extraOptions:@"hdUi" in:s] : nil)
      [self option:@"Button Icons" name:@"hdUiButtons" names:@[ @"Xbox", @"PlayStation" ] in:o];
    [s addArrangedSubview:[self divider]];
  }
  [s addArrangedSubview:[self toggle:@"Music in Free Roam"
                                help:@"Plays the races' songs while you drive around. The original game has no music there"
                                  on:st.freeRoamMusic
                              action:@selector(freeRoamMusicChanged:)]];
  if (st.freeRoamMusic)
    [s addArrangedSubview:[self toggle:@"Show Music Card"
                                  help:@"Shows each song's name and artist above the minimap as it starts, like in the garage"
                                    on:st.musicCard
                                action:@selector(musicCardChanged:)]];
}

// The cheats (src/runtime/cheats.h): one section without a title.
- (void)buildCheats:(UIStackView*)page {
  UIStackView* s = [self card:nil in:page];
  PSSettings* st = PSSettings.shared;
  [s addArrangedSubview:[self cashField]];
  NSArray<NSArray<NSString*>*>* cheats = @[
    @[ @"infiniteCash", @"Infinite Cash", @"Your Career gets $99,999,999 and it never runs out. Turned off, you keep the cash but it can be spent" ],
    @[ @"infiniteNitrous", @"Infinite Nitrous", @"Never run out of nitrous" ],
    @[ @"infiniteSpeedbreaker", @"Infinite Speedbreaker", @"Never run out of Speedbreaker" ],
    @[ @"instantEvade", @"Instant Evade", @"You get away as soon as the cops lose sight of you" ],
    @[ @"neverBusted", @"Never Get Busted", @"The cops can't arrest you" ],
    @[ @"maxHeat", @"Max Heat", @"Pursuits run at the highest heat level your Career allows" ],
    @[ @"costToState", @"Cost-to-State Multiplier" ],
    @[ @"winRaces", @"Win Every Race", @"Whatever place you finish in, you win" ],
    @[ @"freezeTimers", @"Freeze Timers", @"The countdown of timed events stands still" ],
    @[ @"reputation", @"Reputation Multiplier" ],
    @[ @"ghost", @"Ghost Mode", @"Drive through traffic, racers and cops. Roads, walls and objects are still solid" ],
    @[ @"freeCars", @"Free Cars & Upgrades", @"Cars, parts and visual upgrades cost $0" ],
    @[ @"unlockCars", @"Unlock All Cars", @"Buy any car from the start" ],
    @[ @"unlockParts", @"Unlock All Parts", @"Buy any part and visual upgrade from the start" ],
  ];
  NSMutableArray<NSString*>* times = [NSMutableArray array];
  for (NSNumber* n in PSSettings.cheatMultipliers) [times addObject:n.stringValue];
  for (NSArray<NSString*>* c in cheats) {
    [s addArrangedSubview:[self divider]];
    if (c.count == 2) {  // a multiplier
      [s addArrangedSubview:[self dropdown:c[1]
                                    values:times
                                     names:[self names:times with:^(NSString* v) { return [v stringByAppendingString:@"x"]; }]
                                  selected:[[st valueForKey:c[0]] stringValue]
                                   enabled:nil
                                    onPick:^(NSString* v) {
                                      [st setValue:@(v.integerValue) forKey:c[0]];
                                      [st save];
                                    }]];
      continue;
    }
    UIView* row = [self toggle:c[1] help:c[2] on:[st cheat:c[0]] action:nil];
    [self onSwitch:row do:^(BOOL on) {
      [st setCheat:c[0] on:on];
      [st save];
    }];
    [s addArrangedSubview:row];
  }
}

// Set Cash: the career's cash from its save, digits after a "$". The save is only read here: an amount applied waits in
// the settings until the game next drives the profile's Career (rt::SetCashOnce), and is what the field shows till then.
// Applying the save's own amount, or none, takes it back. Greyed out while there is no save.
- (UIView*)cashField {
  PSSettings* st = PSSettings.shared;
  NSString* folder = PSNS(_active.folder);
  const BOOL someone = !_active.folder.empty();
  const ps::SaveSummary save = someone ? ps::ReadSaveSummary(_active.dir) : ps::SaveSummary();
  const int64_t saved = save.cash;  // (-1: none that can be read)
  const int64_t waiting = someone && [st.setCashProfile isEqualToString:folder] ? int64_t(st.setCash) : -1;
  const BOOL usable = save.exists || waiting >= 0;
  NSString* help = !usable        ? @"Start the Career first to load the value here. Once available you can set a custom Cash value to your Career."
                   : waiting >= 0 ? [NSString stringWithFormat:@"Your Career gets %@ when you next drive in it. To take that back, "
                                                               @"clear the amount and tap Apply", PSCash(waiting)]
                   : saved >= 0   ? @"The cash in your Career. Change it, then tap Apply. Your Career gets it when you next drive in it"
                                  : @"Type an amount and tap Apply. Your Career gets it when you next drive in it";
  UILabel* t = PSBody(@"Set Cash");
  t.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  UIStackView* text = [[UIStackView alloc] initWithArrangedSubviews:@[ t, PSHelp(help) ]];
  text.axis = UILayoutConstraintAxisVertical;
  text.spacing = 2;

  UILabel* prefix = PSBody(@"$");
  prefix.font = [UIFont systemFontOfSize:16];
  [prefix setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UITextField* field = [UITextField new];
  field.accessibilityLabel = @"Set Cash";
  field.keyboardType = UIKeyboardTypeNumberPad;
  field.keyboardAppearance = UIKeyboardAppearanceDark;
  field.font = [UIFont monospacedDigitSystemFontOfSize:16 weight:UIFontWeightRegular];
  field.textColor = PS_ACCENT;
  field.tintColor = PS_ACCENT;
  field.attributedPlaceholder =
      [[NSAttributedString alloc] initWithString:@"0"
                                      attributes:@{NSForegroundColorAttributeName : [UIColor colorWithWhite:1 alpha:0.35]}];
  const int64_t shown = waiting >= 0 ? waiting : saved;
  if (shown >= 0) field.text = [PSCash(shown) substringFromIndex:1];
  UIButton* apply = PSPrimaryButton(@"Apply");
  __weak UIButton* weakApply = apply;
  // What Apply would leave waiting (-1: nothing) for what is typed (-1: nothing). On while that is a change.
  int64_t (^toWait)(int64_t) = ^int64_t(int64_t cash) { return cash == saved ? -1 : cash; };
  void (^allowApply)(int64_t) = ^(int64_t cash) {
    weakApply.enabled = usable && toWait(cash) != waiting;
    weakApply.alpha = weakApply.enabled ? 1 : 0.45;
  };
  allowApply(shown);
  [field addAction:[UIAction actionWithHandler:^(UIAction* a) {
           UITextField* f = (UITextField*)a.sender;
           NSInteger cash = 0, digits = 0;
           for (NSUInteger i = 0; i < f.text.length && digits < 8; i++) {  // (at most $99,999,999)
             unichar c = [f.text characterAtIndex:i];
             if (c >= '0' && c <= '9') cash = cash * 10 + (c - '0'), digits++;
           }
           f.text = digits ? [PSCash(cash) substringFromIndex:1] : @"";
           allowApply(digits ? cash : -1);
         }]
      forControlEvents:UIControlEventEditingChanged];
  // The number pad has no return key.
  UIToolbar* bar = [[UIToolbar alloc] initWithFrame:CGRectMake(0, 0, 320, 44)];
  bar.barStyle = UIBarStyleBlack;
  bar.tintColor = PS_ACCENT;
  __weak UITextField* weakField = field;
  UIBarButtonItem* done = [UIBarButtonItem new];
  done.primaryAction = [UIAction actionWithTitle:@"Done" image:nil identifier:nil handler:^(UIAction*) {
    [weakField resignFirstResponder];
  }];
  bar.items = @[ [UIBarButtonItem flexibleSpaceItem], done ];
  [bar sizeToFit];
  field.inputAccessoryView = bar;

  // The field on the system's glass, as New Profile's. "$" and the digits are over the glass, not in it:
  // iOS would recolour them there.
  UIStackView* entry = [[UIStackView alloc] initWithArrangedSubviews:@[ prefix, field ]];
  entry.spacing = 4;
  entry.alignment = UIStackViewAlignmentCenter;
  entry.layoutMargins = UIEdgeInsetsMake(0, 18, 0, 18);
  entry.layoutMarginsRelativeArrangement = YES;
  entry.layer.cornerRadius = 22;  // (the controller's outline goes round it)
  [field.heightAnchor constraintEqualToConstant:44].active = YES;  // (all of it can be tapped)
  UIVisualEffectView* glass = PSGlassBox(22);
  glass.userInteractionEnabled = NO;
  UIView* box = [UIView new];
  for (UIView* v in @[ glass, entry ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [box addSubview:v];
    [NSLayoutConstraint activateConstraints:@[
      [v.topAnchor constraintEqualToAnchor:box.topAnchor],
      [v.bottomAnchor constraintEqualToAnchor:box.bottomAnchor],
      [v.leadingAnchor constraintEqualToAnchor:box.leadingAnchor],
      [v.trailingAnchor constraintEqualToAnchor:box.trailingAnchor],
    ]];
  }
  [box setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
  field.enabled = usable;
  entry.alpha = usable ? 1 : 0.45;  // (not the glass's: it isn't drawn while half clear)

  __weak PSLauncher* weakSelf = self;
  [apply addAction:[UIAction actionWithHandler:^(UIAction*) {
           PSLauncher* me = weakSelf;
           if (!me) return;
           NSString* typed = [weakField.text stringByReplacingOccurrencesOfString:@"," withString:@""];
           [weakField resignFirstResponder];
           const int64_t cash = toWait(typed.length ? typed.longLongValue : -1);
           st.setCash = NSInteger(cash);
           st.setCashProfile = cash >= 0 ? folder : @"";
           [st save];
           [me buildPage:kTabCheats];
         }]
      forControlEvents:UIControlEventTouchUpInside];
  // Under the help text: the field as wide as there is room, Apply on its right.
  apply.layer.cornerRadius = 22;
  [apply.heightAnchor constraintEqualToConstant:44].active = YES;
  [apply setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [apply setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UIStackView* line = [[UIStackView alloc] initWithArrangedSubviews:@[ box, apply ]];
  line.alignment = UIStackViewAlignmentCenter;
  line.spacing = 10;
  UIStackView* all = [[UIStackView alloc] initWithArrangedSubviews:@[ text, line ]];
  all.axis = UILayoutConstraintAxisVertical;
  all.spacing = 12;
  return all;
}

- (void)buildSystem:(UIStackView*)page {
  // Game ISO
  UIStackView* s = [self card:@"Game ISO" in:page];
  if (_iso.isUS) {
    UIStackView* loaded = [UIStackView new];
    loaded.axis = UILayoutConstraintAxisVertical;
    loaded.spacing = 2;
    [loaded addArrangedSubview:[self field:@"Loaded ISO:" value:PSNS(_iso.fileName) size:16]];
    [loaded addArrangedSubview:PSHelp([NSString stringWithFormat:@"US ISO (%@)", PSFormatBytes(_iso.fileSize)])];
    [s addArrangedSubview:loaded];
  } else {
    [s addArrangedSubview:PSSubheader(@"No ISO loaded")];
    [s addArrangedSubview:PSHelp(@"Put the US Xbox 360 ISO in the Undercover folder in Files, or choose it below.")];
  }
  for (const auto& r : _rejected)
    [s addArrangedSubview:PSHelp([NSString stringWithFormat:@"Ignored %@: %@", PSNS(r.fileName), PSNS(r.reason)])];
  [s addArrangedSubview:[self picker:@"Choose ISO from Files" help:@"Accepts an Xbox 360 .iso" action:@selector(pickIso)]];

  // Title Update 3: required, applied when the game starts (src/runtime/title_update.h).
  s = [self card:@"Title Update 3 (Required)" in:page];
  if (_appliedUsed) {
    UILabel* applied = PSBody(@"Applied");
    applied.font = [UIFont systemFontOfSize:16];
    applied.textColor = PS_ACCENT;
    [s addArrangedSubview:applied];
  } else if (!_tuPath.empty()) {
    UIStackView* found = [UIStackView new];
    found.axis = UILayoutConstraintAxisVertical;
    found.spacing = 2;
    [found addArrangedSubview:[self field:@"Found TU3:" value:PSNS(fs_name(_tuPath)) size:16]];
    if (!_tu.ok && _iso.readable)
      [found addArrangedSubview:PSHelp([NSString stringWithFormat:@"Not used: %@", PSNS(_tu.error)])];
    else if (!_iso.readable)
      [found addArrangedSubview:PSHelp(@"Applied once the game's ISO is loaded")];
    [s addArrangedSubview:found];
  } else {
    UILabel* none = PSBody(@"Found TU3: None");
    none.font = [UIFont systemFontOfSize:16];
    [s addArrangedSubview:none];
    [s addArrangedSubview:PSHelp(@"The game needs Title Update 3 to run")];
  }
  [s addArrangedSubview:[self picker:@"Choose TU3 from Files"
                                help:@"Accepts .zip containing TU3, or .00000000000GB TU3 file"
                              action:@selector(pickTu)]];

  // DLC: how many of the supported ones (known_dlc.h) were found, and a list of them
  // that expands and collapses from that line: the ones found in green, the others
  // greyed out. Others aren't found at all.
  s = [self card:@"DLC" in:page];
  const size_t supported = std::size(ps::kSupportedDlc);
  UIButton* found = [UIButton buttonWithType:UIButtonTypeCustom];
  [found setTitle:[NSString stringWithFormat:@"Found %zu/%zu DLCs", _dlc.size(), supported] forState:UIControlStateNormal];
  [found setTitleColor:PS_ACCENT forState:UIControlStateNormal];
  found.titleLabel.font = PSSubheader(@"").font;
  found.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeft;
  [found setImage:PSChevron(_dlcExpanded) forState:UIControlStateNormal];
  found.semanticContentAttribute = UISemanticContentAttributeForceRightToLeft;  // the chevron after the text
  found.imageEdgeInsets = UIEdgeInsetsMake(0, 8, 0, -8);
  found.contentEdgeInsets = UIEdgeInsetsMake(0, 0, 0, 8);
  found.accessibilityValue = _dlcExpanded ? @"Expanded" : @"Collapsed";
  [found addTarget:self action:@selector(toggleDlc) forControlEvents:UIControlEventTouchUpInside];
  [s addArrangedSubview:found];
  if (_dlcExpanded) {
    UIStackView* list = [UIStackView new];
    list.axis = UILayoutConstraintAxisVertical;
    list.spacing = 8;
    list.layoutMargins = UIEdgeInsetsMake(0, 12, 0, 0);
    list.layoutMarginsRelativeArrangement = YES;
    for (const ps::SupportedDlc& k : ps::kSupportedDlc) {
      bool have = false;
      for (const auto& d : _dlc) have |= ps::FindSupportedDlc(d.path, d.name) == &k;
      UILabel* name = PSBody(PSNS(k.name));
      name.textColor = have ? PS_ACCENT : [UIColor colorWithWhite:1 alpha:0.4];  // found, or greyed out
      name.accessibilityValue = have ? @"Found" : @"Not found";
      [list addArrangedSubview:name];
    }
    [s addArrangedSubview:list];
  }
  [s addArrangedSubview:[self picker:@"Choose DLC from Files"
                                help:@"Accepts a .zip containing Xbox 360 DLC(s)"
                              action:@selector(pickDlc)]];

  // Cache: the saved shaders and pipelines (and the game's cache drive).
  s = [self card:@"Cache" in:page];
  [s addArrangedSubview:[self field:@"Cache size:"
                              value:[NSString stringWithFormat:@"%.1f MB", double([self cacheBytes]) / (1024.0 * 1024.0)]
                               size:16]];
  [s addArrangedSubview:[self field:@"Pipelines:"
                              value:[NSString stringWithFormat:@"%zu", gpu::CountRecordedPipelines(PSStd([self cacheDir]))]
                               size:16]];
  UIButton* reset = PSPrimaryButton(@"Reset cache");
  [reset addTarget:self action:@selector(resetCache) forControlEvents:UIControlEventTouchUpInside];
  UIStackView* resetRow = [[UIStackView alloc] initWithArrangedSubviews:@[ reset, [UIView new] ]];
  [s addArrangedSubview:resetRow];

  // Logging (0.1.3): what log.txt gets (src/core/log.h), and the log itself.
  s = [self card:@"Logging" in:page];
  PSSettings* st = PSSettings.shared;
  PSMenuButton* level = [self dropdown:@"Log Level"
                                values:@[ @"off", @"normal", @"debug" ]
                                 names:@[ @"Off", @"Normal", @"Debug" ]
                              selected:st.logLevel
                               enabled:nil
                                onPick:^(NSString* v) {
                                  st.logLevel = v;
                                  [st save];
                                  PSApplyLogLevel();
                                  PS_LOG("app", "log level: %s", v.UTF8String);
                                }];
  [level addHelp:PSHelp([st.logLevel isEqualToString:@"debug"] ? @"Increases battery usage and heat"
                        : [st.logLevel isEqualToString:@"off"]
                            ? @"Nothing is logged. The last log stays"
                            : @"The game's start, crashes, settings and the device: enough to look into a problem")];
  [s addArrangedSubview:level];
  [s addArrangedSubview:[self divider]];
  UIButton* open = [self filePicker:@"Open Latest Log" action:@selector(openLogs:)];
  [open setTitleColor:UIColor.systemBlueColor forState:UIControlStateNormal];  // (the launcher's tint is dimmed under Settings)
  [open setTitleColor:[UIColor colorWithWhite:1 alpha:0.4] forState:UIControlStateDisabled];
  open.enabled = ![st.logLevel isEqualToString:@"off"];
  [s addArrangedSubview:open];
}

- (NSString*)cacheDir {
  return [PSRoot() stringByAppendingPathComponent:@"cache"];
}

- (uint64_t)cacheBytes {
  uint64_t total = 0;
  NSDirectoryEnumerator* it = [NSFileManager.defaultManager enumeratorAtPath:[self cacheDir]];
  for (NSString* f in it) {
    (void)f;
    if ([it.fileAttributes[NSFileType] isEqualToString:NSFileTypeRegular]) total += [it.fileAttributes[NSFileSize] unsignedLongLongValue];
  }
  return total;
}

- (void)resetCache {
  PSAlert* a = [[PSAlert alloc] initWithTitle:@"Reset cache?"
                                      message:@"Deletes the saved shaders and pipelines and the game's cache drive. The next game start "
                               @"builds the shaders again."];
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  __weak PSLauncher* weakSelf = self;
  [a add:@"Reset" style:UIAlertActionStyleDestructive handler:^{
    PSLauncher* me = weakSelf;
    if (!me) return;
    NSFileManager* fm = NSFileManager.defaultManager;
    NSString* dir = [me cacheDir];
    uint64_t before = [me cacheBytes];
    for (NSString* name in [fm contentsOfDirectoryAtPath:dir error:nil])
      [fm removeItemAtPath:[dir stringByAppendingPathComponent:name] error:nil];
    PS_LOG("launcher", "cache reset: %.1f MB deleted", double(before) / (1024.0 * 1024.0));
    [me buildTab];
  }];
  [self show:a.controller];
}

// A "Choose ... from Files" button with its help text inside it (DESIGN.md): the
// title in the system's blue, the help text under it. (Not the launcher's own tintColor: that is grey
// while a sheet, so Settings, is over it.)
- (UIView*)picker:(NSString*)title help:(NSString*)help action:(SEL)action {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  NSMutableParagraphStyle* para = [NSMutableParagraphStyle new];
  para.lineSpacing = 2;
  NSMutableAttributedString* t = [[NSMutableAttributedString alloc]
      initWithString:title
          attributes:@{NSFontAttributeName : [UIFont systemFontOfSize:16], NSForegroundColorAttributeName : UIColor.systemBlueColor,
                       NSParagraphStyleAttributeName : para}];
  [t appendAttributedString:[[NSAttributedString alloc]
                                initWithString:[@"\n" stringByAppendingString:help]
                                    attributes:@{NSFontAttributeName : [UIFont systemFontOfSize:13],
                                                 NSForegroundColorAttributeName : [UIColor colorWithWhite:1 alpha:0.55],
                                                 NSParagraphStyleAttributeName : para}]];
  [b setAttributedTitle:t forState:UIControlStateNormal];
  b.titleLabel.numberOfLines = 0;
  b.titleLabel.textAlignment = NSTextAlignmentLeft;
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return b;
}

#pragma mark - Settings actions

- (void)fpsChanged:(UISwitch*)sw {
  PSSettings.shared.showFpsCounter = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}
- (void)motionBlurChanged:(UISwitch*)sw {
  PSSettings.shared.motionBlur = sw.on;
  [PSSettings.shared save];
}
- (void)mipmapsChanged:(UISwitch*)sw {
  PSSettings.shared.extendMipmaps = sw.on;
  [PSSettings.shared save];
}
- (void)upscalingChanged:(UISwitch*)sw {
  PSSettings.shared.upscaling = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}
- (void)matchRefreshChanged:(UISwitch*)sw {
  PSSettings.shared.matchRefresh = sw.on;
  [PSSettings.shared save];
}
- (void)frameBufferChanged:(UISwitch*)sw {
  PSSettings.shared.frameBuffer = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}
- (void)tripleBufferChanged:(UISwitch*)sw {
  PSSettings.shared.tripleBuffer = sw.on;
  [PSSettings.shared save];
}
- (void)holdLateChanged:(UISwitch*)sw {
  PSSettings.shared.holdLateFrames = sw.on;
  [PSSettings.shared save];
}
- (void)rumbleChanged:(UISwitch*)sw {
  PSSettings.shared.rumble = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}
- (void)skipStartup:(UISwitch*)sw {
  PSSettings.shared.skipStartupVideos = sw.on;
  [PSSettings.shared save];
}
- (void)freeRoamMusicChanged:(UISwitch*)sw {
  PSSettings.shared.freeRoamMusic = sw.on;
  [PSSettings.shared save];
  [self changeTab];
}
- (void)musicCardChanged:(UISwitch*)sw {
  PSSettings.shared.musicCard = sw.on;
  [PSSettings.shared save];
}
- (void)skipStartScreen:(UISwitch*)sw {
  PSSettings.shared.skipStartScreen = sw.on;
  [PSSettings.shared save];
}
- (void)skipCareer:(UISwitch*)sw {
  PSSettings.shared.skipCareerVideos = sw.on;
  [PSSettings.shared save];
}
- (void)toggleDlc {
  _dlcExpanded = !_dlcExpanded;
  [self changeTab];
}

#pragma mark - Play

- (void)play {
  if (!_iso.isUS || !_tu.ok) return;
  if (_active.folder.empty()) return;  // (there is no Play button then)
  PSLogStart(YES);  // a fresh log for each game session (the last one kept as log.prev.txt)
  PS_LOG("launcher", "Play: %s, %zu DLC, settings %s", _iso.fileName.c_str(), _dlc.size(),
         PSStd([[PSSettings.shared dictionary] description]).c_str());
  [_pad stop];  // (the game's from here; started again when the launcher is back)
  PSGame* game = [[PSGame alloc] initWithIsoPath:PSNS(_iso.path) dlc:(NSUInteger)_dlc.size()];
  game.modalPresentationStyle = UIModalPresentationFullScreen;
  [self presentViewController:game animated:YES completion:nil];
}

#pragma mark - File pickers

// What is shown over everything else: the launcher itself, or the sheet open over it.
- (UIViewController*)front {
  UIViewController* v = self;
  while (v.presentedViewController) v = v.presentedViewController;
  return v;
}

// Shows something over the launcher or its open sheet, once what is over them now has gone.
- (void)show:(UIViewController*)vc {
  [self whenFree:^{ [[self front] presentViewController:vc animated:YES completion:nil]; }];
}

// Nothing can be shown over a file picker, an alert, or a sheet on its way in or out.
- (void)whenFree:(void (^)(void))block {
  UIViewController* v = [self front];
  if ((v == self || [v isKindOfClass:PSSheet.class]) && !v.isBeingPresented && !v.isBeingDismissed) return block();
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ [self whenFree:block]; });
}

- (void)presentPicker:(NSArray<UTType*>*)types kind:(PSPick)kind {
  UIViewController* over = [self front];
  if (over != self && ![over isKindOfClass:PSSheet.class]) return;  // (tapped twice)
  _pick = kind;
  UIDocumentPickerViewController* p = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:NO];
  p.delegate = self;
  p.allowsMultipleSelection = (kind == PSPickDlc);
  [self show:p];
}

- (void)pickIso {
  UTType* iso = [UTType typeWithFilenameExtension:@"iso"] ?: UTTypeDiskImage;
  [self presentPicker:@[ iso ] kind:PSPickIso];
}
- (void)pickDlc { [self presentPicker:@[ UTTypeZIP ] kind:PSPickDlc]; }
- (void)pickTu {
  NSMutableArray<UTType*>* types = [NSMutableArray arrayWithObject:UTTypeZIP];
  if (UTType* gb = [UTType typeWithFilenameExtension:@"00000000000GB"]) [types addObject:gb];
  [self presentPicker:types kind:PSPickTu];
}
- (void)pickMod {
  NSMutableArray<UTType*>* types = [NSMutableArray arrayWithObject:UTTypeArchive];
  for (NSString* end in @[ @"zip", @"7z", @"rar" ])
    if (UTType* t = [UTType typeWithFilenameExtension:end]) [types addObject:t];
  [self presentPicker:types kind:PSPickMod];
}
- (void)pickModFolder { [self presentPicker:@[ UTTypeFolder ] kind:PSPickModFolder]; }
- (void)dropModFolder {
  PSSetOtherModsFolder(nil);
  [self refresh];
}
- (void)pickProfiles { [self presentPicker:@[ UTTypeZIP ] kind:PSPickProfiles]; }

- (void)documentPicker:(UIDocumentPickerViewController*)c didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  switch (_pick) {
    case PSPickIso: [self importIso:urls.firstObject]; break;
    case PSPickDlc: [self importDlc:urls]; break;
    case PSPickProfiles: [self importProfiles:urls.firstObject]; break;
    case PSPickTu: [self importTu:urls.firstObject]; break;
    case PSPickMod: [self importMod:urls.firstObject]; break;
    case PSPickModFolder:
      if (urls.firstObject && !PSSetOtherModsFolder(urls.firstObject))
        [self alert:@"Folder not used" message:@"iOS doesn't let the app keep access to it."];
      [self refresh];
      break;
  }
}

- (void)alert:(NSString*)title message:(NSString*)msg {
  PSAlert* a = [[PSAlert alloc] initWithTitle:title message:msg];
  [a add:@"OK" style:UIAlertActionStyleDefault handler:nil];
  [self show:a.controller];
}

- (void)showHud:(NSString*)text {
  if (!_hud) {
    _hud = [UIView new];
    _hud.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
    UIVisualEffectView* box = PSGlassBox(20);
    _hudLabel = PSBody(@"");
    _hudLabel.textAlignment = NSTextAlignmentCenter;
    _hudBar = [UIProgressView new];
    _hudBar.progressTintColor = PS_ACCENT;
    _hudStop = [UIButton buttonWithType:UIButtonTypeSystem];
    [_hudStop setTitle:@"Cancel" forState:UIControlStateNormal];
    _hudStop.titleLabel.font = [UIFont systemFontOfSize:16];
    [_hudStop setTitleColor:UIColor.systemBlueColor forState:UIControlStateNormal];
    [_hudStop addTarget:self action:@selector(stopBuilding) forControlEvents:UIControlEventTouchUpInside];
    UIStackView* foot = [[UIStackView alloc] initWithArrangedSubviews:@[ _hudBar, _hudStop ]];
    foot.axis = UILayoutConstraintAxisVertical;
    foot.spacing = 14;
    for (UIView* v in @[ _hud, box, _hudLabel, foot ]) v.translatesAutoresizingMaskIntoConstraints = NO;
    [_hud addSubview:box];
    [box.contentView addSubview:_hudLabel];
    [box.contentView addSubview:foot];
    [NSLayoutConstraint activateConstraints:@[
      [box.centerXAnchor constraintEqualToAnchor:_hud.centerXAnchor],
      [box.centerYAnchor constraintEqualToAnchor:_hud.centerYAnchor],
      [box.widthAnchor constraintEqualToConstant:280],
      [_hudLabel.topAnchor constraintEqualToAnchor:box.topAnchor constant:20],
      [_hudLabel.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:16],
      [_hudLabel.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-16],
      [foot.topAnchor constraintEqualToAnchor:_hudLabel.bottomAnchor constant:14],
      [foot.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:16],
      [foot.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-16],
      [foot.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-20],
    ]];
  }
  _pad.blocked = YES;
  _hudLabel.text = text;
  _hudBar.progress = 0;
  _hudStop.hidden = !_buildingMods;
  if (!_hud.superview) {
    UIView* over = self.view.window ?: self.view;  // (over an open sheet too)
    [over addSubview:_hud];
    [NSLayoutConstraint activateConstraints:@[
      [_hud.topAnchor constraintEqualToAnchor:over.topAnchor],
      [_hud.bottomAnchor constraintEqualToAnchor:over.bottomAnchor],
      [_hud.leadingAnchor constraintEqualToAnchor:over.leadingAnchor],
      [_hud.trailingAnchor constraintEqualToAnchor:over.trailingAnchor],
    ]];
  }
}

- (void)hideHud {
  _pad.blocked = NO;
  [_hud removeFromSuperview];
}

- (void)importIso:(NSURL*)url {
  if (!url) return;
  BOOL scoped = [url startAccessingSecurityScopedResource];
  NSString* src = url.path;
  NSString* dst = [PSRoot() stringByAppendingPathComponent:url.lastPathComponent];
  PS_LOG("launcher", "ISO picked: %s", src.fileSystemRepresentation);
  [self showHud:@"Checking ISO…"];
  _copyingIso = YES;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    ps::GameIsoInfo info = ps::InspectGameIso(PSStd(src));
    NSString* err = nil;
    if (!info.isUS) {
      err = [NSString stringWithFormat:@"%@ was not loaded: %@.", url.lastPathComponent,
                                       info.reason.empty() ? @"unreadable" : PSNS(info.reason)];
    } else if (![src.stringByStandardizingPath isEqualToString:dst.stringByStandardizingPath]) {
      // Copied, never moved: the one in Files stays where it is. Into a .part file
      // first, so a copy cut short is never taken for the game's ISO.
      dispatch_async(dispatch_get_main_queue(), ^{ self->_hudLabel.text = @"Copying ISO… 0%"; });
      NSString* part = [dst stringByAppendingString:@".part"];
      err = [self copyIso:src to:part size:info.fileSize];
      NSFileManager* fm = NSFileManager.defaultManager;
      if (!err) {
        [fm removeItemAtPath:dst error:nil];
        NSError* e = nil;
        if (![fm moveItemAtPath:part toPath:dst error:&e])
          err = [NSString stringWithFormat:@"Could not copy the ISO: %@", e.localizedDescription];
      }
      if (err) [fm removeItemAtPath:part error:nil];
    }
    if (scoped) [url stopAccessingSecurityScopedResource];
    dispatch_async(dispatch_get_main_queue(), ^{
      self->_copyingIso = NO;
      [self hideHud];
      if (err) {
        PS_LOG("launcher", "%s", PSStd(err).c_str());
        [self alert:@"ISO not loaded" message:err];
      }
      [self refresh];
    });
  });
}

- (void)showCopied:(int)percent {
  _hudLabel.text = [NSString stringWithFormat:@"Copying ISO… %d%%", percent];
  [_hudBar setProgress:percent / 100.f animated:YES];
}

// copyfile: a clone where the file system can (nothing is written), else a
// copy, with its progress on the HUD's bar. nil when it is done.
struct PSCopyProgress {
  __unsafe_unretained PSLauncher* launcher;
  uint64_t total;
  int shown;  // (percent)
};
static int PSCopyStatus(int what, int stage, copyfile_state_t state, const char*, const char*, void* ctx) {
  auto* p = static_cast<PSCopyProgress*>(ctx);
  if (what == COPYFILE_COPY_DATA && stage == COPYFILE_PROGRESS && p->total) {
    off_t copied = 0;
    copyfile_state_get(state, COPYFILE_STATE_COPIED, &copied);
    const int percent = int(std::min<uint64_t>(100, uint64_t(copied) * 100 / p->total));
    if (percent != p->shown) {
      p->shown = percent;
      PSLauncher* l = p->launcher;
      dispatch_async(dispatch_get_main_queue(), ^{ [l showCopied:percent]; });
    }
  }
  return COPYFILE_CONTINUE;
}

- (NSString*)copyIso:(NSString*)src to:(NSString*)dst size:(uint64_t)size {
  [NSFileManager.defaultManager removeItemAtPath:dst error:nil];
  PSCopyProgress progress{self, size, -1};
  copyfile_state_t state = copyfile_state_alloc();
  copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, (const void*)&PSCopyStatus);
  copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &progress);
  const int r = copyfile(src.fileSystemRepresentation, dst.fileSystemRepresentation, state, COPYFILE_DATA | COPYFILE_CLONE);
  const int error = errno;
  copyfile_state_free(state);
  PS_LOG("launcher", "ISO copied: %s", r == 0 ? "done" : strerror(error));
  if (r == 0) return nil;
  return error == ENOSPC ? @"There isn't enough free space on the phone to copy the ISO."
                         : [NSString stringWithFormat:@"Could not copy the ISO: %s", strerror(error)];
}

// Applies a title update straight from Files (rt::ApplyTitleUpdate): the package
// for the loaded ISO goes into the app's own folder, and the file stays where it is.
- (void)importTu:(NSURL*)url {
  if (!url) return;
  PS_LOG("launcher", "TU3 picked: %s", url.path.fileSystemRepresentation);
  if (!_iso.readable) {
    [self alert:@"TU3 not applied" message:@"Load the game ISO first: the update is matched to its disc."];
    return;
  }
  [self applyTu:url.path url:url];
}

// Applies the title update in `path` (url: the security-scoped one it came from
// in Files, or nil for one in Documents) for the loaded ISO.
- (void)applyTu:(NSString*)path url:(NSURL*)url {
  if (_applyingTu || !_iso.readable) return;
  _applyingTu = YES;
  const uint32_t media = _iso.mediaId;
  [self showHud:@"Applying TU3…"];
  _hudBar.hidden = YES;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    BOOL scoped = url ? [url startAccessingSecurityScopedResource] : NO;
    rt::TitleUpdateCheck check = rt::ApplyTitleUpdate(PSStd(path), media, PSStd(PSAppliedTuDir()));
    if (scoped) [url stopAccessingSecurityScopedResource];
    dispatch_async(dispatch_get_main_queue(), ^{
      self->_applyingTu = NO;
      self->_hudBar.hidden = NO;
      [self hideHud];
      [self refresh];
      if (!check.ok) PS_LOG("launcher", "TU3 not applied: %s", check.error.c_str());
      [self alert:check.ok ? @"TU3 applied" : @"TU3 not applied"
          message:check.ok ? @"Successfully applied Title Update 3. If the update file is in the app's documents, you may "
                             @"safely remove it - it is no longer needed."
                           : PSNS(check.error)];
    });
  });
}

// Looks for the overhauls' downloads, and builds what wasn't yet.
- (void)findMods {
  __weak PSLauncher* weakSelf = self;
  PSScanMods(^(NSArray<PSFoundMod*>* found, NSArray<NSString*>* odd) {
    PSLauncher* me = weakSelf;
    if (!me || me->_buildingMods) return;
    const BOOL same = [me->_found isEqualToArray:found] && [me->_odd isEqualToArray:odd];
    me->_found = found, me->_odd = odd;
    if (!same) [me buildPage:kTabGame];
    if (!me->_iso.isUS || me->_copyingIso || me->_applyingTu || me->_hud.superview || [me.presentedViewController isKindOfClass:PSGame.class]) return;
    NSMutableArray<PSFoundMod*>* todo = [NSMutableArray array];
    for (NSInteger i = 0; i < kPSModCount; i++)
      for (PSFoundMod* f in found) {
        if (f.mod != PSMod(i) || PSModIsPassedOver(f.mark)) continue;
        if (!me->_modErrors[f.mark] && !(PSBuiltModDir(f.mod) && [PSBuiltModMark(f.mod) isEqualToString:f.mark])) [todo addObject:f];
        break;  // (of two downloads of one mod the first counts)
      }
    if (todo.count) [me buildMods:todo];
  });
}

- (void)stopBuilding {
  _stopBuilding = true;
  _hudLabel.text = @"Stopping…";
  _hudStop.hidden = YES;
}

- (void)importMod:(NSURL*)url {
  if (!url) return;
  if (!_iso.isUS) {
    [self alert:@"Mod not installed" message:@"Load the game ISO first: a mod is installed from it and the mod's download."];
    return;
  }
  [self showHud:[NSString stringWithFormat:@"Checking %@…", url.lastPathComponent]];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    const BOOL scoped = [url startAccessingSecurityScopedResource];
    __block PSFoundMod* mod = nil;
    __block NSString* why = nil;
    NSError* e = nil;  // (coordinated: one that is only in iCloud comes down first)
    [[[NSFileCoordinator alloc] initWithFilePresenter:nil] coordinateReadingItemAtURL:url
                                                                              options:NSFileCoordinatorReadingWithoutChanges
                                                                                error:&e
                                                                           byAccessor:^(NSURL*) {
                                                                             NSString* w = nil;
                                                                             mod = PSIdentifyMod(url, &w);
                                                                             why = w;
                                                                           }];
    if (scoped) [url stopAccessingSecurityScopedResource];
    if (!mod && !why) why = e.localizedDescription ?: @"it can't be read";
    dispatch_async(dispatch_get_main_queue(), ^{
      [self hideHud];
      if (!mod) {
        [self alert:@"Not a supported mod"
            message:[NSString stringWithFormat:@"%@: %@.\n\nSupported are the downloads of Director's Cut, Project Reformed, Undercover Exposed, and Retextured "
                                               @"Tri-City for Project Reformed.", url.lastPathComponent, why]];
        return;
      }
      for (PSFoundMod* f in self->_found)  // (this one is wanted, not another in the folder)
        if (f.mod == mod.mod && ![f.mark isEqualToString:mod.mark]) PSPassOverMod(f.mark, YES);
      [self buildMods:@[ mod ]];
    });
  });
}

- (void)buildMods:(NSArray<PSFoundMod*>*)mods {
  if (_buildingMods || _hud.superview) return;
  _buildingMods = YES;
  _stopBuilding = false;
  if (!_modErrors) _modErrors = [NSMutableDictionary dictionary];
  for (PSFoundMod* m in mods) {
    PSPassOverMod(m.mark, NO);
    [_modErrors removeObjectForKey:m.mark];
  }
  [self showHud:[NSString stringWithFormat:@"Installing %@…", PSModName(mods.firstObject.mod)]];
  UIApplication.sharedApplication.idleTimerDisabled = YES;  // (the build stands still while the app isn't in front)
  NSString* iso = PSNS(_iso.path);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSMutableArray<NSString*>* built = [NSMutableArray array];
    NSMutableDictionary<NSString*, NSString*>* errors = [NSMutableDictionary dictionary];  // by mark
    NSMutableArray<NSString*>* lines = [NSMutableArray array];
    for (NSUInteger i = 0; i < mods.count; i++) {
      PSFoundMod* m = mods[i];
      if (self->_stopBuilding) {
        PSPassOverMod(m.mark, YES);
        continue;
      }
      NSString* title = [NSString stringWithFormat:@"Installing %@%@…", PSModName(m.mod),
                                                   mods.count > 1 ? [NSString stringWithFormat:@" (%lu of %lu)", (unsigned long)i + 1, (unsigned long)mods.count] : @""];
      auto shown = std::make_shared<std::atomic<int>>(-1);
      NSString* err = PSBuildMod(m, iso, ^BOOL(double p) {
        const int percent = int(p * 100);
        if (shown->exchange(percent) != percent)
          dispatch_async(dispatch_get_main_queue(), ^{
            if (self->_stopBuilding) return;
            self->_hudLabel.text = [NSString stringWithFormat:@"%@ %d%%", title, percent];
            self->_hudBar.progress = float(p);
          });
        return !self->_stopBuilding;
      });
      if (!err) {
        [built addObject:PSModName(m.mod)];
      } else if (err.length) {
        errors[m.mark] = err;
        [lines addObject:[NSString stringWithFormat:@"%@ wasn't installed: %@", PSModName(m.mod), err]];
      } else {
        PSPassOverMod(m.mark, YES);
      }
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      UIApplication.sharedApplication.idleTimerDisabled = NO;
      self->_buildingMods = NO;
      [self hideHud];
      [self->_modErrors addEntriesFromDictionary:errors];
      [self refresh];
      if (!built.count && !lines.count) return;  // (stopped)
      NSMutableArray<NSString*>* text = [NSMutableArray array];
      if (built.count)
        [text addObject:[NSString stringWithFormat:@"%@\n\nIt's in Settings, in the Game tab. The download isn't needed to play. A later version of the app may "
                                                   @"need it once more.", [built componentsJoinedByString:@"\n"]]];
      [text addObjectsFromArray:lines];
      [self alert:built.count ? (built.count > 1 ? @"Mods installed" : @"Mod installed") : @"Mod not installed" message:[text componentsJoinedByString:@"\n\n"]];
    });
  });
}

- (void)importDlc:(NSArray<NSURL*>*)urls {
  if (!urls.count) return;
  [self showHud:@"Importing DLC…"];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSMutableArray* imported = [NSMutableArray array];
    NSMutableArray* errors = [NSMutableArray array];
    NSUInteger idx = 0;
    for (NSURL* url in urls) {
      BOOL scoped = [url startAccessingSecurityScopedResource];
      std::string err;
      NSUInteger n = urls.count, i = idx++;
      auto names = ps::ImportDlcZip(PSStd(url.path), PSStd(PSDlcDir()), &err, [=](double p) {
        dispatch_async(dispatch_get_main_queue(), ^{ self->_hudBar.progress = (float)((i + p) / n); });
      });
      if (names.empty() && err.empty())  // (unsupported DLC in it are skipped without a word)
        [errors addObject:[NSString stringWithFormat:@"No supported DLC found in %@", url.lastPathComponent]];
      for (auto& nm : names) [imported addObject:PSNS(nm)];
      if (!err.empty()) [errors addObject:[NSString stringWithFormat:@"%@: %@", url.lastPathComponent, PSNS(err)]];
      if (scoped) [url stopAccessingSecurityScopedResource];
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [self hideHud];
      [self refresh];
      NSMutableString* msg = [NSMutableString string];
      if (imported.count) [msg appendFormat:@"Added:\n%@", [imported componentsJoinedByString:@"\n"]];
      if (errors.count) [msg appendFormat:@"%@%@", msg.length ? @"\n\n" : @"", [errors componentsJoinedByString:@"\n"]];
      [self alert:imported.count ? @"DLC imported" : @"No DLC imported" message:msg];
    });
  });
}

#pragma mark - Profiles

- (void)makeActive:(const ps::Profile&)p {
  const bool ok = ps::SetActiveProfile(PSStd(PSSaveDir()), p.folder);
  [self refresh];
  if (!ok) [self alert:@"Profile not switched" message:@"The choice couldn't be saved."];
}

- (NSArray<NSString*>*)profileNames {
  NSMutableArray* names = [NSMutableArray array];
  for (const ps::Profile& p : _profiles) [names addObject:PSNS(p.name)];
  return names;
}

// "Switch": a dropdown of the profiles, with a checkmark at the active one. Choosing another makes it
// the active one.
- (void)giveProfiles:(UIButton*)b {
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  __weak PSLauncher* weakSelf = self;
  for (const ps::Profile& p : _profiles) {
    auto who = std::make_shared<ps::Profile>(p);
    UIAction* a = [UIAction actionWithTitle:PSNS(p.name) image:nil identifier:nil handler:^(UIAction*) {
      dispatch_async(dispatch_get_main_queue(), ^{  // (once the menu has gone: the card is made again)
        PSLauncher* me = weakSelf;
        if (me && who->folder != me->_active.folder) [me makeActive:*who];
      });
    }];
    a.state = p.folder == _active.folder ? UIMenuElementStateOn : UIMenuElementStateOff;
    [items addObject:a];
  }
  b.menu = [UIMenu menuWithTitle:@"" children:items];
  b.showsMenuAsPrimaryAction = YES;
  b.accessibilityHint = @"Choose the profile to play with";
}

// Asks for a name; the new profile becomes the active one.
- (void)newProfile {
  UIViewController* over = [self front];
  if (over != self && ![over isKindOfClass:PSSheet.class]) return;  // (tapped twice)
  __weak PSLauncher* weakSelf = self;
  [self show:[[PSNameSheet alloc] initWithMaxLength:ps::kProfileNameMax create:^NSString*(NSString* name) {
          ps::Profile made;
          std::string err;
          if (!ps::CreateProfile(PSStd(PSSaveDir()), name.UTF8String ?: "", &made, &err)) return PSNS(err);
          [weakSelf makeActive:made];
          return nil;
        }]];
}

#pragma mark Profile Manager

- (void)openManager {
  if (self.presentedViewController) return;
  __weak PSLauncher* weakSelf = self;
  PSCardList* list = [[PSCardList alloc] initWithDeleted:^(NSInteger i) {
    PSLauncher* me = weakSelf;
    if (me && i < (NSInteger)me->_profiles.size()) [me confirmDelete:me->_profiles[i]];
  }];
  UIStackView* bar = [[UIStackView alloc] initWithArrangedSubviews:@[
    PSSheetTextButton(@"Export", PSSheetSymbol(@"square.and.arrow.up"), NO, ^{ [weakSelf chooseExport]; }),
    PSSheetTextButton(@"Import", PSSheetSymbol(@"square.and.arrow.down"), YES, ^{ [weakSelf pickProfiles]; }),
  ]];
  bar.distribution = UIStackViewDistributionFillEqually;
  bar.spacing = 12;
  UIView* content = [UIView new];
  for (UIView* v in @[ list, bar ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [content addSubview:v];
  }
  NSLayoutConstraint* low = [bar.bottomAnchor constraintEqualToAnchor:content.safeAreaLayoutGuide.bottomAnchor constant:-12];
  low.priority = UILayoutPriorityDefaultHigh;
  NSLayoutConstraint* broad = [bar.widthAnchor constraintEqualToAnchor:content.widthAnchor constant:-48];
  broad.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [list.topAnchor constraintEqualToAnchor:content.topAnchor],
    [list.bottomAnchor constraintEqualToAnchor:bar.topAnchor constant:-12],
    [list.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
    [list.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
    [bar.centerXAnchor constraintEqualToAnchor:content.centerXAnchor],
    [bar.widthAnchor constraintLessThanOrEqualToConstant:420],
    [bar.bottomAnchor constraintLessThanOrEqualToAnchor:content.bottomAnchor constant:-20],  // (the sheet's round corners)
    low, broad,
  ]];
  PSSheet* sheet = [[PSSheet alloc] initWithTitle:@"Profile Manager"
                                          actions:@[ PSSheetHeaderButton(PSSheetSymbol(@"plus"), @"Add", PSPadX, @"Add",
                                                                        ^{ [weakSelf newProfile]; }) ]
                                          content:content];
  __weak UIView* weakContent = content;
  sheet.laidOut = ^{
    PSLauncher* me = weakSelf;
    if (!me) return;
    const BOOL wide = weakContent.bounds.size.width >= 560;
    if (wide == me->_managerWide) return;
    me->_managerWide = wide;
    [me showManager];
  };
  _manager = sheet;
  _managerList = list;
  _managerWide = self.view.bounds.size.width >= 640;
  [self showManager];
  [self show:sheet];
}

// A card for each profile. Swiped to the left, it can be deleted.
- (void)showManager {
  if (!_manager) return;
  NSMutableArray<UIView*>* cards = [NSMutableArray array];
  __weak PSLauncher* weakSelf = self;
  for (const ps::Profile& p : _profiles) {
    UIButton* select = PSSecondaryButton(@"Select Profile");
    select.enabled = p.folder != _active.folder;
    [select.heightAnchor constraintEqualToConstant:44].active = YES;
    auto who = std::make_shared<ps::Profile>(p);
    [select addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf makeActive:*who]; }]
        forControlEvents:UIControlEventTouchUpInside];
    // With a controller the whole card is what is highlighted: A selects it, Y deletes it.
    UIButton* remove = PSSecondaryButton(@"Delete");
    __weak UIButton* weakRemove = remove;
    PSPadKeepIcon(remove, ^{ [weakRemove setImage:PSPadIcon(PSPadY, 19) forState:UIControlStateNormal]; });
    UIColor* red = UIColor.systemRedColor;  // (as behind the bin a swipe shows)
    remove.tintColor = red;
    [remove setTitleColor:red forState:UIControlStateNormal];
    [remove setTitleColor:[red colorWithAlphaComponent:0.5] forState:UIControlStateHighlighted];
    remove.imageEdgeInsets = UIEdgeInsetsMake(0, -4, 0, 4);
    remove.titleEdgeInsets = UIEdgeInsetsMake(0, 4, 0, -4);
    remove.hidden = YES;
    [remove addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf confirmDelete:*who]; }]
        forControlEvents:UIControlEventTouchUpInside];
    select.padKey = PSPadA;
    remove.padKey = PSPadY;
    UIStackView* both = [[UIStackView alloc] initWithArrangedSubviews:@[ select, remove ]];
    both.distribution = UIStackViewDistributionFillEqually;
    both.spacing = 8;
    UIStackView* card = [UIStackView new];
    card.axis = UILayoutConstraintAxisVertical;
    [self profileCard:p lastSaved:YES wide:_managerWide bottom:both in:card];
    card.arrangedSubviews.firstObject.padCard = YES;
    [cards addObject:card];
  }
  _managerList.cards = cards;
}

- (void)confirmDelete:(const ps::Profile&)p {
  PSAlert* a = [[PSAlert alloc] initWithTitle:[NSString stringWithFormat:@"Delete %@?", PSNS(p.name)]
                                      message:@"This also deletes its alias, careers and settings. It can't be undone."];
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  __weak PSLauncher* weakSelf = self;
  auto who = std::make_shared<ps::Profile>(p);
  [a add:@"Delete" style:UIAlertActionStyleDestructive handler:^{
       PSLauncher* me = weakSelf;
       if (!me) return;
       std::string err;
       const bool ok = ps::DeleteProfile(PSStd(PSSaveDir()), who->folder, &err);
       [me refresh];
       if (!ok) [me alert:@"Profile not deleted" message:PSNS(err)];
       // None left: back to the home screen, which offers to make or import one.
       else if (me->_profiles.empty())
         [me whenFree:^{ [me->_manager dismissViewControllerAnimated:YES completion:nil]; }];
     }];
  [self show:a.controller];
}

- (void)chooseExport {
  __weak PSLauncher* weakSelf = self;
  auto all = std::make_shared<std::vector<ps::Profile>>(_profiles);
  PSCheckList* list = [[PSCheckList alloc] initWithTitle:@"Export Profiles"
                                                   names:[self profileNames]
                                                 checked:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(0, _profiles.size())]
                                                  single:NO
                                                  action:@"Export"
                                                    done:^(NSIndexSet* checked) {
                                                      std::vector<ps::Profile> which;
                                                      for (NSUInteger i = 0; i < all->size(); i++)
                                                        if ([checked containsIndex:i]) which.push_back((*all)[i]);
                                                      [weakSelf exportProfiles:which];
                                                    }];
  [self show:list];
}

- (void)exportProfiles:(const std::vector<ps::Profile>&)which {
  NSDateFormatter* f = [NSDateFormatter new];
  f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyyMMdd-HHmm";
  NSString* tmp = [NSTemporaryDirectory()
      stringByAppendingPathComponent:[NSString stringWithFormat:@"Undercover-profiles-%@.zip", [f stringFromDate:NSDate.date]]];
  std::string err;
  if (!ps::ExportProfilesZip(which, PSStd(tmp), &err)) {
    [self alert:@"Export failed" message:PSNS(err)];
    return;
  }
  UIDocumentPickerViewController* p =
      [[UIDocumentPickerViewController alloc] initForExportingURLs:@[ [NSURL fileURLWithPath:tmp] ] asCopy:YES];
  [self show:p];
}

- (void)importProfiles:(NSURL*)url {
  if (!url) return;
  BOOL scoped = [url startAccessingSecurityScopedResource];
  std::string err;
  auto staged = std::make_shared<std::vector<ps::Profile>>(ps::StageProfilesZip(PSStd(url.path), PSStd(PSSaveDir()), &err));
  if (scoped) [url stopAccessingSecurityScopedResource];
  PS_LOG("launcher", "profiles picked: %s, %zu in it%s%s", url.lastPathComponent.UTF8String, staged->size(),
         err.empty() ? "" : ": ", err.c_str());
  NSString* why = PSNS(err);
  [self whenFree:^{
    if (staged->empty()) [self alert:@"Profiles not imported" message:why];
    else [self importProfile:0 of:staged added:[NSMutableArray array] problems:[NSMutableArray array]];
  }];
}

// One after the other, as each that exists already is asked about.
- (void)importProfile:(size_t)i
                   of:(std::shared_ptr<std::vector<ps::Profile>>)staged
                added:(NSMutableArray<NSString*>*)added
             problems:(NSMutableArray<NSString*>*)problems {
  const std::string save = PSStd(PSSaveDir());
  if (i == staged->size()) {
    ps::DropStagedProfiles(save);
    [self refresh];
    NSMutableArray* lines = [NSMutableArray array];
    if (added.count) [lines addObject:[@"Added:\n" stringByAppendingString:[added componentsJoinedByString:@"\n"]]];
    [lines addObjectsFromArray:problems];
    if (lines.count)
      [self alert:added.count ? @"Profiles imported" : @"Profiles not imported" message:[lines componentsJoinedByString:@"\n\n"]];
    return;
  }
  const ps::Profile& p = (*staged)[i];
  void (^take)(ps::ImportMode) = ^(ps::ImportMode mode) {
    const bool none = ps::ActiveProfile(save).folder.empty();
    ps::Profile got;
    std::string err;
    if (ps::ImportProfile(save, (*staged)[i], mode, &got, &err)) {
      [added addObject:PSNS(got.name)];
      if (none) ps::SetActiveProfile(save, got.folder);
    } else {
      [problems addObject:[NSString stringWithFormat:@"%@: %@", PSNS((*staged)[i].name), PSNS(err)]];
    }
    [self importProfile:i + 1 of:staged added:added problems:problems];
  };
  const std::vector<ps::Profile> all = ps::ListProfiles(save);
  const ps::Profile* there = ps::FindProfile(all, p.name);
  if (!there) return take(ps::ImportMode::KeepBoth);

  NSString* (^about)(const ps::Profile&) = ^NSString*(const ps::Profile& q) {
    ps::SaveSummary s = ps::ReadSaveSummary(q.dir);
    if (!s.exists) return @"no save yet";
    NSString* saved = [NSString stringWithFormat:@"saved %@", PSShortDateTime([NSDate dateWithTimeIntervalSince1970:s.lastModified])];
    return s.cash >= 0 ? [NSString stringWithFormat:@"%@, %@", PSCash(s.cash), saved] : saved;
  };
  PSAlert* a = [[PSAlert alloc] initWithTitle:[NSString stringWithFormat:@"%@ exists already", PSNS(there->name)]
                                      message:[NSString stringWithFormat:@"On this device: %@\nIn the .zip: %@", about(*there), about(p)]];
  [a add:@"Keep Both" style:UIAlertActionStyleDefault handler:^{
       take(ps::ImportMode::KeepBoth);
     }];
  [a add:@"Replace" style:UIAlertActionStyleDestructive handler:^{
       take(ps::ImportMode::Replace);
     }];
  [a add:@"Skip" style:UIAlertActionStyleCancel handler:^{
       [self importProfile:i + 1 of:staged added:added problems:problems];
     }];
  [self show:a.controller];
}

#pragma mark - Logs

// Opens log.txt, the latest log, in the Files app (with what is gathered written first). If
// Files cannot be opened that way, share log.txt (and log.prev.txt) instead.
- (void)openLogs:(UIButton*)sender {
  ps::LogFlush();
  NSString* at = [NSFileManager.defaultManager fileExistsAtPath:PSLogPath()] ? PSLogPath() : PSRoot();
  NSURL* files = [NSURL URLWithString:[@"shareddocuments://"
                                          stringByAppendingString:[at stringByAddingPercentEncodingWithAllowedCharacters:
                                                                               NSCharacterSet.URLPathAllowedCharacterSet]]];
  [UIApplication.sharedApplication openURL:files
                                   options:@{}
                         completionHandler:^(BOOL ok) {
                           if (ok) return;
                           UIActivityViewController* a = [[UIActivityViewController alloc]
                               initWithActivityItems:[NSFileManager.defaultManager fileExistsAtPath:PSLogPrevPath()]
                                                         ? @[ [NSURL fileURLWithPath:PSLogPath()],
                                                              [NSURL fileURLWithPath:PSLogPrevPath()] ]
                                                         : @[ [NSURL fileURLWithPath:PSLogPath()] ]
                               applicationActivities:nil];
                           a.popoverPresentationController.sourceView = sender;
                           [self show:a];
                         }];
}

@end
