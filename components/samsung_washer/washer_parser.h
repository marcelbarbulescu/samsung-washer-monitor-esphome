#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>
#include <functional>

// Input-only framing. The callback is invoked only for complete CRC-valid frames.
class WasherParser {
 public:
  explicit WasherParser(size_t length) : length_(length) {}
  void set_length(size_t length) {
    length_ = length;
    data_.clear();
  }
  void feed(uint8_t b, const std::function<void(const std::vector<uint8_t> &)> &callback) {
    if (data_.empty()) {
      if (b == 0x5a) data_.push_back(b);
      return;
    }
    if (data_.size() == 1 && b != 0xa5) {
      data_.clear();
      if (b == 0x5a) data_.push_back(b);
      return;
    }
    data_.push_back(b);
    if (data_.size() != length_) return;
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < length_ - 2; ++i) {
      crc ^= uint16_t(data_[i]) << 8;
      for (int bit = 0; bit < 8; ++bit)
        crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    const bool valid = data_[length_ - 2] == (crc >> 8) && data_[length_ - 1] == (crc & 0xff);
    if (valid) callback(data_);
    // Search within a rejected frame: a dropped byte must not prevent resync.
    auto old = data_;
    data_.clear();
    if (valid) return;
    for (size_t i = 1; i < old.size(); ++i) {
      if (old[i] == 0x5a && (i + 1 == old.size() || old[i + 1] == 0xa5)) {
        data_.assign(old.begin() + i, old.end());
        break;
      }
    }
  }
 private:
  size_t length_;
  std::vector<uint8_t> data_;
};

inline int washer_digit(uint8_t value) {
  switch (value & 0x7f) {
    case 0x77: return 0; case 0x30: return 1; case 0x6b: return 2;
    case 0x79: return 3; case 0x3c: return 4; case 0x5d: return 5;
    case 0x5f: return 6; case 0x74: return 7; case 0x7f: return 8;
    case 0x7d: return 9; default: return -1;
  }
}

inline int washer_time_minutes(uint8_t hour_glyph, uint8_t tens_glyph, uint8_t ones_glyph) {
  int hour = (hour_glyph & 0x7f) == 0 ? 0 : washer_digit(hour_glyph);
  // A single-digit countdown has blank hour and minute-tens positions.
  int tens = hour == 0 && (tens_glyph & 0x7f) == 0 ? 0 : washer_digit(tens_glyph);
  int ones = washer_digit(ones_glyph);
  if (hour < 0 || tens < 0 || tens > 5 || ones < 0) return -1;
  return hour * 60 + tens * 10 + ones;
}

class WasherCycleStatus {
 public:
  void reset() { *this = WasherCycleStatus(); }
  const char *status(bool panel_on) const { return panel_on ? state_ : "Off"; }
  // Start needs three indicator blinks; Pause and completion are distinct events.
  void feed(uint8_t event, bool program_lit) {
    if (event != previous_event_) {
      if (event == 0x04) { pending_ = true; blinks_ = 0; state_ = "Unknown"; }
      if (event == 0x05) { pending_ = false; state_ = "Paused"; }
      if (event == 0x0e) { pending_ = false; state_ = "Completed"; }
    }
    previous_event_ = event;
    if (pending_ && !previous_lit_ && program_lit && ++blinks_ >= 3) {
      pending_ = false;
      state_ = "Running";
    }
    previous_lit_ = program_lit;
  }
 private:
  uint8_t previous_event_ = 0;
  uint8_t blinks_ = 0;
  bool previous_lit_ = false;
  bool pending_ = false;
  const char *state_ = "Unknown";
};

