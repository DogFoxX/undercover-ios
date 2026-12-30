#import "PadNav.h"

#import <GameController/GameController.h>
#import <objc/runtime.h>

#include <algorithm>
#include <cmath>

#import "Shared.h"
#import "Sheet.h"

#include "../core/log.h"

NSNotificationName const PSPadChanged = @"PSPadChanged";

BOOL PSPadConnected(void) {
  for (GCController* c in GCController.controllers)
    if (c.extendedGamepad) return YES;
  return NO;
}

#pragma mark - Xbox or PlayStation

NSNotificationName const PSPadStyleChanged = @"PSPadStyleChanged";

static GCController* CurrentPad() {
  GCController* now = GCController.current;
  if (now.extendedGamepad) return now;
  for (GCController* c in GCController.controllers)
    if (c.extendedGamepad) return c;
  return nil;
}

BOOL PSPadIsPlayStation(void) {
  GCController* c = CurrentPad();
  GCExtendedGamepad* g = c.extendedGamepad;
  if (!g) return NO;
  if ([g isKindOfClass:GCDualSenseGamepad.class] || [g isKindOfClass:GCDualShockGamepad.class]) return YES;
  if ([c.productCategory hasPrefix:@"DualSense"] || [c.productCategory hasPrefix:@"DualShock"]) return YES;
  // Others with PlayStation's buttons (phone grips made for it): their A has a cross on it.
  return [g.buttonA.unmappedSfSymbolsName hasPrefix:@"xmark"];
}

NSString* PSPadSystemSymbol(NSString* control) {
  GCExtendedGamepad* g = CurrentPad().extendedGamepad;
  NSString *view = g.buttonOptions.unmappedSfSymbolsName, *menu = g.buttonMenu.unmappedSfSymbolsName;
  if (view && menu && [view isEqualToString:menu]) return nil;
  return [control isEqualToString:@"view"] ? view : [control isEqualToString:@"menu"] ? menu : nil;
}

NSString* PSPadPlayStationTitle(NSString* control) {
  if (!control.length || !PSPadIsPlayStation()) return nil;
  if ([control isEqualToString:@"view"])
    return [CurrentPad().productCategory hasPrefix:@"DualShock"] ? @"Share" : @"Create";
  static NSDictionary<NSString*, NSString*>* names = @{
    @"a" : @"Cross", @"b" : @"Circle", @"x" : @"Square", @"y" : @"Triangle",
    @"lb" : @"L1", @"rb" : @"R1", @"lt" : @"L2", @"rt" : @"R2", @"l3" : @"L3", @"r3" : @"R3",
    @"menu" : @"Options",
  };
  return names[control];
}

// One for the app: says so when the controller in use has other icons than the one before.
@interface PSPadStyleWatch : NSObject
@end
@implementation PSPadStyleWatch {
  NSString* _was;
}
+ (void)begin {
  static PSPadStyleWatch* one;  // (main thread only)
  if (!one) one = [PSPadStyleWatch new];
}
- (instancetype)init {
  if ((self = [super init])) {
    _was = [self style];
    for (NSNotificationName n in @[ GCControllerDidConnectNotification, GCControllerDidDisconnectNotification,
                                    GCControllerDidBecomeCurrentNotification ])
      [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(changed) name:n object:nil];
  }
  return self;
}
- (NSString*)style {
  if (!PSPadIsPlayStation()) return @"Xbox";
  return [NSString stringWithFormat:@"PlayStation, %@: %@, %@: %@", PSPadPlayStationTitle(@"view"),
                                    PSPadSystemSymbol(@"view") ?: @"no icon", PSPadPlayStationTitle(@"menu"),
                                    PSPadSystemSymbol(@"menu") ?: @"no icon"];
}
- (void)changed {
  dispatch_async(dispatch_get_main_queue(), ^{
    NSString* now = [self style];
    if ([now isEqualToString:self->_was]) return;
    self->_was = now;
    PS_INFO("input", "controller icons: %s", now.UTF8String);
    [NSNotificationCenter.defaultCenter postNotificationName:PSPadStyleChanged object:nil];
  });
}
@end

@interface PSPadIconKeeper : NSObject
@property(nonatomic, copy) void (^set)(void);
@end
@implementation PSPadIconKeeper
- (void)changed { self.set(); }
@end

