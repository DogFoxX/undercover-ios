#import "CheckList.h"

#import "Shared.h"
#import "Sheet.h"

@implementation PSCheckList {
  NSArray<NSString*>* _names;
  NSMutableIndexSet* _checked;
  BOOL _single;
  NSString* _action;
  void (^_done)(NSIndexSet*);
  NSMutableArray<UIButton*>* _rows;
  UIButton* _go;
}

- (instancetype)initWithTitle:(NSString*)title
                        names:(NSArray<NSString*>*)names
                      checked:(NSIndexSet*)checked
                       single:(BOOL)single
                       action:(NSString*)action
                         done:(void (^)(NSIndexSet*))done {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = title;
    _names = [names copy];
    _checked = [checked mutableCopy];
    _single = single;
    _action = [action copy];
    _done = [done copy];
    _rows = [NSMutableArray array];
    PSGlassSheet(self, NO);
  }
  return self;
}

// A line of the list: an icon's width on the left, then the text.
- (UIButton*)row:(NSString*)title icon:(NSString*)icon color:(UIColor*)color {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeSystem];
  [b setTitle:title forState:UIControlStateNormal];
  [b setTitleColor:color forState:UIControlStateNormal];
  b.titleLabel.font = [UIFont systemFontOfSize:16];
  b.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
  [self icon:icon color:color on:b];
  b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  b.titleEdgeInsets = UIEdgeInsetsMake(0, 12, 0, -12);
  b.contentEdgeInsets = UIEdgeInsetsMake(0, 16, 0, 28);
  [b.heightAnchor constraintEqualToConstant:48].active = YES;
  return b;
}

- (void)icon:(NSString*)name color:(UIColor*)color on:(UIButton*)b {
  UIImage* i = [UIImage systemImageNamed:name
                       withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:15 weight:UIImageSymbolWeightSemibold]];
  // (a clear one keeps the names in line)
  [b setImage:[i imageWithTintColor:color renderingMode:UIImageRenderingModeAlwaysOriginal]
     forState:UIControlStateNormal];
}

- (void)viewDidLoad {
  [super viewDidLoad];
  PSGlassBackdrop(self);
  UIView* close = PSSheetHeader(self, @[]);

  UIStackView* list = [UIStackView new];
  list.axis = UILayoutConstraintAxisVertical;
  __weak PSCheckList* weakSelf = self;
  for (NSUInteger i = 0; i < _names.count; i++) {
    UIButton* b = [self row:_names[i] icon:@"checkmark" color:UIColor.whiteColor];
    [b addAction:[UIAction actionWithHandler:^(UIAction*) { [weakSelf tapped:i]; }] forControlEvents:UIControlEventTouchUpInside];
    b.padFirst = _single && [_checked containsIndex:i];
    [_rows addObject:b];
    [list addArrangedSubview:b];
  }
  UIScrollView* scroll = [UIScrollView new];
  [scroll addSubview:list];

  for (UIView* v in @[ scroll, list ]) v.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:scroll];
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [scroll.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:12],
    [scroll.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:24],
    [scroll.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-24],
    [list.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
    [list.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
    [list.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
    [list.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
    [list.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
  ]];
  if (_single) {  // A tap on a row is enough to choose the only one.
    [scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor].active = YES;
  } else {  // Several are chosen first, then confirmed.
    _go = PSSheetTextButton(_action, nil, YES, ^{ [weakSelf finish]; });
    _go.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:_go];
    NSLayoutConstraint* low = [_go.bottomAnchor constraintEqualToAnchor:g.bottomAnchor constant:-12];
    low.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
      [scroll.bottomAnchor constraintEqualToAnchor:_go.topAnchor constant:-8],
      [_go.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-20],
      [_go.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20],  // (its round corners)
      low,
    ]];
  }
  [self showChecks];
}

- (void)tapped:(NSUInteger)i {
  if (self.isBeingDismissed) return;  // (tapped twice)
  if (_single) [_checked removeAllIndexes];
  if (!_single && [_checked containsIndex:i]) [_checked removeIndex:i];
  else [_checked addIndex:i];
  [self showChecks];
  if (_single) [self finish];
}

// Closes the list, then hands over what is checked.
- (void)finish {
  if (self.isBeingDismissed) return;
  NSIndexSet* chosen = [_checked copy];
  void (^done)(NSIndexSet*) = _done;
  [self dismissViewControllerAnimated:YES completion:^{ done(chosen); }];
}

- (void)showChecks {
  for (NSUInteger i = 0; i < _rows.count; i++) {
    const BOOL on = [_checked containsIndex:i];
    [self icon:@"checkmark" color:on ? UIColor.whiteColor : UIColor.clearColor on:_rows[i]];
    _rows[i].accessibilityTraits = on ? (UIAccessibilityTraitButton | UIAccessibilityTraitSelected) : UIAccessibilityTraitButton;
  }
  _go.enabled = _checked.count > 0;
}

@end
