#include "apple.hpp"
#include <algorithm>

extern "C" NS::String* const UIApplicationDidBecomeActiveNotification;
extern "C" NS::String* const UIApplicationWillResignActiveNotification;

void begin_draw();
void end_draw();
void install_presenter();
void set_active(bool active);
Weak g_owner, g_link;
Selector g_selector;
void (*g_draw)(Object, Selector, Object);
Ivar g_link_slot;
ptrdiff_t g_last_time;

dispatch_source_t g_timer;
double g_last, g_heartbeat;
bool g_drawing, g_first;

bool active() {
    return call<long>(call(type("UIApplication"), "sharedApplication"), "applicationState") == 0;
}

bool eligible() {
    auto process = NS::ProcessInfo::processInfo();
    return active() && !process->isLowPowerModeEnabled() &&
        process->thermalState() < NS::ProcessInfoThermalStateSerious;
}

bool link_active() {
    auto owner = g_owner.get(), link = g_link.get();
    return owner && link && !call<bool>(link, "isPaused") && object_getIvar(owner, g_link_slot) == link;
}

void reset_clock() {
    if (g_timer) {
        dispatch_source_cancel(g_timer);
        dispatch_release(g_timer);
        g_timer = nullptr;
    }
    g_last = 0;
}

void draw(double now, Object sender = nullptr) {
    double dt = g_timer ? now - g_last : 0;
    if (g_timer && dt < 1.0 / 160) return;
    auto pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    auto owner = g_owner.get(), link = g_link.get();
    if (!owner || !link) return;
    g_first = !g_last;
    g_last = now;
    g_drawing = true;
    begin_draw();
    double base = call<double>(link, "timestamp") - std::min(dt, 0.1);
    if (dt && base > 0) std::memcpy(reinterpret_cast<char*>(owner) + g_last_time, &base, sizeof(base));
    g_draw(owner, g_selector, sender ? sender : link);
    end_draw();
    g_drawing = false;
}

void tick(void*) {
    if (!g_timer || g_drawing) return;
    double now = CACurrentMediaTime();
    if (now - g_heartbeat > 0.12 || !link_active() || !eligible()) return reset_clock();
    draw(now);
}

void start_timer() {
    g_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, DISPATCH_TIMER_STRICT, dispatch_get_main_queue());
    if (!g_timer) return;
    g_heartbeat = CACurrentMediaTime();
    double delay = std::max(0.0, g_last + 1.0 / FPS - g_heartbeat);
    auto deadline = dispatch_time(DISPATCH_TIME_NOW, delay * NSEC_PER_SEC);
    dispatch_source_set_timer(g_timer, deadline, NSEC_PER_SEC / FPS, 100000);
    dispatch_source_set_event_handler_f(g_timer, tick);
    dispatch_resume(g_timer);
}

void display(Object caller, Selector sel, Object sender) {
    auto link = object_getIvar(caller, g_link_slot);
    if (!pthread_main_np() || !call<bool>(link, "isKindOfClass:", type("CADisplayLink")))
        return g_draw(caller, sel, sender);
    if (g_link.get() != link || g_owner.get() != caller) {
        reset_clock();
        g_owner.set(caller);
        g_link.set(link);
        g_selector = sel;
    }
    if (g_drawing) return;
    g_heartbeat = CACurrentMediaTime();
    if (g_timer) {
        if (g_first && g_heartbeat - g_last >= 1.0 / 140) draw(g_heartbeat, sender);
        return;
    }
    bool start = eligible();
    if (start) {
        request_rate(link);
        install_presenter();
    }
    draw(g_heartbeat, sender);
    if (start && g_last && link_active()) start_timer();
}
void install(void*) {
    auto screen = call(type("UIScreen"), "mainScreen");
    if (call<long>(screen, "maximumFramesPerSecond") < FPS) return;
    auto director = type("CCDirectorCaller");
    g_link_slot = class_getInstanceVariable(director, "displayLink");
    auto stamp = class_getInstanceVariable(director, "_lastTime");
    if (!g_link_slot || ivar_getTypeEncoding(g_link_slot)[0] != '@') return;
    if (!stamp || strcmp(ivar_getTypeEncoding(stamp), "d")) return;
    g_last_time = ivar_getOffset(stamp);
    g_draw = hook(director, "doCaller:", display, "v24@0:8@16");
    if (!g_draw) return;

    for (auto name : { UIApplicationWillResignActiveNotification, UIApplicationDidBecomeActiveNotification }) {
        NS::ObserverFunction changed = [name](NS::Notification*) {
            set_active(name == UIApplicationDidBecomeActiveNotification);
            reset_clock();
        };
        NS::NotificationCenter::defaultCenter()->addObserver(name, nullptr, nullptr, changed);
    }
}

__attribute__((constructor)) void load() {
    dispatch_async_f(dispatch_get_main_queue(), nullptr, install);
}