// DC92-02395A / DC92-02392H / DC92-02401A have no cycle event byte. Bit 6 of byte 7
// blinks while running and holds steady while idle or paused. Requiring 3 consecutive
// blink edges within kSteadyMs prevents single power-on / power-off LED transitions
// from pulsing Running -> Paused. On blank frames, byte 29 (masked with 0x2f to
// ignore the 0x10 dryer drum-light bit) is 0x03 for Off and 0x23 during either cycle
// completion or the 2-second power-off chime; completion is only reported when a
// running cycle reached <= 2 minutes remaining or showed End / 0 / Wrinkle Prevent.
class WasherDc9202395aCycleStatus {
 public:
  static constexpr uint32_t kSteadyMs = 2000;
  static constexpr uint8_t kStartEdges = 3;
  void reset() { *this = WasherDc9202395aCycleStatus(); }
  const char *status() const { return state_; }
  void feed(bool status_lit, bool panel_blank, uint8_t power, int minutes, bool end_glyph, bool end_done,
            uint32_t now, bool power_off_blank = false) {
    const uint8_t pwr = power & 0x2f;
    if (panel_blank && (pwr == 0x03 || pwr == 0x23)) {
      if (pwr == 0x03 || power_off_blank) {
        state_ = "Off";
        completed_ = false;
      } else if (completed_ || (running_ && last_running_minutes_ >= 0 && last_running_minutes_ <= 2)) {
        state_ = "Completed";
        completed_ = true;
      } else {
        state_ = "Off";
        completed_ = false;
      }
      seen_ = false;
      running_ = false;
      edges_ = 0;
      last_running_minutes_ = -1;
      return;
    }
    if (end_glyph || end_done) {
      state_ = "Completed";
      completed_ = true;
      running_ = false;
      seen_ = false;
      edges_ = 0;
      last_running_minutes_ = -1;
      return;
    }
    completed_ = false;
    if (!seen_) {
      seen_ = true;
      lit_ = status_lit;
      changed_ms_ = now;
      running_ = false;
      edges_ = 0;
      state_ = "Unknown";
      return;
    }
    if (status_lit != lit_) {
      if (!running_) {
        if (edges_ > 0 && now - changed_ms_ >= kSteadyMs) {
          edges_ = 0;
        }
        if (edges_ == 0) {
          first_edge_ms_ = now;
          prev_edge_ms_ = now;
          edges_ = 1;
        } else if (edges_ == 1) {
          prev_edge_ms_ = now;
          edges_ = 2;
        } else if (now - first_edge_ms_ < kSteadyMs) {
          edges_ = 3;
          running_ = true;
          state_ = "Running";
        } else {
          first_edge_ms_ = prev_edge_ms_;
          prev_edge_ms_ = now;
          edges_ = 2;
        }
      }
      lit_ = status_lit;
      changed_ms_ = now;
      if (running_) {
        last_running_minutes_ = minutes;
      }
      return;
    }
    if (running_) {
      last_running_minutes_ = minutes;
      if (now - changed_ms_ >= kSteadyMs) {
        running_ = false;
        edges_ = 0;
        last_running_minutes_ = -1;
        state_ = "Paused";
      }
    } else if (edges_ > 0 && now - changed_ms_ >= kSteadyMs) {
      edges_ = 0;
    }
  }
 private:
  bool seen_ = false;
  bool lit_ = false;
  bool running_ = false;
  bool completed_ = false;
  uint8_t edges_ = 0;
  int last_running_minutes_ = -1;
  uint32_t changed_ms_ = 0;
  uint32_t first_edge_ms_ = 0;
  uint32_t prev_edge_ms_ = 0;
  const char *state_ = "Unknown";
};

// Bytes 3 through 22 hold the panel lights and digits. Captured Off and Completed
// frames leave that range clear, except washer door lock (byte 17 bit 1, while a
// spinning drum brakes to a stop) and the post-cycle 40-wash Self Clean reminder
// (byte 17 bit 2, alone or with the Self Clean dial LED on byte 14 bit 6).
inline bool washer_dc92_02395a_panel_blank(const uint8_t *frame, bool ignore_door_lock = true) {
  const bool sc_icon = ignore_door_lock && (frame[17] & 0x04) != 0;
  for (int i = 3; i <= 22; ++i) {
    uint8_t value = frame[i];
    if (i == 14 && sc_icon) value &= ~0x40;
    if (i == 17 && ignore_door_lock) value &= ~0x06;
    if (value != 0) return false;
  }
  return true;
}

