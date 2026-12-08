/*
 * Genesis Render - macOS camera capture (AVFoundation).
 */
#include "vision/camera_capture_private.hpp"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            struct MacCamera
            {
                AVCaptureSession *session = nil;
                AVCaptureDeviceInput *input = nil;
                AVCaptureVideoDataOutput *output = nil;
                id delegate = nil;
                dispatch_queue_t queue = nullptr;
            };
        } // namespace
    } // namespace Vision
} // namespace Genesis

using Genesis::Vision::CameraCapture;
using Genesis::Vision::CameraConfig;
using Genesis::Vision::CameraDevice;

@interface GenesisCameraDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
{
    std::vector<uint8_t> _rgba;
}
@property(nonatomic, assign) Genesis::Vision::CameraCapture::Impl *impl;
@end

@implementation GenesisCameraDelegate

- (void)captureOutput:(AVCaptureOutput *)output
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
           fromConnection:(AVCaptureConnection *)connection
{
    (void)output;
    (void)connection;
    Genesis::Vision::CameraCapture::Impl *target = self.impl;
    if (!target) return;

    CVPixelBufferRef pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pixelBuffer) return;
    if (CVPixelBufferGetPixelFormatType(pixelBuffer) != kCVPixelFormatType_32BGRA) return;

    CVPixelBufferLockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
    const uint8_t *base = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(pixelBuffer));
    const size_t width = CVPixelBufferGetWidth(pixelBuffer);
    const size_t height = CVPixelBufferGetHeight(pixelBuffer);
    const size_t stride = CVPixelBufferGetBytesPerRow(pixelBuffer);
    if (base && width > 0 && height > 0)
    {
        _rgba.resize(width * height * 4u);
        for (size_t y = 0; y < height; ++y)
        {
            const uint8_t *src = base + y * stride;
            uint8_t *dst = _rgba.data() + y * width * 4u;
            for (size_t x = 0; x < width; ++x)
            {
                dst[x * 4u + 0] = src[x * 4u + 2];
                dst[x * 4u + 1] = src[x * 4u + 1];
                dst[x * 4u + 2] = src[x * 4u + 0];
                dst[x * 4u + 3] = 255;
            }
        }
        const CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
        const double ts = CMTimeGetSeconds(pts);
        Genesis::Vision::cameraPublish(target, _rgba.data(), static_cast<uint32_t>(width),
                                       static_cast<uint32_t>(height),
                                       (std::isfinite(ts) && ts > 0.0) ? ts : 0.0);
    }
    CVPixelBufferUnlockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
}
@end

