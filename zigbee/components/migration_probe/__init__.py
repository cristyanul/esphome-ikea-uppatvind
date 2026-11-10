import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
DEPENDENCIES=['web_server']
ns=cg.esphome_ns.namespace('migration_probe')
Probe=ns.class_('MigrationProbe',cg.Component)
CONFIG_SCHEMA=cv.Schema({cv.GenerateID():cv.declare_id(Probe),cv.Required('key'):cv.string}).extend(cv.COMPONENT_SCHEMA)
async def to_code(config):
 var=cg.new_Pvariable(config[CONF_ID]);await cg.register_component(var,config);cg.add(var.set_key(config['key']))
