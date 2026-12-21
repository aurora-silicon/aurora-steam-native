/* Compile the actual private overlay and publication functions with stubbed
 * descriptor generation. The model only covers the two CBV tables. */
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
typedef void ID3D12Resource;

#include "records.h"

#define VKD3D_DESCRIPTOR_FLAG_IMAGE_VIEW 1
#define VKD3D_DESCRIPTOR_FLAG_BUFFER_VA_RANGE 8
#define VKD3D_DESCRIPTOR_FLAG_NON_NULL 16
struct vkd3d_descriptor_metadata_view
{
    struct
    {
        unsigned flags;
        struct
        {
            uint64_t va, range;
        } buffer;
    } info;
};
static struct vkd3d_descriptor_metadata_view m[1000000];

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
static unsigned vkd3d_bitmask_iter32(uint32_t *m)
{
    unsigned n = __builtin_ctz(*m);
    *m &= *m - 1;
    return n;
}

#define VKD3D_MIN_VIEW_DESCRIPTOR_COUNT 1000000
#define VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT 1
#define VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT 2
#define VKD3D_SHADER_DESCRIPTOR_TYPE_CBV 3
#define VK_FORMAT_UNDEFINED 0
#define VK_CALL(f) f
typedef struct
{
    uint32_t sType;
    uint64_t address, range;
    int format;
} VkDescriptorAddressInfoEXT;
typedef struct
{
    uint32_t sType, type;
    struct
    {
        VkDescriptorAddressInfoEXT *pUniformBuffer;
    } data;
} VkDescriptorGetInfoEXT;
struct vkd3d_shader_resource_binding
{
    int type;
    uint32_t descriptor_offset, register_count;
};
struct vkd3d_shader_descriptor_table
{
    unsigned int binding_count, table_index;
    struct vkd3d_shader_resource_binding *first_binding;
};
struct d3d12_descriptor_heap
{
    struct
    {
        uint8_t *mapped_set;
    } sets[2];
};
struct vkd3d_vk_device_procs
{
    int x;
};
struct d3d12_device
{
    struct vkd3d_vk_device_procs vk_procs;
    int vk_device, bindless_state;
    struct
    {
        struct
        {
            int robustUniformBufferDescriptorSize;
        } descriptor_buffer_properties;
    } device_info;
};
struct vkd3d_pipeline_bindings
{
    int unused;
};
struct d3d12_command_list
{
    struct d3d12_device *device;
    struct vkd3d_pipeline_bindings graphics_bindings;
    struct
    {
        struct
        {
            struct
            {
                struct d3d12_descriptor_heap *heap;
            } resource;
        } buffers;
    } descriptor_heap;
    struct
    {
        struct cp_view_record view_versions;
        int iteration_count, vk_query_reset_commands, vk_cleanup_commands;
        struct
        {
            int vk_post_indirect_barrier_commands;
        } iterations[3];
        struct
        {
            struct
            {
                int vk_fixup_cmd_buffer;
            } resume;
        } suspend_resume;
    } cmd;
};
static struct cp_view_page cp_view_pages[CP_VIEW_PAGES];
static unsigned vkd3d_bindless_state_get_cbv_descriptor_type(int *p)
{
    return 1;
}
static void vkGetDescriptorEXT(int d, VkDescriptorGetInfoEXT *i, unsigned n, void *to)
{
    VkDescriptorAddressInfoEXT *u = i->data.pUniformBuffer;
    assert(n == 16 && u->range == 864 && !(u->address % 16));
    memcpy(to, &u->address, 8);
    memcpy((char *)to + 8, &u->range, 8);
}

#include "functions.h"

