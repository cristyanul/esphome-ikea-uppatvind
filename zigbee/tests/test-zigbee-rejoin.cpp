
#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <vector>

using ezb_bdb_comm_mode_mask_t = uint8_t;
using ezb_bdb_comm_status_t = uint8_t;
using ezb_app_signal_type_t = uint8_t;
enum { EZB_BDB_MODE_INITIALIZATION = 1, EZB_BDB_MODE_NETWORK_STEERING };
enum { EZB_ZDO_SIGNAL_SKIP_STARTUP = 1, EZB_BDB_SIGNAL_DEVICE_FIRST_START, EZB_BDB_SIGNAL_DEVICE_REBOOT,
       EZB_BDB_SIGNAL_STEERING, EZB_ZDO_SIGNAL_LEAVE, EZB_NWK_SIGNAL_NETWORK_STATUS };
enum { EZB_ERR_NONE = 0, EZB_BDB_STATUS_SUCCESS = 0, EZB_ZDO_LEAVE_TYPE_RESET = 0, EZB_ZDO_LEAVE_TYPE_REJOIN = 1,
       EZB_NWK_NETWORK_STATUS_PARENT_LINK_FAILURE = 9, portTICK_PERIOD_MS = 1 };
struct ezb_app_signal_t { ezb_app_signal_type_t type; const void *params; };
struct ezb_zdo_signal_leave_params_t { uint8_t leave_type; };
struct ezb_nwk_signal_network_status_params_t { uint8_t status; };
struct ezb_zdo_nwk_mgmt_leave_req_t { uint16_t dst_nwk_addr; struct { bool remove_children; bool rejoin; } field; };
struct ezb_extpanid_t { uint64_t u64; };
uint32_t now_ms;
int leave_requests, resets, sdk_result;
bool factory_new, sdk_joined, lock_available = true;
std::vector<ezb_bdb_comm_mode_mask_t> requests;
uint32_t millis() { return now_ms; }
bool esp_zigbee_lock_acquire(int) { return lock_available; }
void esp_zigbee_lock_release() {}
bool ezb_bdb_is_factory_new() { return factory_new; }
bool ezb_bdb_dev_joined() { return sdk_joined; }
int ezb_bdb_start_top_level_commissioning(ezb_bdb_comm_mode_mask_t mode) { requests.push_back(mode); return sdk_result; }
auto ezb_app_signal_get_type(const ezb_app_signal_t *s) { return s->type; }
auto ezb_app_signal_get_params(const ezb_app_signal_t *s) { return s->params; }
const char *ezb_app_signal_to_string(int) { return "signal"; }
void ezb_nwk_get_extended_panid(ezb_extpanid_t *value) { value->u64 = 0; }
int ezb_nwk_get_panid() { return 1; }
int ezb_nwk_get_current_channel() { return 25; }
uint16_t ezb_nwk_get_short_address() { return 2; }
void esp_zigbee_factory_reset() { ++resets; }
int ezb_zdo_nwk_mgmt_leave_req(ezb_zdo_nwk_mgmt_leave_req_t *req) {
  assert(req->field.rejoin && !req->field.remove_children);
  ++leave_requests;
  return sdk_result;
}
template <typename... Args> void log(Args...) {}
#define ESP_LOGI log
#define ESP_LOGW log
#define ESP_LOGD log
// Diagnostic trace hooks used by the firmware; recorded here so the test can check them.
std::vector<std::pair<uint16_t, uint16_t>> trace;
static void zb_trace_add(uint16_t signal, uint16_t status) { trace.emplace_back(signal, status); }
static constexpr uint16_t ZB_TRACE_FACTORY_RESET = 0xFF01;
static constexpr uint16_t ZB_TRACE_COMMISSION = 0xFF02;
#if __has_include("zigbee_leave_policy.h")
#include "zigbee_leave_policy.h"
using namespace esphome::zigbee;
#endif

