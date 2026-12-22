#import "Fold.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#import "PadNav.h"

// Around a row that comes or goes: it can be lower than the row, which is cut off then, but only under
// it and while it moves. A switch is drawn wider than the size it gives, so it needs room at the sides.
@interface PSFold : UIView
- (instancetype)initWithRow:(UIView*)row;
@property(nonatomic, readonly) UIView* row;
@property(nonatomic) BOOL leaving;
- (void)settled;  // open, and not moving any more
@end

@implementation PSFold {
  UIView* _clip;
}
- (instancetype)initWithRow:(UIView*)row {
  if ((self = [super initWithFrame:CGRectZero])) {
    _row = row;
    _clip = [UIView new];
    _clip.clipsToBounds = YES;
    const CGFloat side = 16;
    for (UIView* v in @[ _clip, row ]) v.translatesAutoresizingMaskIntoConstraints = NO;
    [_clip addSubview:row];
    [self addSubview:_clip];
    NSLayoutConstraint* bottom = [row.bottomAnchor constraintEqualToAnchor:_clip.bottomAnchor];
    bottom.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
      [_clip.topAnchor constraintEqualToAnchor:self.topAnchor],
      [_clip.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
      [_clip.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:-side],
      [_clip.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:side],
      [row.topAnchor constraintEqualToAnchor:_clip.topAnchor],
      [row.leadingAnchor constraintEqualToAnchor:_clip.leadingAnchor constant:side],
      [row.trailingAnchor constraintEqualToAnchor:_clip.trailingAnchor constant:-side],
      bottom,
    ]];
  }
  return self;
}
- (void)settled { _clip.clipsToBounds = NO; }
@end

