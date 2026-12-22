#define NS_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#include "apple.hpp"
#include <OpenGL/OpenGL.h>
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/gl.h>
#include <CoreVideo/CoreVideo.h>
#include <atomic>

enum class State { Idle, Pending, Ready };
std::atomic<State> state{ State::Idle };
CA::MetalLayer* g_layer;
Object g_panel, g_game;
bool g_visible = true;
MTL::CommandQueue* g_queue;
NS::SharedPtr<MTL::CommandBuffer> g_previous;
NS::SharedPtr<MTL::Texture> g_texture;
void (*g_original)(Object, Selector);

GLuint g_gl_texture, g_fbo;

bool attach_surface(IOSurfaceRef surface, int width, int height) {
    glDeleteTextures(1, &g_gl_texture);
    glDeleteFramebuffersEXT(1, &g_fbo);
    g_fbo = 0;
    GLint binding;
    glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &binding);
    glGenTextures(1, &g_gl_texture);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, g_gl_texture);
    auto error = CGLTexImageIOSurface2D(CGLGetCurrentContext(), GL_TEXTURE_RECTANGLE_ARB, GL_RGBA, width, height,
        GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, surface, 0);
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, binding);
    if (error) return false;

    glGenFramebuffersEXT(1, &g_fbo);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, g_fbo);
    glFramebufferTexture2DEXT(
        GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, g_gl_texture, 0);
    bool ok = glCheckFramebufferStatusEXT(GL_DRAW_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
    return ok;
}

void copy_frame(int w, int h) {
    bool clip = glIsEnabled(GL_SCISSOR_TEST);
    if (clip) glDisable(GL_SCISSOR_TEST);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, g_fbo);
    glBlitFramebufferEXT(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
    if (clip) glEnable(GL_SCISSOR_TEST);
    glFinish();
}

bool setup(int w, int h) {
    if (g_texture && g_texture->width() == w && g_texture->height() == h) return true;
    const void* keys[] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat };
    const void* values[] = { NS::Number::number(w), NS::Number::number(h), NS::Number::number(4),
        NS::Number::number(static_cast<unsigned>(kCVPixelFormatType_32BGRA)) };
    auto attrs =
        CFDictionaryCreate(nullptr, keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    auto surface = IOSurfaceCreate(attrs);
    CFRelease(attrs);
    if (!surface) return false;
    g_texture = make_texture(g_layer->device(), surface, w, h);
    bool ok = g_texture && attach_surface(surface, w, h);
    CFRelease(surface);
    if (!ok) {
        g_texture.reset();
        return false;
    }
    g_layer->setDrawableSize(CGSizeMake(w, h));
    return true;
}

bool present() {
    GLint v[4], read, draw;
    glGetIntegerv(GL_VIEWPORT, v);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING_EXT, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_EXT, &draw);
    int w = v[2], h = v[3];
    if (w <= 0 || h <= 0 || read || draw) return false;
    if (g_previous) g_previous->waitUntilCompleted();
    if (!setup(w, h)) return false;
    auto frame = g_layer->nextDrawable();
    if (!frame || frame->texture()->width() != w || frame->texture()->height() != h) return false;
    copy_frame(w, h);
    auto cmd = blit(g_queue, g_texture.get(), frame);
    if (!cmd) return false;
    cmd->commit();
    g_previous = NS::RetainPtr(cmd);
    return true;
}

Object hit_test(Object, Selector, CGPoint) {
    return nullptr;
}
void tick(Object, Selector, Object) {}

void prepare(void* context) {
    auto ctx = static_cast<Object>(context);
    auto view = call(ctx, "view");
    auto window = call(view, "window");
    auto bounds = call<CGRect>(view, "bounds");
    if (!window || bounds.size.width < 200) {
        call<void>(ctx, "release");
        state = State::Idle;
        return;
    }
    if (call<long>(call(window, "screen"), "maximumFramesPerSecond") < FPS) {
        call<void>(ctx, "release");
        return;
    }
    auto device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!device) return call<void>(ctx, "release");
    g_game = ctx;
    g_queue = device->newCommandQueue();
    if (!g_queue) return;
    g_layer = CA::MetalLayer::layer()->retain();
    g_layer->setDevice(device.get());
    g_layer->setFramebufferOnly(false);
    g_layer->setDisplaySyncEnabled(true);
    call<void>(g_layer, "setOpaque:", true);

    g_panel = make_view("NSView", "Decks120FPSPanel", bounds, [](Class cls) {
        add_method(cls, "hitTest:", hit_test, "@@:{CGPoint=dd}");
        add_method(cls, "tick:", tick, "v@:@");
    });
    if (!g_panel) return;
    call<void>(g_panel, "setLayer:", g_layer);
    call<void>(g_panel, "setWantsLayer:", true);
    call<void>(view, "addSubview:", g_panel);
    auto link = call(g_panel, "displayLinkWithTarget:selector:", g_panel, sel_registerName("tick:"));
    request_rate(link);
    call<void>(link, "addToRunLoop:forMode:", call(type("NSRunLoop"), "mainRunLoop"), kCFRunLoopCommonModes);
    state = State::Ready;
}

void swap(Object ctx, Selector sel) {
    if (state == State::Ready && ctx == g_game && CGLGetCurrentContext() == call<CGLContextObj>(ctx, "CGLContextObj")) {
        bool shown = present();
        if (g_visible != shown) {
            g_visible = shown;
            dispatch_async_f(dispatch_get_main_queue(), shown ? g_panel : nullptr,
                [](void* panel) { call<void>(g_panel, "setHidden:", !panel); });
        }
        if (shown) return;
    }
    g_original(ctx, sel);
    auto idle = State::Idle;
    if (state.compare_exchange_strong(idle, State::Pending))
        dispatch_async_f(dispatch_get_main_queue(), call(ctx, "retain"), prepare);
}

__attribute__((constructor)) void load() {
    g_original = hook(type("NSOpenGLContext"), "flushBuffer", swap, "v16@0:8");
}
