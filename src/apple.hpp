#pragma once
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <QuartzCore/CAFrameRateRange.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <cstring>

constexpr int FPS = 120;
using Object = id;
using Selector = SEL;

template <class R = Object, class... Args> R call(void* object, const char* name, Args... args) {
    auto send = reinterpret_cast<R (*)(void*, SEL, Args...)>(objc_msgSend);
    return send(object, sel_registerName(name), args...);
}

inline Class type(const char* name) {
    return objc_lookUpClass(name);
}

template <class Fn> Fn hook(Class cls, const char* name, Fn replacement, const char* signature) {
    auto method = class_getInstanceMethod(cls, sel_registerName(name));
    if (!method || strcmp(method_getTypeEncoding(method), signature)) return nullptr;
    return reinterpret_cast<Fn>(method_setImplementation(method, reinterpret_cast<IMP>(replacement)));
}

template <class Fn> void add_method(Class cls, const char* name, Fn fn, const char* signature) {
    class_addMethod(cls, sel_registerName(name), reinterpret_cast<IMP>(fn), signature);
}

template <class Configure> Object make_view(const char* parent, const char* name, CGRect bounds, Configure configure) {
    auto cls = objc_allocateClassPair(type(parent), name, 0);
    if (!cls) return nullptr;
    configure(cls);
    objc_registerClassPair(cls);
    auto view = call(call(cls, "alloc"), "initWithFrame:", bounds);
    constexpr auto flexible_width = 2UL, flexible_height = 16UL;
    call<void>(view, "setAutoresizingMask:", flexible_width | flexible_height);
    return view;
}

struct Weak {
    Object value{};
    Object get() { return objc_loadWeak(&value); }
    void set(Object obj) { objc_storeWeak(&value, obj); }
};

inline void request_rate(Object link) {
    call<void>(link, "setPreferredFrameRateRange:", CAFrameRateRangeMake(FPS, FPS, FPS));
}

inline NS::SharedPtr<MTL::Texture> make_texture(MTL::Device* device, IOSurfaceRef surface, int w, int h) {
    auto desc = MTL::TextureDescriptor::texture2DDescriptor(MTL::PixelFormatBGRA8Unorm, w, h, false);
    desc->setStorageMode(MTL::StorageModeShared);
    return NS::TransferPtr(device->newTexture(desc, surface, 0));
}

inline MTL::CommandBuffer* blit(MTL::CommandQueue* queue, MTL::Texture* src, CA::MetalDrawable* frame) {
    auto cmd = queue->commandBuffer();
    if (!cmd) return nullptr;
    auto encoder = cmd->blitCommandEncoder();
    if (!encoder) return nullptr;
    encoder->copyFromTexture(src, frame->texture());
    encoder->endEncoding();
    cmd->presentDrawable(frame);
    return cmd;
}
