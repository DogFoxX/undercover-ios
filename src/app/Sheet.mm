#import "Sheet.h"

#import "Shared.h"

#pragma mark - Glass

// iOS 26 and later draw sheets in their own glass by themselves, as long as nothing here gives
// them a background: no backgroundColor on the view, and no `backgroundEffect` on the sheet or
// its detents (with a UIGlassEffect there, 0.1.0 b1 had no background at all).
// Only a sheet that stays under the full height is glass; at the full height it is opaque.
static const CGFloat kGlassHeight = 0.85;

void PSGlassSheet(UIViewController* vc, BOOL full) {
  vc.modalPresentationStyle = UIModalPresentationPageSheet;
  UISheetPresentationController* sheet = vc.sheetPresentationController;
  // In landscape the system's half-height detent isn't there, so half sheets use this one too.
  UISheetPresentationControllerDetent* tall = [UISheetPresentationControllerDetent
      customDetentWithIdentifier:@"tall"
                        resolver:^CGFloat(id<UISheetPresentationControllerDetentResolutionContext> context) {
                          const BOOL landscape =
                              context.containerTraitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
                          if (!full && !landscape) return UISheetPresentationControllerDetentInactive;
                          return context.maximumDetentValue * kGlassHeight;
                        }];
  // (half sheets can still be pulled up, and the keyboard does it in landscape)
  sheet.detents = full ? @[ tall ]
                       : @[ UISheetPresentationControllerDetent.mediumDetent, tall, UISheetPresentationControllerDetent.largeDetent ];
  sheet.prefersGrabberVisible = !full;
  sheet.prefersScrollingExpandsWhenScrolledToEdge = NO;  // (a short drag scrolls a long list)
  sheet.prefersEdgeAttachedInCompactHeight = YES;        // (a sheet in landscape too, not the whole screen)
}

// What glass was before iOS 26.
static UIVisualEffect* Blur() { return [UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThickMaterialDark]; }

void PSGlassBackdrop(UIViewController* vc) {
  if (@available(iOS 26.0, *)) return;  // the sheet itself is glass
  vc.view.backgroundColor = UIColor.clearColor;
  UIVisualEffectView* v = [[UIVisualEffectView alloc] initWithEffect:Blur()];
  v.frame = vc.view.bounds;
  v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [vc.view insertSubview:v atIndex:0];
}

UIVisualEffectView* PSGlassBox(CGFloat radius) {
  UIVisualEffectView* v = [UIVisualEffectView new];
  if (@available(iOS 26.0, *)) {
    v.effect = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
    v.cornerConfiguration = [UICornerConfiguration configurationWithUniformRadius:[UICornerRadius fixedRadius:radius]];
  } else {
    v.effect = Blur();
    v.layer.cornerRadius = radius;
    v.layer.cornerCurve = kCACornerCurveContinuous;
    v.clipsToBounds = YES;
  }
  return v;
}

#pragma mark - Parts

UIView* PSSheetHeader(UIViewController* vc, NSArray<UIView*>* right) {
  __weak UIViewController* weakVc = vc;
  UIView* close = PSSheetHeaderButton(PSSheetSymbol(@"xmark"), nil, PSPadB, @"Back",
                                      ^{ [weakVc dismissViewControllerAnimated:YES completion:nil]; });
  UILabel* title = PSHeader(vc.title);
  title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
  title.accessibilityTraits = UIAccessibilityTraitHeader;
  UIStackView* actions = [[UIStackView alloc] initWithArrangedSubviews:right];
  actions.spacing = 8;
  for (UIView* v in @[ close, title, actions ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [vc.view addSubview:v];
  }
  UILayoutGuide* g = vc.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [close.topAnchor constraintEqualToAnchor:g.topAnchor constant:16],
    [close.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:18],
    [title.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [title.centerYAnchor constraintEqualToAnchor:close.centerYAnchor],
    [actions.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-18],
    [actions.centerYAnchor constraintEqualToAnchor:close.centerYAnchor],
  ]];
  return close;
}

UIImage* PSSheetSymbol(NSString* name) {
  return [UIImage systemImageNamed:name
                 withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:16 weight:UIImageSymbolWeightSemibold]];
}

