import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from esphome.const import CONF_TYPE

from .. import CONF_CROW_ALARM_PANEL_ID, CrowAlarmPanel

DEPENDENCIES = ["crow_alarm_panel"]

CONF_ARMED_STATE = "armed_state"

CONFIG_SCHEMA = text_sensor.text_sensor_schema().extend(
    {
        cv.GenerateID(CONF_CROW_ALARM_PANEL_ID): cv.use_id(CrowAlarmPanel),
        cv.Required(CONF_TYPE): cv.one_of(CONF_ARMED_STATE, lower=True),
    }
)


async def to_code(config):
    paren = await cg.get_variable(config[CONF_CROW_ALARM_PANEL_ID])
    var = await text_sensor.new_text_sensor(config)
    cg.add(paren.register_armed_state(var))
