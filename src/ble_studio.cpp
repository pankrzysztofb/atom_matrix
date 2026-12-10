#include "ble_studio.h"

#include <Arduino.h>
#include <btstack.h>
#include <ble/att_db_util.h>
#include <bt/uni_bt_service.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// General Discoverable (0x02) | BR/EDR Not Supported (0x04) —
// sygnalizuje macOS/Chrome czysty profil LE GATT bez próby łączenia BR/EDR.
constexpr uint8_t kAdvFlags = 0x06;
constexpr uint16_t kAdvIntMin = 0x00A0;  // 100 ms
constexpr uint16_t kAdvIntMax = 0x0120;  // 180 ms
constexpr size_t kAdvPrimaryNameMaxLen = 8;
constexpr size_t kLiveFrameMax = 512;
constexpr size_t kAttChunkBufMax = 517;

SemaphoreHandle_t gMutex = nullptr;
bool gInitialized = false;
bool gBtstackReady = false;

char gDeviceName[20] = "Atom-Studio";
uint8_t gAdvData[31];
uint8_t gAdvDataLen = 0;
uint8_t gScanRspData[31];
uint8_t gScanRspDataLen = 0;

uint16_t gHandleDeviceName = 0;
uint16_t gHandleServiceChanged = 0;
uint16_t gHandleServiceChangedCccd = 0;
uint16_t gHandleCmdRx = 0;
uint16_t gHandleRspTx = 0;
uint16_t gHandleRspTxCccd = 0;
uint16_t gHandleLiveTx = 0;
uint16_t gHandleLiveTxCccd = 0;

hci_con_handle_t gClientHandle = HCI_CON_HANDLE_INVALID;
uint16_t gAttMtu = ATT_DEFAULT_MTU;
uint16_t gServiceChangedCccdVal = 0;
uint16_t gRspCccdVal = 0;
uint16_t gLiveCccdVal = 0;
bool gLiveWantsImu = false;
bool gLiveSnapshotRequested = false;

// Bufor składania przychodzącego RPC (używany w wątku BTstack).
uint8_t *gRxBuf = nullptr;
size_t gRxCap = 0;
BleRpcRx gRxState;

// Jedno oczekujące zlecenie RPC przekazywane z wątku BTstack do loop().
bool gPendingReqReady = false;
BleStudioRequest gPendingReq;

// Kolejka TX odpowiedzi RPC (wypełniana z loop(), wysyłana w BTstack).
std::string gRspBuf;
BleRpcTx gRspTx;
bool gRspActive = false;

// Pojedynczy najnowszy slot telemetrii Live View (nadpisywany bez kolejkowania starych ramek).
uint8_t gLivePendingBuf[kLiveFrameMax];
size_t gLivePendingLen = 0;
uint8_t gLivePendingSeq = 0;
bool gLivePendingReady = false;

uint8_t gLiveActiveBuf[kLiveFrameMax];
size_t gLiveActiveLen = 0;
BleLiveTx gLiveTx;

// Pierścień krótkich notatek zdarzeń BLE (do zapisu w /session.log z wątku Arduino).
constexpr int kNoteSlots = 6;
char gNotes[kNoteSlots][48];
int gNoteW = 0;
int gNoteR = 0;

btstack_context_callback_registration_t gStartReg;
btstack_context_callback_registration_t gTxKickReg;
btstack_context_callback_registration_t gDiscReg;
bool gTxKickQueued = false;
bool gDiscQueued = false;

void pushNoteLocked(const char *text) {
    int next = (gNoteW + 1) % kNoteSlots;
    if (next == gNoteR) gNoteR = (gNoteR + 1) % kNoteSlots;
    strncpy(gNotes[gNoteW], text, sizeof(gNotes[gNoteW]) - 1);
    gNotes[gNoteW][sizeof(gNotes[gNoteW]) - 1] = '\0';
    gNoteW = next;
}

size_t currentMaxAttPayloadLocked() {
    uint16_t mtu = gAttMtu;
    if (mtu < ATT_DEFAULT_MTU) mtu = ATT_DEFAULT_MTU;
    if (mtu > kAttChunkBufMax) mtu = kAttChunkBufMax;
    size_t maxPayload = (size_t)(mtu - 3);
    if (maxPayload < 20) maxPayload = 20;
    return maxPayload;
}

