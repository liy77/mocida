#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include "../backend.hpp"

namespace mocida3d {
namespace {
constexpr unsigned char meshLibrary[] = {
#include "mesh_metal.inc"
};
constexpr MTLPixelFormat colorFormat = MTLPixelFormatRGBA8Unorm;
constexpr MTLPixelFormat depthFormat = MTLPixelFormatDepth32Float;
static_assert(offsetof(UINative3DVertex, r) == 12 && offsetof(UINative3DVertex, u) == 24,
              "Update Metal's packed mesh layout");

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
    id<MTLDepthStencilState> depthState = nil;
    id<MTLRenderPipelineState> pipelines[3]{};
    id<MTLBuffer> geometry = nil, readback = nil;
    id<MTLTexture> albedo = nil, color = nil;
    MTLRenderPassDescriptor* pass = nil;
    const uint8_t* mapped = nullptr;
    NSUInteger indexOffset = 0, indexCount = 0, pitch = 0;
    uint32_t samples = 1;
    bool appleGPU = false;
    ReadbackReuse cache;

    void ensurePipeline(uint32_t count) {
        const auto slot = sampleSlot(count);
        if (pipelines[slot]) return;
        MTLRenderPipelineDescriptor* state = [MTLRenderPipelineDescriptor new];
        state.vertexFunction = vertex;
        state.fragmentFunction = fragment;
        state.colorAttachments[0].pixelFormat = colorFormat;
        state.depthAttachmentPixelFormat = depthFormat;
        state.rasterSampleCount = count;
        NSError* error = nil;
        pipelines[slot] = [device newRenderPipelineStateWithDescriptor:state error:&error];
        if (!pipelines[slot]) fail("creating mesh pipeline", error);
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
        if (pass) return;
        pass = [MTLRenderPassDescriptor renderPassDescriptor];
        auto attachment = pass.colorAttachments[0];
        attachment.loadAction = MTLLoadActionClear;
        if (samples > 1) {
            attachment.texture = target(frame, colorFormat, samples);
            attachment.resolveTexture = color;
            attachment.storeAction = MTLStoreActionMultisampleResolve;
        } else {
            attachment.texture = color;
            attachment.storeAction = MTLStoreActionStore;
        }
        pass.depthAttachment.texture = target(frame, depthFormat, samples);
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.clearDepth = 1.0;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
    }

    void render(const Frame& frame) {
        ensurePass(frame);
        pass.colorAttachments[0].clearColor = MTLClearColorMake(
            frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]);
        auto commands = [queue commandBuffer];
        if (!commands) fail("creating command buffer");
        auto encoder = [commands renderCommandEncoderWithDescriptor:pass];
        if (!encoder) fail("creating render encoder");
        [encoder setRenderPipelineState:pipelines[sampleSlot(samples)]];
        [encoder setDepthStencilState:depthState];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setVertexBuffer:geometry offset:0 atIndex:0];
        [encoder setVertexBytes:frame.rows length:sizeof(frame.rows) atIndex:1];
        [encoder setFragmentTexture:albedo atIndex:0];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:indexCount
                 indexType:MTLIndexTypeUInt32 indexBuffer:geometry indexBufferOffset:indexOffset];
        [encoder endEncoding];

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
        if (!depthState) fail("creating depth state");
        ensurePipeline(samples);
    }

    bool supportsSampleCount(uint32_t count) const override {
        return count == 1 || ((count == 2 || count == 4) && [device supportsTextureSampleCount:count]);
    }

    void setSampleCount(uint32_t count) override {
        if (samples == count) return;
        @autoreleasepool {
            ensurePipeline(count);
            samples = count;
            pass = nil;
            cache.invalidate();
        }
    }

    void upload(const UINative3DMesh& mesh) override {
        @autoreleasepool {
            // Draws complete synchronously: reuse buffers and texture storage
            // without overwriting an in-flight mesh or borrowing caller data.
            indexOffset = NSUInteger(mesh.vertexCount) * sizeof(UINative3DVertex);
            indexCount = mesh.indexCount;
            const NSUInteger size = indexOffset + indexCount * sizeof(uint32_t);
            if (!geometry || geometry.length < size) {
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

            if (!albedo || albedo.width != mesh.texWidth || albedo.height != mesh.texHeight) {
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