void PSPadKeepIcon(NSObject* owner, void (^set)(void)) {
  static char key;
  [PSPadStyleWatch begin];
  PSPadIconKeeper* k = [PSPadIconKeeper new];
  k.set = set;
  [NSNotificationCenter.defaultCenter addObserver:k selector:@selector(changed) name:PSPadStyleChanged object:nil];
  objc_setAssociatedObject(owner, &key, k, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  set();
}

UIImage* PSPadIcon(PSPadKey key, CGFloat size) {
  static NSArray<NSString*>* ids = @[ @"a", @"b", @"x", @"y", @"lb", @"rb" ];
  return PSPadGlyph(ids[key - PSPadA], size);
}

@implementation UIView (PSPad)
static char g_key, g_skip, g_first, g_step, g_card, g_top;
static void Keep(UIView* v, char* what, NSNumber* n) { objc_setAssociatedObject(v, what, n, OBJC_ASSOCIATION_RETAIN_NONATOMIC); }
- (PSPadKey)padKey { return (PSPadKey)[objc_getAssociatedObject(self, &g_key) integerValue]; }
- (void)setPadKey:(PSPadKey)v { Keep(self, &g_key, @(v)); }
- (BOOL)padSkip { return [objc_getAssociatedObject(self, &g_skip) boolValue]; }
- (void)setPadSkip:(BOOL)v { Keep(self, &g_skip, @(v)); }
- (BOOL)padFirst { return [objc_getAssociatedObject(self, &g_first) boolValue]; }
- (void)setPadFirst:(BOOL)v { Keep(self, &g_first, @(v)); }
- (float)padStep { return [objc_getAssociatedObject(self, &g_step) floatValue]; }
- (void)setPadStep:(float)v { Keep(self, &g_step, @(v)); }
- (BOOL)padCard { return [objc_getAssociatedObject(self, &g_card) boolValue]; }
- (void)setPadCard:(BOOL)v { Keep(self, &g_card, @(v)); }
- (BOOL)padTop { return [objc_getAssociatedObject(self, &g_top) boolValue]; }
- (void)setPadTop:(BOOL)v { Keep(self, &g_top, @(v)); }
@end

#pragma mark - Dropdowns

static __weak PSMenuButton* g_menuOpen;  // the one whose menu a tap opened

@implementation PSMenuButton
- (instancetype)initWithRow:(UIView*)row {
  if ((self = [super initWithFrame:CGRectZero])) {
    _rows = [[UIStackView alloc] initWithArrangedSubviews:@[ row ]];
    _rows.axis = UILayoutConstraintAxisVertical;
    _rows.userInteractionEnabled = NO;  // (taps on it are the button's)
    _rows.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:_rows];
    [NSLayoutConstraint activateConstraints:@[
      [_rows.topAnchor constraintEqualToAnchor:self.topAnchor],
      [_rows.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
      [_rows.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
      [_rows.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
    ]];
  }
  return self;
}
- (void)addHelp:(UILabel*)help {
  [_rows addArrangedSubview:help];
  self.accessibilityHint = help.text;
}
- (CGSize)intrinsicContentSize { return CGSizeMake(UIViewNoIntrinsicMetric, UIViewNoIntrinsicMetric); }  // (its row's)
- (void)setHighlighted:(BOOL)highlighted {
  [super setHighlighted:highlighted];
  _rows.alpha = highlighted ? 0.5 : 1;
}
// The menu opens at the current choice, on the right and over the help text, not in the middle of it all.
- (CGPoint)menuAttachmentPointForConfiguration:(UIContextMenuConfiguration*)configuration {
  return CGPointMake(CGRectGetMaxX(self.bounds), CGRectGetMaxY(_rows.arrangedSubviews.firstObject.frame));
}
- (void)contextMenuInteraction:(UIContextMenuInteraction*)interaction
    willDisplayMenuForConfiguration:(UIContextMenuConfiguration*)configuration
                           animator:(id<UIContextMenuInteractionAnimating>)animator {
  [super contextMenuInteraction:interaction willDisplayMenuForConfiguration:configuration animator:animator];
  g_menuOpen = self;
}
- (void)contextMenuInteraction:(UIContextMenuInteraction*)interaction
       willEndForConfiguration:(UIContextMenuConfiguration*)configuration
                      animator:(id<UIContextMenuInteractionAnimating>)animator {
  [super contextMenuInteraction:interaction willEndForConfiguration:configuration animator:animator];
  if (g_menuOpen == self) g_menuOpen = nil;
}
@end

// A button's menu as a list next to it, over all of `host`. A tap outside closes it.
@interface PSPadMenu : UIView
- (instancetype)initFor:(UIButton*)button in:(UIView*)host;
- (void)close;
@end

@implementation PSPadMenu {
  CGSize _size;
  UIVisualEffectView* _glass;
  UIView* _list;
}

- (UIButton*)row:(UIAction*)a for:(UIButton*)button {
  const BOOL on = a.state == UIMenuElementStateOn;
  UIButtonConfiguration* c = [UIButtonConfiguration plainButtonConfiguration];
  c.title = a.title;
  c.subtitle = a.subtitle;
  c.titleAlignment = UIButtonConfigurationTitleAlignmentLeading;
  c.baseForegroundColor = UIColor.whiteColor;
  UIImage* check = [UIImage systemImageNamed:@"checkmark"
                           withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:13
                                                                                             weight:UIImageSymbolWeightSemibold]];
  // (a clear one keeps the names in line)
  c.image = [check imageWithTintColor:on ? PS_ACCENT : UIColor.clearColor renderingMode:UIImageRenderingModeAlwaysOriginal];
  c.imagePadding = 10;
  c.contentInsets = NSDirectionalEdgeInsetsMake(10, 12, 10, 18);
  c.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  c.background.cornerRadius = 14;
  UIButton* b = [UIButton buttonWithConfiguration:c primaryAction:nil];
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  b.enabled = !(a.attributes & UIMenuElementAttributesDisabled);
  b.padFirst = on;
  if (on) b.accessibilityTraits |= UIAccessibilityTraitSelected;
  __weak PSPadMenu* weakSelf = self;
  __weak UIButton* weakButton = button;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) {
       PSPadMenu* me = weakSelf;
       if (!me.userInteractionEnabled) return;  // (chosen twice)
       [me close];
       [a performWithSender:weakButton target:nil];
     }]
      forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (instancetype)initFor:(UIButton*)button in:(UIView*)host {
  if (!(self = [super initWithFrame:host.bounds])) return nil;
  self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  self.accessibilityViewIsModal = YES;
  _size = host.bounds.size;
  __weak PSPadMenu* weakSelf = self;
  UIButton* outside = [UIButton buttonWithType:UIButtonTypeCustom];
  outside.frame = self.bounds;
  outside.autoresizingMask = self.autoresizingMask;
  outside.accessibilityLabel = @"Close";
  outside.padSkip = YES;
  [outside addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf close]; }] forControlEvents:UIControlEventTouchUpInside];
  [self addSubview:outside];

  UIStackView* rows = [UIStackView new];
  rows.axis = UILayoutConstraintAxisVertical;
  rows.spacing = 2;
  for (UIMenuElement* e in button.menu.children)
    if ([e isKindOfClass:UIAction.class]) [rows addArrangedSubview:[self row:(UIAction*)e for:button]];

  // Under the button, over it, or wherever it fits.
  const CGFloat pad = 8, gap = 6;
  CGRect at = [button convertRect:button.bounds toView:host];
  if ([button isKindOfClass:PSMenuButton.class]) {  // (its first row, not the help text too)
    UIView* row = ((PSMenuButton*)button).rows.arrangedSubviews.firstObject;
    at = [row convertRect:row.bounds toView:host];
  }
  const CGRect room = CGRectInset(UIEdgeInsetsInsetRect(host.bounds, host.safeAreaInsets), 12, 12);
  const CGSize wants = [rows systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
  const CGFloat w = std::min(std::max(wants.width + 2 * pad, CGFloat(200)), room.size.width);
  const CGFloat h = std::min(wants.height + 2 * pad, room.size.height);
  const CGFloat x = std::clamp(CGRectGetMaxX(at) - w, CGRectGetMinX(room), CGRectGetMaxX(room) - w);
  CGFloat y = CGRectGetMaxY(at) + gap;
  if (y + h > CGRectGetMaxY(room)) y = CGRectGetMinY(at) - gap - h;
  if (y < CGRectGetMinY(room)) y = CGRectGetMaxY(room) - h;

  UIView* panel = [[UIView alloc] initWithFrame:CGRectMake(x, y, w, h)];
  _glass = PSGlassBox(22);  // the system's, as behind its own menus
  _glass.frame = panel.bounds;
  UIScrollView* scroll = [[UIScrollView alloc] initWithFrame:CGRectInset(panel.bounds, pad, pad)];
  scroll.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
  rows.frame = CGRectMake(0, 0, scroll.bounds.size.width, wants.height);
  scroll.contentSize = rows.frame.size;
  [scroll addSubview:rows];
  for (UIView* v in @[ _glass, scroll ]) [panel addSubview:v];
  _list = scroll;
  [self addSubview:panel];
  [host addSubview:self];
  [self layoutIfNeeded];
  // Glass comes and goes by its effect: it isn't drawn while something it is in is half clear.
  UIVisualEffect* effect = _glass.effect;
  _glass.effect = nil;
  _list.alpha = 0;
  [UIView animateWithDuration:0.2 animations:^{
    self->_glass.effect = effect;
    self->_list.alpha = 1;
  }];
  return self;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  // (turned: the button is somewhere else now)
  if (self.superview && !CGSizeEqualToSize(_size, self.bounds.size)) [self close];
}

