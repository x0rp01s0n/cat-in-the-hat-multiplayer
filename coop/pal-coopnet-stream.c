#include "pal-coopnet-stream.h"

#include <stdlib.h>
#include <string.h>

static void cn_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void cn_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t cn_get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t cn_get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void pal_cn_stream_init(PalCoopnetStream *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
}

void pal_cn_stream_free(PalCoopnetStream *s)
{
    if (!s) return;
    free(s->tx_buf);
    memset(s, 0, sizeof *s);
}

bool pal_cn_stream_write(PalCoopnetStream *s, const uint8_t *data, size_t len)
{
    if (!s) return false;
    if (len == 0) return true;
    if (!data) return false;

    /* Compact head offset once half the buffer is consumed. */
    if (s->tx_head > 0 && s->tx_head >= s->tx_cap / 2) {
        if (s->tx_len > 0)
            memmove(s->tx_buf, s->tx_buf + s->tx_head, s->tx_len);
        s->tx_head = 0;
    }

    size_t tail = s->tx_head + s->tx_len;
    if (tail + len > s->tx_cap) {
        if (s->tx_head > 0) {
            if (s->tx_len > 0)
                memmove(s->tx_buf, s->tx_buf + s->tx_head, s->tx_len);
            s->tx_head = 0;
            tail = s->tx_len;
        }
        if (tail + len > s->tx_cap) {
            size_t ncap = s->tx_cap ? s->tx_cap : 4096;
            while (ncap < tail + len) {
                if (ncap > (size_t)16 * 1024 * 1024) return false;
                ncap *= 2;
            }
            uint8_t *g = (uint8_t *)realloc(s->tx_buf, ncap);
            if (!g) return false;
            s->tx_buf = g;
            s->tx_cap = ncap;
        }
    }

    memcpy(s->tx_buf + tail, data, len);
    s->tx_len += len;
    return true;
}

void pal_cn_stream_queue_fin(PalCoopnetStream *s)
{
    if (s) s->fin_queued = true;
}

bool pal_cn_stream_has_pending(const PalCoopnetStream *s)
{
    if (!s) return false;
    if (s->tx_len > 0 || s->tx_una != s->tx_nxt) return true;
    if (s->fin_queued && !s->fin_sent) return true;
    return false;
}

static bool cn_rx_append(uint8_t **rx, size_t *rx_len, size_t *rx_cap, size_t max_rx,
                         const uint8_t *data, size_t len)
{
    if (len == 0) return true;
    if (*rx_len + len > max_rx) return false;
    if (*rx_len + len > *rx_cap) {
        size_t ncap = *rx_cap ? *rx_cap : 4096;
        while (ncap < *rx_len + len) ncap *= 2;
        uint8_t *g = (uint8_t *)realloc(*rx, ncap);
        if (!g) return false;
        *rx = g;
        *rx_cap = ncap;
    }
    memcpy(*rx + *rx_len, data, len);
    *rx_len += len;
    return true;
}

static bool send_wire_pkt(PalCnSendFn send_fn, void *ctx, uint8_t flags,
                          uint32_t seq, uint32_t ack, const uint8_t *payload, uint16_t len)
{
    uint8_t wire[PAL_CN_HDR_SIZE + PAL_CN_MAX_SEG];
    if (len > PAL_CN_MAX_SEG) return false;
    wire[0] = flags;
    wire[1] = 0;
    cn_put_be16(wire + 2, len);
    cn_put_be32(wire + 4, seq);
    cn_put_be32(wire + 8, ack);
    if (len > 0 && payload)
        memcpy(wire + PAL_CN_HDR_SIZE, payload, len);
    return send_fn(ctx, wire, (size_t)PAL_CN_HDR_SIZE + len);
}