bool hasTxWorkLocked() {
    if (gClientHandle == HCI_CON_HANDLE_INVALID) return false;
    if (gRspActive && (gRspCccdVal & 0x0001u) && !gRspTx.done) return true;
    if ((gLiveCccdVal & 0x0001u) && (!gLiveTx.done || gLivePendingReady)) return true;
    return false;
}

void onTxKickBtstack(void *) {
    hci_con_handle_t handle = HCI_CON_HANDLE_INVALID;
    bool needSend = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        gTxKickQueued = false;
        handle = gClientHandle;
        needSend = hasTxWorkLocked();
        xSemaphoreGive(gMutex);
    }
    if (needSend && handle != HCI_CON_HANDLE_INVALID) {
        att_server_request_can_send_now_event(handle);
    }
}

void scheduleTxKickLocked() {
    if (!gBtstackReady || gTxKickQueued || gClientHandle == HCI_CON_HANDLE_INVALID) return;
    gTxKickQueued = true;
    gTxKickReg.callback = &onTxKickBtstack;
    gTxKickReg.context = nullptr;
    btstack_run_loop_execute_on_main_thread(&gTxKickReg);
}

void onDisconnectClientBtstack(void *) {
    hci_con_handle_t handle = HCI_CON_HANDLE_INVALID;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        gDiscQueued = false;
        handle = gClientHandle;
        xSemaphoreGive(gMutex);
    }
    if (handle != HCI_CON_HANDLE_INVALID) {
        gap_disconnect(handle);
    }
}

void buildAdvertisingPackets() {
    size_t fullLen = strlen(gDeviceName);
    if (fullLen > 19) fullLen = 19;
    size_t primaryLen = fullLen <= kAdvPrimaryNameMaxLen ? fullLen : kAdvPrimaryNameMaxLen;

    uint8_t svcUuidLe[16];
    reverse_128(ATOM_BLE_SERVICE_UUID_BE, svcUuidLe);

    uint8_t pos = 0;
    memset(gAdvData, 0, sizeof(gAdvData));
    gAdvData[pos++] = 2;
    gAdvData[pos++] = BLUETOOTH_DATA_TYPE_FLAGS;
    gAdvData[pos++] = kAdvFlags;

    gAdvData[pos++] = 17;
    gAdvData[pos++] = BLUETOOTH_DATA_TYPE_COMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS;
    memcpy(gAdvData + pos, svcUuidLe, 16);
    pos += 16;

    gAdvData[pos++] = (uint8_t)(1 + primaryLen);
    gAdvData[pos++] = (fullLen <= kAdvPrimaryNameMaxLen)
                          ? BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME
                          : BLUETOOTH_DATA_TYPE_SHORTENED_LOCAL_NAME;
    if (primaryLen > 0) {
        memcpy(gAdvData + pos, gDeviceName, primaryLen);
        pos += (uint8_t)primaryLen;
    }
    gAdvDataLen = pos;

    memset(gScanRspData, 0, sizeof(gScanRspData));
    gScanRspData[0] = (uint8_t)(1 + fullLen);
    gScanRspData[1] = BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME;
    if (fullLen > 0) {
        memcpy(gScanRspData + 2, gDeviceName, fullLen);
    }
    gScanRspDataLen = (uint8_t)(2 + fullLen);
}

uint16_t attReadCallback(hci_con_handle_t connectionHandle, uint16_t attHandle,
                         uint16_t offset, uint8_t *buffer, uint16_t bufferSize) {
    if (attHandle == gHandleDeviceName) {
        return att_read_callback_handle_blob(
            (const uint8_t *)gDeviceName, (uint16_t)strlen(gDeviceName), offset, buffer, bufferSize);
    }
    if (attHandle == gHandleServiceChangedCccd) {
        uint16_t val = 0;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) val = gServiceChangedCccdVal;
            xSemaphoreGive(gMutex);
        }
        return att_read_callback_handle_little_endian_16(val, offset, buffer, bufferSize);
    }
    if (attHandle == gHandleRspTxCccd) {
        uint16_t val = 0;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) val = gRspCccdVal;
            xSemaphoreGive(gMutex);
        }
        return att_read_callback_handle_little_endian_16(val, offset, buffer, bufferSize);
    }
    if (attHandle == gHandleLiveTxCccd) {
        uint16_t val = 0;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) val = gLiveCccdVal;
            xSemaphoreGive(gMutex);
        }
        return att_read_callback_handle_little_endian_16(val, offset, buffer, bufferSize);
    }
    return 0;
}

