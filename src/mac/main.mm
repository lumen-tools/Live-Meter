// Live Meter (macOS)
// Copyright (c) 2026 lumen-tools and contributors
// SPDX-License-Identifier: MIT
//
// Shows the level of every channel that is played to the default output device, as a small
// overlay on top of everything (also fullscreen apps). The overlay never takes the focus and lets
// clicks through. The app lives in the menu bar; a keyboard shortcut shows and hides the overlay.
//
// The audio comes from a Core Audio tap of the default output device (macOS 14.2 or newer; macOS
// asks once for permission to record system audio).

#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <AudioToolbox/AudioToolbox.h>
#import <ServiceManagement/ServiceManagement.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

static constexpr int maxChannels = 32;
static std::atomic<float> peaks[maxChannels];
static float displayLevels[maxChannels];

//==============================================================================
// Settings (NSUserDefaults)
struct Settings
{
    bool showOverlay = true;
    UInt32 hotkeyCode = kVK_ANSI_L;                 // virtual key code
    UInt32 hotkeyModifiers = cmdKey | optionKey;    // Carbon modifier flags
    NSString* hotkeyKeyName = @"L";
    NSInteger corner = 1;   // 0 top left, 1 top right, 2 bottom left, 3 bottom right
    NSInteger size = 1;     // 0 small, 1 medium, 2 large
};
static Settings settings;

static void loadSettings()
{
    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    [d registerDefaults:@{ @"ShowOverlay": @YES, @"HotkeyCode": @(kVK_ANSI_L), @"HotkeyModifiers": @(cmdKey | optionKey),
                           @"HotkeyKeyName": @"L", @"Position": @1, @"Size": @1 }];
    settings.showOverlay = [d boolForKey:@"ShowOverlay"];
    settings.hotkeyCode = (UInt32) [d integerForKey:@"HotkeyCode"];
    settings.hotkeyModifiers = (UInt32) [d integerForKey:@"HotkeyModifiers"];
    settings.hotkeyKeyName = ([d stringForKey:@"HotkeyKeyName"] ?: @"L").uppercaseString;
    // Earlier defaults (⌃⌥L, ⌃⌥M, ⌃⌥Ö) move to the new default ⌥⌘L (Mac standard: Command+Option).
    if ((settings.hotkeyCode == kVK_ANSI_L || settings.hotkeyCode == kVK_ANSI_M || settings.hotkeyCode == kVK_ANSI_Semicolon)
        && settings.hotkeyModifiers == (controlKey | optionKey))
    {
        settings.hotkeyCode = kVK_ANSI_L;
        settings.hotkeyModifiers = cmdKey | optionKey;
        settings.hotkeyKeyName = @"L";
    }
    settings.corner = std::clamp ((int) [d integerForKey:@"Position"], 0, 3);
    settings.size = std::clamp ((int) [d integerForKey:@"Size"], 0, 2);
}

static void saveSettings()
{
    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    [d setBool:settings.showOverlay forKey:@"ShowOverlay"];
    [d setInteger:settings.hotkeyCode forKey:@"HotkeyCode"];
    [d setInteger:settings.hotkeyModifiers forKey:@"HotkeyModifiers"];
    [d setObject:settings.hotkeyKeyName forKey:@"HotkeyKeyName"];
    [d setInteger:settings.corner forKey:@"Position"];
    [d setInteger:settings.size forKey:@"Size"];
}

static NSString* hotkeyText (UInt32 mods, NSString* key)
{
    NSMutableString* s = [NSMutableString string];
    if (mods & controlKey) [s appendString:@"⌃"];
    if (mods & optionKey)  [s appendString:@"⌥"];
    if (mods & shiftKey)   [s appendString:@"⇧"];
    if (mods & cmdKey)     [s appendString:@"⌘"];
    [s appendString:key];
    return s;
}

