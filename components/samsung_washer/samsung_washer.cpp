#include "samsung_washer.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>

#include "esphome/core/alloc_helpers.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::samsung_washer {

static const char *const TAG = "samsung_washer";
static const char *const RAW_TAG = "washer.raw";
// frame_log skips frames seen among the last 8 logged ones, so 1 Hz blink halves are logged once.
static constexpr size_t kFrameLogMemory = 8;

static void publish_text(text_sensor::TextSensor *sensor, const char *value) {
  if (sensor != nullptr && (!sensor->has_state() || sensor->get_raw_state() != value))
    sensor->publish_state(value);
}

static void publish_binary(binary_sensor::BinarySensor *sensor, bool value) {
  if (sensor != nullptr)
    sensor->publish_state(value);
}

void SamsungWasherRawCaptureSwitch::setup() {
  optional<bool> initial_state = this->get_initial_state_with_restore_mode();
  if (initial_state.has_value()) {
    this->control(initial_state.value());
  }
}

void SamsungWasherRawCaptureSwitch::dump_config() {
  LOG_SWITCH("", "UART Raw Capture Switch", this);
}

void SamsungWasherRawCaptureSwitch::write_state(bool state) {
  this->publish_state(state);
}

void SamsungWasherComponent::flush_raw_capture_(const char *label, std::vector<uint8_t> &buf, uint32_t last_byte_ms,
                                                bool force) {
  if (buf.empty())
    return;
  if (!force && buf.size() < 64 && (millis() - last_byte_ms) < 50)
    return;
  ESP_LOGI(RAW_TAG, "%s %" PRIu32 " %s", label, millis(), format_hex_pretty(buf.data(), buf.size()).c_str());
  buf.clear();
}

void SamsungWasherComponent::setup() {
  if (this->model_ != WasherModel::DC92_01950B)
    this->publish_off_state_();
}

void SamsungWasherComponent::loop() {
  const bool raw_capture = this->raw_capture_switch_ != nullptr && this->raw_capture_switch_->state;
  if (!raw_capture) {
    this->primary_raw_buf_.clear();
    this->secondary_raw_buf_.clear();
  }

  uint8_t byte = 0;
  int budget = 64;
  while (budget-- > 0 && this->available() && this->read_byte(&byte)) {
    if (raw_capture) {
      this->primary_raw_buf_.push_back(byte);
      this->primary_raw_last_ms_ = millis();
      if (this->primary_raw_buf_.size() >= 64) {
        this->flush_raw_capture_("CN803 pin 1", this->primary_raw_buf_, this->primary_raw_last_ms_, true);
      }
    }
    this->primary_parser_.feed(byte, [this](const std::vector<uint8_t> &p) { this->handle_primary_frame_(p); });
  }

  if (this->secondary_uart_ != nullptr) {
    int sec_budget = 64;
    while (sec_budget-- > 0 && this->secondary_uart_->available() && this->secondary_uart_->read_byte(&byte)) {
      if (raw_capture) {
        this->secondary_raw_buf_.push_back(byte);
        this->secondary_raw_last_ms_ = millis();
        if (this->secondary_raw_buf_.size() >= 64) {
          this->flush_raw_capture_("CN803 pin 2", this->secondary_raw_buf_, this->secondary_raw_last_ms_, true);
        }
      }
      this->secondary_parser_.feed(byte, [](const std::vector<uint8_t> &) {});
    }
  }

  if (raw_capture) {
    this->flush_raw_capture_("CN803 pin 1", this->primary_raw_buf_, this->primary_raw_last_ms_, false);
    this->flush_raw_capture_("CN803 pin 2", this->secondary_raw_buf_, this->secondary_raw_last_ms_, false);
  }
}

// Temporary diagnostics: publish every new pin 1 frame as hex so Home Assistant history holds full cycles.
void SamsungWasherComponent::log_frame_(const std::vector<uint8_t> &p) {
  if (this->frame_log_text_sensor_ == nullptr ||
      std::find(this->logged_frames_.begin(), this->logged_frames_.end(), p) != this->logged_frames_.end())
    return;
  if (this->logged_frames_.size() >= kFrameLogMemory)
    this->logged_frames_.erase(this->logged_frames_.begin());
  this->logged_frames_.push_back(p);
  this->frame_log_text_sensor_->publish_state(format_hex(p));
}

