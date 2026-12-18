#include <assert.h>
#include <stdio.h>
#include "../android/host/pk_query_retry.h"

int main(void)
{
    static pk_query table[PK_QUERY_SLOTS];
    const uint8_t query[10] = {0xFE, 0xFD, 0, 1, 2, 3, 4, 0xFF, 0xFF, 0xFF}, other[10] = {0xFE, 0xFD, 1};
    pk_query q;
    pk_query_sent(table, 1, 7, 80, other, 10, 1000);        /* not a server query */
    assert(!pk_query_due(table, 1, 2000, &q));
    /* Lost: exactly two repeats of the same bytes, then nothing. */
    pk_query_sent(table, 1, 7, 80, query, 10, 1000);
    assert(!pk_query_due(table, 1, 1699, &q) && !pk_query_due(table, 2, 1700, &q));
    assert(pk_query_due(table, 1, 1700, &q) && q.address == 7 && q.port == 80 && q.size == 10 && !memcmp(q.data, query, 10));
    assert(!pk_query_due(table, 1, 1701, &q));
    assert(pk_query_due(table, 1, 2400, &q) && !pk_query_due(table, 1, 3000, &q) && !pk_query_due(table, 1, 9000, &q));
    /* Answered: no repeat; another port of the same host stays. */
    pk_query_sent(table, 1, 7, 80, query, 10, 10000);
    pk_query_sent(table, 1, 7, 81, query, 10, 10000);
    pk_query_answered(table, 1, 7, 80);
    assert(pk_query_due(table, 1, 10800, &q) && q.port == 81 && !pk_query_due(table, 1, 10800, &q));
    /* Asked again (Refresh): one entry, a new clock. */
    pk_query_sent(table, 1, 7, 81, query, 10, 11000);
    assert(!pk_query_due(table, 1, 11600, &q) && pk_query_due(table, 1, 11700, &q) && !pk_query_due(table, 1, 11700, &q));
    /* A stalled game repeats nothing after the engine has given up. */
    pk_query_sent(table, 1, 7, 82, query, 10, 20000);
    assert(!pk_query_due(table, 1, 22500, &q));
    /* A full table is left alone, and expired entries are reused. */
    for (int i = 0; i < PK_QUERY_SLOTS + 5; ++i) pk_query_sent(table, 1, 100 + i, 80, query, 10, 30000);
    int due = 0;
    while (pk_query_due(table, 1, 30700, &q)) ++due;
    assert(due == PK_QUERY_SLOTS);
    pk_query_sent(table, 1, 9, 80, query, 10, 40000);
    assert(pk_query_due(table, 1, 40700, &q) && q.address == 9);
    puts("PASS server queries: two repeats when unanswered, none after an answer or the timeout");
    return 0;
}
