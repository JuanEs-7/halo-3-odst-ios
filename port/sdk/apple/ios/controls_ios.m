#import "controls_ios.h"
#import <GameController/GameController.h>

#include "platform_ios.h"
#include "../../input/xinput_buttons.h"

// ---- controllers ----

static short stick(float v) { return (short)(fmaxf(-1, fminf(1, v)) * 32767); }

static port_ios_gamepad read_gamepad(GCExtendedGamepad *pad)
{
    port_ios_gamepad s = { 0 };
    const struct { GCControllerButtonInput *button; unsigned bit; } buttons[] = {
        { pad.buttonA, PORT_XINPUT_A }, { pad.buttonB, PORT_XINPUT_B }, { pad.buttonX, PORT_XINPUT_X },
        { pad.buttonY, PORT_XINPUT_Y }, { pad.leftShoulder, PORT_XINPUT_LEFT_SHOULDER },
        { pad.rightShoulder, PORT_XINPUT_RIGHT_SHOULDER }, { pad.dpad.up, PORT_XINPUT_DPAD_UP },
        { pad.dpad.down, PORT_XINPUT_DPAD_DOWN }, { pad.dpad.left, PORT_XINPUT_DPAD_LEFT },
        { pad.dpad.right, PORT_XINPUT_DPAD_RIGHT }, { pad.leftThumbstickButton, PORT_XINPUT_LEFT_THUMB },
        { pad.rightThumbstickButton, PORT_XINPUT_RIGHT_THUMB }, { pad.buttonMenu, PORT_XINPUT_START },
        { pad.buttonOptions, PORT_XINPUT_BACK }, { pad.buttonHome, PORT_XINPUT_GUIDE },
    };
    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++)
        if (buttons[i].button.isPressed)
            s.buttons |= buttons[i].bit;
    s.left_trigger = (unsigned char)(pad.leftTrigger.value * 255);
    s.right_trigger = (unsigned char)(pad.rightTrigger.value * 255);
    s.left_x = stick(pad.leftThumbstick.xAxis.value);
    s.left_y = stick(pad.leftThumbstick.yAxis.value);
    s.right_x = stick(pad.rightThumbstick.xAxis.value);
    s.right_y = stick(pad.rightThumbstick.yAxis.value);
    return s;
}

// ---- on-screen controls ----

enum { k_left_trigger = 1, k_right_trigger = 2 };

typedef struct {
    const char *label;
    unsigned bit;
    int trigger;
    int right;      // measured from the right edge, not the left
    CGFloat x, y;   // the centre's distance from that edge and from the bottom, in points
    CGFloat radius;
} control;

static const control k_controls[] = {
    { "RT", 0, k_right_trigger, 1, 78, 168, 38 },
    { "LT", 0, k_left_trigger, 0, 60, 250, 28 },
    { "LB", PORT_XINPUT_LEFT_SHOULDER, 0, 0, 128, 272, 24 },
    { "RB", PORT_XINPUT_RIGHT_SHOULDER, 0, 1, 66, 246, 24 },
    { "A", PORT_XINPUT_A, 0, 1, 104, 48, 28 },
    { "B", PORT_XINPUT_B, 0, 1, 46, 96, 28 },
    { "X", PORT_XINPUT_X, 0, 1, 162, 96, 28 },
    { "Y", PORT_XINPUT_Y, 0, 1, 156, 164, 28 },
    { "L3", PORT_XINPUT_LEFT_THUMB, 0, 0, 226, 40, 22 },
    { "R3", PORT_XINPUT_RIGHT_THUMB, 0, 1, 130, 230, 24 },
    { "\u25B2", PORT_XINPUT_DPAD_UP, 0, 0, 290, 92, 18 },
    { "\u25BC", PORT_XINPUT_DPAD_DOWN, 0, 0, 290, 28, 18 },
    { "\u25C0", PORT_XINPUT_DPAD_LEFT, 0, 0, 258, 60, 18 },
    { "\u25B6", PORT_XINPUT_DPAD_RIGHT, 0, 0, 322, 60, 18 },
    { "BACK", PORT_XINPUT_BACK, 0, 1, 290, 28, 22 },
    { "START", PORT_XINPUT_START, 0, 1, 236, 28, 22 },
};
enum { k_control_count = sizeof(k_controls) / sizeof(k_controls[0]) };

static const CGFloat k_stick_radius = 60;
// Counts of raw mouse motion per point of finger travel: 0.022 degrees each at a mouse sensitivity of 1.
static const double k_look_scale = 10;

