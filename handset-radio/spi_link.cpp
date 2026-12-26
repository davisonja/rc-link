// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "spi_link.h"

#include <driver/spi_slave.h>

#include "board_ideaspark.h"
#include "radio.h"

namespace {

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
rclink_spi_control_t latest = {};
bool latestConnected = false;
bool haveFrame = false;
uint32_t lastFrameAt = 0;
SpiLinkStats counters = {};
bool otaRequested = false;
bool otaActive = false;

void fillStatus(rclink_spi_frame_t& frame) {
  memset(&frame, 0, sizeof(frame));
  frame.magic = RCLINK_SPI_MAGIC;
  frame.version = RCLINK_SPI_VERSION;
  frame.kind = RCLINK_SPI_KIND_STATUS;
  frame.sender_millis = millis();
  radioFillStatus(&frame.payload.status);

  portENTER_CRITICAL(&mux);
  frame.sequence = counters.validFrames;
  frame.payload.status.spi_valid_frames = counters.validFrames;
  frame.payload.status.spi_crc_errors = counters.badFrames;
  if (otaRequested) {
    frame.payload.status.status_flags |= RCLINK_SPI_STATUS_OTA_REQUEST;
  }
  portEXIT_CRITICAL(&mux);
  rclink_spi_finish_frame(&frame);
}

void accept(const rclink_spi_frame_t& frame, size_t receivedBytes) {
  const bool lengthValid = receivedBytes == sizeof(frame);
  const bool headerValid = frame.magic == RCLINK_SPI_MAGIC &&
      frame.version == RCLINK_SPI_VERSION &&
      frame.kind == RCLINK_SPI_KIND_CONTROL;
  const uint32_t expectedCrc =
      rclink_spi_crc32(&frame, offsetof(rclink_spi_frame_t, crc32));
  if (!lengthValid || !headerValid || frame.crc32 != expectedCrc) {
    portENTER_CRITICAL(&mux);
    ++counters.badFrames;
    if (!lengthValid) ++counters.lengthErrors;
    if (!headerValid) ++counters.headerErrors;
    counters.lastBadBytes = receivedBytes;
    counters.lastBadMagic = frame.magic;
    counters.lastBadVersion = frame.version;
    counters.lastBadKind = frame.kind;
    counters.lastBadCrc = frame.crc32;
    counters.lastBadExpectedCrc = expectedCrc;
    portEXIT_CRITICAL(&mux);
    return;
  }

  portENTER_CRITICAL(&mux);
  const bool otaAcknowledged = frame.flags & RCLINK_SPI_FLAG_OTA_ACK;
  const bool firstAcknowledgement = otaAcknowledged && !otaActive;
  if (otaAcknowledged) {
    otaRequested = false;
    otaActive = true;
  } else if (otaActive) {
    // A normal control frame means the newly uploaded application is back.
    otaActive = false;
  }
  latest = frame.payload.control;
  latestConnected = frame.flags & RCLINK_SPI_FLAG_CONTROLLER_CONNECTED;
  haveFrame = true;
  lastFrameAt = millis();
  ++counters.validFrames;
  portEXIT_CRITICAL(&mux);
  if (firstAcknowledgement) {
    Serial.println("PICO_OTA acknowledged; updater will join local Wi-Fi");
  }
}

void spiTask(void*) {
  static rclink_spi_frame_t transmit __attribute__((aligned(4)));
  static rclink_spi_frame_t receive __attribute__((aligned(4)));

  for (;;) {
    fillStatus(transmit);
    memset(&receive, 0, sizeof(receive));
    spi_slave_transaction_t transaction = {};
    transaction.length = sizeof(transmit) * 8;
    transaction.tx_buffer = &transmit;
    transaction.rx_buffer = &receive;
    const esp_err_t result = spi_slave_transmit(
        BOARD_INPUT_SPI_HOST, &transaction, portMAX_DELAY);
    if (result == ESP_OK) {
      accept(receive, transaction.trans_len / 8);
    } else {
      Serial.printf("SPI slave transaction failed: %s\n",
                    esp_err_to_name(result));
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
}

}  // namespace

bool spiLinkBegin() {
  spi_bus_config_t bus = {};
  bus.mosi_io_num = BOARD_INPUT_SPI_MOSI;
  bus.miso_io_num = BOARD_INPUT_SPI_MISO;
  bus.sclk_io_num = BOARD_INPUT_SPI_SCLK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = RCLINK_SPI_FRAME_SIZE;

  spi_slave_interface_config_t slave = {};
  slave.spics_io_num = BOARD_INPUT_SPI_CS;
  slave.flags = 0;
  slave.queue_size = 1;
  slave.mode = 0;

  // Without DMA the ESP32 handles at most 64 bytes per transaction, which is
  // why the frame is exactly that size.
  const esp_err_t result = spi_slave_initialize(
      BOARD_INPUT_SPI_HOST, &bus, &slave, SPI_DMA_DISABLED);
  if (result != ESP_OK) {
    Serial.printf("Could not initialize input SPI: %s\n",
                  esp_err_to_name(result));
    return false;
  }
  if (xTaskCreate(spiTask, "input-spi", 4096, nullptr, 4, nullptr) != pdPASS) {
    spi_slave_free(BOARD_INPUT_SPI_HOST);
    Serial.println("Could not start input SPI task");
    return false;
  }
  Serial.printf("Input SPI ready: SCLK=%d MOSI=%d MISO=%d CS=%d\n",
                BOARD_INPUT_SPI_SCLK, BOARD_INPUT_SPI_MOSI,
                BOARD_INPUT_SPI_MISO, BOARD_INPUT_SPI_CS);
  return true;
}

void spiLinkInput(SpiInput* input) {
  portENTER_CRITICAL(&mux);
  input->fresh = haveFrame && millis() - lastFrameAt <= SPI_INPUT_TIMEOUT_MS;
  input->connected = input->fresh && latestConnected;
  input->control = latest;
  portEXIT_CRITICAL(&mux);
}

void spiLinkStats(SpiLinkStats* stats) {
  portENTER_CRITICAL(&mux);
  *stats = counters;
  stats->ageMs = haveFrame ? millis() - lastFrameAt : UINT32_MAX;
  portEXIT_CRITICAL(&mux);
}

void spiLinkRequestOta(bool request) {
  portENTER_CRITICAL(&mux);
  otaRequested = request;
  portEXIT_CRITICAL(&mux);
}

void spiLinkOtaState(bool* requested, bool* active) {
  portENTER_CRITICAL(&mux);
  *requested = otaRequested;
  *active = otaActive;
  portEXIT_CRITICAL(&mux);
}
