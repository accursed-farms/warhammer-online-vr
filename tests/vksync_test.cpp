#include "../src/vksync.h"
#include <cstdint>
#include <cstdio>
#include <string>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
using namespace vks;

// A GPU that runs the queued frames in order, each taking `cost` ticks (1 tick = 1 us here).
struct FakeGpu {
    int64_t* clock = nullptr;
    int64_t cost = 0, busyUntil = 0;
    int64_t doneAt[kSlots] = {};
    bool stuck = false, broken = false;
    int issues = 0, polls = 0;
    int order[64] = {}; int nOrder = 0;
    bool Issue(int s)
    {
        ++issues; if (nOrder < 64) order[nOrder++] = s;
        const int64_t start = *clock > busyUntil ? *clock : busyUntil;
        busyUntil = start + cost;
        doneAt[s] = stuck ? INT64_MAX : busyUntil;
        return true;
    }
    Poll PollSlot(int s) { ++polls; if (broken) return Poll::Error; return *clock >= doneAt[s] ? Poll::Done : Poll::Pending; }
};

static const int64_t kLimit = 100000;     // 100 ms
static const int64_t kYield = 100;        // each yield lets 0.1 ms pass

// One frame on the DXVK path: issue (step 3), wait (step 5), then the rest of the CPU frame. Returns the ticks waited.
static int64_t RunFrame(Sync& sy, FakeGpu& g, int64_t& t, bool measure, int64_t cpu)
{
    int64_t waited = 0;
    if (sy.NeedsQueries(measure)) {
        sy.BeforeFlush(measure, t, [&](int s) { return g.Issue(s); }, [&](int s) { return g.PollSlot(s); });
        waited = sy.WaitAndCheck(measure, [&](int s) { return g.PollSlot(s); }, [&] { return t; }, [&] { t += kYield; }, kLimit);
    }
    t += cpu;
    return waited;
}

// Field names as in OpenVR's Compositor_FrameTiming (only the ones the summary reads).
struct FakeTiming {
    uint32_t m_nSize, m_nFrameIndex, m_nNumFramePresents, m_nNumMisPresented, m_nNumDroppedFrames, m_nReprojectionFlags;
    float m_flPreSubmitGpuMs, m_flTotalRenderGpuMs, m_flClientFrameIntervalMs;
};
static FakeTiming FT(uint32_t idx, uint32_t presents, float pre, float total, float interval, uint32_t flags = 0, uint32_t mis = 0, uint32_t dropped = 0)
{
    FakeTiming f;
    f.m_nSize = sizeof(FakeTiming); f.m_nFrameIndex = idx; f.m_nNumFramePresents = presents; f.m_nNumMisPresented = mis;
    f.m_nNumDroppedFrames = dropped; f.m_nReprojectionFlags = flags;
    f.m_flPreSubmitGpuMs = pre; f.m_flTotalRenderGpuMs = total; f.m_flClientFrameIntervalMs = interval;
    return f;
}

