#pragma once
#include "esphome/core/component.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/components/json/json_util.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_flash.h"
#include "esp_flash_encrypt.h"
#include "esp_heap_caps.h"
#include <memory>
namespace esphome { namespace migration_probe {
class MigrationProbe : public Component, public AsyncWebHandler {
 public:
  void set_key(const std::string &key) { key_=key; }
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  void setup() override { web_server_base::global_web_server_base->add_handler(this); }
  bool canHandle(AsyncWebServerRequest *r) const override { char buf[AsyncWebServerRequest::URL_BUF_SIZE];auto url=r->url_to(buf);return r->method()==HTTP_GET && (url=="/migration/status" || url=="/migration/flash"); }
  void handleRequest(AsyncWebServerRequest *r) override {
    auto key=r->get_header("X-Migration-Key");
    if (!key.has_value() || key.value()!=key_) { r->send(403,"text/plain","Forbidden");return; }
    char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];if (r->url_to(url_buf)=="/migration/status") {
      std::string body=json::build_json([](JsonObject root) {
        uint32_t size=0;esp_flash_get_size(nullptr,&size);
        const esp_partition_t *running=esp_ota_get_running_partition();
        const esp_partition_t *boot=esp_ota_get_boot_partition();
        root["flash_size"]=size;root["running"]=running?running->label:"";root["boot"]=boot?boot->label:"";
        root["build_date"]=esp_app_get_description()->date;root["build_time"]=esp_app_get_description()->time;
        root["flash_encrypted"]=esp_flash_encryption_enabled();root["free_heap"]=esp_get_free_heap_size();
        auto arr=root["partitions"].to<JsonArray>();
        auto iterator=esp_partition_find(ESP_PARTITION_TYPE_ANY,ESP_PARTITION_SUBTYPE_ANY,nullptr);
        for (;iterator!=nullptr;iterator=esp_partition_next(iterator)) {
          auto p=esp_partition_get(iterator);auto obj=arr.add<JsonObject>();
          obj["label"]=p->label;obj["type"]=p->type;obj["subtype"]=p->subtype;obj["address"]=p->address;obj["size"]=p->size;
        }
      });
      r->send(200,"application/json",body.c_str());return;
    }
    auto os=r->arg("offset"),ls=r->arg("length");char *oe=nullptr,*le=nullptr;
    unsigned long offset=strtoul(os.c_str(),&oe,10),length=strtoul(ls.c_str(),&le,10);uint32_t flash_size=0;
    esp_flash_get_size(nullptr,&flash_size);
    if(os.empty()||ls.empty()||*oe||*le||length==0||length>65536||offset>flash_size||length>flash_size-offset) {r->send(400,"text/plain","Invalid range");return;}
    auto buffer=std::unique_ptr<uint8_t[]>(new(std::nothrow) uint8_t[4096]);
    if(!buffer){r->send(503,"text/plain","No memory");return;}
    httpd_req_t *req=*r;httpd_resp_set_type(req,"application/octet-stream");httpd_resp_set_hdr(req,"Cache-Control","no-store");
    while(length) {
      size_t n=length>4096?4096:length;
      if(esp_flash_read(nullptr,buffer.get(),offset,n)!=ESP_OK)break;
      if(httpd_resp_send_chunk(req,reinterpret_cast<char*>(buffer.get()),n)!=ESP_OK)return;
      offset+=n;length-=n;vTaskDelay(1);
    }
    httpd_resp_send_chunk(req,nullptr,0);
  }
 protected:std::string key_;
};
}}
