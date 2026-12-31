#include "../components/samsung_washer/washer_parser.h"
#include <cassert>
#include <fstream>
#include <iterator>
#include <iostream>

int main(int argc, char **argv) {
  assert(argc == 4);
  for (size_t length : {30, 32, 33}) {
    std::vector<uint8_t> frame(length, 0);
    frame[0] = 0x5a;
    frame[1] = 0xa5;
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < length - 2; ++i) {
      crc ^= uint16_t(frame[i]) << 8;
      for (int bit = 0; bit < 8; ++bit)
        crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    frame[length - 2] = crc >> 8;
    frame[length - 1] = crc & 0xff;
    WasherParser framing(length);
    int frames = 0;
    auto feed = [&](const std::vector<uint8_t> &bytes) {
      for (auto b : bytes) framing.feed(b, [&](const std::vector<uint8_t> &p) {
        assert(p == frame);
        ++frames;
      });
    };
    feed({0xff, 0, 0x5a, 0x5a}); // Noise and repeated header prefix.
    feed(frame);
    feed(frame); // Back-to-back frames.
    assert(frames == 2);
    auto corrupt = frame;
    corrupt[7] ^= 1;
    feed(corrupt);
    assert(frames == 2); // Bad CRC must not reach the callback.
    auto dropped = frame;
    dropped.erase(dropped.begin() + 7);
    feed(dropped);
    feed(frame);
    assert(frames == 3); // Recover a header inside a rejected frame.
    auto inserted = frame;
    inserted.insert(inserted.begin() + 7, 0xff);
    feed(inserted);
    feed(frame);
    assert(frames == 4);
    // Framing state belongs to the parser instance, not the other UART.
    WasherParser other(length);
    other.feed(0x5a, [](const std::vector<uint8_t> &) { assert(false); });
    feed(frame);
    assert(frames == 5);
  }
  std::ifstream file(argv[1], std::ios::binary);
  assert(file);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
  WasherParser parser(std::stoi(argv[2]));
  int found = 0;
  WasherCycleStatus captured_cycle;
  for (auto b : bytes) parser.feed(b, [&](const std::vector<uint8_t> &p) {
    ++found;
    if (p.size() == 32) {
      captured_cycle.feed(p[23], p[18] != 0 || p[20] != 0);
      if (p[23] == 0x0e) assert(std::string(captured_cycle.status(true)) == "Completed");
    }
  });
  assert(found == std::stoi(argv[3]));
  assert(washer_digit(0xf4) == 7);
  assert(washer_digit(0x1e) == -1);
  // The live panel suppresses leading digits for single-minute countdowns.
  const uint8_t digits[] = {0x77, 0x30, 0x6b, 0x79, 0x3c, 0x5d, 0x5f, 0x74, 0x7f, 0x7d};
  for (int minute = 0; minute < 10; ++minute) {
    assert(washer_time_minutes(0, 0, digits[minute]) == minute);
    assert(washer_time_minutes(0x80, 0x80, digits[minute] | 0x80) == minute);
    assert(washer_time_minutes(0, 0x77, digits[minute]) == minute);
  }
  assert(washer_time_minutes(0x6b, 0x5d, 0x77) == 170); // 2:50
  assert(washer_time_minutes(0x30, 0x77, 0x5d) == 65); // 1:05
  assert(washer_time_minutes(0, 0, 0) == -1); // Blank is not zero.
  assert(washer_time_minutes(0, 0x5f, 0x77) == -1); // Invalid minute tens.
  assert(washer_time_minutes(0, 0x30, 0x1e) == -1); // Delay End, not H:MM.
  assert(washer_time_minutes(0x1e, 0x77, 0x77) == -1);
  assert(washer_time_minutes(0x30, 0, 0x5d) == -1); // Not a leading blank.
  WasherCycleStatus cycle;
  auto expect = [&](uint8_t event, bool lit, const char *status) {
    cycle.feed(event, lit);
    assert(std::string(cycle.status(true)) == status);
  };
  // Blinking alone must not restore Running after reboot or UART loss.
  for (int i = 0; i < 4; ++i) {
    expect(0, false, "Unknown");
    expect(0, true, "Unknown");
  }
  expect(4, true, "Unknown");
  expect(4, true, "Unknown"); // Repeated Start cannot add a blink.
  for (int i = 0; i < 2; ++i) {
    expect(0, false, "Unknown");
    expect(0, true, "Unknown");
  }
  expect(0, false, "Unknown");
  expect(0, true, "Running");
  expect(5, true, "Paused");
  for (int i = 0; i < 4; ++i) {
    expect(0, false, "Paused");
    expect(0, true, "Paused");
  }
  expect(4, false, "Unknown"); // Resume requires fresh Start confirmation.
  for (int i = 0; i < 3; ++i) {
    expect(0, true, i == 2 ? "Running" : "Unknown");
    expect(0, false, i == 2 ? "Running" : "Unknown");
  }
  expect(0x0e, false, "Completed");
  expect(0x0e, false, "Completed"); // Repeated event is harmless.
  expect(0, false, "Completed"); // Latches after the one-frame event.
  expect(4, false, "Unknown"); // New Start clears completion.
  expect(0x0e, false, "Completed"); // Finish during pending Start.
  for (int i = 0; i < 4; ++i) {
    expect(0, false, "Completed");
    expect(0, true, "Completed"); // Old pending blinks cannot restart it.
  }
  expect(5, false, "Paused");
  cycle.reset(); // Detected panel off resets event/blink history.
  assert(std::string(cycle.status(false)) == "Off");
  expect(0, true, "Unknown"); // Panel on is not evidence of a running cycle.
  expect(0x0e, false, "Completed"); // Can observe a finish after a reboot.
  cycle.reset(); // UART loss must also forget completion.
  expect(0, true, "Unknown");
  WasherDc9202395aCycleStatus dc92_cycle;
  assert(std::string(dc92_cycle.status()) == "Unknown");
  // A single power-on LED transition (0 -> 1) held steady must not trigger Running or Paused.
  dc92_cycle.feed(false, false, 0x23, 42, false, false, 0);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(true, false, 0x23, 42, false, false, 700);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(true, false, 0x23, 42, false, false, 700 + WasherDc9202395aCycleStatus::kSteadyMs);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  // Powering off from idle sends a 2-second blank 0x23 chime frame before 0x03; must report Off, not Completed.
  dc92_cycle.feed(false, true, 0x23, -1, false, false, 4000);
  assert(std::string(dc92_cycle.status()) == "Off");
  dc92_cycle.feed(false, true, 0x03, -1, false, false, 6000);
  assert(std::string(dc92_cycle.status()) == "Off");

  // Three edges stretched across >= kSteadyMs (500 -> 2000 -> 3500 = 3000 ms span) must stay Unknown.
  WasherDc9202395aCycleStatus slow_edges;
  slow_edges.feed(true, false, 0x23, 20, false, false, 0);
  assert(std::string(slow_edges.status()) == "Unknown");
  slow_edges.feed(false, false, 0x23, 20, false, false, 500);
  assert(std::string(slow_edges.status()) == "Unknown");
  slow_edges.feed(true, false, 0x23, 20, false, false, 2000);
  assert(std::string(slow_edges.status()) == "Unknown");
  slow_edges.feed(false, false, 0x23, 20, false, false, 3500);
  assert(std::string(slow_edges.status()) == "Unknown");
  slow_edges.feed(false, false, 0x23, 20, false, false, 5500);
  assert(std::string(slow_edges.status()) == "Unknown");

  // Starting a cycle requires 3 consecutive blink edges within kSteadyMs.
  dc92_cycle.feed(true, false, 0x33, 20, false, false, 7000);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(false, false, 0x33, 20, false, false, 7500);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(true, false, 0x33, 20, false, false, 8000);
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(false, false, 0x33, 20, false, false, 8500);
  assert(std::string(dc92_cycle.status()) == "Running");
  dc92_cycle.feed(true, false, 0x33, 20, false, false, 9000);
  assert(std::string(dc92_cycle.status()) == "Running");
  dc92_cycle.feed(true, false, 0x33, 20, false, false, 9000 + WasherDc9202395aCycleStatus::kSteadyMs - 1);
  assert(std::string(dc92_cycle.status()) == "Running"); // The held half of a blink.
  dc92_cycle.feed(true, false, 0x33, 20, false, false, 9000 + WasherDc9202395aCycleStatus::kSteadyMs);
  assert(std::string(dc92_cycle.status()) == "Paused");

  // Resuming from Paused also enforces the full 2-second window across all 3 edges.
  WasherDc9202395aCycleStatus slow_resume = dc92_cycle;
  slow_resume.feed(false, false, 0x33, 19, false, false, 11500);
  assert(std::string(slow_resume.status()) == "Paused");
  slow_resume.feed(true, false, 0x33, 19, false, false, 13000);
  assert(std::string(slow_resume.status()) == "Paused");
  slow_resume.feed(false, false, 0x33, 19, false, false, 14500);
  assert(std::string(slow_resume.status()) == "Paused");
  slow_resume.feed(false, false, 0x33, 19, false, false, 16500);
  assert(std::string(slow_resume.status()) == "Paused");

  dc92_cycle.feed(false, false, 0x33, 19, false, false, 12000);
  assert(std::string(dc92_cycle.status()) == "Paused");
  dc92_cycle.feed(true, false, 0x33, 19, false, false, 12500);
  assert(std::string(dc92_cycle.status()) == "Paused");
  dc92_cycle.feed(false, false, 0x33, 19, false, false, 13000);
  assert(std::string(dc92_cycle.status()) == "Running");

  // Cancelling mid-cycle (> 2 min left, no End/0 glyph) reports Off rather than Completed.
  dc92_cycle.feed(false, true, 0x33, -1, false, false, 14000);
  assert(std::string(dc92_cycle.status()) == "Off");

  // Fresh tracker after a restart or UART timeout still recovers Completed from end_done (single-zero frame).
  WasherDc9202395aCycleStatus recovered;
  recovered.feed(true, false, 0x23, 1, false, false, 0);
  assert(std::string(recovered.status()) == "Unknown");
  recovered.feed(false, false, 0x23, 0, false, true, 100);
  assert(std::string(recovered.status()) == "Completed");
  recovered.feed(false, true, 0x23, -1, false, false, 200);
  assert(std::string(recovered.status()) == "Completed");
  recovered.feed(false, true, 0x03, -1, false, false, 2200);
  assert(std::string(recovered.status()) == "Off");

  // Natural finish reaching <= 2 minutes before blank 0x23/0x33 reports Completed.
  dc92_cycle.feed(true, false, 0x23, 2, false, false, 15000);
  dc92_cycle.feed(false, false, 0x23, 2, false, false, 15500);
  dc92_cycle.feed(true, false, 0x23, 1, false, false, 16000);
  dc92_cycle.feed(false, false, 0x23, 1, false, false, 16500);
  assert(std::string(dc92_cycle.status()) == "Running");
  // Powering off at <= 2 minutes (power_off_blank = true) must report Off rather than Completed.
  WasherDc9202395aCycleStatus late_cancel = dc92_cycle;
  late_cancel.feed(false, true, 0x23, -1, false, false, 16600, true);
  assert(std::string(late_cancel.status()) == "Off");
  late_cancel.feed(false, true, 0x23, -1, false, false, 16700, false);
  assert(std::string(late_cancel.status()) == "Off");
  // Pausing at <= 2 minutes and starting a non-time load-sensing cycle (minutes = -1) must not leak <= 2 minutes.
  WasherDc9202395aCycleStatus paused_near_end = dc92_cycle;
  paused_near_end.feed(false, false, 0x23, 1, false, false, 16500 + WasherDc9202395aCycleStatus::kSteadyMs);
  assert(std::string(paused_near_end.status()) == "Paused");
  paused_near_end.feed(true, false, 0x23, -1, false, false, 19000);
  paused_near_end.feed(false, false, 0x23, -1, false, false, 19500);
  paused_near_end.feed(true, false, 0x23, -1, false, false, 20000);
  assert(std::string(paused_near_end.status()) == "Running");
  paused_near_end.feed(false, true, 0x23, -1, false, false, 20500);
  assert(std::string(paused_near_end.status()) == "Off");
  // Running at 0:00 (minutes = 0) after reboot before blank 0x23 still completes.
  WasherDc9202395aCycleStatus zero_min_run;
  zero_min_run.feed(true, false, 0x23, 0, false, false, 0);
  zero_min_run.feed(false, false, 0x23, 0, false, false, 500);
  zero_min_run.feed(true, false, 0x23, 0, false, false, 1000);
  zero_min_run.feed(false, false, 0x23, 0, false, false, 1500);
  assert(std::string(zero_min_run.status()) == "Running");
  zero_min_run.feed(false, true, 0x23, -1, false, false, 2000);
  assert(std::string(zero_min_run.status()) == "Completed");
  dc92_cycle.feed(false, true, 0x23, -1, false, false, 17000);
  assert(std::string(dc92_cycle.status()) == "Completed");
  dc92_cycle.feed(true, false, 0x23, 42, false, false, 17001);
  assert(std::string(dc92_cycle.status()) == "Unknown"); // Completion does not latch through the next panel.
  dc92_cycle.feed(true, false, 0x23, 42, false, false, 17001 + WasherDc9202395aCycleStatus::kSteadyMs * 3);
  assert(std::string(dc92_cycle.status()) == "Unknown"); // A steady light is not Paused before a new blink.

  // Explicit "End" glyph completes immediately even if Sensor Dry jumped down from > 2 minutes.
  dc92_cycle.feed(false, false, 0x23, 15, false, false, 25000);
  dc92_cycle.feed(true, false, 0x23, 15, false, false, 25500);
  dc92_cycle.feed(false, false, 0x23, 15, false, false, 26000);
  assert(std::string(dc92_cycle.status()) == "Running");
  dc92_cycle.feed(false, false, 0x23, -1, true, false, 27000);
  assert(std::string(dc92_cycle.status()) == "Completed");
  dc92_cycle.feed(false, true, 0x23, -1, false, false, 28000); // Blank chime after End stays Completed.
  assert(std::string(dc92_cycle.status()) == "Completed");
  dc92_cycle.feed(false, true, 0x03, -1, false, false, 30000);
  assert(std::string(dc92_cycle.status()) == "Off");
  dc92_cycle.feed(true, false, 0x03, 42, false, false, 30001); // 0x03 only counts on a blank panel.
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.feed(true, true, 0x00, -1, false, false, 31000); // Blank, but not a captured Off or Completed frame.
  assert(std::string(dc92_cycle.status()) == "Unknown");
  dc92_cycle.reset();
  assert(std::string(dc92_cycle.status()) == "Unknown");
  assert(std::string(washer_option(0x00)) == "None");
  assert(std::string(washer_option(0x08)) == "Intensive");
  assert(std::string(washer_option(0x04)) == "Prewash");
  assert(std::string(washer_option(0x0f)) == "Rinse+");
  assert(washer_delay_hours(0x80, 0xeb, 0x1e) == 2);
  assert(washer_delay_hours(0xb0, 0xbc, 0x1e) == 14);
  assert(washer_delay_hours(0xeb, 0xbc, 0x1e) == 24);
  assert(washer_delay_hours(0xeb, 0xdd, 0x1e) == -1);
  assert(washer_delay_hours(0x80, 0xeb, 0x77) == -1);
  assert(washer_dc92_02395a_bar_level(0x00) == 0);
  assert(washer_dc92_02395a_bar_level(0x10) == 1);
  assert(washer_dc92_02395a_bar_level(0x18) == 2);
  assert(washer_dc92_02395a_bar_level(0x1c) == 3);
  assert(washer_dc92_02395a_bar_level(0x1e) == 4);
  assert(washer_dc92_02395a_bar_level(0x1f) == 5);
  assert(washer_dc92_02395a_bar_level(0x50) == 1); // Soil keeps 0x40 beside the bar.
  assert(washer_dc92_02395a_bar_level(0x14) == -1); // A gap is not a level.
  assert(std::string(washer_dc92_02395a_bar_text(0)) == "0");
  assert(std::string(washer_dc92_02395a_bar_text(5)) == "5");
  assert(std::string(washer_dc92_02395a_bar_text(-1)) == "Unknown");
  assert(std::string(washer_dc92_02395a_spin_text(0)) == "0");
  assert(std::string(washer_dc92_02395a_spin_text(1)) == "No Spin");
  assert(std::string(washer_dc92_02395a_spin_text(4)) == "4");
  assert(std::string(washer_dc92_02395a_spin_text(5)) == "High");
  assert(std::string(washer_dc92_02395a_spin_text(-1)) == "Unknown");
  assert(std::string(washer_dc92_02395a_soil_text(0)) == "0");
  assert(std::string(washer_dc92_02395a_soil_text(1)) == "Light");
  assert(std::string(washer_dc92_02395a_soil_text(3)) == "3");
  assert(std::string(washer_dc92_02395a_soil_text(5)) == "Heavy");
  assert(std::string(washer_dc92_02395a_soil_text(-1)) == "Unknown");
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0, 0) == 0);
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0, 1) == 1);
  assert(washer_dc92_02395a_temperature(0, 0, 0, 1, 1) == 2);
  assert(washer_dc92_02395a_temperature(0, 0, 1, 1, 1) == 3);
  assert(washer_dc92_02395a_temperature(0, 1, 1, 1, 1) == 4);
  assert(washer_dc92_02395a_temperature(1, 1, 1, 1, 1) == 5);
  assert(washer_dc92_02395a_temperature(1, 0, 0, 0, 0) == -1); // Hot lit while cold is off.
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0, 0x81) == 1); // Heavy Duty shares byte 12.
  assert(washer_dc92_02395a_temperature(0, 0, 0, 1, 0x81) == 2);
  assert(washer_dc92_02395a_temperature(1, 1, 1, 1, 0x81) == 5);
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0x81, 1) == 2); // Whites.
  assert(washer_dc92_02395a_temperature(0, 0x40, 1, 1, 1) == 3); // Quick Wash.
  assert(washer_dc92_02395a_temperature(0, 0, 0x40, 0, 1) == 1); // Delicates.
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0, 0x40) == 0); // Rinse & Spin.
  assert(washer_dc92_02395a_temperature(1, 0x81, 1, 1, 1) == 5); // Sanitize.
  assert(washer_dc92_02395a_temperature(0, 0x02, 0, 0, 1) == -1); // A bit that is not a program light.
  assert(washer_dc92_02395a_temperature(0, 0, 0, 0, 0x80) == 0);
  assert(std::string(washer_dc92_02395a_program(0, 0, 0, 0, 0x80)) == "Normal");
  assert(std::string(washer_dc92_02395a_program(0, 0, 0, 0x80, 0)) == "Heavy Duty");
  assert(std::string(washer_dc92_02395a_program(0, 0, 0x80, 0, 0)) == "Whites");
  assert(std::string(washer_dc92_02395a_program(0, 0x80, 0, 0, 0)) == "Bedding");
  assert(std::string(washer_dc92_02395a_program(0x80, 0, 0, 0, 0)) == "Sanitize");
  assert(std::string(washer_dc92_02395a_program(0, 0, 0, 0x40, 0)) == "Rinse & Spin");
  assert(std::string(washer_dc92_02395a_program(0, 0, 0x40, 0, 0)) == "Perm Press");
  assert(std::string(washer_dc92_02395a_program(0, 0x40, 0, 0, 0)) == "Delicates");
  assert(std::string(washer_dc92_02395a_program(0x40, 0, 0, 0, 0)) == "Quick Wash");
  assert(std::string(washer_dc92_02395a_program(0, 0, 0, 0, 0x40)) == "Self Clean");
  assert(washer_dc92_02395a_program(0, 0, 0, 0, 0) == nullptr); // Blink.
  assert(washer_dc92_02395a_program(0, 0, 0, 0x80, 0x80) == nullptr); // Two lights.
  assert(std::string(washer_dc92_02395a_temperature_text(0)) == "No indicator");
  assert(std::string(washer_dc92_02395a_temperature_text(1)) == "Cold");
  assert(std::string(washer_dc92_02395a_temperature_text(3)) == "3");
  assert(std::string(washer_dc92_02395a_temperature_text(5)) == "Hot");
  const uint8_t dc92_digits[] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x27, 0x7f, 0x6f};
  for (int digit = 0; digit < 10; ++digit)
    assert(washer_dc92_02395a_digit(dc92_digits[digit]) == digit);
  assert(washer_dc92_02395a_digit(0x86) == 1); // Bit 7 is not a segment.
  assert(washer_dc92_02395a_digit(0xa7) == 7);
  assert(washer_dc92_02395a_digit(0) == -1);
  assert(washer_dc92_02395a_time_minutes(0, 0xe6, 0x86) == 41);
  assert(washer_dc92_02395a_time_minutes(0, 0x66, 0x86) == 41); // Same digit with bit 7 clear.
  assert(washer_dc92_02395a_time_minutes(0, 0xcf, 0xa7) == 37);
  assert(washer_dc92_02395a_time_minutes(0, 0, 0x06) == 1); // Blank minute tens.
  assert(washer_dc92_02395a_time_minutes(0x06, 0xe6, 0xbf) == 100); // 1:40
  assert(washer_dc92_02395a_time_minutes(0x5b, 0x86, 0xcf) == 133); // 2:13
  assert(washer_dc92_02395a_time_minutes(0, 0x66, 0) == -1); // Blank ones digit.
  assert(washer_dc92_02395a_time_minutes(0, 0x7d, 0x3f) == -1); // Minute tens above 5.
  assert(washer_dc92_02395a_time_minutes(0, 0x86, 0xf4) == -1); // Delay End is not H:MM.
  assert(washer_dc92_02395a_delay_hours(0, 0x86, 0xf4) == 1);
  assert(washer_dc92_02395a_delay_hours(0, 0xdb, 0xf4) == 2);
  assert(washer_dc92_02395a_delay_hours(0, 0xa7, 0xf4) == 7);
  assert(washer_dc92_02395a_delay_hours(0x06, 0xbf, 0xf4) == 10);
  assert(washer_dc92_02395a_delay_hours(0x5b, 0xe6, 0xf4) == 24);
  assert(washer_dc92_02395a_delay_hours(0x86, 0x3f, 0x74) == 10); // Bit 7 is not a segment.
  assert(washer_dc92_02395a_delay_hours(0, 0, 0xf4) == -1); // Blank ones digit.
  assert(washer_dc92_02395a_delay_hours(0, 0x86, 0xed) == -1); // A minute digit is not the letter h.
  assert(washer_dc92_02395a_delay_hours(0x4f, 0x3f, 0xf4) == -1); // 30 hours.
  struct Dc92Sample {
    const char *hex;
    int temperature;
    int rinse;
    int spin;
    int soil;
  };
  const Dc92Sample samples[] = {
      {"5AA5C018001E005C0000000001E680FF00800000000000FF00000000002300A907", 1, 2, 4, 3},
      {"5AA5C018001E005C0000010001E680FD00800000000000FF000000000023003C98", 2, 2, 4, 3},
      {"5AA5C018001E005C0100010001E680ED00800000000000FF000000000023007A99", 3, 2, 4, 3},
      {"5AA5C018001E015C0100010001ED80DB00800000000000FF000000000023006B95", 4, 2, 4, 3},
      {"5AA5C018011E015C0118010601E680BF00800000000000FF000000000023009B4F", 5, 2, 4, 3},
      {"5AA5C018001F005F0018000681ED00EF00800000000000FF00000000002300B2FA", 1, 2, 5, 5},
      {"5AA5C018001F005F0018010681ED00EF00800000000000FF00000000002300670C", 2, 2, 5, 5},
      {"5AA5C018001F005F0118010681ED00EF00800000000000FF000000000023000207", 3, 2, 5, 5},
      {"5AA5C018001F015F0118010681ED00EF00800000000000FF0000000000230047B3", 4, 2, 5, 5},
      {"5AA5C018011F015F0118015B818600CF00800000000000FF000000000023006364", 5, 2, 5, 5},
      {"5AA5C000001E005C0100010001CF806D00800000000000FF00000000002300DBEA", 3, 0, 4, 3},
      {"5AA5C010001E005C0100010001E680DB00800000000000FF00000000002300EBBD", 3, 1, 4, 3},
      {"5AA5C018001E005C0100010001E680ED00800000000000FF000000000023007A99", 3, 2, 4, 3},
      {"5AA5C01C001E005C0100010001ED80DB00800000000000FF00000000002300BC71", 3, 3, 4, 3},
      {"5AA5C01E001E005C0100010001ED80EF00800000000000FF000000000023001095", 3, 4, 4, 3},
      {"5AA5C01F001E005C0118010601BF80FD00800000000000FF00000000002300F00E", 3, 5, 4, 3},
      {"5AA5C010001F00500100010001CF80FF00800000000000FF0000000000230001AE", 3, 1, 5, 1},
      {"5AA5C010001F00580100010001E680BF00800000000000FF00000000002300D13E", 3, 1, 5, 2},
      {"5AA5C010001F005C0100010001E680CF00800000000000FF00000000002300E404", 3, 1, 5, 3},
      {"5AA5C010001F005E0100010001E680FD00800000000000FF00000000002300AF75", 3, 1, 5, 4},
      {"5AA5C010001F005F0118010601CF80EF00800000000000FF0000000000230051DB", 3, 1, 5, 5},
  };
  auto decode_hex = [](const char *hex) {
    std::vector<uint8_t> bytes;
    while (hex[0] != 0 && hex[1] != 0) {
      auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; };
      bytes.push_back((nibble(hex[0]) << 4) | nibble(hex[1]));
      hex += 2;
    }
    return bytes;
  };
  const auto completed = decode_hex("5AA5C00000000000000000000000000000000000000000FF0000000000230054D2");
  const auto powered_off = decode_hex("5AA5C00000000000000000000000000000000000000000FF000000000003005234");
  const auto spin_cancel_chime = decode_hex("5AA5C00000000000000000000000000000020000000000FF030000000023007A92");
  const auto spin_cancel_coast = decode_hex("5AA5C00000000000000000000000000000020000000000FF00000000002300A210");
  const auto spin_lit = decode_hex("5AA5C000001E0040000000000006800600800000000000FF00000000002300AF44");
  const auto spin_dark = decode_hex("5AA5C000001E0000000000000006000600000000000000FF00000000002300195F");
  assert(washer_dc92_02395a_panel_blank(completed.data()) && completed[29] == 0x23);
  assert(!washer_dc92_02395a_is_power_off_blank(completed.data()));
  assert(washer_dc92_02395a_panel_blank(powered_off.data()) && powered_off[29] == 0x03);
  assert(washer_dc92_02395a_panel_blank(spin_cancel_coast.data()) && spin_cancel_coast[29] == 0x23);
  assert(!washer_dc92_02395a_panel_blank(spin_cancel_coast.data(), false));
  assert(washer_dc92_02395a_is_power_off_blank(spin_cancel_chime.data(), false));
  assert(washer_dc92_02395a_is_power_off_blank(spin_cancel_coast.data(), true));
  assert(!washer_dc92_02395a_is_power_off_blank(spin_cancel_coast.data(), false));
  assert(!washer_dc92_02395a_panel_blank(spin_lit.data()) && (spin_lit[7] & 0x40));
  WasherParser dc92_parser(33);
  WasherParser old_parser(32);
  int dc92_frames = 0;
  int old_frames = 0;
  for (const auto &sample : samples) {
    auto bytes = decode_hex(sample.hex);
    assert(bytes.size() == 33);
    for (auto b : bytes) {
      old_parser.feed(b, [&](const std::vector<uint8_t> &) { ++old_frames; });
      dc92_parser.feed(b, [&](const std::vector<uint8_t> &p) {
        ++dc92_frames;
        assert(washer_dc92_02395a_temperature(p[4], p[6], p[8], p[10], p[12]) == sample.temperature);
        assert(washer_dc92_02395a_bar_level(p[3]) == sample.rinse);
        assert(washer_dc92_02395a_bar_level(p[5]) == sample.spin);
        assert(washer_dc92_02395a_bar_level(p[7]) == sample.soil);
      });
    }
  }
  assert(dc92_frames == 21);
  assert(old_frames == 0); // A 32-byte parser must not accept these frames.

  // DC92-02392H (WF45T6000AW) & DC92-02401A (DVE45T6000W) helpers and stage decoding.
  assert(std::string(washer_dc92_02392h_program(0x80, 0, 0, 0, 0)) == "Activewear");
  assert(std::string(washer_dc92_02392h_program(0, 0, 0, 0, 0x80)) == "Normal");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0, 0, 0x80)) == "Normal");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0, 0x80, 0)) == "Heavy Duty");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0x80, 0, 0)) == "Bedding");
  assert(std::string(washer_dc92_02401a_program(0, 0x80, 0, 0, 0)) == "Activewear");
  assert(std::string(washer_dc92_02401a_program(0x80, 0, 0, 0, 0)) == "Sanitize");
  assert(std::string(washer_dc92_02401a_program(0x40, 0, 0, 0, 0)) == "Delicates");
  assert(std::string(washer_dc92_02401a_program(0, 0x40, 0, 0, 0)) == "Perm Press");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0x40, 0, 0)) == "Quick Dry");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0, 0x40, 0)) == "Time Dry");
  assert(std::string(washer_dc92_02401a_program(0, 0, 0, 0, 0x40)) == "Air Fluff");
  assert(washer_dc92_02401a_program(0, 0, 0, 0, 0) == nullptr);
  assert(std::string(washer_dc92_02401a_dryness_text(0)) == "No indicator");
  assert(std::string(washer_dc92_02401a_dryness_text(1)) == "Less");
  assert(std::string(washer_dc92_02401a_dryness_text(5)) == "More");
  assert(std::string(washer_dc92_02401a_temperature_text(0)) == "No indicator");
  assert(std::string(washer_dc92_02401a_temperature_text(1)) == "Low");
  assert(std::string(washer_dc92_02401a_temperature_text(5)) == "High");
  assert(std::string(washer_dc92_02401a_time_text(0)) == "No indicator");
  assert(std::string(washer_dc92_02401a_time_text(1)) == "20 min");
  assert(std::string(washer_dc92_02401a_time_text(5)) == "60 min");
  assert(washer_dc92_02395a_is_end_display(0x79, 0x54, 0x5e));
  assert(!washer_dc92_02395a_is_end_display(0x00, 0x66, 0x5b));

  const auto zero_done_frame = decode_hex("5AA5C00000000000000000000000003F00020000000000FF00000000002300BE14");
  assert(washer_dc92_02395a_is_zero_done(zero_done_frame.data()));
  auto two_programs_zero = zero_done_frame;
  two_programs_zero[12] = 0x80;
  two_programs_zero[14] = 0x80;
  assert(!washer_dc92_02395a_is_zero_done(two_programs_zero.data()));
  assert(!washer_dc92_02395a_is_dial_sweep(two_programs_zero.data()));
  const auto washer_sweep_4 = decode_hex("5AA5C00000008000800000004000400000000000000000FF00000000002300A013");
  const auto washer_sweep_8 = decode_hex("5AA5C00000008000C000C000C000400000000000000000FF00000000002300DE98");
  const auto dryer_sweep_2 = decode_hex("5AA5C00000008000000000000000400000000000000000FF00000000002300F2F6");
  const auto dryer_sweep_10 = decode_hex("5AA5C0000000C000C000C000C000C00000000000000000FF000000000023004180");
  assert(washer_dc92_02395a_is_dial_sweep(washer_sweep_4.data()));
  assert(washer_dc92_02395a_is_dial_sweep(washer_sweep_8.data()));
  assert(washer_dc92_02395a_is_dial_sweep(dryer_sweep_2.data()));
  assert(washer_dc92_02395a_is_dial_sweep(dryer_sweep_10.data()));
  const auto wash_idle = decode_hex("5AA5C018001E005C0100010001E680ED00800000000000FF000000000023007A99");
  assert(!washer_dc92_02395a_is_dial_sweep(wash_idle.data()));
  auto sc_rem_blank = zero_done_frame;
  sc_rem_blank[15] = 0x00;
  sc_rem_blank[14] = 0x40;
  sc_rem_blank[17] = 0x04;
  assert(washer_dc92_02395a_panel_blank(sc_rem_blank.data(), true));
  assert(!washer_dc92_02395a_panel_blank(sc_rem_blank.data(), false)); // Dryer: byte 17 bit 2 is Child Lock.
  sc_rem_blank[17] = 0x00;
  assert(!washer_dc92_02395a_panel_blank(sc_rem_blank.data(), true));
  const auto wash_r0 = decode_hex("5AA5C000001E005C0100010001CF806D00800000000000FF00000000002300DBEA");
  const auto wash_blink_on = decode_hex("5AA5C018001E005C0000000001E6808600830000000000FF000000000023007433");
  const auto wash_blink_off = decode_hex("5AA5C018001E001C000000000166008600830000000000FF000000000023007249");
  assert(std::string(washer_dc92_02395a_stage(wash_idle.data(), "Unknown", "None")) == "Wash >> Rinse >> Spin");
  assert(std::string(washer_dc92_02395a_stage(wash_blink_off.data(), "Unknown", "Wash >> Rinse >> Spin")) ==
         "Wash >> Rinse >> Spin");
  assert(std::string(washer_dc92_02395a_stage(wash_r0.data(), "Unknown", "None")) == "Wash >> Spin");
  assert(std::string(washer_dc92_02395a_stage(wash_blink_on.data(), "Running", "Wash >> Rinse >> Spin")) == "Wash");
  assert(std::string(washer_dc92_02395a_stage(wash_blink_off.data(), "Running", "Wash")) == "Wash");
  assert(std::string(washer_dc92_02395a_stage(spin_lit.data(), "Running", "Rinse")) == "Spin");
  assert(std::string(washer_dc92_02395a_stage(spin_dark.data(), "Running", "Spin")) == "Spin");
  assert(std::string(washer_dc92_02395a_stage(spin_dark.data(), "Running", "None")) == "None");
  assert(std::string(washer_dc92_02395a_stage(completed.data(), "Completed", "Spin")) == "None");

  const auto dryer_normal = decode_hex("5AA5C01E000000400100010001E680DB00010000000000FF0000000000230091EF");
  const auto dryer_air_fluff = decode_hex("5AA5C0000010004000000000005B40BF00000000000000FF00000000002300B6E9");
  const auto dryer_wp_lit = decode_hex("5AA5C00000000010000000000000003F00000000000000FF000000000023000885");
  const auto dryer_wp_dark = decode_hex("5AA5C00000000000000000000000003F00000000000000FF0000000000230048D6");
  auto dryer_dc_error = dryer_wp_lit;
  dryer_dc_error[13] = 0x5e; // d
  dryer_dc_error[15] = 0x39; // C
  assert(washer_dc92_02401a_is_wrinkle_prevent_done(dryer_wp_lit.data()));
  assert(!washer_dc92_02395a_is_zero_done(dryer_wp_lit.data()));
  assert(washer_dc92_02395a_is_zero_done(dryer_wp_dark.data()));
  assert(!washer_dc92_02401a_is_wrinkle_prevent_done(dryer_wp_dark.data()));
  assert(!washer_dc92_02401a_is_wrinkle_prevent_done(dryer_dc_error.data()));
  assert(!washer_dc92_02395a_is_zero_done(dryer_dc_error.data()));
  auto two_programs_wp = dryer_wp_lit;
  two_programs_wp[12] = 0x80;
  two_programs_wp[14] = 0x80;
  assert(!washer_dc92_02401a_is_wrinkle_prevent_done(two_programs_wp.data()));
  auto dryer_blink_off = dryer_normal;
  dryer_blink_off[7] &= ~0x40;
  dryer_blink_off[13] &= ~0x80; // Drying blinked off while Cooling stays solid on Blink 1.
  assert(std::string(washer_dc92_02401a_stage(dryer_normal.data(), "Unknown", "None")) == "Drying >> Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_blink_off.data(), "Unknown", "Drying >> Cooling")) ==
         "Drying >> Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_blink_off.data(), "Unknown", "Wrinkle Prevent")) == "Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_air_fluff.data(), "Unknown", "None")) == "Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_normal.data(), "Running", "Drying >> Cooling")) == "Drying");
  assert(std::string(washer_dc92_02401a_stage(dryer_air_fluff.data(), "Running", "Drying")) == "Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_dc_error.data(), "Running", "Cooling")) == "Cooling");
  assert(std::string(washer_dc92_02401a_stage(dryer_dc_error.data(), "Running", "None")) == "None");
  assert(std::string(washer_dc92_02401a_stage(dryer_wp_lit.data(), "Completed", "Cooling", true)) == "Wrinkle Prevent");
  assert(std::string(washer_dc92_02401a_stage(dryer_wp_dark.data(), "Completed", "Wrinkle Prevent", true)) ==
         "Wrinkle Prevent");
  assert(std::string(washer_dc92_02401a_stage(dryer_wp_dark.data(), "Completed", "Cooling", false)) == "None");

  // Generic 7-segment display text (including service codes and 0/O, 5/S, 9/g homoglyphs); load-sensing outer segments are excluded.
  auto disp_text = [](uint8_t b11, uint8_t b13, uint8_t b15) -> std::string {
    char buf[4];
    return washer_dc92_02395a_display_text(b11, b13, b15, buf) ? std::string(buf) : std::string();
  };
  assert(disp_text(0x00, 0x5e, 0x39) == "dC");
  assert(disp_text(0x00, 0xde, 0xb9) == "dC"); // Captured with Wash/Rinse LEDs on bit 7.
  assert(disp_text(0x00, 0x5e, 0x71) == "dF");
  assert(disp_text(0x00, 0x5e, 0x3f) == "dO");
  assert(disp_text(0x80, 0xe6, 0xb9) == "4C"); // Stage LEDs on bit 7.
  assert(disp_text(0x00, 0x6d, 0x39) == "5C");
  assert(disp_text(0x00, 0x3e, 0x79) == "UE");
  assert(disp_text(0x6d, 0x1c, 0x5e) == "Sud");
  assert(disp_text(0x6d, 0x3e, 0x5e) == "Sud");
  assert(disp_text(0x00, 0x3f, 0x39) == "OC");
  assert(disp_text(0x00, 0x78, 0x6d) == "tS");
  assert(disp_text(0x00, 0x78, 0x3f) == "tO");
  assert(disp_text(0x6f, 0x39, 0x06) == "9C1");
  assert(disp_text(0x77, 0x39, 0x7d) == "AC6");
  assert(disp_text(0x76, 0x39, 0x66) == "HC4");
  assert(disp_text(0x39, 0x38, 0x6f) == "CLg");
  assert(disp_text(0x39, 0x7f, 0x3f) == "C80");
  assert(disp_text(0x00, 0x39, 0x6f) == "C9");
  assert(disp_text(0x76, 0x5c, 0x78) == "Hot"); // Unlisted 3-character display text.
  assert(disp_text(0x78, 0x6d, 0x78) == "t5t");
  assert(disp_text(0x40, 0x40, 0x40) == "---");
  assert(disp_text(0x00, 0x00, 0x00).empty());
  assert(disp_text(0x00, 0x00, 0x40).empty());
  assert(disp_text(0x30, 0x00, 0x00).empty());
  assert(disp_text(0x39, 0x89, 0x8f).empty()); // Captured load-sensing outer segments.
  assert(disp_text(0x31, 0x81, 0x8f).empty());
  assert(disp_text(0x08, 0x88, 0x8e).empty());

  std::cout << found << " frames validated\n";
}
