#include "platform/wayland_window.hpp"

#include "core/clock.hpp"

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
#include "viewporter-client-protocol.h"
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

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

void frame_callback_done(void* data, wl_callback*, uint32_t) {
    static_cast<WaylandWindow*>(data)->on_frame_callback();
}
const wl_callback_listener kFrameCallbackListener = {frame_callback_done};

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

void out_geometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t,
                  const char*, const char*, int32_t) {}
void out_mode(void* data, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    static_cast<WaylandWindow*>(data)->handle_output_mode(flags, w, h, refresh);
}
void out_done(void*, wl_output*) {}
void out_scale(void*, wl_output*, int32_t) {}
void out_name(void*, wl_output*, const char*) {}
void out_desc(void*, wl_output*, const char*) {}
const wl_output_listener kOutputListener = {
    out_geometry, out_mode, out_done, out_scale, out_name, out_desc};

void wlr_mode_size(void* data, zwlr_output_mode_v1*, int32_t w, int32_t h) {
    auto* m = static_cast<WaylandWindow::WlrMode*>(data);
    m->width = w;
    m->height = h;
}
void wlr_mode_refresh(void* data, zwlr_output_mode_v1*, int32_t refresh) {
    static_cast<WaylandWindow::WlrMode*>(data)->refresh_mhz = refresh;
}
void wlr_mode_preferred(void* data, zwlr_output_mode_v1*) {
    static_cast<WaylandWindow::WlrMode*>(data)->preferred = true;
}
void wlr_mode_finished(void* data, zwlr_output_mode_v1*) {
    static_cast<WaylandWindow::WlrMode*>(data)->finished = true;
}
const zwlr_output_mode_v1_listener kWlrModeListener = {
    wlr_mode_size, wlr_mode_refresh, wlr_mode_preferred, wlr_mode_finished};

void wlr_head_name(void* data, zwlr_output_head_v1*, const char* name) {
    if (name) static_cast<WaylandWindow::WlrHead*>(data)->name = name;
}
void wlr_head_desc(void* data, zwlr_output_head_v1*, const char* desc) {
    if (desc) static_cast<WaylandWindow::WlrHead*>(data)->description = desc;
}
void wlr_head_phys(void*, zwlr_output_head_v1*, int32_t, int32_t) {}
void wlr_head_mode(void* data, zwlr_output_head_v1*, zwlr_output_mode_v1* mode) {
    auto* h = static_cast<WaylandWindow::WlrHead*>(data);
    auto* m = new WaylandWindow::WlrMode{};
    m->proxy = mode;
    h->modes.push_back(m);
    zwlr_output_mode_v1_add_listener(mode, &kWlrModeListener, m);
}
void wlr_head_enabled(void* data, zwlr_output_head_v1*, int32_t enabled) {
    static_cast<WaylandWindow::WlrHead*>(data)->enabled = (enabled != 0);
}
void wlr_head_current_mode(void* data, zwlr_output_head_v1*, zwlr_output_mode_v1* mode) {
    static_cast<WaylandWindow::WlrHead*>(data)->current_mode = mode;
}
void wlr_head_position(void* data, zwlr_output_head_v1*, int32_t x, int32_t y) {
    auto* h = static_cast<WaylandWindow::WlrHead*>(data);
    h->has_pos = true;
    h->pos_x = x;
    h->pos_y = y;
}
void wlr_head_transform(void* data, zwlr_output_head_v1*, int32_t transform) {
    auto* h = static_cast<WaylandWindow::WlrHead*>(data);
    h->has_transform = true;
    h->transform = transform;
}
void wlr_head_scale(void* data, zwlr_output_head_v1*, wl_fixed_t scale) {
    auto* h = static_cast<WaylandWindow::WlrHead*>(data);
    h->has_scale = true;
    h->scale_fixed = static_cast<int32_t>(scale);
}
void wlr_head_finished(void* data, zwlr_output_head_v1*) {
    static_cast<WaylandWindow::WlrHead*>(data)->finished = true;
}
void wlr_head_make(void*, zwlr_output_head_v1*, const char*) {}
void wlr_head_model(void*, zwlr_output_head_v1*, const char*) {}
void wlr_head_serial(void*, zwlr_output_head_v1*, const char*) {}
void wlr_head_adaptive_sync(void* data, zwlr_output_head_v1*, uint32_t state) {
    auto* h = static_cast<WaylandWindow::WlrHead*>(data);
    h->has_adaptive_sync = true;
    h->adaptive_sync = state;
}
const zwlr_output_head_v1_listener kWlrHeadListener = {
    wlr_head_name, wlr_head_desc, wlr_head_phys, wlr_head_mode,
    wlr_head_enabled, wlr_head_current_mode, wlr_head_position, wlr_head_transform,
    wlr_head_scale, wlr_head_finished, wlr_head_make, wlr_head_model,
    wlr_head_serial, wlr_head_adaptive_sync};