int attWriteCallback(hci_con_handle_t connectionHandle, uint16_t attHandle,
                     uint16_t transactionMode, uint16_t offset,
                     uint8_t *buffer, uint16_t bufferSize) {
    if (transactionMode != ATT_TRANSACTION_MODE_NONE) return 0;
    if (offset != 0) return ATT_ERROR_INVALID_OFFSET;

    if (attHandle == gHandleServiceChangedCccd) {
        if (bufferSize != 2) return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) {
                gServiceChangedCccdVal = little_endian_read_16(buffer, 0);
            }
            xSemaphoreGive(gMutex);
        }
        return 0;
    }

    if (attHandle == gHandleRspTxCccd) {
        if (bufferSize != 2) return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH;
        bool needKick = false;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) {
                gRspCccdVal = little_endian_read_16(buffer, 0);
                needKick = hasTxWorkLocked();
            }
            xSemaphoreGive(gMutex);
        }
        if (needKick) att_server_request_can_send_now_event(connectionHandle);
        return 0;
    }

    if (attHandle == gHandleLiveTxCccd) {
        if (bufferSize != 2) return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH;
        bool needKick = false;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (connectionHandle == gClientHandle) {
                gLiveCccdVal = little_endian_read_16(buffer, 0);
                if ((gLiveCccdVal & 0x0001u) == 0) {
                    gLivePendingReady = false;
                    gLiveTx.done = true;
                } else {
                    gLiveSnapshotRequested = true;
                    needKick = hasTxWorkLocked();
                }
            }
            xSemaphoreGive(gMutex);
        }
        if (needKick) att_server_request_can_send_now_event(connectionHandle);
        return 0;
    }

    if (attHandle == gHandleCmdRx) {
        bool requestCanSend = false;
        if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            if (connectionHandle == gClientHandle) {
                BleRxResult res = bleRpcRxFeed(gRxState, buffer, bufferSize);
                if (res == BLE_RX_COMPLETE) {
                    if (gRxState.op == BLE_OP_LIVE_CFG) {
                        gLiveWantsImu = (gRxState.param & BLE_LIVE_PARAM_IMU) != 0;
                        if (gRxState.param & BLE_LIVE_PARAM_SNAPSHOT) {
                            gLiveSnapshotRequested = true;
                        }
                        static const char kOkJson[] = "{\"ok\":true}";
                        gRspBuf.assign(kOkJson, sizeof(kOkJson) - 1);
                        bleRpcTxBegin(gRspTx, gRxState.reqId, gRxState.op, 200,
                                      (const uint8_t *)gRspBuf.data(), gRspBuf.size());
                        gRspActive = true;
                        requestCanSend = (gRspCccdVal & 0x0001u) != 0;
                    } else if (!gPendingReqReady) {
                        gPendingReq.reqId = gRxState.reqId;
                        gPendingReq.op = gRxState.op;
                        gPendingReq.param = gRxState.param;
                        gPendingReq.totalLen = gRxState.totalLen;
                        gPendingReq.tooBig = false;
                        if (gRxState.received > 0 && gRxBuf) {
                            gPendingReq.body.assign((const char *)gRxBuf, gRxState.received);
                        } else {
                            gPendingReq.body.clear();
                        }
                        gPendingReqReady = true;
                    } else {
                        static const char kBusyJson[] = "{\"ok\":false,\"error\":\"busy\"}";
                        gRspBuf.assign(kBusyJson, sizeof(kBusyJson) - 1);
                        bleRpcTxBegin(gRspTx, gRxState.reqId, gRxState.op, 503,
                                      (const uint8_t *)gRspBuf.data(), gRspBuf.size());
                        gRspActive = true;
                        requestCanSend = (gRspCccdVal & 0x0001u) != 0;
                    }
                } else if (res == BLE_RX_TOO_BIG) {
                    if (!gPendingReqReady) {
                        gPendingReq.reqId = gRxState.reqId;
                        gPendingReq.op = gRxState.op;
                        gPendingReq.param = gRxState.param;
                        gPendingReq.totalLen = gRxState.totalLen;
                        gPendingReq.tooBig = true;
                        gPendingReq.body.clear();
                        gPendingReqReady = true;
                    }
                }
            }
            xSemaphoreGive(gMutex);
        }
        if (requestCanSend) {
            att_server_request_can_send_now_event(connectionHandle);
        }
        return 0;
    }

    return 0;
}