- (void)close {
  if (!self.userInteractionEnabled) return;
  self.userInteractionEnabled = NO;  // (from here on it doesn't count as open)
  [UIView animateWithDuration:0.15
      animations:^{
        self->_glass.effect = nil;
        self->_list.alpha = 0;
      }
      completion:^(BOOL) { [self removeFromSuperview]; }];
}

@end

#pragma mark - Finding things

namespace {
enum Dir { kNone, kUp, kDown, kLeft, kRight };
constexpr unsigned Bit(PSPadKey k) { return 1u << k; }

// What is held on any of the controllers.
unsigned ReadPad(Dir* dir) {
  unsigned keys = 0;
  *dir = kNone;
  for (GCController* c in GCController.controllers) {
    GCExtendedGamepad* g = c.extendedGamepad;
    if (!g) continue;
    if (g.buttonA.pressed) keys |= Bit(PSPadA);
    if (g.buttonB.pressed) keys |= Bit(PSPadB);
    if (g.buttonX.pressed) keys |= Bit(PSPadX);
    if (g.buttonY.pressed) keys |= Bit(PSPadY);
    if (g.leftShoulder.pressed) keys |= Bit(PSPadLB);
    if (g.rightShoulder.pressed) keys |= Bit(PSPadRB);
    if (*dir != kNone) continue;
    const float x = g.leftThumbstick.xAxis.value, y = g.leftThumbstick.yAxis.value;
    if (g.dpad.up.pressed) *dir = kUp;
    else if (g.dpad.down.pressed) *dir = kDown;
    else if (g.dpad.left.pressed) *dir = kLeft;
    else if (g.dpad.right.pressed) *dir = kRight;
    else if (std::fabs(y) > 0.55f && std::fabs(y) >= std::fabs(x)) *dir = y > 0 ? kUp : kDown;
    else if (std::fabs(x) > 0.55f) *dir = x > 0 ? kRight : kLeft;
  }
  return keys;
}

// Can't be used, or is a link: those are for touch only, and all have the trait.
bool IsOff(UIView* v) {
  if (v.accessibilityTraits & UIAccessibilityTraitLink) return true;
  return [v isKindOfClass:UIControl.class] && !((UIControl*)v).enabled;
}
bool Shown(UIView* v) { return !v.hidden && v.alpha > 0.05 && v.userInteractionEnabled && !v.padSkip; }

// Still somewhere the outline can be, in `scope`.
bool Usable(UIView* v, UIView* scope) {
  if (!v.window || IsOff(v)) return false;
  for (UIView* u = v; u; u = u.superview) {
    if (!Shown(u)) return false;
    if (u == scope) return true;
  }
  return false;
}

// Everything the outline can go to.
void Collect(UIView* v, NSMutableArray<UIView*>* into) {
  if (!Shown(v)) return;
  if (v.padCard || [v isKindOfClass:UIButton.class] || [v isKindOfClass:UISwitch.class] || [v isKindOfClass:UISlider.class] ||
      [v isKindOfClass:UITextField.class]) {
    if (!IsOff(v)) [into addObject:v];
    return;
  }
  for (UIView* u in v.subviews) Collect(u, into);
}
NSArray<UIView*>* All(UIView* scope) {
  NSMutableArray<UIView*>* all = [NSMutableArray array];
  Collect(scope, all);
  return all;
}

// The button for `key` in a padCard, also while it doesn't show.
UIView* FindButton(UIView* v, PSPadKey key) {
  if (v.padKey == key) return v;
  for (UIView* u in v.subviews)
    if (UIView* got = FindButton(u, key)) return got;
  return nil;
}

UIView* FindKey(UIView* v, PSPadKey key) {
  if (v.hidden || !v.userInteractionEnabled) return nil;
  if (v.padKey == key) return v;
  for (UIView* u in v.subviews)
    if (UIView* got = FindKey(u, key)) return got;
  return nil;
}

// The text field with the keyboard.
UITextField* Editing(UIView* v) {
  if ([v isKindOfClass:UITextField.class]) return v.isFirstResponder ? (UITextField*)v : nil;
  for (UIView* u in v.subviews)
    if (UITextField* got = Editing(u)) return got;
  return nil;
}

// The list or page it is in, which scrolls up and down.
UIScrollView* ScrollOf(UIView* v, UIView* scope) {
  for (UIView* u = v.superview; u && u != scope; u = u.superview)
    if ([u isKindOfClass:UIScrollView.class] && !((UIScrollView*)u).pagingEnabled && ((UIScrollView*)u).scrollEnabled)
      return (UIScrollView*)u;
  return nil;
}

// How much of a list's lower end can't be seen: what iOS keeps free there, or what is cut off.
CGFloat CoveredBelow(UIScrollView* list) {
  UIView* window = list.window;
  CGRect seen = CGRectIntersection([list convertRect:list.bounds toView:window], window.bounds);
  for (UIView* u = list.superview; u && u != window; u = u.superview)
    if (u.clipsToBounds) seen = CGRectIntersection(seen, [u convertRect:u.bounds toView:window]);
  if (CGRectIsEmpty(seen)) return list.adjustedContentInset.bottom;
  const CGFloat cut = CGRectGetMaxY(list.bounds) - CGRectGetMaxY([list convertRect:seen fromView:window]);
  return std::max(list.adjustedContentInset.bottom, cut);
}

bool InSight(UIView* v, UIView* scope) {
  UIScrollView* s = ScrollOf(v, scope);
  if (!s) return true;
  const CGFloat y = CGRectGetMidY([v convertRect:v.bounds toView:s]);
  return y > CGRectGetMinY(s.bounds) && y < CGRectGetMaxY(s.bounds);
}

CGRect RectIn(UIView* v, UIView* scope) { return [v convertRect:v.bounds toView:scope]; }

// The closest one in that direction, those in line with `from` first. `far`: to the side, also
// those that aren't level with it, if they are wholly next to it (the home screen's other column).
UIView* Next(NSArray<UIView*>* all, UIView* from, Dir dir, UIView* scope, bool far, bool (^take)(UIView*)) {
  const CGRect f = RectIn(from, scope);
  UIView* best = nil;
  CGFloat least = CGFLOAT_MAX;
  for (UIView* v in all) {
    if (v == from || !take(v)) continue;
    const CGRect r = RectIn(v, scope);
    // How far apart they are; less than nothing: how much they overlap.
    const CGFloat apartX = std::max(CGRectGetMinX(r) - CGRectGetMaxX(f), CGRectGetMinX(f) - CGRectGetMaxX(r));
    const CGFloat apartY = std::max(CGRectGetMinY(r) - CGRectGetMaxY(f), CGRectGetMinY(f) - CGRectGetMaxY(r));
    const CGFloat gapX = std::max(CGFloat(0), apartX), gapY = std::max(CGFloat(0), apartY);
    const CGFloat dx = CGRectGetMidX(r) - CGRectGetMidX(f), dy = CGRectGetMidY(r) - CGRectGetMidY(f);
    CGFloat score;
    if (dir == kUp || dir == kDown) {
      if ((dir == kDown ? dy : -dy) <= 4 || apartY < -4) continue;
      score = gapY + 2 * gapX + 0.1 * std::fabs(dx);
    } else {
      if ((dir == kRight ? dx : -dx) <= 4 || apartX < -4 || (!far && gapY > 24)) continue;
      score = gapX + 3 * gapY + 0.1 * std::fabs(dy);
    }
    if (score < least) least = score, best = v;
  }
  return best;
}

// Where the outline starts: what is meant for it, or the topmost one in sight, from the left.
UIView* First(NSArray<UIView*>* all, UIView* scope) {
  UIView* best = nil;
  CGRect b = CGRectNull;
  for (UIView* v in all) {
    if (v.padFirst) return v;
    if (!InSight(v, scope)) continue;
    const CGRect r = RectIn(v, scope);
    const CGFloat dy = CGRectGetMidY(r) - CGRectGetMidY(b);
    if (!best || dy < -12 || (dy <= 12 && CGRectGetMinX(r) < CGRectGetMinX(b))) best = v, b = r;
  }
  return best;
}

UIView* Nearest(NSArray<UIView*>* all, CGRect to, UIView* scope) {
  UIView* best = nil;
  CGFloat least = CGFLOAT_MAX;
  for (UIView* v in all) {
    const CGRect r = RectIn(v, scope);
    const CGFloat d = std::hypot(CGRectGetMidX(r) - CGRectGetMidX(to), CGRectGetMidY(r) - CGRectGetMidY(to));
    if (d < least) least = d, best = v;
  }
  return best;
}

// What the outline goes around (`on`: the control or its box), and how round it is there.
CGRect Outline(UIView* v, UIView* __strong* on, CGFloat* radius) {
  *on = v;
  if ([v isKindOfClass:UITextField.class]) {
    if ([v.superview.superview isKindOfClass:UIVisualEffectView.class]) *on = v.superview.superview;
    else if (v.superview.layer.cornerRadius > 0) *on = v.superview;
  }
  const CGFloat out = 3;
  const CGRect b = (*on).bounds;
  if ([v isKindOfClass:UISlider.class]) {
    *radius = 14;
    return CGRectInset(b, -6, 0);
  }
  if ([v isKindOfClass:UIButton.class]) {
    UIButton* button = (UIButton*)v;
    if (UIButtonConfiguration* c = button.configuration) {
      if (c.cornerStyle == UIButtonConfigurationCornerStyleCapsule) {
        *radius = b.size.height / 2 + out;
        return CGRectInset(b, -out, -out);
      }
      *radius = c.background.cornerRadius;  // (a row of PSPadMenu: the next one is right under it)
      return b;
    }
    if ([v isKindOfClass:PSMenuButton.class]) {  // (its row has no room around it itself)
      *radius = 16;
      return CGRectInset(b, -10, -5);
    }
    if (v.layer.cornerRadius <= 0) {  // Only a text or an icon, though the button may be as wide as its card.
      CGRect seen = CGRectNull;
      if (button.currentTitle.length) seen = CGRectUnion(seen, button.titleLabel.frame);
      if (button.currentImage) seen = CGRectUnion(seen, button.imageView.frame);
      *radius = 10;
      return CGRectInset(CGRectIsNull(seen) ? b : seen, -8, -6);
    }
  }
  *radius = ((*on).layer.cornerRadius > 0 ? (*on).layer.cornerRadius : b.size.height / 2) + out;
  return CGRectInset(b, -out, -out);
}
}  // namespace