int pal_cn_stream_on_packet(PalCoopnetStream *s, const uint8_t *pkt, size_t pkt_len,
                            uint8_t **rx, size_t *rx_len, size_t *rx_cap, size_t max_rx,
                            uint64_t now_ms)
{
    (void)now_ms;
    if (!s || !pkt || pkt_len < PAL_CN_HDR_SIZE) return -1;

    uint8_t flags = pkt[0];
    uint16_t dlen = cn_get_be16(pkt + 2);
    uint32_t seq = cn_get_be32(pkt + 4);
    uint32_t ack = cn_get_be32(pkt + 8);
    if (dlen > PAL_CN_MAX_SEG || pkt_len != (size_t)PAL_CN_HDR_SIZE + dlen)
        return -1;

    const uint8_t *payload = pkt + PAL_CN_HDR_SIZE;
    int got_data = 0;

    if (flags & PAL_CN_FLAG_ACK) {
        while (s->tx_una != s->tx_nxt) {
            PalCnSeg *seg = &s->tx_win[s->tx_una % PAL_CN_WIN];
            if (!seg->in_use || seg->seq != s->tx_una) break;
            if ((int32_t)(ack - s->tx_una) <= 0) break;
            seg->in_use = false;
            s->tx_una++;
        }
    }

    if (flags & PAL_CN_FLAG_DATA) {
        s->ack_dirty = true;
        uint32_t diff = seq - s->rx_nxt;
        if (diff == 0) {
            if (!cn_rx_append(rx, rx_len, rx_cap, max_rx, payload, dlen))
                return -1;
            s->rx_nxt++;
            got_data = 1;
            for (;;) {
                PalCnSeg *ooo = &s->rx_ooo[s->rx_nxt % PAL_CN_WIN];
                if (!ooo->in_use || ooo->seq != s->rx_nxt) break;
                if (!cn_rx_append(rx, rx_len, rx_cap, max_rx, ooo->data, ooo->len))
                    return -1;
                ooo->in_use = false;
                s->rx_nxt++;
            }
        } else if (diff < PAL_CN_WIN) {
            PalCnSeg *ooo = &s->rx_ooo[seq % PAL_CN_WIN];
            if (!ooo->in_use || ooo->seq != seq) {
                ooo->in_use = true;
                ooo->seq = seq;
                ooo->len = dlen;
                if (dlen > 0) memcpy(ooo->data, payload, dlen);
            }
        }
    }

    if (flags & PAL_CN_FLAG_FIN) {
        s->got_fin = true;
        s->ack_dirty = true;
        got_data = 1;
    }

    return got_data;
}

void pal_cn_stream_tick(PalCoopnetStream *s, PalCnSendFn send_fn, void *ctx, uint64_t now_ms)
{
    if (!s || !send_fn) return;
    bool sent_any = false;

    /* Fill available sliding-window slots with new queued bytes. */
    while (s->tx_len > 0 && (uint32_t)(s->tx_nxt - s->tx_una) < PAL_CN_WIN) {
        size_t chunk = s->tx_len < PAL_CN_MAX_SEG ? s->tx_len : PAL_CN_MAX_SEG;
        uint32_t seq = s->tx_nxt;
        PalCnSeg *seg = &s->tx_win[seq % PAL_CN_WIN];
        if (seg->in_use) break;

        seg->in_use = true;
        seg->seq = seq;
        seg->len = (uint16_t)chunk;
        seg->sent_ms = now_ms;
        seg->retx_count = 0;
        memcpy(seg->data, s->tx_buf + s->tx_head, chunk);

        s->tx_head += chunk;
        s->tx_len -= chunk;
        s->tx_nxt++;

        if (send_wire_pkt(send_fn, ctx, (uint8_t)(PAL_CN_FLAG_DATA | PAL_CN_FLAG_ACK),
                          seg->seq, s->rx_nxt, seg->data, seg->len)) {
            sent_any = true;
            s->ack_dirty = false;
        } else {
            /* Retry promptly on next tick. */
            seg->sent_ms = now_ms >= PAL_CN_RETX_BASE_MS ? now_ms - PAL_CN_RETX_BASE_MS : 0;
            break;
        }
    }

    if (s->tx_len == 0 && s->tx_head > 0)
        s->tx_head = 0;

    /* Retransmit any unacknowledged segments whose timer has expired. */
    uint32_t unacked = s->tx_nxt - s->tx_una;
    for (uint32_t i = 0; i < unacked && i < PAL_CN_WIN; ++i) {
        uint32_t seq = s->tx_una + i;
        PalCnSeg *seg = &s->tx_win[seq % PAL_CN_WIN];
        if (!seg->in_use || seg->seq != seq) continue;
        uint32_t shift = seg->retx_count > 2 ? 2 : seg->retx_count;
        uint64_t rto = (uint64_t)PAL_CN_RETX_BASE_MS << shift;
        if (rto > PAL_CN_RETX_MAX_MS) rto = PAL_CN_RETX_MAX_MS;
        if (now_ms >= seg->sent_ms && now_ms - seg->sent_ms >= rto) {
            if (send_wire_pkt(send_fn, ctx, (uint8_t)(PAL_CN_FLAG_DATA | PAL_CN_FLAG_ACK),
                              seg->seq, s->rx_nxt, seg->data, seg->len)) {
                seg->sent_ms = now_ms;
                seg->retx_count++;
                sent_any = true;
                s->ack_dirty = false;
            } else {
                break;
            }
        }
    }

    /* Send FIN once all data segments are drained/queued. */
    if (s->fin_queued && !s->fin_sent && s->tx_len == 0 && s->tx_una == s->tx_nxt) {
        if (send_wire_pkt(send_fn, ctx, (uint8_t)(PAL_CN_FLAG_FIN | PAL_CN_FLAG_ACK),
                          s->tx_nxt, s->rx_nxt, NULL, 0)) {
            s->fin_sent = true;
            sent_any = true;
            s->ack_dirty = false;
        }
    }

    if (s->ack_dirty && !sent_any) {
        if (send_wire_pkt(send_fn, ctx, PAL_CN_FLAG_ACK, 0, s->rx_nxt, NULL, 0))
            s->ack_dirty = false;
    }
}