void SamsungWasherComponent::reset_tracking_() {
  this->logged_frames_.clear();
  this->self_clean_active_ = false;
  this->blank_pending_ = false;
  this->panel_on_known_ = false;
  this->wrinkle_prevent_active_ = false;
  this->filter_check_active_ = false;
  this->delay_light_ = false;
  this->sensing_active_ = false;
  this->last_stage_ = "Off";
  this->cycle_tracker_.reset();
  this->dc92_02395a_cycle_tracker_.reset();
  this->held_text_[0] = '\0';
  if (this->panel_on_binary_sensor_ != nullptr && this->panel_on_binary_sensor_->has_state())
    this->panel_on_binary_sensor_->invalidate_state();
}

void SamsungWasherComponent::update() {
  const bool online = this->has_primary_frame_ && (millis() - this->last_primary_ms_) < 5000;
  publish_binary(this->link_active_binary_sensor_, online);
  if (!online) {
    this->has_primary_frame_ = false;
    this->reset_tracking_();
    if (this->model_ == WasherModel::DC92_01950B) {
      publish_text(this->cycle_status_text_sensor_, "Unknown");
      publish_text(this->cycle_stage_text_sensor_, "None");
    } else {
      this->publish_off_state_();
    }
  }
}

// Off clears every per-cycle reading. Child Lock and the chime are settings, so they keep their last value.
void SamsungWasherComponent::publish_off_state_(const uint8_t *p) {
  this->self_clean_active_ = false;
  this->wrinkle_prevent_active_ = false;
  this->filter_check_active_ = false;
  this->delay_light_ = false;
  this->sensing_active_ = false;
  this->last_stage_ = "Off";
  this->held_text_[0] = '\0';
  for (auto *sensor : {this->cycle_status_text_sensor_, this->cycle_stage_text_sensor_,
                       this->program_indicator_text_sensor_, this->temperature_selection_text_sensor_,
                       this->spin_selection_text_sensor_, this->rinse_selection_text_sensor_,
                       this->soil_selection_text_sensor_, this->dryness_selection_text_sensor_,
                       this->time_selection_text_sensor_, this->displayed_time_text_sensor_})
    publish_text(sensor, "Off");
  for (auto *sensor : {this->add_garment_indicator_binary_sensor_, this->self_clean_indicator_binary_sensor_,
                       this->sensor_dry_indicator_binary_sensor_, this->steam_indicator_binary_sensor_,
                       this->pre_soak_indicator_binary_sensor_, this->delay_indicator_binary_sensor_,
                       this->filter_check_indicator_binary_sensor_, this->wrinkle_prevent_indicator_binary_sensor_,
                       this->eco_dry_indicator_binary_sensor_, this->damp_alert_indicator_binary_sensor_})
    publish_binary(sensor, false);
  publish_binary(this->lock_indicator_binary_sensor_, p != nullptr && (p[17] & 0x02) != 0);
  publish_binary(this->drum_light_binary_sensor_, p != nullptr && (p[29] & 0x10) != 0);
  if (this->child_lock_indicator_binary_sensor_ != nullptr && !this->child_lock_indicator_binary_sensor_->has_state())
    this->child_lock_indicator_binary_sensor_->publish_state(false);
  if (this->alarm_binary_sensor_ != nullptr && !this->alarm_binary_sensor_->has_state())
    this->alarm_binary_sensor_->publish_state(true);
}

