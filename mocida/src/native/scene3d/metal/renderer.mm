#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <dispatch/dispatch.h>
#include "../backend.hpp"

namespace mocida3d {
namespace {
constexpr unsigned char meshLibrary[] = {
#include "mesh_metal.inc"
};
constexpr MTLPixelFormat colorFormat = MTLPixelFormatRGBA8Unorm;
constexpr MTLPixelFormat windowColorFormat = MTLPixelFormatBGRA8Unorm;
constexpr MTLPixelFormat depthFormat = MTLPixelFormatDepth32Float;
static_assert(offsetof(UINative3DVertex, r) == 12 && offsetof(UINative3DVertex, u) == 24,
              "Update Metal's packed mesh layout");
static_assert(sizeof(DrawUniforms) == 112, "Update Metal's draw uniform layout");

[[noreturn]] void fail(const char* operation, NSError* error = nil) {
    std::string message = "Metal: ";
    message += operation;
    const char* detail = error.localizedDescription.UTF8String;
    if (detail) message += std::string(": ") + detail;
    throw std::runtime_error(message);
}

class MetalBackend final : public Backend {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLFunction> vertex = nil, fragment = nil;
    id<MTLDepthStencilState> depthState = nil, blendDepthState = nil;
    id<MTLRenderPipelineState> pipelines[2][3]{}, windowPipelines[2][3]{};
    id<MTLBuffer> geometry = nil, readback = nil;
    id<MTLTexture> albedo = nil, color = nil;
    MTLRenderPassDescriptor* pass = nil;
    CAMetalLayer* layer = nil;
    MTLRenderPassDescriptor* windowPass = nil;
    id<MTLCommandBuffer> pending[2]{};
    uint32_t windowWidth = 0, windowHeight = 0;
    bool meshUsedByWindow = false;
    const uint8_t* mapped = nullptr;
    NSUInteger indexOffset = 0, indexCount = 0, pitch = 0;
    uint32_t samples = 1;
    bool appleGPU = false;
    ReadbackReuse cache;

    id<MTLRenderPipelineState> pipeline(uint32_t count, bool window, bool blend = false) {
        const auto slot = sampleSlot(count);
        auto& states = window ? windowPipelines[blend] : pipelines[blend];
        if (states[slot]) return states[slot];
        MTLRenderPipelineDescriptor* state = [MTLRenderPipelineDescriptor new];
        state.vertexFunction = vertex;
        state.fragmentFunction = fragment;
        auto attachment = state.colorAttachments[0];
        attachment.pixelFormat = window ? windowColorFormat : colorFormat;
        if (blend) {
            attachment.blendingEnabled = YES;
            attachment.rgbBlendOperation = MTLBlendOperationAdd;
            attachment.alphaBlendOperation = MTLBlendOperationAdd;
            attachment.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            attachment.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            attachment.sourceAlphaBlendFactor = MTLBlendFactorOne;
            attachment.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
        state.depthAttachmentPixelFormat = depthFormat;
        state.rasterSampleCount = count;
        NSError* error = nil;
        states[slot] = [device newRenderPipelineStateWithDescriptor:state error:&error];
        if (!states[slot]) fail("creating mesh pipeline", error);
        return states[slot];
    }

    id<MTLTexture> target(const Frame& frame, MTLPixelFormat format, uint32_t count) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                     width:frame.width height:frame.height mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget;
        desc.storageMode = MTLStorageModePrivate;
        if (count > 1) {
            desc.textureType = MTLTextureType2DMultisample;
            desc.sampleCount = count;
        }
        // Only depth and the discarded MSAA samples can stay on the tile.
        // The single-sample color must survive the pass for the blit.
        if (@available(macOS 11.0, *)) {
            if (appleGPU && (format == depthFormat || count > 1))
                desc.storageMode = MTLStorageModeMemoryless;
        }
        auto texture = [device newTextureWithDescriptor:desc];
        if (!texture) fail("allocating render target");
        return texture;
    }