// The system's own glass buttons, as in its bars (iOS 26 and later). Primary ones are a plain button
// with the glass behind it: in the system's "prominent" glass button, as in any glass's contentView,
// the text and icon are recoloured to nearly white, whatever colour they are given (seen on iOS 27).
static UIButton* SheetButton(BOOL primary, NSString* title, UIImage* icon, void (^tapped)(void)) {
  UIColor* ink = primary ? PS_BG2 : UIColor.whiteColor;
  UIButtonConfiguration* on;
  if (@available(iOS 26.0, *)) {
    if (primary) {
      UIGlassEffect* glass = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
      glass.tintColor = PS_ACCENT;
      UIVisualEffectView* back = [[UIVisualEffectView alloc] initWithEffect:glass];
      back.cornerConfiguration = [UICornerConfiguration capsuleConfiguration];
      back.userInteractionEnabled = NO;
      on = [UIButtonConfiguration plainButtonConfiguration];
      on.background.customView = back;
    } else {
      on = [UIButtonConfiguration glassButtonConfiguration];
    }
  } else {
    on = primary ? [UIButtonConfiguration filledButtonConfiguration] : [UIButtonConfiguration grayButtonConfiguration];
    if (primary) on.baseBackgroundColor = PS_ACCENT;
  }
  // One that is off: flat and paler, with the same text.
  UIButtonConfiguration* off = [UIButtonConfiguration plainButtonConfiguration];
  off.background.backgroundColor = [(primary ? PS_ACCENT : UIColor.whiteColor) colorWithAlphaComponent:primary ? 0.6 : 0.12];
  off.background.backgroundColorTransformer = ^(UIColor* c) { return c; };
  for (UIButtonConfiguration* c in @[ on, off ]) {
    c.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    c.baseForegroundColor = ink;
    c.image = icon;
    c.imageColorTransformer = ^(UIColor*) { return ink; };
    c.contentInsets = title ? NSDirectionalEdgeInsetsMake(0, 18, 0, 18) : NSDirectionalEdgeInsetsZero;
    if (!title) continue;
    c.title = title;
    c.imagePadding = 8;
    c.titleLineBreakMode = NSLineBreakByTruncatingTail;
    c.titleTextAttributesTransformer = ^(NSDictionary<NSAttributedStringKey, id>* now) {
      NSMutableDictionary* text = [now mutableCopy];
      text[NSFontAttributeName] = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
      text[NSForegroundColorAttributeName] = ink;
      return (NSDictionary<NSAttributedStringKey, id>*)text;
    };
  }
  UIButton* b = [UIButton buttonWithConfiguration:on
                                    primaryAction:[UIAction actionWithHandler:^(UIAction*) { tapped(); }]];
  b.tintColor = primary ? PS_ACCENT : UIColor.whiteColor;
  __block BOOL was = YES;
  b.configurationUpdateHandler = ^(UIButton* me) {
    if (primary) {  // (the system's glass buttons grow a little under the finger too)
      const CGAffineTransform size = me.highlighted ? CGAffineTransformMakeScale(1.04, 1.04) : CGAffineTransformIdentity;
      if (!CGAffineTransformEqualToTransform(me.transform, size))
        [UIView animateWithDuration:0.15 delay:0 options:UIViewAnimationOptionAllowUserInteraction | UIViewAnimationOptionBeginFromCurrentState
                         animations:^{ me.transform = size; } completion:nil];
    }
    if (me.enabled == was) return;
    was = me.enabled;
    me.configuration = was ? on : off;
  };
  [b.heightAnchor constraintEqualToConstant:44].active = YES;
  return b;
}

UIButton* PSSheetIconButton(UIImage* icon, NSString* label, void (^tapped)(void)) {
  UIButton* b = SheetButton(NO, nil, icon, tapped);
  b.accessibilityLabel = label;
  [b.widthAnchor constraintEqualToConstant:44].active = YES;
  return b;
}

UIButton* PSSheetTextButton(NSString* title, UIImage* icon, BOOL primary, void (^tapped)(void)) {
  UIButton* b = SheetButton(primary, title, icon, tapped);
  [b.widthAnchor constraintGreaterThanOrEqualToConstant:primary ? 100 : 44].active = YES;
  return b;
}

// The two looks of a button at a sheet's top: one of them shows.
@interface PSPadSwap : UIStackView
- (instancetype)initWithTouch:(UIView*)touch pad:(UIView*)pad;
@end

@implementation PSPadSwap
- (instancetype)initWithTouch:(UIView*)touch pad:(UIView*)pad {
  if ((self = [super initWithFrame:CGRectZero])) {
    [self addArrangedSubview:touch];
    [self addArrangedSubview:pad];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(choose) name:PSPadChanged object:nil];
    [self choose];
  }
  return self;
}
- (void)choose {
  const BOOL pad = PSPadConnected();
  self.arrangedSubviews[0].hidden = pad;
  self.arrangedSubviews[1].hidden = !pad;
}
@end

