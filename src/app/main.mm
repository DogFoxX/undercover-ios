#import <UIKit/UIKit.h>
#import <sys/utsname.h>

#import "Launcher.h"
#import "Shared.h"

#include "../core/log.h"

@interface PSAppDelegate : UIResponder <UIApplicationDelegate>
@end

@interface PSSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(strong, nonatomic) UIWindow* window;
@end

@implementation PSAppDelegate
- (BOOL)application:(UIApplication*)app didFinishLaunchingWithOptions:(NSDictionary*)opts {
  NSFileManager* fm = NSFileManager.defaultManager;
  [fm createDirectoryAtPath:PSDlcDir() withIntermediateDirectories:YES attributes:nil error:nil];
  [fm createDirectoryAtPath:PSSaveDir() withIntermediateDirectories:YES attributes:nil error:nil];
  PSLogStart(NO);  // carries on: a crashed game's log stays (each game start moves it to log.prev.txt)
  PS_LOG("app", "settings: %s", PSStd([[PSSettings.shared dictionary] description]).c_str());
  return YES;
}

- (UISceneConfiguration*)application:(UIApplication*)app
    configurationForConnectingSceneSession:(UISceneSession*)session
                                   options:(UISceneConnectionOptions*)options {
  UISceneConfiguration* c = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:session.role];
  c.delegateClass = PSSceneDelegate.class;
  return c;
}

- (void)applicationDidReceiveMemoryWarning:(UIApplication*)application {
  PS_LOG("app", "memory warning");
}
@end

@implementation PSSceneDelegate
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
  self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
  self.window.rootViewController = [PSLauncher new];
  self.window.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  [self.window makeKeyAndVisible];
}
@end

int main(int argc, char* argv[]) {
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(PSAppDelegate.class));
  }
}
