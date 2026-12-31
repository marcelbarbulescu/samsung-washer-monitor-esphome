#pragma once

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>

#include "esphome/components/samsung_washer/samsung_washer.h"

namespace esphome::samsung_washer::test {

class TestUART : public uart::UARTComponent {
 public:
  std::deque<uint8_t> bytes;
  void write_array(const uint8_t *, size_t) override { assert(false && "Monitor must never transmit"); }
  bool peek_byte(uint8_t *byte) override {
    if (bytes.empty()) return false;
    *byte = bytes.front();
    return true;
  }
  bool read_array(uint8_t *data, size_t size) override {
    if (bytes.size() < size) return false;
    while (size-- != 0) {
      *data++ = bytes.front();
      bytes.pop_front();
    }
    return true;
  }
  size_t available() override { return bytes.size(); }
  uart::UARTFlushResult flush() override { return uart::UARTFlushResult::UART_FLUSH_RESULT_SUCCESS; }

 protected:
  void check_logger_conflict() override {}
};

inline std::vector<uint8_t> frame(bool lit, uint8_t event = 0) {
  std::vector<uint8_t> p(32, 0);
  p[0] = 0x5a;
  p[1] = 0xa5;
  if (lit) {
    p[4] = 0x30;  // 1:05
    p[5] = 1;     // Door lock
    p[6] = 0x77;
    p[8] = 0x5d;
    p[10] = 0x0b; // Intensive, Bubble Soak, Easy Iron
    p[12] = 0x04; // 800 rpm
    p[14] = 0x08; // 2 rinses
    p[16] = 0x04; // 40 C
    p[18] = 0x08; // Cotton
  }
  p[23] = event;
  uint16_t crc = 0xffff;
  for (size_t i = 0; i < p.size() - 2; ++i) {
    crc ^= uint16_t(p[i]) << 8;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
  }
  p[30] = crc >> 8;
  p[31] = crc & 0xff;
  return p;
}

inline void feed(SamsungWasherComponent &washer, TestUART &uart, const std::vector<uint8_t> &p) {
  uart.bytes.insert(uart.bytes.end(), p.begin(), p.end());
  while (uart.available()) washer.loop();
}

inline void run() {
  TestUART uart, second_uart;
  SamsungWasherComponent washer;
  text_sensor::TextSensor status, program, temperature, spin, rinse, display, option;
  binary_sensor::BinarySensor panel, link, bubble, iron, lock;
  washer.set_uart_parent(&uart);
  washer.set_secondary_uart(&second_uart);
  washer.set_cycle_status_text_sensor(&status);
  washer.set_program_indicator_text_sensor(&program);
  washer.set_temperature_selection_text_sensor(&temperature);
  washer.set_spin_selection_text_sensor(&spin);
  washer.set_rinse_selection_text_sensor(&rinse);
  washer.set_displayed_time_text_sensor(&display);
  washer.set_option_selection_text_sensor(&option);
  washer.set_panel_on_binary_sensor(&panel);
  washer.set_link_active_binary_sensor(&link);
  washer.set_bubble_indicator_binary_sensor(&bubble);
  washer.set_iron_indicator_binary_sensor(&iron);
  washer.set_lock_indicator_binary_sensor(&lock);
  washer.update();
  assert(!link.state && !panel.has_state() && status.state == "Unknown");

  // CRC errors and the secondary stream must never update primary entities.
  auto bad = frame(true);
  bad[30] ^= 1;
  feed(washer, uart, bad);
  second_uart.bytes.insert(second_uart.bytes.end(), bad.begin(), bad.end());
  washer.loop();
  assert(second_uart.bytes.empty() && !panel.has_state());
  feed(washer, uart, frame(true));
  washer.update();
  assert(link.state && panel.state && status.state == "Unknown");
  assert(program.state == "Cotton" && temperature.state == "40 °C");
  assert(spin.state == "800 rpm" && rinse.state == "2" && display.state == "1:05");
  assert(option.state == "Intensive" && bubble.state && iron.state && lock.state);

  feed(washer, uart, frame(true, 4));
  for (int i = 0; i < 3; ++i) {
    feed(washer, uart, frame(false));
    feed(washer, uart, frame(true));
  }
  assert(status.state == "Running");
  feed(washer, uart, frame(true, 5));
  assert(status.state == "Paused");
  feed(washer, uart, frame(true, 0x0e));
  assert(status.state == "Completed");

  // Entity subsets must not change tracking. Compare an omitted panel sensor
  // and one whose filtered state is inverted with the unfiltered monitor.
  TestUART subset_uart, filtered_uart;
  SamsungWasherComponent subset, filtered;
  text_sensor::TextSensor subset_status, filtered_status;
  binary_sensor::BinarySensor filtered_panel, filtered_bubble, filtered_link;
  binary_sensor::InvertFilter invert, invert_bubble, invert_link;
  filtered_panel.add_filter(&invert);
  filtered_bubble.add_filter(&invert_bubble);
  filtered_link.add_filter(&invert_link);
  subset.set_uart_parent(&subset_uart);
  subset.set_cycle_status_text_sensor(&subset_status);
  filtered.set_uart_parent(&filtered_uart);
  filtered.set_cycle_status_text_sensor(&filtered_status);
  filtered.set_panel_on_binary_sensor(&filtered_panel);
  filtered.set_bubble_indicator_binary_sensor(&filtered_bubble);
  filtered.set_link_active_binary_sensor(&filtered_link);
  filtered.update();
  assert(filtered_link.state); // Inverted offline.
  for (auto *p : {&subset, &filtered}) {
    auto &bus = p == &subset ? subset_uart : filtered_uart;
    feed(*p, bus, frame(true, 0x0e));
    feed(*p, bus, frame(false));
  }
  assert(subset_status.state == "Completed");
  assert(filtered_status.state == "Completed");
  assert(!filtered_panel.state && filtered_bubble.state);
  filtered.update();
  assert(!filtered_link.state); // Inverted online.

  // Ordinary panel blinking keeps completion, but a sustained blank is Off.
  feed(washer, uart, frame(false));
  assert(status.state == "Completed" && program.state == "Cotton");
  delay(2100);
  feed(washer, uart, frame(false));
  feed(subset, subset_uart, frame(false));
  feed(filtered, filtered_uart, frame(false));
  assert(status.state == "Off" && !panel.state);
  assert(subset_status.state == "Off" && filtered_status.state == "Off");
  assert(filtered_panel.state);

  // A fresh panel after Off cannot inherit Completed or Running.
  feed(washer, uart, frame(true));
  assert(panel.state && status.state == "Unknown");
  feed(washer, uart, frame(true, 0x0e));
  feed(subset, subset_uart, frame(true, 0x0e));
  delay(5100);
  // Traffic can resume after a timeout but before the next polling tick.
  feed(subset, subset_uart, frame(true));
  assert(subset_status.state == "Unknown");
  washer.update();
  assert(!link.state && !panel.has_state() && status.state == "Unknown");
  feed(washer, uart, frame(true));
  washer.update();
  assert(link.state && panel.state && status.state == "Unknown");

  // Raw-to-filtered text collisions must not suppress real state changes.
  TestUART mapped_uart;
  SamsungWasherComponent mapped;
  text_sensor::TextSensor mapped_status;
  text_sensor::LambdaFilter map_status([](std::string value) -> optional<std::string> {
    if (value == "Completed") return std::string("Paused");
    if (value == "Paused") return std::string("Stopped");
    return value;
  });
  mapped_status.set_filters({&map_status});
  mapped.set_uart_parent(&mapped_uart);
  mapped.set_cycle_status_text_sensor(&mapped_status);
  int publications = 0;
  mapped_status.add_on_state_callback([&](const std::string &) { ++publications; });
  feed(mapped, mapped_uart, frame(true, 0x0e));
  assert(mapped_status.state == "Paused");
  feed(mapped, mapped_uart, frame(true, 5));
  assert(mapped_status.state == "Stopped");
  feed(mapped, mapped_uart, frame(true, 5));
  assert(publications == 2); // Duplicate raw text is not republished.

  SamsungWasherComponent bare;
  TestUART bare_uart;
  bare.set_uart_parent(&bare_uart);
  feed(bare, bare_uart, frame(true)); // All entities are optional.
  bare.update();

  SamsungWasherRawCaptureSwitch inverted_capture;
  inverted_capture.set_inverted(true);
  inverted_capture.set_restore_mode(switch_::SWITCH_ALWAYS_OFF);
  inverted_capture.setup();
  assert(!inverted_capture.state);
  inverted_capture.turn_on();
  assert(inverted_capture.state);
  inverted_capture.turn_off();
  assert(!inverted_capture.state);

  SamsungWasherRawCaptureSwitch capture;
  capture.set_restore_mode(switch_::SWITCH_ALWAYS_OFF);
  capture.setup();
  assert(!capture.state);
  capture.turn_on();
  assert(capture.state);
  washer.set_raw_capture_switch(&capture);
  feed(washer, uart, bad); // Raw capture must include CRC-invalid data too.
  capture.turn_off();
  assert(!capture.state);

  // DC92-02395A frames are 33 bytes and must not update the original decoder.
  TestUART wf_uart;
  SamsungWasherComponent wf;
  text_sensor::TextSensor wf_status, wf_stage, wf_program, wf_temperature, wf_spin, wf_rinse, wf_soil, wf_display;
  binary_sensor::BinarySensor wf_link, wf_panel, wf_add_garment, wf_lock, wf_self_clean, wf_child_lock, wf_steam, wf_pre_soak, wf_delay, wf_alarm;
  auto wf_hex = [](const char *hex) {
    std::vector<uint8_t> bytes;
    while (hex[0] != 0 && hex[1] != 0) {
      auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; };
      bytes.push_back((nibble(hex[0]) << 4) | nibble(hex[1]));
      hex += 2;
    }
    return bytes;
  };
  auto sign_dc92 = [](std::vector<uint8_t> p) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < p.size() - 2; ++i) {
      crc ^= uint16_t(p[i]) << 8;
      for (int bit = 0; bit < 8; ++bit)
        crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    p[p.size() - 2] = crc >> 8;
    p[p.size() - 1] = crc & 0xff;
    return p;
  };
  const auto temperature_1 = wf_hex("5AA5C018001E005C0000000001E680FF00800000000000FF00000000002300A907");
  const auto rinse_0 = wf_hex("5AA5C000001E005C0100010001CF806D00800000000000FF00000000002300DBEA");
  const auto soil_5 = wf_hex("5AA5C010001F005F0118010601CF80EF00800000000000FF0000000000230051DB");
  wf.set_uart_parent(&wf_uart);
  wf.set_cycle_status_text_sensor(&wf_status);
  wf.set_cycle_stage_text_sensor(&wf_stage);
  wf.set_program_indicator_text_sensor(&wf_program);
  wf.set_temperature_selection_text_sensor(&wf_temperature);
  wf.set_spin_selection_text_sensor(&wf_spin);
  wf.set_rinse_selection_text_sensor(&wf_rinse);
  wf.set_soil_selection_text_sensor(&wf_soil);
  wf.set_displayed_time_text_sensor(&wf_display);
  wf.set_link_active_binary_sensor(&wf_link);
  wf.set_panel_on_binary_sensor(&wf_panel);
  wf.set_add_garment_indicator_binary_sensor(&wf_add_garment);
  wf.set_lock_indicator_binary_sensor(&wf_lock);
  wf.set_self_clean_indicator_binary_sensor(&wf_self_clean);
  wf.set_child_lock_indicator_binary_sensor(&wf_child_lock);
  wf.set_steam_indicator_binary_sensor(&wf_steam);
  wf.set_pre_soak_indicator_binary_sensor(&wf_pre_soak);
  wf.set_delay_indicator_binary_sensor(&wf_delay);
  wf.set_alarm_binary_sensor(&wf_alarm);
  feed(wf, wf_uart, temperature_1);
  assert(!wf_temperature.has_state() && !wf_program.has_state());
  wf.set_model(WasherModel::DC92_02395A);
  feed(wf, wf_uart, temperature_1);
  assert(wf_temperature.state == "Cold" && wf_rinse.state == "2");
  assert(wf_spin.state == "4" && wf_soil.state == "3" && wf_display.state == "0:48");
  assert(wf_status.state == "Idle" && wf_program.state == "Normal" && !wf_panel.has_state());
  assert(wf_stage.state == "Wash >> Rinse >> Spin");
  assert(wf_lock.has_state() && !wf_lock.state); // Byte 17 is 0x80; bit 7 is Spin, not an icon.
  assert(wf_add_garment.has_state() && !wf_add_garment.state);
  assert(wf_self_clean.has_state() && !wf_self_clean.state);
  assert(wf_child_lock.has_state() && !wf_child_lock.state);
  assert(wf_steam.has_state() && !wf_steam.state);
  assert(wf_pre_soak.has_state() && !wf_pre_soak.state);
  assert(wf_delay.has_state() && !wf_delay.state);
  assert(wf_alarm.has_state() && wf_alarm.state);
  feed(wf, wf_uart, rinse_0);
  assert(wf_temperature.state == "3" && wf_rinse.state == "—" && wf_soil.state == "3");
  assert(wf_stage.state == "Wash >> Spin");
  feed(wf, wf_uart, soil_5);
  assert(wf_spin.state == "High" && wf_soil.state == "Heavy" && wf_rinse.state == "1");
  assert(wf_display.state == "1:39");
  feed(wf, wf_uart, frame(true)); // Original 32-byte Cotton frame is the wrong length.
  assert(wf_temperature.state == "3" && wf_program.state == "Normal");
  wf.update();
  assert(wf_link.state);
  auto corrupt = temperature_1;
  corrupt[12] ^= 1;
  feed(wf, wf_uart, corrupt);
  assert(wf_temperature.state == "3");
  // Another cycle sets the high bit of byte 12. The low bit is still the cold LED.
  const auto other_cycle_cold = wf_hex("5AA5C018001F005F0018000681ED00EF00800000000000FF00000000002300B2FA");
  const auto other_cycle_2 = wf_hex("5AA5C018001F005F0018010681ED00EF00800000000000FF00000000002300670C");
  feed(wf, wf_uart, other_cycle_cold);
  assert(wf_temperature.state == "Cold" && wf_spin.state == "High" && wf_soil.state == "Heavy");
  assert(wf_program.state == "Heavy Duty");
  feed(wf, wf_uart, other_cycle_2);
  assert(wf_temperature.state == "2" && wf_display.state == "1:59");
  const auto minutes_41 = wf_hex("5AA5C018001E005C0000000001E6808600830000000000FF000000000023007433");
  const auto minutes_37 = wf_hex("5AA5C018001E001C00000000014F00A700820000000000FF000000000023001399");
  feed(wf, wf_uart, minutes_41);
  assert(wf_display.state == "0:41" && wf_add_garment.state && wf_lock.state && wf_program.state == "Normal");
  feed(wf, wf_uart, minutes_37); // Normal's light is off in this copy while the program blinks; Add Garment (bit 0) cleared.
  assert(wf_display.state == "0:37" && !wf_add_garment.state && wf_lock.state && wf_program.state == "Normal");
  auto self_clean_reminder = temperature_1;
  self_clean_reminder[17] |= 0x04;
  feed(wf, wf_uart, sign_dc92(self_clean_reminder));
  assert(wf_self_clean.state && !wf_child_lock.state);
  const auto door_locked = wf_hex("5AA5C00000000000000000000000003F00020000000000FF00000000002300BE14");
  const auto door_unlocked = wf_hex("5AA5C00000000000000000000000003F00000000000000FF0000000000230048D6");
  const auto door_locked_copy = wf_hex("5AA5C000001E005C000000000000800600820000000000FF000000000023006D04");
  feed(wf, wf_uart, door_unlocked);
  assert(wf_lock.has_state() && !wf_lock.state);
  feed(wf, wf_uart, door_locked);
  assert(wf_lock.state && !wf_child_lock.state);
  feed(wf, wf_uart, door_locked_copy);
  assert(wf_lock.state && wf_program.state == "Normal");
  const auto steam_on = wf_hex("5AA5C018005E015C01180106018680CF00800000000000FF00000000002300E416");
  const auto steam_off = wf_hex("5AA5C018001E015C0100010001ED80DB00800000000000FF000000000023006B95");
  feed(wf, wf_uart, steam_on);
  assert(wf_steam.state && wf_spin.state == "4" && wf_temperature.state == "4");
  feed(wf, wf_uart, steam_off);
  assert(wf_steam.has_state() && !wf_steam.state && wf_spin.state == "4");
  const auto pre_soak_on = wf_hex("5AA5C038001E015C0118010601DB80DB00800000000000FF00000000002300E01A");
  feed(wf, wf_uart, pre_soak_on);
  assert(wf_pre_soak.state && wf_rinse.state == "2");
  feed(wf, wf_uart, steam_off);
  assert(wf_pre_soak.has_state() && !wf_pre_soak.state && wf_rinse.state == "2");
  const auto delay_1 = wf_hex("5AA5C058001E005C01000100018680F400800000000000FF000000000023005A5B");
  const auto delay_10 = wf_hex("5AA5C058001E005C0100010601BF80F400800000000000FF00000000002300E18F");
  const auto delay_24 = wf_hex("5AA5C058001E005C0100015B01E680F400800000000000FF000000000023006149");
  const auto no_delay = wf_hex("5AA5C018001E005C0100010001E680ED00800000000000FF000000000023007A99");
  feed(wf, wf_uart, delay_1);
  assert(wf_delay.state && wf_display.state == "1h" && wf_rinse.state == "2");
  feed(wf, wf_uart, delay_10);
  assert(wf_delay.state && wf_display.state == "10h");
  feed(wf, wf_uart, delay_24);
  assert(wf_delay.state && wf_display.state == "24h");
  feed(wf, wf_uart, no_delay);
  assert(wf_delay.has_state() && !wf_delay.state && wf_display.state == "0:45");
  // Captured WF45T6000AW Delay End wait: after Start it senses the load, then shows the remaining hours, and the
  // Delay End light blinks with the status light the whole time. The light stays on through the dark half.
  for (const char *hex : {"5AA5C058001E005C010001310181808700830000000000FF00000000002300AE10",
                          "5AA5C018001E001C010001290189008F00830000000000FF00000000002300CD5C",
                          "5AA5C058001E005C0100010001CF80F400830000000000FF000000000023002D39",
                          "5AA5C018001E001C0100010001CF00F400830000000000FF000000000023007875"}) {
    feed(wf, wf_uart, wf_hex(hex));
    assert(wf_delay.state);
  }
  feed(wf, wf_uart, no_delay);  // Steady status light: the Delay End light is off.
  assert(!wf_delay.state);
  feed(wf, wf_uart, wf_hex("5AA5C018001E001C0100010001CF00F400830000000000FF000000000023007875"));  // Boot on dark half showing 3h.
  assert(wf_delay.state);
  feed(wf, wf_uart, no_delay);
  const auto alarm_off = wf_hex("5AA5C018001E007C0100010001E680ED00900000000000FF000000000023003CC8");
  feed(wf, wf_uart, alarm_off);
  assert(wf_alarm.has_state() && !wf_alarm.state && wf_soil.state == "3");
  feed(wf, wf_uart, no_delay); // Same frame as alarm on: the sound-off LED is dark.
  assert(wf_alarm.state && wf_soil.state == "3");
  const auto child_lock_on = wf_hex("5AA5C018011E015C0118010601E680BF00880000000000FF000000000023007024");
  const auto child_lock_off = wf_hex("5AA5C018011E015C0118010601E680BF00800000000000FF000000000023009B4F");
  feed(wf, wf_uart, child_lock_on);
  assert(wf_child_lock.state && !wf_lock.state && wf_temperature.state == "Hot");
  feed(wf, wf_uart, child_lock_off);
  assert(wf_child_lock.has_state() && !wf_child_lock.state && !wf_lock.state);
  // Off, Completed, end-of-cycle "0" and power-on dial-sweep frames clear every setting LED; keep Child Lock and chime.
  auto locked_muted = child_lock_on;
  locked_muted[7] |= 0x20;
  feed(wf, wf_uart, sign_dc92(locked_muted));
  assert(wf_child_lock.state && !wf_alarm.state && wf_temperature.state == "Hot");
  feed(wf, wf_uart, door_unlocked);
  feed(wf, wf_uart, wf_hex("5AA5C00000000000000000000000000000000000000000FF000000000003005234"));
  feed(wf, wf_uart, wf_hex("5AA5C00000008000800000004000400000000000000000FF00000000002300A013"));
  feed(wf, wf_uart, wf_hex("5AA5C00000008000C000C000C000400000000000000000FF00000000002300DE98"));
  assert(wf_status.state == "Off" && wf_child_lock.state && !wf_alarm.state);
  feed(wf, wf_uart, child_lock_off);
  assert(!wf_child_lock.state && wf_alarm.state);
  const struct {
    const char *hex;
    const char *program;
    const char *temperature;
  } programs[] = {
      {"5AA5C018001E005C0118810601BF00CF00800000000000FF00000000002300EC71", "Whites", "3"},
      {"5AA5C0180018005C81180106018600ED00800000000000FF00000000002300902A", "Bedding", "3"},
      {"5AA5C018011E815C0118015B01DB00FF00800000000000FF00000000002300476E", "Sanitize", "Hot"},
      {"5AA5C018011F01400118014F01ED40DB00800000000000FF0000000000230005D0", "Self Clean", "Hot"},
      {"5AA5C010001E004000000000400600EF00800000000000FF000000000023008CD6", "Rinse & Spin", "—"},
      {"5AA5C0180018005C0100410001ED00BF00800000000000FF000000000023005694", "Perm Press", "3"},
      {"5AA5C018001C005C4000000001E600E600800000000000FF000000000023004A9F", "Delicates", "Cold"},
      {"5AA5C010001F40500100010001DB00DB00800000000000FF000000000023005A28", "Quick Wash", "3"},
  };
  for (const auto &program : programs) {
    feed(wf, wf_uart, wf_hex(program.hex));
    assert(wf_program.state == program.program && wf_temperature.state == program.temperature);
    assert(!wf_steam.state && !wf_pre_soak.state && !wf_delay.state && wf_alarm.state);
    assert(!wf_child_lock.state);
  }
  const auto spin_lit = wf_hex("5AA5C000001E0040000000000006800600800000000000FF00000000002300AF44");
  const auto spin_dark = wf_hex("5AA5C000001E0000000000000006000600000000000000FF00000000002300195F");
  const auto completed = wf_hex("5AA5C00000000000000000000000000000000000000000FF0000000000230054D2");
  const auto powered_off = wf_hex("5AA5C00000000000000000000000000000000000000000FF000000000003005234");
  feed(wf, wf_uart, powered_off);
  assert(wf_status.state == "Off" && wf_stage.state == "Off");
  feed(wf, wf_uart, temperature_1);
  assert(wf_status.state == "Idle"); // Selecting a cycle before Start is not a pause.
  // Powering off from idle (blank 0x23 chime frame) reports Off rather than Completed.
  feed(wf, wf_uart, completed);
  assert(wf_status.state == "Off");
  feed(wf, wf_uart, temperature_1);
  assert(wf_status.state == "Idle");
  // Three blink edges enter Running.
  feed(wf, wf_uart, spin_dark);
  assert(wf_status.state == "Idle");
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Idle");
  feed(wf, wf_uart, spin_dark);
  assert(wf_status.state == "Running" && wf_stage.state == "Spin");
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Running" && wf_stage.state == "Spin");
  delay(2100);
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Paused" && wf_stage.state == "Spin");
  // Resume and finish at 0:01 remaining (<= 2 minutes) before blank 0x23 frame.
  auto spin_1m_dark = spin_dark;
  spin_1m_dark[13] = 0x00;
  spin_1m_dark = sign_dc92(spin_1m_dark);
  auto spin_1m_lit = spin_lit;
  spin_1m_lit[13] = 0x00;
  spin_1m_lit = sign_dc92(spin_1m_lit);
  feed(wf, wf_uart, spin_1m_dark);
  feed(wf, wf_uart, spin_1m_lit);
  feed(wf, wf_uart, spin_1m_dark);
  assert(wf_status.state == "Running" && wf_display.state == "0:01");
  feed(wf, wf_uart, completed);
  assert(wf_status.state == "Completed" && wf_stage.state == "Done");
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Idle");
  delay(5100);
  wf.update();
  assert(!wf_link.state && wf_status.state == "Off" && wf_stage.state == "Off");
  // Recover completion after a UART timeout or reboot from the issue #3 end-of-cycle sequence.
  feed(wf, wf_uart, door_locked_copy);
  assert(wf_status.state == "Idle");
  feed(wf, wf_uart, door_locked);
  assert(wf_status.state == "Completed" && wf_stage.state == "Done");
  feed(wf, wf_uart, door_unlocked);
  assert(wf_status.state == "Completed" && !wf_lock.state);
  feed(wf, wf_uart, completed);
  assert(wf_status.state == "Completed");
  feed(wf, wf_uart, powered_off);
  assert(wf_status.state == "Off");

  // Three edges spanning > 2 seconds must not enter Running or pulse Paused.
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Idle");
  delay(500);
  feed(wf, wf_uart, spin_dark);
  assert(wf_status.state == "Idle");
  delay(1500);
  feed(wf, wf_uart, spin_lit);
  assert(wf_status.state == "Idle");
  delay(1500);
  feed(wf, wf_uart, spin_dark);
  assert(wf_status.state == "Idle");
  delay(2000);
  feed(wf, wf_uart, spin_dark);
  assert(wf_status.state == "Idle");

  feed(wf, wf_uart, temperature_1);
  assert(wf_status.state == "Idle");

  // Cancelling mid-spin (0:11 remaining) while door lock (byte 17 = 0x02) stays lit during coast-down
  // must report Off immediately rather than pulsing Paused after 2 seconds.
  const auto spin_dark_locked = wf_hex("5AA5C000001E0000000000000006000600020000000000FF00000000002300EF9D");
  const auto spin_cancel_chime = wf_hex("5AA5C00000000000000000000000000000020000000000FF030000000023007A92");
  const auto spin_cancel_coast = wf_hex("5AA5C00000000000000000000000000000020000000000FF00000000002300A210");
  feed(wf, wf_uart, spin_dark_locked);
  feed(wf, wf_uart, spin_lit);
  feed(wf, wf_uart, spin_dark_locked);
  assert(wf_status.state == "Running" && wf_stage.state == "Spin" && wf_display.state == "0:11" && wf_lock.state);
  feed(wf, wf_uart, spin_cancel_chime);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && wf_lock.state);
  delay(2600);
  feed(wf, wf_uart, spin_cancel_coast);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && wf_lock.state);
  feed(wf, wf_uart, powered_off);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && !wf_lock.state);

  // Cancelling with Power at 0:01 remaining (chime or muted coast-down with door lock lit) must report Off, not Completed.
  auto spin_1m_locked = spin_1m_dark;
  spin_1m_locked[17] = 0x02;
  spin_1m_locked = sign_dc92(spin_1m_locked);
  feed(wf, wf_uart, spin_1m_locked);
  feed(wf, wf_uart, spin_1m_lit);
  feed(wf, wf_uart, spin_1m_locked);
  feed(wf, wf_uart, spin_1m_lit);
  assert(wf_status.state == "Running" && wf_display.state == "0:01");
  feed(wf, wf_uart, spin_cancel_chime);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && wf_lock.state);
  feed(wf, wf_uart, spin_cancel_coast);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && wf_lock.state);
  feed(wf, wf_uart, powered_off);
  assert(wf_status.state == "Off" && !wf_lock.state);

  // Muted cancel at 0:01 (byte 24 = 0x00, door lock still lit on blank frame) also reports Off.
  feed(wf, wf_uart, spin_1m_locked);
  feed(wf, wf_uart, spin_1m_lit);
  feed(wf, wf_uart, spin_1m_locked);
  feed(wf, wf_uart, spin_1m_lit);
  assert(wf_status.state == "Running" && wf_display.state == "0:01");
  feed(wf, wf_uart, spin_cancel_coast);
  assert(wf_status.state == "Off" && wf_stage.state == "Off" && wf_lock.state);
  feed(wf, wf_uart, powered_off);

  // Pausing at 0:01, switching to a non-time load-sensing cycle with stage LEDs dark, and cancelling:
  // stage must stay None on both blink halves (no 1 Hz Spin flap) and stale 0:01 must not trigger Completed.
  feed(wf, wf_uart, spin_1m_lit);
  feed(wf, wf_uart, spin_1m_dark);
  feed(wf, wf_uart, spin_1m_lit);
  feed(wf, wf_uart, spin_1m_dark);
  assert(wf_status.state == "Running" && wf_display.state == "0:01");
  delay(2100);
  feed(wf, wf_uart, spin_1m_dark);
  assert(wf_status.state == "Paused");
  auto sensing_lit = completed;
  sensing_lit[7] = 0x40;
  sensing_lit[14] = 0x80;
  sensing_lit[15] = 0x40; // Non-time dash segment, no stage bits set.
  sensing_lit = sign_dc92(sensing_lit);
  auto sensing_dark = completed;
  sensing_dark[15] = 0x40;
  sensing_dark = sign_dc92(sensing_dark);
  feed(wf, wf_uart, sensing_lit);
  feed(wf, wf_uart, sensing_dark);
  feed(wf, wf_uart, sensing_lit);
  assert(wf_status.state == "Running" && wf_stage.state == "Idle");
  feed(wf, wf_uart, sensing_dark);
  assert(wf_status.state == "Running" && wf_stage.state == "Idle" && wf_display.state == "Sensing");
  // Captured WF45T6000AW load-sensing beat where all three digits go dark for ~200 ms mid-animation.
  const auto sensing_blank_beat = wf_hex("5AA5C018001E001C010001000100008000830000000000FF000000000023000CAB");
  delay(200);
  feed(wf, wf_uart, sensing_blank_beat);
  assert(wf_display.state == "Sensing");
  delay(900);
  feed(wf, wf_uart, sensing_blank_beat);
  assert(wf_display.state == "—");
  feed(wf, wf_uart, sensing_lit);
  assert(wf_display.state == "Sensing");
  feed(wf, wf_uart, completed);
  assert(wf_status.state == "Off" && wf_stage.state == "Off");
  // Off resets every per-cycle reading.
  assert(wf_display.state == "Off" && wf_program.state == "Off" && wf_temperature.state == "Off");
  assert(!wf_delay.state && !wf_pre_soak.state);

  // Multi-program LEDs with "0" on byte 15 is not a completion frame.
  auto multi_prog_zero = door_unlocked;
  multi_prog_zero[12] = 0x80;
  multi_prog_zero[14] = 0x80;
  feed(wf, wf_uart, sign_dc92(multi_prog_zero));
  assert(wf_status.state == "Idle");

  // Self Clean reminder: the 1 Hz icon blink is held, and a post-cycle reminder frame blinking the icon
  // (alone or with the Self Clean dial LED) on an otherwise dark panel neither ends Completed nor overwrites
  // the completed cycle's Program.
  TestUART sc_uart;
  SamsungWasherComponent sc;
  text_sensor::TextSensor sc_status, sc_program, sc_display;
  binary_sensor::BinarySensor sc_self_clean, sc_alarm;
  sc.set_uart_parent(&sc_uart);
  sc.set_model(WasherModel::DC92_02392H);
  sc.set_cycle_status_text_sensor(&sc_status);
  sc.set_program_indicator_text_sensor(&sc_program);
  sc.set_displayed_time_text_sensor(&sc_display);
  sc.set_self_clean_indicator_binary_sensor(&sc_self_clean);
  sc.set_alarm_binary_sensor(&sc_alarm);
  sc.setup();
  assert(sc_status.state == "Off" && !sc_self_clean.state && sc_alarm.state);
  auto reminder = temperature_1;
  reminder[17] |= 0x04;
  reminder = sign_dc92(reminder);
  feed(sc, sc_uart, temperature_1);
  feed(sc, sc_uart, reminder);
  assert(sc_self_clean.state && sc_program.state == "Normal");
  delay(1000);
  feed(sc, sc_uart, temperature_1);  // Dark half of the blink.
  assert(sc_self_clean.state);
  delay(2600);
  feed(sc, sc_uart, temperature_1);
  assert(!sc_self_clean.state);
  feed(sc, sc_uart, door_unlocked);  // End-of-cycle "0".
  assert(sc_status.state == "Completed" && sc_program.state == "Normal");
  auto icon_only = wf_hex("5AA5C00000000000000000000000000000000000000000FF0000000000230054D2");
  icon_only[17] = 0x04;
  auto icon_and_dial = icon_only;
  icon_and_dial[14] = 0x40;
  icon_only = sign_dc92(icon_only);
  icon_and_dial = sign_dc92(icon_and_dial);
  feed(sc, sc_uart, icon_only);
  assert(sc_status.state == "Completed" && sc_program.state == "Normal" && sc_display.state == "End" &&
         sc_self_clean.state && sc_alarm.state);
  feed(sc, sc_uart, wf_hex("5AA5C00000000000000000000000000000000000000000FF0000000000230054D2"));
  feed(sc, sc_uart, icon_and_dial);
  feed(sc, sc_uart, wf_hex("5AA5C00000000000000000000000000000000000000000FF0000000000230054D2"));
  assert(sc_status.state == "Completed" && sc_program.state == "Normal" && sc_self_clean.state);
  // Powering off clears the held reminder immediately without waiting 2.5 s.
  feed(sc, sc_uart, powered_off);
  assert(sc_status.state == "Off" && !sc_self_clean.state);
  // Selecting the Self Clean program does not light the reminder icon (capture from #3).
  feed(sc, sc_uart, wf_hex("5AA5C018011F01400118014F01ED40DB00800000000000FF0000000000230005D0"));
  assert(sc_status.state == "Idle" && sc_program.state == "Self Clean" && !sc_self_clean.state);

  // frame_log publishes each frame once, ignoring repeats among the last 8 logged frames (blink halves).
  TestUART log_uart;
  SamsungWasherComponent logged;
  text_sensor::TextSensor frame_log;
  logged.set_uart_parent(&log_uart);
  logged.set_model(WasherModel::DC92_02392H);
  logged.set_frame_log_text_sensor(&frame_log);
  int logged_count = 0;
  frame_log.add_on_state_callback([&](const std::string &) { ++logged_count; });
  for (const std::vector<uint8_t> &f : {temperature_1, reminder, temperature_1, reminder, rinse_0, temperature_1})
    feed(logged, log_uart, f);
  assert(logged_count == 3 && frame_log.state == format_hex(rinse_0));
  assert(frame_log.state.size() == 66);
  // A >5 s UART silence (power-off) clears the dedup ring so the next power-on logs its full startup sequence.
  delay(5100);
  feed(logged, log_uart, temperature_1);
  assert(logged_count == 4 && frame_log.state == format_hex(temperature_1));

  // DC92-02392H (WF45T6000AW): Sanitize slot is Activewear, and byte 5 bit 6 is Alarm Off.
  TestUART t6000_uart;
  SamsungWasherComponent t6000;
  text_sensor::TextSensor t6000_program;
  binary_sensor::BinarySensor t6000_alarm;
  t6000.set_uart_parent(&t6000_uart);
  t6000.set_model(WasherModel::DC92_02392H);
  t6000.set_program_indicator_text_sensor(&t6000_program);
  t6000.set_alarm_binary_sensor(&t6000_alarm);
  feed(t6000, t6000_uart, wf_hex("5AA5C018011E815C0118015B01DB00FF00800000000000FF00000000002300476E"));
  assert(t6000_program.state == "Activewear" && t6000_alarm.state);
  feed(t6000, t6000_uart, steam_on); // Byte 5 bit 6 set -> Alarm Off LED lit -> alarm false.
  assert(!t6000_alarm.state);

  // Captured WF45T6000AW dC (Start pressed with the door open): the code flashes at 1 Hz, with all three digits
  // dark in between, until the washer is turned off.
  TestUART dc_uart;
  SamsungWasherComponent dc_washer;
  text_sensor::TextSensor dc_display;
  binary_sensor::BinarySensor dc_lock;
  dc_washer.set_uart_parent(&dc_uart);
  dc_washer.set_model(WasherModel::DC92_02392H);
  dc_washer.set_displayed_time_text_sensor(&dc_display);
  dc_washer.set_lock_indicator_binary_sensor(&dc_lock);
  const auto dc_lit = wf_hex("5AA5C018001E005C0100010001DE80B900820000000000FF0000000000230055E4");
  const auto dc_dark = wf_hex("5AA5C018001E005C010001000180808000800000000000FF000000000023008772");
  feed(dc_washer, dc_uart, dc_lit);
  assert(dc_display.state == "dC" && dc_lock.has_state() && !dc_lock.state);
  delay(500);
  feed(dc_washer, dc_uart, dc_dark);
  assert(dc_display.state == "dC" && !dc_lock.state);
  feed(dc_washer, dc_uart, dc_lit);
  delay(1100);
  feed(dc_washer, dc_uart, dc_dark);  // Dark for over a second: no longer the flashing code.
  assert(dc_display.state == "—");
  feed(dc_washer, dc_uart, dc_lit);
  assert(dc_display.state == "dC");
  feed(dc_washer, dc_uart, temperature_1);  // Time display clears held text so a subsequent blank frame does not echo "48".
  assert(dc_display.state == "0:48");
  delay(200);
  feed(dc_washer, dc_uart, dc_dark);
  assert(dc_display.state == "—");
  // Unlisted 3-character display text (e.g. "Hot") decodes generically rather than reporting "Sensing".
  auto hot_text = dc_dark;
  hot_text[11] = 0x76;  // H
  hot_text[13] = 0xdc;  // o + Wash LED
  hot_text[15] = 0xf8;  // t + Rinse LED
  feed(dc_washer, dc_uart, sign_dc92(hot_text));
  assert(dc_display.state == "Hot");
  feed(dc_washer, dc_uart, dc_lit);
  assert(dc_display.state == "dC");
  feed(dc_washer, dc_uart, powered_off);  // Powering off clears the held code immediately without waiting 1 s.
  assert(dc_display.state == "Off");

  // DC92-02401A (DVE45T6000W dryer): native dryer programs, columns, indicators and stages.
  TestUART dryer_uart;
  SamsungWasherComponent dryer;
  text_sensor::TextSensor dr_status, dr_stage, dr_program, dr_dryness, dr_temp, dr_time, dr_display;
  binary_sensor::BinarySensor dr_wp, dr_eco, dr_damp, dr_sensor_dry, dr_filter, dr_child_lock, dr_drum_light, dr_alarm;
  dryer.set_uart_parent(&dryer_uart);
  dryer.set_model(WasherModel::DC92_02401A);
  dryer.set_cycle_status_text_sensor(&dr_status);
  dryer.set_cycle_stage_text_sensor(&dr_stage);
  dryer.set_program_indicator_text_sensor(&dr_program);
  dryer.set_dryness_selection_text_sensor(&dr_dryness);
  dryer.set_temperature_selection_text_sensor(&dr_temp);
  dryer.set_time_selection_text_sensor(&dr_time);
  dryer.set_displayed_time_text_sensor(&dr_display);
  dryer.set_wrinkle_prevent_indicator_binary_sensor(&dr_wp);
  dryer.set_eco_dry_indicator_binary_sensor(&dr_eco);
  dryer.set_damp_alert_indicator_binary_sensor(&dr_damp);
  dryer.set_sensor_dry_indicator_binary_sensor(&dr_sensor_dry);
  dryer.set_filter_check_indicator_binary_sensor(&dr_filter);
  dryer.set_child_lock_indicator_binary_sensor(&dr_child_lock);
  dryer.set_drum_light_binary_sensor(&dr_drum_light);
  dryer.set_alarm_binary_sensor(&dr_alarm);

  // Captured frames from Samsung DVE45T6000W (DC92-02401A), including power-on Filter Check blink (byte 17 = 0x03).
  const auto dr_delicates = wf_hex("5AA5C010000040400100010001DB00ED00010000000000FF00000000003300B101");
  const auto dr_delicates_muted = wf_hex("5AA5C010000040400100010001DB00ED00090000000000FF000000000023005919");
  const auto dr_normal_cl = wf_hex("5AA5C01E000001400100010001ED808600050000000000FF000000000023004EB2");
  const auto dr_normal = wf_hex("5AA5C01E000000400100010001E680DB00010000000000FF0000000000230091EF");
  const auto dr_filter_blink = wf_hex("5AA5C01E000000400100010001E680DB00030000000000FF00000000002300672D");
  const auto dr_air_fluff = wf_hex("5AA5C0000010004000000000005B40BF00000000000000FF00000000002300B6E9");

  feed(dryer, dryer_uart, dr_delicates);
  assert(dr_program.state == "Delicates" && dr_dryness.state == "3" && dr_temp.state == "Low");
  assert(dr_time.state == "—" && dr_display.state == "0:25" && dr_stage.state == "Drying >> Cooling");
  assert(dr_sensor_dry.state && dr_drum_light.state && dr_alarm.state && !dr_filter.state && !dr_child_lock.state);
  assert(!dr_wp.state && !dr_eco.state && !dr_damp.state);

  feed(dryer, dryer_uart, dr_filter_blink);
  assert(dr_sensor_dry.state && dr_filter.state && !dr_drum_light.state && !dr_child_lock.state);
  delay(600);
  feed(dryer, dryer_uart, dr_normal);  // Dark half of the 1 Hz Filter Check blink (~400 ms lit / ~600 ms dark).
  assert(dr_filter.state);
  delay(1000);

  feed(dryer, dryer_uart, dr_delicates_muted);
  assert(!dr_alarm.state);

  feed(dryer, dryer_uart, dr_normal_cl);
  assert(dr_program.state == "Normal" && dr_dryness.state == "4" && dr_temp.state == "4");
  assert(dr_display.state == "0:51" && dr_child_lock.state && dr_alarm.state);

  feed(dryer, dryer_uart, dr_normal);
  assert(!dr_child_lock.state && dr_display.state == "0:42" && dr_stage.state == "Drying >> Cooling");

  feed(dryer, dryer_uart, dr_air_fluff);
  assert(dr_program.state == "Air Fluff" && dr_time.state == "20 min" && dr_temp.state == "—");
  assert(dr_dryness.state == "—" && dr_display.state == "0:20" && dr_stage.state == "Cooling");
  assert(!dr_sensor_dry.state && !dr_filter.state);

  // Synthesize Eco Dry (b3|=0x20), Damp Alert (b5|=0x40), Wrinkle Prevent (b7|=0x10) and "End" display.
  auto dr_opts = dr_normal;
  dr_opts[3] |= 0x20;
  dr_opts[5] |= 0x40;
  dr_opts[7] |= 0x10;
  feed(dryer, dryer_uart, sign_dc92(dr_opts));
  assert(dr_eco.state && dr_damp.state && dr_wp.state);

  auto dr_end = dr_air_fluff;
  dr_end[7] = 0x00;
  dr_end[11] = 0x79; // E
  dr_end[13] = 0x54; // n
  dr_end[15] = 0x5e; // d
  feed(dryer, dryer_uart, sign_dc92(dr_end));
  assert(dr_display.state == "End" && dr_status.state == "Completed" && dr_stage.state == "Done");

  // Start a running Drying cycle with Wrinkle Prevent enabled; a door-open error display ("dC", 0x5e / 0x39)
  // must NOT be treated as Completed or Wrinkle Prevent.
  auto dr_run_lit = dr_normal;
  dr_run_lit[7] |= 0x10;
  dr_run_lit = sign_dc92(dr_run_lit);
  auto dr_run_dark = dr_normal;
  dr_run_dark[7] = (dr_run_dark[7] & ~0x40) | 0x10;
  dr_run_dark[13] &= ~0x80;
  dr_run_dark[14] &= ~0x80;
  dr_run_dark = sign_dc92(dr_run_dark);
  feed(dryer, dryer_uart, dr_run_lit);
  assert(dr_status.state == "Idle");
  feed(dryer, dryer_uart, dr_run_dark);
  feed(dryer, dryer_uart, dr_run_lit);
  feed(dryer, dryer_uart, dr_run_dark);
  assert(dr_status.state == "Running" && dr_stage.state == "Drying" && dr_wp.state);
  auto dr_dc_error = completed;
  dr_dc_error[7] = 0x10;
  dr_dc_error[13] = 0x5e; // d
  dr_dc_error[15] = 0x39; // C
  feed(dryer, dryer_uart, sign_dc92(dr_dc_error));
  assert(dr_status.state == "Running" && dr_stage.state == "Drying");
  assert(dr_display.state == "dC");

  // Captured post-cycle Wrinkle Prevent frames from DVE45T6000W (DC92-02401A):
  // displays single "0" (0x3F on byte 15) while blinking byte 7 between 0x10 (400 ms) and 0x00 (600 ms).
  const auto dr_wp_lit = wf_hex("5AA5C00000000010000000000000003F00000000000000FF000000000023000885");
  const auto dr_wp_dark = wf_hex("5AA5C00000000000000000000000003F00000000000000FF0000000000230048D6");
  feed(dryer, dryer_uart, dr_wp_lit);
  assert(dr_status.state == "Completed" && dr_stage.state == "Wrinkle Prevent" && dr_wp.state);
  assert(dr_display.state == "End");
  delay(600);
  feed(dryer, dryer_uart, dr_wp_dark);
  assert(dr_status.state == "Completed" && dr_stage.state == "Wrinkle Prevent" && dr_wp.state);
  delay(400);
  feed(dryer, dryer_uart, dr_wp_lit);
  assert(dr_status.state == "Completed" && dr_stage.state == "Wrinkle Prevent" && dr_wp.state);
  // A muted chime stays muted through Wrinkle Prevent frames, which turn off the sound-off LED.
  feed(dryer, dryer_uart, dr_delicates_muted);
  assert(!dr_alarm.state);
  feed(dryer, dryer_uart, dr_wp_lit);
  assert(dr_status.state == "Completed" && !dr_alarm.state);
  // Captured DVE45T6000W power cycle with Child Lock on and the chime muted: the power-off frames and the
  // power-on dial sweep turn every setting LED off, and the first lit frame after the sweep shows both again.
  feed(dryer, dryer_uart, wf_hex("5AA5C01E000000400000000001CF80ED000D0000000000FF0000000000230066F8"));
  assert(dr_child_lock.state && !dr_alarm.state);
  for (const char *hex : {"5AA5C00000000000000000000000000000000000000000FF0000000000230054D2",
                          "5AA5C00000000000000000000000000000000000000000FF000000000003005234",
                          "5AA5C00000008000000000000000400000000000000000FF00000000002300F2F6",
                          "5AA5C000000080008000C0004000400000000000000000FF000000000023008D89",
                          "5AA5C00000008000C000C000C000400000000000000000FF00000000002300DE98",
                          "5AA5C0000000C000C000C000C000C00000000000000000FF000000000023004180"}) {
    feed(dryer, dryer_uart, wf_hex(hex));
    assert(dr_status.state == "Off" && dr_child_lock.state && !dr_alarm.state);
  }
  feed(dryer, dryer_uart, wf_hex("5AA5C01E000000400100010001E680DB000F0000000000FF0000000000230071E3"));
  assert(dr_program.state == "Normal" && dr_child_lock.state && !dr_alarm.state);

  // Fresh component (or recovery after UART timeout) entering mid-Wrinkle-Prevent without a prior End frame.
  TestUART fresh_dr_uart;
  SamsungWasherComponent fresh_dryer;
  text_sensor::TextSensor fresh_dr_status, fresh_dr_stage;
  binary_sensor::BinarySensor fresh_dr_wp, fresh_dr_filter, fresh_dr_drum_light;
  fresh_dryer.set_uart_parent(&fresh_dr_uart);
  fresh_dryer.set_model(WasherModel::DC92_02401A);
  fresh_dryer.set_cycle_status_text_sensor(&fresh_dr_status);
  fresh_dryer.set_cycle_stage_text_sensor(&fresh_dr_stage);
  fresh_dryer.set_wrinkle_prevent_indicator_binary_sensor(&fresh_dr_wp);
  fresh_dryer.set_filter_check_indicator_binary_sensor(&fresh_dr_filter);
  fresh_dryer.set_drum_light_binary_sensor(&fresh_dr_drum_light);
  feed(fresh_dryer, fresh_dr_uart, dr_wp_dark);
  assert(fresh_dr_status.state == "Completed" && fresh_dr_stage.state == "Done" && !fresh_dr_wp.state);
  delay(600);
  feed(fresh_dryer, fresh_dr_uart, dr_wp_lit);
  assert(fresh_dr_status.state == "Completed" && fresh_dr_stage.state == "Wrinkle Prevent" && fresh_dr_wp.state);
  delay(600);
  feed(fresh_dryer, fresh_dr_uart, dr_wp_dark);
  assert(fresh_dr_status.state == "Completed" && fresh_dr_stage.state == "Wrinkle Prevent" && fresh_dr_wp.state);
  feed(fresh_dryer, fresh_dr_uart, completed);
  assert(fresh_dr_status.state == "Completed" && fresh_dr_stage.state == "Done" && !fresh_dr_wp.state);
  feed(fresh_dryer, fresh_dr_uart, powered_off);
  assert(fresh_dr_status.state == "Off" && fresh_dr_stage.state == "Off" && !fresh_dr_drum_light.state);
  // Captured DVE45T6000W door-open frame while Off (byte 29 = 0x13): drum_light turns on while Off, clears on
  // door close (0x03), and resets if UART goes silent after the ~2 min lamp timer.
  const auto dr_door_open_off = wf_hex("5AA5C00000000000000000000000000000000000000000FF000000000013005147");
  feed(fresh_dryer, fresh_dr_uart, dr_door_open_off);
  assert(fresh_dr_status.state == "Off" && fresh_dr_drum_light.state);
  feed(fresh_dryer, fresh_dr_uart, powered_off);
  assert(fresh_dr_status.state == "Off" && !fresh_dr_drum_light.state);
  feed(fresh_dryer, fresh_dr_uart, dr_door_open_off);
  assert(fresh_dr_drum_light.state);
  delay(5100);
  fresh_dryer.update();
  assert(!fresh_dr_drum_light.state);
  // On DC92-02401A, byte 17 bit 1 (0x02) is Filter Check rather than Door Lock, so it is not a blank panel.
  feed(fresh_dryer, fresh_dr_uart, spin_cancel_coast);
  assert(fresh_dr_status.state == "Idle" && fresh_dr_filter.state);

  // Blinking stage-less dryer display ("dC") stays None on both halves, and Power cancel (byte 24 = 0x03) at 0:01 is Off.
  auto dr_dc_lit = dr_dc_error;
  dr_dc_lit[7] |= 0x40;
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_dc_lit));
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_dc_error));
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_dc_lit));
  assert(fresh_dr_status.state == "Running" && fresh_dr_stage.state == "Idle");
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_dc_error));
  assert(fresh_dr_status.state == "Running" && fresh_dr_stage.state == "Idle");
  auto dr_1m = dr_air_fluff;
  dr_1m[13] = 0x00;
  dr_1m[15] = 0x86; // 0:01 with Cooling LED lit
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_1m));
  assert(fresh_dr_status.state == "Running" && fresh_dr_stage.state == "Cooling");
  auto dr_power_off_chime = completed;
  dr_power_off_chime[24] = 0x03;
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_power_off_chime));
  assert(fresh_dr_status.state == "Off" && fresh_dr_stage.state == "Off" && !fresh_dr_filter.state);
  feed(fresh_dryer, fresh_dr_uart, completed);
  assert(fresh_dr_status.state == "Off" && fresh_dr_stage.state == "Off");

  // Even on a muted dryer (byte 24 = 0x00), a non-time "dC" error replacing 0:01 clears last_running_minutes_ so cancel is Off.
  auto dr_1m_dark = dr_1m;
  dr_1m_dark[7] &= ~0x40;
  dr_1m_dark[15] &= ~0x80;
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_1m));
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_1m_dark));
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_1m));
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_1m_dark));
  assert(fresh_dr_status.state == "Running" && fresh_dr_stage.state == "Cooling");
  feed(fresh_dryer, fresh_dr_uart, sign_dc92(dr_dc_error));
  feed(fresh_dryer, fresh_dr_uart, completed);
  assert(fresh_dr_status.state == "Off" && fresh_dr_stage.state == "Off");

  std::puts("PASS: component runtime tests");
  std::exit(0);
}

}  // namespace esphome::samsung_washer::test
