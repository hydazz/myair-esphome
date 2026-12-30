#include "controller.h"

#include <algorithm>
#include <cmath>

namespace esphome::myair {

static constexpr uint8_t MODE_CODES[] = {0, 4, 1, 2, 3, 5};
// Zone setpoints are whole degrees (a 20.5 °C write reads back as 20 °C).
static constexpr float SETPOINT_STEP = 1.0f;
// Strong demand renews Auto's hold. When both sides need service, the other side must be
// at least CHANGEOVER past its edge to take over once the hold expires (°C).
static constexpr float CALL = 0.5f;
static constexpr float CHANGEOVER = 1.0f;
static constexpr float MIN_RANGE = 2.0f;
// A room is behind once it is this far past its edge: the reference can move to it, and it earns a trim (°C).
static constexpr float BEHIND = 0.3f;
// The most a zone's setpoint is trimmed past its room's edge, and how far back inside the edge its room must come
// before the trim comes off (°C).
static constexpr float TRIM_LIMIT = 1.0f;
static constexpr float TRIM_RELEASE = 0.2f;
// Exclude heavily throttled rooms from running the AC alone. This relative cutoff is a policy heuristic, not a
// measured minimum airflow. The reference reports its maximum damper position, not verified flow.
static constexpr float CARRIES = 0.15f;
// Fan Auto runs medium only with this share of the system's airflow open at the control box's damper positions, and
// high only with this much. More fan into a few small ducts adds pressure rather than air.
static constexpr float MEDIUM_OPEN = 0.1f;
static constexpr float HIGH_OPEN = 0.4f;
// Fan Auto's medium and high thresholds, as shares of the system's airflow, the margin around them, and the most a
// room's demand counts (°C).
static constexpr float FAN_MEDIUM = 0.15f;
static constexpr float FAN_HIGH = 0.35f;
static constexpr float FAN_MARGIN = 0.05f;
static constexpr float FAN_REACH = 2.0f;
// A candidate this far past its edge (°C) asks for medium or high on its own, with the margin around them.
static constexpr float FAN_MEDIUM_PAST = 1.0f;
static constexpr float FAN_HIGH_PAST = 2.0f;
static constexpr float FAN_PAST_MARGIN = 0.2f;

static float or_lowest(float value) { return std::isnan(value) ? -INFINITY : value; }

uint8_t Controller::zone_count_() const {
  const auto *config = session_.bank().find(kind::CONFIG);
  return config == nullptr ? 0 : std::min<uint8_t>(config->data[field::ZONE_COUNT], 10);
}

bool Controller::sensor_zone_(uint8_t zone) const {
  const auto *state = session_.bank().find(kind::ZONE, zone);
  return zone > 0 && zone <= zone_count_() && state != nullptr && state->data[field::SENSOR_TYPE] >= 1 &&
         state->data[field::SENSOR_TYPE] <= 4;
}

float Controller::temperature(uint8_t zone) const {
  const auto *state = session_.bank().find(kind::ZONE, zone);
  if (!sensor_zone_(zone) || state->data[field::WHOLE_DEGREES] == 0xFF || state->data[field::TENTHS] > 9) return NAN;
  return state->data[field::WHOLE_DEGREES] + state->data[field::TENTHS] / 10.0f + offset(zone);
}

// The zone's airflow at its maximum damper.
float Controller::weight_(uint8_t zone) const {
  const auto *limits = session_.bank().find(kind::LIMITS, zone);
  return airflow_weight(zone) * (limits != nullptr ? limits->data[field::MAX_DAMPER] : 100) / 100.0f;
}

static bool normalize_room(Room &room, const std::optional<Room> &old) {
  room.heat_to = std::round(room.heat_to);
  room.cool_to = std::round(room.cool_to);
  if (!(room.heat_to >= MIN_SETPOINT) || !(room.cool_to <= MAX_SETPOINT) || room.heat_to > room.cool_to) return false;
  // A narrower range widens away from the edge that was set: heat-to holds unless only cool-to changed. Against a
  // setpoint limit, the edge that was set gives way instead.
  if (room.cool_to - room.heat_to < MIN_RANGE) {
    if (old && old->heat_to == room.heat_to && old->cool_to != room.cool_to) {
      room.cool_to = std::max(room.cool_to, MIN_SETPOINT + MIN_RANGE);
      room.heat_to = room.cool_to - MIN_RANGE;
    } else {
      room.heat_to = std::min(room.heat_to, MAX_SETPOINT - MIN_RANGE);
      room.cool_to = room.heat_to + MIN_RANGE;
    }
  }
  return true;
}

bool Controller::set_room(uint8_t zone, Room room) {
  if (zone == 0 || zone > 10 || !normalize_room(room, rooms_[zone])) return false;
  rooms_[zone] = room;
  return true;
}

std::optional<Room> Controller::room(uint8_t zone) const {
  if (zone > 10) return {};
  return rooms_[zone];
}

bool Controller::set_airflow(uint8_t zone, Airflow airflow) {
  if (zone == 0 || zone > 10 || airflow.position < 5 || airflow.position > 100 || airflow.position % 5 != 0)
    return false;
  airflows_[zone] = airflow;
  return true;
}

std::optional<Airflow> Controller::airflow(uint8_t zone) const {
  if (zone > 10) return {};
  return airflows_[zone];
}

bool Controller::set_ac_setpoint(float setpoint) {
  setpoint = std::round(setpoint);
  if (!(setpoint >= MIN_SETPOINT) || !(setpoint <= MAX_SETPOINT)) return false;
  ac_setpoint_ = setpoint;
  return true;
}

bool Controller::set_target(float target) {
  target = std::round(target);
  if (!(target >= MIN_SETPOINT) || !(target <= MAX_SETPOINT) ||
      (mode_ != Mode::HEAT && mode_ != Mode::COOL && mode_ != Mode::DRY && !(mode_ == Mode::AUTO && !target_room())))
    return false;
  if (mode_ == Mode::HEAT)
    set_targets(target, {});
  else
    set_targets({}, target);
  ac_setpoint_ = target;
  return true;
}

std::optional<Room> Controller::target_room() const {
  const uint8_t zone = session_.equipment().value_or(EquipmentState{}).reference;
  if (zone <= 10 && rooms_[zone]) return rooms_[zone];
  for (const auto &room : rooms_) {
    if (room) return room;
  }
  return {};
}

bool Controller::set_targets(std::optional<float> low, std::optional<float> high) {
  if ((!low && !high) || !target_room()) return false;
  for (auto *value : {&low, &high}) {
    if (!*value) continue;
    **value = std::round(**value);
    if (!(**value >= MIN_SETPOINT) || !(**value <= MAX_SETPOINT)) return false;
  }
  if (low && high) {
    Room range{false, *low, *high};
    if (!normalize_room(range, target_room())) return false;
    low = range.heat_to;
    high = range.cool_to;
  }
  for (auto &room : rooms_) {
    if (!room) continue;
    if (low && high) {
      room->heat_to = *low;
      room->cool_to = *high;
    } else if (low) {
      room->heat_to = std::min(*low, MAX_SETPOINT - MIN_RANGE);
      room->cool_to = std::max(room->cool_to, room->heat_to + MIN_RANGE);
    } else {
      room->cool_to = std::max(*high, MIN_SETPOINT + MIN_RANGE);
      room->heat_to = std::min(room->heat_to, room->cool_to - MIN_RANGE);
    }
  }
  if (mode_ == Mode::HEAT && low) ac_setpoint_ = *low;
  if ((mode_ == Mode::COOL || mode_ == Mode::DRY) && high) ac_setpoint_ = *high;
  return true;
}

float Controller::target() const {
  const uint8_t zone = session_.equipment().value_or(EquipmentState{}).reference;
  if (!sensor_zone_(zone)) return ac_setpoint_;
  if (!rooms_[zone]) return setpoint(zone);
  const bool heating =
      mode_ == Mode::HEAT || (mode_ == Mode::AUTO && auto_direction_ && auto_direction_->side == Side::HEAT);
  return heating ? rooms_[zone]->heat_to : rooms_[zone]->cool_to;
}

bool Controller::set_airflow_weight(uint8_t zone, float weight) {
  if (zone == 0 || zone > 10 || !(weight > 0) || !std::isfinite(weight)) return false;
  airflow_weights_[zone] = weight;
  return true;
}

float Controller::setpoint(uint8_t zone) const {
  const auto *state = session_.bank().find(kind::ZONE, zone);
  return sensor_zone_(zone) ? state->data[field::SETPOINT] / 2.0f + offset(zone) : NAN;
}

float Controller::damper(uint8_t zone) const {
  const auto *state = session_.bank().find(kind::ZONE, zone);
  if (!session_.ready() || zone == 0 || zone > zone_count_() || state == nullptr) return NAN;
  const uint8_t position = state->data[field::DAMPER] & field::POSITION;
  if (position > 100) return NAN;
  return state->data[field::DAMPER] & field::OPEN ? position : 0;
}

bool Controller::set_offset(uint8_t zone, float value) {
  if (zone == 0 || zone > 10 || !std::isfinite(value) || value < -5 || value > 5) return false;
  offsets_[zone] = value;
  return true;
}

float Controller::damper_limit(uint8_t zone, bool maximum) const {
  const auto *limits = session_.bank().find(kind::LIMITS, zone);
  return session_.ready() && limits != nullptr ? limits->data[maximum ? field::MAX_DAMPER : field::MIN_DAMPER] : NAN;
}

bool Controller::set_damper_limit(uint8_t zone, bool maximum, float value) {
  if (!session_.ready() || zone == 0 || zone > zone_count_() || !std::isfinite(value) || value < 0 || value > 100 ||
      std::fmod(value, 5.0f) != 0)
    return false;
  const auto limits = session_.desired(kind::LIMITS, zone);
  if (!limits) return false;
  const auto minimum = maximum ? limits->data[field::MIN_DAMPER] : static_cast<uint8_t>(value);
  const auto max = maximum ? static_cast<uint8_t>(value) : limits->data[field::MAX_DAMPER];
  if (minimum > max) return false;
  Change change{kind::LIMITS, zone};
  change.set(maximum ? field::MAX_DAMPER : field::MIN_DAMPER, static_cast<uint8_t>(value));
  return session_.queue(change);
}

// Rank requested rooms before their dampers open. Only rooms that can carry the AC vote or
// become the reference. Smaller rooms still use their own error for trim and fan demand.
Controller::Demand Controller::demand_() const {
  Demand demand;
  const auto count = zone_count_();
  float largest = 0;
  for (uint8_t zone = 1; zone <= count; zone++) {
    demand.weight[zone] = weight_(zone);
    largest = std::max(largest, demand.weight[zone]);
  }
  for (uint8_t zone = 1; zone <= count; zone++) {
    if (!on_(zone)) continue;
    const float reading = temperature(zone);
    const float weight = demand.weight[zone];
    demand.eligible[zone] = std::isfinite(reading) && weight > CARRIES * largest;
    const auto add = [&](Calls &calls, float error) {
      calls.error[zone] = error;
      if (!demand.eligible[zone]) return;
      calls.vote += weight * std::max(error, 0.0f);
      if (!calls.best || error > calls.peak() || (error == calls.peak() && weight > demand.weight[calls.best]))
        calls.best = zone;
    };
    add(demand.cool, reading - rooms_[zone]->cool_to);
    add(demand.heat, rooms_[zone]->heat_to - reading);
  }
  return demand;
}

uint8_t Controller::choose_reference_(uint32_t now, const Calls &calls, uint8_t current) const {
  if (!current ||
      (calls.peak() > BEHIND && calls.error[current] <= 0 && now - reference_changed_ >= tuning.reference_hold))
    return calls.best;
  return current;
}

Controller::Plan Controller::plan_(uint32_t now, const Demand &demand) const {
  using Reason = AutoDecision::Reason;
  const auto equipment = session_.equipment().value_or(EquipmentState{});
  const auto running = equipment.enabled ? equipment.mode.value_or(Mode::OFF) : Mode::OFF;
  Side side = mode_ == Mode::HEAT ? Side::HEAT : Side::COOL;
  uint32_t remaining = 0;
  if (mode_ == Mode::AUTO) {
    if (!auto_direction_ && running != Mode::COOL && running != Mode::HEAT) {
      side = demand.preferred();
    } else {
      // An already enabled thermostat supplies the initial direction, without inventing a hold.
      side = auto_direction_ ? auto_direction_->side : (running == Mode::HEAT ? Side::HEAT : Side::COOL);
      const Side opposite = side == Side::HEAT ? Side::COOL : Side::HEAT;
      const float same = demand.for_side(side).peak();
      const float other = demand.for_side(opposite).peak();
      const auto elapsed = auto_direction_ ? now - auto_direction_->last_call : tuning.changeover_hold;
      if (same <= 0 && other > 0) {
        // Only the opposite side needs service. Wait with the AC off or reverse directly.
        if (elapsed < tuning.changeover_hold)
          remaining = tuning.changeover_hold - elapsed;
        else
          side = opposite;
      } else if (elapsed >= tuning.changeover_hold && same <= CALL && other >= CHANGEOVER) {
        // When both sides call, retain the stronger changeover threshold and the startup vote.
        side = auto_direction_ ? opposite : demand.preferred();
      }
    }
  }

  const Mode mode = side == Side::HEAT ? Mode::HEAT : Mode::COOL;
  const auto &calls = demand.for_side(side);
  const auto old = equipment.reference;
  const bool keep = equipment.enabled && (mode_ != Mode::AUTO || running == mode) && old <= 10 &&
                    demand.eligible[old] && session_.zone_open(old);
  const uint8_t reference = choose_reference_(now, calls, keep ? old : 0);
  const uint8_t path = reference ? reference : airflow_path_();
  Plan plan{side, reference, mode_, path, {}};
  if (mode_ != Mode::AUTO) return plan;

  if (!reference) {
    // A requested airflow zone can use the unit thermostat only in the absence of an eligible room.
    plan.decision = path ? AutoDecision{Reason::AIRFLOW, Mode::AUTO} : AutoDecision{Reason::NO_ROOM};
  } else if (remaining) {
    const auto &other = side == Side::HEAT ? demand.cool : demand.heat;
    const auto requested = side == Side::HEAT ? Mode::COOL : Mode::HEAT;
    plan.mode = Mode::OFF;
    plan.decision = AutoDecision{Reason::CHANGEOVER, requested, 0, other.best, other.peak(), remaining};
  } else if (calls.peak() > 0) {
    const auto caller = calls.error[reference] > 0 ? reference : calls.best;
    plan.mode = mode;
    plan.decision = AutoDecision{Reason::DEMAND, mode, reference, caller, calls.error[caller]};
  } else if (keep) {
    // An enabled thermostat can finish regulating. A new reference needs demand.
    plan.mode = mode;
    plan.decision = AutoDecision{Reason::REGULATING, mode, reference};
  } else {
    plan.mode = Mode::OFF;
    plan.decision = AutoDecision{Reason::IN_RANGE};
  }
  return plan;
}

std::optional<AutoDecision> Controller::report_(const std::optional<AutoDecision> &decision) {
  // Neither sensor jitter nor the countdown is a new decision.
  if (!decision ||
      (last_decision_ && last_decision_->reason == decision->reason && last_decision_->mode == decision->mode &&
       last_decision_->reference == decision->reference && last_decision_->caller == decision->caller))
    return {};
  last_decision_ = decision;
  return decision;
}

// The control box's damper loop is proportional: a room with more load than its share of air settles past its edge, its
// damper part open. An open zone other than the reference whose room is past BEHIND gets a trim, its zone setpoint a
// step past its room's edge, and loses it once its room is TRIM_RELEASE back inside, each at most once per trim_hold.
// Its damper then opens before the room drifts.
void Controller::trim_(uint32_t now, Side side, uint8_t reference, const Calls &calls) {
  const bool conditioning = mode_ == Mode::AUTO || mode_ == Mode::COOL || mode_ == Mode::HEAT;
  if (trim_side_ != side) {
    trim_side_ = side;
    trims_.fill(0);
    trim_changed_.fill(now);
  }
  for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
    const float error =
        conditioning && zone != reference && on_(zone) && session_.zone_open(zone) ? calls.error[zone] : NAN;
    if (std::isnan(error)) {
      trims_[zone] = 0;
      trim_changed_[zone] = now;
      continue;
    }
    if (now - trim_changed_[zone] < tuning.trim_hold) continue;
    if (error > BEHIND && trims_[zone] < TRIM_LIMIT) {
      trims_[zone] += SETPOINT_STEP;
    } else if (error < -TRIM_RELEASE && trims_[zone] > 0) {
      trims_[zone] -= SETPOINT_STEP;
    } else {
      continue;
    }
    trim_changed_[zone] = now;
  }
}