int main(void)
{
    bool published = false;
    struct d3d12_device dev = {.device_info.descriptor_buffer_properties.robustUniformBufferDescriptorSize =
                                   16};
    struct d3d12_descriptor_heap heap = {0};
    uint8_t *bank = calloc(VKD3D_MIN_VIEW_DESCRIPTOR_COUNT + CP_VIEW_COUNT, 32);
    assert(bank);
    heap.sets[1].mapped_set = bank;
    struct vkd3d_shader_resource_binding r = {3, 0, 4};
    struct vkd3d_shader_descriptor_table t = {1, 0, &r};
    struct d3d12_command_list a = {.device = &dev}, b = {.device = &dev};
    a.descriptor_heap.buffers.resource.heap = &heap;
    a.cmd.iteration_count = 3;
    for (unsigned j = 0; j < 4096; j++)
    {
        struct cp_view_record *v = &a.cmd.view_versions;
        *v = (struct cp_view_record){.views = m,
                                     .heap = &heap,
                                     .page = cp_view_pages + (j / 16) % CP_VIEW_PAGES,
                                     .dst = 0x100000,
                                     .src = 0x200000 + (j / (16 * CP_VIEW_PAGES)) * 16,
                                     .resource = (void *)1,
                                     .phase = 2,
                                     .width = 4096,
                                     .draws = 4,
                                     .mapped = true,
                                     .released = true};
        b.cmd.view_versions = *v;
        b.cmd.view_versions.layer = 1;
        b.cmd.view_versions.src += 1024;
        b.cmd.view_versions.overwritten = v->resource;
        b.cmd.view_versions.overwrite_dst = v->dst;
        b.cmd.view_versions.texture_steps = 2;
        unsigned first = 4 * (j % 16), second = VKD3D_MIN_VIEW_DESCRIPTOR_COUNT - 4;
        uint8_t orig[2][128];
        unsigned idx[2];
        for (unsigned k = 0; k < 2; k++)
        {
            t.table_index = k ? 18 : 0;
            memset(orig[k], j % 256, 128);
            memcpy(orig[k] + 32, &v->dst, 8);
            memcpy(orig[k] + 40, &(uint32_t){1024}, 4);
            memcpy(bank + (k ? second : first) * 32, orig[k], 128);
            m[(k ? second : first) + 1] = (struct vkd3d_descriptor_metadata_view){{24, {v->dst, 1024}}};
            idx[k] = cp_view_table(&a, &a.graphics_bindings, &t, k ? second : first);
            assert(idx[k] >= 1000000 && idx[k] + 4 <= 1000000 + CP_VIEW_COUNT);
            assert(idx[k] == cp_view_table(&a, &a.graphics_bindings, &t, k ? second : first));
        }
        b.cmd.view_versions.overwritten = NULL;
        assert(!cp_view_publish(&a, &b, &published));
        b.cmd.view_versions.overwritten = v->resource;
        b.cmd.view_versions.overwrite_dst++;
        assert(!cp_view_publish(&a, &b, &published));
        b.cmd.view_versions.overwrite_dst--;

        v->page->slot_count = 0;
        memset(v->page->last, 0xff, sizeof(v->page->last));
        for (unsigned off = 0; off < 4; off++)
        {
            unsigned x = first + off;
            struct vkd3d_descriptor_metadata_view old = m[x];
            m[x] = (struct vkd3d_descriptor_metadata_view){{24, {v->dst + 256, 256}}};
            assert(!cp_view_publish(&a, &b, &published));
            m[x] = old;
        }
        t.table_index = 2;
        assert(cp_view_table(&a, &a.graphics_bindings, &t, 800) == 800);
        m[800] = m[first + 1];
        assert(!cp_view_publish(&a, &b, &published));
        m[800].info.flags = 0;
        m[801] = m[first + 1];
        assert(cp_view_publish(&a, &b, &published));
        m[801].info.flags = 0;
        t.table_index = 8;
        assert(cp_view_table(&a, &a.graphics_bindings, &t, 1000) == 1000);
        m[1024] = m[first + 1];
        assert(!cp_view_publish(&a, &b, &published));
        m[1024].info.flags = 0;
        t.table_index = 18;
        {
            /* A later copy can replace the public value even on its fallback path. */
            struct cp_view_record keep = b.cmd.view_versions;
            b.cmd.view_versions =
                (struct cp_view_record){.overwritten = v->resource, .overwrite_dst = v->dst, .invalid = true};
            for (unsigned l = 0; l < 3; l++)
            {
                v->layer = l;
                assert(cp_view_publish(&a, &b, &published));
                b.cmd.view_versions.texture_steps = 1;
                assert(!cp_view_publish(&a, &b, &published));
                b.cmd.view_versions.texture_steps = 0;
                b.cmd.view_versions.overwrite_dst++;
                assert(!cp_view_publish(&a, &b, &published));
                b.cmd.view_versions.overwrite_dst--;
            }
            v->layer = 0;
            v->width = 2048;
            assert(!cp_view_publish(&a, &b, &published));
            v->mixed_release = true;
            assert(cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.overwritten = NULL;
            assert(!cp_view_publish(&a, &b, &published));
            v->width = 4096;
            v->mixed_release = false;
            b.cmd.view_versions = keep;
        }
        assert(idx[0] != idx[1] && cp_view_publish(&a, &b, &published));
        for (unsigned k = 0; k < 2; k++)
        {
            assert(!memcmp(bank + (k ? second : first) * 32, orig[k], 128));
            /* Only the 16-byte descriptor in slot one may change. */
            uint8_t expected[128];
            memcpy(expected, orig[k], sizeof(expected));
            memcpy(expected + 32, &v->src, 8);
            memcpy(expected + 40, &(uint64_t){864}, 8);
            assert(!memcmp(bank + idx[k] * 32, expected, sizeof(expected)));
        }
        /* Re-execution without the rewrite must restore public bytes. */
        assert(!cp_view_publish(&a, NULL, &published));
        assert(!memcmp(bank + idx[0] * 32, orig[0], 128));
        b.cmd.view_versions.layer = 2;
        assert(!cp_view_publish(&a, &b, &published));
        b.cmd.view_versions.layer = 1;
        b.cmd.view_versions.invalid = true;
        assert(!cp_view_publish(&a, &b, &published));
        b.cmd.view_versions.invalid = false;
        v->released = false;
        assert(!cp_view_publish(&a, &b, &published));
        v->released = true;
        v->invalid = true;
        assert(!cp_view_publish(&a, &b, &published));
        v->invalid = false;
        m[first + 1].info.buffer.va ^= 1;
        assert(!cp_view_publish(&a, &b, &published));
        m[first + 1].info.buffer.va ^= 1;
        {
            struct cp_view_record old = b.cmd.view_versions;
            v->layer = 3;
            b.cmd.view_versions = (struct cp_view_record){
                .overwritten = v->resource, .overwrite_dst = v->dst, .texture_steps = 2};
            assert(cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.texture_steps = 1;
            assert(!cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.texture_steps = 2;
            b.cmd.view_versions.overwritten = NULL;
            assert(!cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.overwritten = v->resource;
            b.cmd.view_versions.overwrite_dst++;
            assert(!cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.overwrite_dst--;
            b.cmd.view_versions.phase = 1;
            assert(!cp_view_publish(&a, &b, &published));
            b.cmd.view_versions.phase = 0;
            v->layer = 2;
            assert(!cp_view_publish(&a, &b, &published));
            v->width = 2048;
            assert(cp_view_publish(&a, &b, &published));
            assert(!cp_view_publish(&a, NULL, &published));
            v->width = 4096;
            v->layer = 0;
            b.cmd.view_versions = old;
        }
        v->src = 0x200000;
        v->phase = 0;
        v->hdr_done = true;
        assert(!cp_view_publish(&a, &b, &published));
        assert(published);
        assert(!memcmp(bank + idx[1] * 32 + 32, &v->src, 8));
        v->hdr_done = false;
        for (unsigned i = 2; i < CP_VIEW_ROWS - 1; i++)
            cp_view_table(&a, &a.graphics_bindings, &t, 200 + i * 4);
        assert(v->count == CP_VIEW_ROWS - 1 && !v->invalid);
        t.table_index = 0;
        unsigned last = cp_view_table(&a, &a.graphics_bindings, &t, 9000);
        assert(v->primary[CP_VIEW_ROWS - 1] && !v->invalid && last + 4 <= 1000000 + CP_VIEW_COUNT);
        m[9001].info.flags = 0;
        memset(bank + 9000 * 32, 0, 128);
        v->phase = 2;
        assert(!cp_view_publish(&a, &b, &published));
        m[9001] = m[first + 1];
        memcpy(bank + 9000 * 32, orig[0], 128);
        assert(cp_view_publish(&a, &b, &published));
        assert(!memcmp(bank + last * 32 + 32, &v->src, 8));
        cp_view_table(&a, &a.graphics_bindings, &t, 9010);
        assert(v->invalid);
    }

    printf("4096 table, fallback, release, reexecution, limit and HDR checks passed\n");
    free(bank);
}