// A blank 0x23 frame with the power-off chime (byte 24 = 0x03) or a still-locked
// washer door (byte 17 bit 1 = 0x02 while coasting to a stop) is a manual power-off
// rather than an end-of-cycle completion frame.
inline bool washer_dc92_02395a_is_power_off_blank(const uint8_t *frame, bool has_door_lock = true) {
  return frame[24] == 0x03 || (has_door_lock && (frame[17] & 0x02) != 0);
}

// Power-on ring sweep lights 2 to 10 program LEDs across bytes 6..14 while every other bit in bytes 3..22 is still dark.
inline bool washer_dc92_02395a_is_dial_sweep(const uint8_t *frame) {
  int programs_lit = 0;
  for (int i = 3; i <= 22; ++i) {
    uint8_t value = frame[i];
    if (i == 6 || i == 8 || i == 10 || i == 12 || i == 14) {
      if (value & 0x80) ++programs_lit;
      if (value & 0x40) ++programs_lit;
      value &= 0x3f;
    }
    if (value != 0) return false;
  }
  return programs_lit >= 2;
}

inline const char *washer_option(uint8_t indicators) {
  switch (indicators & 0x0c) {
    case 0x04: return "Prewash";
    case 0x08: return "Intensive";
    case 0x0c: return "Rinse+";
    default: return "None";
  }
}

// DC92-02395A rinse (byte 3), spin (byte 5) and soil (byte 7). The low 5 bits
// fill from bit 4 downward: 0x00, 0x10, 0x18, 0x1C, 0x1E, 0x1F are levels 0 to 5.
// The bar ignores the higher bits: Pre Soak and delay lights in byte 3, steam in
// byte 5, and the sound-off LED and status light in byte 7.
inline int washer_dc92_02395a_bar_level(uint8_t value) {
  switch (value & 0x1f) {
    case 0x00: return 0;
    case 0x10: return 1;
    case 0x18: return 2;
    case 0x1c: return 3;
    case 0x1e: return 4;
    case 0x1f: return 5;
    default: return -1;
  }
}

inline const char *washer_dc92_02395a_bar_text(int level) {
  switch (level) {
    case 0: return "0";
    case 1: return "1";
    case 2: return "2";
    case 3: return "3";
    case 4: return "4";
    case 5: return "5";
    default: return "Unknown";
  }
}

inline const char *washer_dc92_02395a_spin_text(int level) {
  switch (level) {
    case 1: return "No Spin";
    case 5: return "High";
    default: return washer_dc92_02395a_bar_text(level);
  }
}

inline const char *washer_dc92_02395a_soil_text(int level) {
  switch (level) {
    case 1: return "Light";
    case 5: return "Heavy";
    default: return washer_dc92_02395a_bar_text(level);
  }
}

// DC92-02395A temperature LEDs, hottest first: frame bytes 4, 6, 8, 10 and 12.
// A lit LED is the low bit, 0x01. The bar fills from byte 12 (cold) toward byte 4 (hot).
// Bits 6 and 7 of bytes 6, 8, 10 and 12 are program lights.
// All five off is no indicator, not the Cold setting.
inline int washer_dc92_02395a_temperature(uint8_t t5, uint8_t t4, uint8_t t3, uint8_t t2, uint8_t t1) {
  t4 &= 0x3f;
  t3 &= 0x3f;
  t2 &= 0x3f;
  t1 &= 0x3f;
  const uint8_t lights[] = {t1, t2, t3, t4, t5};
  int level = 0;
  bool ended = false;
  for (uint8_t light : lights) {
    if (light == 0x01) {
      if (ended) return -1;
      ++level;
    } else if (light == 0x00) {
      ended = true;
    } else {
      return -1;
    }
  }
  return level;
}

