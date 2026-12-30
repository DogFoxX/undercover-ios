#import "TouchEdit.h"

#include <algorithm>
#include <cmath>

#import "Alert.h"
#import "PadNav.h"
#import "Shared.h"
#import "Sheet.h"
#import "TouchDrive.h"
#include "touch_layout.h"

// What the bars over and under the picture of the screen take.
static const CGFloat kTop = 50, kBottom = 52;

@implementation PSTouchEditor {
  UIView* _stage;         // the phone's whole screen, smaller: the picture in its middle, the controls on it
  UIImageView* _picture;  // 16:9
  PSTouchDrive* _controls;
  CAShapeLayer* _area;    // where the controls can be
  CAShapeLayer* _held;    // around the one that is dragged
  CAShapeLayer* _chosen;  // around the one the scale is for
  UISlider* _slider;
  UILabel* _size;
  UIButton* _scaleReset;  // back to 1.00
  NSInteger _item;        // dragged now, or NSNotFound
  NSInteger _selected;    // the scale is for this one, or NSNotFound: for all
  CGPoint _grab;          // the finger from its middle
  CGSize _laidOut;
}

- (instancetype)init {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = @"Edit Positions";
    self.modalPresentationStyle = UIModalPresentationFullScreen;
    self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    _item = _selected = NSNotFound;
  }
  return self;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskLandscape;
}
- (BOOL)prefersStatusBarHidden {
  return YES;
}
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures {
  return UIRectEdgeAll;  // (a control dragged to the edge)
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = PS_BG;
  __weak PSTouchEditor* weakSelf = self;

  _stage = [UIView new];
  _stage.backgroundColor = UIColor.blackColor;
  _stage.layer.cornerRadius = 14;
  _stage.layer.cornerCurve = kCACornerCurveContinuous;
  _stage.clipsToBounds = YES;
  _stage.accessibilityLabel = @"Touch controls. Tap one to change its size, hold one and drag it to move it";
  _picture = [UIImageView new];
  _picture.contentMode = UIViewContentModeScaleAspectFit;
  [_stage addSubview:_picture];
  [self.view addSubview:_stage];
  auto outline = [&](CGFloat width, UIColor* color) {
    CAShapeLayer* l = [CAShapeLayer layer];
    l.fillColor = nil;
    l.strokeColor = color.CGColor;
    l.lineWidth = width;
    [self->_stage.layer addSublayer:l];
    return l;
  };
  _area = outline(1.5, PS_ACCENT);
  _area.lineDashPattern = @[ @7, @5 ];
  _held = outline(2, PS_ACCENT);
  _chosen = outline(1, UIColor.whiteColor);
  _held.hidden = _chosen.hidden = YES;
  // (they stay over the controls, which come once the screen's size is known)
  _area.zPosition = 1, _chosen.zPosition = 2, _held.zPosition = 3;

  UILongPressGestureRecognizer* hold = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(dragged:)];
  hold.minimumPressDuration = 0.2;
  [_stage addGestureRecognizer:hold];
  [_stage addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tapped:)]];

  // The bars: glass, with what is on them beside it (what is in glass gets its colours changed).
  UIView* close = PSSheetHeaderButton(PSSheetSymbol(@"xmark"), nil, PSPadB, @"Back",
                                      ^{ [weakSelf dismissViewControllerAnimated:YES completion:nil]; });
  UIView* reset = PSSheetHeaderButton(PSSheetSymbol(@"arrow.counterclockwise"), @"Reset", PSPadX, @"Reset", ^{ [weakSelf askReset]; });

  UILabel* scale = PSBody(@"Scale");
  scale.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
  _size = PSBody(@"");
  _size.font = [UIFont monospacedDigitSystemFontOfSize:15 weight:UIFontWeightSemibold];
  _size.textAlignment = NSTextAlignmentRight;
  [_size.widthAnchor constraintEqualToConstant:48].active = YES;
  _slider = [UISlider new];
  _slider.accessibilityLabel = @"Scale";
  _slider.minimumValue = touch::kLeastPercent;
  _slider.maximumValue = touch::kMostPercent;
  _slider.padStep = touch::kStepPercent;
  _slider.padFirst = YES;
  _slider.minimumTrackTintColor = PS_ACCENT;
  _slider.thumbTintColor = UIColor.whiteColor;
  [_slider addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf scaled]; }] forControlEvents:UIControlEventValueChanged];
  [_slider addAction:[UIAction actionWithHandler:^(UIAction*) { [PSSettings.shared save]; }]
      forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
  [_slider.widthAnchor constraintEqualToConstant:260].active = YES;
  _scaleReset = [UIButton buttonWithType:UIButtonTypeSystem];
  [_scaleReset setImage:PSSymbol(@"arrow.counterclockwise", 15, UIImageSymbolWeightSemibold) forState:UIControlStateNormal];
  _scaleReset.tintColor = UIColor.whiteColor;
  _scaleReset.accessibilityLabel = @"Reset scale to 1.00";
  [_scaleReset addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf resetScale]; }] forControlEvents:UIControlEventTouchUpInside];
  [_scaleReset.widthAnchor constraintEqualToConstant:40].active = YES;
  [_scaleReset.heightAnchor constraintEqualToConstant:40].active = YES;
  UIStackView* scaleRow = [[UIStackView alloc] initWithArrangedSubviews:@[ scale, _slider, _size, _scaleReset ]];
  scaleRow.spacing = 12;
  scaleRow.alignment = UIStackViewAlignmentCenter;
  [scaleRow setCustomSpacing:4 afterView:_size];

  UIVisualEffectView* scaleGlass = PSGlassBox(20);
  for (UIView* v in @[ scaleGlass, scaleRow, close, reset ]) {
    v.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:v];
  }
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [scaleGlass.leadingAnchor constraintEqualToAnchor:scaleRow.leadingAnchor constant:-18],
    [scaleGlass.trailingAnchor constraintEqualToAnchor:scaleRow.trailingAnchor constant:4],
    [scaleGlass.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
    [scaleGlass.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor constant:-6],
    [scaleGlass.heightAnchor constraintEqualToConstant:40],
    [scaleRow.centerYAnchor constraintEqualToAnchor:scaleGlass.centerYAnchor],
    [close.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:4],
    [close.topAnchor constraintEqualToAnchor:g.topAnchor constant:4],
    [reset.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-4],
    [reset.topAnchor constraintEqualToAnchor:g.topAnchor constant:4],
  ]];
  NSString* path = [NSBundle.mainBundle pathForResource:@"touch-normal" ofType:@"jpg"];
  if (path) _picture.image = [UIImage imageWithContentsOfFile:path];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [self.view.window.rootViewController setNeedsUpdateOfScreenEdgesDeferringSystemGestures];  // (the launcher answers for this screen)
  [self setNeedsUpdateOfSupportedInterfaceOrientations];
  UIWindowSceneGeometryPreferencesIOS* p =
      [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
  [self.view.window.windowScene requestGeometryUpdateWithPreferences:p errorHandler:nil];
}