bool Controller::constant_(uint8_t zone) const {
  const auto *config = session_.bank().find(kind::CONFIG);
  if (config == nullptr || zone == 0) return false;
  for (uint8_t i = 0; i < std::min<uint8_t>(config->data[field::CONSTANT_COUNT], 3); i++) {
    if (config->data[field::FIRST_CONSTANT + i] == zone) return true;
  }
  return false;
}

// The tablet targets 100 % total opening per installer constant. Count confirmed openings less any reductions
// we're about to request. Share the deficit across the constants, rounding up to the next 5 %.
uint8_t Controller::constant_minimum_() const {
  const auto *config = session_.bank().find(kind::CONFIG);
  if (config == nullptr || config->data[field::CONSTANT_COUNT] == 0) return 0;
  const int count = std::min<uint8_t>(config->data[field::CONSTANT_COUNT], 3);
  int missing = 100 * count;
  for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
    if (constant_(zone) || (rooms_[zone] && !on_(zone)) || (airflows_[zone] && !airflow_on_(zone))) continue;
    const float reported = damper(zone);
    if (!std::isfinite(reported)) continue;
    int opening = static_cast<int>(reported);
    if (airflows_[zone]) opening = std::min<int>(opening, airflows_[zone]->position);
    missing -= opening;
  }
  const int step = 5 * count;
  return missing <= 0 ? 0 : 5 * ((missing + step - 1) / step);
}