#pragma mark - Moving about

// Where the outline was in something that a pop-up or dropdown was opened over.
@interface PSPadPlace : NSObject
@property(nonatomic, weak) UIView* view;
@property(nonatomic) CGRect rect;
@end
@implementation PSPadPlace
@end

@implementation PSPadNav {
  __weak UIViewController* _root;
  CADisplayLink* _link;
  BOOL _wanted;  // between start and stop
  BOOL _connected;
  BOOL _fresh;   // what is held already doesn't count
  unsigned _held;
  Dir _dir;
  CFTimeInterval _repeatAt;
  unsigned _hold;         // LB or RB, while it is kept down, and when it presses again
  CFTimeInterval _holdAt;
  BOOL _holdingB;         // for holdB
  double _heldB;
  CFTimeInterval _heldBAt;

  __weak UIView* _scope;  // what it moves about in
  __weak UIView* _focus;  // the control with the outline
  CGRect _rect;           // where that was in _scope
  NSMapTable<UIView*, PSPadPlace*>* _places;
  __weak PSPadMenu* _menu;
  UIView* _ring;
  __weak UIView* _lit;    // the padCard whose button for Y shows
  BOOL _follow;           // its page still has to scroll to it
  __weak UIScrollView* _list;  // that page, and how it is doing
  CGFloat _y, _speed;
  CGFloat _wide;          // how wide _scope was: after a turn its pages are laid out anew
  CFTimeInterval _still;  // how long it has been where it should be
  CFTimeInterval _ticked;
}

