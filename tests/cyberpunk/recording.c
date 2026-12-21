/* Test the recording guard with private D3D12-like stubs. No command submission. */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stdbool.h>
typedef uint64_t UINT64;
typedef unsigned UINT;
typedef struct d3d12_resource ID3D12Resource;

#include "records.h"

enum
{
    D3D12_RESOURCE_BARRIER_TYPE_ALIASING = 1,
    D3D12_RESOURCE_BARRIER_TYPE_TRANSITION = 0,
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE = 64,
    D3D12_RESOURCE_STATE_DEPTH_WRITE = 16,
    D3D12_RESOURCE_STATE_RENDER_TARGET = 4,
    D3D12_COMMAND_LIST_TYPE_DIRECT = 0,
    D3D12_HEAP_TYPE_DEFAULT = 1,
    D3D12_HEAP_TYPE_UPLOAD = 2,
    VKD3D_COMMAND_COST_LOW = 1,
    VKD3D_RENDERING_ACTIVE = 1
};
struct d3d12_resource
{
    int ID3D12Resource_iface;
    struct
    {
        int Type;
    } heap_properties;
    struct
    {
        uint64_t Width;
        int Flags;
    } desc;
    struct
    {
        struct
        {
            uintptr_t vk_memory;
        } device_allocation;
    } mem;
    struct
    {
        uint64_t va;
    } res;
    bool texture;
};
typedef struct
{
    int Type, Flags;
    struct
    {
        ID3D12Resource *pResourceBefore, *pResourceAfter;
    } Aliasing;
    struct
    {
        ID3D12Resource *pResource;
        UINT StateBefore, StateAfter, Subresource;
    } Transition;
} D3D12_RESOURCE_BARRIER;
struct d3d12_command_list
{
    struct
    {
        struct cp_view_record view_versions;
        bool cp_view_started;
        int iteration_count, estimated_cost;
    } cmd;
    int type, is_inside_render_pass;
    struct limits_device
    {
        struct
        {
            struct
            {
                struct
                {
                    struct
                    {
                        uint64_t minUniformBufferOffsetAlignment;
                    } limits;
                } properties;
            } properties2;
        } device_info;
    } *device;
    struct
    {
        int state_flags;
    } rendering_info;
};
#define impl_from_ID3D12Resource(x) (x)
#define d3d12_resource_is_texture(x) ((x)->texture)
#define d3d12_device_uses_descriptor_buffers(x) true
#define d3d12_device_use_embedded_mutable_descriptors(x) false
#define d3d12_command_list_allows_new_sequence(x) true
#define d3d12_command_list_begin_new_sequence(x, y) ((x)->cmd.iteration_count++)
#define cp_view_enable(x, y) ((x)->cmd.view_versions.mapped = (y))

#define d3d12_device_uses_view_versions(x) true
#define cp_reflection_safe(x) (!(x)->is_inside_render_pass)
#define D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT 256

#define D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES 0xffffffffu
#define d3d12_resource_is_buffer(x) (!(x)->texture)
#define cp_reflection_valid(r) ((r)->mem.device_allocation.vk_memory)
#define cp_reflection_buffer(r, a, n) cp_reflection_range((r)->res.va, (r)->desc.Width, a, n)
typedef struct d3d12_command_list ID3D12CommandList;
#define unsafe_impl_from_ID3D12CommandList(x) (x)

#include "functions.h"

/* Shadow vertex variants that became eligible with device-aligned uploads.
 * Keep unknown shaders off the path even when the low bits match. */
static void test_shadow_profiles(void)
{
    static const uint64_t shaders[] = {
        UINT64_C(0xa7286e43392e197e), UINT64_C(0xb771380d98790b0d), UINT64_C(0xbb606d22b8cd015d),
        UINT64_C(0xcaa4f3d52fe0bd80), UINT64_C(0xf5da6ffe1137c61e), UINT64_C(0xf75eec969314bb38),
    };
    for (unsigned i = 0; i < sizeof(shaders) / sizeof(shaders[0]); ++i)
    {
        assert(cp_view_vs(shaders[i]));
        assert(!cp_view_vs(shaders[i] ^ (UINT64_C(1) << 63)));
    }
}

