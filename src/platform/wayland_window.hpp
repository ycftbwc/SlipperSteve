#pragma once

#include "core/config.hpp"
#include "core/vblank_pacer.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct wl_display;
struct wl_registry;
struct wl_compositor;
struct wl_output;
struct wl_surface;
struct wl_callback;
struct wl_seat;
struct wl_keyboard;
struct wl_pointer;
struct wl_egl_window;
struct xdg_wm_base;
struct xdg_surface;
struct xdg_toplevel;
struct zwp_relative_pointer_manager_v1;
struct zwp_relative_pointer_v1;
struct zwp_pointer_constraints_v1;
struct zwp_locked_pointer_v1;
struct wp_tearing_control_manager_v1;
struct wp_tearing_control_v1;
struct wp_viewporter;
struct wp_viewport;
struct zwlr_output_manager_v1;
struct zwlr_output_head_v1;
struct zwlr_output_mode_v1;
struct zwlr_output_configuration_v1;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

typedef void* EGLDisplay;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef void* EGLConfig;

namespace ss {

struct KeyEvent {
    uint32_t evdev_code = 0;
    bool pressed = false;
    char utf8[8]{};
};

struct MouseEvent {
    uint32_t button = 0;  // BTN_LEFT / BTN_RIGHT / BTN_MIDDLE
    bool pressed = false;
    float x = 0.0f;
    float y = 0.0f;
};

class WaylandWindow {
public:
    WaylandWindow() = default;
    ~WaylandWindow();

    WaylandWindow(const WaylandWindow&) = delete;
    WaylandWindow& operator=(const WaylandWindow&) = delete;

    bool create(const Config& cfg);
    void destroy();
    static bool list_output_modes();

    void poll_events();
    void wait_events_timeout_ms(int timeout_ms);
    void wait_events_ns(uint64_t timeout_ns);
    void swap_buffers();
    /// Submit-time pacing for --vsync; null when disabled.
    const VblankPacer* vblank_pacer() const { return pacing_ ? &pacer_ : nullptr; }
    void on_frame_callback();
    /// Swaps since the current back buffer was last shown; 0 when its contents are undefined.
    int backbuffer_age() const;

    bool should_close() const { return should_close_; }
    bool is_focused() const { return !focus_known_ || toplevel_activated_ || keyboard_focused_; }
    uint32_t width() const { return fb_width_; }
    uint32_t height() const { return fb_height_; }
    uint32_t logical_width() const { return logical_width_; }
    uint32_t logical_height() const { return logical_height_; }
    int32_t refresh_mhz() const { return refresh_mhz_; }
    int color_bits() const { return color_bits_; }
    bool viewport_scaling_active() const { return viewport_scaling_active_; }
    bool is_tearing_active() const { return tearing_control_ != nullptr; }
    bool is_pointer_locked() const { return pointer_locked_; }

    bool is_key_down(uint32_t evdev_code) const {
        return evdev_code < 512 && keys_down_[evdev_code];
    }

    void consume_mouse_delta(double& dx, double& dy) {
        dx = pending_dx_;
        dy = pending_dy_;
        pending_dx_ = 0.0;
        pending_dy_ = 0.0;
    }

    void consume_key_events(std::vector<KeyEvent>& out) {
        out.clear();
        out.swap(key_events_);
    }

    void consume_mouse_events(std::vector<MouseEvent>& out) {
        out.clear();
        out.swap(mouse_events_);
    }

    int consume_scroll_steps() {
        const int s = pending_scroll_steps_;
        pending_scroll_steps_ = 0;
        return s;
    }

    float cursor_x() const { return cursor_x_; }
    float cursor_y() const { return cursor_y_; }
    bool is_mouse_button_down(uint32_t button) const;

    void set_chat_open(bool open) { chat_open_ = open; }
    void set_ui_open(bool open) { ui_open_ = open; }
    void lock_pointer();
    void unlock_pointer();
    void request_auto_lock();
    void request_close() { should_close_ = true; }

    // Public callbacks accessed by static Wayland listener trampolines
    void handle_registry_global(wl_registry* reg, uint32_t name, const char* iface, uint32_t ver);
    void handle_seat_capabilities(uint32_t caps);
    void handle_xdg_surface_configure(uint32_t serial);
    void handle_xdg_toplevel_configure(int32_t w, int32_t h, bool activated, bool has_states);
    void handle_xdg_toplevel_close();
    void handle_keyboard_keymap(uint32_t format, int32_t fd, uint32_t size);
    void handle_keyboard_enter();
    void handle_keyboard_leave();
    void handle_keyboard_key(uint32_t key, uint32_t state);
    void handle_keyboard_modifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
    void handle_pointer_enter(uint32_t serial, double sx, double sy);
    void handle_pointer_leave();
    void handle_pointer_motion(double sx, double sy);
    void handle_pointer_button(uint32_t serial, uint32_t button, uint32_t state);
    void handle_pointer_axis(uint32_t axis, double value);
    void handle_pointer_axis_discrete(uint32_t axis, int32_t discrete);
    void handle_pointer_frame();
    void handle_relative_motion(double dx_unaccel, double dy_unaccel);
    void handle_pointer_locked();
    void handle_pointer_unlocked();
    void handle_output_mode(uint32_t flags, int32_t w, int32_t h, int32_t refresh_mhz);
    void handle_wlr_head(zwlr_output_head_v1* head);
    void handle_wlr_done(uint32_t serial);
    void handle_wlr_manager_finished();

