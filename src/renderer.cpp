#define NS_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION
#include "apple.hpp"
#include <CoreVideo/CoreVideo.h>
#include <OpenGLES/ES2/gl.h>
#include <OpenGLES/ES2/glext.h>
#include <atomic>
#include <queue>
#include <utility>

bool active();

struct Target {
    unsigned fbo = 0, color = 0;
    int width = 0, height = 0;
    bool operator==(const Target&) const = default;
};

Target target;
std::atomic_bool failed{}, suspended{}, presented{};

CVOpenGLESTextureCacheRef g_cache;
Object g_context, g_view;
CA::MetalLayer* g_layer;
MTL::CommandQueue* g_queue;
dispatch_queue_t g_worker;
void (*g_swap)(Object, Selector);

struct Surface;
std::queue<std::pair<Surface*, GLsync>> g_pending;
Surface* g_active;
std::atomic<Surface*> g_latest{};
bool g_skip = false;

double g_progress;
bool g_scheduled;

struct Surface {
    std::atomic_bool busy{};
    CVPixelBufferRef pixels = nullptr;
    CVOpenGLESTextureRef gl = nullptr;
    NS::SharedPtr<MTL::Texture> metal;

    void reset() {
        if (gl) CFRelease(gl);
        metal.reset();
        if (pixels) CFRelease(pixels);
        pixels = nullptr;
        gl = nullptr;
    }
};

Surface g_surfaces[4];

bool create_surface(Surface& s, int w, int h) {
    const void* keys[] = { kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferMetalCompatibilityKey,
        kCVPixelBufferOpenGLESCompatibilityKey };
    const void* values[] = { NS::Dictionary::dictionary(), kCFBooleanTrue, kCFBooleanTrue };
    auto attrs =
        CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    auto result = CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_32BGRA, attrs, &s.pixels);
    CFRelease(attrs);
    if (result) return false;
    if (CVOpenGLESTextureCacheCreateTextureFromImage(
            nullptr, g_cache, s.pixels, nullptr, GL_TEXTURE_2D, GL_RGBA, w, h, GL_BGRA, GL_UNSIGNED_BYTE, 0, &s.gl))
        return false;
    auto surface = CVPixelBufferGetIOSurface(s.pixels);
    if (!surface) return false;
    s.metal = make_texture(g_layer->device(), surface, w, h);
    return s.metal.get() != nullptr;
}

GLuint texture_for(Surface& s, int w, int h) {
    if (s.pixels && CVPixelBufferGetWidth(s.pixels) == w && CVPixelBufferGetHeight(s.pixels) == h)
        return CVOpenGLESTextureGetName(s.gl);

    s.reset();
    GLint binding;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    if (!create_surface(s, w, h)) {
        glBindTexture(GL_TEXTURE_2D, binding);
        s.reset();
        return 0;
    }
    GLuint name = CVOpenGLESTextureGetName(s.gl);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, binding);
    return name;
}

Class layer_class(Object, Selector) {
    return type("CAMetalLayer");
}

bool prepare(Object view) {
    g_context = call<Object>(call(type("EAGLContext"), "currentContext"), "retain");
    auto device = NS::TransferPtr(MTL::CreateSystemDefaultDevice());
    if (!device || CVOpenGLESTextureCacheCreate(nullptr, nullptr, g_context, nullptr, &g_cache)) return false;
    g_queue = device->newCommandQueue();
    if (!g_queue) return false;

    g_view = make_view("UIView", "Decks120FPSView", call<CGRect>(view, "bounds"), [](Class cls) {
        add_method(object_getClass(reinterpret_cast<Object>(cls)), "layerClass", layer_class, "#@:");
    });
    if (!g_view) return false;
    call<void>(g_view, "setUserInteractionEnabled:", false);
    call<void>(g_view, "setHidden:", true);
    call<void>(g_view, "setTransform:", CGAffineTransformMakeScale(1, -1));
    call<void>(g_view, "setBackgroundColor:", call(type("UIColor"), "blackColor"));
    call<void>(g_view, "setOpaque:", true);
    g_layer = call<CA::MetalLayer*>(g_view, "layer");
    g_layer->setDevice(device.get());
    call<void>(g_layer, "setOpaque:", true);
    g_layer->setFramebufferOnly(false);
    auto attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    attr = dispatch_queue_attr_make_with_autorelease_frequency(attr, DISPATCH_AUTORELEASE_FREQUENCY_WORK_ITEM);
    g_worker = dispatch_queue_create("decks.120fps.present", attr);
    call<void>(view, "insertSubview:atIndex:", g_view, 0L);
    return true;
}

void submit(void*) {
    auto frame = suspended ? nullptr : g_layer->nextDrawable();
    auto slot = g_latest.exchange(nullptr);
    if (!slot) return;
    auto src = slot->metal.get();
    if (!frame || suspended || frame->texture()->width() != src->width() ||
        frame->texture()->height() != src->height()) {
        slot->busy = false;
        return;
    }
    auto cmd = blit(g_queue, src, frame);
    if (!cmd) {
        failed = true;
        slot->busy = false;
        return;
    }
    frame->addPresentedHandler(MTL::DrawablePresentedHandlerFunction([](MTL::Drawable* d) {
        if (d->presentedTime() > 0) presented = true;
    }));
    cmd->addCompletedHandler(MTL::HandlerFunction([slot](MTL::CommandBuffer* buffer) {
        if (buffer->status() == MTL::CommandBufferStatusError) failed = true;
        slot->busy = false;
    }));
    cmd->commit();
}

