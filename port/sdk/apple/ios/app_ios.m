// port/sdk/apple/ios: the app. A setup screen gathers what the player must supply (their own disc, the shader pack), then
// the game runs on a thread of its own behind the CAMetalLayer view until the app is closed.
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <CommonCrypto/CommonDigest.h>

#import "controls_ios.h"
#include "platform_ios.h"

#include <unistd.h>

static NSString *const k_pack = @"odst_shaders_performance.pack"; // DiscImport.java's name for it
static NSString *const k_sums = @"SHA256SUMS.txt";

static NSString *say(NSString *english, NSString *spanish)
{
    return [NSLocale.preferredLanguages.firstObject hasPrefix:@"es"] ? spanish : english;
}

static NSString *documents(void)
{
    return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
}

static NSString *pack_path(void) { return [documents() stringByAppendingPathComponent:k_pack]; }

// ---- the game ----

@interface MetalView : UIView
@end
@implementation MetalView
+ (Class)layerClass { return CAMetalLayer.class; }
@end

@interface GameViewController : UIViewController
@end

@implementation GameViewController {
    MetalView *_metal;
    ControlsView *_controls;
    BOOL _started;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    _metal = [[MetalView alloc] initWithFrame:self.view.bounds];
    _controls = [[ControlsView alloc] initWithFrame:self.view.bounds];
    for (UIView *view in @[_metal, _controls]) {
        view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [self.view addSubview:view];
    }
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserver:self selector:@selector(pause) name:UIApplicationWillResignActiveNotification object:nil];
    [center addObserver:self selector:@selector(resume) name:UIApplicationDidBecomeActiveNotification object:nil];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    const CGSize points = _metal.bounds.size;
    UIScreen *screen = self.view.window.screen;
    if (!screen || points.width <= points.height) // the rotation to landscape is still under way
        return;
    CAMetalLayer *layer = (CAMetalLayer *)_metal.layer;
    layer.contentsScale = screen.nativeScale;
    layer.opaque = YES;
    const unsigned width = (unsigned)lround(points.width * screen.nativeScale);
    const unsigned height = (unsigned)lround(points.height * screen.nativeScale);
    if (!_started)
        layer.drawableSize = CGSizeMake(width, height); // the swapchain's from then on
    port_ios_window_set((__bridge void *)layer, width, height, (unsigned)screen.maximumFramesPerSecond);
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
    UIButton *_disc, *_copy, *_download, *_file, *_play;
    BOOL _busy, _picking_pack;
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
    _download = [self button:say(@"Download shader pack", @"Descargar los shaders") action:@selector(downloadPack)];
    _file = [self button:say(@"Shader pack from Files", @"Shaders desde Archivos") action:@selector(choosePack)];
    _play = [self button:say(@"Play", @"Jugar") action:@selector(play)];
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[_status, _progress, _disc, _copy, _download, _file, _play]];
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
    const BOOL pack = port_ios_shader_pack_valid(pack_path().fileSystemRepresentation);
    _disc.hidden = _copy.hidden = game;
    _download.hidden = _file.hidden = pack;
    _progress.hidden = !_busy;
    _play.enabled = game && pack && !_busy;
    _disc.enabled = _copy.enabled = _download.enabled = _file.enabled = !_busy;
    if (!message)
        message = !game ? say(@"Choose your own copy of Halo 3: ODST (Campaign Disc 1): an ISO, or the folder with the disc as an "
                              @"Xbox 360 installed it to a USB drive. About 7 GB will be copied.",
                              @"Elige tu propia copia de Halo 3: ODST (Disco 1, campaña): una ISO, o la carpeta con el disco "
                              @"instalado por una Xbox 360 en un USB. Se copiarán unos 7 GB.")
                : !pack ? say(@"The Performance shader pack is missing.", @"Falta el paquete de shaders Performance.")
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

- (void)chooseDisc { [self pick:UTTypeItem pack:NO]; }
- (void)chooseCopy { [self pick:UTTypeFolder pack:NO]; }
- (void)choosePack { [self pick:UTTypeItem pack:YES]; }