- (instancetype)initWithRoot:(UIViewController*)root {
  if ((self = [super init])) {
    _root = root;
    _rect = CGRectNull;
    _places = [NSMapTable weakToStrongObjectsMapTable];
    _ring = [UIView new];
    _ring.userInteractionEnabled = NO;
    _ring.layer.borderColor = UIColor.whiteColor.CGColor;
    _ring.layer.borderWidth = 1.5;
    _ring.layer.cornerCurve = kCACornerCurveContinuous;
    _ring.layer.zPosition = 1;
    _connected = PSPadConnected();
    for (NSNotificationName n in @[ GCControllerDidConnectNotification, GCControllerDidDisconnectNotification ])
      [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(changed) name:n object:nil];
  }
  return self;
}

- (void)changed {
  dispatch_async(dispatch_get_main_queue(), ^{
    const BOOL now = PSPadConnected();
    if (now == self->_connected) return;
    self->_connected = now;
    [self update];
    [NSNotificationCenter.defaultCenter postNotificationName:PSPadChanged object:nil];
  });
}

- (void)start {
  _wanted = YES;
  [self update];
}

- (void)stop {
  _wanted = NO;
  [self update];
}

- (void)update {
  const BOOL run = _wanted && _connected;
  if (run == (_link != nil)) return;
  if (run) {
    _fresh = YES;
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
    _link.preferredFrameRateRange = CAFrameRateRangeMake(30, 60, 60);
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
  } else {
    [_link invalidate];
    _link = nil;
    [self letGoOfB];
    [_ring removeFromSuperview];
    FindButton(_lit, PSPadY).hidden = YES;
    _lit = nil;
  }
}