void serviceCanSendNow() {
    uint8_t chunk[kAttChunkBufMax];
    size_t chunkLen = 0;
    uint16_t valueHandle = 0;
    hci_con_handle_t conHandle = HCI_CON_HANDLE_INVALID;
    bool moreWork = false;

    if (!gMutex || xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) != pdTRUE) return;
    conHandle = gClientHandle;
    if (conHandle == HCI_CON_HANDLE_INVALID) {
        xSemaphoreGive(gMutex);
        return;
    }

    // Sprawdź gotowość buforów ACL zanim zdejmiemy chunk ze stanu TX.
    if (!att_server_can_send_packet_now(conHandle)) {
        moreWork = hasTxWorkLocked();
        xSemaphoreGive(gMutex);
        if (moreWork) att_server_request_can_send_now_event(conHandle);
        return;
    }

    size_t maxPayload = currentMaxAttPayloadLocked();

    if (gRspActive && (gRspCccdVal & 0x0001u) && !gRspTx.done) {
        chunkLen = bleRpcTxNextChunk(gRspTx, chunk, maxPayload);
        valueHandle = gHandleRspTx;
        if (gRspTx.done) {
            gRspActive = false;
        }
    } else if ((gLiveCccdVal & 0x0001u) != 0) {
        if (gLiveTx.done && gLivePendingReady) {
            memcpy(gLiveActiveBuf, gLivePendingBuf, gLivePendingLen);
            gLiveActiveLen = gLivePendingLen;
            gLivePendingReady = false;
            bleLiveTxBegin(gLiveTx, gLivePendingSeq, gLiveActiveBuf, gLiveActiveLen, maxPayload);
        }
        if (!gLiveTx.done) {
            chunkLen = bleLiveTxNextChunk(gLiveTx, chunk, maxPayload);
            valueHandle = gHandleLiveTx;
        }
    }

    moreWork = hasTxWorkLocked();
    xSemaphoreGive(gMutex);

    if (chunkLen > 0 && valueHandle != 0) {
        att_server_notify(conHandle, valueHandle, chunk, (uint16_t)chunkLen);
    }
    if (moreWork) {
        att_server_request_can_send_now_event(conHandle);
    }
}

void attPacketHandler(uint8_t packetType, uint16_t, uint8_t *packet, uint16_t) {
    if (packetType != HCI_EVENT_PACKET) return;
    uint8_t event = hci_event_packet_get_type(packet);

    switch (event) {
        case ATT_EVENT_CONNECTED: {
            hci_con_handle_t handle = att_event_connected_get_handle(packet);
            // Ignoruj połączenia BLE Central (HCI_ROLE_MASTER), np. pad Switch 2 Pro!
            hci_connection_t *conn = hci_connection_for_handle(handle);
            if (!conn || conn->role != HCI_ROLE_SLAVE) break;

            bool accepted = false;
            if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                if (gClientHandle == HCI_CON_HANDLE_INVALID) {
                    gClientHandle = handle;
                    gAttMtu = ATT_DEFAULT_MTU;
                    gServiceChangedCccdVal = 0;
                    gRspCccdVal = 0;
                    gLiveCccdVal = 0;
                    gLiveWantsImu = false;
                    gLiveSnapshotRequested = false;
                    bleRpcRxReset(gRxState);
                    gPendingReqReady = false;
                    gPendingReq.body.clear();
                    gRspActive = false;
                    gRspTx.done = true;
                    gLivePendingReady = false;
                    gLiveTx.done = true;
                    pushNoteLocked("BLE on");
                    accepted = true;
                }
                xSemaphoreGive(gMutex);
            }
            if (accepted) {
                gap_advertisements_enable(false);
                Serial.printf("BLE Studio: polaczono (handle=0x%04x)\n", (unsigned)handle);
            } else {
                gap_disconnect(handle);
            }
            break;
        }
        case ATT_EVENT_MTU_EXCHANGE_COMPLETE: {
            hci_con_handle_t handle = att_event_mtu_exchange_complete_get_handle(packet);
            uint16_t mtu = att_event_mtu_exchange_complete_get_MTU(packet);
            bool ours = false;
            if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                if (handle == gClientHandle) {
                    gAttMtu = mtu;
                    ours = true;
                }
                xSemaphoreGive(gMutex);
            }
            if (ours) {
                Serial.printf("BLE Studio: MTU=%u\n", (unsigned)mtu);
            }
            break;
        }
        case ATT_EVENT_CAN_SEND_NOW:
            serviceCanSendNow();
            break;
        case ATT_EVENT_DISCONNECTED: {
            hci_con_handle_t handle = att_event_disconnected_get_handle(packet);
            bool wasOurs = false;
            if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                if (handle == gClientHandle) {
                    gClientHandle = HCI_CON_HANDLE_INVALID;
                    gAttMtu = ATT_DEFAULT_MTU;
                    gServiceChangedCccdVal = 0;
                    gRspCccdVal = 0;
                    gLiveCccdVal = 0;
                    gLiveWantsImu = false;
                    gLiveSnapshotRequested = false;
                    bleRpcRxReset(gRxState);
                    gPendingReqReady = false;
                    gPendingReq.body.clear();
                    gRspActive = false;
                    gRspTx.done = true;
                    gLivePendingReady = false;
                    gLiveTx.done = true;
                    pushNoteLocked("BLE off");
                    wasOurs = true;
                }
                xSemaphoreGive(gMutex);
            }
            if (wasOurs) {
                gap_advertisements_enable(true);
                Serial.println("BLE Studio: rozlaczono, wznawiam rozglaszanie");
            }
            break;
        }
        default:
            break;
    }
}

