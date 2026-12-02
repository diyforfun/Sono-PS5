// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/posix/quit_signal.hpp"

#include <atomic>
#include <csignal>

namespace sono
{

namespace
{

std::atomic<bool> g_quitRequested{false};
std::atomic<bool> g_resumeRequested{false};

void onSigTerm(int /*signal*/)
{
    // async-signal-safe only: set the flag and return, nothing else
    g_quitRequested.store(true, std::memory_order_relaxed);
}

void onSigCont(int /*signal*/)
{
    // SIGCONT is delivered when the console wakes a stopped payload.
    g_resumeRequested.store(true, std::memory_order_relaxed);
}

} // namespace

void installQuitSignalHandling()
{
    std::signal(SIGTERM, onSigTerm);
}

void installLifecycleSignalHandling()
{
    std::signal(SIGCONT, onSigCont);
}

bool takeQuitRequestedFlag()
{
    return g_quitRequested.exchange(false, std::memory_order_relaxed);
}

bool takeResumeRequestedFlag()
{
    return g_resumeRequested.exchange(false, std::memory_order_relaxed);
}

void discardQuitRequestedFlag()
{
    g_quitRequested.store(false, std::memory_order_relaxed);
}

} // namespace sono
