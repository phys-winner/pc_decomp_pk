#include "../native/frame_times.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    PortFrameTimes frames = PORT_FRAME_TIMES_INIT;
    int32_t out[PORT_FRAME_TIMES + 1];
    uint64_t ns = 1000;
    port_frame_presented(&frames, ns);
    assert(port_frame_times(&frames, out, 3) == 0 && out[2] == 0);
    port_frame_presented(&frames, ns += 16000u);
    assert(port_frame_times(&frames, out, 3) == 1 && out[0] == 0 && out[1] == 0 && out[2] == 16);
    port_frame_presented(&frames, ns - 1000u);

    for (uint32_t i = 1; i <= PORT_FRAME_TIMES + 1; ++i)
        port_frame_presented(&frames, ns += i * 1000u);
    assert(port_frame_times(&frames, out, PORT_FRAME_TIMES + 1) == PORT_FRAME_TIMES + 2);
    assert(out[0] == 0 && out[1] == 2 && out[PORT_FRAME_TIMES] == PORT_FRAME_TIMES + 1);
    port_frame_presented(&frames, ns + UINT64_C(3000000000000));
    assert(port_frame_times(&frames, out, 1) == PORT_FRAME_TIMES + 3 && out[0] == INT32_MAX);
    puts("PASS presented-frame interval history");
}
