#ifndef CITH_PAL_COOPNET_STREAM_H
#define CITH_PAL_COOPNET_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PAL_CN_HDR_SIZE = 12,
    PAL_CN_MAX_SEG = 1344,      /* 12 + 1344 = 1356 <= COOPNET_MAX_PAYLOAD_SIZE (1360) */
    PAL_CN_WIN = 32,
    PAL_CN_RETX_BASE_MS = 150,
    PAL_CN_RETX_MAX_MS = 600,
    PAL_CN_FLAG_DATA = 1,
    PAL_CN_FLAG_ACK = 2,
    PAL_CN_FLAG_FIN = 4,
};

typedef struct {
    bool in_use;
    uint32_t seq;
    uint16_t len;
    uint64_t sent_ms;
    uint32_t retx_count;
    uint8_t data[PAL_CN_MAX_SEG];
} PalCnSeg;

typedef struct {
    uint8_t *tx_buf;
    size_t tx_head;
    size_t tx_len;
    size_t tx_cap;

    uint32_t tx_una;
    uint32_t tx_nxt;
    PalCnSeg tx_win[PAL_CN_WIN];

    uint32_t rx_nxt;
    PalCnSeg rx_ooo[PAL_CN_WIN];
    bool ack_dirty;
    bool fin_queued;
    bool fin_sent;
    bool got_fin;
} PalCoopnetStream;

typedef bool (*PalCnSendFn)(void *ctx, const void *buf, size_t len);

void pal_cn_stream_init(PalCoopnetStream *s);
void pal_cn_stream_free(PalCoopnetStream *s);

/* Queue raw ordered bytes for reliable transmission. */
bool pal_cn_stream_write(PalCoopnetStream *s, const uint8_t *data, size_t len);

/* Queue a FIN packet (best-effort reliable close marker). */
void pal_cn_stream_queue_fin(PalCoopnetStream *s);

/* Returns true if there are unacknowledged segments or unsent queued bytes. */
bool pal_cn_stream_has_pending(const PalCoopnetStream *s);

/* Handle one incoming UDP datagram from coopnet_poll_packet.
 * Appends contiguous ordered bytes into (*rx, *rx_len, *rx_cap), capped at max_rx.
 * Returns 1 if ordered bytes were appended (or FIN received), 0 otherwise, -1 on error. */
int pal_cn_stream_on_packet(PalCoopnetStream *s, const uint8_t *pkt, size_t pkt_len,
                            uint8_t **rx, size_t *rx_len, size_t *rx_cap, size_t max_rx,
                            uint64_t now_ms);

/* Flush new window segments, retransmit expired segments, and send pending ACK. */
void pal_cn_stream_tick(PalCoopnetStream *s, PalCnSendFn send_fn, void *ctx, uint64_t now_ms);

#endif