//==============================================================================
// Audio: a tap of the default output device, read through a private aggregate device.
static AudioObjectID getDefaultOutputDevice()
{
    AudioObjectPropertyAddress a { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof (device);
    AudioObjectGetPropertyData (kAudioObjectSystemObject, &a, 0, nullptr, &size, &device);
    return device;
}

static NSString* deviceString (AudioObjectID device, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress a { selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    CFStringRef value = nullptr;
    UInt32 size = sizeof (value);
    if (AudioObjectGetPropertyData (device, &a, 0, nullptr, &size, &value) != noErr || value == nullptr)
        return @"";
    return CFBridgingRelease (value);
}

static int outputChannels (AudioObjectID device)
{
    AudioObjectPropertyAddress a { kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize (device, &a, 0, nullptr, &size) != noErr || size == 0)
        return 0;
    std::vector<UInt8> data (size);
    auto* list = reinterpret_cast<AudioBufferList*> (data.data());
    if (AudioObjectGetPropertyData (device, &a, 0, nullptr, &size, list) != noErr || list->mNumberBuffers == 0)
        return 0;
    return (int) list->mBuffers[0].mNumberChannels; // the first output stream (the one the tap records)
}

// The channels as Head Tracking Host shows them: its names (L, R, C, Lfe, Lss, Rss, Lrs, Rrs ...)
// and its order (side surrounds before rear surrounds). device = channel index in the device's audio.
struct Channel { NSString* name; int device; int order; };

static std::vector<AudioChannelLabel> channelLabels (AudioObjectID device)
{
    std::vector<AudioChannelLabel> labels;
    AudioObjectPropertyAddress a { kAudioDevicePropertyPreferredChannelLayout, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize (device, &a, 0, nullptr, &size) != noErr || size < sizeof (AudioChannelLayout))
        return labels;
    std::vector<UInt8> data (size);
    auto* layout = reinterpret_cast<AudioChannelLayout*> (data.data());
    if (AudioObjectGetPropertyData (device, &a, 0, nullptr, &size, layout) != noErr)
        return labels;
    if (layout->mChannelLayoutTag == kAudioChannelLayoutTag_UseChannelDescriptions)
    {
        for (UInt32 i = 0; i < layout->mNumberChannelDescriptions; ++i)
            labels.push_back (layout->mChannelDescriptions[i].mChannelLabel);
        return labels;
    }
    // A layout tag (e.g. 7.1): let Core Audio list its channels.
    const AudioChannelLayoutTag tag = layout->mChannelLayoutTag;
    UInt32 expandedSize = 0;
    if (tag == kAudioChannelLayoutTag_UseChannelBitmap
        || AudioFormatGetPropertyInfo (kAudioFormatProperty_ChannelLayoutForTag, sizeof (tag), &tag, &expandedSize) != noErr
        || expandedSize < sizeof (AudioChannelLayout))
        return labels;
    std::vector<UInt8> expanded (expandedSize);
    auto* full = reinterpret_cast<AudioChannelLayout*> (expanded.data());
    if (AudioFormatGetProperty (kAudioFormatProperty_ChannelLayoutForTag, sizeof (tag), &tag, &expandedSize, full) == noErr)
        for (UInt32 i = 0; i < full->mNumberChannelDescriptions; ++i)
            labels.push_back (full->mChannelDescriptions[i].mChannelLabel);
    return labels;
}

static std::vector<Channel> channelLayout (AudioObjectID device, int count)
{
    const auto labels = channelLabels (device);
    const bool hasRear = std::find (labels.begin(), labels.end(), kAudioChannelLabel_RearSurroundLeft) != labels.end();
    // A channel with a speaker from Audio MIDI Setup's "Configure Speakers" (not unused, unknown
    // or just numbered). If the device has any, only those are shown: BlackHole 16ch set up as
    // 7.1 shows its 8 speakers, not 16 channels.
    const auto isSpeaker = [] (AudioChannelLabel l)
    {
        return l != kAudioChannelLabel_Unused && l != kAudioChannelLabel_Unknown && l < kAudioChannelLabel_Discrete;
    };
    bool anySpeaker = false;
    for (int i = 0; i < count && i < (int) labels.size(); ++i)
        anySpeaker = anySpeaker || isSpeaker (labels[(size_t) i]);
    std::vector<Channel> result;
    for (int i = 0; i < count; ++i)
    {
        if (anySpeaker && ! (i < (int) labels.size() && isSpeaker (labels[(size_t) i])))
            continue;
        NSString* name = nil;
        int order = 100 + i;
        switch (i < (int) labels.size() ? labels[(size_t) i] : kAudioChannelLabel_Unknown)
        {
            case kAudioChannelLabel_Left:                name = @"L";   order = 1; break;
            case kAudioChannelLabel_Right:               name = @"R";   order = 2; break;
            case kAudioChannelLabel_Center:              name = @"C";   order = 3; break;
            case kAudioChannelLabel_LFEScreen:           name = @"Lfe"; order = 4; break;
            // 5.1 has one surround pair (Ls Rs); 7.1 has side (Lss Rss) and rear (Lrs Rrs) surrounds.
            case kAudioChannelLabel_LeftSurround:        name = hasRear ? @"Lss" : @"Ls"; order = hasRear ? 10 : 5; break;
            case kAudioChannelLabel_RightSurround:       name = hasRear ? @"Rss" : @"Rs"; order = hasRear ? 11 : 6; break;
            case kAudioChannelLabel_LeftCenter:          name = @"Lc";  order = 7; break;
            case kAudioChannelLabel_RightCenter:         name = @"Rc";  order = 8; break;
            case kAudioChannelLabel_CenterSurround:      name = @"Cs";  order = 9; break;
            case kAudioChannelLabel_LeftSurroundDirect:  name = @"Lss"; order = 10; break;
            case kAudioChannelLabel_RightSurroundDirect: name = @"Rss"; order = 11; break;
            case kAudioChannelLabel_RearSurroundLeft:    name = @"Lrs"; order = 28; break;
            case kAudioChannelLabel_RearSurroundRight:   name = @"Rrs"; order = 29; break;
            // Height speakers (7.1.4), with the names of the Windows version.
            case kAudioChannelLabel_VerticalHeightLeft:  name = @"Tfl"; order = 13; break;
            case kAudioChannelLabel_VerticalHeightRight: name = @"Tfr"; order = 15; break;
            case kAudioChannelLabel_TopBackLeft:         name = @"Trl"; order = 16; break;
            case kAudioChannelLabel_TopBackRight:        name = @"Trr"; order = 18; break;
            case 52: /* kAudioChannelLabel_LeftTopRear */ name = @"Trl"; order = 16; break;
            case 54: /* kAudioChannelLabel_RightTopRear */ name = @"Trr"; order = 18; break;
            default: break;
        }
        result.push_back ({ name, i, order });
    }
    // Without a speaker layout: the usual macOS order of stereo, 5.1 and 7.1.
    if (! anySpeaker)
    {
        NSArray* names = count == 2 ? @[ @"L", @"R" ]
                       : count == 6 ? @[ @"L", @"R", @"C", @"Lfe", @"Ls", @"Rs" ]
                       : count == 8 ? @[ @"L", @"R", @"C", @"Lfe", @"Lss", @"Rss", @"Lrs", @"Rrs" ] : nil;
        for (int i = 0; i < count; ++i)
        {
            result[(size_t) i].name = names != nil ? names[(NSUInteger) i] : nil;
            result[(size_t) i].order = i;
        }
    }
    for (auto& c : result)
        if (c.name == nil)
            c.name = [NSString stringWithFormat:@"%d", c.device + 1];
    std::stable_sort (result.begin(), result.end(), [] (const Channel& a, const Channel& b) { return a.order < b.order; });
    return result;
}

// The speaker setup's name (Mono, Stereo, Quad, 5.1, 7.1, 7.1.4), or the number of channels
// for any other setup, e.g. "16 ch".
static NSString* layoutName (const std::vector<Channel>& layout, bool shortForm)
{
    NSMutableSet* names = [NSMutableSet set];
    for (const auto& c : layout)
        [names addObject:c.name];
    auto is = [&] (NSArray* wanted) { return [names isEqualToSet:[NSSet setWithArray:wanted]]; };
    NSArray* surround71 = @[ @"L", @"R", @"C", @"Lfe", @"Lss", @"Rss", @"Lrs", @"Rrs" ];
    if (layout.size() == 1)                                         return @"Mono";
    if (is (@[ @"L", @"R" ]))                                        return @"Stereo";
    if (is (@[ @"L", @"R", @"Ls", @"Rs" ]))                          return @"Quad";
    if (is (@[ @"L", @"R", @"C", @"Lfe", @"Ls", @"Rs" ]))            return @"5.1";
    if (is (surround71))                                             return @"7.1";
    if (is (@[ @"L", @"R", @"C", @"Lfe", @"Ls", @"Rs", @"Lc", @"Rc" ])) return @"7.1 wide";
    if (is ([surround71 arrayByAddingObjectsFromArray:@[ @"Tfl", @"Tfr", @"Trl", @"Trr" ]])) return @"7.1.4";
    return [NSString stringWithFormat:shortForm ? @"%d ch" : @"%d channels", (int) layout.size()];
}

@interface AudioTap : NSObject
@property (nonatomic, readonly) int channels;
@property (nonatomic, readonly, copy) NSString* deviceName;
- (const std::vector<Channel>&) layout; // the channels in Head Tracking Host's order
@property (nonatomic, readonly, copy) NSString* problem;
- (void) restart;
- (void) stop;
@end

@implementation AudioTap
{
    AudioObjectID tapID, aggregateID;
    AudioDeviceIOProcID procID;
    std::atomic<int> tapChannels;
    std::vector<Channel> channelOrder;
}

- (const std::vector<Channel>&) layout { return channelOrder; }

- (void) stop
{
    if (aggregateID != kAudioObjectUnknown)
    {
        if (procID != nullptr)
        {
            AudioDeviceStop (aggregateID, procID);
            AudioDeviceDestroyIOProcID (aggregateID, procID);
            procID = nullptr;
        }
        AudioHardwareDestroyAggregateDevice (aggregateID);
        aggregateID = kAudioObjectUnknown;
    }
    if (tapID != kAudioObjectUnknown)
    {
        AudioHardwareDestroyProcessTap (tapID);
        tapID = kAudioObjectUnknown;
    }
    _channels = 0;
}

- (void) restart
{
    [self stop];
    _problem = @"";
    const AudioObjectID device = getDefaultOutputDevice();
    NSString* uid = deviceString (device, kAudioDevicePropertyDeviceUID);
    _deviceName = deviceString (device, kAudioObjectPropertyName);
    const int tapWidth = outputChannels (device); // all channels of the tapped stream
    const int channels = std::min (tapWidth, maxChannels);
    if (device == kAudioObjectUnknown || uid.length == 0 || channels == 0)
    {
        _problem = @"No output device";
        return;
    }

    // Tap of everything played to the device's first output stream, with its own channels.
    CATapDescription* description = [[CATapDescription alloc] initExcludingProcesses:@[] andDeviceUID:uid withStream:0];
    description.name = @"Live Meter";
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;
    if (AudioHardwareCreateProcessTap (description, &tapID) != noErr)
    {
        tapID = kAudioObjectUnknown;
        _problem = @"No permission to record system audio";
        return;
    }

    // Private device that only holds the tap (as in Apple's "Capturing system audio with Core Audio
    // taps"). Without the output device itself in it, a device with its own inputs (e.g. BlackHole)
    // adds no input channels - an input like that would count as microphone recording and stay
    // silent without microphone permission. Fallback: with the output device as clock (as before).
    NSDictionary* tapOnly = @{
        @kAudioAggregateDeviceNameKey: @"Live Meter",
        @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
        @kAudioAggregateDeviceIsPrivateKey: @YES,
        @kAudioAggregateDeviceIsStackedKey: @NO,
        @kAudioAggregateDeviceTapAutoStartKey: @YES,
        @kAudioAggregateDeviceTapListKey: @[ @{ @kAudioSubTapDriftCompensationKey: @YES,
                                                @kAudioSubTapUIDKey: description.UUID.UUIDString } ],
    };
    NSDictionary* withDevice = @{
        @kAudioAggregateDeviceNameKey: @"Live Meter",
        @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
        @kAudioAggregateDeviceMainSubDeviceKey: uid,
        @kAudioAggregateDeviceIsPrivateKey: @YES,
        @kAudioAggregateDeviceIsStackedKey: @NO,
        @kAudioAggregateDeviceTapAutoStartKey: @YES,
        @kAudioAggregateDeviceSubDeviceListKey: @[ @{ @kAudioSubDeviceUIDKey: uid } ],
        @kAudioAggregateDeviceTapListKey: @[ @{ @kAudioSubTapDriftCompensationKey: @YES,
                                                @kAudioSubTapUIDKey: description.UUID.UUIDString } ],
    };
    tapChannels = channels;
    std::atomic<int>* count = &tapChannels;
    AudioDeviceIOBlock measure = ^(const AudioTimeStamp*, const AudioBufferList* input, const AudioTimeStamp*, AudioBufferList*, const AudioTimeStamp*)
        {
            // The tap's audio arrives as input (32-bit float); channels can be split over buffers.
            // The aggregate device's input also holds the output device's own inputs, before the
            // tap: e.g. BlackHole's 16 input channels (built-in speakers have none). They are
            // skipped, so only the tap - the last tapWidth channels - is measured.
            const int wanted = count->load();
            int total = 0;
            for (UInt32 b = 0; b < input->mNumberBuffers; ++b)
                total += std::max (1, (int) input->mBuffers[b].mNumberChannels);
            int skip = std::max (0, total - tapWidth);
            int channel = 0;
            for (UInt32 b = 0; b < input->mNumberBuffers && channel < wanted; ++b)
            {
                const AudioBuffer& buffer = input->mBuffers[b];
                const int nc = std::max (1, (int) buffer.mNumberChannels);
                const auto* samples = static_cast<const float*> (buffer.mData);
                const int first = std::min (skip, nc); // channels of this buffer before the tap
                skip -= first;
                if (samples == nullptr)
                {
                    channel += nc - first;
                    continue;
                }
                const int frames = (int) (buffer.mDataByteSize / (sizeof (float) * (UInt32) nc));
                for (int c = first; c < nc && channel < wanted; ++c, ++channel)
                {
                    float peak = 0.0f;
                    for (int i = 0; i < frames; ++i)
                        peak = std::max (peak, std::fabs (samples[i * nc + c]));
                    float old = peaks[channel].load (std::memory_order_relaxed);
                    while (peak > old && ! peaks[channel].compare_exchange_weak (old, peak, std::memory_order_relaxed)) {}
                }
            }
        };

    bool opened = false, started = false;
    for (NSDictionary* aggregate in @[ tapOnly, withDevice ])
    {
        if (AudioHardwareCreateAggregateDevice ((__bridge CFDictionaryRef) aggregate, &aggregateID) != noErr)
        {
            aggregateID = kAudioObjectUnknown;
            continue;
        }
        opened = true;
        if (AudioDeviceCreateIOProcIDWithBlock (&procID, aggregateID, nullptr, measure) == noErr
            && AudioDeviceStart (aggregateID, procID) == noErr)
        {
            started = true;
            break;
        }
        if (procID != nullptr)
        {
            AudioDeviceDestroyIOProcID (aggregateID, procID);
            procID = nullptr;
        }
        AudioHardwareDestroyAggregateDevice (aggregateID);
        aggregateID = kAudioObjectUnknown;
    }
    if (! started)
    {
        [self stop];
        _problem = opened ? @"Could not start recording" : @"Could not open the output device";
        return;
    }
    channelOrder = channelLayout (device, channels);
    _channels = (int) channelOrder.size(); // the channels shown (all channels are measured)
}
@end

//==============================================================================
// Overlay: borderless, above everything (also fullscreen apps), click-through, never focused.
@interface OverlayView : NSView
@property (nonatomic, weak) AudioTap* tap;
@end

// The value for the chosen overlay size (small, medium, large).
static CGFloat bySize (CGFloat small, CGFloat medium, CGFloat large)
{
    return settings.size == 0 ? small : settings.size == 2 ? large : medium;
}

//==============================================================================
// Virtual Surround Host: while it runs, it writes its channel routing and the device it records to
// "~/Library/Application Support/Virtual Surround Host/status.txt" every two seconds (and deletes
// the file on exit). The overlay shows the routing in a line below the bars, but only while VSH
// runs and records the device measured here: then the bars show the channels as they arrive,
// before VSH's routing.
static NSString* vshStatus = @""; // the line, empty = not shown
static NSString* vshOutput = @""; // below the header: where that program plays to, empty = not shown

static NSString* readStatusFile (NSString* folder, NSString* writer, NSString* measured)
{
    NSString* path = [NSHomeDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"Library/Application Support/%@/status.txt", folder]];
    NSDate* written = [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil].fileModificationDate;
    if (measured.length == 0 || written == nil || -written.timeIntervalSinceNow > 6)
        return @""; // not refreshed: VSH is not running (any more)
    NSString* text = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
    NSString *routing = @"", *device = @"", *who = writer, *output = @"";
    for (NSString* line in [(text ?: @"") componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet])
    {
        if ([line hasPrefix:@"routing="]) routing = [line substringFromIndex:8];
        if ([line hasPrefix:@"device="])  device = [line substringFromIndex:7];
        if ([line hasPrefix:@"output="] && line.length > 7) output = [@"\u2192 " stringByAppendingString:[line substringFromIndex:7]];
        if ([line hasPrefix:@"name="] && line.length > 5) who = [line substringFromIndex:5]; // another program (Sidebar)
    }
    if ([device caseInsensitiveCompare:measured] != NSOrderedSame)
        return @""; // VSH records another device
    vshOutput = output;
    if ([routing isEqualToString:@"standard"]) return [who stringByAppendingString:@": Standard channel routing"];
    if ([routing isEqualToString:@"swapped"])  return [who stringByAppendingString:@": Side/Rear swapped"];
    if ([routing isEqualToString:@"custom"])   return [who stringByAppendingString:@": Custom channel routing"];
    return @"";
}

// Sidebar writes VSH's file too; Skylight Horizon 360 writes one in its own folder.
static NSString* readVshStatus (NSString* measured)
{
    vshOutput = @"";
    NSString* status = readStatusFile (@"Virtual Surround Host", @"VSH", measured);
    return status.length > 0 ? status : readStatusFile (@"Skylight Horizon 360", @"Skylight Horizon 360", measured);
}

static NSDictionary* labelAttributesFor (NSColor* colour)
{
    NSMutableParagraphStyle* centre = [[NSMutableParagraphStyle alloc] init];
    centre.alignment = NSTextAlignmentCenter;
    centre.lineBreakMode = NSLineBreakByTruncatingTail;
    return @{ NSFontAttributeName: [NSFont systemFontOfSize:10 * (settings.size == 2 ? 1.2 : 1.0)],
              NSForegroundColorAttributeName: colour, NSParagraphStyleAttributeName: centre };
}

// The height of the VSH line, 0 = not shown.
static CGFloat statusHeight (int channels)
{
    return vshStatus.length == 0 || channels == 0 ? 0 : 14 * (settings.size == 2 ? 1.2 : 1.0) + 2;
}

static CGFloat outputHeight (int channels)
{
    return vshOutput.length == 0 || channels == 0 ? 0 : 14 * (settings.size == 2 ? 1.2 : 1.0) + 4;
}

// Like Head Tracking Host's input levels: 4 px gaps, 10 px labels in a 14 px row; the size setting
// scales the bars.
static NSSize overlaySize (int channels)
{
    const CGFloat big = settings.size == 2 ? 1.2 : 1.0;
    const CGFloat bar = bySize (12, 18, 26), gap = 4, height = bySize (56, 80, 120);
    const int n = std::max (channels, 2);
    CGFloat width = std::max (20 + n * bar + (n - 1) * gap, settings.size == 0 ? 120.0 : 150.0);
    const CGFloat status = statusHeight (channels);
    if (status > 0)
        width = std::max (width, 22 + std::ceil ([vshStatus sizeWithAttributes:labelAttributesFor (NSColor.whiteColor)].width));
    return NSMakeSize (width, 20 + 18 * big + outputHeight (channels) + height + 2 + 14 * big + status);
}

static NSColor* rgb (int r, int g, int b, CGFloat alpha = 1) { return [NSColor colorWithSRGBRed:r / 255.0 green:g / 255.0 blue:b / 255.0 alpha:alpha]; }

@implementation OverlayView
- (BOOL) isFlipped { return YES; }

- (void) drawRect:(NSRect)dirty
{
    // The colours of Head Tracking Host.
    NSColor* background = rgb (0x2a, 0x2a, 0x2a); // see-through via the window's alphaValue
    NSColor* track = rgb (0x3a, 0x3a, 0x3c);
    NSColor* accent = rgb (0x0a, 0x84, 0xff);
    NSColor* secondary = rgb (0xa1, 0xa1, 0xa6);

    const NSRect bounds = self.bounds;
    [background setFill];
    [[NSBezierPath bezierPathWithRoundedRect:bounds xRadius:10 yRadius:10] fill];

    AudioTap* tap = self.tap;
    const int channels = tap.channels;
    const CGFloat big = settings.size == 2 ? 1.2 : 1.0;
    const CGFloat bar = bySize (12, 18, 26), gap = 4, height = bySize (56, 80, 120);
    const CGFloat headerHeight = 18 * big, labelHeight = 14 * big;

    // Header, like the group titles in Head Tracking Host: the device and its number of channels.
    NSMutableParagraphStyle* left = [[NSMutableParagraphStyle alloc] init];
    left.lineBreakMode = NSLineBreakByTruncatingTail;
    // The speaker setup always stays visible after the name; only a long device name is shortened.
    NSString* name = channels > 0 ? tap.deviceName : (tap.problem.length > 0 ? tap.problem : @"No output device");
    NSString* setup = channels > 0 ? [NSString stringWithFormat:@"  \u00b7  %@", layoutName ([tap layout], true)] : @"";
    NSDictionary* headerAttributes = @{ NSFontAttributeName: [NSFont boldSystemFontOfSize:11 * big],
                                        NSForegroundColorAttributeName: secondary, NSParagraphStyleAttributeName: left };
    const CGFloat headerWidth = bounds.size.width - 20;
    const CGFloat setupWidth = std::ceil ([setup sizeWithAttributes:headerAttributes].width);
    const CGFloat nameWidth = std::min (std::ceil ([name sizeWithAttributes:headerAttributes].width),
                                        std::max ((CGFloat) 0, headerWidth - setupWidth));
    [name drawInRect:NSMakeRect (10, 10, nameWidth, headerHeight) withAttributes:headerAttributes];
    if (setup.length > 0)
        [setup drawInRect:NSMakeRect (10 + nameWidth, 10, setupWidth, headerHeight) withAttributes:headerAttributes];

    // Below it, where VSH or Skylight Horizon plays the sound to.
    const CGFloat outputRow = outputHeight (channels);
    if (outputRow > 0)
        [vshOutput drawInRect:NSMakeRect (10, 10 + headerHeight - 3, headerWidth, labelHeight)
               withAttributes:@{ NSFontAttributeName: [NSFont systemFontOfSize:10 * big], NSForegroundColorAttributeName: secondary,
                                 NSParagraphStyleAttributeName: left }];

    // Bars, -60 dB to 0 dB, in Head Tracking Host's order and with its channel names.
    NSMutableParagraphStyle* centre = [[NSMutableParagraphStyle alloc] init];
    centre.alignment = NSTextAlignmentCenter;
    NSDictionary* labelAttributes = @{ NSFontAttributeName: [NSFont systemFontOfSize:10 * big], NSForegroundColorAttributeName: secondary,
                                       NSParagraphStyleAttributeName: centre };
    const CGFloat total = channels * bar + std::max (0, channels - 1) * gap;
    CGFloat x = (bounds.size.width - total) / 2;
    const CGFloat top = 10 + headerHeight + outputRow;
    for (const auto& channel : [tap layout])
    {
        const NSRect barRect = NSMakeRect (x, top, bar, height);
        [track setFill];
        [[NSBezierPath bezierPathWithRoundedRect:barRect xRadius:2 yRadius:2] fill];
        const float level = displayLevels[channel.device];
        if (level > 0.001f)
        {
            const float amount = std::clamp ((std::max (-60.0f, 20.0f * std::log10 (level)) + 60.0f) / 60.0f, 0.0f, 1.0f);
            [accent setFill];
            [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect (x, top + height * (1 - amount), bar, height * amount)
                                             xRadius:2 yRadius:2] fill];
        }
        [channel.name drawInRect:NSMakeRect (x - gap, top + height + 2, bar + 2 * gap, labelHeight) withAttributes:labelAttributes];
        x += bar + gap;
    }
    const CGFloat status = statusHeight (channels);
    if (status > 0)
        [vshStatus drawInRect:NSMakeRect (10, bounds.size.height - 10 - labelHeight, bounds.size.width - 20, labelHeight)
               withAttributes:labelAttributesFor (secondary)];
}
@end

