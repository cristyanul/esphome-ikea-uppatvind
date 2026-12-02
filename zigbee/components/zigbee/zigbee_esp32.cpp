#include "esphome/core/defines.h"
#ifdef USE_ESP32
#ifdef USE_ZIGBEE

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include <algorithm>
#include <cstring>
#include "zigbee_attribute_esp32.h"
#include "zigbee_esp32.h"
#include "zigbee_leave_policy.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"
#include "zigbee_helpers_esp32.h"
#ifdef USE_WIFI
#include "esp_coexist.h"
#endif

namespace esphome::zigbee {

static const char *const TAG = "zigbee";
static constexpr uint32_t COMMISSIONING_RETRY_MS = 5000;
static constexpr uint32_t COMMISSIONING_TIMEOUT_MS = 30000;

static ZigbeeComponent *global_zigbee = nullptr;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// Diagnostics: the last Zigbee signals survive a software reset (RTC memory, not flash), so the boot after an
// unexpected reboot or wipe can log what led to it. Writers hold the Zigbee lock or run in the Zigbee task.
static constexpr uint32_t ZB_TRACE_MAGIC = 0x5A42D1A7;
static constexpr uint32_t ZB_TRACE_LEN = 32;
struct ZbTraceEntry {
  uint32_t ms;
  uint16_t signal;
  uint16_t status;
};
RTC_NOINIT_ATTR static uint32_t zb_trace_magic;     // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
RTC_NOINIT_ATTR static uint32_t zb_trace_next;      // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
RTC_NOINIT_ATTR static ZbTraceEntry zb_trace[ZB_TRACE_LEN];  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static ZbTraceEntry zb_trace_previous[ZB_TRACE_LEN];  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static uint32_t zb_trace_previous_next = 0;           // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
// Pseudo signal ids in the trace.
static constexpr uint16_t ZB_TRACE_FACTORY_RESET = 0xFF01;
static constexpr uint16_t ZB_TRACE_COMMISSION = 0xFF02;

static void zb_trace_add(uint16_t signal, uint16_t status) {
  if (zb_trace_magic != ZB_TRACE_MAGIC) {
    zb_trace_magic = ZB_TRACE_MAGIC;
    zb_trace_next = 0;
  }
  zb_trace[zb_trace_next % ZB_TRACE_LEN] = {millis(), signal, status};
  zb_trace_next++;
}

static void zb_trace_dump_previous() {
  ESP_LOGI(TAG, "Reset reason %d, Zigbee signals before this boot: %lu", static_cast<int>(esp_reset_reason()),
           static_cast<unsigned long>(zb_trace_previous_next));
  uint32_t count = std::min<uint32_t>(zb_trace_previous_next, ZB_TRACE_LEN);
  for (uint32_t i = zb_trace_previous_next - count; i < zb_trace_previous_next; i++) {
    const auto &e = zb_trace_previous[i % ZB_TRACE_LEN];
    ESP_LOGI(TAG, "  #%lu t=%lums signal=0x%04x param=0x%04x", static_cast<unsigned long>(i),
             static_cast<unsigned long>(e.ms), e.signal, e.status);
  }
}

uint8_t *get_zcl_string(const char *str, uint8_t max_size, bool use_max_size) {
  uint8_t str_len = static_cast<uint8_t>(strlen(str));
  uint8_t zcl_str_size = use_max_size ? max_size : std::min(max_size, str_len);
  uint8_t *zcl_str = new uint8_t[zcl_str_size + 1];  // string + length octet
  zcl_str[0] = zcl_str_size;

  // Initialize payload to avoid leaking uninitialized heap contents and clamp copy length
  memset(zcl_str + 1, 0, zcl_str_size);
  uint8_t copy_len = std::min(zcl_str_size, str_len);
  if (copy_len > 0) {
    memcpy(zcl_str + 1, str, copy_len);
  }
  return zcl_str;
}

void ZigbeeComponent::factory_reset() {
  esp_zigbee_lock_acquire(portMAX_DELAY);
  if (this->joined_) {
    // send leave request and trigger EZB_ZDO_SIGNAL_LEAVE
    ezb_bdb_reset_via_local_action();
  } else {
    esp_zigbee_factory_reset();  // triggers a reboot
  }
  esp_zigbee_lock_release();
}

void ZigbeeComponent::schedule_commissioning_(ezb_bdb_comm_mode_mask_t mode, uint32_t delay_ms) {
  this->commissioning_mode_ = mode;
  this->next_commissioning_ms_ = millis() + delay_ms;
}

void ZigbeeComponent::retry_commissioning_() {
  if (!this->started_ || this->joined_ || !esp_zigbee_lock_acquire(10 / portTICK_PERIOD_MS)) {
    return;
  }
  if (!this->joined_ && static_cast<int32_t>(millis() - this->next_commissioning_ms_) >= 0) {
    auto mode = this->commissioning_mode_;
    // Keep a retry armed even if the SDK never delivers a completion signal.
    this->schedule_commissioning_(mode, COMMISSIONING_TIMEOUT_MS);
    ESP_LOGI(TAG, "Starting Zigbee %s", mode == EZB_BDB_MODE_INITIALIZATION ? "initialization or rejoin" : "pairing");
    zb_trace_add(ZB_TRACE_COMMISSION, mode);
    auto result = ezb_bdb_start_top_level_commissioning(mode);
    if (result != EZB_ERR_NONE) {
      ESP_LOGW(TAG, "Zigbee commissioning request failed (0x%x), will retry", static_cast<unsigned>(result));
    }
  }
  esp_zigbee_lock_release();
}

void ZigbeeComponent::mark_joined_() {
  this->joined_ = true;
  this->join_pending_ = true;
  this->aborted_joins_ = 0;
  this->enable_loop_soon_any_context();
}

bool ZigbeeComponent::app_signal_handler(const ezb_app_signal_t *app_signal) {
  auto &zigbee = *global_zigbee;
  ezb_app_signal_type_t signal_type = ezb_app_signal_get_type(app_signal);
  {
    // Diagnostics: record each signal with the first payload byte of the signals whose payload starts with a status.
    uint16_t param = 0xFFFF;
    switch (signal_type) {
      case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
      case EZB_BDB_SIGNAL_DEVICE_REBOOT:
      case EZB_BDB_SIGNAL_STEERING:
      case EZB_ZDO_SIGNAL_LEAVE:
      case EZB_NWK_SIGNAL_NETWORK_STATUS:
        param = *static_cast<const uint8_t *>(ezb_app_signal_get_params(app_signal));
        break;
      default:
        break;
    }
    zb_trace_add(static_cast<uint16_t>(signal_type), param);
    ESP_LOGI(TAG, "Zigbee signal %s (0x%02x) param=0x%02x", ezb_app_signal_to_string(signal_type),
             static_cast<unsigned>(signal_type), static_cast<unsigned>(param));
  }
  switch (signal_type) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
      ESP_LOGD(TAG, "Zigbee stack initialized");
      global_zigbee->started_ = true;
      global_zigbee->enable_loop_soon_any_context();
      zigbee.schedule_commissioning_(EZB_BDB_MODE_INITIALIZATION, 0);
      break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
      ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *) ezb_app_signal_get_params(app_signal));
      if (status == EZB_BDB_STATUS_SUCCESS) {
        ESP_LOGD(TAG, "Device started up in %sfactory-reset mode", ezb_bdb_is_factory_new() ? "" : "non ");
        if (ezb_bdb_is_factory_new()) {
          zigbee.factory_new_ = true;
          zigbee.schedule_commissioning_(EZB_BDB_MODE_NETWORK_STEERING, 0);
        } else if (ezb_bdb_dev_joined()) {
          ESP_LOGI(TAG, "Rejoined the saved Zigbee network");
          zigbee.mark_joined_();
        } else {
          zigbee.schedule_commissioning_(EZB_BDB_MODE_INITIALIZATION, COMMISSIONING_RETRY_MS);
        }
      } else {
        ESP_LOGW(TAG, "The %s failed with status(0x%02x), please retry", ezb_app_signal_to_string(signal_type), status);
        zigbee.schedule_commissioning_(EZB_BDB_MODE_INITIALIZATION, COMMISSIONING_RETRY_MS);
      }
    } break;
    case EZB_BDB_SIGNAL_STEERING: {
      ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *) ezb_app_signal_get_params(app_signal));
      if (status == EZB_BDB_STATUS_SUCCESS) {
        ezb_extpanid_t extended_pan_id;
        ezb_nwk_get_extended_panid(&extended_pan_id);
        ESP_LOGD(TAG, "Joined network successfully: PAN ID(0x%04hx, EXT: 0x%llx), Channel(%d), Short Address(0x%04hx)",
                 ezb_nwk_get_panid(), extended_pan_id.u64, ezb_nwk_get_current_channel(), ezb_nwk_get_short_address());
        zigbee.mark_joined_();
      } else {
        ESP_LOGW(TAG, "Failed to join Zigbee network (0x%02x), will retry", status);
        zigbee.schedule_commissioning_(EZB_BDB_MODE_NETWORK_STEERING, COMMISSIONING_RETRY_MS);
      }
    } break;
    case EZB_ZDO_SIGNAL_LEAVE: {
      const ezb_zdo_signal_leave_params_t *leave_params =
          (const ezb_zdo_signal_leave_params_t *) ezb_app_signal_get_params(app_signal);
      bool was_joined = zigbee.joined_.exchange(false);
      zigbee.join_pending_ = false;
      switch (leave_action(leave_params->leave_type == EZB_ZDO_LEAVE_TYPE_RESET, was_joined, zigbee.factory_new_,
                           zigbee.aborted_joins_)) {
        case LeaveAction::REJOIN:
          zigbee.schedule_commissioning_(EZB_BDB_MODE_INITIALIZATION, 0);
          break;
        case LeaveAction::RETRY_STEERING:
          // The stack aborted the join of a factory-new device and already dropped that network, so there is
          // nothing to wipe. Its STEERING failure signal follows and re-arms pairing; this covers a missing one.
          zigbee.aborted_joins_++;
          ESP_LOGW(TAG, "Zigbee join aborted by the stack (%u in a row), pairing again without a factory reset",
                   static_cast<unsigned>(zigbee.aborted_joins_));
          zigbee.schedule_commissioning_(EZB_BDB_MODE_NETWORK_STEERING, COMMISSIONING_RETRY_MS);
          break;
        case LeaveAction::FACTORY_RESET:
          ESP_LOGW(TAG, "Left the Zigbee network without rejoin, factory reset");
          zb_trace_add(ZB_TRACE_FACTORY_RESET, leave_params->leave_type);
          esp_zigbee_factory_reset();  // triggers a reboot
          break;
      }
    } break;
    case EZB_NWK_SIGNAL_NETWORK_STATUS: {
      const ezb_nwk_signal_network_status_params_t *network_status_params =
          (const ezb_nwk_signal_network_status_params_t *) ezb_app_signal_get_params(app_signal);
      if (network_status_params->status == EZB_NWK_NETWORK_STATUS_PARENT_LINK_FAILURE) {
        if (!zigbee.joined_.exchange(false)) {
          break;
        }
        zigbee.join_pending_ = false;
        ESP_LOGW(TAG, "Parent link failure, attempting rejoin");
        ezb_zdo_nwk_mgmt_leave_req_t leave_req = {
            .dst_nwk_addr = ezb_nwk_get_short_address(),
            .field =
                {
                    .remove_children = false,
                    .rejoin = true,
                },
        };
        // Normally the leave signal starts the rejoin. Keep a timer in case that signal never arrives.
        zigbee.schedule_commissioning_(EZB_BDB_MODE_INITIALIZATION, COMMISSIONING_TIMEOUT_MS);
        auto result = ezb_zdo_nwk_mgmt_leave_req(&leave_req);
        if (result != EZB_ERR_NONE) {
          ESP_LOGW(TAG, "Zigbee leave-with-rejoin request failed (0x%x)", static_cast<unsigned>(result));
        }
      } else {
        ESP_LOGD(TAG, "Zigbee APP Signal NETWORK_STATUS: 0x%02x", network_status_params->status);
      }
    } break;
    default:
      ESP_LOGD(TAG, "Zigbee APP Signal: %s(type: 0x%02x)", ezb_app_signal_to_string(signal_type), signal_type);
      break;
  }
  return true;
}

