#pragma once
#import <Foundation/Foundation.h>

// LiveContainer (github.com/LiveContainer/LiveContainer) runs an app inside its own process, so
// what it is made of can be found from here.

BOOL PSInLiveContainer(void);
// Closes the app and opens LiveContainer's own screen, the way LiveContainer itself switches apps.
// In its multitasking the app is a window over LiveContainer, and only that is closed.
// NO: LiveContainer didn't take it, and nothing happens.
BOOL PSReturnToLiveContainer(void);