//==============================================================================
// App: menu bar item, settings window, overlay and keyboard shortcut.
@interface AppDelegate : NSObject <NSApplicationDelegate>
@end

static EventHotKeyRef hotkeyRef = nullptr;
static AppDelegate* app = nil;
static OSStatus hotkeyHandler (EventHandlerCallRef, EventRef, void*);

@implementation AppDelegate
{
    NSStatusItem* statusItem;
    NSPanel* overlay;
    OverlayView* overlayView;
    AudioTap* tap;
    NSWindow* settingsWindow;
    NSButton *showBox, *shortcutButton, *loginBox;
    NSPopUpButton *positionMenu, *sizeMenu;
    NSTextField *deviceLabel, *noteLabel;
    id keyMonitor;
    BOOL hotkeyOk;
}

- (void) applicationDidFinishLaunching:(NSNotification*)n
{
    app = self;
    loadSettings();

    statusItem = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
    NSImage* image = [NSImage imageWithSystemSymbolName:@"chart.bar.fill" accessibilityDescription:@"Live Meter"];
    [image setTemplate:YES]; // "template" is a C++ keyword in Objective-C++
    statusItem.button.image = image;
    statusItem.button.target = self;
    statusItem.button.action = @selector (statusItemClicked:);
    [statusItem.button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];

    tap = [[AudioTap alloc] init];
    [tap restart];
    // Follow the default output device.
    AudioObjectPropertyAddress a { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectAddPropertyListenerBlock (kAudioObjectSystemObject, &a, dispatch_get_main_queue(),
                                         ^(UInt32, const AudioObjectPropertyAddress*) { [self->tap restart]; [self placeOverlay]; });

    overlay = [[NSPanel alloc] initWithContentRect:NSMakeRect (0, 0, 140, 120)
                                         styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                           backing:NSBackingStoreBuffered defer:NO];
    overlay.level = NSScreenSaverWindowLevel;
    overlay.opaque = NO;
    overlay.backgroundColor = NSColor.clearColor;
    // Same transparency as on Windows (SetLayeredWindowAttributes alpha 225): the whole overlay,
    // bars and text included, is drawn at 225/255.
    overlay.alphaValue = 225.0 / 255.0;
    overlay.hasShadow = NO;
    overlay.ignoresMouseEvents = YES;
    overlay.hidesOnDeactivate = NO;
    overlay.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary
                               | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    overlayView = [[OverlayView alloc] initWithFrame:NSMakeRect (0, 0, 140, 120)];
    overlayView.tap = tap;
    overlay.contentView = overlayView;
    [self placeOverlay];
    if (settings.showOverlay)
        [overlay orderFrontRegardless];

    [NSTimer scheduledTimerWithTimeInterval:1.0 / 30 repeats:YES block:^(NSTimer*) {
        for (int ch = 0; ch < maxChannels; ++ch)
            displayLevels[ch] = std::max (peaks[ch].exchange (0.0f), displayLevels[ch] * 0.93f); // as in Head Tracking Host
        if (self->overlay.visible)
            self->overlayView.needsDisplay = YES;
    }];
    [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer*) {
        NSString* status = readVshStatus (self->tap.channels > 0 ? self->tap.deviceName : @"");
        vshStatus = status;
        if (self->overlay.visible)
        {
            [self placeOverlay]; // the size follows the status line
            self->overlayView.needsDisplay = YES;
        }
        [self updateDeviceLabel];
    }];

    EventTypeSpec type { kEventClassKeyboard, kEventHotKeyPressed };
    InstallApplicationEventHandler (&hotkeyHandler, 1, &type, nullptr, nullptr);
    [self registerHotkey];

    if (! [NSUserDefaults.standardUserDefaults boolForKey:@"Started"])
    {
        [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"Started"];
        [self showSettings];
    }
}