bool current_context() {
    return g_context && call(type("EAGLContext"), "currentContext") == g_context;
}
GLuint attachment(GLenum field) {
    GLint value = 0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, field, &value);
    return value;
}

bool attached(GLenum type, GLuint name) {
    return attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) == type &&
        attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME) == name;
}

GLuint bound_framebuffer() {
    GLint value = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &value);
    return value;
}

Target current_target() {
    Target next;
    next.fbo = bound_framebuffer();
    if (!next.fbo || attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) != GL_RENDERBUFFER) return {};
    GLint samples, old;
    glGetIntegerv(GL_SAMPLES, &samples);
    if (samples > 1) return {};
    next.color = attachment(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
    if (!next.color) return {};

    glGetIntegerv(GL_RENDERBUFFER_BINDING, &old);
    glBindRenderbuffer(GL_RENDERBUFFER, next.color);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &next.width);
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &next.height);
    glBindRenderbuffer(GL_RENDERBUFFER, old);
    return next;
}

bool poll_frames() {
    while (!g_pending.empty() && !failed && !suspended) {
        auto [slot, fence] = g_pending.front();
        auto status = glClientWaitSyncAPPLE(fence, 0, 0);
        if (status == GL_TIMEOUT_EXPIRED_APPLE) return true;
        glDeleteSyncAPPLE(fence);
        g_pending.pop();
        if (status == GL_WAIT_FAILED_APPLE) {
            failed = true;
            return false;
        }
        auto old = g_latest.exchange(slot);
        if (old) old->busy = false;
        else dispatch_async_f(g_worker, nullptr, submit);
    }
    return false;
}

void drain(void*) {
    g_scheduled = current_context() && poll_frames();
    if (!g_scheduled) return;
    auto next = dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC);
    dispatch_after_f(next, dispatch_get_main_queue(), nullptr, drain);
}

void set_active(bool active) {
    suspended = !active;
    g_progress = 0;
}

void restore_color() {
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, target.color);
}

void clear_color(bool alpha_only) {
    GLfloat color[4];
    GLboolean mask[4];
    bool clipped = glIsEnabled(GL_SCISSOR_TEST);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, color);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    if (clipped) glDisable(GL_SCISSOR_TEST);
    glColorMask(!alpha_only, !alpha_only, !alpha_only, true);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(color[0], color[1], color[2], color[3]);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    if (clipped) glEnable(GL_SCISSOR_TEST);
}

void begin_draw() {
    if (failed || suspended || !call(g_view, "window") || !current_context()) return;
    double now = CACurrentMediaTime();
    if (!g_progress || presented.exchange(false)) g_progress = now;
    if (now - g_progress > 0.75) {
        failed = true;
        return;
    }
    poll_frames();
    if (failed || !target.fbo || bound_framebuffer() != target.fbo || !attached(GL_RENDERBUFFER, target.color)) return;

    for (auto& slot : g_surfaces) {
        if (slot.busy.exchange(true)) continue;
        auto texture = texture_for(slot, target.width, target.height);
        if (texture) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        if (!texture || glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
            !attached(GL_TEXTURE, texture)) {
            restore_color();
            slot.busy = false;
            failed = true;
            return;
        }
        clear_color(false);
        g_active = &slot;
        return;
    }
    g_skip = true;
}

bool finish_frame(bool display) {
    if (std::exchange(g_skip, false)) {
        glFlush();
        return display;
    }
    auto slot = std::exchange(g_active, nullptr);
    if (!slot) return false;

    auto bound = bound_framebuffer();
    if (bound != target.fbo) glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    bool ours = attached(GL_TEXTURE, CVOpenGLESTextureGetName(slot->gl));
    bool present = display && ours && bound == target.fbo;
    if (present) clear_color(true);
    if (ours) restore_color();
    if (bound != target.fbo) glBindFramebuffer(GL_FRAMEBUFFER, bound);

    if (!present) {
        slot->busy = false;
        return false;
    }
    auto fence = glFenceSyncAPPLE(GL_SYNC_GPU_COMMANDS_COMPLETE_APPLE, 0);
    glFlush();
    if (!fence) {
        failed = true;
        return false;
    }
    g_pending.emplace(slot, fence);
    return true;
}

void end_draw() {
    if (current_context()) finish_frame(false);
}

void resize(Object view) {
    auto next = current_target();
    if (!next.width || !next.height || next == target) return;
    if (!g_view && !prepare(view)) failed = true;
    if (call(g_view, "superview") != view || !current_context()) return;
    target = next;
    g_layer->setDrawableSize(CGSizeMake(next.width, next.height));
}

void swap(Object view, Selector sel) {
    bool ready = !failed && !suspended && pthread_main_np() && call(view, "window") &&
        call(type("EAGLContext"), "currentContext") && active();
    if (ready && current_context() && finish_frame(true)) {
        if (call<bool>(g_view, "isHidden")) call<void>(g_view, "setHidden:", false);
        if (!g_scheduled) drain(nullptr);
        return;
    }
    g_progress = 0;
    if (g_view && !call<bool>(g_view, "isHidden")) call<void>(g_view, "setHidden:", true);
    if (ready && !failed) resize(view);
    g_swap(view, sel);
}

void install_presenter() {
    auto view = type("EAGLView");
    if (!g_swap && call<bool>(view, "isSubclassOfClass:", type("UIView")))
        g_swap = hook(view, "swapBuffers", swap, "v16@0:8");
}
