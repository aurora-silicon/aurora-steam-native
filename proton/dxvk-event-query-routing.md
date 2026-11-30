# D3D11 event query submission

Apply `dxvk-event-query-routing.patch` to DXVK `71ec7b5be6c517db39bcca4d38f38a63f6ddbc56`, the revision in GE-Proton11-9. Build the DXVK DLLs for the architecture used by the application. Keep the D3D11 and DXGI libraries from the same build.

When a D3D11 application ends an event query and flushes a single immediate command-stream chunk, the calling thread can record that chunk and submit it to Vulkan if both workers are idle. This reduces synchronization before the application polls the event. The submission queue keeps the active entry visible until completion processing has been handed off. External device-queue locks, presentation, sparse work, transfer synchronization, and latency tracking use the worker submission path.

If an application first polls an event after at least a full submission queue of later work, the context keeps both workers available for overlap. Caller execution becomes eligible again after a queue's worth of submissions without another late first poll. Both decisions use DXVK's existing maximum number of queued command buffers.

When caller execution retires an entry, it wakes a parked recording or submission worker if that worker has queued work or is stopping. GPU completion and synchronization waiters continue to receive their usual notifications.

A caller submission reserves the queue with the existing caller-active flag, which backpressure and synchronization count, instead of a placeholder queue entry. When no shader stage has a binding left to clear, the context skips the null-binding cleanup command and clears the stages' dirty flags.

Each command list records the graphics timeline value of its submission under the context's tracking ID. A command list that uploads out of order to a resource an earlier command list used waits for that value on the queue's own timeline, so the context no longer signals a separate semaphore on every submission. The record holds twice DXVK's maximum number of queued command buffers, so an entry that a later command list replaced belongs to a completed one.
