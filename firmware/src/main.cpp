/*
 * Minimal CRSF test backpack for ExpressLRS internal TX modules.
 *
 * Runs on the TX backpack chip (ESP8285 or ESP32-C3) and talks to the main
 * ExpressLRS TX over the backpack UART at 460800 baud:
 *
 *  - Sends a CRSF heartbeat at boot and every few seconds, so the TX learns
 *    this backpack's address.
 *  - Answers CRSF device pings (to its address or broadcast) with a device
 *    info frame. The serial number field carries the number of pings received.
 *  - Answers the MSP backpack version request, so ExpressLRS Lua shows a version.
 *
 * Everything else is ignored. There is no Wi-Fi.
 */
#include <Arduino.h>

// CRSF device address of this backpack. 0x12 is "Bluetooth Module/WiFi" in the CRSF spec.
#ifndef BACKPACK_CRSF_ADDRESS
#define BACKPACK_CRSF_ADDRESS 0x12
#endif

static constexpr uint32_t UART_BAUD = 460800;
static constexpr uint32_t HEARTBEAT_INTERVAL_MS = 5000;
static constexpr char DEVICE_NAME[] = "CRSF Backpack Test";
static constexpr char VERSION[] = "crsf-test 0.1";

static constexpr uint8_t CRSF_SYNC = 0xC8;
static constexpr uint8_t CRSF_ADDRESS_BROADCAST = 0x00;
static constexpr uint8_t CRSF_FRAMETYPE_HEARTBEAT = 0x0B;
static constexpr uint8_t CRSF_FRAMETYPE_DEVICE_PING = 0x28;
static constexpr uint8_t CRSF_FRAMETYPE_DEVICE_INFO = 0x29;
static constexpr uint8_t CRSF_MAX_PACKET_LEN = 64;

static constexpr uint16_t MSP_ELRS_GET_BACKPACK_VERSION = 0x0010;

// Same target marker as the stock TX backpack, so its Wi-Fi update page accepts this image
#if defined(PLATFORM_ESP32)
extern "C" const unsigned char __attribute__((used, aligned(4))) TARGET_MARKER[] = "\xBE\xEF\xCA\xFE" "ESP32C3_TX_BACKPACK";
#else
extern "C" const unsigned char __attribute__((used, aligned(4))) TARGET_MARKER[] PROGMEM = "\xBE\xEF\xCA\xFE" "ESP_TX_BACKPACK";
#endif

static uint32_t pingsReceived = 0;

