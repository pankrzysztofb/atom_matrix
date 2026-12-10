#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

#include "ble_protocol.h"

struct BleStudioRequest {
    uint8_t reqId = 0;
    uint8_t op = 0;
    uint16_t param = 0;
    uint16_t totalLen = 0;
    bool tooBig = false;
    std::string body;
};

void bleStudioInit(size_t maxPayloadBytes);
const char *bleStudioDeviceName();
uint16_t bleStudioMtu();
bool bleStudioIsConnected();
bool bleStudioIsLiveSubscribed();
bool bleStudioLiveWantsImu();
bool bleStudioTakeLiveSnapshotRequest();
bool bleStudioTakeRequest(BleStudioRequest &out);
void bleStudioSendResponse(uint8_t reqId, uint8_t op, uint16_t status,
                           const char *body, size_t len);
bool bleStudioSendLive(const char *json, size_t len);
bool bleStudioPollNote(char *out, size_t cap);
void bleStudioDisconnectClient();