void wlr_mgr_head(void* data, zwlr_output_manager_v1*, zwlr_output_head_v1* head) {
    static_cast<WaylandWindow*>(data)->handle_wlr_head(head);
}
void wlr_mgr_done(void* data, zwlr_output_manager_v1*, uint32_t serial) {
    static_cast<WaylandWindow*>(data)->handle_wlr_done(serial);
}
void wlr_mgr_finished(void* data, zwlr_output_manager_v1*) {
    static_cast<WaylandWindow*>(data)->handle_wlr_manager_finished();
}
const zwlr_output_manager_v1_listener kWlrMgrListener = {
    wlr_mgr_head, wlr_mgr_done, wlr_mgr_finished};

struct WlrCfgWaitState {
    int status = 0;  // 0=pending, 1=succeeded, 2=failed, 3=cancelled
};
void wlr_cfg_succeeded(void* data, zwlr_output_configuration_v1*) {
    static_cast<WlrCfgWaitState*>(data)->status = 1;
}
void wlr_cfg_failed(void* data, zwlr_output_configuration_v1*) {
    static_cast<WlrCfgWaitState*>(data)->status = 2;
}
void wlr_cfg_cancelled(void* data, zwlr_output_configuration_v1*) {
    static_cast<WlrCfgWaitState*>(data)->status = 3;
}
const zwlr_output_configuration_v1_listener kWlrCfgListener = {
    wlr_cfg_succeeded, wlr_cfg_failed, wlr_cfg_cancelled};

uint64_t monotonic_ms() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1000000ULL;
}

int wait_wlr_cfg_result(wl_display* dpy, WlrCfgWaitState& st, uint64_t timeout_ms) {
    const uint64_t deadline = monotonic_ms() + timeout_ms;
    wl_display_flush(dpy);
    wl_display_dispatch_pending(dpy);
    while (st.status == 0) {
        const uint64_t now = monotonic_ms();
        if (now >= deadline) break;
        const int rem = static_cast<int>(deadline - now);
        while (wl_display_prepare_read(dpy) != 0) {
            wl_display_dispatch_pending(dpy);
            if (st.status != 0) return st.status;
        }
        struct pollfd pfd{};
        pfd.fd = wl_display_get_fd(dpy);
        pfd.events = POLLIN;
        if (poll(&pfd, 1, rem) > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(dpy) < 0) break;
            wl_display_dispatch_pending(dpy);
        } else {
            wl_display_cancel_read(dpy);
            break;
        }
    }
    return st.status;
}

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
    } else if (std::strcmp(iface, wp_viewporter_interface.name) == 0) {
        viewporter_ = static_cast<wp_viewporter*>(
            wl_registry_bind(reg, name, &wp_viewporter_interface, 1u));
    } else if (std::strcmp(iface, wl_output_interface.name) == 0 && !output_) {
        output_ = static_cast<wl_output*>(
            wl_registry_bind(reg, name, &wl_output_interface, std::min(ver, 4u)));
        wl_output_add_listener(output_, &kOutputListener, this);
    } else if (want_output_mgr_ && !output_mgr_ &&
               std::strcmp(iface, zwlr_output_manager_v1_interface.name) == 0) {
        output_mgr_ver_ = std::min(ver, 4u);
        output_mgr_ = static_cast<zwlr_output_manager_v1*>(
            wl_registry_bind(reg, name, &zwlr_output_manager_v1_interface, output_mgr_ver_));
        zwlr_output_manager_v1_add_listener(output_mgr_, &kWlrMgrListener, this);
    }
}

