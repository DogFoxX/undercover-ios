#import "Remap.h"

#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <algorithm>
#include <cmath>

#import "Alert.h"
#import "PadNav.h"
#import "Shared.h"
#import "Sheet.h"

#include "../core/log.h"
#include "../runtime/remap.h"

using rt::DriveControl;

static constexpr size_t kControls = size_t(DriveControl::kCount);

static NSString* ControlTitle(NSString* control) {
  if (NSString* theirs = PSPadPlayStationTitle(control)) return theirs;
  for (const rt::DriveControlInfo& c : rt::kDriveControls)
    if ([control isEqualToString:@(c.id)]) return @(c.title);
  return @"None";
}

// "<icon> is already mapped to ..." with the icon in the line, as tall as its letters' line.
static NSAttributedString* WithIcon(NSString* before, NSString* control, NSString* rest, UIFont* font) {
  NSMutableAttributedString* s = [[NSMutableAttributedString alloc] initWithString:before];
  if (UIImage* icon = PSPadGlyph(control, font.pointSize * 1.15)) {
    NSTextAttachment* a = [NSTextAttachment new];
    a.image = icon;
    a.bounds = CGRectMake(0, (font.capHeight - icon.size.height) / 2, icon.size.width, icon.size.height);
    [s appendAttributedString:[NSAttributedString attributedStringWithAttachment:a]];
  } else {
    [s appendAttributedString:[[NSAttributedString alloc] initWithString:ControlTitle(control)]];
  }
  [s appendAttributedString:[[NSAttributedString alloc] initWithString:rest]];
  [s addAttributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : [UIColor colorWithWhite:1 alpha:0.8]}
             range:NSMakeRange(0, s.length)];
  return s;
}

void PSApplyDriveBinds(void) {
  NSDictionary<NSString*, NSString*>* saved = PSSettings.shared.driveBinds;
  DriveControl binds[rt::kDriveActionCount];
  for (int i = 0; i < rt::kDriveActionCount; i++) {
    NSString* bind = saved[@(rt::kDriveActions[i].id)];
    binds[i] = DriveControl::kNone;
    for (size_t c = 1; c < kControls; c++)
      if ([bind isEqualToString:@(rt::kDriveControls[c].id)]) binds[i] = DriveControl(c);
  }
  rt::SetDriveBinds(binds);
}

#pragma mark - The controller's controls

// How far each control is pressed (0..1), the most of any controller.
static void ReadLevels(float (&lv)[kControls]) {
  for (float& v : lv) v = 0;
  auto set = [&](DriveControl c, float v) { lv[size_t(c)] = std::max(lv[size_t(c)], v); };
  for (GCController* pad in GCController.controllers) {
    GCExtendedGamepad* g = pad.extendedGamepad;
    if (!g) continue;
    set(DriveControl::kA, g.buttonA.value);
    set(DriveControl::kB, g.buttonB.value);
    set(DriveControl::kX, g.buttonX.value);
    set(DriveControl::kY, g.buttonY.value);
    set(DriveControl::kLB, g.leftShoulder.value);
    set(DriveControl::kRB, g.rightShoulder.value);
    set(DriveControl::kLT, g.leftTrigger.value);
    set(DriveControl::kRT, g.rightTrigger.value);
    set(DriveControl::kView, g.buttonOptions.value);
    set(DriveControl::kL3, g.leftThumbstickButton.value);
    set(DriveControl::kR3, g.rightThumbstickButton.value);
    set(DriveControl::kDpadUp, g.dpad.up.value);
    set(DriveControl::kDpadDown, g.dpad.down.value);
    set(DriveControl::kDpadLeft, g.dpad.left.value);
    set(DriveControl::kDpadRight, g.dpad.right.value);
    const float x = g.rightThumbstick.xAxis.value, y = g.rightThumbstick.yAxis.value;
    // A direction only while the stick is more that way than across, so a slanted push is one.
    if (fabsf(y) >= fabsf(x)) {
      set(DriveControl::kRsUp, std::max(0.f, y));
      set(DriveControl::kRsDown, std::max(0.f, -y));
    } else {
      set(DriveControl::kRsLeft, std::max(0.f, -x));
      set(DriveControl::kRsRight, std::max(0.f, x));
    }
  }
}

#pragma mark - "Press a button"