- (void)viewWillDisappear:(BOOL)animated {
  [super viewWillDisappear:animated];
  [PSSettings.shared save];
}

- (void)viewSafeAreaInsetsDidChange {
  [super viewSafeAreaInsetsDidChange];
  _laidOut = CGSizeZero;  // (the controls' places go by it)
  [self.view setNeedsLayout];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  const CGSize screen = self.view.bounds.size;
  if (screen.width <= screen.height) return;  // (still turning)
  const CGFloat top = self.view.safeAreaInsets.top + kTop, room = screen.height - top - kBottom;
  const CGFloat small = std::min(room / screen.height, (screen.width - 16) / screen.width);
  const CGSize size = CGSizeMake(std::round(screen.width * small), std::round(screen.height * small));
  _stage.frame = CGRectMake((screen.width - size.width) / 2, top + (room - size.height) / 2, size.width, size.height);
  // The game's 16:9 picture, as it is on the whole screen.
  const CGFloat w = std::min(size.width, size.height * 16 / 9), h = w * 9 / 16;
  _picture.frame = CGRectMake((size.width - w) / 2, (size.height - h) / 2, w, h);
  if (!_controls || !CGSizeEqualToSize(_laidOut, screen)) {
    _laidOut = screen;
    [_controls removeFromSuperview];
    _controls = [[PSTouchDrive alloc] initForScreen:screen safeArea:self.view.safeAreaInsets];
    [_stage addSubview:_controls];
  }
  _controls.frame = _stage.bounds;
  [_controls layoutIfNeeded];
  _area.frame = _held.frame = _chosen.frame = _stage.bounds;
  _area.path = [UIBezierPath bezierPathWithRoundedRect:_controls.safeArea cornerRadius:10].CGPath;
  [self showScale];
}