- (void)pick:(UTType *)type pack:(BOOL)pack
{
    _picking_pack = pack;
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
    const BOOL pack = _picking_pack;
    [self begin:say(@"Reading the file…", @"Leyendo el archivo…")];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const BOOL scoped = [url startAccessingSecurityScopedResource];
        NSString *problem = pack ? [self installPack:url] : [self installDisc:url];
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

// Puts a checked pack in place. from is left where it is.
- (NSString *)installPack:(NSURL *)from
{
    NSFileManager *files = NSFileManager.defaultManager;
    if (!port_ios_shader_pack_valid(from.fileSystemRepresentation))
        return say(@"That is not a Performance shader pack (odst_shaders_performance.pack).",
                   @"Ese archivo no es un paquete de shaders Performance (odst_shaders_performance.pack).");
    NSURL *to = [NSURL fileURLWithPath:pack_path()];
    NSURL *partial = [NSURL fileURLWithPath:[pack_path() stringByAppendingString:@".tmp"]];
    NSError *error = nil;
    [files removeItemAtURL:partial error:nil];
    if (![files copyItemAtURL:from toURL:partial error:&error] ||
        rename(partial.fileSystemRepresentation, to.fileSystemRepresentation) != 0)
        return error.localizedDescription ?: say(@"Cannot save the shader pack.", @"No se puede guardar el paquete de shaders.");
    return nil;
}

// ---- the shader pack's download: the project's release, checked against its SHA-256 list ----

static NSURL *release_file(NSString *name)
{
    NSString *base = [NSBundle.mainBundle objectForInfoDictionaryKey:@"ODSTReleaseURL"];
    return [[NSURL URLWithString:base] URLByAppendingPathComponent:name];
}

static NSString *sha256(NSURL *url)
{
    NSInputStream *stream = [NSInputStream inputStreamWithURL:url];
    [stream open];
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    static uint8_t buffer[1 << 18]; // one download at a time
    NSInteger n;
    while ((n = [stream read:buffer maxLength:sizeof(buffer)]) > 0)
        CC_SHA256_Update(&hash, buffer, (CC_LONG)n);
    [stream close];
    if (n < 0)
        return nil;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &hash);
    NSMutableString *text = [NSMutableString string];
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
        [text appendFormat:@"%02x", digest[i]];
    return text;
}

// "<sha-256>  <name>" lines, as sha256sum writes them.
static NSString *listed_sum(NSString *list, NSString *name)
{
    for (NSString *line in [list componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        if (line.length < 67)
            continue;
        NSString *file = [[line substringFromIndex:64] stringByTrimmingCharactersInSet:
                          [NSCharacterSet characterSetWithCharactersInString:@" *"]];
        if ([file isEqualToString:name] || [file isEqualToString:[@"./" stringByAppendingString:name]])
            return [line substringToIndex:64].lowercaseString;
    }
    return nil;
}

static BOOL succeeded(NSURLResponse *response)
{
    return [response isKindOfClass:NSHTTPURLResponse.class] && ((NSHTTPURLResponse *)response).statusCode == 200;
}

- (void)downloadPack
{
    [self begin:say(@"Downloading the shader pack…", @"Descargando los shaders…")];
    NSString *failed = say(@"The download failed. Check the connection, or choose the file by hand.",
                           @"La descarga ha fallado. Revisa la conexión o elige el archivo a mano.");
    NSURLSession *session = NSURLSession.sharedSession;
    [[session dataTaskWithURL:release_file(k_sums) completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        NSString *list = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        NSString *expected = succeeded(response) ? listed_sum(list, k_pack) : nil;
        if (!expected) {
            [self finish:error.localizedDescription ?: failed];
            return;
        }
        NSURLSessionDownloadTask *task = [session downloadTaskWithURL:release_file(k_pack)
                                                    completionHandler:^(NSURL *file, NSURLResponse *reply, NSError *problem) {
            if (!file || !succeeded(reply))
                [self finish:problem.localizedDescription ?: failed];
            else if (![sha256(file) isEqualToString:expected])
                [self finish:say(@"The downloaded shader pack is damaged. Try again.",
                                 @"El paquete de shaders descargado está dañado. Inténtalo de nuevo.")];
            else
                [self finish:[self installPack:file]];
        }];
        dispatch_async(dispatch_get_main_queue(), ^{ self->_progress.observedProgress = task.progress; });
        [task resume];
    }] resume];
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
