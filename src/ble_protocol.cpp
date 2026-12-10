#include "ble_protocol.h"

#include <string.h>

static uint16_t readLe16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void writeLe16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

void bleRpcRxInit(BleRpcRx &rx, uint8_t *buf, size_t cap) {
    rx.buf = buf;
    rx.cap = cap;
    bleRpcRxReset(rx);
}

void bleRpcRxReset(BleRpcRx &rx) {
    rx.active = false;
    rx.reqId = 0;
    rx.op = 0;
    rx.nextSeq = 0;
    rx.param = 0;
    rx.totalLen = 0;
    rx.received = 0;
}

BleRxResult bleRpcRxFeed(BleRpcRx &rx, const uint8_t *data, size_t len) {
    if (!data || len < BLE_RPC_CONT_HDR) {
        rx.active = false;
        return BLE_RX_ERROR;
    }

    uint8_t flags = data[0];
    uint8_t reqId = data[1];
    uint8_t op = data[2];
    uint8_t seq = data[3];

    if ((flags & BLE_FLAG_START) != 0) {
        if (len < BLE_RPC_START_HDR || seq != 0) {
            rx.active = false;
            return BLE_RX_ERROR;
        }
        uint16_t param = readLe16(data + 4);
        uint16_t totalLen = readLe16(data + 6);
        rx.reqId = reqId;
        rx.op = op;
        rx.param = param;
        rx.totalLen = totalLen;
        rx.received = 0;
        rx.nextSeq = 1;

        if (totalLen > rx.cap) {
            rx.active = false;
            return BLE_RX_TOO_BIG;
        }
        if (totalLen > 0 && !rx.buf) {
            rx.active = false;
            return BLE_RX_ERROR;
        }

        size_t payloadLen = len - BLE_RPC_START_HDR;
        if (payloadLen > totalLen) {
            rx.active = false;
            return BLE_RX_ERROR;
        }
        if (payloadLen > 0) {
            memcpy(rx.buf, data + BLE_RPC_START_HDR, payloadLen);
            rx.received = payloadLen;
        }

        if ((flags & BLE_FLAG_END) != 0) {
            rx.active = false;
            return (rx.received == rx.totalLen) ? BLE_RX_COMPLETE : BLE_RX_ERROR;
        }
        if (rx.received >= rx.totalLen) {
            rx.active = false;
            return BLE_RX_ERROR;
        }
        rx.active = true;
        return BLE_RX_INCOMPLETE;
    }

    if (!rx.active) return BLE_RX_ERROR;
    if (reqId != rx.reqId || op != rx.op || seq != rx.nextSeq) {
        rx.active = false;
        return BLE_RX_ERROR;
    }

    size_t payloadLen = len - BLE_RPC_CONT_HDR;
    if (rx.received + payloadLen > rx.totalLen) {
        rx.active = false;
        return BLE_RX_ERROR;
    }
    if (payloadLen > 0) {
        memcpy(rx.buf + rx.received, data + BLE_RPC_CONT_HDR, payloadLen);
        rx.received += payloadLen;
    }
    rx.nextSeq = (uint8_t)(rx.nextSeq + 1);

    if ((flags & BLE_FLAG_END) != 0) {
        rx.active = false;
        return (rx.received == rx.totalLen) ? BLE_RX_COMPLETE : BLE_RX_ERROR;
    }
    if (rx.received >= rx.totalLen) {
        rx.active = false;
        return BLE_RX_ERROR;
    }
    return BLE_RX_INCOMPLETE;
}

void bleRpcTxBegin(BleRpcTx &tx, uint8_t reqId, uint8_t op, uint16_t status,
                   const uint8_t *payload, size_t len) {
    tx.payload = payload;
    tx.totalLen = len > 0xffffu ? 0xffffu : len;
    tx.offset = 0;
    tx.reqId = reqId;
    tx.op = op;
    tx.seq = 0;
    tx.status = status;
    tx.started = false;
    tx.done = false;
}

size_t bleRpcTxNextChunk(BleRpcTx &tx, uint8_t *out, size_t maxChunkLen) {
    if (tx.done || !out || maxChunkLen <= BLE_RPC_START_HDR) {
        return 0;
    }

    if (!tx.started) {
        tx.started = true;
        size_t avail = maxChunkLen - BLE_RPC_START_HDR;
        size_t take = tx.totalLen < avail ? tx.totalLen : avail;
        bool isEnd = (take == tx.totalLen);

        out[0] = (uint8_t)(BLE_FLAG_START | (isEnd ? BLE_FLAG_END : 0));
        out[1] = tx.reqId;
        out[2] = tx.op;
        out[3] = 0;
        writeLe16(out + 4, tx.status);
        writeLe16(out + 6, (uint16_t)tx.totalLen);
        if (take > 0 && tx.payload) {
            memcpy(out + BLE_RPC_START_HDR, tx.payload, take);
        }
        tx.offset = take;
        tx.seq = 1;
        tx.done = isEnd;
        return BLE_RPC_START_HDR + take;
    }

    size_t avail = maxChunkLen - BLE_RPC_CONT_HDR;
    size_t rem = tx.totalLen - tx.offset;
    size_t take = rem < avail ? rem : avail;
    bool isEnd = (tx.offset + take == tx.totalLen);

    out[0] = isEnd ? BLE_FLAG_END : 0;
    out[1] = tx.reqId;
    out[2] = tx.op;
    out[3] = tx.seq;
    if (take > 0 && tx.payload) {
        memcpy(out + BLE_RPC_CONT_HDR, tx.payload + tx.offset, take);
    }
    tx.offset += take;
    tx.seq = (uint8_t)(tx.seq + 1);
    tx.done = isEnd;
    return BLE_RPC_CONT_HDR + take;
}

void bleLiveTxBegin(BleLiveTx &tx, uint8_t seq, const uint8_t *payload, size_t len,
                    size_t maxChunkLen) {
    tx.payload = payload;
    tx.totalLen = len;
    tx.offset = 0;
    tx.seq = seq;
    tx.idx = 0;
    if (maxChunkLen <= BLE_LIVE_HDR) {
        tx.chunkDataCap = 1;
        tx.totalChunks = 0;
        tx.done = true;
        return;
    }
    tx.chunkDataCap = maxChunkLen - BLE_LIVE_HDR;
    size_t chunks = (len == 0) ? 1 : (len + tx.chunkDataCap - 1) / tx.chunkDataCap;
    if (chunks > 255) {
        tx.totalChunks = 0;
        tx.done = true;
        return;
    }
    tx.totalChunks = (uint8_t)chunks;
    tx.done = false;
}

size_t bleLiveTxNextChunk(BleLiveTx &tx, uint8_t *out, size_t maxChunkLen) {
    if (tx.done || !out || maxChunkLen <= BLE_LIVE_HDR) {
        return 0;
    }
    size_t cap = tx.chunkDataCap;
    if (cap > maxChunkLen - BLE_LIVE_HDR) cap = maxChunkLen - BLE_LIVE_HDR;
    size_t rem = tx.totalLen - tx.offset;
    size_t take = rem < cap ? rem : cap;

    out[0] = tx.seq;
    out[1] = tx.idx;
    out[2] = tx.totalChunks;
    if (take > 0 && tx.payload) {
        memcpy(out + BLE_LIVE_HDR, tx.payload + tx.offset, take);
    }
    tx.offset += take;
    tx.idx++;
    if (tx.idx >= tx.totalChunks) {
        tx.done = true;
    }
    return BLE_LIVE_HDR + take;
}
