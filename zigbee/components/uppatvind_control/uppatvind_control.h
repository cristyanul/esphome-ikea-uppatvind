#pragma once
#include "esphome/core/application.h"
#include "esphome/core/component.h"
#include "esphome/components/zigbee/zigbee_esp32.h"
#include "esphome/components/zigbee/zigbee_attribute_esp32.h"
#include "esphome/components/fan/fan.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/wifi/wifi_component.h"
#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include <atomic>
namespace esphome::uppatvind_control {
class Control : public Component, public fan::Fan {
 public:
 void set_button_pin(uint8_t pin){button_pin_=static_cast<gpio_num_t>(pin);}
 void set_feedback_pin(uint8_t pin){feedback_pin_=static_cast<gpio_num_t>(pin);}
 void set_boot_maintenance_seconds(uint32_t seconds){boot_maintenance_ms_=seconds*1000U;}
 void set_maintenance_seconds(uint32_t seconds){maintenance_ms_=seconds*1000U;}
 void set_feedback_interval_ms(uint32_t ms){feedback_interval_ms_=ms;}
 void set_devices(zigbee::ZigbeeComponent*z,sensor::Sensor*l,zigbee::ZigbeeAttribute*a) {
  zb_=z;led_=l;mode_=a;
  a->add_on_value_callback([this](ezb_zcl_attribute_t attribute){auto value=*static_cast<uint8_t*>(attribute.data.value);if(value>3)return;request_(value);});
  z->add_on_start_callback([this](){esp_zigbee_lock_acquire(portMAX_DELAY);ezb_nwk_set_rx_on_when_idle(false);ezb_nwk_set_keepalive_interval(1000);ezb_nwk_set_fast_poll_interval(100);esp_zigbee_lock_release();});
 }
 void set_sleep_percent(sensor::Sensor*s){sleep_percent_=s;}
 void set_pulse_period(sensor::Sensor*s){pulse_period_=s;}
 float get_setup_priority()const override{return setup_priority::DATA;}
 fan::FanTraits get_traits()override{return fan::FanTraits(false,true,false,3);}
 void setup()override{
  gpio_set_level(button_pin_,1);gpio_config_t button_pin={};button_pin.pin_bit_mask=1ULL<<static_cast<unsigned>(button_pin_);button_pin.mode=GPIO_MODE_INPUT_OUTPUT_OD;button_pin.intr_type=GPIO_INTR_DISABLE;gpio_config(&button_pin);gpio_sleep_sel_dis(button_pin_);gpio_set_level(button_pin_,1);
  esp_pm_config_t config={.max_freq_mhz=160,.min_freq_mhz=40,.light_sleep_enable=true};pm_ok_=esp_pm_configure(&config)==ESP_OK;
  esp_pm_sleep_cbs_register_config_t cb={};cb.exit_cb=sleep_exit_;cb.exit_cb_user_arg=this;pm_callbacks_ok_=esp_pm_light_sleep_register_cbs(&cb)==ESP_OK;
  esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP,0,"led_sample",&sample_lock_);
  esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"capture_cpu",&capture_cpu_lock_);
  esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP,0,"button_pulse",&button_lock_);
  rmt_rx_channel_config_t rx={};rx.gpio_num=feedback_pin_;rx.clk_src=RMT_CLK_SRC_DEFAULT;rx.resolution_hz=1000000;rx.mem_block_symbols=48;
  auto rx_err=rmt_new_rx_channel(&rx,&rx_channel_);if(rx_err!=ESP_OK){ESP_LOGE("uppatvind","RMT setup failed: %s",esp_err_to_name(rx_err));mark_failed();return;}
  rmt_rx_event_callbacks_t callbacks={};callbacks.on_recv_done=rmt_done_;rmt_rx_register_event_callbacks(rx_channel_,&callbacks,this);
  set_interval("sample",feedback_interval_ms_,[this](){sample_();});set_timeout("first_sample",200,[this](){sample_();});
  set_interval("power",1000,[this](){power_tick_();});
  set_interval("stats",60000,[this](){auto now=esp_timer_get_time();auto elapsed=now-last_stats_;auto slept=sleep_us_.load();if(sleep_percent_)sleep_percent_->publish_state(elapsed?100.0f*(slept-last_sleep_)/elapsed:0);last_sleep_=slept;last_stats_=now;ESP_LOGI("uppatvind","Sleep entries=%lu; PM=%d callbacks=%d Zigbee=%d WiFi=%d",(unsigned long)sleep_count_.load(),pm_ok_,pm_callbacks_ok_,zb_->is_joined(),wifi::global_wifi_component->is_disabled()?0:1);});
  last_stats_=esp_timer_get_time();maintenance_until_=millis()+boot_maintenance_ms_;ready_=true;
 }
 void set_low_power(bool v){low_power_=v;if(ready_)power_tick_();}
 void set_maintenance(bool v){maintenance_until_=v?millis()+maintenance_ms_:0;if(ready_)power_tick_();}
 bool joined()const{return zb_&&zb_->is_joined();}
 bool low_power()const{return low_power_;}
 bool maintenance()const{return maintenance_until_&&int32_t(maintenance_until_-millis())>0;}
 int target()const{return target_;}
 int attempts()const{return attempts_;}
 int feedback()const{return last_level_;}
 uint32_t valid_edges()const{return last_valid_;}
 uint32_t pulse_period()const{return last_period_;}
 int rx_on_idle(){if(!zb_->is_started()||!esp_zigbee_lock_acquire(10/portTICK_PERIOD_MS))return -1;bool rx=ezb_nwk_get_rx_on_when_idle();esp_zigbee_lock_release();return rx;}
 bool pm_ok()const{return pm_ok_;}
 uint32_t sleep_count()const{return sleep_count_.load();}
 uint64_t sleep_us()const{return sleep_us_.load();}
 protected:
 // Standard ZCL Report Attributes, serialized independently against zigpy's encoder.
 void report_mode_(uint8_t level){
  if(!joined()||!esp_zigbee_lock_acquire(10/portTICK_PERIOD_MS))return;
  report_frame_[0]=0x18;report_frame_[1]=report_seq_++;report_frame_[2]=0x0A;report_frame_[3]=0;report_frame_[4]=0;report_frame_[5]=0x30;report_frame_[6]=level;
  ezb_apsde_data_req_t req={};req.dst_address.addr_mode=EZB_ADDR_MODE_SHORT;req.dst_address.u.short_addr=0x0000;req.src_endpoint=1;req.dst_endpoint=1;req.cluster_id=0x0202;req.profile_id=0x0104;req.radius=30;req.tx_options=EZB_APSDE_TX_OPT_ACK_TX;req.asdu_length=sizeof(report_frame_);req.asdu=report_frame_;
  auto err=ezb_apsde_data_request(&req);esp_zigbee_lock_release();if(err==EZB_ERR_NONE){reported_level_=level;last_mode_report_=millis();ESP_LOGI("uppatvind","Reported physical fan level %u",level);}else ESP_LOGW("uppatvind","Fan report failed: %d",static_cast<int>(err));
 }
 void control(const fan::FanCall&call)override {int level=call.get_speed().value_or(speed>0?speed:1);if(call.get_state().has_value()&&!call.get_state().value())level=0;request_(level);}
 void request_(int level){if(level<0||level>3)return;ESP_LOGI("uppatvind","Requested level %d",level);target_=level;attempts_=0;sample_();}
 void adjust_(){if(target_<0||last_level_<0||target_==last_level_||pressing_||millis()-last_press_<2500)return;if(attempts_>=8){ESP_LOGE("uppatvind","Target not reached after eight presses; stopped");target_=-1;return;}attempts_++;ESP_LOGI("uppatvind","Button pulse %d: feedback=%d target=%d",attempts_,last_level_,target_);pressing_=true;last_press_=millis();if(button_lock_)esp_pm_lock_acquire(button_lock_);gpio_set_level(button_pin_,0);ESP_LOGI("uppatvind","Button line low=%d",gpio_get_level(button_pin_));set_timeout("release_button",100,[this](){gpio_set_level(button_pin_,1);ESP_LOGI("uppatvind","Button released line=%d",gpio_get_level(button_pin_));pressing_=false;if(button_lock_)esp_pm_lock_release(button_lock_);});}
 static esp_err_t sleep_exit_(int64_t us,void*arg){auto*s=static_cast<Control*>(arg);s->sleep_us_.fetch_add(us);s->sleep_count_.fetch_add(1);return ESP_OK;}
 static bool rmt_done_(rmt_channel_handle_t,const rmt_rx_done_event_data_t*data,void*arg){auto*s=static_cast<Control*>(arg);for(size_t i=0;i<data->num_symbols;i++){auto symbol=data->received_symbols[i];uint32_t high=symbol.level0?symbol.duration0:(symbol.level1?symbol.duration1:0);uint32_t period=symbol.duration0+symbol.duration1;if(period>0&&period<2000)s->period_=period;if(high>0&&high<500){s->pulses_++;s->width_=high;if(high>=10&&high<=60)s->votes_[1]++;else if(high>=80&&high<=150)s->votes_[2]++;else if(high>=250&&high<=450)s->votes_[3]++;}}return false;}
 void finish_sample_(){rmt_disable(rx_channel_);int level=0;uint32_t best=0;for(int i=1;i<=3;i++){if(votes_[i]>best){best=votes_[i];level=i;}}last_valid_=best;last_period_=period_;if(!best&&pulses_){ESP_LOGW("uppatvind","No valid PWM edges in sample; holding feedback");sampling_=false;if(sample_lock_)esp_pm_lock_release(sample_lock_);if(capture_cpu_lock_)esp_pm_lock_release(capture_cpu_lock_);return;}if(!best){if(++empty_samples_<3){sampling_=false;if(sample_lock_)esp_pm_lock_release(sample_lock_);if(capture_cpu_lock_)esp_pm_lock_release(capture_cpu_lock_);return;}}else empty_samples_=0;
  if(pulse_period_&&period_)pulse_period_->publish_state(period_);led_->publish_state(level);if(last_level_!=level)ESP_LOGI("uppatvind","Feedback level %d (votes %lu/%lu/%lu)",level,(unsigned long)votes_[1],(unsigned long)votes_[2],(unsigned long)votes_[3]);last_level_=level;if(level==target_)target_=-1;if(reported_level_!=level||millis()-last_mode_report_>300000){mode_->set_attr<uint8_t>(level);report_mode_(level);}if(state!=(level>0)||speed!=level){state=level>0;speed=level;publish_state();}adjust_();sampling_=false;if(sample_lock_)esp_pm_lock_release(sample_lock_);if(capture_cpu_lock_)esp_pm_lock_release(capture_cpu_lock_);
 }
 void sample_(){if(sampling_)return;sampling_=true;rise_=0;last_rise_=0;width_=0;period_=0;pulses_=0;for(int i=0;i<4;i++)votes_[i]=0;if(sample_lock_)esp_pm_lock_acquire(sample_lock_);if(capture_cpu_lock_)esp_pm_lock_acquire(capture_cpu_lock_);rmt_enable(rx_channel_);rmt_receive_config_t cfg={};cfg.signal_range_min_ns=1000;cfg.signal_range_max_ns=2000000;cfg.flags.en_partial_rx=true;auto receive_err=rmt_receive(rx_channel_,symbols_,sizeof(symbols_),&cfg);if(receive_err!=ESP_OK){ESP_LOGE("uppatvind","RMT receive failed: %s",esp_err_to_name(receive_err));rmt_disable(rx_channel_);sampling_=false;if(sample_lock_)esp_pm_lock_release(sample_lock_);if(capture_cpu_lock_)esp_pm_lock_release(capture_cpu_lock_);mark_failed();return;}set_timeout("sample_end",60,[this](){finish_sample_();});}
 void power_tick_(){bool want_wifi=!low_power_||!joined()||maintenance()||is_failed()||!pm_ok_||!pm_callbacks_ok_||last_level_<0;if(want_wifi){App.set_loop_interval(16);if(wifi::global_wifi_component->is_disabled())wifi::global_wifi_component->enable();}else{App.set_loop_interval(1000);if(!wifi::global_wifi_component->is_disabled())wifi::global_wifi_component->disable();}}
 gpio_num_t button_pin_{GPIO_NUM_0},feedback_pin_{GPIO_NUM_1};
 uint32_t boot_maintenance_ms_{120000},maintenance_ms_{600000},feedback_interval_ms_{2000};
 zigbee::ZigbeeComponent*zb_{};zigbee::ZigbeeAttribute*mode_{};sensor::Sensor*led_{},*sleep_percent_{},*pulse_period_{};
 rmt_channel_handle_t rx_channel_{};rmt_symbol_word_t symbols_[64]{};
 esp_pm_lock_handle_t sample_lock_{},capture_cpu_lock_{},button_lock_{};uint8_t report_frame_[7]{},report_seq_{};int reported_level_{-1};uint32_t last_mode_report_{};int target_{-1},last_level_{-1},attempts_{0};bool pressing_{false};uint32_t last_press_{0};bool ready_{false};bool sampling_{false},low_power_{false},pm_ok_{false},pm_callbacks_ok_{false};uint32_t maintenance_until_{};volatile uint32_t rise_{},last_rise_{},width_{},period_{},pulses_{},votes_[4]{};uint32_t last_valid_{},last_period_{};uint8_t empty_samples_{};
 std::atomic<uint64_t>sleep_us_{0};std::atomic<uint32_t>sleep_count_{0};int64_t last_stats_{0};uint64_t last_sleep_{0};
};
}