void load_zb_event(ZBEvent *event, ezb_zcl_message_info_t info, ezb_zcl_attribute_t attribute) {
  event->load_set_attr_value_event(info, attribute);
}

template<typename... Args> void enqueue_zb_event(Args... args) {
  // Allocate an event from the pool
  ZBEvent *event = global_zigbee->zb_event_pool_.allocate();
  if (event == nullptr) {
    // No events available - queue is full or we're out of memory
    global_zigbee->zb_events_.increment_dropped_count();
    return;
  }

  // Load new event data (replaces previous event)
  load_zb_event(event, args...);

  // Push the event to the queue
  global_zigbee->zb_events_.push(event);
  // Push always succeeds because we're the only producer and the pool ensures we never exceed queue size
  global_zigbee->enable_loop_soon_any_context();
}

// Explicit template instantiations for the friend function
template void enqueue_zb_event(ezb_zcl_message_info_t info, ezb_zcl_attribute_t attribute);

static void zb_attribute_handler(ezb_zcl_set_attr_value_message_t *message) {
  ESP_RETURN_ON_FALSE(message, , TAG, "Empty message");
  ESP_RETURN_ON_FALSE(message->info.status == EZB_ZCL_STATUS_SUCCESS, , TAG, "Received message: error status(%d)",
                      message->info.status);
  ESP_LOGD(TAG, "ZCL SetAttributeValue message for endpoint(%d) cluster(0x%04x) %s with status(0x%02x)",
           message->info.dst_ep, message->info.cluster_id,
           message->info.cluster_role == EZB_ZCL_CLUSTER_SERVER ? "server" : "client", message->info.status);
  enqueue_zb_event(message->info, message->in.attribute);
}