// With no reference, prefer an already open path among the requested manual dampers.
uint8_t Controller::airflow_path_() const {
  uint8_t path = 0;
  for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
    if (!airflow_on_(zone)) continue;
    path = zone;
    if (damper(zone) > 0) break;
  }
  return path;
}

// Fan Auto matches the airflow the zones ask for: each open room's share of the system's airflow, scaled by how far
// it is past its edge up to FAN_REACH, and each open airflow zone's share at its position. The control box opens a
// damper fully at 1 °C past; beyond that only more air helps, so the candidate furthest past its edge also steps the
// fan up on its own. It moves one speed at a time, except that it drops at once to what the open dampers can take.
uint8_t Controller::choose_fan_(uint32_t now, Side side, const Demand &demand) const {
  if (fan_ != Fan::AUTO) return static_cast<uint8_t>(fan_);
  const auto &system = session_.bank().find(kind::SYSTEM)->data;
  const bool running = system[field::POWER] == 1 && system[field::FAN] >= 1 && system[field::FAN] <= 3;
  const uint8_t current = running ? system[field::FAN] : 1;
  const auto &calls = demand.for_side(side);
  float asked = 0, capacity = 0, open = 0;
  for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
    capacity += demand.weight[zone];
    // The dampers as this batch leaves them: its zone writes are queued before the fan is chosen.
    const auto state = session_.desired(kind::ZONE, zone);
    if (state && (state->data[field::DAMPER] & field::OPEN))
      open += demand.weight[zone] * (state->data[field::DAMPER] & field::POSITION) / 100.0f;
    if (on_(zone) && session_.zone_open(zone) && sensor_zone_(zone))
      asked += demand.weight[zone] * std::clamp(or_lowest(calls.error[zone]), 0.0f, FAN_REACH);
    if (airflow_on_(zone) && session_.zone_open(zone))
      asked += demand.weight[zone] * airflows_[zone]->position / 100.0f;
  }
  uint8_t fan = 1;
  if ((mode_ == Mode::AUTO || mode_ == Mode::COOL || mode_ == Mode::HEAT) && capacity > 0) {
    const float share = asked / capacity;
    // A candidate with its damper full gets more air only from more fan.
    float furthest = -INFINITY;
    for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
      if (session_.zone_open(zone) && demand.eligible[zone]) furthest = std::max(furthest, calls.error[zone]);
    }
    if (share >= FAN_HIGH + (current == 3 ? -FAN_MARGIN : FAN_MARGIN) ||
        furthest >= FAN_HIGH_PAST + (current == 3 ? -FAN_PAST_MARGIN : FAN_PAST_MARGIN))
      fan = 3;
    else if (share >= FAN_MEDIUM + (current >= 2 ? -FAN_MARGIN : FAN_MARGIN) ||
             furthest >= FAN_MEDIUM_PAST + (current >= 2 ? -FAN_PAST_MARGIN : FAN_PAST_MARGIN))
      fan = 2;
  }
  // Rising to a speed takes its whole share open; staying on it, three quarters.
  const auto allows = [&](uint8_t speed, float share) {
    return open >= share * (current >= speed ? 0.75f : 1) * capacity;
  };
  const uint8_t limit = allows(3, HIGH_OPEN) ? 3 : allows(2, MEDIUM_OPEN) ? 2 : 1;
  fan = std::min(fan, limit);
  if (!running) return fan;
  if (current > limit) return limit;
  if (fan == current) return current;
  // Up after fan_hold, down after twice that, so the fan doesn't follow every on-off cycle of the AC.
  if (now - fan_changed_ < (fan > current ? tuning.fan_hold : 2 * tuning.fan_hold)) return current;
  return fan > current ? current + 1 : current - 1;
}

