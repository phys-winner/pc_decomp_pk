#include "../android/render/pkr_vk_swapchain.h"

#include <stdio.h>

static int failures;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

int main(void)
{
    const uint32_t limit = PKR_VK_MAX_IMAGES;
    expect(pkr_vk_swapchain_request(2, 0, limit) == 3, "min 2 with no max requests 3");
    expect(pkr_vk_swapchain_request(2, 3, limit) == 3, "min 2 max 3 requests 3");
    expect(pkr_vk_swapchain_request(3, 3, limit) == 3, "min 3 max 3 requests 3");
    expect(pkr_vk_swapchain_request(8, 0, limit) == 9, "min 8 with no max requests 9");
    expect(pkr_vk_swapchain_request(9, 0, limit) == 10, "min 9 with no max requests 10");
    expect(pkr_vk_swapchain_request(15, 0, limit) == 16, "min 15 with no max requests 16");
    expect(pkr_vk_swapchain_request(16, 0, limit) == 16, "min 16 with no max requests 16");
    expect(pkr_vk_swapchain_request(16, 16, limit) == 16, "min 16 max 16 requests 16");
    expect(pkr_vk_swapchain_request(17, 0, limit) == 17, "min 17 is preserved in the request");
    expect(pkr_vk_swapchain_request(8, 8, limit) == 8, "min 8 max 8 requests 8");

    expect(!pkr_vk_swapchain_accept(0, 8, limit), "failed count query refuses 8 images");
    expect(!pkr_vk_swapchain_accept(1, 0, limit), "empty swapchain is refused");
    expect(pkr_vk_swapchain_accept(1, 10, limit), "10 actual images fit");
    expect(pkr_vk_swapchain_accept(1, 16, limit), "16 actual images fit");
    expect(!pkr_vk_swapchain_accept(1, 17, limit), "17 actual images exceed capacity");
    expect(!pkr_vk_swapchain_list_complete(0, 10, 10), "incomplete list query fails even with matching count");
    expect(!pkr_vk_swapchain_list_complete(1, 8, 10), "short image list is refused");
    expect(pkr_vk_swapchain_list_complete(1, 10, 10), "all 10 images were listed");

    expect(pkr_vk_acquired_index_ok(7, 8), "index 7 fits 8 images");
    expect(!pkr_vk_acquired_index_ok(8, 8), "index 8 exceeds 8 images");
    expect(!pkr_vk_acquired_index_ok(9, 8), "index 9 exceeds 8 images");
    expect(pkr_vk_acquired_index_ok(7, 10), "index 7 fits 10 images");
    expect(pkr_vk_acquired_index_ok(8, 10), "index 8 fits 10 images");
    expect(pkr_vk_acquired_index_ok(9, 10), "TB373FU index 9 fits 10 images");

    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