static void zb_action_handler(ezb_zcl_core_action_callback_id_t callback_id, void *message) {
  switch (callback_id) {
    case EZB_ZCL_CORE_SET_ATTR_VALUE_CB_ID:
      zb_attribute_handler((ezb_zcl_set_attr_value_message_t *) message);
      break;
    case EZB_ZCL_CORE_DEFAULT_RSP_CB_ID: {
#ifdef ESPHOME_LOG_HAS_VERBOSE
      ezb_zcl_cmd_default_rsp_message_t *default_rsp = (ezb_zcl_cmd_default_rsp_message_t *) message;
      ESP_LOGV(TAG, "Received ZCL Default Response: 0x%02x", default_rsp->in.status_code);
#endif
    } break;
    default:
      ESP_LOGD(TAG, "Receive Zigbee action(0x%04x) callback", static_cast<unsigned>(callback_id));
      break;
  }
}

void ZigbeeComponent::handle_attribute_(ezb_zcl_message_info_t info, ezb_zcl_attribute_t attribute) {
  auto it = this->attributes_.find({info.dst_ep, info.cluster_id, info.cluster_role, attribute.id});
  if (it != this->attributes_.end()) {
    it->second->on_value(attribute);
  }
}

void ZigbeeComponent::create_default_cluster(uint8_t endpoint_id, uint16_t device_id) {
  ezb_af_ep_desc_t ep_desc =
      esphome_zb_zha_default_ep_desc_create(endpoint_id, device_id, this->basic_cluster_data_.power_source);
  if (ezb_af_device_add_endpoint_desc(this->dev_desc_, ep_desc) != EZB_ERR_NONE) {
    ESP_LOGE(TAG, "Could not create endpoint %u", endpoint_id);
  }
  // Add basic cluster
  this->update_basic_cluster_(ep_desc);
  // Add identify cluster if not already present
  this->add_cluster(endpoint_id, EZB_ZCL_CLUSTER_ID_IDENTIFY, EZB_ZCL_CLUSTER_SERVER);
}

