#include "platform/wayland_window.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <xkbcommon/xkbcommon.h>

#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "tearing-control-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ss {

namespace {

void reg_global(void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
    static_cast<WaylandWindow*>(data)->handle_registry_global(reg, name, iface, ver);
}
void reg_global_remove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegistryListener = {reg_global, reg_global_remove};

void wm_ping(void*, xdg_wm_base* base, uint32_t serial) {
    xdg_wm_base_pong(base, serial);
}
const xdg_wm_base_listener kWmBaseListener = {wm_ping};

void xdg_surf_configure(void* data, xdg_surface* surf, uint32_t serial) {
    xdg_surface_ack_configure(surf, serial);
    static_cast<WaylandWindow*>(data)->handle_xdg_surface_configure(serial);
}
const xdg_surface_listener kXdgSurfaceListener = {xdg_surf_configure};

void xdg_top_configure(void* data, xdg_toplevel*, int32_t w, int32_t h, wl_array* states) {
    bool activated = false;
    if (states) {
        const auto* begin = static_cast<const uint32_t*>(states->data);
        const size_t n = states->size / sizeof(uint32_t);
        for (size_t i = 0; i < n; ++i) {
            if (begin[i] == XDG_TOPLEVEL_STATE_ACTIVATED) {
                activated = true;
                break;
            }
        }
    }
    static_cast<WaylandWindow*>(data)->handle_xdg_toplevel_configure(w, h, activated, states != nullptr);
}
void xdg_top_close(void* data, xdg_toplevel*) {
    static_cast<WaylandWindow*>(data)->handle_xdg_toplevel_close();
}
const xdg_toplevel_listener kXdgToplevelListener = {xdg_top_configure, xdg_top_close};

void seat_caps(void* data, wl_seat*, uint32_t caps) {
    static_cast<WaylandWindow*>(data)->handle_seat_capabilities(caps);
}
void seat_name(void*, wl_seat*, const char*) {}
const wl_seat_listener kSeatListener = {seat_caps, seat_name};

void kb_keymap(void* data, wl_keyboard*, uint32_t fmt, int32_t fd, uint32_t size) {
    static_cast<WaylandWindow*>(data)->handle_keyboard_keymap(fmt, fd, size);
}
void kb_enter(void* data, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {
    static_cast<WaylandWindow*>(data)->handle_keyboard_enter();
}
void kb_leave(void* data, wl_keyboard*, uint32_t, wl_surface*) {
    static_cast<WaylandWindow*>(data)->handle_keyboard_leave();
}
void kb_key(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
    static_cast<WaylandWindow*>(data)->handle_keyboard_key(key, state);
}
void kb_mods(void* data, wl_keyboard*, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    static_cast<WaylandWindow*>(data)->handle_keyboard_modifiers(dep, lat, lock, grp);
}
void kb_repeat(void*, wl_keyboard*, int32_t, int32_t) {}
const wl_keyboard_listener kKeyboardListener = {
    kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat};

void ptr_enter(void* data, wl_pointer*, uint32_t serial, wl_surface*, wl_fixed_t sx, wl_fixed_t sy) {
    static_cast<WaylandWindow*>(data)->handle_pointer_enter(
        serial, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}
void ptr_leave(void* data, wl_pointer*, uint32_t, wl_surface*) {
    static_cast<WaylandWindow*>(data)->handle_pointer_leave();
}
void ptr_motion(void* data, wl_pointer*, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
    static_cast<WaylandWindow*>(data)->handle_pointer_motion(
        wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}
void ptr_button(void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
    static_cast<WaylandWindow*>(data)->handle_pointer_button(serial, button, state);
}
void ptr_axis(void* data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t value) {
    static_cast<WaylandWindow*>(data)->handle_pointer_axis(axis, wl_fixed_to_double(value));
}
void ptr_frame(void* data, wl_pointer*) {
    static_cast<WaylandWindow*>(data)->handle_pointer_frame();
}
void ptr_axis_source(void*, wl_pointer*, uint32_t) {}
void ptr_axis_stop(void*, wl_pointer*, uint32_t, uint32_t) {}
void ptr_axis_discrete(void* data, wl_pointer*, uint32_t axis, int32_t discrete) {
    static_cast<WaylandWindow*>(data)->handle_pointer_axis_discrete(axis, discrete);
}
const wl_pointer_listener kPointerListener = {
    ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis,
    ptr_frame, ptr_axis_source, ptr_axis_stop, ptr_axis_discrete};

void rel_motion(void* data, zwp_relative_pointer_v1*, uint32_t, uint32_t,
                wl_fixed_t, wl_fixed_t, wl_fixed_t dx_u, wl_fixed_t dy_u) {
    static_cast<WaylandWindow*>(data)->handle_relative_motion(
        wl_fixed_to_double(dx_u), wl_fixed_to_double(dy_u));
}
const zwp_relative_pointer_v1_listener kRelPtrListener = {rel_motion};

void ptr_locked(void* data, zwp_locked_pointer_v1*) {
    static_cast<WaylandWindow*>(data)->handle_pointer_locked();
}
void ptr_unlocked(void* data, zwp_locked_pointer_v1*) {
    static_cast<WaylandWindow*>(data)->handle_pointer_unlocked();
}
const zwp_locked_pointer_v1_listener kLockedPtrListener = {ptr_locked, ptr_unlocked};

bool has_extension(const char* ext_list, const char* target) {
    if (!ext_list || !target) return false;
    const size_t tlen = std::strlen(target);
    const char* p = ext_list;
    while ((p = std::strstr(p, target)) != nullptr) {
        const bool start_ok = (p == ext_list || p[-1] == ' ');
        const bool end_ok = (p[tlen] == '\0' || p[tlen] == ' ');
        if (start_ok && end_ok) return true;
        p += tlen;
    }
    return false;
}

}  // namespace

WaylandWindow::~WaylandWindow() {
    destroy();
}

void WaylandWindow::handle_registry_global(wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
    if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
        compositor_ = static_cast<wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4u)));
    } else if (std::strcmp(iface, xdg_wm_base_interface.name) == 0) {
        xdg_wm_base_ = static_cast<xdg_wm_base*>(
            wl_registry_bind(reg, name, &xdg_wm_base_interface, std::min(ver, 2u)));
        xdg_wm_base_add_listener(xdg_wm_base_, &kWmBaseListener, this);
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0) {
        seat_ = static_cast<wl_seat*>(
            wl_registry_bind(reg, name, &wl_seat_interface, std::min(ver, 5u)));
        wl_seat_add_listener(seat_, &kSeatListener, this);
    } else if (std::strcmp(iface, zwp_relative_pointer_manager_v1_interface.name) == 0) {
        rel_ptr_mgr_ = static_cast<zwp_relative_pointer_manager_v1*>(
            wl_registry_bind(reg, name, &zwp_relative_pointer_manager_v1_interface, 1u));
    } else if (std::strcmp(iface, zwp_pointer_constraints_v1_interface.name) == 0) {
        ptr_constraints_ = static_cast<zwp_pointer_constraints_v1*>(
            wl_registry_bind(reg, name, &zwp_pointer_constraints_v1_interface, 1u));
    } else if (std::strcmp(iface, wp_tearing_control_manager_v1_interface.name) == 0) {
        tearing_mgr_ = static_cast<wp_tearing_control_manager_v1*>(
            wl_registry_bind(reg, name, &wp_tearing_control_manager_v1_interface, 1u));
    }
}