// The message while a control is waited for. It reads the controller itself (PSPadOwnInput keeps the
// launcher's outline away): a control pressed after it opened is taken when it is let go. B held
// for 1 second cancels instead.
@interface PSBindPrompt : UIViewController <PSPadOwnInput>
- (instancetype)initWithAction:(NSString*)title caught:(void (^)(NSString* control))caught;
@end

@implementation PSBindPrompt {
  void (^_caught)(NSString*);
  CADisplayLink* _link;
  uint32_t _down;   // pressed now (with some give, so a trigger or stick at the edge doesn't flicker)
  uint32_t _fresh;  // pressed since it opened
  CFTimeInterval _bAt;
  BOOL _done;
}

- (instancetype)initWithAction:(NSString*)title caught:(void (^)(NSString*))caught {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = title;
    _caught = [caught copy];
    self.modalPresentationStyle = UIModalPresentationOverFullScreen;
    self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
  }
  return self;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
  self.view.accessibilityViewIsModal = YES;
  // The controller's buttons come to us only (the system would take B as "back").
  GCEventInteraction* ours = [GCEventInteraction new];
  ours.handledEventTypes = GCUIEventTypeGamepad;
  [self.view addInteraction:ours];

  UILabel* title = PSHeader(self.title);
  title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
  UILabel* message = PSBody(@"Press a button to bind the control. Tap Cancel or hold B to cancel.");
  message.textColor = [UIColor colorWithWhite:1 alpha:0.8];
  __weak UILabel* weakMessage = message;
  PSPadKeepIcon(message, ^{  // (B as the connected controller shows it)
    UILabel* m = weakMessage;
    m.attributedText = WithIcon(@"Press a button to bind the control. Tap Cancel or hold ", @"b", @" to cancel.", m.font);
    m.accessibilityLabel = [NSString stringWithFormat:@"Press a button to bind the control. Tap Cancel or hold %@ to cancel.",
                                                      ControlTitle(@"b")];
  });
  UIButton* cancel = [UIButton buttonWithType:UIButtonTypeCustom];
  [cancel setTitle:@"Cancel" forState:UIControlStateNormal];
  [cancel setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
  [cancel setTitleColor:[UIColor colorWithWhite:1 alpha:0.5] forState:UIControlStateHighlighted];
  cancel.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
  cancel.backgroundColor = [UIColor colorWithWhite:1 alpha:0.14];
  cancel.layer.cornerRadius = 22;
  [cancel.heightAnchor constraintEqualToConstant:44].active = YES;
  __weak PSBindPrompt* weakSelf = self;
  [cancel addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf finish:nil]; }]
      forControlEvents:UIControlEventTouchUpInside];

  UIStackView* all = [[UIStackView alloc] initWithArrangedSubviews:@[ title, message, cancel ]];
  all.axis = UILayoutConstraintAxisVertical;
  all.spacing = 8;
  [all setCustomSpacing:20 afterView:message];
  UIVisualEffectView* glass = PSGlassBox(32);
  for (UIView* v in @[ glass, all ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:v];
  }
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [glass.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [glass.centerYAnchor constraintEqualToAnchor:g.centerYAnchor],
    [glass.widthAnchor constraintEqualToConstant:310],
    [all.topAnchor constraintEqualToAnchor:glass.topAnchor constant:22],
    [all.bottomAnchor constraintEqualToAnchor:glass.bottomAnchor constant:-18],
    [all.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor constant:18],
    [all.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor constant:-18],
  ]];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  if (_link || _done) return;
  // What is held already (the A that opened it) is left out until it is let go.
  float lv[kControls];
  ReadLevels(lv);
  for (size_t c = 1; c < kControls; c++)
    if (lv[c] >= 0.5f) _down |= 1u << c;
  _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
  [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  [_link invalidate];
  _link = nil;
}

- (void)tick {
  float lv[kControls];
  ReadLevels(lv);
  const CFTimeInterval now = CACurrentMediaTime();
  const uint32_t bBit = 1u << size_t(DriveControl::kB);
  for (size_t c = 1; c < kControls; c++) {
    const uint32_t bit = 1u << c;
    const bool was = _down & bit;
    const bool is = was ? lv[c] >= 0.25f : lv[c] >= 0.5f;
    if (is && !was) {
      _down |= bit;
      _fresh |= bit;
      if (bit == bBit) _bAt = now;
    } else if (!is && was) {
      _down &= ~bit;
      if (_fresh & bit) {
        [self finish:@(rt::kDriveControls[c].id)];
        return;
      }
    }
  }
  if ((_down & _fresh & bBit) && now - _bAt >= 1.0) [self finish:nil];
}