namespace {
// What to do once the page is laid out as it was, and then in the animation.
struct Changes {
  std::vector<PSFold*> come, go;
  std::vector<std::pair<UIView*, CGFloat>> fade;        // rows that are greyed out, or no longer
  std::vector<std::pair<UIButton*, CGFloat>> chevrons;  // and how far each is turned at first
};

UIView* RowOf(UIView* v) { return [v isKindOfClass:PSFold.class] ? ((PSFold*)v).row : v; }

NSString* FirstText(UIView* v) {
  if ([v isKindOfClass:UILabel.class]) return ((UILabel*)v).text;
  if ([v isKindOfClass:UIButton.class])
    if (NSString* t = ((UIButton*)v).currentTitle ?: ((UIButton*)v).currentAttributedTitle.string) return t;
  NSArray<UIView*>* in = [v isKindOfClass:UIStackView.class] ? ((UIStackView*)v).arrangedSubviews : v.subviews;
  for (UIView* u in in)
    if (NSString* t = FirstText(u)) return t;
  return nil;
}

NSArray<UIView*>* Rows(UIStackView* s) {
  NSMutableArray* rows = [NSMutableArray array];
  for (UIView* v in s.arrangedSubviews)
    if (!v.hidden && !([v isKindOfClass:PSFold.class] && ((PSFold*)v).leaving)) [rows addObject:RowOf(v)];
  return rows;
}

// The stack in a card, or the stack it is.
UIStackView* StackIn(UIView* v) {
  if ([v isKindOfClass:UIStackView.class]) return (UIStackView*)v;
  if ([v isKindOfClass:UIControl.class] || v.subviews.count != 1) return nil;
  return [v.subviews[0] isKindOfClass:UIStackView.class] ? (UIStackView*)v.subviews[0] : nil;
}

void Compare(UIStackView* was, UIStackView* now, Changes& c);

void Same(UIView* a, UIView* b, Changes& c) {
  if (a.alpha != b.alpha) {
    c.fade.push_back({b, b.alpha});
    b.alpha = a.alpha;
  }
  if ([a isKindOfClass:PSMenuButton.class] && [b isKindOfClass:PSMenuButton.class])
    return Compare(((PSMenuButton*)a).rows, ((PSMenuButton*)b).rows, c);  // (its help text may come or go)
  if ([a isKindOfClass:UIButton.class] && [b isKindOfClass:UIButton.class]) {
    const BOOL wasOpen = [a.accessibilityValue isEqualToString:@"Expanded"], open = [b.accessibilityValue isEqualToString:@"Expanded"];
    if (wasOpen != open) c.chevrons.push_back({(UIButton*)b, open ? -M_PI_2 : M_PI_2});
    return;
  }
  UIStackView *x = StackIn(a), *y = StackIn(b);
  if (x && y) Compare(x, y, c);
}

void Compare(UIStackView* was, UIStackView* now, Changes& c) {
  NSArray<UIView*>*a = Rows(was), *b = Rows(now);
  const size_t n = a.count, m = b.count;
  NSMutableArray<NSString*>*ka = [NSMutableArray array], *kb = [NSMutableArray array];
  for (UIView* v in a) [ka addObject:FirstText(v) ?: @""];
  for (UIView* v in b) [kb addObject:FirstText(v) ?: @""];
  // The longest run of rows both have, in order.
  std::vector<std::vector<int>> run(n + 1, std::vector<int>(m + 1));
  for (size_t i = n; i-- > 0;)
    for (size_t j = m; j-- > 0;)
      run[i][j] = [ka[i] isEqualToString:kb[j]] ? run[i + 1][j + 1] + 1 : std::max(run[i + 1][j], run[i][j + 1]);

  const bool rows = now.axis == UILayoutConstraintAxisVertical;
  UIView* last = nil;  // what is above the next one in `now`
  auto place = [&] { return last ? [now.arrangedSubviews indexOfObject:last] + 1 : 0; };
  // Rows only one has, `a` from i to ie and `b` from j to je. As many as both have are the same row with another text.
  auto differ = [&](size_t i, size_t ie, size_t j, size_t je) {
    for (; i < ie && j < je; i++, j++) {
      Same(a[i], b[j], c);
      last = b[j];
    }
    if (!rows) return;
    for (; i < ie; i++) {
      PSFold* f = [[PSFold alloc] initWithRow:a[i]];
      f.leaving = YES;
      f.userInteractionEnabled = NO;
      [now insertArrangedSubview:f atIndex:place()];
      c.go.push_back(f);
      last = f;
    }
    for (; j < je; j++) {
      UIView* row = b[j];
      const NSUInteger at = [now.arrangedSubviews indexOfObject:row];
      const CGFloat spacing = [now customSpacingAfterView:row];
      [now removeArrangedSubview:row];
      [row removeFromSuperview];
      PSFold* f = [[PSFold alloc] initWithRow:row];
      [now insertArrangedSubview:f atIndex:at];
      if (spacing != UIStackViewSpacingUseDefault) [now setCustomSpacing:spacing afterView:f];
      c.come.push_back(f);
      last = f;
    }
  };
  size_t i = 0, j = 0, i0 = 0, j0 = 0;
  while (i < n && j < m) {
    if ([ka[i] isEqualToString:kb[j]]) {
      differ(i0, i, j0, j);
      Same(a[i], b[j], c);
      last = b[j];
      i0 = ++i;
      j0 = ++j;
    } else if (run[i + 1][j] >= run[i][j + 1]) {
      i++;
    } else {
      j++;
    }
  }
  differ(i0, n, j0, m);
}

UISwitch* FindSwitch(UIView* v, NSString* label) {
  if ([v isKindOfClass:UISwitch.class]) return [v.accessibilityLabel isEqualToString:label] ? (UISwitch*)v : nil;
  for (UIView* u in v.subviews)
    if (UISwitch* s = FindSwitch(u, label)) return s;
  return nil;
}
}  // namespace

void PSFoldChanges(UIStackView* was, UIStackView* now, UIView* page, NSString* flipped) {
  if (!was || !page.window || UIAccessibilityIsReduceMotionEnabled()) return;
  auto c = std::make_shared<Changes>();
  Compare(was, now, *c);
  UISwitch* used = flipped ? FindSwitch(now, flipped) : nil;
  const BOOL on = used.on;

  // First as it was.
  [UIView performWithoutAnimation:^{
    used.on = !on;
    for (PSFold* f : c->come) {
      f.hidden = YES;
      f.alpha = 0;
    }
    [page layoutIfNeeded];
    for (auto& [button, angle] : c->chevrons) button.imageView.transform = CGAffineTransformMakeRotation(angle);
  }];
  [used setOn:on animated:YES];

  [UIView animateWithDuration:0.35
      delay:0
      usingSpringWithDamping:1
      initialSpringVelocity:0
      options:UIViewAnimationOptionAllowUserInteraction
      animations:^{
        for (PSFold* f : c->come) {
          f.hidden = NO;
          f.alpha = 1;
        }
        for (PSFold* f : c->go) {
          f.hidden = YES;
          f.alpha = 0;
        }
        for (auto& [view, alpha] : c->fade) view.alpha = alpha;
        for (auto& chevron : c->chevrons) chevron.first.imageView.transform = CGAffineTransformIdentity;
        [page layoutIfNeeded];
      }
      completion:^(BOOL) {
        for (PSFold* f : c->go) [f removeFromSuperview];
        for (PSFold* f : c->come) [f settled];
      }];
}