void WaylandWindow::handle_seat_capabilities(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard_) {
        keyboard_ = wl_seat_get_keyboard(seat_);
        wl_keyboard_add_listener(keyboard_, &kKeyboardListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard_) {
        wl_keyboard_destroy(keyboard_);
        keyboard_ = nullptr;
    }

    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer_) {
        pointer_ = wl_seat_get_pointer(seat_);
        wl_pointer_add_listener(pointer_, &kPointerListener, this);
        if (rel_ptr_mgr_ && !rel_ptr_) {
            rel_ptr_ = zwp_relative_pointer_manager_v1_get_relative_pointer(rel_ptr_mgr_, pointer_);
            zwp_relative_pointer_v1_add_listener(rel_ptr_, &kRelPtrListener, this);
        }
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer_) {
        unlock_pointer();
        if (rel_ptr_) {
            zwp_relative_pointer_v1_destroy(rel_ptr_);
            rel_ptr_ = nullptr;
        }
        wl_pointer_destroy(pointer_);
        pointer_ = nullptr;
    }
}

void WaylandWindow::handle_xdg_toplevel_configure(int32_t w, int32_t h, bool activated, bool has_states) {
    if (w > 0 && h > 0) {
        pending_width_ = w;
        pending_height_ = h;
    }
    if (has_states && configured_) {
        toplevel_activated_ = activated;
        focus_known_ = true;
    }
}