    struct WlrMode {
        zwlr_output_mode_v1* proxy = nullptr;
        int32_t width = 0;
        int32_t height = 0;
        int32_t refresh_mhz = 0;
        bool preferred = false;
        bool finished = false;
    };

    struct WlrHead {
        WaylandWindow* owner = nullptr;
        zwlr_output_head_v1* proxy = nullptr;
        std::string name;
        std::string description;
        bool enabled = false;
        bool finished = false;
        bool has_pos = false;
        bool has_transform = false;
        bool has_scale = false;
        bool has_adaptive_sync = false;
        int32_t pos_x = 0;
        int32_t pos_y = 0;
        int32_t transform = 0;
        int32_t scale_fixed = 256;
        uint32_t adaptive_sync = 0;
        zwlr_output_mode_v1* current_mode = nullptr;
        std::vector<WlrMode*> modes;
    };

private:
    bool apply_requested_output_mode(const OutputModeSpec& spec);
    void restore_output_mode();
    void update_scaled_dimensions(uint32_t log_w, uint32_t log_h);
    void scale_cursor_to_fb(double sx, double sy);
    void cleanup_wlr_heads();

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* compositor_ = nullptr;
    wl_output* output_ = nullptr;
    xdg_wm_base* xdg_wm_base_ = nullptr;
    wl_seat* seat_ = nullptr;
    wl_keyboard* keyboard_ = nullptr;
    wl_pointer* pointer_ = nullptr;

    zwp_relative_pointer_manager_v1* rel_ptr_mgr_ = nullptr;
    zwp_relative_pointer_v1* rel_ptr_ = nullptr;
    zwp_pointer_constraints_v1* ptr_constraints_ = nullptr;
    zwp_locked_pointer_v1* locked_ptr_ = nullptr;
    wp_tearing_control_manager_v1* tearing_mgr_ = nullptr;
    wp_tearing_control_v1* tearing_control_ = nullptr;
    wp_viewporter* viewporter_ = nullptr;
    wp_viewport* viewport_ = nullptr;
    zwlr_output_manager_v1* output_mgr_ = nullptr;
    uint32_t output_mgr_ver_ = 0;
    uint32_t output_mgr_serial_ = 0;
    bool output_mgr_done_ = false;
    bool want_output_mgr_ = false;
    bool output_mode_switched_ = false;
    std::vector<WlrHead*> wlr_heads_;

    std::string orig_head_name_;
    zwlr_output_mode_v1* orig_mode_ = nullptr;
    int32_t orig_mode_w_ = 0;
    int32_t orig_mode_h_ = 0;
    int32_t orig_mode_refresh_ = 0;
    bool orig_has_pos_ = false;
    bool orig_has_transform_ = false;
    bool orig_has_scale_ = false;
    bool orig_has_adaptive_sync_ = false;
    int32_t orig_pos_x_ = 0;
    int32_t orig_pos_y_ = 0;
    int32_t orig_transform_ = 0;
    int32_t orig_scale_fixed_ = 256;
    uint32_t orig_adaptive_sync_ = 0;

    wl_surface* surface_ = nullptr;
    xdg_surface* xdg_surface_ = nullptr;
    xdg_toplevel* xdg_toplevel_ = nullptr;
    wl_egl_window* egl_window_ = nullptr;

    EGLDisplay egl_display_ = nullptr;
    EGLContext egl_context_ = nullptr;
    EGLSurface egl_surface_ = nullptr;

    xkb_context* xkb_ctx_ = nullptr;
    xkb_keymap* xkb_keymap_ = nullptr;
    xkb_state* xkb_state_ = nullptr;

    uint32_t logical_width_ = 1024;
    uint32_t logical_height_ = 768;
    uint32_t fb_width_ = 1024;
    uint32_t fb_height_ = 768;
    float render_scale_ = 1.0f;
    bool viewport_scaling_active_ = false;
    bool has_buffer_age_ = false;
    int color_bits_ = 8;

    void request_frame_callback();
    bool pacing_ = false;
    bool callback_after_latch_ = false;  // false: waiting for the compositor to repaint, true: for the refresh
    wl_callback* frame_callback_ = nullptr;
    VblankPacer pacer_{};
    int32_t refresh_mhz_ = 0;
    int32_t pending_width_ = 0;
    int32_t pending_height_ = 0;
    bool configured_ = false;
    bool toplevel_activated_ = true;
    bool keyboard_focused_ = true;
    bool focus_known_ = false;
    bool should_close_ = false;
    bool interactive_lock_enabled_ = false;
    bool pointer_locked_ = false;
    bool pointer_inside_ = false;
    bool user_paused_unlock_ = false;
    bool chat_open_ = false;
    bool ui_open_ = false;
    bool resized_pending_ = false;
    uint32_t last_pointer_serial_ = 0;

    double pending_dx_ = 0.0;
    double pending_dy_ = 0.0;
    float cursor_x_ = 0.0f;
    float cursor_y_ = 0.0f;
    bool mouse_down_[8]{};
    int pending_scroll_steps_ = 0;
    int frame_scroll_discrete_ = 0;
    double frame_scroll_cont_ = 0.0;
    bool keys_down_[512]{};
    std::vector<KeyEvent> key_events_;
    std::vector<MouseEvent> mouse_events_;
};

}  // namespace ss