void WaylandWindow::handle_output_mode(uint32_t flags, int32_t, int32_t, int32_t refresh_mhz) {
    if ((flags & WL_OUTPUT_MODE_CURRENT) != 0u && refresh_mhz > 0) {
        refresh_mhz_ = refresh_mhz;
    }
}

void WaylandWindow::handle_wlr_head(zwlr_output_head_v1* head) {
    auto* h = new WlrHead{};
    h->owner = this;
    h->proxy = head;
    wlr_heads_.push_back(h);
    zwlr_output_head_v1_add_listener(head, &kWlrHeadListener, h);
}

void WaylandWindow::handle_wlr_done(uint32_t serial) {
    output_mgr_serial_ = serial;
    output_mgr_done_ = true;
}

void WaylandWindow::handle_wlr_manager_finished() {
    output_mgr_ = nullptr;
}

void WaylandWindow::update_scaled_dimensions(uint32_t log_w, uint32_t log_h) {
    logical_width_ = std::max(1u, log_w);
    logical_height_ = std::max(1u, log_h);
    if (viewport_scaling_active_) {
        fb_width_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<double>(logical_width_) * static_cast<double>(render_scale_))));
        fb_height_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<double>(logical_height_) * static_cast<double>(render_scale_))));
        if (viewport_) {
            wp_viewport_set_destination(viewport_, static_cast<int32_t>(logical_width_), static_cast<int32_t>(logical_height_));
        }
    } else {
        fb_width_ = logical_width_;
        fb_height_ = logical_height_;
    }
}

void WaylandWindow::scale_cursor_to_fb(double sx, double sy) {
    if (viewport_scaling_active_) {
        const double fx = static_cast<double>(fb_width_) / static_cast<double>(std::max(1u, logical_width_));
        const double fy = static_cast<double>(fb_height_) / static_cast<double>(std::max(1u, logical_height_));
        cursor_x_ = static_cast<float>(sx * fx);
        cursor_y_ = static_cast<float>(sy * fy);
    } else {
        cursor_x_ = static_cast<float>(sx);
        cursor_y_ = static_cast<float>(sy);
    }
}