// Program lights around the dial. Bit 7 runs Normal, Heavy Duty, Whites, Bedding, Sanitize.
// Bit 6 runs Rinse & Spin, Perm Press, Delicates, Quick Wash, Self Clean.
// No lit program is the blink while running, so the caller keeps the previous program.
// Two lit programs is not a selection.
inline const char *washer_dc92_02395a_program(uint8_t b6, uint8_t b8, uint8_t b10, uint8_t b12, uint8_t b14) {
  const struct {
    uint8_t value;
    uint8_t mask;
    const char *name;
  } programs[] = {
      {b14, 0x80, "Normal"},      {b12, 0x80, "Heavy Duty"}, {b10, 0x80, "Whites"},
      {b8, 0x80, "Bedding"},      {b6, 0x80, "Sanitize"},    {b12, 0x40, "Rinse & Spin"},
      {b10, 0x40, "Perm Press"},  {b8, 0x40, "Delicates"},   {b6, 0x40, "Quick Wash"},
      {b14, 0x40, "Self Clean"},
  };
  const char *found = nullptr;
  for (const auto &program : programs) {
    if ((program.value & program.mask) == 0) continue;
    if (found != nullptr) return nullptr;
    found = program.name;
  }
  return found;
}

// DC92-02392H (WF45T6000AW) replaces Sanitize on byte 6 bit 7 with Activewear.
inline const char *washer_dc92_02392h_program(uint8_t b6, uint8_t b8, uint8_t b10, uint8_t b12, uint8_t b14) {
  const char *program = washer_dc92_02395a_program(b6, b8, b10, b12, b14);
  if (program != nullptr && std::string_view(program) == "Sanitize") return "Activewear";
  return program;
}

// DC92-02401A (DVE45T6000W dryer) shares the same 10 dial LED positions around WM_PBA_A_PJT_DSP.
inline const char *washer_dc92_02401a_program(uint8_t b6, uint8_t b8, uint8_t b10, uint8_t b12, uint8_t b14) {
  const struct {
    uint8_t value;
    uint8_t mask;
    const char *name;
  } programs[] = {
      {b14, 0x80, "Normal"},      {b12, 0x80, "Heavy Duty"}, {b10, 0x80, "Bedding"},
      {b8, 0x80, "Activewear"},   {b6, 0x80, "Sanitize"},    {b6, 0x40, "Delicates"},
      {b8, 0x40, "Perm Press"},   {b10, 0x40, "Quick Dry"},  {b12, 0x40, "Time Dry"},
      {b14, 0x40, "Air Fluff"},
  };
  const char *found = nullptr;
  for (const auto &program : programs) {
    if ((program.value & program.mask) == 0) continue;
    if (found != nullptr) return nullptr;
    found = program.name;
  }
  return found;
}

inline const char *washer_dc92_02395a_temperature_text(int level) {
  switch (level) {
    case 0: return "No indicator";
    case 1: return "Cold";
    case 2: return "2";
    case 3: return "3";
    case 4: return "4";
    case 5: return "Hot";
    default: return "Unknown";
  }
}

inline const char *washer_dc92_02401a_dryness_text(int level) {
  switch (level) {
    case 0: return "No indicator";
    case 1: return "Less";
    case 2: return "2";
    case 3: return "3";
    case 4: return "4";
    case 5: return "More";
    default: return "Unknown";
  }
}

inline const char *washer_dc92_02401a_temperature_text(int level) {
  switch (level) {
    case 0: return "No indicator";
    case 1: return "Low";
    case 2: return "2";
    case 3: return "3";
    case 4: return "4";
    case 5: return "High";
    default: return "Unknown";
  }
}

inline const char *washer_dc92_02401a_time_text(int level) {
  switch (level) {
    case 0: return "No indicator";
    case 1: return "20 min";
    case 2: return "30 min";
    case 3: return "40 min";
    case 4: return "50 min";
    case 5: return "60 min";
    default: return "Unknown";
  }
}

