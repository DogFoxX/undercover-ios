#pragma once
#import <UIKit/UIKit.h>

// A modal list to choose from, with a checkmark on the left of what is chosen
// (docs/DESIGN.md, Profiles). Closing it, or pulling it down, changes nothing.
@interface PSCheckList : UIViewController
// `single`: a tap on a row chooses it and closes the list; there are no buttons and `action`
// is nil. Otherwise any number, with the action's button, greyed out while there is none.
// `done` runs once the list is gone.
- (instancetype)initWithTitle:(NSString*)title
                        names:(NSArray<NSString*>*)names
                      checked:(NSIndexSet*)checked
                       single:(BOOL)single
                       action:(NSString*)action
                         done:(void (^)(NSIndexSet* checked))done;
@end
