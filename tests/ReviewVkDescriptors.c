#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned VkDescriptorPool, VkDescriptorSet, VkDescriptorSetLayout;
typedef int VkResult;
#define VK_SUCCESS 0
#define VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO 2
#define VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC 3
#define VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER 4
typedef struct { unsigned type, descriptorCount; } VkDescriptorPoolSize;
typedef struct { unsigned sType; unsigned maxSets, poolSizeCount; const VkDescriptorPoolSize *pPoolSizes; } VkDescriptorPoolCreateInfo;
typedef struct { unsigned sType, descriptorPool, descriptorSetCount; const VkDescriptorSetLayout *pSetLayouts; } VkDescriptorSetAllocateInfo;
typedef struct { VkDescriptorPool handle; uint32_t sets_left, samplers_left; } vk_descriptor_pool;
typedef struct { vk_descriptor_pool *dpools; int dpool_count,dpool_cur,dpool_capacity; } vk_slot;
static struct { vk_slot slots[1]; int cur,dev; VkDescriptorSetLayout dsl,present_dsl; } V;
static unsigned pools, allocations, sets[128], samplers[128];
static void pkr_renderer_lost(const char *text) { (void)text; abort(); }
static void check(VkResult r,const char *text) { (void)text; assert(r==VK_SUCCESS); }
static VkResult vkCreateDescriptorPool(int dev,const VkDescriptorPoolCreateInfo *ci,void *allocator,VkDescriptorPool *out) {
    (void)dev; (void)allocator; assert(ci->maxSets==1024 && ci->pPoolSizes[1].descriptorCount==8192);
    assert(++pools<128); *out=pools; sets[pools]=1024; samplers[pools]=8192; return VK_SUCCESS;
}
static VkResult vkAllocateDescriptorSets(int dev,const VkDescriptorSetAllocateInfo *ai,VkDescriptorSet *set) {
    (void)dev; unsigned pool=ai->descriptorPool;
    unsigned n=*ai->pSetLayouts==V.dsl ? 20u : (*ai->pSetLayouts==V.present_dsl ? 1u : 2u);
    assert(sets[pool]>0 && samplers[pool]>=n); --sets[pool]; samplers[pool]-=n;
    *set=++allocations; return VK_SUCCESS;
}
__ALLOCATE__
int main(void) {
    V.dsl=1; V.present_dsl=2;
    for (unsigned i=0;i<9000;++i) assert(descriptor_alloc(V.dsl));
    assert(allocations==9000 && pools>16 && V.slots[0].dpool_capacity>=32);
    for (unsigned i=0;i<1000;++i) { assert(descriptor_alloc(V.present_dsl)); assert(descriptor_alloc(3)); }
    assert(allocations==11000);
    /* A fresh slot/pool exercises the set limit before the sampler limit. */
    free(V.slots[0].dpools); memset(&V.slots[0],0,sizeof V.slots[0]);
    unsigned old=pools;
    for (unsigned i=0;i<1025;++i) assert(descriptor_alloc(V.present_dsl));
    assert(pools==old+2);
    free(V.slots[0].dpools);
    puts("PASS Vulkan descriptors: 9000 draws, growth past 16 pools, sampler/set limits, mixed layouts");
    return 0;
}
