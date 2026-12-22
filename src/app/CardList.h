#pragma once
#import <UIKit/UIKit.h>

// Cards under each other; swiping one to the left shows a red bin, and swiping on is the
// same as tapping it (docs/DESIGN.md, Profile Manager). With a controller, the card highlighted
// is always scrolled to the top.
@interface PSCardList : UIScrollView
- (instancetype)initWithDeleted:(void (^)(NSInteger index))deleted;  // it asks first: the card stays where it is
@property(nonatomic, copy) NSArray<UIView*>* cards;
@end
