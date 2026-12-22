#import "Alert.h"

#include <vector>

#import "PadNav.h"
#import "Shared.h"
#import "Sheet.h"

struct PSAlertChoice {
  NSString* title;
  UIAlertActionStyle style;
  void (^handler)(void);
  bool primary;
};

@interface PSPadAlert : UIViewController
- (instancetype)initWithTitle:(NSString*)title message:(NSString*)message choices:(const std::vector<PSAlertChoice>&)choices;
@property(nonatomic, copy) NSString* detail;
@property(nonatomic, copy) NSAttributedString* attributedMessage;
@end

@implementation PSPadAlert {
  NSString* _message;
  std::vector<PSAlertChoice> _choices;
  UILabel* _detailLabel;
}

- (void)setDetail:(NSString*)detail {
  _detail = [detail copy];
  _detailLabel.text = detail;
  _detailLabel.hidden = !detail.length;
}

- (instancetype)initWithTitle:(NSString*)title message:(NSString*)message choices:(const std::vector<PSAlertChoice>&)choices {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    self.title = title;
    _message = [message copy];
    _choices = choices;
    self.modalPresentationStyle = UIModalPresentationOverFullScreen;
    self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
  }
  return self;
}

// (over the game: landscape, as what it is shown over)
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  UIViewController* under = self.presentingViewController;
  return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}

- (UIButton*)button:(const PSAlertChoice&)choice {
  UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
  [b setTitle:choice.title forState:UIControlStateNormal];
  UIColor* ink = choice.primary ? PS_BG2 : choice.style == UIAlertActionStyleDestructive ? UIColor.systemRedColor : UIColor.whiteColor;
  [b setTitleColor:ink forState:UIControlStateNormal];
  [b setTitleColor:[ink colorWithAlphaComponent:0.5] forState:UIControlStateHighlighted];
  b.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
  b.backgroundColor = choice.primary ? PS_ACCENT : [UIColor colorWithWhite:1 alpha:0.14];
  b.layer.cornerRadius = 22;
  [b.heightAnchor constraintEqualToConstant:44].active = YES;
  void (^handler)(void) = choice.handler;
  __weak PSPadAlert* weakSelf = self;
  [b addAction:[UIAction actionWithHandler:^(UIAction*) {
       PSPadAlert* me = weakSelf;
       if (!me || me.isBeingDismissed) return;
       [me dismissViewControllerAnimated:YES completion:^{ if (handler) handler(); }];
     }]
      forControlEvents:UIControlEventTouchUpInside];
  return b;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
  self.view.accessibilityViewIsModal = YES;
  UILabel* title = PSHeader(self.title);
  title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
  UILabel* message = PSBody(_message ?: @"");
  message.textColor = [UIColor colorWithWhite:1 alpha:0.8];
  if (_attributedMessage.length) {
    message.attributedText = _attributedMessage;
    message.accessibilityLabel = _message;
  }
  message.hidden = !_message.length && !_attributedMessage.length;
  _detailLabel = PSBody(_detail ?: @"");
  _detailLabel.font = [UIFont monospacedDigitSystemFontOfSize:16 weight:UIFontWeightSemibold];
  _detailLabel.hidden = !_detail.length;

  UIStackView* buttons = [UIStackView new];
  buttons.spacing = 10;
  buttons.distribution = UIStackViewDistributionFillEqually;
  if (_choices.size() > 2) buttons.axis = UILayoutConstraintAxisVertical;
  // Where the outline starts, and what B presses: the one that changes nothing.
  size_t safe = _choices.size() - 1;
  for (size_t i = 0; i < _choices.size(); i++)
    if (_choices[i].style == UIAlertActionStyleCancel) safe = i;
  for (size_t i = 0; i < _choices.size(); i++) {
    UIButton* b = [self button:_choices[i]];
    if (i == safe) {
      b.padFirst = YES;
      b.padKey = PSPadB;
    }
    [buttons addArrangedSubview:b];
  }

  UIStackView* all = [[UIStackView alloc] initWithArrangedSubviews:@[ title, message, _detailLabel, buttons ]];
  all.axis = UILayoutConstraintAxisVertical;
  all.spacing = 8;
  [all setCustomSpacing:12 afterView:message];
  [all setCustomSpacing:20 afterView:_detailLabel];
  if (!_detail.length) [all setCustomSpacing:20 afterView:message.hidden ? title : message];
  UIScrollView* scroll = [UIScrollView new];  // (for a long message in landscape)
  UIVisualEffectView* glass = PSGlassBox(32);
  [scroll addSubview:all];
  for (UIView* v in @[ glass, scroll ]) [self.view addSubview:v];
  for (UIView* v in @[ glass, scroll, all ]) v.translatesAutoresizingMaskIntoConstraints = NO;
  UILayoutGuide* g = self.view.safeAreaLayoutGuide;
  NSLayoutConstraint* natural = [scroll.heightAnchor constraintEqualToAnchor:all.heightAnchor constant:40];
  natural.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [scroll.centerXAnchor constraintEqualToAnchor:g.centerXAnchor],
    [scroll.centerYAnchor constraintEqualToAnchor:g.centerYAnchor],
    [scroll.widthAnchor constraintEqualToConstant:310],
    [scroll.heightAnchor constraintLessThanOrEqualToAnchor:g.heightAnchor constant:-24],
    natural,
    [glass.topAnchor constraintEqualToAnchor:scroll.topAnchor],
    [glass.bottomAnchor constraintEqualToAnchor:scroll.bottomAnchor],
    [glass.leadingAnchor constraintEqualToAnchor:scroll.leadingAnchor],
    [glass.trailingAnchor constraintEqualToAnchor:scroll.trailingAnchor],
    [all.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:22],
    [all.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-18],
    [all.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:18],
    [all.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-18],
    [all.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-36],
  ]];
}

