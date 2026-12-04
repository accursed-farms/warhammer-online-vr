// vksync.h - pacing for the DXVK hand-off (INI vk_sync) and the numbers that show whether it is needed.
// Pure C++ (no Windows or D3D headers) so tests/vksync_test.cpp runs on any platform.
//
// Why: on the DXVK path nothing else makes the game wait for the graphics card. FlushRenderingCommands and
// LockSubmissionQueue only wait for DXVK's CPU-side queues, and the game's real Present (where DXVK normally holds a game
// back) is skipped while in VR. So a GPU-heavy view lets the game hand over frames faster than the card finishes them.
//
// How: each frame ends with a D3D9 event query (D3DQUERYTYPE_EVENT, a GPU event under DXVK). A small ring of them, with
// the time each was issued, tells per frame whether the card had finished the previous frame at hand-off and how long
// each frame's GPU work took to finish after it was issued. vk_sync=frame waits (bounded) for the previous frame's
// marker before the hand-off, vk_sync=strict for this frame's own, vk_sync=off only measures (and only with log=on).
//
// The D3D9 calls stay in WARVR.cpp: this file sees them as callables (issue a slot, poll a slot, clock, yield), so the
// test drives it with a fake GPU. Time is in the caller's clock ticks (QueryPerformanceCounter in the mod).
#pragma once
#include <cstdint>

namespace vks {

enum class Mode { Frame, Strict, Off };

// "frame" (also anything unknown, and a missing value), "strict", "off"; any case.
inline Mode ParseMode(const char* v)
{
    auto eq = [](const char* a, const char* b) {
        for (; *a && *b; ++a, ++b) {
            const char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
            if (ca != *b) return false;
        }
        return *a == 0 && *b == 0;
    };
    if (!v) return Mode::Frame;
    if (eq(v, "strict")) return Mode::Strict;
    if (eq(v, "off")) return Mode::Off;
    return Mode::Frame;
}

inline const char* ModeName(Mode m) { return m == Mode::Strict ? "strict" : (m == Mode::Off ? "off" : "frame"); }

enum class Poll { Done, Pending, Error };   // GetData: S_OK, S_FALSE, anything else

const int kSlots = 4;

struct WaitResult {
    Poll result;        // Done, Error, or Pending when it gave up
    int64_t ticks;      // time spent in the wait
    int64_t doneAt;     // clock when the last poll returned
    bool timedOut;
};

// Poll until the marker is signalled or fails, yielding in between, and give up after `limit` ticks (or after maxPolls
// polls, in case the clock does not move). Never longer: a stuck query must not hang the game.
template <class PollFn, class ClockFn, class YieldFn>
inline WaitResult WaitBounded(PollFn poll, ClockFn clock, YieldFn yield, int64_t limit, uint32_t maxPolls = 1000000u)
{
    const int64_t t0 = clock();
    for (uint32_t n = 1;; ++n) {
        const Poll p = poll();
        const int64_t t = clock();
        WaitResult r;
        r.result = p; r.ticks = t - t0; r.doneAt = t; r.timedOut = false;
        if (p != Poll::Pending) return r;
        if (t - t0 >= limit || n >= maxPolls) { r.timedOut = true; return r; }
        yield();
    }
}

// Per logging period; WARVR.cpp prints and resets them with the other periodic numbers.
struct Stats {
    uint32_t frames = 0;                    // hand-offs that went through WaitAndCheck
    int64_t waitTicks = 0, waitWorst = 0;   // time spent waiting for the card
    uint32_t timeouts = 0;                  // waits that gave up
    uint32_t prevChecked = 0, prevLate = 0; // log=on: frames whose previous frame had a marker / of those, not finished at hand-off
    uint32_t lagN = 0;                      // markers seen signalled
    int64_t lagSum = 0, lagWorst = 0;       // issue -> seen signalled
    uint32_t notMeasured = 0;               // no free slot (all four markers still in flight), so no marker this frame
    uint32_t pollErrors = 0;                // GetData returned an error; the slot was dropped
    void Reset() { *this = Stats(); }
};

class Sync {
public:
    Mode mode = Mode::Frame;
    Stats st;

    // Whether this frame uses queries at all: vk_sync=off without a log file issues none (the behaviour before vk_sync).
    bool NeedsQueries(bool measure) const { return mode != Mode::Off || measure; }

    // Step 3 of the hand-off, after the frame's last draw and before FlushRenderingCommands: retire finished markers,
    // then issue this frame's marker into a free slot. With measure=false, polls only when no slot is free.
    // Returns the slot issued, or -1.
    template <class IssueFn, class PollFn>
    int BeforeFlush(bool measure, int64_t now, IssueFn issue, PollFn poll)
    {
        ++frame_;
        this_ = -1;
        prev_ = (last_ >= 0 && slot_[last_].frame == frame_ - 1) ? last_ : -1;
        if (measure || FreeSlot() < 0)
            for (int s = 0; s < kSlots; ++s)
                if (slot_[s].pending) Retire(s, poll(s), now);
        prevDone_ = prev_ >= 0 && !slot_[prev_].pending;
        const int s = FreeSlot();
        if (s < 0 || !issue(s)) { ++st.notMeasured; return -1; }
        slot_[s].pending = true; slot_[s].issuedAt = now; slot_[s].frame = frame_;
        last_ = this_ = s;
        return s;
    }