    MTLRenderPassDescriptor* makePass(const Frame& frame, MTLPixelFormat format) {
        auto descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        auto attachment = descriptor.colorAttachments[0];
        attachment.loadAction = MTLLoadActionClear;
        if (samples > 1) {
            attachment.texture = target(frame, format, samples);
            attachment.storeAction = MTLStoreActionMultisampleResolve;
        } else {
            attachment.storeAction = MTLStoreActionStore;
        }
        descriptor.depthAttachment.texture = target(frame, depthFormat, samples);
        descriptor.depthAttachment.loadAction = MTLLoadActionClear;
        descriptor.depthAttachment.clearDepth = 1.0;
        descriptor.depthAttachment.storeAction = MTLStoreActionDontCare;
        return descriptor;
    }

    void setColorTarget(MTLRenderPassDescriptor* descriptor, id<MTLTexture> texture) {
        auto attachment = descriptor.colorAttachments[0];
        if (samples > 1) attachment.resolveTexture = texture;
        else attachment.texture = texture;
    }

    void ensurePass(const Frame& frame) {
        if (!color || color.width != frame.width || color.height != frame.height) {
            pass = nil;
            color = target(frame, colorFormat, 1);
            pitch = (NSUInteger(frame.width) * 4 + 255) & ~NSUInteger(255);
            const NSUInteger size = pitch * frame.height;
            readback = [device newBufferWithLength:size options:MTLResourceStorageModeShared];
            if (!readback) fail("allocating readback buffer");
            mapped = static_cast<const uint8_t*>(readback.contents);
            if (!mapped) fail("mapping readback buffer");
        }
        // The pass retains its transient attachments until resize or MSAA
        // change. Moving the camera needs no new descriptors or textures.
        if (!pass) {
            pass = makePass(frame, colorFormat);
            setColorTarget(pass, color);
        }
    }

    void encode(const Frame& frame, id<MTLCommandBuffer> commands,
                MTLRenderPassDescriptor* descriptor, bool window) {
        const auto opaque = pipeline(samples, window);
        // Frame batches are sorted by the common layer; blended draws, if
        // present, form a suffix. Create the second pipeline before encoding.
        const bool needsBlend = frame.drawCount &&
            frame.draws[frame.drawCount - 1].alphaMode == UI_NATIVE_3D_ALPHA_BLEND;
        const auto blended = needsBlend ? pipeline(samples, window, true) : nil;
        descriptor.colorAttachments[0].clearColor = MTLClearColorMake(
            frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
        auto encoder = [commands renderCommandEncoderWithDescriptor:descriptor];
        if (!encoder) fail("creating render encoder");
        [encoder setRenderPipelineState:opaque];
        [encoder setDepthStencilState:depthState];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setVertexBuffer:geometry offset:0 atIndex:0];
        [encoder setFragmentTexture:albedo atIndex:0];

        bool blending = false;
        const auto encodeDraw = [&](const UINative3DDraw* draw) {
            const bool blend = draw && draw->alphaMode == UI_NATIVE_3D_ALPHA_BLEND;
            if (blend != blending) {
                [encoder setRenderPipelineState:(blend ? blended : opaque)];
                [encoder setDepthStencilState:(blend ? blendDepthState : depthState)];
                blending = blend;
            }
            const auto uniforms = makeDrawUniforms(frame, draw);
            [encoder setVertexBytes:&uniforms length:sizeof(uniforms) atIndex:1];
            [encoder setFragmentBytes:&uniforms length:sizeof(uniforms) atIndex:1];
            const NSUInteger count = draw ? draw->indexCount : indexCount;
            const NSUInteger offset = indexOffset + (draw ? NSUInteger(draw->firstIndex) * sizeof(uint32_t) : 0);
            [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:count
                     indexType:MTLIndexTypeUInt32 indexBuffer:geometry indexBufferOffset:offset];
        };
        if (!frame.drawCount) encodeDraw(nullptr);
        else for (uint32_t i = 0; i < frame.drawCount; ++i) encodeDraw(&frame.draws[i]);
        [encoder endEncoding];
    }

    void reapWindowFrames() {
        for (auto& buffer : pending) {
            if (!buffer) continue;
            const auto status = buffer.status;
            if (status == MTLCommandBufferStatusError) fail("presenting mesh", buffer.error);
            if (status == MTLCommandBufferStatusCompleted) buffer = nil;
        }
    }

