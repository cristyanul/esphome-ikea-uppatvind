#pragma once

#include <cstdint>

namespace esphome::zigbee {

// What to do when esp-zigbee-lib reports EZB_ZDO_SIGNAL_LEAVE.
enum class LeaveAction : uint8_t {
  REJOIN,          // leave with rejoin: start BDB initialization (rejoin the saved network)
  RETRY_STEERING,  // aborted join of a factory-new device: keep pairing, no wipe and no reboot
  FACTORY_RESET,   // leave without rejoin of a device that was on a network: wipe Zigbee data and reboot
};

// esp-zigbee-lib 2.0.4 also leaves WITHOUT rejoin on its own when a join fails after association (BDB network
// steering when the TC link key exchange fails, or no network key in time) and reports the STEERING failure only
// after that leave. Up to this many aborted joins in a row are retried without the factory reset.
static constexpr uint8_t MAX_ABORTED_JOINS_WITHOUT_RESET = 2;

// leave_without_rejoin: leave_type == EZB_ZDO_LEAVE_TYPE_RESET
// was_joined: the device had completed a join or rejoin before this leave
// pairing_factory_new: the device started factory new and is still pairing (network steering)
// aborted_joins: aborted joins already retried since boot or since the last successful join
inline LeaveAction leave_action(bool leave_without_rejoin, bool was_joined, bool pairing_factory_new,
                                uint8_t aborted_joins) {
  if (!leave_without_rejoin) {
    return LeaveAction::REJOIN;
  }
  if (!was_joined && pairing_factory_new && aborted_joins < MAX_ABORTED_JOINS_WITHOUT_RESET) {
    return LeaveAction::RETRY_STEERING;
  }
  return LeaveAction::FACTORY_RESET;
}

}  // namespace esphome::zigbee