class ZigbeeComponent {
 public:
  static bool app_signal_handler(const ezb_app_signal_t *);
  void schedule_commissioning_(ezb_bdb_comm_mode_mask_t, uint32_t);
  void retry_commissioning_();
  void mark_joined_();
  void enable_loop_soon_any_context() {}
  std::atomic<bool> started_{false}, joined_{false}, join_pending_{false}, factory_new_{false};
  ezb_bdb_comm_mode_mask_t commissioning_mode_{EZB_BDB_MODE_INITIALIZATION};
  uint32_t next_commissioning_ms_{0};
  uint8_t aborted_joins_{0};
};
ZigbeeComponent *global_zigbee;
static const char *const TAG = "zigbee";
static constexpr uint32_t COMMISSIONING_RETRY_MS = 5000;
static constexpr uint32_t COMMISSIONING_TIMEOUT_MS = 30000;

// The code under test is extracted from the firmware's zigbee_esp32.cpp by run-zigbee-rejoin-test.sh,
// so this test always runs what gets flashed instead of a hand-made copy.
#include "zigbee_handler.inc"

template <typename T> void signal(ezb_app_signal_type_t type, const T &value) {
  const ezb_app_signal_t signal{type, &value};
  assert(ZigbeeComponent::app_signal_handler(&signal));
}
int main() {
  ZigbeeComponent device;
  global_zigbee = &device;
  auto poll = [&](uint32_t elapsed = 0) { now_ms += elapsed; global_zigbee->retry_commissioning_(); };
  ezb_bdb_comm_status_t success = EZB_BDB_STATUS_SUCCESS, no_network = 3;
  auto parent_lost = ezb_nwk_signal_network_status_params_t{EZB_NWK_NETWORK_STATUS_PARENT_LINK_FAILURE};
  auto leave_rejoin = ezb_zdo_signal_leave_params_t{1};

  poll();
  assert(requests.empty());
  signal(EZB_ZDO_SIGNAL_SKIP_STARTUP, success);
  poll();
  assert(requests == std::vector<ezb_bdb_comm_mode_mask_t>{EZB_BDB_MODE_INITIALIZATION});
  signal(EZB_BDB_SIGNAL_DEVICE_REBOOT, no_network);
  poll(4999);
  assert(requests.size() == 1);
  poll(1);
  assert(requests.size() == 2);
  sdk_result = 1;
  poll(30000);
  assert(requests.size() == 3);
  sdk_result = 0;
  poll(30000);
  assert(requests.size() == 4);
  sdk_joined = true;
  signal(EZB_BDB_SIGNAL_DEVICE_REBOOT, success);
  poll(60000);
  assert(device.joined_ && device.join_pending_ && requests.size() == 4);

  signal(EZB_NWK_SIGNAL_NETWORK_STATUS, parent_lost);
  signal(EZB_NWK_SIGNAL_NETWORK_STATUS, parent_lost);
  assert(!device.joined_ && !device.join_pending_ && leave_requests == 1);
  // A missing leave signal can no longer stop retries.
  poll(29999);
  assert(requests.size() == 4);
  poll(1);
  assert(requests.size() == 5 && requests.back() == EZB_BDB_MODE_INITIALIZATION);
  sdk_joined = false;
  signal(EZB_ZDO_SIGNAL_LEAVE, leave_rejoin);
  lock_available = false;
  poll();
  assert(requests.size() == 5);
  lock_available = true;
  poll(1000);
  assert(requests.size() == 6 && requests.back() == EZB_BDB_MODE_INITIALIZATION);
  signal(EZB_BDB_SIGNAL_DEVICE_REBOOT, success);
  poll(5000);
  assert(requests.size() == 7 && !device.joined_);

  factory_new = true;
  signal(EZB_BDB_SIGNAL_DEVICE_FIRST_START, success);
  poll();
  assert(requests.size() == 8 && requests.back() == EZB_BDB_MODE_NETWORK_STEERING);
  now_ms = UINT32_MAX - 1000;
  signal(EZB_BDB_SIGNAL_STEERING, no_network);
  poll(4999);
  assert(requests.size() == 8);
  poll(1);
  assert(requests.size() == 9 && requests.back() == EZB_BDB_MODE_NETWORK_STEERING);
  signal(EZB_BDB_SIGNAL_STEERING, success);
  poll(60000);
  assert(device.joined_ && requests.size() == 9);
  signal(EZB_ZDO_SIGNAL_LEAVE, ezb_zdo_signal_leave_params_t{EZB_ZDO_LEAVE_TYPE_RESET});
  assert(resets == 1);

  const auto leave_reset = ezb_zdo_signal_leave_params_t{EZB_ZDO_LEAVE_TYPE_RESET};
  const ezb_bdb_comm_status_t tclk_failure = 10;  // EZB_BDB_STATUS_TCLK_EX_FAILURE
  auto boot_factory_new = [&](ZigbeeComponent &fresh) {
    global_zigbee = &fresh;
    requests.clear();
    trace.clear();
    resets = 0;
    factory_new = true;
    sdk_joined = false;
    now_ms = 100000;
    signal(EZB_ZDO_SIGNAL_SKIP_STARTUP, success);
    poll();
    signal(EZB_BDB_SIGNAL_DEVICE_FIRST_START, success);
    poll();
    assert(requests.back() == EZB_BDB_MODE_NETWORK_STEERING);
  };

  // 13:50 case: a factory-new device associates, then the stack aborts the join (failed TC link key exchange or no
  // network key in time). esp-zigbee-lib 2.0.4 then leaves on its own WITHOUT rejoin and only afterwards reports the
  // STEERING failure. Nothing was stored yet, so this must not wipe and reboot; it must retry pairing.
  {
    ZigbeeComponent fresh;
    boot_factory_new(fresh);
    for (int attempt = 1; attempt <= 2; attempt++) {
      auto before = requests.size();
      signal(EZB_ZDO_SIGNAL_LEAVE, leave_reset);
      assert(resets == 0);
      signal(EZB_BDB_SIGNAL_STEERING, tclk_failure);
      poll(4999);
      assert(requests.size() == before);
      poll(1);
      assert(requests.size() == before + 1 && requests.back() == EZB_BDB_MODE_NETWORK_STEERING);
    }
    // The third aborted join in a row falls back to the old full reset, in case the stack state is the problem.
    signal(EZB_ZDO_SIGNAL_LEAVE, leave_reset);
    assert(resets == 1);
    assert(!trace.empty() && trace.back().first == ZB_TRACE_FACTORY_RESET);
  }

  // A successful join clears the count, and a removal from the coordinator (leave without rejoin) still resets.
  {
    ZigbeeComponent fresh;
    boot_factory_new(fresh);
    signal(EZB_ZDO_SIGNAL_LEAVE, leave_reset);
    signal(EZB_BDB_SIGNAL_STEERING, tclk_failure);
    poll(5000);
    signal(EZB_BDB_SIGNAL_STEERING, success);
    assert(fresh.joined_ && fresh.aborted_joins_ == 0 && resets == 0);
    signal(EZB_ZDO_SIGNAL_LEAVE, leave_reset);
    assert(resets == 1);
  }

  // A device with a saved network that is still rejoining after a reboot keeps the old behaviour: reset.
  {
    ZigbeeComponent fresh;
    global_zigbee = &fresh;
    requests.clear();
    resets = 0;
    factory_new = false;
    sdk_joined = false;
    signal(EZB_ZDO_SIGNAL_SKIP_STARTUP, success);
    poll();
    signal(EZB_BDB_SIGNAL_DEVICE_REBOOT, no_network);
    signal(EZB_ZDO_SIGNAL_LEAVE, leave_reset);
    assert(resets == 1);
  }

  std::cout << "Zigbee commissioning and rejoin scenarios passed\n";
}