// DC92-02395A seven-segment digit. Bits 0 through 6 are segments a through g.
// Bit 7 is not a segment. The 7 glyph includes segment f.
inline int washer_dc92_02395a_digit(uint8_t value) {
  switch (value & 0x7f) {
    case 0x3f: return 0;
    case 0x06: return 1;
    case 0x5b: return 2;
    case 0x4f: return 3;
    case 0x66: return 4;
    case 0x6d: return 5;
    case 0x7d: return 6;
    case 0x27: return 7;
    case 0x7f: return 8;
    case 0x6f: return 9;
    default: return -1;
  }
}

// Delay End uses the clock digits: byte 11 is the hour tens, byte 13 the hour ones,
// and byte 15 is the letter h (segments c, e, f and g). A blank tens digit is zero.
inline int washer_dc92_02395a_delay_hours(uint8_t tens_glyph, uint8_t ones_glyph, uint8_t suffix_glyph) {
  if ((suffix_glyph & 0x7f) != 0x74) return -1;
  int tens = (tens_glyph & 0x7f) == 0 ? 0 : washer_dc92_02395a_digit(tens_glyph);
  int ones = washer_dc92_02395a_digit(ones_glyph);
  if (tens < 0 || ones < 0) return -1;
  int hours = tens * 10 + ones;
  return hours >= 1 && hours <= 24 ? hours : -1;
}

// Byte 11 is the hour, byte 13 the minute tens, and byte 15 the minute ones.
// A blank hour or minute-tens digit is zero. A blank ones digit is not a time.
inline int washer_dc92_02395a_time_minutes(uint8_t hour_glyph, uint8_t tens_glyph, uint8_t ones_glyph) {
  int hour = (hour_glyph & 0x7f) == 0 ? 0 : washer_dc92_02395a_digit(hour_glyph);
  int tens = (tens_glyph & 0x7f) == 0 ? 0 : washer_dc92_02395a_digit(tens_glyph);
  int ones = washer_dc92_02395a_digit(ones_glyph);
  if (hour < 0 || tens < 0 || tens > 5 || ones < 0) return -1;
  return hour * 60 + tens * 10 + ones;
}

inline int washer_delay_hours(uint8_t tens_glyph, uint8_t ones_glyph, uint8_t suffix_glyph) {
  if ((suffix_glyph & 0x7f) != 0x1e) return -1;
  int tens = (tens_glyph & 0x7f) == 0 ? 0 : washer_digit(tens_glyph);
  int ones = washer_digit(ones_glyph);
  if (tens < 0 || ones < 0) return -1;
  int hours = tens * 10 + ones;
  return hours >= 1 && hours <= 24 ? hours : -1;
}

// Seven-segment "End" at cycle completion: E (0x79), n/N (0x54 or 0x37), d/D (0x5e or 0x3f).
inline bool washer_dc92_02395a_is_end_display(uint8_t b11, uint8_t b13, uint8_t b15) {
  const uint8_t d1 = b11 & 0x7f;
  const uint8_t d2 = b13 & 0x7f;
  const uint8_t d3 = b15 & 0x7f;
  return d1 == 0x79 && (d2 == 0x54 || d2 == 0x37) && (d3 == 0x5e || d3 == 0x3f);
}

// Seven-segment character for one clock digit (bits 0..6 = segments a..g).
inline char washer_dc92_02395a_glyph(uint8_t value) {
  const int digit = washer_dc92_02395a_digit(value);
  if (digit >= 0) return char('0' + digit);
  switch (value & 0x7f) {
    case 0x07: return '7';
    case 0x77: return 'A';
    case 0x7c: return 'b';
    case 0x39: return 'C';
    case 0x58: return 'c';
    case 0x5e: return 'd';
    case 0x79: return 'E';
    case 0x71: return 'F';
    case 0x3d: return 'G';
    case 0x76: return 'H';
    case 0x74: return 'h';
    case 0x1e: return 'J';
    case 0x38: return 'L';
    case 0x54: return 'n';
    case 0x37: return 'N';
    case 0x5c: return 'o';
    case 0x73: return 'P';
    case 0x50: return 'r';
    case 0x78: return 't';
    case 0x3e: return 'U';
    case 0x1c: return 'u';
    case 0x6e: return 'y';
    case 0x40: return '-';
    default: return '\0';
  }
}