static bool check_copy(unsigned lim, bool cut, unsigned offset, unsigned low, unsigned k)
{
    struct d3d12_resource dst = {.heap_properties.Type = 1,
                                 .desc.Width = 1024,
                                 .mem.device_allocation.vk_memory = 10,
                                 .res.va = 65536};
    struct d3d12_resource src = {.heap_properties.Type = 2,
                                 .desc.Width = offset + 1024,
                                 .mem.device_allocation.vk_memory = 20,
                                 .res.va = 131072 + low};
    struct limits_device dev = {.device_info.properties2.properties.limits.minUniformBufferOffsetAlignment =
                                    lim};
    struct d3d12_command_list l = {.device = &dev, .cmd.iteration_count = 1, .cmd.estimated_cost = 1};
    l.cmd.view_versions.cut = cut;
    if (k == 1)
        src.desc.Width--;
    if (k == 2)
        src.desc.Flags = 1;
    if (k == 3)
        src.heap_properties.Type = 1;
    if (k == 4)
        dst.desc.Width++;
    cp_view_copy(&l, &dst, &src, 0, offset, k == 5 ? 860 : 864);
    bool want = !k && !((src.res.va + offset) % (cut ? 256 : lim));
    struct cp_view_record *v = &l.cmd.view_versions;
    assert(v->phase == (!cut && want) && v->hdr == (cut && want));
    assert(l.cmd.iteration_count == 1 + (!cut && want));
    if (want)
        assert(v->src == src.res.va + offset);
    assert((v->overwritten == &dst) == (k <= 1));
    return want;
}

static void test_alignment(void)
{
    unsigned accepted = 0, attempts = 0;
    /* Include a base aligned to 16 bytes but not 32. The final VA decides eligibility. */
    for (unsigned lim = 16; lim <= 256; lim *= 2)
        for (unsigned cut = 0; cut < 2; cut++)
            for (unsigned offset = 0; offset < 256; offset++)
                for (unsigned low = 0; low <= 16; low += 16)
                    for (unsigned k = 0; k < 6; k++)
                    {
                        attempts++;
                        accepted += check_copy(lim, cut, offset, low, k);
                    }
    assert(attempts == 30720 && accepted == 72);
    printf("Alignment and fallback passed %u cases (%u accepted)\n", attempts, accepted);
}

static void test_overwrite_prefix(void)
{
    for (unsigned k = 0; k < 20; k++)
    {
        struct d3d12_resource dst = {.heap_properties.Type = 1,
                                     .desc.Width = 1024,
                                     .mem.device_allocation.vk_memory = 10,
                                     .res.va = 65536};
        struct d3d12_resource src = {.heap_properties.Type = 2,
                                     .desc.Width = 8192,
                                     .mem.device_allocation.vk_memory = 20,
                                     .res.va = 131072};
        struct d3d12_resource tex[2] = {{.texture = true, .mem.device_allocation.vk_memory = 1},
                                        {.texture = true, .mem.device_allocation.vk_memory = 2}};
        struct d3d12_command_list l = {0};
        if (k == 3)
            l.cmd.cp_view_started = true;
        if (k == 4)
            tex[0].mem.device_allocation.vk_memory = 10;
        if (k == 5)
            tex[1].mem.device_allocation.vk_memory = 20;
        if (k == 6)
            tex[1].mem.device_allocation.vk_memory = 0;
        if (k == 7)
            tex[1].texture = false;
        if (k == 8)
            src.res.va = dst.res.va;
        if (k == 9)
            src.heap_properties.Type = 1;
        if (k == 10)
            src.desc.Width = 863;
        if (k == 11)
            dst.desc.Width = 2048;
        for (unsigned i = 0; i < (k == 1 ? 0 : k == 12 ? 1 : 2); i++)
        {
            D3D12_RESOURCE_BARRIER b[2] = {{.Type = 1, .Aliasing.pResourceAfter = tex + i},
                                           {.Type = 0, .Transition = {tex + i, 64, i ? 4 : 16}}};
            if (k == 13)
                b[0].Aliasing.pResourceBefore = &dst;
            if (k == 14)
                b[0].Aliasing.pResourceAfter = &src;
            if (k == 15)
                b[1].Flags = 1;
            if (k == 16)
                b[1].Transition.StateAfter = 8;
            cp_view_before_barrier(&l, k == 2 ? 1 : 2, b + (k == 2));
        }
        if (k == 17)
            l.cmd.cp_view_started = true;
        cp_view_copy(&l, &dst, &src, k == 18, 0, k == 19 ? 860 : 864);
        assert(l.cmd.cp_view_started);
        assert((l.cmd.view_versions.overwritten == &dst && l.cmd.view_versions.overwrite_dst == dst.res.va) ==
               (k < 3));
    }
    puts("Prefix guard passed 3 eligible and 17 fallback cases");
}

