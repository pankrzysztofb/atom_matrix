#include "ble_protocol.h"

#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

static void runRpcRoundTrip(uint8_t reqId, uint8_t op, uint16_t status,
                            const std::string &payload, size_t maxChunkLen) {
    BleRpcTx tx;
    bleRpcTxBegin(tx, reqId, op, status,
                  reinterpret_cast<const uint8_t *>(payload.data()), payload.size());

    std::vector<uint8_t> rxBuf(payload.size() + 16, 0);
    BleRpcRx rx;
    bleRpcRxInit(rx, rxBuf.data(), rxBuf.size());

    std::vector<uint8_t> chunk(maxChunkLen, 0);
    BleRxResult last = BLE_RX_INCOMPLETE;
    int chunks = 0;

    while (!tx.done) {
        size_t n = bleRpcTxNextChunk(tx, chunk.data(), maxChunkLen);
        TEST_ASSERT_GREATER_THAN(0, n);
        TEST_ASSERT_LESS_OR_EQUAL(maxChunkLen, n);
        last = bleRpcRxFeed(rx, chunk.data(), n);
        chunks++;
        if (!tx.done) {
            TEST_ASSERT_EQUAL_UINT8(BLE_RX_INCOMPLETE, last);
        }
    }

    TEST_ASSERT_GREATER_THAN(0, chunks);
    TEST_ASSERT_EQUAL_UINT8(BLE_RX_COMPLETE, last);
    TEST_ASSERT_EQUAL_UINT8(reqId, rx.reqId);
    TEST_ASSERT_EQUAL_UINT8(op, rx.op);
    TEST_ASSERT_EQUAL_UINT16(status, rx.param);
    TEST_ASSERT_EQUAL_UINT16(payload.size(), rx.totalLen);
    TEST_ASSERT_EQUAL_UINT32(payload.size(), rx.received);
    if (!payload.empty()) {
        TEST_ASSERT_EQUAL_MEMORY(payload.data(), rxBuf.data(), payload.size());
    }
}

void test_empty_rpc_single_chunk() {
    runRpcRoundTrip(7, BLE_OP_STATUS, 200, "", 20);
    runRpcRoundTrip(8, BLE_OP_BTFORGET, 200, "", 182);
}

void test_large_rpc_mtu23_seq_wrap() {
    // 4500 B przy MTU 23 (max 20 B / paczkę -> 16 B payloadu w CONT) = >280 paczek,
    // więc numer sekwencyjny seq zawija się przez 255 -> 0.
    std::string payload;
    payload.reserve(4500);
    for (int i = 0; i < 4500; i++) {
        payload.push_back(static_cast<char>('a' + (i % 26)));
    }
    runRpcRoundTrip(42, BLE_OP_UPLOAD, 0, payload, 20);
}

void test_large_rpc_mtu185() {
    std::string payload(11900, 'x');
    payload[0] = '{';
    payload[payload.size() - 1] = '}';
    runRpcRoundTrip(99, BLE_OP_UPLOAD, 200, payload, 182);
}