    void render(const Frame& frame) {
        ensurePass(frame);
        auto commands = [queue commandBuffer];
        if (!commands) fail("creating command buffer");
        encode(frame, commands, pass, false);
        // Render, hardware resolve and readback are ordered in one submission.
        auto blit = [commands blitCommandEncoder];
        if (!blit) fail("creating readback encoder");
        [blit copyFromTexture:color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
              sourceSize:MTLSizeMake(frame.width, frame.height, 1) toBuffer:readback
              destinationOffset:0 destinationBytesPerRow:pitch destinationBytesPerImage:0];
        [blit endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted)
            fail("submitting mesh and readback", commands.error);
    }

public:
    MetalBackend() {
        device = MTLCreateSystemDefaultDevice();
        if (!device) fail("no system default device");
        const char* name = device.name.UTF8String;
        adapter = name ? name : "Metal";
        if (@available(macOS 11.0, *))
            appleGPU = [device supportsFamily:MTLGPUFamilyApple1];
        queue = [device newCommandQueue];
        if (!queue) fail("creating command queue");
        auto bytes = dispatch_data_create(meshLibrary, sizeof meshLibrary, nullptr,
                                          DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        if (!bytes) fail("loading embedded mesh library");
        NSError* error = nil;
        auto library = [device newLibraryWithData:bytes error:&error];
        if (!library) fail("loading embedded mesh library", error);
        vertex = [library newFunctionWithName:@"meshVertex"];
        fragment = [library newFunctionWithName:@"meshFragment"];
        if (!vertex || !fragment) fail("looking up mesh shaders");
        auto desc = [MTLDepthStencilDescriptor new];
        desc.depthCompareFunction = MTLCompareFunctionLess;
        desc.depthWriteEnabled = YES;
        depthState = [device newDepthStencilStateWithDescriptor:desc];
        desc.depthWriteEnabled = NO;
        blendDepthState = [device newDepthStencilStateWithDescriptor:desc];
        if (!depthState || !blendDepthState) fail("creating depth states");
    }

    ~MetalBackend() override {
        // The host may immediately reuse its layer in a different context.
        // Retire at most two committed command buffers before giving it back.
        // This waits for GPU work, not Core Animation's display callback.
        @autoreleasepool {
            for (auto& buffer : pending) {
                if (buffer) [buffer waitUntilCompleted];
            }
        }
    }

    void attachWindow(UINative3DWindowKind kind, void* nativeWindow) override {
        @autoreleasepool {
            if (kind != UI_NATIVE_3D_WINDOW_METAL_LAYER || !nativeWindow)
                fail("a CAMetalLayer is required for presentation");
            if (![NSThread isMainThread]) fail("presentation requires the main thread");
            auto candidate = (__bridge CAMetalLayer*)nativeWindow;
            if (![candidate isKindOfClass:[CAMetalLayer class]])
                fail("the native window handle is not a CAMetalLayer");
            (void)pipeline(samples, true);
            layer = candidate;
            layer.device = device;
            layer.pixelFormat = windowColorFormat;
            layer.framebufferOnly = YES;
            layer.presentsWithTransaction = NO;
            layer.allowsNextDrawableTimeout = YES;
        }
    }

    bool present(const Frame& frame) override {
        @autoreleasepool {
            if (!layer || ![NSThread isMainThread]) fail("presentation requires a layer on the main thread");
            reapWindowFrames();
            const unsigned slot = pending[0] ? 1 : 0;
            if (pending[slot]) return false; // Both GPU slots are busy.

            const CGSize size = layer.drawableSize;
            if (size.width != frame.width || size.height != frame.height)
                layer.drawableSize = CGSizeMake(frame.width, frame.height);
            if (!windowPass || windowWidth != frame.width || windowHeight != frame.height) {
                windowPass = makePass(frame, windowColorFormat);
                windowWidth = frame.width;
                windowHeight = frame.height;
            }

            // Acquire late and release local references promptly. Core
            // Animation owns the drawable pool; the command buffer retains
            // what it needs until completion.
            auto drawable = [layer nextDrawable];
            if (!drawable || drawable.texture.width != frame.width ||
                drawable.texture.height != frame.height) return false;
            auto commands = [queue commandBuffer];
            if (!commands) fail("creating window command buffer");
            setColorTarget(windowPass, drawable.texture);
            encode(frame, commands, windowPass, true);
            setColorTarget(windowPass, nil);
            [commands presentDrawable:drawable];
            [commands commit];
            pending[slot] = commands;
            meshUsedByWindow = true;
            return true;
        }
    }

    bool supportsMaterials() const override { return true; }

    bool supportsSampleCount(uint32_t count) const override {
        return count == 1 || ((count == 2 || count == 4) && [device supportsTextureSampleCount:count]);
    }

    void setSampleCount(uint32_t count) override {
        if (samples == count) return;
        @autoreleasepool {
            (void)pipeline(count, layer != nil);
            samples = count;
            pass = nil;
            windowPass = nil;
            cache.invalidate();
        }
    }

    void upload(const UINative3DMesh& mesh) override {
        @autoreleasepool {
            // Offscreen draws have already completed. If an asynchronous
            // window frame still references this exact upload, allocate new
            // storage rather than racing it or stalling the caller.
            reapWindowFrames();
            const bool busy = meshUsedByWindow && (pending[0] || pending[1]);
            indexOffset = NSUInteger(mesh.vertexCount) * sizeof(UINative3DVertex);
            indexCount = mesh.indexCount;
            const NSUInteger size = indexOffset + indexCount * sizeof(uint32_t);
            if (busy || !geometry || geometry.length < size) {
                MTLResourceOptions options = MTLResourceCPUCacheModeWriteCombined;
                if (@available(macOS 10.15, *)) {
                    if (!device.hasUnifiedMemory) options |= MTLResourceStorageModeManaged;
                }
                geometry = [device newBufferWithLength:size options:options];
                if (!geometry) fail("allocating geometry buffer");
            }
            auto* data = static_cast<uint8_t*>(geometry.contents);
            if (!data) fail("mapping geometry buffer");
            std::memcpy(data, mesh.vertices, indexOffset);
            std::memcpy(data + indexOffset, mesh.indices, size - indexOffset);
            if (geometry.storageMode == MTLStorageModeManaged)
                [geometry didModifyRange:NSMakeRange(0, size)];

            if (busy || !albedo || albedo.width != mesh.texWidth || albedo.height != mesh.texHeight) {
                auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:colorFormat
                             width:mesh.texWidth height:mesh.texHeight mipmapped:NO];
                desc.usage = MTLTextureUsageShaderRead;
                desc.storageMode = appleGPU ? MTLStorageModeShared : MTLStorageModeManaged;
                albedo = [device newTextureWithDescriptor:desc];
                if (!albedo) fail("allocating albedo texture");
            }
            // This is always a 2D texture, including the 1x1 white fallback.
            const NSUInteger stride = NSUInteger(mesh.texWidth) * 4;
            [albedo replaceRegion:MTLRegionMake2D(0, 0, mesh.texWidth, mesh.texHeight)
                     mipmapLevel:0 withBytes:mesh.rgba bytesPerRow:stride];
            meshUsedByWindow = false;
            cache.uploaded();
        }
    }

    void draw(const Frame& frame, uint8_t* out) override {
        if (!cache.matches(frame, samples)) {
            @autoreleasepool {
                render(frame);
            }
            cache.remember(frame, samples);
        }
        // The buffer stays mapped; only read it after GPU completion. A cache
        // hit does no Metal work and still fills the caller's current buffer.
        const size_t row = size_t(frame.width) * 4;
        if (pitch == row) {
            std::memcpy(out, mapped, row * frame.height);
        } else {
            for (uint32_t y = 0; y < frame.height; ++y)
                std::memcpy(out + y * row, mapped + y * pitch, row);
        }
    }
};
} // namespace

std::unique_ptr<Backend> createMetal() {
    @autoreleasepool {
        return std::make_unique<MetalBackend>();
    }
}
} // namespace mocida3d