void WaylandWindow::cleanup_wlr_heads() {
    for (WlrHead* h : wlr_heads_) {
        for (WlrMode* m : h->modes) {
            if (m->proxy) {
                if (output_mgr_ver_ >= 3u) zwlr_output_mode_v1_release(m->proxy);
                else zwlr_output_mode_v1_destroy(m->proxy);
            }
            delete m;
        }
        if (h->proxy) {
            if (output_mgr_ver_ >= 3u) zwlr_output_head_v1_release(h->proxy);
            else zwlr_output_head_v1_destroy(h->proxy);
        }
        delete h;
    }
    wlr_heads_.clear();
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
        const uint32_t old_fb_w = fb_width_;
        const uint32_t old_fb_h = fb_height_;
        update_scaled_dimensions(nw, nh);
        if (fb_width_ != old_fb_w || fb_height_ != old_fb_h) {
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
    scale_cursor_to_fb(sx, sy);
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
    scale_cursor_to_fb(sx, sy);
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
            wl_fixed_from_double(static_cast<double>(logical_width_) * 0.5),
            wl_fixed_from_double(static_cast<double>(logical_height_) * 0.5));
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

bool WaylandWindow::list_output_modes() {
    WaylandWindow tmp;
    tmp.want_output_mgr_ = true;
    tmp.display_ = wl_display_connect(nullptr);
    if (!tmp.display_) {
        std::fprintf(stderr, "wl_display_connect failed\n");
        return false;
    }
    tmp.registry_ = wl_display_get_registry(tmp.display_);
    wl_registry_add_listener(tmp.registry_, &kRegistryListener, &tmp);
    wl_display_roundtrip(tmp.display_);
    wl_display_roundtrip(tmp.display_);
    if (!tmp.output_mgr_) {
        std::fprintf(stderr, "Compositor does not expose zwlr_output_manager_v1\n");
        tmp.destroy();
        return false;
    }
    for (const WlrHead* h : tmp.wlr_heads_) {
        if (h->finished) continue;
        std::printf("%s%s%s (%s):\n",
                    h->name.c_str(),
                    h->description.empty() ? "" : " - ",
                    h->description.c_str(),
                    h->enabled ? "enabled" : "disabled");
        for (const WlrMode* m : h->modes) {
            if (m->finished) continue;
            const bool cur = (m->proxy == h->current_mode);
            std::printf("  %dx%d@%.2fHz%s%s\n",
                        m->width, m->height,
                        static_cast<double>(m->refresh_mhz) / 1000.0,
                        m->preferred ? " (preferred)" : "",
                        cur ? " (current)" : "");
        }
    }
    tmp.destroy();
    return true;
}

bool WaylandWindow::apply_requested_output_mode(const OutputModeSpec& spec) {
    if (!output_mgr_ || !output_mgr_done_) {
        std::fprintf(stderr, "[output-mode] compositor does not advertise zwlr_output_manager_v1\n");
        return false;
    }

    WlrHead* target_head = nullptr;
    for (WlrHead* h : wlr_heads_) {
        if (!h->finished && h->enabled) {
            target_head = h;
            break;
        }
    }
    if (!target_head) {
        std::fprintf(stderr, "[output-mode] no enabled output head found\n");
        return false;
    }

    WlrMode* best_mode = nullptr;
    int64_t best_metric = 0;
    for (WlrMode* m : target_head->modes) {
        if (m->finished) continue;
        if (static_cast<uint32_t>(m->width) != spec.width ||
            static_cast<uint32_t>(m->height) != spec.height) {
            continue;
        }
        if (spec.refresh_mhz > 0) {
            const int64_t diff = std::llabs(static_cast<int64_t>(m->refresh_mhz) - static_cast<int64_t>(spec.refresh_mhz));
            if (!best_mode || diff < best_metric) {
                best_mode = m;
                best_metric = diff;
            }
        } else {
            if (!best_mode || m->refresh_mhz > best_metric) {
                best_mode = m;
                best_metric = m->refresh_mhz;
            }
        }
    }
    if (!best_mode) {
        std::fprintf(stderr, "[output-mode] %ux%u not available on %s; available modes:\n",
                     spec.width, spec.height, target_head->name.c_str());
        for (const WlrMode* m : target_head->modes) {
            if (!m->finished) {
                std::fprintf(stderr, "  %dx%d@%.2fHz\n",
                             m->width, m->height, static_cast<double>(m->refresh_mhz) / 1000.0);
            }
        }
        return false;
    }

    // Save exact original head configuration before switching
    orig_head_name_ = target_head->name;
    orig_mode_ = target_head->current_mode;
    orig_mode_w_ = 0;
    orig_mode_h_ = 0;
    orig_mode_refresh_ = 0;
    for (const WlrMode* m : target_head->modes) {
        if (m->proxy == orig_mode_) {
            orig_mode_w_ = m->width;
            orig_mode_h_ = m->height;
            orig_mode_refresh_ = m->refresh_mhz;
            break;
        }
    }
    orig_has_pos_ = target_head->has_pos;
    orig_pos_x_ = target_head->pos_x;
    orig_pos_y_ = target_head->pos_y;
    orig_has_transform_ = target_head->has_transform;
    orig_transform_ = target_head->transform;
    orig_has_scale_ = target_head->has_scale;
    orig_scale_fixed_ = target_head->scale_fixed;
    orig_has_adaptive_sync_ = target_head->has_adaptive_sync;
    orig_adaptive_sync_ = target_head->adaptive_sync;

    if (orig_mode_ == best_mode->proxy) {
        logical_width_ = static_cast<uint32_t>(best_mode->width);
        logical_height_ = static_cast<uint32_t>(best_mode->height);
        refresh_mhz_ = best_mode->refresh_mhz;
        return true;
    }

    WlrCfgWaitState wait_st{};
    zwlr_output_configuration_v1* cfg_obj =
        zwlr_output_manager_v1_create_configuration(output_mgr_, output_mgr_serial_);
    if (!cfg_obj) return false;
    zwlr_output_configuration_v1_add_listener(cfg_obj, &kWlrCfgListener, &wait_st);

    for (WlrHead* h : wlr_heads_) {
        if (h->finished) continue;
        if (h->enabled) {
            zwlr_output_configuration_head_v1* ch =
                zwlr_output_configuration_v1_enable_head(cfg_obj, h->proxy);
            if (h == target_head) {
                zwlr_output_configuration_head_v1_set_mode(ch, best_mode->proxy);
            } else if (h->current_mode) {
                zwlr_output_configuration_head_v1_set_mode(ch, h->current_mode);
            }
            if (h->has_pos) zwlr_output_configuration_head_v1_set_position(ch, h->pos_x, h->pos_y);
            if (h->has_transform) zwlr_output_configuration_head_v1_set_transform(ch, h->transform);
            if (h->has_scale) zwlr_output_configuration_head_v1_set_scale(ch, static_cast<wl_fixed_t>(h->scale_fixed));
            if (h->has_adaptive_sync && output_mgr_ver_ >= 4u) {
                zwlr_output_configuration_head_v1_set_adaptive_sync(ch, h->adaptive_sync);
            }
        } else {
            zwlr_output_configuration_v1_disable_head(cfg_obj, h->proxy);
        }
    }

    zwlr_output_configuration_v1_apply(cfg_obj);
    const int res = wait_wlr_cfg_result(display_, wait_st, 1500ULL);
    zwlr_output_configuration_v1_destroy(cfg_obj);
    if (res != 1) {
        std::fprintf(stderr, "[output-mode] failed to switch %s to %dx%d@%.2fHz (status=%d)\n",
                     target_head->name.c_str(), best_mode->width, best_mode->height,
                     static_cast<double>(best_mode->refresh_mhz) / 1000.0, res);
        return false;
    }

    output_mode_switched_ = true;
    logical_width_ = static_cast<uint32_t>(best_mode->width);
    logical_height_ = static_cast<uint32_t>(best_mode->height);
    refresh_mhz_ = best_mode->refresh_mhz;
    wl_display_roundtrip(display_);
    return true;
}

void WaylandWindow::restore_output_mode() {
    if (!output_mode_switched_ || !output_mgr_ || !display_) return;
    output_mode_switched_ = false;

    for (int attempt = 0; attempt < 2; ++attempt) {
        wl_display_roundtrip(display_);
        WlrHead* target_head = nullptr;
        for (WlrHead* h : wlr_heads_) {
            if (!h->finished && h->name == orig_head_name_) {
                target_head = h;
                break;
            }
        }
        if (!target_head) return;

        bool orig_mode_alive = false;
        for (const WlrMode* m : target_head->modes) {
            if (m->proxy == orig_mode_ && !m->finished) {
                orig_mode_alive = true;
                break;
            }
        }

        WlrCfgWaitState wait_st{};
        zwlr_output_configuration_v1* cfg_obj =
            zwlr_output_manager_v1_create_configuration(output_mgr_, output_mgr_serial_);
        if (!cfg_obj) return;
        zwlr_output_configuration_v1_add_listener(cfg_obj, &kWlrCfgListener, &wait_st);

        for (WlrHead* h : wlr_heads_) {
            if (h->finished) continue;
            if (h == target_head || h->enabled) {
                zwlr_output_configuration_head_v1* ch =
                    zwlr_output_configuration_v1_enable_head(cfg_obj, h->proxy);
                if (h == target_head) {
                    if (orig_mode_alive) {
                        zwlr_output_configuration_head_v1_set_mode(ch, orig_mode_);
                    } else if (orig_mode_w_ > 0 && orig_mode_h_ > 0) {
                        zwlr_output_configuration_head_v1_set_custom_mode(
                            ch, orig_mode_w_, orig_mode_h_, orig_mode_refresh_);
                    }
                    if (orig_has_pos_) zwlr_output_configuration_head_v1_set_position(ch, orig_pos_x_, orig_pos_y_);
                    if (orig_has_transform_) zwlr_output_configuration_head_v1_set_transform(ch, orig_transform_);
                    if (orig_has_scale_) zwlr_output_configuration_head_v1_set_scale(ch, static_cast<wl_fixed_t>(orig_scale_fixed_));
                    if (orig_has_adaptive_sync_ && output_mgr_ver_ >= 4u) {
                        zwlr_output_configuration_head_v1_set_adaptive_sync(ch, orig_adaptive_sync_);
                    }
                } else {
                    if (h->current_mode) zwlr_output_configuration_head_v1_set_mode(ch, h->current_mode);
                    if (h->has_pos) zwlr_output_configuration_head_v1_set_position(ch, h->pos_x, h->pos_y);
                    if (h->has_transform) zwlr_output_configuration_head_v1_set_transform(ch, h->transform);
                    if (h->has_scale) zwlr_output_configuration_head_v1_set_scale(ch, static_cast<wl_fixed_t>(h->scale_fixed));
                    if (h->has_adaptive_sync && output_mgr_ver_ >= 4u) {
                        zwlr_output_configuration_head_v1_set_adaptive_sync(ch, h->adaptive_sync);
                    }
                }
            } else {
                zwlr_output_configuration_v1_disable_head(cfg_obj, h->proxy);
            }
        }

        zwlr_output_configuration_v1_apply(cfg_obj);
        const int res = wait_wlr_cfg_result(display_, wait_st, 1500ULL);
        zwlr_output_configuration_v1_destroy(cfg_obj);
        if (res == 1 || res == 2) break;
    }
}

bool WaylandWindow::create(const Config& cfg) {
    if (cfg.disable_glthread) {
        setenv("mesa_glthread", "false", 1);
    }

    render_scale_ = cfg.render_scale;
    logical_width_ = cfg.width;
    logical_height_ = cfg.height;
    fb_width_ = cfg.width;
    fb_height_ = cfg.height;
    want_output_mgr_ = cfg.output_mode.requested;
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

    if (cfg.output_mode.requested && !cfg.output_mode.list_only) {
        apply_requested_output_mode(cfg.output_mode);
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

    if (viewporter_ && render_scale_ < 0.999f) {
        viewport_ = wp_viewporter_get_viewport(viewporter_, surface_);
        if (viewport_) {
            viewport_scaling_active_ = true;
            update_scaled_dimensions(logical_width_, logical_height_);
        }
    } else {
        update_scaled_dimensions(logical_width_, logical_height_);
    }
    cursor_x_ = static_cast<float>(fb_width_) * 0.5f;
    cursor_y_ = static_cast<float>(fb_height_) * 0.5f;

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
        EGL_RED_SIZE, 5,
        EGL_GREEN_SIZE, 6,
        EGL_BLUE_SIZE, 5,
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
    EGLConfig cfg16 = nullptr;
    for (EGLint i = 0; i < num_cfgs; ++i) {
        EGLint r = 0, g = 0, b = 0, a = 0, d = 0, s = 0, samples = 0;
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_RED_SIZE, &r);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_GREEN_SIZE, &g);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_BLUE_SIZE, &b);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_ALPHA_SIZE, &a);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_DEPTH_SIZE, &d);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_STENCIL_SIZE, &s);
        eglGetConfigAttrib(egl_display_, cfgs[i], EGL_SAMPLES, &samples);
        if (cfg.color16 && !cfg16 && r == 5 && g == 6 && b == 5 && a == 0 && samples == 0 && d == 24 && s == 0) {
            cfg16 = cfgs[i];
        }
        if (!egl_cfg && r == 8 && g == 8 && b == 8 && a == 0 && samples == 0) {
            if (d == 24 && s == 0) {
                egl_cfg = cfgs[i];
                continue;
            }
            if (d >= 24 && !fallback_cfg) {
                fallback_cfg = cfgs[i];
            }
        }
    }
    if (!egl_cfg) egl_cfg = fallback_cfg ? fallback_cfg : cfgs[0];
    if (cfg16) {
        egl_cfg = cfg16;
        color_bits_ = 5;
    }

    const char* egl_exts = eglQueryString(egl_display_, EGL_EXTENSIONS);
    has_buffer_age_ = has_extension(egl_exts, "EGL_EXT_buffer_age");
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

    pacing_ = cfg.vsync && cfg.vsync_pace;
    eglSwapInterval(egl_display_, (cfg.vsync && !pacing_) ? 1 : 0);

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
    wait_events_ns(static_cast<uint64_t>(std::max(timeout_ms, 0)) * 1000000ULL);
}