    // Step 5, after FlushRenderingCommands and before LockSubmissionQueue: the wait the mode asks for (bounded by
    // `limit`), then, with measure=true, whether the previous frame was finished at hand-off. Returns the ticks waited.
    template <class PollFn, class ClockFn, class YieldFn>
    int64_t WaitAndCheck(bool measure, PollFn poll, ClockFn clock, YieldFn yield, int64_t limit)
    {
        ++st.frames;
        int target = -1;
        if (mode == Mode::Strict) target = this_ >= 0 ? this_ : Newest(-1);
        else if (mode == Mode::Frame) target = Newest(this_);      // the previous frame (or the newest older one still in flight)
        int64_t waited = 0;
        if (target >= 0) {
            const WaitResult r = WaitBounded([&] { return poll(target); }, clock, yield, limit);
            waited = r.ticks;
            if (r.timedOut) ++st.timeouts;
            else Retire(target, r.result, r.doneAt);
        }
        st.waitTicks += waited;
        if (waited > st.waitWorst) st.waitWorst = waited;
        if (measure && prev_ >= 0) {
            bool done = prevDone_ || !slot_[prev_].pending;
            bool known = true;
            if (!done) {
                const Poll p = poll(prev_);
                Retire(prev_, p, clock());
                done = p == Poll::Done;
                known = p != Poll::Error;
            }
            if (known) { ++st.prevChecked; if (!done) ++st.prevLate; }
        }
        return waited;
    }

    // The queries were released (VR stopped, device reset, fallback): forget everything in flight.
    void ResetRing()
    {
        for (int s = 0; s < kSlots; ++s) slot_[s] = SlotState();
        frame_ = 0; last_ = this_ = prev_ = -1; prevDone_ = false;
    }

    bool SlotPending(int s) const { return s >= 0 && s < kSlots && slot_[s].pending; }

private:
    struct SlotState { bool pending = false; int64_t issuedAt = 0; uint32_t frame = 0; };
    SlotState slot_[kSlots];
    uint32_t frame_ = 0;            // frames that issued (or tried to issue) a marker
    int last_ = -1;                 // slot issued most recently
    int this_ = -1;                 // slot issued this frame
    int prev_ = -1;                 // slot issued the frame before
    bool prevDone_ = false;         // ...and it was already finished before this frame's issue

    // Round robin from the slot after the last one, so the previous frame's slot is the last candidate.
    int FreeSlot() const
    {
        for (int i = 1; i <= kSlots; ++i) {
            const int s = ((last_ < 0 ? -1 : last_) + i) % kSlots;
            if (!slot_[s].pending) return s;
        }
        return -1;
    }
    // Newest marker still in flight, other than `except`.
    int Newest(int except) const
    {
        int best = -1;
        for (int s = 0; s < kSlots; ++s)
            if (s != except && slot_[s].pending && (best < 0 || slot_[s].frame > slot_[best].frame)) best = s;
        return best;
    }
    void Retire(int s, Poll p, int64_t at)
    {
        if (p == Poll::Pending) return;
        slot_[s].pending = false;
        if (p == Poll::Error) { ++st.pollErrors; return; }
        const int64_t lag = at - slot_[s].issuedAt;
        ++st.lagN; st.lagSum += lag;
        if (lag > st.lagWorst) st.lagWorst = lag;
    }
};

// ---- SteamVR's own per-frame numbers (IVRCompositor::GetFrameTimings), summed once per logging period ----------------

struct TimingCursor { bool have = false; uint32_t last = 0; };   // newest m_nFrameIndex already reported

struct TimingSummary {
    uint32_t frames = 0;                // new entries in this fetch
    uint32_t repeated = 0;              // m_nNumFramePresents > 1: shown more than once
    uint32_t worstPresents = 0;
    uint32_t misPresented = 0;          // sum of m_nNumMisPresented
    uint32_t dropped = 0;               // sum of m_nNumDroppedFrames
    uint32_t flags = 0;                 // OR of m_nReprojectionFlags
    double preSum = 0, preWorst = 0;            // m_flPreSubmitGpuMs
    double totalSum = 0, totalWorst = 0;        // m_flTotalRenderGpuMs
    double intervalSum = 0, intervalWorst = 0;  // m_flClientFrameIntervalMs
};

// T is Compositor_FrameTiming (or anything with the same field names). Entries come oldest first. Entries at or below
// the cursor were reported in an earlier period and are skipped; a newest index below the cursor means a new session.
template <class T>
inline TimingSummary SummarizeTimings(const T* e, uint32_t n, TimingCursor* cur)
{
    TimingSummary s;
    if (!e || !n) return s;
    if (cur->have && e[n - 1].m_nFrameIndex < cur->last) cur->have = false;
    for (uint32_t i = 0; i < n; ++i) {
        const T& f = e[i];
        if (cur->have && f.m_nFrameIndex <= cur->last) continue;
        ++s.frames;
        if (f.m_nNumFramePresents > 1) ++s.repeated;
        if (f.m_nNumFramePresents > s.worstPresents) s.worstPresents = f.m_nNumFramePresents;
        s.misPresented += f.m_nNumMisPresented;
        s.dropped += f.m_nNumDroppedFrames;
        s.flags |= f.m_nReprojectionFlags;
        const double pre = f.m_flPreSubmitGpuMs, total = f.m_flTotalRenderGpuMs, iv = f.m_flClientFrameIntervalMs;
        s.preSum += pre; if (pre > s.preWorst) s.preWorst = pre;
        s.totalSum += total; if (total > s.totalWorst) s.totalWorst = total;
        s.intervalSum += iv; if (iv > s.intervalWorst) s.intervalWorst = iv;
    }
    cur->have = true; cur->last = e[n - 1].m_nFrameIndex;
    return s;
}

} // namespace vks
