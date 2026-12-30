#pragma once

#include <array>

#include "session.h"

namespace esphome::myair {

// The range of every setpoint the ESP sends (°C).
static constexpr float MIN_SETPOINT = 16;
static constexpr float MAX_SETPOINT = 32;

// Holds in milliseconds. A simulator running house time faster shortens them.
struct Tuning {
  uint32_t reference_hold{600000};
  uint32_t trim_hold{600000};
  uint32_t changeover_hold{900000};
  uint32_t fan_hold{600000};
};

// An Auto decision describes intent. Equipment activity still comes from confirmed state.
struct AutoDecision {
  enum class Reason : uint8_t { NO_ROOM, IN_RANGE, CHANGEOVER, AIRFLOW, DEMAND, REGULATING };
  Reason reason;
  // During changeover this is the requested direction. The AC stays off until the hold expires.
  Mode mode{Mode::OFF};
  uint8_t reference{};
  uint8_t caller{};
  float error{};
  uint32_t remaining_ms{};
};

// Drives the control box toward the requested mode, fan, rooms and airflow zones. Zones with neither are left alone.
class Controller {
 public:
  explicit Controller(Session &session) : session_(session) {}
  Tuning tuning;
  // Only report a change in Auto's decision, never a provisional damper opening.
  std::optional<AutoDecision> step(uint32_t now);
  void set_mode(Mode mode) { mode_ = mode; }
  Mode mode() const { return mode_; }
  void set_fan(Fan fan) { fan_ = fan; }
  Fan fan() const { return fan_; }
  bool set_room(uint8_t zone, Room room);
  std::optional<Room> room(uint8_t zone) const;
  bool set_airflow(uint8_t zone, Airflow airflow);
  std::optional<Airflow> airflow(uint8_t zone) const;
  // The AC's own setpoint, which it regulates on while no temperature zone is on and the reference is 0.
  bool set_ac_setpoint(float setpoint);
  float ac_setpoint() const { return ac_setpoint_; }
  // A single target in Heat, Cool or Dry; Auto uses a range when temperature rooms are configured.
  bool set_target(float target);
  // Applies the supplied edges to every configured room, including rooms that are off. Room edits remain independent.
  bool set_targets(std::optional<float> low, std::optional<float> high);
  // The reference room, or the first configured room before a reference is selected.
  std::optional<Room> target_room() const;
  // What the AC works to: the reference room's edge, or its own setpoint while no temperature zone is the reference.
  float target() const;
  // The zone's airflow with its damper fully open, relative to the other zones'; the control box's maximum damper
  // scales it. Every zone is 1 until set.
  bool set_airflow_weight(uint8_t zone, float weight);
  float airflow_weight(uint8_t zone) const { return zone <= 10 ? airflow_weights_[zone] : 1; }
  float temperature(uint8_t zone) const;
  // The zone's setpoint in the control box, in the room's calibrated units.
  float setpoint(uint8_t zone) const;
  // The position the control box's loop sets for an open zone, in percent; 0 for a closed zone and NaN while unknown.
  float damper(uint8_t zone) const;
  bool set_offset(uint8_t zone, float offset);
  float offset(uint8_t zone) const { return zone <= 10 ? offsets_[zone] : 0; }
  bool set_damper_limit(uint8_t zone, bool maximum, float value);
  float damper_limit(uint8_t zone, bool maximum) const;

 private:
  enum class Side : uint8_t { COOL, HEAT };
  struct Direction {
    Side side;
    uint32_t last_call;
  };
  struct Calls {
    std::array<float, 11> error{};
    uint8_t best{};
    float vote{};
    float peak() const { return error[best]; }
  };
  struct Demand {
    Calls cool, heat;
    std::array<float, 11> weight{};
    std::array<bool, 11> eligible{};
    const Calls &for_side(Side side) const { return side == Side::HEAT ? heat : cool; }
    Side preferred() const {
      const bool heating = heat.vote > cool.vote || (heat.vote == cool.vote && heat.peak() > cool.peak());
      return heating ? Side::HEAT : Side::COOL;
    }
  };
  struct Plan {
    Side side;
    uint8_t reference;
    Mode mode;
    uint8_t path;
    std::optional<AutoDecision> decision;
  };
  uint8_t zone_count_() const;
  bool sensor_zone_(uint8_t zone) const;
  bool on_(uint8_t zone) const { return zone <= 10 && rooms_[zone] && rooms_[zone]->on; }
  bool airflow_on_(uint8_t zone) const { return zone <= 10 && airflows_[zone] && airflows_[zone]->on; }
  bool constant_(uint8_t zone) const;
  uint8_t constant_minimum_() const;
  uint8_t airflow_path_() const;
  float weight_(uint8_t zone) const;
  Demand demand_() const;
  Plan plan_(uint32_t now, const Demand &demand) const;
  std::optional<AutoDecision> report_(const std::optional<AutoDecision> &decision);
  uint8_t choose_reference_(uint32_t now, const Calls &calls, uint8_t current) const;
  void trim_(uint32_t now, Side side, uint8_t reference, const Calls &calls);
  uint8_t choose_fan_(uint32_t now, Side side, const Demand &demand) const;
  bool queue_zones_(uint8_t path, Side side, uint8_t mode);
  void observe_(uint32_t now);

  Session &session_;
  Mode mode_{Mode::OFF};
  Fan fan_{Fan::AUTO};
  std::array<std::optional<Room>, 11> rooms_{};
  std::array<std::optional<Airflow>, 11> airflows_{};
  float ac_setpoint_{24};
  std::array<float, 11> offsets_{};
  std::array<float, 11> airflow_weights_{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  std::optional<Direction> auto_direction_;
  std::optional<AutoDecision> last_decision_;
  // How far each open zone's setpoint in the control box sits past its room's edge, toward more conditioning (°C).
  std::array<float, 11> trims_{};
  std::array<uint32_t, 11> trim_changed_{};
  Side trim_side_{Side::COOL};
  uint32_t generation_{};
  bool observed_{};
  uint8_t observed_fan_{};
  uint8_t observed_reference_{};
  uint32_t fan_changed_{};
  uint32_t reference_changed_{};
};

}  // namespace esphome::myair
