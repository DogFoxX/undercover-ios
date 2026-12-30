#import "LiveContainer.h"

#include <stdlib.h>
#include <unistd.h>

#include "../core/log.h"

// LiveContainer's own (its LCSharedUtils.m and utils.h), only there when it runs the app.
@protocol PSLCSharedUtils
+ (BOOL)launchToGuestAppWithURL:(NSURL*)url;
@end
@interface NSUserDefaults (PSLiveContainer)
+ (bool)isLiveProcess;
@end

static Class<PSLCSharedUtils> Utils() { return (Class<PSLCSharedUtils>)NSClassFromString(@"LCSharedUtils"); }

BOOL PSInLiveContainer() { return getenv("LC_HOME_PATH") && Utils(); }

BOOL PSReturnToLiveContainer() {
  if (!PSInLiveContainer()) return NO;
  if ([NSUserDefaults respondsToSelector:@selector(isLiveProcess)] && [NSUserDefaults isLiveProcess]) {
    PS_LOG("app", "closing, back to LiveContainer (multitasking)");
    ps::LogFlush();
    _exit(0);
  }
  if (![(id)Utils() respondsToSelector:@selector(launchToGuestAppWithURL:)]) {
    PS_LOG("app", "error: this LiveContainer can't be returned to");
    return NO;
  }
  // "ui" is LiveContainer itself. It is opened again, and this process is killed once iOS agreed.
  PS_LOG("app", "closing, back to LiveContainer");
  ps::LogFlush();
  const BOOL taken = [Utils() launchToGuestAppWithURL:[NSURL URLWithString:@"livecontainer://livecontainer-launch?bundle-name=ui"]];
  if (!taken) PS_LOG("app", "error: LiveContainer didn't take it");
  return taken;
}