void WaylandWindow::handle_xdg_surface_configure(uint32_t) {
    configured_ = true;
    if (pending_width_ > 0 && pending_height_ > 0) {
        const uint32_t nw = static_cast<uint32_t>(pending_width_);
        const uint32_t nh = static_cast<uint32_t>(pending_height_);
        if (nw != fb_width_ || nh != fb_height_) {
            fb_width_ = nw;
            fb_height_ = nh;
            if (egl_window_) {
                wl_egl_window_resize(egl_window_, static_cast<int>(fb_width_), static_cast<int>(fb_height_), 0, 0);
            }
            resized_pending_ = true;
        }
        pending_width_ = 0;
        pending_height_ = 0;
    }
    cursor_x_ = std::clamp(cursor_x_, 0.0f, static_cast<float>(std::max(1u, fb_width_) - 1u));
    cursor_y_ = std::clamp(cursor_y_, 0.0f, static_cast<float>(std::max(1u, fb_height_) - 1u));
}

void WaylandWindow::handle_xdg_toplevel_close() {
    should_close_ = true;
}

void WaylandWindow::handle_keyboard_keymap(uint32_t format, int32_t fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || fd < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    char* map_shm = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    close(fd);
    if (map_shm == MAP_FAILED) return;

    xkb_keymap* km = xkb_keymap_new_from_string(
        xkb_ctx_, map_shm, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map_shm, size);
    if (!km) return;

    xkb_state* st = xkb_state_new(km);
    if (!st) {
        xkb_keymap_unref(km);
        return;
    }
    if (xkb_state_) xkb_state_unref(xkb_state_);
    if (xkb_keymap_) xkb_keymap_unref(xkb_keymap_);
    xkb_keymap_ = km;
    xkb_state_ = st;
}

void WaylandWindow::handle_keyboard_enter() {
    keyboard_focused_ = true;
    focus_known_ = true;
}

void WaylandWindow::handle_keyboard_leave() {
    keyboard_focused_ = false;
    focus_known_ = true;
    std::memset(keys_down_, 0, sizeof(keys_down_));
}

void WaylandWindow::handle_keyboard_key(uint32_t key, uint32_t state) {
    const bool pressed = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
    if (key < 512) {
        keys_down_[key] = pressed;
    }
    KeyEvent ev{};
    ev.evdev_code = key;
    ev.pressed = pressed;
    if (xkb_state_) {
        if (pressed) {
            xkb_state_key_get_utf8(xkb_state_, key + 8u, ev.utf8, sizeof(ev.utf8));
        }
        xkb_state_update_key(xkb_state_, key + 8u, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
    }
    key_events_.push_back(ev);

    if (pressed && key == KEY_ESC && !chat_open_ && !ui_open_) {
        if (pointer_locked_ || locked_ptr_) {
            user_paused_unlock_ = true;
            unlock_pointer();
        } else {
            should_close_ = true;
        }
    }
}

void WaylandWindow::handle_keyboard_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    if (xkb_state_) {
        xkb_state_update_mask(xkb_state_, depressed, latched, locked, 0, 0, group);
    }
}

static int button_to_idx(uint32_t button) {
    if (button == BTN_LEFT) return 0;
    if (button == BTN_RIGHT) return 1;
    if (button == BTN_MIDDLE) return 2;
    return -1;
}

bool WaylandWindow::is_mouse_button_down(uint32_t button) const {
    const int idx = button_to_idx(button);
    return idx >= 0 ? mouse_down_[idx] : false;
}