void Controller::observe_(uint32_t now) {
  const auto &system = session_.bank().find(kind::SYSTEM)->data;
  if (!observed_) {
    fan_changed_ = now - 2 * tuning.fan_hold;
    reference_changed_ = now - tuning.reference_hold;
  } else {
    if (observed_fan_ != system[field::FAN]) fan_changed_ = now;
    if (observed_reference_ != system[field::REFERENCE]) reference_changed_ = now;
  }
  observed_ = true;
  observed_fan_ = system[field::FAN];
  observed_reference_ = system[field::REFERENCE];
}

// Open the new supply path and any required constants first. Wait for their readback before sending
// reductions, moving the reference or starting the AC.
bool Controller::queue_zones_(uint8_t path, Side side, uint8_t mode) {
  const auto &system = session_.bank().find(kind::SYSTEM)->data;
  const bool changing_mode = system[field::POWER] && system[field::MODE] != mode;
  const uint8_t minimum = constant_minimum_();
  std::array<Change, 11> zones{};
  for (uint8_t zone = 1; zone <= zone_count_(); zone++) {
    if (!rooms_[zone] && !airflows_[zone]) continue;
    auto &change = zones[zone];
    change = {kind::ZONE, zone};
    const uint8_t floor = minimum && constant_(zone) ? minimum : 0;
    if (!on_(zone) && !airflow_on_(zone) && !floor) {
      // Even after a configuration change the old reference must stay open until the box confirms its replacement.
      if (zone != system[field::REFERENCE]) change.set(field::DAMPER, 0, field::OPEN);
      continue;
    }
    const bool ready = airflows_[zone] ? damper(zone) >= std::max<uint8_t>(5, floor) : session_.zone_open(zone);
    const bool prepare = (zone == path || floor) && !ready;
    if (airflows_[zone]) {
      const uint8_t position = airflow_on_(zone) ? std::max(airflows_[zone]->position, floor) : floor;
      change.set(field::DAMPER, field::OPEN | position);
    } else {
      change.set(field::DAMPER, field::OPEN, field::OPEN);
      // During a reversal, send the new targets with the new mode.
      if (on_(zone) && mode_ != Mode::FAN && sensor_zone_(zone) && !(prepare && changing_mode)) {
        const auto &room = *rooms_[zone];
        const float edge = side == Side::COOL ? room.cool_to - trims_[zone] : room.heat_to + trims_[zone];
        const float target = std::clamp(std::round(edge - offset(zone)), MIN_SETPOINT, MAX_SETPOINT);
        change.set(field::SETPOINT, static_cast<uint8_t>(target * 2));
      }
    }
    if (prepare) session_.queue(change);
  }
  if (session_.writes_pending()) return false;
  for (const auto &zone : zones) {
    if (zone.kind == kind::ZONE) session_.queue(zone);
  }
  return true;
}

