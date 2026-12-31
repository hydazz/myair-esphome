#pragma once

#include <jni.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <span>
#include <thread>
#include <vector>

#include "esphome/components/host/preferences.h"
#include "esphome/core/application.h"

void setup();
void loop();

namespace puck {

// Match the factory service's short packets and gap across consecutive writes.
bool transmit(int fd, std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    const auto n = std::min<size_t>(63, bytes.size());
    if (TEMP_FAILURE_RETRY(write(fd, bytes.data(), n)) != static_cast<ssize_t>(n)) return false;
    bytes = bytes.subspan(n);
    esphome::delay(1);
  }
  return true;
}

bool run(JNIEnv *env, jobject controller, int fd) {
  constexpr uint8_t config[] = {0, 0xe1, 0, 0, 8, 1, 0, 0};  // 57600 8N1
  if (!transmit(fd, config)) return false;

  esphome::host::setup_preferences();
  setup();
  // The ESPHome loop runs on the calling Java thread until the puck detaches.
  jmethodID signal = env->GetMethodID(env->GetObjectClass(controller), "wifiSignal", "()F");
  esphome::App.scheduler.set_interval(wifi_signal_db, "rssi", 60000, [env, controller, signal] {
    wifi_signal_db->publish_state(env->CallFloatMethod(controller, signal));
  });
  cb_uart->add_on_tx_callback([fd](std::span<const uint8_t> data) {
    if (!transmit(fd, data)) ESP_LOGE("puck", "Accessory write failed");
  });

  // Accessory reads block and must consume a whole USB transfer. Only the
  // ESPHome loop may touch the virtual UART's ring buffer.
  std::atomic<bool> attached{true};
  std::thread reader([fd, &attached] {
    uint8_t buffer[16384];
    while (true) {
      const ssize_t n = TEMP_FAILURE_RETRY(read(fd, buffer, sizeof(buffer)));
      if (n <= 0) break;
      esphome::App.scheduler.set_timeout(nullptr, nullptr, 0, [packet = std::vector<uint8_t>(buffer, buffer + n)] {
        cb_uart->inject(packet.data(), packet.size());
      });
      esphome::App.wake_loop_threadsafe();
    }
    attached = false;
  });
  while (attached) loop();
  reader.join();
  esphome::App.run_safe_shutdown_hooks();
  return true;
}

}  // namespace puck

extern "C" JNIEXPORT jboolean JNICALL Java_com_hydaz_myair_Controller_run(JNIEnv *env, jobject controller, jint fd) {
  return puck::run(env, controller, fd);
}