- (void)letGoOfB {
  if (!_holdingB) return;
  _holdingB = NO;
  if (_holdB) _holdB(-1);
}

- (void)tick {
  Dir dir;
  const unsigned keys = ReadPad(&dir);
  unsigned down = keys & ~_held;
  _held = keys;
  const CFTimeInterval now = CACurrentMediaTime();
  bool move = false;
  if (dir != _dir) {
    _dir = dir;
    _repeatAt = now + 0.4;
    move = dir != kNone;
  } else if (dir != kNone && now >= _repeatAt) {
    _repeatAt = now + 0.11;
    move = true;
  }
  if (_fresh) {
    _fresh = NO;
    down = 0;
    move = false;
    _hold = 0;
  }
  if (!(keys & _hold)) _hold = 0;

  UIViewController* front = _root;
  while (front.presentedViewController) front = front.presentedViewController;
  if (_holdingB) {
    if (_blocked || front != _root || !(keys & Bit(PSPadB))) {
      [self letGoOfB];
    } else {  // (nothing else does anything meanwhile)
      _heldB += std::min(now - _heldBAt, 0.1);  // (the time away from the app doesn't count)
      _heldBAt = now;
      _holdB(_heldB);
      return;
    }
  }
  if (_blocked || front.isBeingPresented || front.isBeingDismissed || [front conformsToProtocol:@protocol(PSPadOwnInput)]) {
    [_ring removeFromSuperview];
    return;
  }
  if ([NSBundle bundleForClass:front.class] != NSBundle.mainBundle) {  // the system's: a file picker, a share sheet
    [_ring removeFromSuperview];
    if ((down & Bit(PSPadB)) && ![front isKindOfClass:UIAlertController.class]) [front dismissViewControllerAnimated:YES completion:nil];
    return;
  }
  if (PSMenuButton* open = g_menuOpen) {  // the system's menu, opened with a tap
    if (open.window) {
      if (down & Bit(PSPadB)) [open.contextMenuInteraction dismissMenu];
      return;
    }
    g_menuOpen = nil;
  }

  PSPadMenu* menu = _menu;
  if (!menu.superview || !menu.userInteractionEnabled) menu = nil;
  [self enter:menu ?: front.view];
  [self findPlace];
  UIView* scope = _scope;
  if (scope.bounds.size.width != _wide) {
    _wide = scope.bounds.size.width;
    _follow = YES;
    _still = 0;
  }
  // Through the tabs while LB or RB is held, to the last one: not at once, so that a press is one tab,
  // and no faster than a page takes to slide in.
  if (const unsigned tab = down & (Bit(PSPadLB) | Bit(PSPadRB))) {
    _hold = tab & Bit(PSPadLB) ? Bit(PSPadLB) : Bit(PSPadRB);
    _holdAt = now + 0.5;
  } else if (_hold && now >= _holdAt) {
    down |= _hold;
    _holdAt = now + 0.35;
  }
  UITextField* typing = down || move ? Editing(scope) : nil;
  if (typing) {  // the keyboard is in the way of the rest
    [typing resignFirstResponder];
    if (move) [self move:dir];
  } else if (down & Bit(PSPadB)) {
    if (menu) {
      [menu close];
    } else if (front == _root && _holdB) {
      _holdingB = YES;
      _heldB = 0;
      _heldBAt = now;
    } else {
      [self press:FindKey(scope, PSPadB)];
    }
  } else if (down & Bit(PSPadA)) {
    UIView* at = _focus;
    [self press:at.padCard ? FindButton(at, PSPadA) : at];
  } else if (down & Bit(PSPadY)) {
    if (_focus.padCard) [self press:FindButton(_focus, PSPadY)];
  } else if (down & Bit(PSPadX)) {
    [self press:FindKey(scope, PSPadX)];
  } else if (down & Bit(PSPadLB)) {
    [self press:FindKey(scope, PSPadLB)];
  } else if (down & Bit(PSPadRB)) {
    [self press:FindKey(scope, PSPadRB)];
  } else if (move) {
    [self move:dir];
  }
  [self light];
  [self follow:std::min(now - _ticked, 0.1)];
  _ticked = now;
  const float rate = _follow ? 120 : 60;
  if (_link.preferredFrameRateRange.preferred != rate) _link.preferredFrameRateRange = CAFrameRateRangeMake(30, rate, rate);
  [self drawRing];
}