void WaylandWindow::wait_events_ns(uint64_t timeout_ns) {
    if (!display_) return;
    while (wl_display_prepare_read(display_) != 0) {
        wl_display_dispatch_pending(display_);
    }
    wl_display_flush(display_);

    struct pollfd pfd{};
    pfd.fd = wl_display_get_fd(display_);
    pfd.events = POLLIN;
    const struct timespec ts{static_cast<time_t>(timeout_ns / 1000000000ULL), static_cast<long>(timeout_ns % 1000000000ULL)};
    if (ppoll(&pfd, 1, &ts, nullptr) > 0 && (pfd.revents & POLLIN)) {
        wl_display_read_events(display_);
        wl_display_dispatch_pending(display_);
    } else {
        wl_display_cancel_read(display_);
    }
}

void WaylandWindow::request_frame_callback() {
    if (frame_callback_) wl_callback_destroy(frame_callback_);
    frame_callback_ = wl_surface_frame(surface_);
    wl_callback_add_listener(frame_callback_, &kFrameCallbackListener, this);
}

void WaylandWindow::on_frame_callback() {
    wl_callback_destroy(frame_callback_);
    frame_callback_ = nullptr;
    const int64_t now = static_cast<int64_t>(now_ns());
    if (callback_after_latch_) {
        pacer_.on_vblank(now);
        return;
    }
    pacer_.on_latch(now);
    if (!pacer_.wants_probe(now)) return;
    // Probe: a second callback on an empty commit fires at the refresh that shows our frame
    callback_after_latch_ = true;
    request_frame_callback();
    wl_surface_commit(surface_);
    wl_display_flush(display_);
    pacer_.on_probe_sent(now);
}