static void test_mixed_release(void)
{
    ID3D12Resource dst = {0},
                   x = {.res.va = 4096, .desc.Width = 524800, .mem.device_allocation.vk_memory = 3};
    struct cp_view_record v = {
        .width = 2048, .resource = &dst, .src = 0x200000, .dst = 0x100000, .public_mem = 1, .upload_mem = 2};
    D3D12_RESOURCE_BARRIER b[2] = {{.Type = 1, .Aliasing = {NULL, &x}}, {.Transition = {&dst, 1, 1024, 0}}};
    assert(cp_view_mixed_release(&v, 2, b));
    assert(!cp_view_mixed_release(&v, 1, b));
    for (int i = 0; i < 3; i++)
    {
        x.mem.device_allocation.vk_memory = i;
        assert(!cp_view_mixed_release(&v, 2, b));
    }
    x.mem.device_allocation.vk_memory = 3;
    x.res.va = v.dst + 1023;
    assert(!cp_view_mixed_release(&v, 2, b));
    x.res.va = v.src - 1;
    assert(!cp_view_mixed_release(&v, 2, b));
    x.res.va = 4096;
    b[0].Aliasing.pResourceBefore = &x;
    assert(!cp_view_mixed_release(&v, 2, b));
    b[0].Aliasing.pResourceBefore = NULL;
    b[1].Flags = 1;
    assert(!cp_view_mixed_release(&v, 2, b));
    b[1].Flags = 0;
    v.layer = 1;
    assert(!cp_view_mixed_release(&v, 2, b));
    v.layer = 0;
    v.mixed_release = true;
    ID3D12CommandList c = {.type = D3D12_COMMAND_LIST_TYPE_DIRECT, .cmd.iteration_count = 1}, next = {0},
                      *lists[] = {&c, &next};
    struct cp_view_record *m = &c.cmd.view_versions;
    m->tex_mem[0] = 4;
    m->texture_steps = 1;
    assert(cp_view_next(&v, lists, 2) == &next);
    assert(!cp_view_next(&v, lists, 1));
    assert(!cp_view_next(&v, lists, 0));
    for (int i = 0; i < 3; i++)
    {
        m->tex_mem[0] = i;
        assert(!cp_view_next(&v, lists, 2));
    }
    m->tex_mem[0] = 4;
    m->texture_steps = 2;
    assert(!cp_view_next(&v, lists, 2));
    m->texture_steps = 1;
    c.cmd.cp_view_started = true;
    assert(!cp_view_next(&v, lists, 2));
    c.cmd.cp_view_started = false;
    c.cmd.iteration_count = 2;
    assert(!cp_view_next(&v, lists, 2));
    v.mixed_release = false;
    assert(cp_view_next(&v, lists, 2) == &c);
    puts("Adjacent overwrites, mixed release, aliases, intervening depth list, consumer and bounds passed");
}

int main(void)
{
    test_shadow_profiles();
    test_alignment();
    test_overwrite_prefix();
    test_mixed_release();
}