// Decodes any 2- or 3-character 7-segment text on the clock digits (bytes 11, 13, 15) into `out`.
// Requiring the middle digit plus at least one neighbour to be valid character glyphs excludes
// single-segment fragments and the outer-perimeter load-sensing animation (where digit 2 only
// lights top/bottom bars 0x01/0x08).
inline bool washer_dc92_02395a_display_text(uint8_t b11, uint8_t b13, uint8_t b15, char (&out)[4]) {
  out[0] = '\0';
  const uint8_t d1 = b11 & 0x7f, d2 = b13 & 0x7f, d3 = b15 & 0x7f;
  const char c1 = washer_dc92_02395a_glyph(d1);
  const char c2 = washer_dc92_02395a_glyph(d2);
  const char c3 = washer_dc92_02395a_glyph(d3);
  if (c2 == '\0' || (d1 == 0 && d3 == 0) || (d1 != 0 && c1 == '\0') || (d3 != 0 && c3 == '\0')) return false;
  size_t n = 0;
  if (c1 != '\0') out[n++] = c1;
  out[n++] = c2;
  if (c3 != '\0') out[n++] = c3;
  out[n] = '\0';
  // 7-segment displays share the exact same LEDs for 0/O (0x3f), 5/S (0x6d) and 9/g (0x6f);
  // spell Samsung's documented service codes with their manual letter rather than the digit.
  static constexpr struct {
    const char *raw, *manual;
  } kHomoglyphs[] = {
      {"5ud", "Sud"}, {"5Ud", "Sud"}, {"CL9", "CLg"}, {"0C", "OC"},
      {"0E", "OE"},   {"t5", "tS"},   {"t0", "tO"},   {"d0", "dO"},
  };
  for (const auto &h : kHomoglyphs) {
    if (std::string_view(out) == h.raw) {
      std::strcpy(out, h.manual);
      break;
    }
  }
  return true;
}

// Shared post-cycle single-"0" frame layout across WM_PBA_A_PJT_DSP boards:
// byte 15 shows "0" (0x3f) while status, program, stage icons and level bars are all off.
inline bool washer_dc92_02395a_is_zero_display_idle(const uint8_t *p) {
  return (p[11] & 0x7f) == 0 && p[13] == 0 && p[15] == 0x3f && (p[7] & 0x40) == 0 && (p[17] & 0x80) == 0 &&
         washer_dc92_02395a_temperature(p[4], p[6], p[8], p[10], p[12]) == 0 &&
         ((p[6] | p[8] | p[10] | p[12] | p[14]) & 0xc0) == 0 && (p[3] & 0x1f) == 0 && (p[5] & 0x1f) == 0;
}

// DC92-02395A completion frame before blanking: single "0" on byte 15 with status, program, stage and bars off.
inline bool washer_dc92_02395a_is_zero_done(const uint8_t *p) {
  return washer_dc92_02395a_is_zero_display_idle(p) && (p[7] & 0x1f) == 0;
}

// DC92-02401A Dryer post-cycle Wrinkle Prevent blinks byte 7 bit 4 (0x10 for 400 ms, 0x00 for 600 ms)
// while showing single "0" (0x3f) on byte 15 with status, program, stage icons and bars all dark.
inline bool washer_dc92_02401a_is_wrinkle_prevent_done(const uint8_t *p) {
  return washer_dc92_02395a_is_zero_display_idle(p) && (p[7] & 0x1f) == 0x10;
}