// (over the game: landscape, as what it is shown over)
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  UIViewController* under = self.presentingViewController;
  return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}

- (void)finish:(NSString*)control {
  if (_done) return;
  _done = YES;
  [_link invalidate];
  _link = nil;
  void (^caught)(NSString*) = _caught;
  [self dismissViewControllerAnimated:YES completion:^{ if (caught) caught(control); }];
}

@end

#pragma mark - The sheet

@interface PSRemapRows : NSObject
@property(nonatomic, weak) UIViewController* sheet;
@property(nonatomic) NSMutableDictionary<NSString*, UIImageView*>* icons;
@property(nonatomic) NSMutableDictionary<NSString*, UILabel*>* binds;
@end

@implementation PSRemapRows

- (void)refresh {
  NSDictionary<NSString*, NSString*>* binds = PSSettings.shared.driveBinds;
  for (NSString* action in self.binds) {
    NSString* control = binds[action];
    UIImage* icon = PSPadGlyph(control, 23);
    self.icons[action].image = icon;
    self.icons[action].hidden = !icon;
    self.icons[action].accessibilityLabel = ControlTitle(control);
    self.binds[action].text = ControlTitle(control);  // ("None" while unbound; its name if it has no icon)
    self.binds[action].hidden = icon != nil;
  }
}

- (void)bind:(NSString*)control to:(NSString*)action {
  PSSettings* st = PSSettings.shared;
  NSMutableDictionary* binds = [st.driveBinds mutableCopy];
  for (NSString* other in binds.allKeys)
    if (![other isEqualToString:action] && [binds[other] isEqualToString:control]) binds[other] = @"";
  binds[action] = control;
  st.driveBinds = binds;
  [st save];
  PSApplyDriveBinds();
  PS_LOG("launcher", "remap: %s on %s", action.UTF8String, control.UTF8String);
  [self refresh];
}