int main()
{
    // ---- the INI value
    CHECK(ParseMode("frame") == Mode::Frame);
    CHECK(ParseMode("STRICT") == Mode::Strict);
    CHECK(ParseMode("Off") == Mode::Off);
    CHECK(ParseMode("") == Mode::Frame && ParseMode("bogus") == Mode::Frame && ParseMode(nullptr) == Mode::Frame);   // unknown: the default
    CHECK(ParseMode("offf") == Mode::Frame && ParseMode("of") == Mode::Frame);
    CHECK(std::string(ModeName(Mode::Frame)) == "frame" && std::string(ModeName(Mode::Strict)) == "strict" && std::string(ModeName(Mode::Off)) == "off");

    // ---- the bounded wait
    {   int64_t t = 0; int yields = 0;
        WaitResult r = WaitBounded([] { return Poll::Done; }, [&] { return t; }, [&] { ++yields; t += 10; }, kLimit);
        CHECK(r.result == Poll::Done && r.ticks == 0 && !r.timedOut && yields == 0); }
    {   int64_t t = 0; int n = 0;
        WaitResult r = WaitBounded([&] { return ++n >= 4 ? Poll::Done : Poll::Pending; }, [&] { return t; }, [&] { t += 10; }, kLimit);
        CHECK(r.result == Poll::Done && r.ticks == 30 && r.doneAt == 30 && !r.timedOut && n == 4); }
    {   int64_t t = 0;
        WaitResult r = WaitBounded([] { return Poll::Pending; }, [&] { return t; }, [&] { t += 7; }, kLimit);
        CHECK(r.result == Poll::Pending && r.timedOut && r.ticks >= kLimit && r.ticks < kLimit + 7); }
    {   int64_t t = 0; int yields = 0;
        WaitResult r = WaitBounded([] { return Poll::Error; }, [&] { return t; }, [&] { ++yields; }, kLimit);
        CHECK(r.result == Poll::Error && !r.timedOut && yields == 0); }
    {   int n = 0;                                                  // a clock that never moves: the poll cap still ends it
        WaitResult r = WaitBounded([&] { ++n; return Poll::Pending; }, [] { return (int64_t)5; }, [] {}, kLimit, 1000);
        CHECK(r.timedOut && n == 1000); }
    {   int64_t t = 0;                                              // limit 0: one poll, then give up
        WaitResult r = WaitBounded([] { return Poll::Pending; }, [&] { return t; }, [&] { t += 1; }, 0);
        CHECK(r.timedOut && r.ticks == 0); }

    // ---- which modes touch queries at all
    {   Sync s; s.mode = Mode::Off;
        CHECK(!s.NeedsQueries(false) && s.NeedsQueries(true));
        s.mode = Mode::Frame; CHECK(s.NeedsQueries(false));
        s.mode = Mode::Strict; CHECK(s.NeedsQueries(false)); }

    // ---- off, no log: not a single query call
    {   Sync s; s.mode = Mode::Off; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 15000;
        for (int i = 0; i < 20; ++i) RunFrame(s, g, t, false, 11000);
        CHECK(g.issues == 0 && g.polls == 0 && s.st.frames == 0); }

    // ---- off + log, GPU slower than the game (15 ms vs 11 ms): measured, nothing waited
    {   Sync s; s.mode = Mode::Off; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 15000;
        int64_t waited = 0;
        for (int i = 0; i < 50; ++i) waited += RunFrame(s, g, t, true, 11000);
        CHECK(waited == 0 && s.st.waitTicks == 0 && s.st.timeouts == 0);
        CHECK(s.st.frames == 50);
        CHECK(s.st.prevChecked >= 30 && s.st.prevLate == s.st.prevChecked);   // the card is behind at every measured hand-off
        CHECK(s.st.notMeasured > 0);                                // the queue grows until all four markers are in flight
        CHECK(s.st.lagN > 0 && s.st.lagWorst > 30000); }

    // ---- off + log, fast GPU (2 ms): never late
    {   Sync s; s.mode = Mode::Off; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 2000;
        for (int i = 0; i < 50; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(s.st.prevChecked == 49 && s.st.prevLate == 0 && s.st.notMeasured == 0 && s.st.timeouts == 0);
        CHECK(s.st.lagN >= 48 && s.st.lagWorst <= 11000); }        // seen at the next frame's poll at the latest

    // ---- frame, slow GPU: the game waits for the previous frame, so it runs at the card's pace
    {   Sync s; s.mode = Mode::Frame; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 15000;
        for (int i = 0; i < 50; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(s.st.timeouts == 0 && s.st.notMeasured == 0 && s.st.prevLate == 0 && s.st.prevChecked == 49);
        const int64_t per = s.st.waitTicks / 49;                    // frame 1 has nothing to wait for
        CHECK(per >= 3800 && per <= 4200);                          // 15 - 11 ms
        CHECK(s.st.waitWorst <= 4100);
        CHECK(t >= 49 * 15000 && t <= 50 * 15000 + 11000); }        // one frame per 15 ms

    // ---- frame, no log: one issue per frame, at most one poll per frame for a fast card, no measuring polls
    {   Sync s; s.mode = Mode::Frame; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 2000;
        for (int i = 0; i < 30; ++i) RunFrame(s, g, t, false, 11000);
        CHECK(g.issues == 30 && g.polls <= 30 && s.st.prevChecked == 0); }

    // ---- frame: markers go round the ring, the previous frame's slot is never reused while it may be needed
    {   Sync s; s.mode = Mode::Frame; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 2000;
        for (int i = 0; i < 6; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(g.nOrder == 6 && g.order[0] == 0 && g.order[1] == 1 && g.order[2] == 2 && g.order[3] == 3 && g.order[4] == 0 && g.order[5] == 1); }

    // ---- strict: the game waits for its own frame; the card never has a frame queued at hand-off
    {   Sync s; s.mode = Mode::Strict; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 5000;
        for (int i = 0; i < 20; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(s.st.timeouts == 0 && s.st.prevLate == 0 && s.st.notMeasured == 0);
        const int64_t per = s.st.waitTicks / 20;
        CHECK(per >= 4900 && per <= 5200);
        for (int k = 0; k < kSlots; ++k) CHECK(!s.SlotPending(k)); }

    // ---- a stuck GPU: every wait gives up after the limit, the game goes on
    for (int m = 0; m < 2; ++m) {
        Sync s; s.mode = m ? Mode::Strict : Mode::Frame; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 1000; g.stuck = true;
        int64_t worst = 0;
        for (int i = 0; i < 12; ++i) { const int64_t w = RunFrame(s, g, t, true, 11000); if (w > worst) worst = w; }
        CHECK(worst >= kLimit && worst <= kLimit + kYield);
        CHECK(s.st.timeouts == (m ? 12u : 11u));                    // frame mode: frame 1 has nothing to wait for
        CHECK(s.st.notMeasured == 8);                               // four markers in flight, then no free slot
        CHECK(s.st.waitWorst <= kLimit + kYield); }

    // ---- GetData fails: the slot is dropped and counted, nobody waits
    {   Sync s; s.mode = Mode::Strict; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 1000; g.broken = true;
        for (int i = 0; i < 6; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(s.st.pollErrors >= 6 && s.st.timeouts == 0 && s.st.waitTicks == 0 && s.st.notMeasured == 0); }

    // ---- ResetRing (queries released): nothing pending, the next frame has no previous frame
    {   Sync s; s.mode = Mode::Off; FakeGpu g; int64_t t = 0; g.clock = &t; g.cost = 50000;
        for (int i = 0; i < 3; ++i) RunFrame(s, g, t, true, 11000);
        CHECK(s.SlotPending(0) || s.SlotPending(1) || s.SlotPending(2));
        s.ResetRing();
        for (int k = 0; k < kSlots; ++k) CHECK(!s.SlotPending(k));
        const uint32_t checked = s.st.prevChecked;
        g.busyUntil = 0; RunFrame(s, g, t, true, 11000);
        CHECK(s.st.prevChecked == checked); }

    // ---- stats reset
    {   Stats st; st.frames = 3; st.timeouts = 2; st.lagWorst = 9; st.Reset();
        CHECK(st.frames == 0 && st.timeouts == 0 && st.lagWorst == 0 && st.waitTicks == 0); }

    // ---- SteamVR frame timings: summary per period, frames already reported skipped by index
    {   TimingCursor cur;
        FakeTiming a[4] = { FT(10, 1, 4.f, 8.f, 11.f), FT(11, 2, 6.f, 12.f, 13.f, 0x4, 1, 0), FT(12, 1, 5.f, 9.f, 11.f, 0x10), FT(13, 3, 2.f, 7.f, 20.f, 0, 0, 2) };
        TimingSummary s = SummarizeTimings(a, 4, &cur);
        CHECK(s.frames == 4 && s.repeated == 2 && s.worstPresents == 3 && s.misPresented == 1 && s.dropped == 2 && s.flags == 0x14);
        CHECK(s.preSum > 16.99 && s.preSum < 17.01 && s.preWorst > 5.99 && s.preWorst < 6.01);
        CHECK(s.totalSum > 35.99 && s.totalSum < 36.01 && s.totalWorst > 11.99 && s.totalWorst < 12.01);
        CHECK(s.intervalSum > 54.99 && s.intervalSum < 55.01 && s.intervalWorst > 19.99 && s.intervalWorst < 20.01);
        CHECK(cur.have && cur.last == 13);
        FakeTiming b[3] = { FT(12, 1, 1.f, 1.f, 1.f), FT(13, 1, 1.f, 1.f, 1.f), FT(14, 1, 3.f, 4.f, 11.f) };   // overlaps the last fetch
        s = SummarizeTimings(b, 3, &cur);
        CHECK(s.frames == 1 && s.preSum > 2.99 && s.preSum < 3.01 && s.repeated == 0 && cur.last == 14);
        s = SummarizeTimings(b, 3, &cur);                           // nothing new
        CHECK(s.frames == 0 && cur.last == 14);
        FakeTiming c[2] = { FT(1, 1, 1.f, 1.f, 11.f), FT(2, 1, 1.f, 1.f, 11.f) };       // a new session starts counting again
        s = SummarizeTimings(c, 2, &cur);
        CHECK(s.frames == 2 && cur.last == 2);
        s = SummarizeTimings(c, 0, &cur);
        CHECK(s.frames == 0 && cur.last == 2); }

    std::printf(fails ? "vksync tests FAILED (%d)\n" : "vksync tests passed\n", fails);
    return fails ? 1 : 0;
}