// Into a pop-up or dropdown, or back from one: where the outline was is kept for each.
- (void)enter:(UIView*)scope {
  UIView* old = _scope;
  if (scope == old) return;
  if (old) {
    PSPadPlace* p = [PSPadPlace new];
    p.view = _focus;
    p.rect = _rect;
    [_places setObject:p forKey:old];
  }
  PSPadPlace* p = [_places objectForKey:scope];
  _scope = scope;
  _follow = NO;
  _hold = 0;
  _focus = p.view;
  _rect = p ? p.rect : CGRectNull;
  // The controller's buttons come to us only, should the system want them for something of its own.
  for (id<UIInteraction> i in scope.interactions)
    if ([i isKindOfClass:GCEventInteraction.class]) return;
  GCEventInteraction* ours = [GCEventInteraction new];
  ours.handledEventTypes = GCUIEventTypeGamepad;
  [scope addInteraction:ours];
}

// Keeps the outline on something that is there: a page is built again after most changes.
- (void)findPlace {
  UIView* scope = _scope;
  UIView* focus = _focus;
  if (!Usable(focus, scope)) {
    BOOL left = NO;  // (its tab isn't the one shown now: that starts from its top)
    for (UIView* u = focus.window ? focus : nil; u; u = u.superview) left |= u.padSkip;
    NSArray<UIView*>* all = All(scope);
    focus = left || CGRectIsNull(_rect) ? First(all, scope) : Nearest(all, _rect, scope);
    _focus = focus;
    if (focus.padFirst || ScrollOf(focus, scope).padTop) _follow = YES, _still = 0;
  }
  if (focus) _rect = RectIn(focus, scope);
}

- (void)press:(UIView*)v {
  if (!v || IsOff(v)) return;
  if ([v isKindOfClass:UISwitch.class]) {
    UISwitch* s = (UISwitch*)v;
    [s setOn:!s.on animated:YES];
    [s sendActionsForControlEvents:UIControlEventValueChanged];
  } else if ([v isKindOfClass:UITextField.class]) {
    [v becomeFirstResponder];
  } else if ([v isKindOfClass:UIButton.class]) {
    UIButton* b = (UIButton*)v;
    if (b.menu && b.showsMenuAsPrimaryAction) {
      PSPadMenu* menu = [[PSPadMenu alloc] initFor:b in:_scope];
      _menu = menu;
      return;
    }
    if (b.padKey != PSPadLB && b.padKey != PSPadRB) {  // (those don't flash: the tab changes)
      b.highlighted = YES;
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ b.highlighted = NO; });
    }
    if (b.allControlEvents & UIControlEventTouchUpInside) [b sendActionsForControlEvents:UIControlEventTouchUpInside];
    else [b performPrimaryAction];
  }
}

- (void)move:(Dir)dir {
  UIView* scope = _scope;
  UIView* from = _focus;
  if (!from) return;
  const bool sideways = dir == kLeft || dir == kRight;
  if (sideways && [from isKindOfClass:UISlider.class]) {
    UISlider* s = (UISlider*)from;
    const float step = s.padStep > 0 ? s.padStep : (s.maximumValue - s.minimumValue) / 20;
    const float to = std::clamp(s.value + (dir == kRight ? step : -step), s.minimumValue, s.maximumValue);
    if (to == s.value) return;
    s.value = to;
    [s sendActionsForControlEvents:UIControlEventValueChanged];
    [s sendActionsForControlEvents:UIControlEventTouchUpInside];  // (that saves it)
    return;
  }
  UIScrollView* list = ScrollOf(from, scope);
  NSArray<UIView*>* all = All(scope);
  bool (^inList)(UIView*) = ^bool(UIView* v) { return ScrollOf(v, scope) == list; };
  UIView* to = Next(all, from, dir, scope, false, inList);
  if (!to && !sideways && list) {
    // No more that way in the list: first what is left of it (text, or cards not made yet).
    const UIEdgeInsets edge = list.adjustedContentInset;
    const CGFloat top = -edge.top, bottom = std::max(top, list.contentSize.height + edge.bottom - list.bounds.size.height);
    const CGFloat now = list.contentOffset.y, half = list.bounds.size.height / 2;
    const CGFloat y = std::clamp(now + (dir == kDown ? half : -half), top, bottom);
    if (std::fabs(y - now) > 1) {
      _follow = NO;
      [UIView animateWithDuration:0.2 animations:^{
        list.contentOffset = CGPointMake(list.contentOffset.x, y);
        [list layoutIfNeeded];
      }];
      [self findPlace];
      from = _focus;
      if (from) to = Next(All(scope), from, dir, scope, false, inList);
      if (!to) return;
    }
  }
  bool (^around)(UIView*) = ^bool(UIView* v) { return InSight(v, scope); };
  if (!to) to = Next(all, from, dir, scope, false, around);
  if (!to && sideways) to = Next(all, from, dir, scope, true, around);
  if (!to) return;
  _focus = to;
  _rect = RectIn(to, scope);
  _follow = YES;
  _still = 0;
}