void WaylandWindow::handle_pointer_enter(uint32_t serial, double sx, double sy) {
    last_pointer_serial_ = serial;
    pointer_inside_ = true;
    cursor_x_ = static_cast<float>(sx);
    cursor_y_ = static_cast<float>(sy);
    if (pointer_) {
        wl_pointer_set_cursor(pointer_, serial, nullptr, 0, 0);
    }
    if (interactive_lock_enabled_ && !chat_open_ && !ui_open_ && !user_paused_unlock_ && !locked_ptr_) {
        lock_pointer();
    }
}

void WaylandWindow::handle_pointer_leave() {
    pointer_inside_ = false;
    std::memset(mouse_down_, 0, sizeof(mouse_down_));
}

void WaylandWindow::handle_pointer_motion(double sx, double sy) {
    cursor_x_ = static_cast<float>(sx);
    cursor_y_ = static_cast<float>(sy);
}

void WaylandWindow::handle_pointer_button(uint32_t serial, uint32_t button, uint32_t state) {
    last_pointer_serial_ = serial;
    const bool pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    const int idx = button_to_idx(button);
    if (idx >= 0) {
        mouse_down_[idx] = pressed;
    }
    if (interactive_lock_enabled_ && !chat_open_ && !ui_open_ && !pointer_locked_ &&
        button == BTN_LEFT && pressed) {
        user_paused_unlock_ = false;
        lock_pointer();
        return;
    }
    mouse_events_.push_back(MouseEvent{button, pressed, cursor_x_, cursor_y_});
}

void WaylandWindow::handle_pointer_axis(uint32_t axis, double value) {
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        frame_scroll_cont_ += value;
    }
}

void WaylandWindow::handle_pointer_axis_discrete(uint32_t axis, int32_t discrete) {
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        frame_scroll_discrete_ += discrete;
    }
}

void WaylandWindow::handle_pointer_frame() {
    if (frame_scroll_discrete_ != 0) {
        pending_scroll_steps_ += frame_scroll_discrete_;
        frame_scroll_discrete_ = 0;
        frame_scroll_cont_ = 0.0;
    } else if (frame_scroll_cont_ >= 15.0 || frame_scroll_cont_ <= -15.0) {
        const int steps = static_cast<int>(frame_scroll_cont_ / 15.0);
        pending_scroll_steps_ += steps;
        frame_scroll_cont_ -= static_cast<double>(steps) * 15.0;
    }
}

void WaylandWindow::handle_relative_motion(double dx_unaccel, double dy_unaccel) {
    if (pointer_locked_) {
        pending_dx_ += dx_unaccel;
        pending_dy_ += dy_unaccel;
    }
}

void WaylandWindow::handle_pointer_locked() {
    pointer_locked_ = true;
    if (pointer_ && last_pointer_serial_ != 0) {
        wl_pointer_set_cursor(pointer_, last_pointer_serial_, nullptr, 0, 0);
    }
}

void WaylandWindow::handle_pointer_unlocked() {
    pointer_locked_ = false;
}

