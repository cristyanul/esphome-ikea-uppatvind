import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import fan, sensor
from esphome.components.esp32 import include_builtin_idf_component
from esphome.components.zigbee.const import ZigbeeAttribute, ZigbeeComponent
from esphome.const import CONF_ID

DEPENDENCIES = ["zigbee", "wifi", "sensor"]
AUTO_LOAD = ["fan"]
ns = cg.esphome_ns.namespace("uppatvind_control")
Control = ns.class_("Control", cg.Component, fan.Fan)


def validate_distinct_pins(config):
    if config["button_pin"] == config["feedback_pin"]:
        raise cv.Invalid("button_pin and feedback_pin must use different GPIOs")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema({
        cv.GenerateID(): cv.declare_id(Control),
        cv.Required("zigbee_id"): cv.use_id(ZigbeeComponent),
        cv.Required("led_id"): cv.use_id(sensor.Sensor),
        cv.GenerateID("mode_attribute"): cv.declare_id(ZigbeeAttribute),
        cv.Optional("button_pin", default=0): pins.internal_gpio_output_pin_number,
        cv.Optional("feedback_pin", default=1): pins.internal_gpio_input_pin_number,
        cv.Optional("boot_maintenance_seconds", default=120): cv.int_range(min=1, max=86400),
        cv.Optional("maintenance_seconds", default=600): cv.int_range(min=1, max=86400),
        cv.Optional("feedback_interval_ms", default=2000): cv.int_range(min=1000, max=60000),
        cv.Optional("sleep_percent"): sensor.sensor_schema(unit_of_measurement="%", accuracy_decimals=1),
        cv.Optional("pulse_period"): sensor.sensor_schema(unit_of_measurement="µs", accuracy_decimals=0),
    }).extend(cv.COMPONENT_SCHEMA).extend(fan.fan_schema(Control)),
    validate_distinct_pins,
)


async def to_code(config):
    include_builtin_idf_component("esp_driver_rmt")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await fan.register_fan(var, config)
    for key in ("button_pin", "feedback_pin", "boot_maintenance_seconds",
                "maintenance_seconds", "feedback_interval_ms"):
        cg.add(getattr(var, "set_" + key)(config[key]))
    zb = await cg.get_variable(config["zigbee_id"])
    led = await cg.get_variable(config["led_id"])
    cg.add(zb.create_default_cluster(1, 0x0301))
    cg.add(zb.add_cluster(1, 0x0202, 1))
    attr = cg.new_Pvariable(config["mode_attribute"], zb, 1, 0x0202, 1, 0, 0x30, 1, 0)
    await cg.register_component(attr, {})
    cg.add(attr.add_attr(cg.TemplateArguments(cg.uint8), 0))
    cg.add(zb.add_attr(cg.TemplateArguments(cg.uint8), 1, 0x0202, 1, 1, 0, 0))
    cg.add(var.set_devices(zb, led, attr))
    for key in ("sleep_percent", "pulse_period"):
        if key in config:
            entity = await sensor.new_sensor(config[key])
            cg.add(getattr(var, "set_" + key)(entity))
