// port/sdk/apple/ios: the device sink of audio_output.c, a RemoteIO unit fed from a ring the mixer thread fills.
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>

#include "platform_ios.h"
#include "../../audio/audio_host.h"

#include <pthread.h>
#include <string.h>

enum { k_rate = 48000 /* PORT_AUDIO_RATE */, k_channels = 2, k_ring = 8192 /* frames, a power of two */,
       k_queued = 1440 /* frames kept ahead: 30 ms */ };

static AudioUnit g_unit;
static float g_ring[k_ring * k_channels];
static unsigned long long g_read, g_written; // frames, ever
static int g_active = 1, g_open;
static pthread_mutex_t g_unit_lock = PTHREAD_MUTEX_INITIALIZER; // starting, stopping and disposing of g_unit
static dispatch_semaphore_t g_space;

static OSStatus render(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus,
                       UInt32 frames, AudioBufferList *data)
{
    (void)context; (void)flags; (void)time; (void)bus;
    float *out = data->mBuffers[0].mData;
    const unsigned long long read = __atomic_load_n(&g_read, __ATOMIC_RELAXED);
    const unsigned long long ready = __atomic_load_n(&g_written, __ATOMIC_ACQUIRE) - read;
    const UInt32 take = ready < frames ? (UInt32)ready : frames;
    const UInt32 at = (UInt32)(read % k_ring), first = take < k_ring - at ? take : k_ring - at;
    memcpy(out, g_ring + (size_t)at * k_channels, (size_t)first * k_channels * sizeof(float));
    memcpy(out + (size_t)first * k_channels, g_ring, (size_t)(take - first) * k_channels * sizeof(float));
    memset(out + (size_t)take * k_channels, 0, (size_t)(frames - take) * k_channels * sizeof(float));
    __atomic_store_n(&g_read, read + take, __ATOMIC_RELEASE);
    dispatch_semaphore_signal(g_space);
    return noErr;
}

static int sink_write(const float *frames, unsigned count)
{
    while (count) {
        if (!__atomic_load_n(&g_active, __ATOMIC_ACQUIRE)) {
            port_audio_host_sleep_us(10000); // nothing plays in the background: keep pace and drop the sound
            return 1;
        }
        const unsigned long long written = g_written;
        const unsigned queued = (unsigned)(written - __atomic_load_n(&g_read, __ATOMIC_ACQUIRE));
        if (queued >= k_queued) {
            dispatch_semaphore_wait(g_space, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC));
            continue;
        }
        const unsigned put = count < k_queued - queued ? count : k_queued - queued;
        const unsigned at = (unsigned)(written % k_ring), first = put < k_ring - at ? put : k_ring - at;
        memcpy(g_ring + (size_t)at * k_channels, frames, (size_t)first * k_channels * sizeof(float));
        memcpy(g_ring, frames + (size_t)first * k_channels, (size_t)(put - first) * k_channels * sizeof(float));
        __atomic_store_n(&g_written, written + put, __ATOMIC_RELEASE);
        frames += (size_t)put * k_channels;
        count -= put;
    }
    return 1;
}

static void sink_close(void)
{
    pthread_mutex_lock(&g_unit_lock);
    if (g_open) {
        AudioOutputUnitStop(g_unit);
        AudioUnitUninitialize(g_unit);
        AudioComponentInstanceDispose(g_unit);
        g_open = 0;
    }
    pthread_mutex_unlock(&g_unit_lock);
}

static int open_unit(void)
{
    const AudioComponentDescription description = {
        .componentType = kAudioUnitType_Output,
        .componentSubType = kAudioUnitSubType_RemoteIO,
        .componentManufacturer = kAudioUnitManufacturer_Apple,
    };
    const AudioComponent component = AudioComponentFindNext(NULL, &description);
    if (!component || AudioComponentInstanceNew(component, &g_unit) != noErr)
        return 0;
    const AudioStreamBasicDescription format = {
        .mSampleRate = k_rate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
        .mBytesPerPacket = k_channels * sizeof(float),
        .mFramesPerPacket = 1,
        .mBytesPerFrame = k_channels * sizeof(float),
        .mChannelsPerFrame = k_channels,
        .mBitsPerChannel = 32,
    };
    const AURenderCallbackStruct callback = { render, NULL };
    if (AudioUnitSetProperty(g_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format,
                             sizeof(format)) == noErr &&
        AudioUnitSetProperty(g_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback,
                             sizeof(callback)) == noErr &&
        AudioUnitInitialize(g_unit) == noErr)
        return 1;
    AudioComponentInstanceDispose(g_unit);
    return 0;
}

int port_audio_host_open(const char *forced, unsigned channels, port_audio_sink *sink)
{
    if ((forced && strcmp(forced, "remoteio") != 0) || channels != k_channels)
        return 0;
    if (!g_space)
        g_space = dispatch_semaphore_create(0);
    g_read = g_written = 0;
    pthread_mutex_lock(&g_unit_lock);
    g_open = open_unit();
    if (g_open && __atomic_load_n(&g_active, __ATOMIC_ACQUIRE))
        AudioOutputUnitStart(g_unit);
    const int open = g_open;
    pthread_mutex_unlock(&g_unit_lock);
    *sink = (port_audio_sink){ "remoteio", k_channels, port_audio_buffered, sink_write, sink_close };
    return open;
}

void port_ios_audio_set_active(int active)
{
    if (active) {
        AVAudioSession *session = AVAudioSession.sharedInstance;
        [session setCategory:AVAudioSessionCategoryPlayback error:nil];
        [session setPreferredSampleRate:k_rate error:nil];
        [session setPreferredIOBufferDuration:0.01 error:nil];
        [session setActive:YES error:nil];
    }
    __atomic_store_n(&g_active, active, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_unit_lock);
    if (g_open) {
        if (active)
            AudioOutputUnitStart(g_unit);
        else
            AudioOutputUnitStop(g_unit);
    }
    pthread_mutex_unlock(&g_unit_lock);
}