namespace Genesis
{
    namespace Vision
    {
        std::vector<CameraDevice> cameraPlatformEnumerate()
        {
            std::vector<CameraDevice> devices;
            @autoreleasepool
            {
                NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray arrayWithObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
#if defined(__MAC_14_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_14_0
                if (@available(macOS 14.0, *))
                {
                    [types addObject:AVCaptureDeviceTypeExternal];
                }
                else
#endif
                {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                    [types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
                }

                AVCaptureDeviceDiscoverySession *session =
                    [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                                           mediaType:AVMediaTypeVideo
                                                                            position:AVCaptureDevicePositionUnspecified];
                int index = 0;
                for (AVCaptureDevice *device in session.devices)
                {
                    CameraDevice info;
                    info.index = index++;
                    info.name = device.localizedName ? [device.localizedName UTF8String] : "Camera";
                    devices.push_back(info);
                }
            }
            return devices;
        }

        bool cameraPlatformOpen(CameraCapture::Impl *impl, int device_index, const CameraConfig &config,
                                std::string *error)
        {
            if (const char *disable = std::getenv("GENESIS_DISABLE_CAMERA"))
            {
                if (disable[0] == '1')
                {
                    if (error) *error = "camera disabled via GENESIS_DISABLE_CAMERA=1";
                    return false;
                }
            }

            @autoreleasepool
            {
                if (@available(macOS 10.14, *))
                {
                    const AVAuthorizationStatus status =
                        [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
                    if (status == AVAuthorizationStatusDenied || status == AVAuthorizationStatusRestricted)
                    {
                        if (error)
                            *error = "macOS camera permission denied (System Settings > Privacy & Security > Camera)";
                        return false;
                    }
                    if (status == AVAuthorizationStatusNotDetermined)
                    {
                        if (!config.allow_permission_prompt)
                        {
                            if (error) *error = "camera permission not yet granted (headless non-blocking fallback)";
                            return false;
                        }
                        __block BOOL granted = NO;
                        dispatch_semaphore_t sema = dispatch_semaphore_create(0);
                        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                                                 completionHandler:^(BOOL authorized) {
                                                     granted = authorized;
                                                     dispatch_semaphore_signal(sema);
                                                 }];
                        // Wait up to 15s for interactive user approval; never deadlock forever.
                        const long wait_rc = dispatch_semaphore_wait(
                            sema, dispatch_time(DISPATCH_TIME_NOW, 15LL * NSEC_PER_SEC));
                        if (wait_rc != 0 || !granted)
                        {
                            if (error) *error = "camera permission denied or timed out";
                            return false;
                        }
                    }
                }

                NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray arrayWithObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
#if defined(__MAC_14_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_14_0
                if (@available(macOS 14.0, *))
                {
                    [types addObject:AVCaptureDeviceTypeExternal];
                }
                else
#endif
                {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                    [types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
                }

                AVCaptureDeviceDiscoverySession *discovery =
                    [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                                           mediaType:AVMediaTypeVideo
                                                                            position:AVCaptureDevicePositionUnspecified];
                NSArray<AVCaptureDevice *> *devices = discovery.devices;
                if (devices.count == 0)
                {
                    if (error) *error = "no video camera device detected";
                    return false;
                }
                AVCaptureDevice *device = nil;
                if (device_index >= 0 && static_cast<NSUInteger>(device_index) < devices.count)
                    device = devices[static_cast<NSUInteger>(device_index)];
                else
                    device = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
                if (!device)
                {
                    if (error) *error = "no default camera device found";
                    return false;
                }

                auto *native = new MacCamera();
                native->session = [[AVCaptureSession alloc] init];
                if (config.width >= 1920 || config.height >= 1080)
                {
                    if ([native->session canSetSessionPreset:AVCaptureSessionPreset1920x1080])
                        native->session.sessionPreset = AVCaptureSessionPreset1920x1080;
                }
                else if (config.width >= 1280 || config.height >= 720)
                {
                    if ([native->session canSetSessionPreset:AVCaptureSessionPreset1280x720])
                        native->session.sessionPreset = AVCaptureSessionPreset1280x720;
                }
                else if ([native->session canSetSessionPreset:AVCaptureSessionPreset640x480])
                {
                    native->session.sessionPreset = AVCaptureSessionPreset640x480;
                }

                NSError *err = nil;
                native->input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&err];
                if (!native->input || err)
                {
                    if (error)
                    {
                        *error = std::string("cannot create camera input: ") +
                                 (err ? [[err localizedDescription] UTF8String] : "unknown error");
                    }
                    delete native;
                    return false;
                }
                if (![native->session canAddInput:native->input])
                {
                    if (error) *error = "camera input rejected by AVCaptureSession";
                    delete native;
                    return false;
                }
                [native->session addInput:native->input];

                native->output = [[AVCaptureVideoDataOutput alloc] init];
                native->output.videoSettings = @{
                    (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)
                };
                native->output.alwaysDiscardsLateVideoFrames = YES;

                // Fresh delegate & serial queue on every open guarantees clean Stop->Start re-open!
                GenesisCameraDelegate *delegate = [[GenesisCameraDelegate alloc] init];
                delegate.impl = impl;

                native->queue = dispatch_queue_create("genesis.vision.camera.capture", DISPATCH_QUEUE_SERIAL);
                [native->output setSampleBufferDelegate:delegate queue:native->queue];
                if (![native->session canAddOutput:native->output])
                {
                    if (error) *error = "camera output rejected by AVCaptureSession";
                    delete native;
                    return false;
                }
                [native->session addOutput:native->output];
                native->delegate = delegate;

                NSError *lockErr = nil;
                if ([device lockForConfiguration:&lockErr])
                {
                    const double fps = config.fps > 0 ? static_cast<double>(config.fps) : 30.0;
                    device.activeVideoMinFrameDuration = CMTimeMake(1, static_cast<int32_t>(std::max(1.0, fps)));
                    device.activeVideoMaxFrameDuration = CMTimeMake(1, static_cast<int32_t>(std::max(1.0, fps)));
                    [device unlockForConfiguration];
                }

                impl->native = native;
                {
                    std::lock_guard<std::mutex> lock(impl->mutex);
                    impl->name = device.localizedName ? [device.localizedName UTF8String] : "Mac Camera";
                }
                [native->session startRunning];
                return true;
            }
        }

        void cameraPlatformClose(CameraCapture::Impl *impl)
        {
            if (!impl || !impl->native) return;
            auto *native = static_cast<MacCamera *>(impl->native);
            @autoreleasepool
            {
                if (native->delegate)
                {
                    static_cast<GenesisCameraDelegate *>(native->delegate).impl = nullptr;
                }
                if (native->output)
                    [native->output setSampleBufferDelegate:nil queue:nil];
                if (native->session && [native->session isRunning])
                    [native->session stopRunning];
                if (native->queue)
                {
                    dispatch_sync(native->queue, ^{});
                }
                if (native->session)
                {
                    if (native->input) [native->session removeInput:native->input];
                    if (native->output) [native->session removeOutput:native->output];
                }
                native->delegate = nil;
                native->output = nil;
                native->input = nil;
                native->session = nil;
                native->queue = nullptr;
            }
            delete native;
            impl->native = nullptr;
        }

    } // namespace Vision
} // namespace Genesis