// The overlay sits in the chosen corner of the screen with the active app.
- (void) placeOverlay
{
    NSScreen* screen = NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    const NSSize size = overlaySize (tap.channels);
    // The visible area: the screen without the menu bar and the Dock.
    const NSRect f = screen.visibleFrame;
    const CGFloat margin = 16;
    const CGFloat x = (settings.corner % 2 == 0) ? NSMinX (f) + margin : NSMaxX (f) - margin - size.width;
    const CGFloat y = (settings.corner < 2) ? NSMaxY (f) - margin - size.height : NSMinY (f) + margin;
    const NSRect frame = NSMakeRect (x, y, size.width, size.height);
    if (! NSEqualRects (frame, overlay.frame))
        [overlay setFrame:frame display:YES];
}

- (void) setOverlayVisible:(BOOL)visible
{
    settings.showOverlay = visible;
    saveSettings();
    if (visible)
    {
        [self placeOverlay];
        [overlay orderFrontRegardless];
    }
    else
    {
        [overlay orderOut:nil];
    }
    [self updateSettings];
}

- (void) toggleOverlay { [self setOverlayVisible:! settings.showOverlay]; }

- (void) registerHotkey
{
    if (hotkeyRef != nullptr)
    {
        UnregisterEventHotKey (hotkeyRef);
        hotkeyRef = nullptr;
    }
    EventHotKeyID id { 'LMtr', 1 };
    hotkeyOk = RegisterEventHotKey (settings.hotkeyCode, settings.hotkeyModifiers, id, GetApplicationEventTarget(), 0, &hotkeyRef) == noErr;
}

