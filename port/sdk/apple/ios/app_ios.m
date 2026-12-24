// port/sdk/apple/ios: the app. A setup screen gathers what the player must supply (their own disc), then
// the game runs on a thread of its own behind the CAMetalLayer view until the app is closed.
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "controls_ios.h"
#include "platform_ios.h"

#include <unistd.h>

static NSString *const k_pack = @"odst_shaders_performance.pack"; // DiscImport.java's name for it

static NSString *say(NSString *english, NSString *spanish)
{
    return [NSLocale.preferredLanguages.firstObject hasPrefix:@"es"] ? spanish : english;
}

static NSString *documents(void)
{
    return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}

// build.py puts it in the app.
static NSString *pack_path(void) { return [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:k_pack]; }

// ---- the game ----

@interface GameViewController : UIViewController
@end

@implementation GameViewController {
    // Not a view's own layer: MoltenVK sets it up from the game's threads, which UIKit forbids for those.
    CAMetalLayer *_metal;
    ControlsView *_controls;
    BOOL _started;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    _metal = [CAMetalLayer layer];
    _metal.opaque = YES;
    [self.view.layer addSublayer:_metal];
    _controls = [[ControlsView alloc] initWithFrame:self.view.bounds];
    _controls.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:_controls];
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserver:self selector:@selector(pause) name:UIApplicationWillResignActiveNotification object:nil];
    [center addObserver:self selector:@selector(resume) name:UIApplicationDidBecomeActiveNotification object:nil];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    const CGSize points = self.view.bounds.size;
    UIScreen *screen = self.view.window.screen;
    if (!screen || points.width <= points.height) // the rotation to landscape is still under way
        return;
    [CATransaction begin];
    CATransaction.disableActions = YES; // no animation
    _metal.frame = self.view.bounds;
    _metal.contentsScale = screen.nativeScale;
    const unsigned width = (unsigned)lround(points.width * screen.nativeScale);
    const unsigned height = (unsigned)lround(points.height * screen.nativeScale);
    if (!_started)
        _metal.drawableSize = CGSizeMake(width, height); // the swapchain's from then on
    [CATransaction commit];
    port_ios_window_set((__bridge void *)_metal, width, height, (unsigned)screen.maximumFramesPerSecond);
    if (_started)
        return;
    _started = YES;
    [_controls start];
    if (UIApplication.sharedApplication.applicationState == UIApplicationStateActive)
        [self resume];
    if (!port_ios_start_game(pack_path().fileSystemRepresentation))
        NSLog(@"cannot start the game thread");
}

- (void)pause
{
    [_controls releaseAll];
    port_ios_window_set_active(0);
}
- (void)resume { port_ios_window_set_active(1); }

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }

@end

// ---- setup ----

@interface SetupController : UIViewController <UIDocumentPickerDelegate>
@end

@implementation SetupController {
    UILabel *_status;
    UIProgressView *_progress;
    UIButton *_disc, *_copy, *_play;
    BOOL _busy;
}

- (UIButton *)button:(NSString *)title action:(SEL)action
{
    UIButtonConfiguration *look = [UIButtonConfiguration filledButtonConfiguration];
    look.title = title;
    look.buttonSize = UIButtonConfigurationSizeLarge;
    UIButton *button = [UIButton buttonWithConfiguration:look primaryAction:nil];
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.04 green:0.06 blue:0.11 alpha:1];
    self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    _status = [UILabel new];
    _status.numberOfLines = 0;
    _status.textAlignment = NSTextAlignmentCenter;
    _progress = [UIProgressView new];
    _disc = [self button:say(@"Import Campaign Disc 1 (ISO)", @"Importar el Disco 1 de campaña (ISO)") action:@selector(chooseDisc)];
    _copy = [self button:say(@"Import Xbox 360 copy (folder)", @"Importar copia de Xbox 360 (carpeta)") action:@selector(chooseCopy)];
    _play = [self button:say(@"Play", @"Jugar") action:@selector(play)];
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[_status, _progress, _disc, _copy, _play]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 12;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[
        [stack.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
        [stack.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
        [stack.widthAnchor constraintEqualToConstant:420],
    ]];
    port_ios_import_recover(documents().fileSystemRepresentation);
    [self refresh:nil];
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }

- (void)refresh:(NSString *)message
{
    const BOOL game = port_ios_import_complete(documents().fileSystemRepresentation);
    _disc.hidden = _copy.hidden = game;
    _progress.hidden = !_busy;
    _play.enabled = game && !_busy;
    _disc.enabled = _copy.enabled = !_busy;
    if (!message)
        message = !game ? say(@"Choose your own copy of Halo 3: ODST (Campaign Disc 1): an ISO, or the folder with the disc as an "
                              @"Xbox 360 installed it to a USB drive. About 7 GB will be copied.",
                              @"Elige tu propia copia de Halo 3: ODST (Disco 1, campaña): una ISO, o la carpeta con el disco "
                              @"instalado por una Xbox 360 en un USB. Se copiarán unos 7 GB.")
                : say(@"Ready.", @"Todo listo.");
    _status.text = message;
}

- (void)begin:(NSString *)message
{
    _busy = YES;
    _progress.progress = 0;
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    [self refresh:message];
}

- (void)finish:(NSString *)message
{
    dispatch_async(dispatch_get_main_queue(), ^{
        self->_busy = NO;
        UIApplication.sharedApplication.idleTimerDisabled = NO;
        [self refresh:message];
    });
}

- (void)chooseDisc { [self pick:UTTypeItem]; }
- (void)chooseCopy { [self pick:UTTypeFolder]; }

- (void)pick:(UTType *)type
{
    UIDocumentPickerViewController *picker =
        [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[type] asCopy:NO];
    picker.delegate = self;
    [self presentViewController:picker animated:YES completion:nil];
}

static int import_progress(void *context, const char *file, unsigned long long done, unsigned long long total)
{
    static CFTimeInterval last; // one import at a time
    const CFTimeInterval now = CACurrentMediaTime();
    if (now - last < 0.1 && done != total)
        return 1;
    last = now;
    SetupController *controller = (__bridge SetupController *)context;
    NSString *name = @(file);
    dispatch_async(dispatch_get_main_queue(), ^{
        controller->_progress.progress = total ? (float)((double)done / (double)total) : 0;
        controller->_status.text = [NSString stringWithFormat:@"%@ (%llu / %llu MB)", name, done / 1000000, total / 1000000];
    });
    return 1;
}

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
    (void)picker;
    NSURL *url = urls.firstObject;
    if (!url || _busy)
        return;
    [self begin:say(@"Reading the file…", @"Leyendo el archivo…")];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const BOOL scoped = [url startAccessingSecurityScopedResource];
        NSString *problem = [self installDisc:url];
        if (scoped)
            [url stopAccessingSecurityScopedResource];
        [self finish:problem];
    });
}

- (NSString *)installDisc:(NSURL *)url
{
    __block NSString *problem = nil;
    NSError *error = nil;
    // The coordinator fetches the file first when it is kept in iCloud Drive or by another app.
    [[NSFileCoordinator new] coordinateReadingItemAtURL:url options:0 error:&error byAccessor:^(NSURL *readable) {
        char text[512] = "";
        if (!port_ios_import_disc(readable.fileSystemRepresentation, documents().fileSystemRepresentation, import_progress,
                                  (__bridge void *)self, text, sizeof(text)))
            problem = @(text);
    }];
    return problem ?: error.localizedDescription;
}

- (void)play
{
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    self.view.window.rootViewController = [GameViewController new];
}

@end

// ---- the app ----

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation AppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options
{
    (void)application; (void)options;
    port_ios_set_directories(documents().fileSystemRepresentation, NSBundle.mainBundle.resourcePath.fileSystemRepresentation);
    port_ios_open_log();
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController = [SetupController new];
#if TARGET_OS_SIMULATOR
    if ([NSProcessInfo.processInfo.arguments containsObject:@"--play"]) // run-simulator.sh
        self.window.rootViewController = [GameViewController new];
#endif
    [self.window makeKeyAndVisible];
    return YES;
}

@end

int main(int argc, char **argv)
{
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(AppDelegate.class));
    }
}