void SamsungWasherComponent::handle_primary_frame_(const std::vector<uint8_t> &p) {
  const uint32_t now = millis();
  // A >5s gap can fall between polling ticks; do not inherit the old cycle.
  if (this->has_primary_frame_ && now - this->last_primary_ms_ >= 5000)
    this->reset_tracking_();
  this->last_primary_ms_ = now;
  this->has_primary_frame_ = true;
  if (this->model_ != WasherModel::DC92_01950B) {
    this->handle_dc92_02395a_frame_(p);
    return;
  }
  this->cycle_tracker_.feed(p[23], p[18] != 0 || p[20] != 0);

  bool panel_lit = false;
  for (size_t i = 2; i < 22; i++) {
    panel_lit |= p[i] != 0;
  }

  if (panel_lit) {
    this->blank_pending_ = false;
    this->panel_on_known_ = true;
    this->panel_on_state_ = true;
  } else {
    if (!this->blank_pending_) {
      this->blank_since_ms_ = millis();
      this->blank_pending_ = true;
    }
    if (millis() - this->blank_since_ms_ >= 2000) {
      if (!this->panel_on_known_ || this->panel_on_state_)
        this->cycle_tracker_.reset();
      this->panel_on_known_ = true;
      this->panel_on_state_ = false;
    }
  }
  if (this->panel_on_known_)
    publish_binary(this->panel_on_binary_sensor_, this->panel_on_state_);

  const char *status = this->panel_on_known_ ? this->cycle_tracker_.status(this->panel_on_state_) : "Unknown";
  publish_text(this->cycle_status_text_sensor_, status);

  // Program indicators blink in some states. Blank is not a new program.
  const char *program = nullptr;
  if (p[20] == 0) {
    switch (p[18]) {
      case 0x20: program = "Eco 40-60"; break;
      case 0x08: program = "Cotton"; break;
      case 0x10: program = "Synthetics"; break;
      case 0x04: program = "Hygiene Steam"; break;
      case 0x02: program = "Rinse+Spin"; break;
      case 0x01: program = "Drain/Spin"; break;
      case 0x40: program = "Drum Clean"; break;
    }
  } else if (p[18] == 0) {
    switch (p[20]) {
      case 0x40: program = "Bedding"; break;
      case 0x01: program = "Colours"; break;
      case 0x02: program = "Intense Cold"; break;
      case 0x04: program = "Wool"; break;
      case 0x10: program = "Delicates"; break;
      case 0x08: program = "Mixed Load"; break;
      case 0x20: program = "15' Quick Wash"; break;
    }
  }
  if (program != nullptr)
    publish_text(this->program_indicator_text_sensor_, program);

  const char *temp = nullptr;
  switch (p[16]) {
    case 0: temp = "No indicator"; break;
    case 0x10: temp = "20 °C"; break;
    case 0x08: temp = "30 °C"; break;
    case 0x04: temp = "40 °C"; break;
    case 0x02: temp = "60 °C"; break;
    case 0x01: temp = "90 °C"; break;
    case 0x06: temp = "40 and 60 indicators"; break;
    default: temp = "Unknown"; break;
  }
  publish_text(this->temperature_selection_text_sensor_, temp);

  const char *spin = nullptr;
  switch (p[12]) {
    case 0: spin = "No indicator (Rinse Hold)"; break;
    case 0x10: spin = "No Spin"; break;
    case 0x08: spin = "400 rpm"; break;
    case 0x04: spin = "800 rpm"; break;
    case 0x02: spin = "1200 rpm"; break;
    case 0x01: spin = "1400 rpm"; break;
    default: spin = "Unknown"; break;
  }
  publish_text(this->spin_selection_text_sensor_, spin);

  const char *rinse = nullptr;
  switch (p[14]) {
    case 0: rinse = "No indicator"; break;
    case 0x10: rinse = "1"; break;
    case 0x08: rinse = "2"; break;
    case 0x04: rinse = "3"; break;
    case 0x02: rinse = "4"; break;
    case 0x01: rinse = "5"; break;
    default: rinse = "Unknown"; break;
  }
  publish_text(this->rinse_selection_text_sensor_, rinse);

  publish_binary(this->bubble_indicator_binary_sensor_, p[10] & 0x02);
  publish_binary(this->iron_indicator_binary_sensor_, p[10] & 0x01);

  const char *option = washer_option(p[10]);
  publish_text(this->option_selection_text_sensor_, option);

  publish_binary(this->lock_indicator_binary_sensor_, p[5] & 0x01);

  const int minutes = washer_time_minutes(p[4], p[6], p[8]);
  const int delay_hours = washer_delay_hours(p[4], p[6], p[8]);
  char display[32];
  if (delay_hours >= 0) {
    snprintf(display, sizeof(display), "%dh", delay_hours);
  } else if (minutes >= 0) {
    snprintf(display, sizeof(display), "%d:%02d", minutes / 60, minutes % 60);
  } else {
    snprintf(display, sizeof(display), "Unknown / non-time display");
  }
  publish_text(this->displayed_time_text_sensor_, display);
}

