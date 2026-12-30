#import "MenuTouch.h"
#import <Photos/Photos.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "../core/log.h"
#include "../gpu/gpu.h"
#include "../runtime/touch_menu.h"
#include "../runtime/touch_ui.h"
#import "Shared.h"

// Photo Mode's buttons: as the round ones of the driving controls (TouchDrive.mm), in pixels of a screen 603 high.
static const CGFloat kRound = 71, kApart = 88, kFromEdge = 60;

// The game's picture as a PNG.
static NSData* PngOf(uint32_t width, uint32_t height, const std::vector<uint8_t>& pixels) {
  if (!width || !height || pixels.size() < size_t(width) * height * 4) return nil;
  NSData* data = [NSData dataWithBytes:pixels.data() length:size_t(width) * height * 4];
  CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
  CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGImageRef image = CGImageCreate(width, height, 8, 32, size_t(width) * 4, space, CGBitmapInfo(kCGImageAlphaNoneSkipFirst) | kCGBitmapByteOrder32Little,
                                   provider, nullptr, false, kCGRenderingIntentDefault);
  NSData* png = image ? UIImagePNGRepresentation([UIImage imageWithCGImage:image]) : nil;
  CGImageRelease(image);
  CGColorSpaceRelease(space);
  CGDataProviderRelease(provider);
  return png;
}

// Adds it to Photos; iOS asks for the permission the first time. `done` on the main thread, with what to tell the player.
static void SaveToPhotos(NSData* png, void (^done)(NSString*)) {
  void (^tell)(NSString*) = ^(NSString* text) { dispatch_async(dispatch_get_main_queue(), ^{ done(text); }); };
  if (!png) {
    PS_LOG("app", "photo: error: no picture");
    return tell(@"The photo couldn't be taken");
  }
  [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelAddOnly handler:^(PHAuthorizationStatus status) {
    if (status != PHAuthorizationStatusAuthorized && status != PHAuthorizationStatusLimited) {
      PS_LOG("app", "photo: not allowed to add to Photos (%ld)", long(status));
      return tell(@"Not saved: allow adding to Photos in the Settings app");
    }
    [PHPhotoLibrary.sharedPhotoLibrary performChanges:^{
      [[PHAssetCreationRequest creationRequestForAsset] addResourceWithType:PHAssetResourceTypePhoto data:png options:nil];
    } completionHandler:^(BOOL saved, NSError* error) {
      if (saved) PS_LOG("app", "photo: saved to Photos (%lu KiB)", (unsigned long)png.length / 1024);
      else PS_LOG("app", "photo: error: %s", error.localizedDescription.UTF8String ?: "?");
      tell(saved ? @"Saved to Photos" : @"The photo couldn't be saved");
    }];
  }];
}

@interface PSPhotoButton : UIButton
@end
@implementation PSPhotoButton
- (void)setHighlighted:(BOOL)highlighted {
  [super setHighlighted:highlighted];
  self.backgroundColor = highlighted ? PS_RGB(0x3A3C3E) : PS_RGB(0x1E1E1E);
}
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent*)event {  // (a bit outside what is drawn too)
  const CGSize size = self.bounds.size;
  return std::hypot(p.x - size.width / 2, p.y - size.height / 2) < size.width * 0.62;
}
@end

@implementation PSMenuTouch {
  PSPhotoButton *camButton, *exitButton;
  NSMapTable<UITouch*, NSNumber*>* _fingers;  // each one's number for the game
  uint32_t _next;
  BOOL _wanted;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = YES;
    self.backgroundColor = UIColor.clearColor;
    _fingers = [NSMapTable strongToStrongObjectsMapTable];
    camButton = [self photoButton:@"Take a photo" action:@selector(snapshot)];
    exitButton = [self photoButton:@"Leave Photo Mode" action:@selector(leavePhoto)];
  }
  return self;
}