typedef NS_ENUM(NSInteger, TouchRole) { TouchMove, TouchLook, TouchPoint, TouchControl };

@interface TrackedTouch : NSObject
@property(nonatomic) TouchRole role;
@property(nonatomic) NSInteger control; // TouchControl
@property(nonatomic) CGPoint origin, last;
@end
@implementation TrackedTouch
@end

@implementation ControlsView {
    NSMapTable<UITouch *, TrackedTouch *> *_touches;
    NSMutableArray<UILabel *> *_labels;
    UIView *_base, *_knob;
    GCController *_players[4];
}

- (instancetype)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    self.multipleTouchEnabled = YES;
    _touches = [NSMapTable strongToStrongObjectsMapTable];
    _labels = [NSMutableArray array];
    for (NSInteger i = 0; i < k_control_count; i++) {
        UILabel *label = [UILabel new];
        const CGFloat radius = k_controls[i].radius;
        label.text = @(k_controls[i].label);
        label.textAlignment = NSTextAlignmentCenter;
        label.adjustsFontSizeToFitWidth = YES;
        label.font = [UIFont systemFontOfSize:radius * 0.6 weight:UIFontWeightSemibold];
        label.bounds = CGRectMake(0, 0, radius * 2, radius * 2);
        [self ring:label radius:radius];
        [self addSubview:label];
        [_labels addObject:label];
    }
    _base = [UIView new];
    _base.bounds = CGRectMake(0, 0, k_stick_radius * 2, k_stick_radius * 2);
    [self ring:_base radius:k_stick_radius];
    _knob = [UIView new];
    _knob.bounds = CGRectMake(0, 0, 52, 52);
    [self ring:_knob radius:26];
    _knob.backgroundColor = [UIColor colorWithWhite:1 alpha:0.3];
    [self addSubview:_base];
    [self addSubview:_knob];
    return self;
}

- (void)ring:(UIView *)view radius:(CGFloat)radius
{
    if ([view isKindOfClass:UILabel.class])
        ((UILabel *)view).textColor = [UIColor colorWithWhite:1 alpha:0.7];
    view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.2];
    view.layer.cornerRadius = radius;
    view.layer.borderWidth = 1.5;
    view.layer.borderColor = [UIColor colorWithWhite:1 alpha:0.35].CGColor;
    view.clipsToBounds = YES;
}

- (CGPoint)restingStick
{
    return CGPointMake(self.safeAreaInsets.left + 110, self.bounds.size.height - self.safeAreaInsets.bottom - 110);
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    const UIEdgeInsets safe = self.safeAreaInsets;
    const CGSize size = self.bounds.size;
    for (NSInteger i = 0; i < k_control_count; i++) {
        const control *c = &k_controls[i];
        _labels[i].center = CGPointMake(c->right ? size.width - safe.right - c->x : safe.left + c->x,
                                        size.height - safe.bottom - c->y);
    }
    _base.center = _knob.center = [self restingStick];
}

- (void)start
{
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserver:self selector:@selector(connected:) name:GCControllerDidConnectNotification object:nil];
    [center addObserver:self selector:@selector(disconnected:) name:GCControllerDidDisconnectNotification object:nil];
    for (GCController *controller in GCController.controllers)
        [self connect:controller];
    [self controllersChanged];
}

- (void)connected:(NSNotification *)note { [self connect:note.object]; [self controllersChanged]; }

- (void)connect:(GCController *)controller
{
    GCExtendedGamepad *gamepad = controller.extendedGamepad;
    if (!gamepad)
        return;
    int user = -1;
    for (int i = 3; i >= 0; i--) {
        if (_players[i] == controller)
            return;
        if (!_players[i])
            user = i;
    }
    if (user < 0)
        return;
    _players[user] = controller;
    controller.playerIndex = (GCControllerPlayerIndex)user;
    // Otherwise iOS keeps these buttons for screenshots and its own overlay.
    gamepad.buttonOptions.preferredSystemGestureState = GCSystemGestureStateDisabled;
    gamepad.buttonMenu.preferredSystemGestureState = GCSystemGestureStateDisabled;
    port_ios_pad_connect((unsigned)user, 1);
    gamepad.valueChangedHandler = ^(GCExtendedGamepad *pad, GCControllerElement *element) {
        (void)element;
        const port_ios_gamepad state = read_gamepad(pad);
        port_ios_pad_update((unsigned)user, &state);
    };
}

- (void)disconnected:(NSNotification *)note
{
    for (int i = 0; i < 4; i++) {
        if (_players[i] == note.object) {
            _players[i] = nil;
            port_ios_pad_connect((unsigned)i, 0);
        }
    }
    [self controllersChanged];
}