void WaylandWindow::lock_pointer() {
    if (locked_ptr_ || !pointer_ || !surface_ || !ptr_constraints_) return;
    locked_ptr_ = zwp_pointer_constraints_v1_lock_pointer(
        ptr_constraints_, surface_, pointer_, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
    if (locked_ptr_) {
        zwp_locked_pointer_v1_add_listener(locked_ptr_, &kLockedPtrListener, this);
        pointer_locked_ = true;
        if (last_pointer_serial_ != 0) {
            wl_pointer_set_cursor(pointer_, last_pointer_serial_, nullptr, 0, 0);
        }
    }
    if (display_) wl_display_flush(display_);
}

void WaylandWindow::unlock_pointer() {
    cursor_x_ = static_cast<float>(fb_width_) * 0.5f;
    cursor_y_ = static_cast<float>(fb_height_) * 0.5f;
    if (locked_ptr_) {
        zwp_locked_pointer_v1_set_cursor_position_hint(
            locked_ptr_,
            wl_fixed_from_double(static_cast<double>(cursor_x_)),
            wl_fixed_from_double(static_cast<double>(cursor_y_)));
        zwp_locked_pointer_v1_destroy(locked_ptr_);
        locked_ptr_ = nullptr;
    }
    pointer_locked_ = false;
    if (display_) wl_display_flush(display_);
}

void WaylandWindow::request_auto_lock() {
    user_paused_unlock_ = false;
    if (interactive_lock_enabled_ && !chat_open_ && !ui_open_ && !locked_ptr_) {
        lock_pointer();
    }
}

bool WaylandWindow::create(const Config& cfg) {
    if (cfg.disable_glthread) {
        setenv("mesa_glthread", "false", 1);
    }

    fb_width_ = cfg.width;
    fb_height_ = cfg.height;
    cursor_x_ = static_cast<float>(fb_width_) * 0.5f;
    cursor_y_ = static_cast<float>(fb_height_) * 0.5f;
    interactive_lock_enabled_ = !(cfg.benchmark && cfg.connect_host.empty() && !cfg.start_menu);
    ui_open_ = cfg.start_menu;
    user_paused_unlock_ = false;
    pointer_inside_ = false;

    xkb_ctx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkb_ctx_) {
        std::fprintf(stderr, "xkb_context_new failed\n");
        return false;
    }

    display_ = wl_display_connect(nullptr);
    if (!display_) {
        std::fprintf(stderr, "wl_display_connect failed (is WAYLAND_DISPLAY running?)\n");
        return false;
    }

    registry_ = wl_display_get_registry(display_);
    wl_registry_add_listener(registry_, &kRegistryListener, this);
    wl_display_roundtrip(display_);
    wl_display_roundtrip(display_);

    if (!compositor_ || !xdg_wm_base_) {
        std::fprintf(stderr, "Wayland missing compositor or xdg_wm_base\n");
        return false;
    }

    surface_ = wl_compositor_create_surface(compositor_);
    xdg_surface_ = xdg_wm_base_get_xdg_surface(xdg_wm_base_, surface_);
    xdg_surface_add_listener(xdg_surface_, &kXdgSurfaceListener, this);
    xdg_toplevel_ = xdg_surface_get_toplevel(xdg_surface_);
    xdg_toplevel_add_listener(xdg_toplevel_, &kXdgToplevelListener, this);

    xdg_toplevel_set_app_id(xdg_toplevel_, "slippersteve");
    xdg_toplevel_set_title(xdg_toplevel_, "SlipperSteve");

    if (cfg.fullscreen) {
        xdg_toplevel_set_fullscreen(xdg_toplevel_, nullptr);
    }

    if (cfg.tearing && !cfg.vsync && tearing_mgr_) {
        tearing_control_ = wp_tearing_control_manager_v1_get_tearing_control(tearing_mgr_, surface_);
        if (tearing_control_) {
            wp_tearing_control_v1_set_presentation_hint(
                tearing_control_, WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
        }
    }

    if (wl_region* opaque = wl_compositor_create_region(compositor_)) {
        wl_region_add(opaque, 0, 0, INT32_MAX, INT32_MAX);
        wl_surface_set_opaque_region(surface_, opaque);
        wl_region_destroy(opaque);
    }

    wl_surface_commit(surface_);
    while (!configured_ && !should_close_) {
        if (wl_display_dispatch(display_) < 0) {
            std::fprintf(stderr, "Wayland dispatch failed waiting for initial configure\n");
            return false;
        }
    }

    egl_window_ = wl_egl_window_create(surface_, static_cast<int>(fb_width_), static_cast<int>(fb_height_));
    if (!egl_window_) {
        std::fprintf(stderr, "wl_egl_window_create failed\n");
        return false;
    }

    egl_display_ = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, display_, nullptr);
    if (egl_display_ == EGL_NO_DISPLAY) {
        egl_display_ = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display_));
    }
    if (egl_display_ == EGL_NO_DISPLAY) {
        std::fprintf(stderr, "eglGetDisplay failed\n");
        return false;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(egl_display_, &major, &minor)) {
        std::fprintf(stderr, "eglInitialize failed\n");
        return false;
    }
    if (!eglBindAPI(EGL_OPENGL_API)) {
        std::fprintf(stderr, "eglBindAPI(EGL_OPENGL_API) failed\n");
        return false;
    }

    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 0,
        EGL_DEPTH_SIZE, 24,
        EGL_NONE
    };
    EGLConfig cfgs[128]{};
    EGLint num_cfgs = 0;
    if (!eglChooseConfig(egl_display_, cfg_attrs, cfgs, 128, &num_cfgs) || num_cfgs < 1) {
        std::fprintf(stderr, "eglChooseConfig failed\n");
        return false;
    }
    EGLConfig egl_cfg = nullptr;
    EGLConfig fallback_cfg = nullptr;
    for (EGLint i = 0; i < num_cfgs; ++i) {
        EGLint r = 0, g = 0, b = 0, a = 0, d = 0, s = 0, samples = 0;
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_RED_SIZE, &r);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_GREEN_SIZE, &g);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_BLUE_SIZE, &b);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_ALPHA_SIZE, &a);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_DEPTH_SIZE, &d);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_STENCIL_SIZE, &s);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_SAMPLES, &samples);
        if (r == 8 && g == 8 && b == 8 && a == 0 && samples == 0) {
            if (d == 24 && s == 0) {
                egl_cfg = cfgs[i];
                break;
            }
            if (d >= 24 && !fallback_cfg) {
                fallback_cfg = cfgs[i];
            }
        }
    }
    if (!egl_cfg) egl_cfg = fallback_cfg ? fallback_cfg : cfgs[0];

    const char* egl_exts = eglQueryString(egl_display_, EGL_EXTENSIONS);
    auto try_create_ctx = [&](bool want_prio, bool want_noerr) -> EGLContext {
        EGLint attrs[16];
        int k = 0;
        attrs[k++] = EGL_CONTEXT_MAJOR_VERSION;
        attrs[k++] = 4;
        attrs[k++] = EGL_CONTEXT_MINOR_VERSION;
        attrs[k++] = 6;
        attrs[k++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
        attrs[k++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
#ifdef EGL_IMG_context_priority
        if (want_prio && has_extension(egl_exts, "EGL_IMG_context_priority")) {
            attrs[k++] = EGL_CONTEXT_PRIORITY_LEVEL_IMG;
            attrs[k++] = EGL_CONTEXT_PRIORITY_HIGH_IMG;
        }
#endif
#ifdef EGL_KHR_create_context_no_error
        if (want_noerr && has_extension(egl_exts, "EGL_KHR_create_context_no_error")) {
            attrs[k++] = EGL_CONTEXT_OPENGL_NO_ERROR_KHR;
            attrs[k++] = EGL_TRUE;
        }
#endif
        attrs[k++] = EGL_NONE;
        return eglCreateContext(egl_display_, egl_cfg, EGL_NO_CONTEXT, attrs);
    };

    egl_context_ = try_create_ctx(true, true);
    if (!egl_context_) egl_context_ = try_create_ctx(false, true);
    if (!egl_context_) egl_context_ = try_create_ctx(true, false);
    if (!egl_context_) egl_context_ = try_create_ctx(false, false);
    if (!egl_context_) {
        std::fprintf(stderr, "eglCreateContext (GL 4.6 Core) failed: 0x%x\n", eglGetError());
        return false;
    }

#ifndef EGL_PRESENT_OPAQUE_EXT
#define EGL_PRESENT_OPAQUE_EXT 0x31DF
#endif
    if (has_extension(egl_exts, "EGL_EXT_present_opaque")) {
        const EGLint surf_attrs[] = {EGL_PRESENT_OPAQUE_EXT, EGL_TRUE, EGL_NONE};
        egl_surface_ = eglCreateWindowSurface(
            egl_display_, egl_cfg, reinterpret_cast<EGLNativeWindowType>(egl_window_), surf_attrs);
    }
    if (!egl_surface_) {
        egl_surface_ = eglCreateWindowSurface(
            egl_display_, egl_cfg, reinterpret_cast<EGLNativeWindowType>(egl_window_), nullptr);
    }
    if (!egl_surface_) {
        std::fprintf(stderr, "eglCreateWindowSurface failed: 0x%x\n", eglGetError());
        return false;
    }
    eglSurfaceAttrib(egl_display_, egl_surface_, EGL_SWAP_BEHAVIOR, EGL_BUFFER_DESTROYED);

    if (!eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_)) {
        std::fprintf(stderr, "eglMakeCurrent failed: 0x%x\n", eglGetError());
        return false;
    }

    eglSwapInterval(egl_display_, cfg.vsync ? 1 : 0);

    if (interactive_lock_enabled_ && !ui_open_ && !chat_open_ && pointer_) {
        lock_pointer();
    }

    return true;
}