- (void) statusItemClicked:(id)sender
{
    if (NSApp.currentEvent.type == NSEventTypeRightMouseUp || (NSApp.currentEvent.modifierFlags & NSEventModifierFlagControl))
    {
        NSMenu* menu = [[NSMenu alloc] init];
        NSMenuItem* show = [menu addItemWithTitle:[NSString stringWithFormat:@"Show overlay (%@)", hotkeyText (settings.hotkeyModifiers, settings.hotkeyKeyName)]
                                           action:@selector (toggleOverlay) keyEquivalent:@""];
        show.state = settings.showOverlay ? NSControlStateValueOn : NSControlStateValueOff;
        [menu addItemWithTitle:@"Settings..." action:@selector (showSettings) keyEquivalent:@""];
        [menu addItem:NSMenuItem.separatorItem];
        [menu addItemWithTitle:@"Quit Live Meter" action:@selector (quit) keyEquivalent:@""];
        for (NSMenuItem* item in menu.itemArray)
            item.target = self;
        [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint (0, statusItem.button.bounds.size.height + 4) inView:statusItem.button];
        return;
    }
    [self showSettings];
}

- (void) quit
{
    [tap stop];
    [NSApp terminate:nil];
}

//------------------------------------------------------------------------------
// Settings window
- (NSTextField*) label:(NSString*)text frame:(NSRect)frame
{
    NSTextField* l = [NSTextField labelWithString:text];
    l.frame = frame;
    [settingsWindow.contentView addSubview:l];
    return l;
}