inline bool washer_stage_has_value(const char *stage) {
  if (stage == nullptr) return false;
  std::string_view sv(stage);
  return !sv.empty() && sv != "None" && sv != "Wrinkle Prevent";
}

// Washer stage LEDs (WM_PBA_A_PJT_DSP): byte 13 bit 7 = Wash >>, byte 15 bit 7 = Rinse >>, byte 17 bit 7 = Spin.
inline const char *washer_dc92_02395a_stage(const uint8_t *p, const char *cycle_status, const char *prev_stage) {
  const bool active = cycle_status != nullptr &&
                      (std::string_view(cycle_status) == "Running" || std::string_view(cycle_status) == "Paused");
  if (cycle_status != nullptr &&
      (std::string_view(cycle_status) == "Off" || std::string_view(cycle_status) == "Completed")) {
    return "None";
  }
  const bool wash = (p[13] & 0x80) != 0;
  const bool rinse = (p[15] & 0x80) != 0;
  const bool spin = (p[17] & 0x80) != 0;
  if (!active) {
    // Hold prior preview across the first dark blink edge after pressing Start (before 3 edges confirm Running).
    if ((p[7] & 0x40) == 0 && washer_stage_has_value(prev_stage)) return prev_stage;
    if (wash && rinse && spin) return "Wash >> Rinse >> Spin";
    if (wash && rinse) return "Wash >> Rinse";
    if (wash && spin) return "Wash >> Spin";
    if (rinse && spin) return "Rinse >> Spin";
    if (wash) return "Wash";
    if (rinse) return "Rinse";
    if (spin) return "Spin";
    return "None";
  }
  if ((p[7] & 0x40) != 0) {
    if (wash) return "Wash";
    if (rinse) return "Rinse";
    if (spin) return "Spin";
    return "None";
  }
  // Dark half of blink while Running: hold active single stage (normalizing any prior preview string).
  if (prev_stage != nullptr) {
    std::string_view sv(prev_stage);
    if (sv.rfind("Wash", 0) == 0) return "Wash";
    if (sv.rfind("Rinse", 0) == 0) return "Rinse";
    if (sv.rfind("Spin", 0) == 0) return "Spin";
  }
  if (rinse) return "Wash";
  if (spin) return "Rinse";
  return "None";
}

// Dryer stage LEDs (DC92-02401A): byte 13 bit 7 = Drying >>, byte 15 bit 7 = Cooling.
inline const char *washer_dc92_02401a_stage(const uint8_t *p, const char *cycle_status, const char *prev_stage,
                                            bool wrinkle_prevent_done = false) {
  const bool completed = cycle_status != nullptr && std::string_view(cycle_status) == "Completed";
  if (completed && (wrinkle_prevent_done || washer_dc92_02401a_is_wrinkle_prevent_done(p))) {
    return "Wrinkle Prevent";
  }
  if (cycle_status != nullptr && (std::string_view(cycle_status) == "Off" || completed)) {
    return "None";
  }
  const bool active = cycle_status != nullptr &&
                      (std::string_view(cycle_status) == "Running" || std::string_view(cycle_status) == "Paused");
  const bool drying = (p[13] & 0x80) != 0;
  const bool cooling = (p[15] & 0x80) != 0;
  if (!active) {
    if ((p[7] & 0x40) == 0 && washer_stage_has_value(prev_stage)) return prev_stage;
    if (drying && cooling) return "Drying >> Cooling";
    if (drying) return "Drying";
    if (cooling) return "Cooling";
    return "None";
  }
  if ((p[7] & 0x40) != 0) {
    if (drying) return "Drying";
    if (cooling) return "Cooling";
    return "None";
  }
  // Dark half of blink while Running: hold active single stage (normalizing any prior preview string).
  if (prev_stage != nullptr) {
    std::string_view sv(prev_stage);
    if (sv.rfind("Drying", 0) == 0) return "Drying";
    if (sv.rfind("Cooling", 0) == 0) return "Cooling";
  }
  return cooling ? "Drying" : "None";
}
