import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from esphome.const import (
    CONF_DEVICE_ID,
    CONF_ID,
    CONF_NAME,
    CONF_OUTPUT,
    CONF_TYPE,
)
from esphome.core import ID

from .. import (
    CONF_CROW_ALARM_PANEL_ID,
    CrowAlarmPanel,
    CrowAlarmPanelZoneBinarySensor,
)

DEPENDENCIES = ["crow_alarm_panel"]

CONF_ZONE = "zone"
CONF_BYPASS = "bypass"
CONF_INCLUDE_BYPASS_SENSOR = "include_bypass_sensor"

ZONE_SCHEMA = binary_sensor.binary_sensor_schema(CrowAlarmPanelZoneBinarySensor).extend(
    {
        cv.GenerateID(CONF_CROW_ALARM_PANEL_ID): cv.use_id(CrowAlarmPanel),
        cv.Required(CONF_ZONE): cv.int_range(min=1, max=8),
        # Kept for old configs: a "<name> Bypassed" sensor is always created.
        cv.Optional(CONF_INCLUDE_BYPASS_SENSOR, default=True): cv.boolean,
    }
)

BYPASS_ONLY_SCHEMA = binary_sensor.binary_sensor_schema().extend(
    {
        cv.GenerateID(CONF_CROW_ALARM_PANEL_ID): cv.use_id(CrowAlarmPanel),
        cv.Required(CONF_ZONE): cv.int_range(min=1, max=8),
    }
)

OUTPUT_SCHEMA = binary_sensor.binary_sensor_schema().extend(
    {
        cv.GenerateID(CONF_CROW_ALARM_PANEL_ID): cv.use_id(CrowAlarmPanel),
        cv.Required(CONF_OUTPUT): cv.int_range(min=1, max=8),
    }
)

CONFIG_SCHEMA = cv.typed_schema(
    {
        CONF_ZONE: ZONE_SCHEMA,
        CONF_BYPASS: BYPASS_ONLY_SCHEMA,
        CONF_OUTPUT: OUTPUT_SCHEMA,
    }
)


def _bypass_sensor_name(zone_config):
    # On its own sub-device the zone's name is already the device name,
    # so HA shows "<Device> Bypassed".
    if CONF_DEVICE_ID in zone_config:
        return "Bypassed"
    if CONF_NAME in zone_config:
        return f"{zone_config[CONF_NAME]} Bypassed"
    return f"Zone {zone_config[CONF_ZONE]} Bypassed"


async def to_code(config):
    paren = await cg.get_variable(config[CONF_CROW_ALARM_PANEL_ID])
    type_ = config[CONF_TYPE]
    var = await binary_sensor.new_binary_sensor(config)

    if type_ == CONF_ZONE:
        cg.add(paren.register_zone(var, config[CONF_ZONE]))
        bypass_id = ID(
            f"{config[CONF_ID].id}_bypass",
            is_declaration=True,
            type=binary_sensor.BinarySensor,
        )
        bypass_body = {
            CONF_ID: bypass_id,
            CONF_NAME: _bypass_sensor_name(config),
        }
        # Put the bypass sensor on the same (sub-)device as its zone.
        if CONF_DEVICE_ID in config:
            bypass_body[CONF_DEVICE_ID] = config[CONF_DEVICE_ID]
        bypass_config = binary_sensor.binary_sensor_schema()(bypass_body)
        bypass_var = await binary_sensor.new_binary_sensor(bypass_config)
        cg.add(paren.register_zone_bypass(bypass_var, config[CONF_ZONE]))
    elif type_ == CONF_BYPASS:
        cg.add(paren.register_zone_bypass(var, config[CONF_ZONE]))
    elif type_ == CONF_OUTPUT:
        cg.add(paren.register_output_binary_sensor(var, config[CONF_OUTPUT]))