UIView* PSSheetHeaderButton(UIImage* icon, NSString* title, PSPadKey key, NSString* padTitle, void (^tapped)(void)) {
  UIButton* touch = title ? PSSheetTextButton(title, icon, NO, tapped)
                          : PSSheetIconButton(icon, key == PSPadB ? @"Close" : padTitle, tapped);
  UIButton* pad = PSSheetTextButton(padTitle, PSPadIcon(key, 19), NO, tapped);
  UIButtonConfiguration* c = pad.configuration;
  c.imagePadding = 7;
  c.contentInsets = NSDirectionalEdgeInsetsMake(0, 13, 0, 16);
  pad.configuration = c;
  __weak UIButton* weakPad = pad;
  PSPadKeepIcon(pad, ^{
    UIButtonConfiguration* now = weakPad.configuration;
    now.image = PSPadIcon(key, 19);
    weakPad.configuration = now;
  });
  pad.padKey = key;
  UIView* both = [[PSPadSwap alloc] initWithTouch:touch pad:pad];
  both.padSkip = YES;
  return both;
}

#pragma mark - Full sheet

@implementation PSSheet {
  NSArray<UIView*>* _actions;
  UIView* _content;
}

- (instancetype)initWithTitle:(NSString*)title actions:(NSArray<UIView*>*)actions content:(UIView*)content {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = title;
    _actions = [actions copy];
    _content = content;
    PSGlassSheet(self, YES);
  }
  return self;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  PSGlassBackdrop(self);
  UIView* close = PSSheetHeader(self, _actions);
  _content.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:_content];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [_content.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:14],
    [_content.leadingAnchor constraintEqualToAnchor:g.leadingAnchor],
    [_content.trailingAnchor constraintEqualToAnchor:g.trailingAnchor],
    [_content.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],  // (it scrolls under the home indicator)
  ]];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (self.laidOut) self.laidOut();
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  if (self.closed && self.isBeingDismissed) self.closed();
}

// (over the game: landscape, as what it is shown over)
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  UIViewController* under = self.presentingViewController;
  return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}

@end

#pragma mark - New Profile

@implementation PSNameSheet {
  NSUInteger _max;
  NSString* (^_create)(NSString*);
  UIScrollView* _scroll;
  UITextField* _field;
  UILabel* _problem;
  UIButton* _go;
  UIStackView* _line;     // the field, and in landscape "Continue" next to it
  UIStackView* _bottom;   // "Continue" otherwise
  NSLayoutConstraint* _bottomHeight;
}

