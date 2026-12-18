#ifndef PK_QUERY_RETRY_H
#define PK_QUERY_RETRY_H
#include <stdint.h>
#include <string.h>

/* The engine asks each server of the list once over UDP (GameSpy QR2, FE FD 00) and drops
 * it after 2500 ms without an answer, so one lost packet hides a live server until Refresh.
 * An unanswered query is sent again at 700 and 1400 ms. The engine ignores a second answer:
 * it accepts one only while the query is in its queue. Asking again through the engine is
 * not safe: it adds the same server record to its list twice. */
#define PK_QUERY_SLOTS 32
#define PK_QUERY_BYTES 64

typedef struct {
    uint32_t socket, address;
    uint16_t port;
    uint8_t size, sends;                    /* sends 0: free */
    uint64_t first_ms;
    uint8_t data[PK_QUERY_BYTES];
} pk_query;

/* A datagram was sent. */
static void pk_query_sent(pk_query *table, uint32_t socket, uint32_t address, uint16_t port,
                          const uint8_t *data, uint32_t size, uint64_t now)
{
    if (size < 8 || size > PK_QUERY_BYTES || data[0] != 0xFE || data[1] != 0xFD || data[2]) return;
    pk_query *q = NULL;
    for (int i = 0; i < PK_QUERY_SLOTS; ++i) {
        pk_query *p = &table[i];
        if (p->sends && now - p->first_ms >= 2500) p->sends = 0;
        if (p->sends && p->socket == socket && p->address == address && p->port == port) { q = p; break; }
        if (!p->sends && !q) q = p;
    }
    if (!q) return;                         /* full: this query goes out once, as before */
    *q = (pk_query){.socket = socket, .address = address, .port = port, .size = (uint8_t)size, .sends = 1, .first_ms = now};
    memcpy(q->data, data, size);
}

/* A datagram came from this address. */
static void pk_query_answered(pk_query *table, uint32_t socket, uint32_t address, uint16_t port)
{
    for (int i = 0; i < PK_QUERY_SLOTS; ++i)
        if (table[i].sends && table[i].socket == socket && table[i].address == address && table[i].port == port)
            table[i].sends = 0;
}

/* The next query to send again on this socket, copied to out; 0 when none is due. */
static int pk_query_due(pk_query *table, uint32_t socket, uint64_t now, pk_query *out)
{
    for (int i = 0; i < PK_QUERY_SLOTS; ++i) {
        pk_query *q = &table[i];
        if (!q->sends || q->socket != socket) continue;
        uint64_t age = now - q->first_ms;
        if (age >= 2500) { q->sends = 0; continue; }
        if (q->sends > 2 || age < 700u * q->sends) continue;
        ++q->sends;
        *out = *q;
        return 1;
    }
    return 0;
}
#endif