- (PSPhotoButton*)photoButton:(NSString*)label action:(SEL)action {
  PSPhotoButton* b = [PSPhotoButton buttonWithType:UIButtonTypeCustom];
  b.highlighted = NO;
  b.layer.borderColor = PS_RGB(0xB6B9B8).CGColor;
  b.adjustsImageWhenHighlighted = NO;
  b.adjustsImageWhenDisabled = NO;
  b.accessibilityLabel = label;
  b.hidden = YES;
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  [self addSubview:b];
  return b;
}
// The game's own Snapshot only sends the picture to EA's server, which is closed.
- (void)snapshot {
  camButton.enabled = NO;  // (one at a time)
  __weak PSMenuTouch* weakSelf = self;
  gpu::TakePicture([weakSelf](uint32_t width, uint32_t height, std::vector<uint8_t> pixels) {
    auto kept = std::make_shared<std::vector<uint8_t>>(std::move(pixels));
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      SaveToPhotos(PngOf(width, height, *kept), ^(NSString* text) {
        PSMenuTouch* me = weakSelf;
        if (!me) return;
        me->camButton.enabled = YES;
        if (me.message) me.message(text);
      });
    });
  });
}
- (void)leavePhoto {
  rt::PhotoExit();
}

// In the bottom right corner, one beside the other.
- (void)layoutSubviews {
  [super layoutSubviews];
  const CGSize size = self.bounds.size;
  if (size.width <= size.height) return;  // (only in landscape, as the game)
  const CGFloat k = size.height / 603, d = kRound * k;
  CGFloat x = size.width - std::max<CGFloat>(kFromEdge * k, self.safeAreaInsets.right + d / 2 + 4);
  for (PSPhotoButton* b in @[ exitButton, camButton ]) {
    if (std::fabs(b.bounds.size.width - d) > 0.5) {
      b.bounds = CGRectMake(0, 0, d, d);
      b.layer.cornerRadius = d / 2;
      b.layer.borderWidth = 3 * k;
      [b setImage:[PSSvgImage(b == camButton ? @"camera" : @"exit", 38 * k) imageWithTintColor:PS_ACCENT renderingMode:UIImageRenderingModeAlwaysOriginal]
          forState:UIControlStateNormal];
    }
    b.center = CGPointMake(x, size.height - kFromEdge * k);
    x -= kApart * k;
  }
}
- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

// Where the game's picture is: all of the screen with Aspect Ratio "fill", else 16:9 in its middle.
- (CGRect)picture {
  const CGSize size = self.bounds.size;
  const double shape = 16.0 / 9 * PSSettings.fillWidthFactor;
  const CGFloat w = std::min<CGFloat>(size.width, size.height * shape), h = w / shape;
  return CGRectMake((size.width - w) / 2, (size.height - h) / 2, w, h);
}

- (void)send:(NSSet<UITouch*>*)touches as:(rt::FingerIs)phase {
  const CGRect picture = self.picture;
  if (picture.size.width <= 0 || picture.size.height <= 0) return;
  for (UITouch* touch in touches) {
    NSNumber* finger = [_fingers objectForKey:touch];
    if (!finger) continue;  // (it came down before the menus were there)
    const CGPoint p = [touch locationInView:self];
    rt::MenuFinger(finger.unsignedIntValue, phase, (p.x - picture.origin.x) / picture.size.width, (p.y - picture.origin.y) / picture.size.height);
    if (phase == rt::FingerIs::Up || phase == rt::FingerIs::Gone) [_fingers removeObjectForKey:touch];
  }
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  rt::NoteTap();  // played by touch from here on
  if (!_wanted) return;
  for (UITouch* touch in touches) [_fingers setObject:@(++_next) forKey:touch];
  [self send:touches as:rt::FingerIs::Down];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Moved];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Up];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Gone];
}

- (void)tick:(BOOL)wanted {
  if (_wanted && !wanted) [self releaseAll];
  _wanted = wanted;
  const BOOL photo = wanted && rt::PhotoModeByTouch();
  if (camButton.hidden == photo) {
    camButton.hidden = exitButton.hidden = !photo;
    if (photo) camButton.alpha = exitButton.alpha = CGFloat(PSSettings.shared.touchOpacity) / 100;
  }
}

- (void)releaseAll {
  [_fingers removeAllObjects];
  rt::MenuFingersGone();
}
@end