void ZigbeeComponent::add_cluster(uint8_t endpoint_id, uint16_t cluster_id, uint8_t role) {
  if (cluster_id == EZB_ZCL_CLUSTER_ID_BASIC) {
    return;
  }
  ezb_af_ep_desc_t ep_desc = ezb_af_device_get_endpoint_desc(this->dev_desc_, endpoint_id);
  if (ep_desc == NULL) {
    ESP_LOGE(TAG, "Endpoint %u does not exist, cannot add cluster 0x%04X", endpoint_id, cluster_id);
    return;
  }
  esphome_zb_add_or_update_cluster(cluster_id, ep_desc, role);
  ESP_LOGD(TAG, "Endpoint %u: Added cluster 0x%04X with role %u", endpoint_id, cluster_id, role);
}

void ZigbeeComponent::set_basic_cluster(const char *model, const char *manufacturer, uint8_t power_source) {
  char date_buf[16];
  time_t time_val = App.get_build_time();
  struct tm *timeinfo = localtime(&time_val);
  strftime(date_buf, sizeof(date_buf), "%Y%m%d %H%M%S", timeinfo);
  this->basic_cluster_data_ = {
      .model = get_zcl_string(model, 31),
      .manufacturer = get_zcl_string(manufacturer, 31),
      .date = get_zcl_string(date_buf, 15),
      .power_source = power_source,
  };
}