- (void) showSettings
{
    if (settingsWindow == nil)
    {
        settingsWindow = [[NSWindow alloc] initWithContentRect:NSMakeRect (0, 0, 440, 320)
                                                     styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                                       backing:NSBackingStoreBuffered defer:NO];
        settingsWindow.title = @"Live Meter";
        settingsWindow.releasedWhenClosed = NO;
        NSView* v = settingsWindow.contentView;

        showBox = [NSButton checkboxWithTitle:@"Show overlay" target:self action:@selector (showChanged)];
        showBox.frame = NSMakeRect (20, 276, 300, 22);
        [v addSubview:showBox];

        [self label:@"Shortcut (show / hide):" frame:NSMakeRect (20, 238, 160, 22)];
        shortcutButton = [NSButton buttonWithTitle:@"" target:self action:@selector (recordShortcut)];
        shortcutButton.frame = NSMakeRect (184, 232, 236, 30);
        [v addSubview:shortcutButton];
        noteLabel = [self label:@"" frame:NSMakeRect (184, 210, 236, 20)];
        noteLabel.textColor = NSColor.systemRedColor;
        noteLabel.font = [NSFont systemFontOfSize:11];

        [self label:@"Position:" frame:NSMakeRect (20, 178, 160, 22)];
        positionMenu = [[NSPopUpButton alloc] initWithFrame:NSMakeRect (182, 174, 240, 28) pullsDown:NO];
        [positionMenu addItemsWithTitles:@[ @"Top left", @"Top right", @"Bottom left", @"Bottom right" ]];
        positionMenu.target = self;
        positionMenu.action = @selector (layoutChanged);
        [v addSubview:positionMenu];

        [self label:@"Size:" frame:NSMakeRect (20, 142, 160, 22)];
        sizeMenu = [[NSPopUpButton alloc] initWithFrame:NSMakeRect (182, 138, 240, 28) pullsDown:NO];
        [sizeMenu addItemsWithTitles:@[ @"Small", @"Medium", @"Large" ]];
        sizeMenu.target = self;
        sizeMenu.action = @selector (layoutChanged);
        [v addSubview:sizeMenu];

        loginBox = [NSButton checkboxWithTitle:@"Start at login (in the menu bar)" target:self action:@selector (loginChanged)];
        loginBox.frame = NSMakeRect (20, 104, 380, 22);
        [v addSubview:loginBox];

        deviceLabel = [self label:@"" frame:NSMakeRect (20, 72, 400, 20)];
        deviceLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        NSTextField* info = [NSTextField wrappingLabelWithString:@"The overlay shows every channel played to the default output device. "
                                                                  @"It never takes the focus, so games keep running."];
        info.frame = NSMakeRect (20, 30, 400, 40);
        info.font = [NSFont systemFontOfSize:11];
        info.textColor = NSColor.secondaryLabelColor;
        [v addSubview:info];

        NSButton* quit = [NSButton buttonWithTitle:@"Quit" target:self action:@selector (quit)];
        quit.frame = NSMakeRect (14, 0, 90, 30);
        [v addSubview:quit];
        NSButton* close = [NSButton buttonWithTitle:@"Close" target:settingsWindow action:@selector (performClose:)];
        close.frame = NSMakeRect (336, 0, 90, 30);
        close.keyEquivalent = @"\r";
        [v addSubview:close];
        [settingsWindow center];
    }
    [self updateSettings];
    [self updateDeviceLabel];
    [NSApp activateIgnoringOtherApps:YES];
    [settingsWindow makeKeyAndOrderFront:nil];
}