- (void)remap:(NSString*)action title:(NSString*)title {
  UIViewController* sheet = self.sheet;
  if (!sheet || sheet.presentedViewController) return;
  __weak PSRemapRows* weakSelf = self;
  PSBindPrompt* prompt = [[PSBindPrompt alloc] initWithAction:title caught:^(NSString* control) {
    PSRemapRows* me = weakSelf;
    if (!me || !control) return;
    NSDictionary<NSString*, NSString*>* binds = PSSettings.shared.driveBinds;
    if ([binds[action] isEqualToString:control]) return;
    NSString* other = nil;
    for (NSString* a in binds)
      if (![a isEqualToString:action] && [binds[a] isEqualToString:control]) other = a;
    if (!other) {
      [me bind:control to:action];
      return;
    }
    NSString* otherTitle = other;
    for (const rt::DriveActionInfo& a : rt::kDriveActions)
      if ([other isEqualToString:@(a.id)]) otherTitle = @(a.title);
    NSString* rest = [NSString stringWithFormat:@" is already mapped to %@. Continuing will clear its bind.", otherTitle];
    PSAlert* ask = [[PSAlert alloc] initWithTitle:title message:[ControlTitle(control) stringByAppendingString:rest]];
    ask.attributedMessage = WithIcon(@"", control, rest, [UIFont systemFontOfSize:15]);
    [ask add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
    [ask add:@"OK" style:UIAlertActionStyleDefault handler:^{ [weakSelf bind:control to:action]; }];
    ask.preferred = @"OK";
    [me.sheet presentViewController:ask.controller animated:YES completion:nil];
  }];
  [sheet presentViewController:prompt animated:YES completion:nil];
}

@end

static UIView* ActionRow(PSRemapRows* rows, const rt::DriveActionInfo& a) {
  NSString* action = @(a.id), *title = @(a.title);
  UIButton* row = [UIButton buttonWithType:UIButtonTypeCustom];
  row.accessibilityLabel = title;
  UILabel* name = PSBody(title);
  name.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
  UIImageView* icon = [UIImageView new];
  icon.contentMode = UIViewContentModeScaleAspectFit;
  [icon.heightAnchor constraintEqualToConstant:28].active = YES;
  [icon setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [icon setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UILabel* bind = PSBody(@"None");
  bind.textColor = [UIColor colorWithWhite:1 alpha:0.4];
  bind.font = [UIFont systemFontOfSize:15];
  bind.textAlignment = NSTextAlignmentRight;
  [bind setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  UIView* what = name;
  if (a.help) {
    UIStackView* text = [[UIStackView alloc] initWithArrangedSubviews:@[ name, PSHelp(@(a.help)) ]];
    text.axis = UILayoutConstraintAxisVertical;
    text.spacing = 2;
    what = text;
    row.accessibilityHint = @(a.help);
  }
  UIStackView* line = [[UIStackView alloc] initWithArrangedSubviews:@[ what, [UIView new], icon, bind ]];
  line.spacing = 8;
  line.alignment = UIStackViewAlignmentCenter;
  line.userInteractionEnabled = NO;
  line.translatesAutoresizingMaskIntoConstraints = NO;
  [row addSubview:line];
  [NSLayoutConstraint activateConstraints:@[
    [line.topAnchor constraintEqualToAnchor:row.topAnchor constant:6],
    [line.bottomAnchor constraintEqualToAnchor:row.bottomAnchor constant:-6],
    [line.leadingAnchor constraintEqualToAnchor:row.leadingAnchor],
    [line.trailingAnchor constraintEqualToAnchor:row.trailingAnchor],
    [row.heightAnchor constraintGreaterThanOrEqualToConstant:44],
  ]];
  rows.icons[action] = icon;
  rows.binds[action] = bind;
  __weak PSRemapRows* weakRows = rows;
  [row addAction:[UIAction actionWithHandler:^(UIAction*) { [weakRows remap:action title:title]; }]
      forControlEvents:UIControlEventTouchUpInside];
  return row;
}

PSSheet* PSRemapSheet(void) {
  PSRemapRows* rows = [PSRemapRows new];
  rows.icons = [NSMutableDictionary dictionary];
  rows.binds = [NSMutableDictionary dictionary];

  UIStackView* list = [UIStackView new];
  list.axis = UILayoutConstraintAxisVertical;
  list.spacing = 4;
  for (int i = 0; i < rt::kDriveActionCount; i++) {
    if (i) {
      UIView* line = [UIView new];
      line.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
      [line.heightAnchor constraintEqualToConstant:1].active = YES;
      [list addArrangedSubview:line];
    }
    UIView* row = ActionRow(rows, rt::kDriveActions[i]);
    if (!i) row.padFirst = YES;
    [list addArrangedSubview:row];
  }
  UIView* card = [UIView new];
  card.backgroundColor = [PS_BG colorWithAlphaComponent:0.5];
  card.layer.cornerRadius = 16;
  card.layer.cornerCurve = kCACornerCurveContinuous;
  list.translatesAutoresizingMaskIntoConstraints = NO;
  [card addSubview:list];
  UIStackView* page = [[UIStackView alloc] initWithArrangedSubviews:@[ card ]];
  page.axis = UILayoutConstraintAxisVertical;
  page.spacing = 14;
  page.layoutMargins = UIEdgeInsetsMake(0, 20, 30, 20);
  page.layoutMarginsRelativeArrangement = YES;
  page.translatesAutoresizingMaskIntoConstraints = NO;
  UIScrollView* scroll = [UIScrollView new];
  scroll.alwaysBounceVertical = YES;
  [scroll addSubview:page];
  [NSLayoutConstraint activateConstraints:@[
    [list.topAnchor constraintEqualToAnchor:card.topAnchor constant:8],
    [list.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-8],
    [list.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:18],
    [list.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-18],
    [page.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
    [page.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
    [page.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
    [page.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
    [page.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
  ]];

  UIView* defaults = PSSheetHeaderButton(nil, @"Defaults", PSPadX, @"Defaults", ^{
    PSSettings* st = PSSettings.shared;
    st.driveBinds = PSSettings.defaultDriveBinds;
    [st save];
    PSApplyDriveBinds();
    PS_LOG("launcher", "remap: back to Configuration 1");
    [rows refresh];
  });
  PSSheet* sheet = [[PSSheet alloc] initWithTitle:@"Remap Controls" actions:@[ defaults ] content:scroll];
  rows.sheet = sheet;
  objc_setAssociatedObject(sheet, @selector(refresh), rows, OBJC_ASSOCIATION_RETAIN_NONATOMIC);  // (kept as long as the sheet)
  __weak PSRemapRows* weakRows = rows;
  PSPadKeepIcon(rows, ^{ [weakRows refresh]; });
  return sheet;
}
