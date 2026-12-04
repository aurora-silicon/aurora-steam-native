#define INITGUID
#define NOMINMAX
#define WIDL_EXPLICIT_AGGREGATE_RETURNS
#include <vkd3d_windows.h>
#include <vkd3d_d3d12.h>
#include <vulkan/vulkan.h>
#include <vkd3d_device_vkd3d_ext.h>

#include <unistd.h>
#include <dlfcn.h>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/prctl.h>
#include <thread>
#include <vector>

template <typename T>
struct ComPtr {
    T *p = nullptr;
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr &) = delete;
    ComPtr &operator=(const ComPtr &) = delete;
    void reset() { if (p) { p->Release(); p = nullptr; } }
    T **put() { reset(); return &p; }
    T *get() const { return p; }
    T *operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

static void die(const char *msg, HRESULT hr = S_OK) {
    std::fprintf(stderr, "FAIL: %s (hr=0x%08x)\n", msg, (unsigned)hr);
    std::fflush(stderr);
    std::exit(1);
}

#define CHECK_HR(expr, msg) do { HRESULT _hr = (expr); if (FAILED(_hr)) die(msg, _hr); } while (0)
#define CHECK_COND(cond, msg) do { if (!(cond)) die(msg); } while (0)

static void create_device(ComPtr<ID3D12Device> &dev) {
    CHECK_HR(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
             reinterpret_cast<void **>(dev.put())), "D3D12CreateDevice");
}

static void create_queue(ID3D12Device *dev, D3D12_COMMAND_LIST_TYPE type, ComPtr<ID3D12CommandQueue> &q) {
    D3D12_COMMAND_QUEUE_DESC desc = {};
    desc.Type = type;
    CHECK_HR(dev->CreateCommandQueue(&desc, IID_ID3D12CommandQueue,
             reinterpret_cast<void **>(q.put())), "CreateCommandQueue");
}

static void new_fence(ID3D12Device *dev, ComPtr<ID3D12Fence> &fence) {
    CHECK_HR(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence,
            reinterpret_cast<void **>(fence.put())), "CreateFence");
}

static void case_aliased_signal_only() {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> producer, consumer;
    ComPtr<ID3D12Fence> dependency, done;
    ComPtr<ID3D12DXVKInteropDevice2> interop;
    create_device(dev);
    create_queue(dev.get(), D3D12_COMMAND_LIST_TYPE_DIRECT, producer);
    create_queue(dev.get(), D3D12_COMMAND_LIST_TYPE_DIRECT, consumer);
    new_fence(dev.get(), dependency);
    new_fence(dev.get(), done);
    CHECK_HR(dev->QueryInterface(IID_ID3D12DXVKInteropDevice2,
            reinterpret_cast<void **>(interop.put())), "interop");
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue a, b;
    UINT32 family;
    CHECK_HR(interop->GetVulkanHandles(&instance, &physical, &device), "Vulkan handles");
    void *loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    CHECK_COND(loader, "open Vulkan loader");
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(loader, "vkGetDeviceProcAddr"));
    CHECK_COND(gdpa, "vkGetDeviceProcAddr");
    auto create_gate = reinterpret_cast<PFN_vkCreateSemaphore>(gdpa(device, "vkCreateSemaphore"));
    auto submit_gate = reinterpret_cast<PFN_vkQueueSubmit2>(gdpa(device, "vkQueueSubmit2"));
    auto open_gate = reinterpret_cast<PFN_vkSignalSemaphore>(gdpa(device, "vkSignalSemaphore"));
    auto destroy_gate = reinterpret_cast<PFN_vkDestroySemaphore>(gdpa(device, "vkDestroySemaphore"));
    CHECK_COND(create_gate && submit_gate && open_gate && destroy_gate, "Vulkan gate entry points");
    CHECK_HR(interop->GetVulkanQueueInfo(producer.get(), &a, &family), "producer VkQueue");
    CHECK_HR(interop->GetVulkanQueueInfo(consumer.get(), &b, &family), "consumer VkQueue");
    CHECK_COND(a == b, "test needs two logical queues sharing one VkQueue (use single_queue)");

    VkSemaphoreTypeCreateInfo type = {};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo ci = {};
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    ci.pNext = &type;
    VkSemaphore gate;
    CHECK_COND(create_gate(device, &ci, nullptr, &gate) == VK_SUCCESS, "create gate");
    VkSemaphoreSubmitInfo wait = {};
    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait.semaphore = gate;
    wait.value = 1;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    CHECK_HR(interop->LockCommandQueue(producer.get()), "lock producer");
    CHECK_COND(submit_gate(a, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS, "queue gate");
    CHECK_HR(interop->UnlockCommandQueue(producer.get()), "publish gated producer point");
    CHECK_HR(producer->Signal(dependency.get(), 1), "signal dependency");
    CHECK_HR(consumer->Wait(dependency.get(), 1), "wait on aliased queue");
    CHECK_HR(consumer->Signal(done.get(), 1), "signal only");
    // Drain both submission records while their GPU dependency remains closed.
    CHECK_HR(interop->LockCommandQueue(consumer.get()), "drain consumer");
    CHECK_HR(interop->UnlockCommandQueue(consumer.get()), "unlock consumer");
    CHECK_COND(dependency->GetCompletedValue() == 0 && done->GetCompletedValue() == 0, "gate is closed");
    std::thread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        VkSemaphoreSignalInfo signal = {};
        signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signal.semaphore = gate;
        signal.value = 1;
        CHECK_COND(open_gate(device, &signal) == VK_SUCCESS, "release GPU gate");
    });
    CHECK_HR(done->SetEventOnCompletion(1, nullptr), "wait for signal-only consumer");
    CHECK_COND(dependency->GetCompletedValue() == 1, "consumer retired ahead of producer");
    release.join();
    destroy_gate(device, gate, nullptr);
    dlclose(loader);
    std::puts("PASS aliased_signal_only");
}


int main() {
    alarm(15);
    case_aliased_signal_only();
}