- (void) updateSettings
{
    if (settingsWindow == nil)
        return;
    showBox.state = settings.showOverlay ? NSControlStateValueOn : NSControlStateValueOff;
    [positionMenu selectItemAtIndex:settings.corner];
    [sizeMenu selectItemAtIndex:settings.size];
    shortcutButton.title = keyMonitor != nil ? @"Press the keys... (Esc: cancel)" : hotkeyText (settings.hotkeyModifiers, settings.hotkeyKeyName);
    noteLabel.stringValue = hotkeyOk ? @"" : @"This shortcut is taken. Choose another one.";
    loginBox.state = SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void) updateDeviceLabel
{
    if (settingsWindow == nil)
        return;
    deviceLabel.stringValue = tap.channels > 0 ? [NSString stringWithFormat:@"Measuring: %@ (%@)", tap.deviceName, layoutName ([tap layout], false)]
                                               : [NSString stringWithFormat:@"Measuring: %@", tap.problem.length > 0 ? tap.problem : @"no output device"];
}

- (void) showChanged { [self setOverlayVisible:showBox.state == NSControlStateValueOn]; }

- (void) layoutChanged
{
    settings.corner = positionMenu.indexOfSelectedItem;
    settings.size = sizeMenu.indexOfSelectedItem;
    saveSettings();
    [self placeOverlay];
    overlayView.needsDisplay = YES;
}

