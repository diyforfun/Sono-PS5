// SPDX-License-Identifier: GPL-3.0-or-later
// How a newer copy of this payload tells an older one to step aside: not
// over HTTP (see platform/ps5/process_identity.hpp for how it is found),
// but with SIGTERM — the conventional "please end" signal, so a plain
// `kill`/`pkill` against this process name also takes the peaceful path
// below instead of its default disposition (terminate at once). Works even
// before the older copy's web server has come up.
//
// SIGCONT is also watched: the console suspends payloads with SIGSTOP/SIGCONT
// when it enters and leaves rest mode. Seeing SIGCONT means we were stopped;
// a SIGTERM that was delivered while we were stopped is stale and must not
// end a copy that the user expects to find running after a wake-up.
#pragma once

namespace sono
{

// Arms the SIGTERM handler. Call once, early, before anything could come
// looking for this process by name.
void installQuitSignalHandling();

// Arms the SIGCONT handler. Call once, early, next to installQuitSignalHandling().
void installLifecycleSignalHandling();

// True once, the first time it is called after a SIGTERM landed since the
// last call. Safe to poll from the service loop.
bool takeQuitRequestedFlag();

// True once, the first time it is called after a SIGCONT landed since the
// last call. Checked before the quit flag so a stale quit can be discarded.
bool takeResumeRequestedFlag();

// Forgets a SIGTERM that is still pending. Used on resume: the console can
// signal a payload while it is going into rest mode, and that request must
// not end it once it wakes up again.
void discardQuitRequestedFlag();

} // namespace sono
