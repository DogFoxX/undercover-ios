#pragma once
#import <UIKit/UIKit.h>

// The launcher's tabs are built again after a change. This makes rows that come or go with it open and
// close smoothly: `now` is the new content, in place and not laid out yet, `was` the old, taken out.
// `page`: what scrolls it. Rows are told apart by their first text. `flipped`: the switch that was
// used, by its accessibilityLabel (nil: none); the new one finishes its move.
void PSFoldChanges(UIStackView* was, UIStackView* now, UIView* page, NSString* flipped);