void WaylandWindow::poll_events() {
    wl_display_dispatch_pending(display_);

    struct pollfd pfd{};
    pfd.fd = wl_display_get_fd(display_);
    pfd.events = POLLIN;
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
        while (wl_display_prepare_read(display_) != 0) {
            wl_display_dispatch_pending(display_);
        }
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            wl_display_read_events(display_);
        } else {
            wl_display_cancel_read(display_);
        }
        wl_display_dispatch_pending(display_);
    }
}

void WaylandWindow::wait_events_timeout_ms(int timeout_ms) {
    if (!display_) return;
    wl_display_flush(display_);
    wl_display_dispatch_pending(display_);

    struct pollfd pfd{};
    pfd.fd = wl_display_get_fd(display_);
    pfd.events = POLLIN;
    while (wl_display_prepare_read(display_) != 0) {
        wl_display_dispatch_pending(display_);
    }
    if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
        wl_display_read_events(display_);
        wl_display_dispatch_pending(display_);
    } else {
        wl_display_cancel_read(display_);
    }
}

void WaylandWindow::swap_buffers() {
    eglSwapBuffers(egl_display_, egl_surface_);
}

void WaylandWindow::destroy() {
    unlock_pointer();

    if (egl_display_ && egl_display_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(egl_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (egl_surface_) {
            eglDestroySurface(egl_display_, egl_surface_);
            egl_surface_ = nullptr;
        }
        if (egl_context_) {
            eglDestroyContext(egl_display_, egl_context_);
            egl_context_ = nullptr;
        }
        eglTerminate(egl_display_);
        egl_display_ = nullptr;
    }

    if (egl_window_) {
        wl_egl_window_destroy(egl_window_);
        egl_window_ = nullptr;
    }
    if (tearing_control_) {
        wp_tearing_control_v1_destroy(tearing_control_);
        tearing_control_ = nullptr;
    }
    if (xdg_toplevel_) {
        xdg_toplevel_destroy(xdg_toplevel_);
        xdg_toplevel_ = nullptr;
    }
    if (xdg_surface_) {
        xdg_surface_destroy(xdg_surface_);
        xdg_surface_ = nullptr;
    }
    if (surface_) {
        wl_surface_destroy(surface_);
        surface_ = nullptr;
    }
    if (rel_ptr_) {
        zwp_relative_pointer_v1_destroy(rel_ptr_);
        rel_ptr_ = nullptr;
    }
    if (pointer_) {
        wl_pointer_destroy(pointer_);
        pointer_ = nullptr;
    }
    if (keyboard_) {
        wl_keyboard_destroy(keyboard_);
        keyboard_ = nullptr;
    }
    if (tearing_mgr_) {
        wp_tearing_control_manager_v1_destroy(tearing_mgr_);
        tearing_mgr_ = nullptr;
    }
    if (ptr_constraints_) {
        zwp_pointer_constraints_v1_destroy(ptr_constraints_);
        ptr_constraints_ = nullptr;
    }
    if (rel_ptr_mgr_) {
        zwp_relative_pointer_manager_v1_destroy(rel_ptr_mgr_);
        rel_ptr_mgr_ = nullptr;
    }
    if (seat_) {
        wl_seat_destroy(seat_);
        seat_ = nullptr;
    }
    if (xdg_wm_base_) {
        xdg_wm_base_destroy(xdg_wm_base_);
        xdg_wm_base_ = nullptr;
    }
    if (compositor_) {
        wl_compositor_destroy(compositor_);
        compositor_ = nullptr;
    }
    if (registry_) {
        wl_registry_destroy(registry_);
        registry_ = nullptr;
    }
    if (display_) {
        wl_display_disconnect(display_);
        display_ = nullptr;
    }
    if (xkb_state_) {
        xkb_state_unref(xkb_state_);
        xkb_state_ = nullptr;
    }
    if (xkb_keymap_) {
        xkb_keymap_unref(xkb_keymap_);
        xkb_keymap_ = nullptr;
    }
    if (xkb_ctx_) {
        xkb_context_unref(xkb_ctx_);
        xkb_ctx_ = nullptr;
    }
}

}  // namespace ss