- (void) loginChanged
{
    NSError* error = nil;
    if (loginBox.state == NSControlStateValueOn)
        [SMAppService.mainAppService registerAndReturnError:&error];
    else
        [SMAppService.mainAppService unregisterAndReturnError:&error];
    [self updateSettings];
}

// The next key with at least one modifier (or an F key) becomes the shortcut.
- (void) recordShortcut
{
    if (keyMonitor != nil)
        return;
    if (hotkeyRef != nullptr)
    {
        UnregisterEventHotKey (hotkeyRef); // so the current shortcut can be pressed again
        hotkeyRef = nullptr;
    }
    keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent* (NSEvent* e) {
        if (e.keyCode == kVK_Escape)
        {
            [self finishRecording];
            return nil;
        }
        const NSEventModifierFlags f = e.modifierFlags;
        UInt32 mods = 0;
        if (f & NSEventModifierFlagControl) mods |= controlKey;
        if (f & NSEventModifierFlagOption)  mods |= optionKey;
        if (f & NSEventModifierFlagShift)   mods |= shiftKey;
        if (f & NSEventModifierFlagCommand) mods |= cmdKey;
        static const UInt16 functionKeys[] = { kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6, kVK_F7, kVK_F8, kVK_F9, kVK_F10,
                                               kVK_F11, kVK_F12, kVK_F13, kVK_F14, kVK_F15, kVK_F16, kVK_F17, kVK_F18, kVK_F19, kVK_F20 };
        int fNumber = 0;
        for (int i = 0; i < 20; ++i)
            if (e.keyCode == functionKeys[i])
                fNumber = i + 1;
        if (mods == 0 && fNumber == 0)
            return nil; // needs a modifier, so it does not get in the way while typing
        const UInt32 oldCode = settings.hotkeyCode, oldMods = settings.hotkeyModifiers;
        NSString* oldName = settings.hotkeyKeyName;
        settings.hotkeyCode = e.keyCode;
        settings.hotkeyModifiers = mods;
        settings.hotkeyKeyName = fNumber > 0 ? [NSString stringWithFormat:@"F%d", fNumber]
                                             : (e.charactersIgnoringModifiers.uppercaseString.length > 0 ? e.charactersIgnoringModifiers.uppercaseString
                                                                                                          : [NSString stringWithFormat:@"Key %d", e.keyCode]);
        [self registerHotkey];
        if (! self->hotkeyOk)
        {
            settings.hotkeyCode = oldCode; // taken: keep the previous one
            settings.hotkeyModifiers = oldMods;
            settings.hotkeyKeyName = oldName;
            [self registerHotkey];
            self->hotkeyOk = NO;
        }
        saveSettings();
        [self finishRecording];
        return nil;
    }];
    [self updateSettings];
}

- (void) finishRecording
{
    if (keyMonitor != nil)
    {
        [NSEvent removeMonitor:keyMonitor];
        keyMonitor = nil;
    }
    if (hotkeyRef == nullptr)
        [self registerHotkey];
    [self updateSettings];
}

- (void) applicationWillTerminate:(NSNotification*)n { [tap stop]; }
@end

static OSStatus hotkeyHandler (EventHandlerCallRef, EventRef, void*)
{
    [app toggleOverlay];
    return noErr;
}

int main (int argc, const char* argv[])
{
    @autoreleasepool
    {
        for (auto& p : peaks)
            p = 0.0f;
        NSApplication* application = NSApplication.sharedApplication;
        application.activationPolicy = NSApplicationActivationPolicyAccessory; // menu bar only, no Dock icon
        AppDelegate* delegate = [[AppDelegate alloc] init];
        application.delegate = delegate;
        [application run];
    }
    return 0;
}