// CRC8 with polynomial 0xD5, used by both CRSF and MSP v2
static uint8_t crc8(const uint8_t *data, size_t length, uint8_t crc = 0)
{
    for (size_t i = 0; i < length; i++)
    {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; bit++)
        {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0xD5) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

// ---------------------------------------------------------------- CRSF out

static void sendHeartbeat()
{
    uint8_t frame[] = {CRSF_SYNC, 4, CRSF_FRAMETYPE_HEARTBEAT, 0x00, BACKPACK_CRSF_ADDRESS, 0};
    frame[5] = crc8(&frame[2], 3);
    Serial.write(frame, sizeof(frame));
}

static void sendDeviceInfo(const uint8_t dest)
{
    uint8_t frame[CRSF_MAX_PACKET_LEN];
    uint8_t pos = 0;
    frame[pos++] = CRSF_SYNC;
    frame[pos++] = 0; // length, filled in below
    frame[pos++] = CRSF_FRAMETYPE_DEVICE_INFO;
    frame[pos++] = dest;
    frame[pos++] = BACKPACK_CRSF_ADDRESS;
    memcpy(&frame[pos], DEVICE_NAME, sizeof(DEVICE_NAME));
    pos += sizeof(DEVICE_NAME);
    // Serial number: pings received, big-endian
    frame[pos++] = pingsReceived >> 24;
    frame[pos++] = pingsReceived >> 16;
    frame[pos++] = pingsReceived >> 8;
    frame[pos++] = pingsReceived;
    for (uint8_t i = 0; i < 8; i++)
    {
        frame[pos++] = 0; // hardware and software version
    }
    frame[pos++] = 0; // parameter count
    frame[pos++] = 0; // parameter version
    frame[1] = pos - 1; // type .. crc
    frame[pos] = crc8(&frame[2], pos - 2);
    Serial.write(frame, pos + 1);
}

// ---------------------------------------------------------------- CRSF in

static uint8_t crsfBuffer[CRSF_MAX_PACKET_LEN];
static uint8_t crsfPosition = 0;

static void handleCrsfFrame(const uint8_t *frame)
{
    const uint8_t type = frame[2];
    if (type != CRSF_FRAMETYPE_DEVICE_PING || frame[1] < 4)
    {
        return;
    }
    const uint8_t dest = frame[3];
    const uint8_t orig = frame[4];
    if (dest == BACKPACK_CRSF_ADDRESS || dest == CRSF_ADDRESS_BROADCAST)
    {
        pingsReceived++;
        sendDeviceInfo(orig);
    }
}

// Returns true if the byte was taken as part of a CRSF frame
static bool processCrsfByte(const uint8_t data)
{
    if (crsfPosition == 0)
    {
        // Frames from the TX start with whatever sync byte the handset used
        if (data != CRSF_SYNC && data != 0xEA && data != 0xEC && data != 0xEE)
        {
            return false;
        }
        crsfBuffer[crsfPosition++] = data;
        return true;
    }

    crsfBuffer[crsfPosition++] = data;
    if (crsfPosition == 2)
    {
        if (data < 2 || data > CRSF_MAX_PACKET_LEN - 2)
        {
            crsfPosition = 0;
        }
        return true;
    }

    const uint8_t totalLength = crsfBuffer[1] + 2;
    if (crsfPosition < totalLength)
    {
        return true;
    }
    crsfPosition = 0;
    if (crc8(&crsfBuffer[2], totalLength - 3) == crsfBuffer[totalLength - 1])
    {
        handleCrsfFrame(crsfBuffer);
    }
    return true;
}

// ---------------------------------------------------------------- MSP v2

enum MspState : uint8_t
{
    MSP_IDLE,
    MSP_HEADER_X,
    MSP_HEADER_TYPE,
    MSP_HEADER,
    MSP_PAYLOAD,
    MSP_CHECKSUM,
};

static MspState mspState = MSP_IDLE;
static uint8_t mspType;
static uint8_t mspHeader[5]; // flags, function (2), payload size (2)
static uint8_t mspHeaderPosition;
static uint16_t mspPayloadRemaining;
static uint8_t mspCrc;

static void sendMspResponse(const uint16_t function, const uint8_t *payload, const uint16_t length)
{
    const uint8_t header[] = {0, (uint8_t)function, (uint8_t)(function >> 8), (uint8_t)length, (uint8_t)(length >> 8)};
    uint8_t crc = crc8(header, sizeof(header));
    crc = crc8(payload, length, crc);
    Serial.write('$');
    Serial.write('X');
    Serial.write('>');
    Serial.write(header, sizeof(header));
    Serial.write(payload, length);
    Serial.write(crc);
}

static void handleMspCommand(const uint16_t function)
{
    if (mspType == '<' && function == MSP_ELRS_GET_BACKPACK_VERSION)
    {
        sendMspResponse(function, (const uint8_t *)VERSION, sizeof(VERSION) - 1);
    }
}

static void processMspByte(const uint8_t data)
{
    switch (mspState)
    {
    case MSP_IDLE:
        if (data == '$')
        {
            mspState = MSP_HEADER_X;
        }
        break;
    case MSP_HEADER_X:
        mspState = (data == 'X') ? MSP_HEADER_TYPE : MSP_IDLE;
        break;
    case MSP_HEADER_TYPE:
        mspType = data;
        mspHeaderPosition = 0;
        mspCrc = 0;
        mspState = (data == '<' || data == '>') ? MSP_HEADER : MSP_IDLE;
        break;
    case MSP_HEADER:
        mspHeader[mspHeaderPosition++] = data;
        mspCrc = crc8(&data, 1, mspCrc);
        if (mspHeaderPosition == sizeof(mspHeader))
        {
            mspPayloadRemaining = mspHeader[3] | (mspHeader[4] << 8);
            if (mspPayloadRemaining > 512)
            {
                mspState = MSP_IDLE;
            }
            else
            {
                mspState = mspPayloadRemaining ? MSP_PAYLOAD : MSP_CHECKSUM;
            }
        }
        break;
    case MSP_PAYLOAD:
        mspCrc = crc8(&data, 1, mspCrc);
        if (--mspPayloadRemaining == 0)
        {
            mspState = MSP_CHECKSUM;
        }
        break;
    case MSP_CHECKSUM:
        if (data == mspCrc)
        {
            handleMspCommand(mspHeader[1] | (mspHeader[2] << 8));
        }
        mspState = MSP_IDLE;
        break;
    }
}

// ---------------------------------------------------------------- main

static uint32_t lastHeartbeatMs = 0;

void setup()
{
#if defined(PLATFORM_ESP32)
    (void)*(volatile const unsigned char *)TARGET_MARKER;
#else
    // 32-bit read: byte reads from flash would fault on the ESP8266
    volatile uint32_t keepMarker = pgm_read_dword(TARGET_MARKER);
    (void)keepMarker;
    Serial.setRxBufferSize(1024);
#endif
    Serial.begin(UART_BAUD);
}

void loop()
{
    while (Serial.available())
    {
        const uint8_t data = Serial.read();
        // CRSF frames are only looked for between MSP packets, same as on the TX side
        if (mspState == MSP_IDLE && processCrsfByte(data))
        {
            continue;
        }
        processMspByte(data);
    }

    const uint32_t now = millis();
    if (lastHeartbeatMs == 0 || now - lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS)
    {
        lastHeartbeatMs = now ? now : 1;
        sendHeartbeat();
    }
}