std::optional<AutoDecision> Controller::step(uint32_t now) {
  if (generation_ != session_.generation()) {
    generation_ = session_.generation();
    observed_ = false;
    last_decision_.reset();
  }
  if (mode_ != Mode::AUTO) {
    auto_direction_.reset();
    last_decision_.reset();
  }
  if (!session_.ready()) return {};
  observe_(now);
  // Each batch is planned from confirmed state, so a zone opens before it becomes the reference and the reference
  // moves before its zone closes.
  if (session_.writes_pending()) return {};

  const auto &system = session_.bank().find(kind::SYSTEM)->data;
  if (!system[field::POWER] && auto_direction_ && now - auto_direction_->last_call >= tuning.changeover_hold)
    auto_direction_.reset();
  const auto demand = demand_();
  const auto plan = plan_(now, demand);
  const auto &calls = demand.for_side(plan.side);
  // Preserve trim timing even during a pause and clear the incoming reference's trim before selection.
  trim_(now, plan.side, plan.reference, calls);
  if (plan.mode == Mode::OFF || !plan.path) {
    if (system[field::POWER] != 0) {
      Change stop{kind::SYSTEM};
      stop.set(field::POWER, 0);
      session_.queue(stop);
    }
    // Power-off readback is not fan-stop feedback. Leave the reference and damper commands alone during shutdown
    // and while off; room requests are applied when starting again.
    return report_(plan.decision);
  }
  const uint8_t mode = MODE_CODES[static_cast<uint8_t>(plan.mode)];
  if (!queue_zones_(plan.path, plan.side, mode)) return {};

  // Opening a room is provisional. Only a room-driven Auto command starts or renews the hold.
  if (mode_ == Mode::AUTO && plan.reference &&
      (!auto_direction_ || plan.side != auto_direction_->side || calls.peak() > CALL))
    auto_direction_ = Direction{plan.side, now};
  Change change{kind::SYSTEM};
  change.set(field::POWER, 1);
  change.set(field::MODE, mode);
  change.set(field::FAN, choose_fan_(now, plan.side, demand));
  if (mode_ != Mode::FAN) {
    // ACs regulating on return air need the same calibrated target as the reference.
    const uint8_t target = plan.reference ? session_.desired(kind::ZONE, plan.reference)->data[field::SETPOINT]
                                          : static_cast<uint8_t>(ac_setpoint_ * 2);
    change.set(field::AC_SETPOINT, target);
  }
  change.set(field::REFERENCE, plan.reference);
  session_.queue(change);
  return report_(plan.decision);
}

}  // namespace esphome::myair
