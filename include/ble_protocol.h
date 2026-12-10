#pragma once

#include <stddef.h>
#include <stdint.h>

// Atom Studio BLE GATT — UUID-y serwisu i charakterystyk (wspólny kontrakt z web_editor/index.html)
static constexpr const char *ATOM_BLE_SERVICE_UUID_STR = "a70a0001-570d-4a70-8b01-000000000001";
static constexpr const char *ATOM_BLE_RX_UUID_STR = "a70a0002-570d-4a70-8b01-000000000001";
static constexpr const char *ATOM_BLE_TX_UUID_STR = "a70a0003-570d-4a70-8b01-000000000001";
static constexpr const char *ATOM_BLE_LIVE_UUID_STR = "a70a0004-570d-4a70-8b01-000000000001";

// Kolejność big-endian (kanoniczna, wymagana przez btstack att_db_util_add_*_uuid128)
static constexpr uint8_t ATOM_BLE_SERVICE_UUID_BE[16] = {
    0xa7, 0x0a, 0x00, 0x01, 0x57, 0x0d, 0x4a, 0x70,
    0x8b, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
};
static constexpr uint8_t ATOM_BLE_RX_UUID_BE[16] = {
    0xa7, 0x0a, 0x00, 0x02, 0x57, 0x0d, 0x4a, 0x70,
    0x8b, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
};
static constexpr uint8_t ATOM_BLE_TX_UUID_BE[16] = {
    0xa7, 0x0a, 0x00, 0x03, 0x57, 0x0d, 0x4a, 0x70,
    0x8b, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
};
static constexpr uint8_t ATOM_BLE_LIVE_UUID_BE[16] = {
    0xa7, 0x0a, 0x00, 0x04, 0x57, 0x0d, 0x4a, 0x70,
    0x8b, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
};

enum BleStudioOp : uint8_t {
    BLE_OP_STATUS = 1,
    BLE_OP_PROGRAM = 2,
    BLE_OP_UPLOAD = 3,
    BLE_OP_LOG = 4,
    BLE_OP_BTFORGET = 5,
    BLE_OP_PADMAP_GET = 6,
    BLE_OP_PADMAP_SET = 7,
    BLE_OP_LIVE_CFG = 8,
};

static constexpr uint8_t BLE_FLAG_START = 0x01;
static constexpr uint8_t BLE_FLAG_END = 0x02;

static constexpr size_t BLE_RPC_START_HDR = 8;
static constexpr size_t BLE_RPC_CONT_HDR = 4;
static constexpr size_t BLE_LIVE_HDR = 3;

static constexpr uint16_t BLE_LIVE_PARAM_IMU = 0x0001;
static constexpr uint16_t BLE_LIVE_PARAM_SNAPSHOT = 0x0002;

enum BleRxResult : uint8_t {
    BLE_RX_INCOMPLETE = 0,
    BLE_RX_COMPLETE = 1,
    BLE_RX_TOO_BIG = 2,
    BLE_RX_ERROR = 3,
};

struct BleRpcRx {
    uint8_t *buf = nullptr;
    size_t cap = 0;
    bool active = false;
    uint8_t reqId = 0;
    uint8_t op = 0;
    uint8_t nextSeq = 0;
    uint16_t param = 0;
    uint16_t totalLen = 0;
    size_t received = 0;
};

struct BleRpcTx {
    const uint8_t *payload = nullptr;
    size_t totalLen = 0;
    size_t offset = 0;
    uint8_t reqId = 0;
    uint8_t op = 0;
    uint8_t seq = 0;
    uint16_t status = 200;
    bool started = false;
    bool done = true;
};

struct BleLiveTx {
    const uint8_t *payload = nullptr;
    size_t totalLen = 0;
    size_t offset = 0;
    size_t chunkDataCap = 17;
    uint8_t seq = 0;
    uint8_t idx = 0;
    uint8_t totalChunks = 0;
    bool done = true;
};

void bleRpcRxInit(BleRpcRx &rx, uint8_t *buf, size_t cap);
void bleRpcRxReset(BleRpcRx &rx);
BleRxResult bleRpcRxFeed(BleRpcRx &rx, const uint8_t *data, size_t len);

void bleRpcTxBegin(BleRpcTx &tx, uint8_t reqId, uint8_t op, uint16_t status,
                   const uint8_t *payload, size_t len);
size_t bleRpcTxNextChunk(BleRpcTx &tx, uint8_t *out, size_t maxChunkLen);

void bleLiveTxBegin(BleLiveTx &tx, uint8_t seq, const uint8_t *payload, size_t len,
                    size_t maxChunkLen);
size_t bleLiveTxNextChunk(BleLiveTx &tx, uint8_t *out, size_t maxChunkLen);