void onStartBtstack(void *) {
    // Wyłącz domyślny serwis BLE Bluepad32 (także gdyby w NVS została stara wartość z poprzedniego firmware).
    if (uni_bt_service_is_enabled()) {
        uni_bt_service_set_enabled(false);
    }

    bd_addr_t localAddr = {0};
    gap_local_bd_addr(localAddr);
    snprintf(gDeviceName, sizeof(gDeviceName), "Atom-%02X%02X",
             (unsigned)localAddr[4], (unsigned)localAddr[5]);

    att_db_util_init();

    // 0x1800 Generic Access Service
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS);
    gHandleDeviceName = att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME,
        ATT_PROPERTY_READ | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, nullptr, 0);

    // 0x1801 Generic Attribute Service (Service Changed — pomaga CoreBluetooth na macOS)
    att_db_util_add_service_uuid16(0x1801u);
    gHandleServiceChanged = att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GATT_SERVICE_CHANGED,
        ATT_PROPERTY_INDICATE | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, nullptr, 0);
    gHandleServiceChangedCccd = gHandleServiceChanged + 1;

    // Atom Studio Service
    att_db_util_add_service_uuid128(ATOM_BLE_SERVICE_UUID_BE);
    gHandleCmdRx = att_db_util_add_characteristic_uuid128(
        ATOM_BLE_RX_UUID_BE,
        ATT_PROPERTY_WRITE | ATT_PROPERTY_WRITE_WITHOUT_RESPONSE | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, nullptr, 0);
    gHandleRspTx = att_db_util_add_characteristic_uuid128(
        ATOM_BLE_TX_UUID_BE,
        ATT_PROPERTY_NOTIFY | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, nullptr, 0);
    gHandleRspTxCccd = gHandleRspTx + 1;
    gHandleLiveTx = att_db_util_add_characteristic_uuid128(
        ATOM_BLE_LIVE_UUID_BE,
        ATT_PROPERTY_NOTIFY | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, nullptr, 0);
    gHandleLiveTxCccd = gHandleLiveTx + 1;

    att_server_init(att_db_util_get_address(), &attReadCallback, &attWriteCallback);
    att_server_register_packet_handler(&attPacketHandler);

    buildAdvertisingPackets();
    bd_addr_t nullAddr = {0};
    gap_advertisements_set_params(kAdvIntMin, kAdvIntMax, 0, 0, nullAddr, 0x07, 0x00);
    gap_advertisements_set_data(gAdvDataLen, gAdvData);
    gap_scan_response_set_data(gScanRspDataLen, gScanRspData);
    gap_advertisements_enable(true);

    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        gBtstackReady = true;
        xSemaphoreGive(gMutex);
    }

    Serial.printf("BLE Studio GATT gotowy: %s (UUID %s)\n",
                  gDeviceName, ATOM_BLE_SERVICE_UUID_STR);
}

}  // namespace

