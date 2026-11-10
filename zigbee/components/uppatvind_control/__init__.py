import esphome.codegen as cg
from esphome.components.esp32 import include_builtin_idf_component
import esphome.config_validation as cv
from esphome.components import sensor,fan,zigbee
from esphome.const import CONF_ID
from esphome.components.zigbee.const import ZigbeeComponent,ZigbeeAttribute
DEPENDENCIES=['zigbee','wifi','sensor']
AUTO_LOAD=['fan']
ns=cg.esphome_ns.namespace('uppatvind_control');Control=ns.class_('Control',cg.Component,fan.Fan)
CONFIG_SCHEMA=cv.Schema({cv.GenerateID():cv.declare_id(Control),cv.Required('zigbee_id'):cv.use_id(ZigbeeComponent),cv.Required('led_id'):cv.use_id(sensor.Sensor),cv.GenerateID('mode_attribute'):cv.declare_id(ZigbeeAttribute),cv.Optional('sleep_percent'):sensor.sensor_schema(unit_of_measurement='%',accuracy_decimals=1),cv.Optional('pulse_period'):sensor.sensor_schema(unit_of_measurement='µs',accuracy_decimals=0)}).extend(cv.COMPONENT_SCHEMA).extend(fan.fan_schema(Control))
async def to_code(c):
 include_builtin_idf_component("esp_driver_rmt")
 v=cg.new_Pvariable(c[CONF_ID]);await cg.register_component(v,c);await fan.register_fan(v,c)
 z=await cg.get_variable(c['zigbee_id']);l=await cg.get_variable(c['led_id'])
 cg.add(z.create_default_cluster(1,0x0301));cg.add(z.add_cluster(1,0x0202,1))
 a=cg.new_Pvariable(c['mode_attribute'],z,1,0x0202,1,0,0x30,1,0);await cg.register_component(a,{})
 cg.add(a.add_attr(cg.TemplateArguments(cg.uint8),0))
 cg.add(z.add_attr(cg.TemplateArguments(cg.uint8),1,0x0202,1,1,0,0))
 cg.add(v.set_devices(z,l,a))
 for key in ['sleep_percent','pulse_period']:
  if key in c:
   s=await sensor.new_sensor(c[key]);cg.add(getattr(v,'set_'+key)(s))