- (void)controllersChanged
{
    const BOOL shown = !_players[0];
    for (UILabel *label in _labels)
        label.hidden = !shown;
    _base.hidden = _knob.hidden = !shown;
    [self releaseAll];
}

- (void)releaseAll
{
    [_touches removeAllObjects];
    _base.center = _knob.center = [self restingStick];
    [self report];
}

// The controls as they are held now.
- (void)report
{
    if (_players[0]) {
        port_ios_touch_update(NULL);
        return;
    }
    port_ios_gamepad state = { 0 };
    BOOL held[k_control_count] = { NO };
    for (UITouch *touch in _touches) {
        TrackedTouch *tracked = [_touches objectForKey:touch];
        if (tracked.role == TouchControl) {
            const control *c = &k_controls[tracked.control];
            held[tracked.control] = YES;
            state.buttons |= c->bit;
            if (c->trigger == k_left_trigger)
                state.left_trigger = 255;
            if (c->trigger == k_right_trigger)
                state.right_trigger = 255;
        } else if (tracked.role == TouchMove) {
            const CGFloat dx = tracked.last.x - tracked.origin.x, dy = tracked.last.y - tracked.origin.y;
            const CGFloat length = MAX(hypot(dx, dy), k_stick_radius);
            state.left_x = stick((float)(dx / length));
            state.left_y = stick((float)(-dy / length));
        }
    }
    for (NSInteger i = 0; i < k_control_count; i++)
        _labels[i].backgroundColor = [UIColor colorWithWhite:held[i] ? 1 : 0 alpha:held[i] ? 0.35 : 0.2];
    port_ios_touch_update(&state);
}

- (void)point:(CGPoint)at down:(int)down
{
    const CGFloat scale = self.window.screen.nativeScale;
    port_ios_pointer((int)(at.x * scale), (int)(at.y * scale), (int)(self.bounds.size.width * scale),
                     (int)(self.bounds.size.height * scale), down);
}

- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
    (void)event;
    for (UITouch *touch in touches) {
        TrackedTouch *tracked = [TrackedTouch new];
        const CGPoint at = [touch locationInView:self];
        tracked.origin = tracked.last = at;
        tracked.role = -1;
        CGFloat nearest = CGFLOAT_MAX;
        for (NSInteger i = 0; i < k_control_count && !_players[0]; i++) {
            const CGPoint center = _labels[i].center;
            const CGFloat distance = hypot(at.x - center.x, at.y - center.y);
            if (distance < k_controls[i].radius + 6 && distance < nearest) {
                nearest = distance;
                tracked.role = TouchControl;
                tracked.control = i;
            }
        }
        if ((NSInteger)tracked.role < 0) {
            if (!port_ios_in_play()) {
                tracked.role = TouchPoint;
                [self point:at down:1];
            } else if (at.x < self.bounds.size.width * 0.4) {
                tracked.role = TouchMove;
                _base.center = _knob.center = at;
            } else {
                tracked.role = TouchLook;
            }
        }
        [_touches setObject:tracked forKey:touch];
    }
    [self report];
}

- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
    (void)event;
    for (UITouch *touch in touches) {
        TrackedTouch *tracked = [_touches objectForKey:touch];
        if (!tracked)
            continue;
        const CGPoint at = [touch locationInView:self], last = tracked.last;
        tracked.last = at;
        if (tracked.role == TouchPoint)
            [self point:at down:-1];
        else if (tracked.role == TouchMove) {
            const CGFloat dx = at.x - tracked.origin.x, dy = at.y - tracked.origin.y;
            const CGFloat scale = MIN(1, k_stick_radius / MAX(hypot(dx, dy), 1));
            _knob.center = CGPointMake(tracked.origin.x + dx * scale, tracked.origin.y + dy * scale);
        } else if (tracked.role == TouchLook || k_controls[tracked.control].right) // aim with the thumb that fires, too
            port_ios_look((at.x - last.x) * k_look_scale, (at.y - last.y) * k_look_scale);
    }
    [self report];
}

- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
    (void)event;
    for (UITouch *touch in touches) {
        TrackedTouch *tracked = [_touches objectForKey:touch];
        if (tracked && tracked.role == TouchPoint)
            [self point:[touch locationInView:self] down:0];
        if (tracked && tracked.role == TouchMove)
            _base.center = _knob.center = [self restingStick];
        [_touches removeObjectForKey:touch];
    }
    [self report];
}

- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { [self touchesEnded:touches withEvent:event]; }

@end