// The Y button of the card the outline is at.
- (void)light {
  UIView* card = _focus.padCard ? _focus : nil;
  UIView* old = _lit;
  if (card == old) return;
  if (!card && old && ![old isDescendantOfView:_scope]) return;  // (an alert or so is over it: it stays as it was)
  FindButton(old, PSPadY).hidden = YES;
  FindButton(card, PSPadY).hidden = NO;
  _lit = card;
}

// Scrolls the page until the control, the text of its row and some room around them are in view, or
// in a padTop list until it is at the top. A bit each time, and not with the system's own animation:
// that ends as soon as the page is laid out again.
- (void)follow:(CFTimeInterval)dt {
  UIView* v = _focus;
  UIScrollView* list = _follow && v ? ScrollOf(v, _scope) : nil;
  if (!list || list.tracking) {  // (a finger has it now)
    _follow = NO;
    _list = nil;
    return;
  }
  const CGFloat now = list.contentOffset.y;
  if (list != _list) {
    _list = list;
    _y = now;
    _speed = 0;
  } else if (std::fabs(_y - now) > 1) {
    PS_LOG("launcher", "list moved from %.0f to %.0f while it follows the controller", double(_y), double(now));
    _y = now;
  }
  CGRect r = [v convertRect:v.bounds toView:list];
  const CGFloat top = list.adjustedContentInset.top, height = list.bounds.size.height;
  CGFloat to = now;
  if (list.padTop) {
    to = CGRectGetMinY(r) - 4 - top;  // (the outline is 3 wide of it)
    // The last ones get there too: room under them, as much as that takes.
    UIEdgeInsets own = list.contentInset;
    const CGFloat lowest = list.contentSize.height + list.adjustedContentInset.bottom - height;  // as far as it goes now
    const CGFloat more = std::max(to - lowest, -own.bottom);
    if (more > 0.5 || (more < -0.5 && now <= lowest + more)) {  // (no less while it is still scrolled into it)
      own.bottom += more;
      list.contentInset = own;
    }
  } else {
    UIView* row = v.superview;
    if (row != list && row.bounds.size.height < 130) r = CGRectUnion(r, [row convertRect:row.bounds toView:list]);
    const CGFloat covered = CoveredBelow(list), high = height - top - covered;
    const CGFloat room = std::clamp((high - r.size.height) / 2, CGFloat(0), CGFloat(44));
    to = std::max(to, CGRectGetMaxY(r) + room - high - top);  // its bottom in view
    to = std::min(to, CGRectGetMinY(r) - room - top);         // and, before that, its top
    to = std::min(to, list.contentSize.height + covered - height);
  }
  to = std::max(to, -top);

  // It stays with it a little longer: the page may only get its size now.
  _still = std::fabs(to - now) < 1 ? _still + dt : 0;
  if (_still > 0.3) {
    const CGRect at = [v convertRect:v.bounds toView:list];
    if (CGRectGetMinY(at) < now - 1 || CGRectGetMaxY(at) > now + height - CoveredBelow(list) + 1)
      PS_LOG("launcher", "highlighted one not all in view: at %.0f-%.0f, list at %.0f, %.0f high, %.0f covered, content %.0f",
             double(CGRectGetMinY(at)), double(CGRectGetMaxY(at)), double(now), double(height), double(CoveredBelow(list)),
             double(list.contentSize.height));
    _follow = NO;
    _list = nil;
    return;
  }
  // A spring that doesn't swing: it starts and ends softly, also when the outline moves on meanwhile.
  const CGFloat pull = list.padTop ? 13 : 18, away = _y - to, e = std::exp(-pull * dt);
  const CGFloat step = (_speed + pull * away) * dt;
  _y = to + (away + step) * e;
  _speed = (_speed - pull * step) * e;
  if (std::fabs(_y - to) < 0.5 && std::fabs(_speed) < 20) _y = to, _speed = 0;
  if (std::fabs(_y - now) > 0.1) list.contentOffset = CGPointMake(list.contentOffset.x, _y);
}

// The outline is in the page or list the control is in, so it scrolls with it.
- (void)drawRing {
  UIView* v = _focus;
  if (!v.window) {
    [_ring removeFromSuperview];
    return;
  }
  UIView* on;
  CGFloat radius;
  const CGRect r = Outline(v, &on, &radius);
  // (Not in its row: that would lay the page out again each time, which stops its scrolling.)
  UIView* host = ScrollOf(v, _scope) ?: on.superview;
  if (_ring.superview != host) [host addSubview:_ring];
  _ring.frame = [on convertRect:r toView:host];
  _ring.layer.cornerRadius = std::min(radius, r.size.height / 2);
}

@end