void ZigbeeComponent::update_basic_cluster_(ezb_af_ep_desc_t ep_desc) {
  ezb_zcl_cluster_desc_t cluster_desc =
      ezb_af_endpoint_get_cluster_desc(ep_desc, EZB_ZCL_CLUSTER_ID_BASIC, EZB_ZCL_CLUSTER_SERVER);
  if (cluster_desc == NULL) {
    ezb_zcl_basic_cluster_config_t basic_cluster_cfg = {
        .zcl_version = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = this->basic_cluster_data_.power_source,
    };
    cluster_desc = ezb_zcl_basic_create_cluster_desc(&basic_cluster_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_af_endpoint_add_cluster_desc(ep_desc, cluster_desc);
  }
  ezb_zcl_basic_cluster_desc_add_attr(cluster_desc, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID,
                                      this->basic_cluster_data_.manufacturer);
  ezb_zcl_basic_cluster_desc_add_attr(cluster_desc, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID,
                                      this->basic_cluster_data_.model);
  ezb_zcl_basic_cluster_desc_add_attr(cluster_desc, EZB_ZCL_ATTR_BASIC_DATE_CODE_ID, this->basic_cluster_data_.date);
}

bool ZigbeeComponent::register_device() {
  if (ezb_af_device_desc_register(this->dev_desc_) != EZB_ERR_NONE) {
    ESP_LOGE(TAG, "Could not register the endpoint list");
    this->mark_failed();
    return false;
  }
  return true;
}

static void ezb_task(void *pv_parameters) {
  if (!global_zigbee->register_device()) {
    vTaskDelete(NULL);
    return;
  }
  if (esp_zigbee_start(false) != ESP_OK) {
    ESP_LOGE(TAG, "Could not setup Zigbee");
    global_zigbee->mark_failed();
    vTaskDelete(NULL);
    return;  // vTaskDelete(NULL) never returns, but keep intent explicit
  }

  // Increase priority to 5 to align with openthread or BLE
  vTaskPrioritySet(NULL, 5);

  esp_zigbee_launch_mainloop();

  esp_zigbee_deinit();

  vTaskDelete(NULL);
}

void ZigbeeComponent::setup() {
  global_zigbee = this;
  // Keep the previous boot's signal trace and log it every minute (Wi-Fi and the API are often off in low power).
  if (zb_trace_magic == ZB_TRACE_MAGIC) {
    zb_trace_previous_next = zb_trace_next;
    memcpy(zb_trace_previous, zb_trace, sizeof(zb_trace_previous));
  }
  zb_trace_magic = ZB_TRACE_MAGIC;
  zb_trace_next = 0;
  this->set_interval("zb_trace_dump", 60000, []() { zb_trace_dump_previous(); });

  esp_zigbee_platform_config_t platform_config = {
      .storage_partition_name = "nvs",
      .radio_config = EZB_DEFAULT_RADIO_CONFIG(),
  };
  esp_zigbee_device_config_t device_config = {
      .device_type = this->device_role_,
      .install_code_policy = false,
  };
#ifdef CONFIG_ZB_ZCZR
  esp_zigbee_zczr_config_s zb_zczr_cfg = {
      .max_children = MAX_CHILDREN,
  };
  device_config.zczr_config = zb_zczr_cfg;
#else
  esp_zigbee_zed_config_s zb_zed_cfg = {
      .ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN,
      .keep_alive = ED_KEEP_ALIVE,
  };
  device_config.zed_config = zb_zed_cfg;
#endif
  esp_zigbee_config_t config = {.device_config = device_config, .platform_config = platform_config};
  if (esp_zigbee_init(&config) != ESP_OK) {
    ESP_LOGE(TAG, "Could not initialize Zigbee");
    this->mark_failed();
    return;
  }

#ifdef USE_WIFI
  if (esp_coex_wifi_i154_enable() != ESP_OK) {
    this->mark_failed();
    return;
  }
#endif

#ifdef CONFIG_ZB_ZCZR
  ezb_bdb_set_router_rejoin_required(true);
#endif

  ezb_aps_secur_enable_distributed_security(false);
  ezb_nwk_set_min_join_lqi(32);
  if (ezb_app_signal_add_handler(ZigbeeComponent::app_signal_handler) != ESP_OK) {
    ESP_LOGE(TAG, "Could not set application signal handler");
    this->mark_failed();
    return;
  }

  ezb_zcl_core_action_handler_register(zb_action_handler);

  if (ezb_bdb_set_primary_channel_set(EZB_PRIMARY_CHANNEL_MASK) != ESP_OK) {
    ESP_LOGE(TAG, "Could not setup Zigbee");
    this->mark_failed();
    return;
  }

  uint8_t power_source = static_cast<uint8_t>(this->is_battery_powered() ? EZB_AF_NODE_POWER_SOURCE_RECHARGEABLE_BATTERY
                                                                         : EZB_AF_NODE_POWER_SOURCE_CONSTANT_POWER);
  ezb_af_node_power_desc_t desc = {
      .current_power_mode = EZB_AF_NODE_POWER_MODE_SYNC_ON_WHEN_IDLE,
      .available_power_sources = power_source,
      .current_power_source = power_source,
      .current_power_source_level = EZB_AF_NODE_POWER_SOURCE_LEVEL_100_PERCENT,
  };
  ezb_af_set_node_power_desc(&desc);

  // Finish zigbee data model
  for (auto &attr_value : this->attr_values_) {
    ezb_zcl_attr_desc_t attr_desc = attr_value.attr_desc;
    void *value_p = &attr_value.value;
    ezb_zcl_attr_desc_set_value(attr_desc, value_p);
  }
  // free memory
  std::vector<AttrValue>().swap(this->attr_values_);

  // Start the Zigbee task with priority 1 to ensure main loop can still run even if Zigbee is busy
  xTaskCreate(ezb_task, "Zigbee_main", 4096, NULL, 1, NULL);
  this->set_interval("zb_commissioning", 1000, [this]() { this->retry_commissioning_(); });
  this->disable_loop();  // loop is only needed for processing events, so disable until we join a network
}

void ZigbeeComponent::loop() {
  // Process all pending events
  ZBEvent *event = this->zb_events_.pop();
  while (event != nullptr) {
    // Handle the event
    switch (event->callback_id_) {
      case EZB_ZCL_CORE_SET_ATTR_VALUE_CB_ID:
        this->handle_attribute_(event->event_.set_attr.info, event->event_.set_attr.attribute);
        break;
      default:
        ESP_LOGW(TAG, "Received event with unhandled callback id: 0x%x", static_cast<unsigned>(event->callback_id_));
        break;
    }

    // Free the event back to the pool
    this->zb_event_pool_.release(event);
    // Get the next event
    event = this->zb_events_.pop();
  }
  // Log dropped events periodically
  uint16_t dropped = this->zb_events_.get_and_reset_dropped_count();
  if (dropped > 0) {
    ESP_LOGW(TAG, "Dropped %u Zigbee events due to buffer overflow", dropped);
  }

  if (!this->start_reported_ && this->started_) {
    this->start_cb_.call();
    this->start_reported_ = true;
  }
  if (this->join_pending_.exchange(false)) {
    this->join_cb_.call(this->factory_new_);
    this->factory_new_ = false;
  }
  this->disable_loop();
}

void ZigbeeComponent::dump_config() {
  if (esp_zigbee_lock_acquire(10 / portTICK_PERIOD_MS)) {
    ESP_LOGCONFIG(TAG,
                  "Zigbee\n"
                  "  Model: %.*s\n"
                  "  Router: %s\n"
                  "  Device is joined to the network: %s\n"
                  "  Current channel: %d\n"
                  "  Short addr: 0x%04X\n"
                  "  Short pan id: 0x%04X",
                  this->basic_cluster_data_.model[0],
                  reinterpret_cast<const char *>(this->basic_cluster_data_.model + 1),
                  YESNO(this->device_role_ == EZB_NWK_DEVICE_TYPE_ROUTER), YESNO(ezb_bdb_dev_joined()),
                  ezb_nwk_get_current_channel(), ezb_nwk_get_short_address(), ezb_nwk_get_panid());
    esp_zigbee_lock_release();
  } else {
    ESP_LOGCONFIG(TAG,
                  "Zigbee\n"
                  "  Model: %.*s\n"
                  "  Router: %s\n",
                  this->basic_cluster_data_.model[0],
                  reinterpret_cast<const char *>(this->basic_cluster_data_.model + 1),
                  YESNO(this->device_role_ == EZB_NWK_DEVICE_TYPE_ROUTER));
  }
}

bool ZigbeeComponent::string_attr_exists_(uint8_t endpoint_id, uint16_t cluster_id, uint8_t role, uint16_t attr_id) {
  ezb_af_ep_desc_t ep_desc = ezb_af_device_get_endpoint_desc(this->dev_desc_, endpoint_id);
  if (ep_desc == NULL) {
    return false;
  }
  ezb_zcl_cluster_desc_t cluster_desc = ezb_af_endpoint_get_cluster_desc(ep_desc, cluster_id, role);
  if (cluster_desc == NULL) {
    return false;
  }
  if (ezb_zcl_cluster_get_attr_desc(cluster_desc, attr_id, EZB_ZCL_STD_MANUF_CODE) == NULL) {
    return false;
  }
  ESP_LOGW(TAG, "Attribute 0x%04X already exists in endpoint %u cluster 0x%04X. Can't add new value", attr_id,
           endpoint_id, cluster_id);
  return true;
}
}  // namespace esphome::zigbee

#endif
#endif