// What the slider is for: the selected control's size, or that of all of them.
- (NSInteger)percent {
  return _selected == NSNotFound ? PSSettings.shared.touchScale : lround([_controls scaleOf:_selected] * 100);
}

- (void)showScale {
  const NSInteger percent = [self percent];
  if (!_slider.tracking) _slider.value = float(percent);
  _size.text = _slider.accessibilityValue = [NSString stringWithFormat:@"%.2f", double(percent) / 100];
  _scaleReset.enabled = percent != 100 || (_selected == NSNotFound && PSSettings.shared.touchScales.count);
  [self showOutline:_chosen of:_selected];
}

- (void)showOutline:(CAShapeLayer*)outline of:(NSInteger)item {
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  outline.hidden = item == NSNotFound || !_controls;
  if (!outline.hidden)
    outline.path = [UIBezierPath bezierPathWithRoundedRect:CGRectInset([_controls frameOf:item], -3, -3)
                                              cornerRadius:[_controls cornerOf:item] + 3].CGPath;
  [CATransaction commit];
}

- (void)scaled {
  const NSInteger step = touch::kStepPercent;
  const NSInteger to = std::clamp<NSInteger>(lround(_slider.value / step) * step, touch::kLeastPercent, touch::kMostPercent);
  _slider.value = float(to);
  if (to != [self percent]) [self scaleTo:to];
}

// All of them together keep how large they are to each other. One alone is as large as the slider says, whatever
// the scale of all is.
- (void)scaleTo:(NSInteger)to {
  PSSettings* st = PSSettings.shared;
  if (_selected == NSNotFound) {
    st.touchScale = to;
  } else {
    NSMutableDictionary* own = [st.touchScales mutableCopy];
    own[@(touch::kItemIds[_selected])] = to == st.touchScale ? nil : @(double(to) / double(st.touchScale));
    st.touchScales = own;
  }
  [self letGo];
  [_controls edited];
  [self showScale];
}

// A tap on a control selects it, another one lets it go again (as one beside them all does).
- (void)tapped:(UITapGestureRecognizer*)tap {
  const NSInteger item = [_controls itemAt:[tap locationInView:_controls]];
  _selected = item == _selected ? NSNotFound : item;
  [self showScale];
}

- (void)askReset {
  if (self.presentedViewController) return;
  PSAlert* a = [[PSAlert alloc] initWithTitle:@"Reset Positions" message:@"Put the controls back where they were?"];
  __weak PSTouchEditor* weakSelf = self;
  [a add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
  [a add:@"Reset" style:UIAlertActionStyleDestructive handler:^{ [weakSelf resetPositions]; }];
  [self presentViewController:a.controller animated:YES completion:nil];
}

// The positions only: the scale has a button of its own.
- (void)resetPositions {
  PSSettings* st = PSSettings.shared;
  st.touchPositions = @{};
  [st save];
  [self letGo];
  [_controls edited];
  [self showScale];
}

// The selected control's size, or every one's.
- (void)resetScale {
  if (_selected == NSNotFound) PSSettings.shared.touchScales = @{};
  [self scaleTo:100];
  [PSSettings.shared save];
}

- (void)letGo {
  _item = NSNotFound;
  _held.hidden = YES;
}

- (void)dragged:(UILongPressGestureRecognizer*)g {
  const CGPoint p = [g locationInView:_controls];
  if (g.state == UIGestureRecognizerStateBegan) {
    _item = [_controls itemAt:p];
    if (_item == NSNotFound) return;
    const CGRect f = [_controls frameOf:_item];
    _grab = CGPointMake(p.x - CGRectGetMidX(f), p.y - CGRectGetMidY(f));
    [[[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleMedium] impactOccurred];
  } else if (_item == NSNotFound) {
    return;
  } else if (g.state == UIGestureRecognizerStateChanged) {
    [_controls move:_item to:CGPointMake(p.x - _grab.x, p.y - _grab.y)];
  } else {
    [_controls keepMoves];
    return [self letGo];
  }
  [self showOutline:_held of:_item];
  if (_item == _selected) [self showOutline:_chosen of:_item];
}

@end
