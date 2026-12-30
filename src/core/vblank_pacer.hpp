#pragma once

#include <algorithm>
#include <cstdint>

namespace ss {

/// Times frame submission to land just before a display refresh.
///
/// Compositors latch whatever is committed when they next repaint, then show it at the following refresh. A frame
/// committed right after a refresh is therefore a full period old on screen; one committed right before it is not.
///
/// Refresh times are predicted from rare probes, because a probe makes the compositor repaint and occupies one
/// refresh. Between probes, a frame picked up late reveals that the previous one missed its refresh.
class VblankPacer {
public:
    static constexpr int64_t kMinMarginNs = 1'200'000;
    static constexpr int64_t kMaxMarginNs = 6'000'000;
    static constexpr int64_t kFirstProbeNs = 400'000'000;
    static constexpr int64_t kMaxProbeNs = 10'000'000'000;
    static constexpr int64_t kSurpriseNs = 1'500'000;

    explicit VblankPacer(int64_t period_ns = 16'666'667) { set_period(period_ns); }

    /// The refresh period the output advertises. The real one is learned from probes and can differ by 0.3%.
    void set_period(int64_t period_ns) {
        period_ns = std::max<int64_t>(period_ns, 1'000'000);
        if (period_ns == nominal_) return;
        nominal_ = period_ = period_ns;
        locked_ = false;
        next_probe_ = 0;
        probe_deadline_ = 0;
        probe_interval_ = kFirstProbeNs;
        refined_ = false;
    }

    void on_submit(int64_t now) {
        submit_ = now;
        if (locked_) shown_at_ = next_vblank(now);
    }

    /// The compositor picked up the last submitted frame.
    void on_latch(int64_t now) {
        if (!locked_) return;
        if (now - submit_ < margin_ * 3 / 4) {
            if (++on_time_ >= 500) {
                margin_ = std::max(margin_ - 100'000, kMinMarginNs);
                on_time_ = 0;
            }
            return;
        }
        // Picked up only at a refresh: the frame before was still queued, so it missed its own. Allow more margin,
        // and skip a refresh so frames stop queueing behind each other.
        margin_ = std::min(margin_ + 300'000, kMaxMarginNs);
        on_time_ = 0;
        observe(now);
        shown_at_ = phase_ + period_;
    }

    /// True when the next refresh should be measured with a probe.
    bool wants_probe(int64_t now) const { return !locked_ || now >= next_probe_; }

    /// A probe was sent. Submitting before it answers would replace it, so next_submit() holds until then.
    void on_probe_sent(int64_t now) { probe_deadline_ = now + period_ * 5 / 2; }

    /// A probe reported a refresh. The repaint it caused occupies the next one.
    void on_vblank(int64_t now) {
        probe_deadline_ = 0;
        const int64_t surprise = locked_ ? now - nearest_vblank(now) : 0;
        if (locked_) {
            const int64_t n = std::max<int64_t>((now - last_probe_ + period_ / 2) / period_, 1);
            const int64_t measured = (now - last_probe_) / n;
            const int64_t limit = nominal_ * 6 / 1000;
            if (measured > nominal_ - limit && measured < nominal_ + limit) period_ = measured;
        }
        // A delayed answer skews the learned period and the prediction drifts away. Gaps between probes grow only
        // while predictions hold, so a bad one is caught and corrected quickly.
        if (surprise < -kSurpriseNs || surprise > kSurpriseNs) {
            probe_interval_ = kFirstProbeNs;
        } else if (refined_) {
            probe_interval_ = std::min(probe_interval_ * 3, kMaxProbeNs);
        }
        refined_ = true;
        last_probe_ = now;
        next_probe_ = now + probe_interval_;
        observe(now);
        shown_at_ = phase_ + period_;
    }

    /// When the next frame should be submitted: one margin before the refresh after the last one targeted.
    int64_t next_submit(int64_t now) const {
        if (now < probe_deadline_) return probe_deadline_;
        if (!locked_) return now;
        int64_t v = next_vblank(now + margin_);
        if (v < shown_at_ + period_ / 2) v += period_;
        return v - margin_;
    }

    bool locked() const { return locked_; }
    int64_t margin_ns() const { return margin_; }
    int64_t period_ns() const { return period_; }

private:
    void observe(int64_t vblank) {
        if (!locked_) {
            phase_ = vblank;
            locked_ = true;
            return;
        }
        phase_ = nearest_vblank(vblank);
        const int64_t err = vblank - phase_;
        // Reports can be delayed by scheduling but never early
        phase_ += (err < 0) ? err : err / 2;
    }

    int64_t nearest_vblank(int64_t t) const {
        const int64_t d = t - phase_;
        return phase_ + (d >= 0 ? d + period_ / 2 : d - period_ / 2) / period_ * period_;
    }

    // First refresh strictly after t
    int64_t next_vblank(int64_t t) const {
        const int64_t d = t - phase_;
        const int64_t k = (d >= 0) ? d / period_ + 1 : -((-d) / period_);
        return phase_ + k * period_;
    }

    int64_t nominal_ = 0;
    int64_t period_ = 0;
    int64_t phase_ = 0;
    int64_t submit_ = 0;
    int64_t shown_at_ = INT64_MIN / 2;
    int64_t next_probe_ = 0;
    int64_t last_probe_ = 0;
    int64_t probe_interval_ = kFirstProbeNs;
    int64_t margin_ = 2'500'000;
    int on_time_ = 0;
    int64_t probe_deadline_ = 0;
    bool locked_ = false;
    bool refined_ = false;  // a probe has followed the first one
};

}  // namespace ss
