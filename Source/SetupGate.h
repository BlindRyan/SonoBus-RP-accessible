// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception

#pragma once

// A set-up of the things the audio callback uses every block (the players' work buffers, their sinks and
// sources, their meters, the effects of their channel groups) runs ALONE:
//   - one set-up at a time, whichever threads ask for it;
//   - never while an audio callback is inside: the set-up waits for the callback in flight to end, and a
//     callback that arrives during a set-up touches nothing and hands out silence for that block;
//   - with the audio callback not running at all a set-up starts at once.
// And the audio callback sizes what it writes by the frames of THIS callback, never by the block size the last
// set-up was made for: a host may hand over more frames than that at any time (a track that stops being live
// goes from the small buffer to the big one) and the set-up for the new size comes later (framesToHold).
//
// No JUCE in here: the off-line tests use it as it is.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>

namespace sbgate
{

// Frames a buffer the audio callback writes must hold: this callback's frames, and never fewer than the block
// size the set-up knows (so a buffer does not shrink and grow with every short callback).
inline int framesToHold (int callbackFrames, int setupBlock) noexcept
{
    return std::max (std::max (callbackFrames, setupBlock), 1);
}

// True when a buffer of haveFrames (and haveChannels) can take this callback as it is.
inline bool holds (int haveFrames, int haveChannels, int callbackFrames, int needChannels) noexcept
{
    return haveFrames >= callbackFrames && haveChannels >= needChannels;
}

class SetupGate
{
public:
    // Audio thread, first thing in a callback. False: a set-up is running; touch nothing that a set-up touches,
    // hand out silence and return (audioLeave() is NOT called then). Never waits.
    bool audioEnter() noexcept
    {
        mSeq.fetch_add (1, std::memory_order_seq_cst);                 // odd: a callback is inside
        if (mBusy.load (std::memory_order_seq_cst) != 0) {
            mSeq.fetch_add (1, std::memory_order_seq_cst);             // even again: it touched nothing
            mSkipped.fetch_add (1, std::memory_order_relaxed);
            return false;
        }
        return true;
    }

    void audioLeave() noexcept { mSeq.fetch_add (1, std::memory_order_seq_cst); }

    // Any other thread, around a set-up. Takes the set-up lock (the same thread may nest), then waits for the
    // callback in flight to end. False: that callback did not end within waitMs; nothing is held then and the
    // caller tries again later. waitMs < 0: wait as long as it takes.
    // tryOnly: also false, at once, when another thread is in a set-up. For a caller that already holds a lock
    // which a set-up takes too (it must not wait for the set-up lock while holding that one).
    bool setupEnter (int waitMs, bool tryOnly = false)
    {
        if (tryOnly) { if (! mLock.try_lock()) return false; }
        else         mLock.lock();
        mBusy.fetch_add (1, std::memory_order_seq_cst);
        // Either the callback saw mBusy and left, or its odd count is seen here: the two orders are the only ones
        // (both sides write first and read second, sequentially consistent).
        const uint64_t seen = mSeq.load (std::memory_order_seq_cst);
        if ((seen & 1u) != 0) {
            const auto t0 = std::chrono::steady_clock::now();
            int spins = 0;
            while (mSeq.load (std::memory_order_seq_cst) == seen) {
                if (++spins < 200) { std::this_thread::yield(); continue; }
                if (waitMs >= 0 && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds (waitMs)) {
                    mBusy.fetch_sub (1, std::memory_order_seq_cst);
                    mLock.unlock();
                    return false;
                }
                std::this_thread::sleep_for (std::chrono::microseconds (200));
            }
        }
        mSetups.fetch_add (1, std::memory_order_relaxed);
        return true;
    }

    void setupLeave()
    {
        mBusy.fetch_sub (1, std::memory_order_seq_cst);
        mLock.unlock();
    }

    // Figures for a log: callbacks that found a set-up running, and set-ups made.
    uint32_t skippedCallbacks() const noexcept { return mSkipped.load (std::memory_order_relaxed); }
    uint32_t setups() const noexcept           { return mSetups.load (std::memory_order_relaxed); }
    bool setupRunning() const noexcept         { return mBusy.load (std::memory_order_seq_cst) != 0; }

private:
    std::atomic<uint64_t> mSeq { 0 };
    std::atomic<int> mBusy { 0 };
    std::atomic<uint32_t> mSkipped { 0 };
    std::atomic<uint32_t> mSetups { 0 };
    std::recursive_mutex mLock;
};

// For the set-up side: holds the gate for a scope when it got it.
class ScopedSetup
{
public:
    ScopedSetup (SetupGate& g, int waitMs, bool tryOnly = false) : gate (g), held (g.setupEnter (waitMs, tryOnly)) {}
    ~ScopedSetup() { if (held) gate.setupLeave(); }
    bool ok() const noexcept { return held; }
    ScopedSetup (const ScopedSetup&) = delete;
    ScopedSetup& operator= (const ScopedSetup&) = delete;
private:
    SetupGate& gate;
    const bool held;
};

} // namespace sbgate
