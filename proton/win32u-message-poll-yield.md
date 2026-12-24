# win32u: a message poll must not sleep

`wine-win32u-message-poll-yield.patch` changes `dlls/win32u/message.c`.

## Problem

`PeekMessage()` with an empty queue ends in `NtYieldExecution()`.
`wine-arm64-yield-spin-backoff.patch` makes that call sleep once a thread has
made 32 calls less than 100 µs apart: 50 µs for the next 1000 calls, 1 ms after
that.

A thread that polls between small pieces of work looks the same as an idle one.
GTA IV reads its map files line by line and calls `PeekMessage()` after each
line, about 174,000 times, so that Windows doesn't call it unresponsive. The
main thread then spends most of the loading time in `hrtimer_nanosleep`.

## Fix

Call `sched_yield()` directly when `NtUserPeekMessage()` finds an empty queue.
That is what `NtYieldExecution()` does without the backoff, minus two
`getrusage()` calls whose result win32u ignores.

`SwitchToThread()` and `Sleep(0)` still go through the backoff. A game whose
idle loop is only `PeekMessage()` gets no sleep from this any more, as in
GE-Proton.

## Where it applies

With zero fuzz to ValveSoftware/wine `proton_11.0` and `bleeding-edge`, and to
the Wine tree of Aurora Proton 11.9. It doesn't need the other patches here.

## Using it

Apply it to the prepared Wine tree, run `make dlls/win32u/win32u.so` and replace
`files/lib/wine/aarch64-unix/win32u.so` in a copy of the compatibility tool.
