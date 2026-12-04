# Direct CPU waits on a private D3D12 fence

Apply `vkd3d-direct-fence-wait.patch` to vkd3d-proton `bfdb811c6d7ccd8c6151f19532654b063a6631f2`. It also applies after the packaged Borealis queue and host-barrier patches. Build the matching D3D12 loader and core for the target architecture.

For a blocking `SetEventOnCompletion(value, NULL)`, the caller can observe a published GPU timeline point directly when it is the only registered event waiter and the oldest pending update can satisfy the request. Pending updates must use a common Vulkan timeline. The signalling logical queue must also have retired its earlier private fence signals and ordering callbacks when it published the point. A queue wait can require a worker callback even when both queues share one Vulkan timeline. The caller registers the ordinary D3D12 latch first, then releases the fence mutex for the Vulkan wait. A competing CPU or queue signal can satisfy the latch and interrupt the wait, including when a later signal rewinds the fence value.

The caller rechecks update identity and intervening completions under the mutex before retiring a GPU signal. The worker acknowledges an update already applied by the caller and releases its existing references. Missing or ambiguous signals, multiple waiters and shared fences use their existing paths. The feature is selected automatically.
