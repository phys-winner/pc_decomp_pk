#ifndef PKR_VK_SWAPCHAIN_H
#define PKR_VK_SWAPCHAIN_H

#include <stdint.h>

/* Android WSI can add undequeued buffers. On the TB373FU a request for 8 can
 * produce more than 8 images, and any of their indices can be acquired. */
#define PKR_VK_MAX_IMAGES 16

static inline uint32_t pkr_vk_swapchain_request(uint32_t min_images, uint32_t max_images, uint32_t limit)
{
    uint32_t count = min_images + 1;
    if (max_images && count > max_images) count = max_images;
    /* Keep the surface minimum (8, then 9 on the TB373FU). Reject excess images after creation. */
    if (count > limit) count = min_images > limit ? min_images : limit;
    return count;
}

static inline int pkr_vk_swapchain_accept(int query_result_ok, uint32_t images, uint32_t limit)
{
    return query_result_ok && images > 0 && images <= limit;
}

static inline int pkr_vk_swapchain_list_complete(int query_result_ok, uint32_t listed, uint32_t expected)
{
    return query_result_ok && listed == expected;
}

static inline int pkr_vk_acquired_index_ok(uint32_t index, uint32_t count)
{
    return index < count;
}

#endif