void SamsungWasherComponent::handle_dc92_02395a_frame_(const std::vector<uint8_t> &p) {
  this->log_frame_(p);
  if (washer_dc92_02395a_is_dial_sweep(p.data()))
    return;
  const uint32_t now = millis();
  const int delay_hours = washer_dc92_02395a_delay_hours(p[11], p[13], p[15]);
  const int minutes = washer_dc92_02395a_time_minutes(p[11], p[13], p[15]);
  const bool end_glyph = washer_dc92_02395a_is_end_display(p[11], p[13], p[15]);
  const bool zero_done = washer_dc92_02395a_is_zero_done(p.data());
  const bool wp_lit =
      this->model_ == WasherModel::DC92_02401A && washer_dc92_02401a_is_wrinkle_prevent_done(p.data());
  if (wp_lit) {
    this->wrinkle_prevent_active_ = true;
    this->wrinkle_prevent_ms_ = now;
  } else if (this->wrinkle_prevent_active_ &&
             (!zero_done || now - this->wrinkle_prevent_ms_ >= WasherDc9202395aCycleStatus::kSteadyMs)) {
    this->wrinkle_prevent_active_ = false;
  }

  const bool has_door_lock = this->model_ != WasherModel::DC92_02401A;
  const bool panel_blank = washer_dc92_02395a_panel_blank(p.data(), has_door_lock);
  this->dc92_02395a_cycle_tracker_.feed(p[7] & 0x40, panel_blank, p[29], minutes, end_glyph, zero_done || wp_lit, now,
                                        washer_dc92_02395a_is_power_off_blank(p.data(), has_door_lock));
  const char *status = this->dc92_02395a_cycle_tracker_.status();
  if (std::string_view(status) == "Off") {
    this->publish_off_state_(p.data());
    return;
  }
  // Off and Completed frames turn off every setting LED, so they do not show the Child Lock or sound-off setting.
  const bool completed = std::string_view(status) == "Completed";
  const bool settings_shown = !panel_blank && !completed;
  publish_text(this->cycle_status_text_sensor_, status);

  const char *stage =
      this->model_ == WasherModel::DC92_02401A
          ? washer_dc92_02401a_stage(p.data(), status, this->last_stage_, this->wrinkle_prevent_active_)
          : washer_dc92_02395a_stage(p.data(), status, this->last_stage_);
  this->last_stage_ = stage;
  publish_text(this->cycle_stage_text_sensor_, stage);

  // A dark program light is the blink while running, so it leaves the current program in place.
  const char *program = nullptr;
  if (this->model_ == WasherModel::DC92_02401A) {
    program = washer_dc92_02401a_program(p[6], p[8], p[10], p[12], p[14]);
  } else if (this->model_ == WasherModel::DC92_02392H) {
    program = washer_dc92_02392h_program(p[6], p[8], p[10], p[12], p[14]);
  } else {
    program = washer_dc92_02395a_program(p[6], p[8], p[10], p[12], p[14]);
  }
  if (!panel_blank && program != nullptr)
    publish_text(this->program_indicator_text_sensor_, program);

  // Non-time text (such as dC) flashes at 1 Hz with all three digits dark while the panel stays lit, and one
  // ~200 ms step of the load-sensing animation blanks them too; keep showing the text or Sensing through the dark frames.
  static constexpr uint32_t kHoldMs = 1000;
  const bool digits_lit = ((p[11] | p[13] | p[15]) & 0x7f) != 0;
  if (!settings_shown) {
    this->held_text_[0] = '\0';
  } else if (digits_lit) {
    if (delay_hours >= 0 || minutes >= 0) {
      this->held_text_[0] = '\0';
    } else {
      washer_dc92_02395a_display_text(p[11], p[13], p[15], this->held_text_);
    }
    this->digits_lit_ms_ = now;
  } else if (now - this->digits_lit_ms_ >= kHoldMs) {
    this->held_text_[0] = '\0';
  }

  const int col1 = washer_dc92_02395a_temperature(p[4], p[6], p[8], p[10], p[12]);
  const int col2 = washer_dc92_02395a_bar_level(p[3]);
  const int col3 = washer_dc92_02395a_bar_level(p[5]);
  const int col4 = washer_dc92_02395a_bar_level(p[7]);
  if (this->model_ == WasherModel::DC92_02401A) {
    publish_text(this->dryness_selection_text_sensor_, washer_dc92_02401a_dryness_text(col1));
    publish_text(this->temperature_selection_text_sensor_, washer_dc92_02401a_temperature_text(col2));
    publish_text(this->time_selection_text_sensor_, washer_dc92_02401a_time_text(col3));
    publish_binary(this->wrinkle_prevent_indicator_binary_sensor_,
                   (p[7] & 0x1f) != 0 || this->wrinkle_prevent_active_);
    publish_binary(this->eco_dry_indicator_binary_sensor_, p[3] & 0x20);
    publish_binary(this->damp_alert_indicator_binary_sensor_, p[5] & 0x40);
    // Byte 17 dryer icons (left to right): bit 0 = sensor dry, bit 1 = filter check, bit 2 = child lock, bit 3 = sound off.
    // Filter Check blinks at 1 Hz (~400 ms lit / ~600 ms dark); hold it across the dark half.
    static constexpr uint32_t kFilterCheckHoldMs = 1500;
    if (panel_blank) {
      this->filter_check_active_ = false;
    } else if ((p[17] & 0x02) != 0) {
      this->filter_check_active_ = true;
      this->filter_check_ms_ = now;
    } else if (now - this->filter_check_ms_ >= kFilterCheckHoldMs) {
      this->filter_check_active_ = false;
    }
    publish_binary(this->sensor_dry_indicator_binary_sensor_, p[17] & 0x01);
    publish_binary(this->filter_check_indicator_binary_sensor_, this->filter_check_active_);
    // Byte 29 bit 4 (0x10) reflects the interior drum lamp (waking UART even from Off when the door opens).
    publish_binary(this->drum_light_binary_sensor_, p[29] & 0x10);
    if (settings_shown) {
      publish_binary(this->child_lock_indicator_binary_sensor_, p[17] & 0x04);
      publish_binary(this->alarm_binary_sensor_, (p[17] & 0x08) == 0);
    }
  } else {
    publish_text(this->temperature_selection_text_sensor_, washer_dc92_02395a_temperature_text(col1));
    publish_text(this->rinse_selection_text_sensor_, washer_dc92_02395a_bar_text(col2));
    publish_text(this->spin_selection_text_sensor_, washer_dc92_02395a_spin_text(col3));
    publish_text(this->soil_selection_text_sensor_, washer_dc92_02395a_soil_text(col4));
    // Byte 17 washer icons (left to right): bit 0 = add garment, bit 1 = door lock, bit 2 = self clean reminder, bit 3 = child lock.
    // dC flashes the door-lock icon at 1 Hz while the door is open; keep Door Lock off during dC.
    // The Self Clean reminder icon blinks at 1 Hz; hold it across the dark half.
    static constexpr uint32_t kSelfCleanHoldMs = 2500;
    if (std::string_view(status) == "Off") {
      this->self_clean_active_ = false;
    } else if ((p[17] & 0x04) != 0) {
      this->self_clean_active_ = true;
      this->self_clean_ms_ = now;
    } else if (this->self_clean_active_ && now - this->self_clean_ms_ >= kSelfCleanHoldMs) {
      this->self_clean_active_ = false;
    }
    publish_binary(this->add_garment_indicator_binary_sensor_, p[17] & 0x01);
    publish_binary(this->lock_indicator_binary_sensor_,
                   (p[17] & 0x02) != 0 && std::string_view(this->held_text_) != "dC");
    publish_binary(this->self_clean_indicator_binary_sensor_, this->self_clean_active_);
    if (settings_shown)
      publish_binary(this->child_lock_indicator_binary_sensor_, p[17] & 0x08);
    publish_binary(this->pre_soak_indicator_binary_sensor_, p[3] & 0x20);
    // The Delay End light blinks in step with the status light while a delayed cycle senses the load and waits;
    // keep it on through their shared dark half, or whenever Delay End hours are on the digits.
    this->delay_light_ =
        (p[3] & 0x40) != 0 || delay_hours >= 0 || (this->delay_light_ && (p[7] & 0x40) == 0 && settings_shown);
    publish_binary(this->delay_indicator_binary_sensor_, this->delay_light_);
    if (this->model_ == WasherModel::DC92_02392H) {
      // DC92-02392H (WF45T6000AW) uses byte 5 bit 6 for the Alarm Off LED (no Steam button).
      if (settings_shown)
        publish_binary(this->alarm_binary_sensor_, (p[5] & 0x40) == 0);
    } else {
      publish_binary(this->steam_indicator_binary_sensor_, p[5] & 0x40);
      if (settings_shown)
        publish_binary(this->alarm_binary_sensor_, (p[7] & 0x20) == 0);
    }
  }

  char display[32];
  if (completed)
    snprintf(display, sizeof(display), "End");
  else if (delay_hours >= 0)
    snprintf(display, sizeof(display), "%dh", delay_hours);
  else if (minutes >= 0)
    snprintf(display, sizeof(display), "%d:%02d", minutes / 60, minutes % 60);
  else if (this->held_text_[0] != '\0')
    snprintf(display, sizeof(display), "%s", this->held_text_);
  else if (digits_lit || (this->sensing_active_ && now - this->digits_lit_ms_ < kHoldMs))
    snprintf(display, sizeof(display), "Sensing");  // Load-sensing segment animation.
  else
    snprintf(display, sizeof(display), "—");
  this->sensing_active_ = std::string_view(display) == "Sensing";
  publish_text(this->displayed_time_text_sensor_, display);
}

void SamsungWasherComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Samsung Washer Monitor:");
  const char *model_str = "DC92-01950B";
  switch (this->model_) {
    case WasherModel::DC92_01950B: model_str = "DC92-01950B"; break;
    case WasherModel::DC92_02395A: model_str = "DC92-02395A"; break;
    case WasherModel::DC92_02392H: model_str = "DC92-02392H"; break;
    case WasherModel::DC92_02401A: model_str = "DC92-02401A"; break;
  }
  ESP_LOGCONFIG(TAG, "  Model: %s", model_str);
  LOG_TEXT_SENSOR("  ", "Cycle Status", this->cycle_status_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Cycle Stage", this->cycle_stage_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Program Indicator", this->program_indicator_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Temperature Selection", this->temperature_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Spin Selection", this->spin_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Rinse Selection", this->rinse_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Soil Selection", this->soil_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Dryness Selection", this->dryness_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Time Selection", this->time_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Displayed Time", this->displayed_time_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Option", this->option_selection_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Frame Log", this->frame_log_text_sensor_);
  LOG_BINARY_SENSOR("  ", "Panel On", this->panel_on_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "UART Link Active", this->link_active_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Bubble Soak Indicator", this->bubble_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Easy Iron Indicator", this->iron_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Door Lock Indicator", this->lock_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Add Garment Indicator", this->add_garment_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Self Clean Indicator", this->self_clean_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Sensor Dry Indicator", this->sensor_dry_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Child Lock Indicator", this->child_lock_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Steam Indicator", this->steam_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Pre Soak Indicator", this->pre_soak_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Delay Indicator", this->delay_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Filter Check Indicator", this->filter_check_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Wrinkle Prevent Indicator", this->wrinkle_prevent_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Eco Dry Indicator", this->eco_dry_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Damp Alert Indicator", this->damp_alert_indicator_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Drum Light", this->drum_light_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Alarm", this->alarm_binary_sensor_);
  LOG_SWITCH("  ", "UART Raw Capture", this->raw_capture_switch_);
}

}  // namespace esphome::samsung_washer