void test_rpc_too_big_rejected() {
    uint8_t rxBuf[64];
    BleRpcRx rx;
    bleRpcRxInit(rx, rxBuf, sizeof(rxBuf));

    std::string payload(100, 'Z');
    BleRpcTx tx;
    bleRpcTxBegin(tx, 5, BLE_OP_UPLOAD, 0,
                  reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    uint8_t chunk[20];
    size_t n = bleRpcTxNextChunk(tx, chunk, sizeof(chunk));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_UINT8(BLE_RX_TOO_BIG, bleRpcRxFeed(rx, chunk, n));
    TEST_ASSERT_EQUAL_UINT8(5, rx.reqId);
    TEST_ASSERT_EQUAL_UINT8(BLE_OP_UPLOAD, rx.op);
    TEST_ASSERT_EQUAL_UINT16(100, rx.totalLen);
}

void test_rpc_bad_seq_recovers_on_next_start() {
    uint8_t rxBuf[128];
    BleRpcRx rx;
    bleRpcRxInit(rx, rxBuf, sizeof(rxBuf));

    std::string big(40, 'A');
    BleRpcTx tx;
    bleRpcTxBegin(tx, 11, BLE_OP_PADMAP_SET, 0,
                  reinterpret_cast<const uint8_t *>(big.data()), big.size());

    uint8_t c0[20], c1[20], c2[20];
    size_t n0 = bleRpcTxNextChunk(tx, c0, sizeof(c0));
    size_t n1 = bleRpcTxNextChunk(tx, c1, sizeof(c1));
    size_t n2 = bleRpcTxNextChunk(tx, c2, sizeof(c2));
    (void)n1;

    TEST_ASSERT_EQUAL_UINT8(BLE_RX_INCOMPLETE, bleRpcRxFeed(rx, c0, n0));
    // Pomiń paczkę c1 i podaj c2 -> wykryty błąd sekwencji.
    TEST_ASSERT_EQUAL_UINT8(BLE_RX_ERROR, bleRpcRxFeed(rx, c2, n2));

    // Kolejne żądanie START powinno bez problemu się złożyć.
    std::string ok = "{\"ok\":true}";
    BleRpcTx tx2;
    bleRpcTxBegin(tx2, 12, BLE_OP_STATUS, 200,
                  reinterpret_cast<const uint8_t *>(ok.data()), ok.size());
    uint8_t out[64];
    size_t m = bleRpcTxNextChunk(tx2, out, sizeof(out));
    TEST_ASSERT_EQUAL_UINT8(BLE_RX_COMPLETE, bleRpcRxFeed(rx, out, m));
    TEST_ASSERT_EQUAL_UINT32(ok.size(), rx.received);
    TEST_ASSERT_EQUAL_MEMORY(ok.data(), rxBuf, ok.size());
}

void test_live_tx_chunking_mtu23_and_mtu185() {
    const std::string frame = "{\"pad\":1,\"b\":5,\"bl\":5,\"ab\":0,\"abl\":0,\"ax\":[10,-20,0,0],\"sv\":[90,-1,-1,-1],\"m\":[40,0]}";

    for (size_t maxChunk : {size_t(20), size_t(182)}) {
        BleLiveTx ltx;
        bleLiveTxBegin(ltx, 33, reinterpret_cast<const uint8_t *>(frame.data()), frame.size(), maxChunk);
        TEST_ASSERT_FALSE(ltx.done);

        std::string reassembled;
        uint8_t expectedIdx = 0;
        uint8_t expectedTotal = ltx.totalChunks;
        uint8_t out[200];

        while (!ltx.done) {
            size_t n = bleLiveTxNextChunk(ltx, out, maxChunk);
            TEST_ASSERT_GREATER_THAN(BLE_LIVE_HDR, n);
            TEST_ASSERT_LESS_OR_EQUAL(maxChunk, n);
            TEST_ASSERT_EQUAL_UINT8(33, out[0]);
            TEST_ASSERT_EQUAL_UINT8(expectedIdx, out[1]);
            TEST_ASSERT_EQUAL_UINT8(expectedTotal, out[2]);
            reassembled.append(reinterpret_cast<const char *>(out + BLE_LIVE_HDR), n - BLE_LIVE_HDR);
            expectedIdx++;
        }
        TEST_ASSERT_EQUAL_UINT8(expectedTotal, expectedIdx);
        TEST_ASSERT_EQUAL_STRING(frame.c_str(), reassembled.c_str());
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_empty_rpc_single_chunk);
    RUN_TEST(test_large_rpc_mtu23_seq_wrap);
    RUN_TEST(test_large_rpc_mtu185);
    RUN_TEST(test_rpc_too_big_rejected);
    RUN_TEST(test_rpc_bad_seq_recovers_on_next_start);
    RUN_TEST(test_live_tx_chunking_mtu23_and_mtu185);
    return UNITY_END();
}