void bleStudioInit(size_t maxPayloadBytes) {
    if (gInitialized) return;
    gInitialized = true;
    gMutex = xSemaphoreCreateMutex();
    gRxCap = maxPayloadBytes;
    gRxBuf = (uint8_t *)malloc(maxPayloadBytes + 1);
    bleRpcRxInit(gRxState, gRxBuf, gRxBuf ? maxPayloadBytes : 0);

    gStartReg.callback = &onStartBtstack;
    gStartReg.context = nullptr;
    btstack_run_loop_execute_on_main_thread(&gStartReg);
}

const char *bleStudioDeviceName() {
    return gDeviceName;
}

uint16_t bleStudioMtu() {
    uint16_t mtu = ATT_DEFAULT_MTU;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        mtu = gAttMtu;
        xSemaphoreGive(gMutex);
    }
    return mtu;
}

bool bleStudioIsConnected() {
    bool connected = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        connected = (gClientHandle != HCI_CON_HANDLE_INVALID);
        xSemaphoreGive(gMutex);
    }
    return connected;
}

bool bleStudioIsLiveSubscribed() {
    bool sub = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        sub = (gClientHandle != HCI_CON_HANDLE_INVALID) && ((gLiveCccdVal & 0x0001u) != 0);
        xSemaphoreGive(gMutex);
    }
    return sub;
}

bool bleStudioLiveWantsImu() {
    bool wants = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        wants = gLiveWantsImu;
        xSemaphoreGive(gMutex);
    }
    return wants;
}

bool bleStudioTakeLiveSnapshotRequest() {
    bool req = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        req = gLiveSnapshotRequested;
        gLiveSnapshotRequested = false;
        xSemaphoreGive(gMutex);
    }
    return req;
}

bool bleStudioTakeRequest(BleStudioRequest &out) {
    bool got = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        if (gPendingReqReady) {
            out.reqId = gPendingReq.reqId;
            out.op = gPendingReq.op;
            out.param = gPendingReq.param;
            out.totalLen = gPendingReq.totalLen;
            out.tooBig = gPendingReq.tooBig;
            out.body = std::move(gPendingReq.body);
            gPendingReq.body.clear();
            gPendingReqReady = false;
            got = true;
        }
        xSemaphoreGive(gMutex);
    }
    return got;
}

void bleStudioSendResponse(uint8_t reqId, uint8_t op, uint16_t status,
                           const char *body, size_t len) {
    if (!gMutex || xSemaphoreTake(gMutex, pdMS_TO_TICKS(20)) != pdTRUE) return;
    if (gClientHandle != HCI_CON_HANDLE_INVALID) {
        if (body && len > 0) {
            gRspBuf.assign(body, len);
        } else {
            gRspBuf.clear();
        }
        bleRpcTxBegin(gRspTx, reqId, op, status,
                      (const uint8_t *)gRspBuf.data(), gRspBuf.size());
        gRspActive = true;
        scheduleTxKickLocked();
    }
    xSemaphoreGive(gMutex);
}

bool bleStudioSendLive(const char *json, size_t len) {
    if (!json || len == 0 || len > kLiveFrameMax) return false;
    bool queued = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        if (gClientHandle != HCI_CON_HANDLE_INVALID && (gLiveCccdVal & 0x0001u) != 0) {
            memcpy(gLivePendingBuf, json, len);
            gLivePendingLen = len;
            gLivePendingSeq = (uint8_t)(gLivePendingSeq + 1);
            gLivePendingReady = true;
            scheduleTxKickLocked();
            queued = true;
        }
        xSemaphoreGive(gMutex);
    }
    return queued;
}

bool bleStudioPollNote(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    bool got = false;
    if (gMutex && xSemaphoreTake(gMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        if (gNoteR != gNoteW) {
            strncpy(out, gNotes[gNoteR], cap - 1);
            out[cap - 1] = '\0';
            gNoteR = (gNoteR + 1) % kNoteSlots;
            got = true;
        }
        xSemaphoreGive(gMutex);
    }
    return got;
}

void bleStudioDisconnectClient() {
    if (!gMutex || xSemaphoreTake(gMutex, pdMS_TO_TICKS(10)) != pdTRUE) return;
    if (gBtstackReady && !gDiscQueued && gClientHandle != HCI_CON_HANDLE_INVALID) {
        gDiscQueued = true;
        gDiscReg.callback = &onDisconnectClientBtstack;
        gDiscReg.context = nullptr;
        btstack_run_loop_execute_on_main_thread(&gDiscReg);
    }
    xSemaphoreGive(gMutex);
}