int WaylandWindow::backbuffer_age() const {
#ifndef EGL_BUFFER_AGE_EXT
#define EGL_BUFFER_AGE_EXT 0x313D
#endif
    EGLint age = 0;
    if (!has_buffer_age_ || !eglQuerySurface(egl_display_, egl_surface_, EGL_BUFFER_AGE_EXT, &age)) return 0;
    return static_cast<int>(age);
}

void WaylandWindow::swap_buffers() {
    if (!pacing_) {
        eglSwapBuffers(egl_display_, egl_surface_);
        return;
    }
    if (refresh_mhz_ > 0) pacer_.set_period(1000000000000LL / refresh_mhz_);
    callback_after_latch_ = false;
    request_frame_callback();
    eglSwapBuffers(egl_display_, egl_surface_);
    pacer_.on_submit(static_cast<int64_t>(now_ns()));
}

void WaylandWindow::destroy() {
    if (frame_callback_) {
        wl_callback_destroy(frame_callback_);
        frame_callback_ = nullptr;
    }
    unlock_pointer();

    if (output_mode_switched_) {
        restore_output_mode();
    }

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
    if (viewport_) {
        wp_viewport_destroy(viewport_);
        viewport_ = nullptr;
    }
    if (viewporter_) {
        wp_viewporter_destroy(viewporter_);
        viewporter_ = nullptr;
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
    cleanup_wlr_heads();
    if (output_mgr_) {
        zwlr_output_manager_v1_stop(output_mgr_);
        zwlr_output_manager_v1_destroy(output_mgr_);
        output_mgr_ = nullptr;
    }
    if (output_) {
        wl_output_destroy(output_);
        output_ = nullptr;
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