- (instancetype)initWithMaxLength:(NSUInteger)max create:(NSString* (^)(NSString*))create {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = @"New Profile";
    _max = max;
    _create = [create copy];
    PSGlassSheet(self, NO);
  }
  return self;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  PSGlassBackdrop(self);
  __weak PSNameSheet* weakSelf = self;

  UILabel* help = PSHelp([NSString stringWithFormat:@"Each profile has its own saves, alias and career(s).\n"
                                                    @"Max length: %lu\nAccepts only A-Z and 0-9.", (unsigned long)_max]);
  help.font = [UIFont systemFontOfSize:15];
  help.textColor = PS_CAPTION;

  _field = [UITextField new];
  _field.accessibilityLabel = @"Name";
  _field.attributedPlaceholder =
      [[NSAttributedString alloc] initWithString:@"Name"
                                      attributes:@{NSForegroundColorAttributeName : [UIColor colorWithWhite:1 alpha:0.45]}];
  _field.font = [UIFont systemFontOfSize:16];
  _field.textColor = UIColor.whiteColor;
  _field.tintColor = PS_ACCENT;
  _field.leftView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 18, 44)];
  _field.leftViewMode = UITextFieldViewModeAlways;
  _field.clearButtonMode = UITextFieldViewModeWhileEditing;
  _field.autocorrectionType = UITextAutocorrectionTypeNo;
  _field.spellCheckingType = UITextSpellCheckingTypeNo;
  _field.autocapitalizationType = UITextAutocapitalizationTypeWords;
  _field.keyboardType = UIKeyboardTypeASCIICapable;
  _field.keyboardAppearance = UIKeyboardAppearanceDark;
  _field.returnKeyType = UIReturnKeyContinue;
  _field.enablesReturnKeyAutomatically = YES;
  [_field.heightAnchor constraintEqualToConstant:44].active = YES;
  [_field addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf typed]; }] forControlEvents:UIControlEventEditingChanged];
  [_field addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf go]; }]
      forControlEvents:UIControlEventPrimaryActionTriggered];

  // The field's box: glass that answers to touches, as the system's search fields have.
  UIView* box = _field;
  if (@available(iOS 26.0, *)) {
    UIVisualEffectView* v = PSGlassBox(22);
    UIGlassEffect* glass = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
    glass.interactive = YES;
    v.effect = glass;
    _field.translatesAutoresizingMaskIntoConstraints = NO;
    [v.contentView addSubview:_field];
    [NSLayoutConstraint activateConstraints:@[
      [_field.topAnchor constraintEqualToAnchor:v.topAnchor],
      [_field.bottomAnchor constraintEqualToAnchor:v.bottomAnchor],
      [_field.leadingAnchor constraintEqualToAnchor:v.leadingAnchor],
      [_field.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-6],  // (the clear button, off the round end)
    ]];
    box = v;
  } else {
    _field.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
    _field.layer.cornerRadius = 22;
    _field.layer.cornerCurve = kCACornerCurveContinuous;
  }

  _problem = PSHelp(@"");
  _problem.textColor = UIColor.systemRedColor;
  _problem.hidden = YES;

  _line = [[UIStackView alloc] initWithArrangedSubviews:@[ box ]];
  _line.spacing = 10;
  UIStackView* form = [[UIStackView alloc] initWithArrangedSubviews:@[ help, _line, _problem ]];
  form.axis = UILayoutConstraintAxisVertical;
  form.spacing = 8;
  [form setCustomSpacing:24 afterView:help];
  _scroll = [UIScrollView new];
  [_scroll addSubview:form];

  _go = PSSheetTextButton(@"Continue", nil, YES, ^{ [weakSelf go]; });
  [_go setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  [_go setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
  _bottom = [[UIStackView alloc] initWithArrangedSubviews:@[ [UIView new] ]];
  _bottomHeight = [_bottom.heightAnchor constraintEqualToConstant:44];
  UIStackView* buttons = _bottom;
  UIView* close = PSSheetHeader(self, @[]);

  for (UIView* v in @[ _scroll, buttons, form ]) v.translatesAutoresizingMaskIntoConstraints = NO;
  for (UIView* v in @[ _scroll, buttons ]) [self.view addSubview:v];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  // The buttons sit at the bottom, or right above the keyboard while it is up.
  NSLayoutConstraint* low = [buttons.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-12];
  low.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [_scroll.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:8],
    // (12 pt wider than the form on each side, so it doesn't cut off the glass's edge)
    [_scroll.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:12],
    [_scroll.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-12],
    [_scroll.bottomAnchor constraintEqualToAnchor:buttons.topAnchor constant:-8],
    [form.topAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.topAnchor constant:6],
    [form.bottomAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.bottomAnchor constant:-8],
    [form.leadingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.leadingAnchor constant:12],
    [form.trailingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.trailingAnchor constant:-12],
    [form.widthAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.widthAnchor constant:-24],
    [buttons.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:20],
    [buttons.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-20],
    [buttons.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20],  // (its round corners)
    [buttons.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.keyboardLayoutGuide.topAnchor constant:-8],
    low, _bottomHeight,
  ]];
  [self arrange];
  [self registerForTraitChanges:@[ UITraitVerticalSizeClass.class ] withAction:@selector(arrange)];
  [self typed];
}

// In landscape the keyboard leaves room for little more than the field, so "Continue" is next to it.
- (void)arrange {
  const BOOL sideways = self.traitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
  [sideways ? _line : _bottom addArrangedSubview:_go];
  _bottomHeight.constant = sideways ? 0 : 44;
}

- (void)viewIsAppearing:(BOOL)animated {
  [super viewIsAppearing:animated];
  [self arrange];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (_field.isFirstResponder)
    [_scroll scrollRectToVisible:[_field convertRect:_field.bounds toView:_scroll] animated:NO];
}

// Only letters A-Z and digits stay, and no more than fit.
- (void)typed {
  if (!_field.markedTextRange) {
    NSMutableString* kept = [NSMutableString string];
    for (NSUInteger i = 0; i < _field.text.length && kept.length < _max; i++) {
      const unichar c = [_field.text characterAtIndex:i];
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) [kept appendFormat:@"%C", c];
    }
    if (![kept isEqualToString:_field.text]) _field.text = kept;
  }
  _problem.hidden = YES;
  _go.enabled = _field.text.length > 0;
}

- (void)go {
  if (!_field.text.length || self.isBeingDismissed) return;
  NSString* problem = _create(_field.text);
  if (!problem) {
    [self dismissViewControllerAnimated:YES completion:nil];
    return;
  }
  _problem.text = problem;
  _problem.hidden = NO;
  UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, problem);
}

@end