@end

@implementation PSAlert {
  NSString* _title;
  NSString* _message;
  std::vector<PSAlertChoice> _choices;
  __weak UIViewController* _shown;  // the last one made
}

// The system's alert has no line of its own for it: it goes after the message.
static NSString* MessageWith(NSString* message, NSString* detail) {
  if (!detail.length) return message;
  return message.length ? [NSString stringWithFormat:@"%@\n\n%@", message, detail] : detail;
}

- (void)setDetail:(NSString*)detail {
  _detail = [detail copy];
  UIViewController* c = _shown;
  if ([c isKindOfClass:PSPadAlert.class]) ((PSPadAlert*)c).detail = detail;
  else if ([c isKindOfClass:UIAlertController.class]) ((UIAlertController*)c).message = MessageWith(_message, detail);
}

- (instancetype)initWithTitle:(NSString*)title message:(NSString*)message {
  if ((self = [super init])) {
    _title = [title copy];
    _message = [message copy];
  }
  return self;
}

- (void)add:(NSString*)title style:(UIAlertActionStyle)style handler:(void (^)(void))handler {
  _choices.push_back({[title copy], style, [handler copy], false});
}

- (UIViewController*)controller {
  for (PSAlertChoice& c : _choices) c.primary = _preferred && [c.title isEqualToString:_preferred];
  if (PSPadConnected() || _attributedMessage.length) {
    PSPadAlert* p = [[PSPadAlert alloc] initWithTitle:_title message:_message choices:_choices];
    p.detail = _detail;
    p.attributedMessage = _attributedMessage;
    _shown = p;
    return p;
  }
  UIAlertController* a = [UIAlertController alertControllerWithTitle:_title
                                                             message:MessageWith(_message, _detail)
                                                      preferredStyle:UIAlertControllerStyleAlert];
  for (const PSAlertChoice& c : _choices) {
    void (^handler)(void) = c.handler;
    UIAlertAction* action = [UIAlertAction actionWithTitle:c.title style:c.style handler:^(UIAlertAction*) { if (handler) handler(); }];
    [a addAction:action];
    if (c.primary) a.preferredAction = action;
  }
  _shown = a;
  return a;
}

@end
