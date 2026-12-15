import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import switch
from esphome.const import CONF_ID, CONF_TYPE, CONF_OUTPUT
from .. import crow_alarm_panel_ns, CrowAlarmPanel, CONF_CROW_ALARM_PANEL_ID

DEPENDENCIES = ["crow_alarm_panel"]

CrowAlarmPanelSwitch = crow_alarm_panel_ns.class_(
    "CrowAlarmPanelSwitch", switch.Switch, cg.Component
)
CrowAlarmPanelOutputSwitch = crow_alarm_panel_ns.class_(
    "CrowAlarmPanelOutputSwitch", CrowAlarmPanelSwitch
)

CONFIG_SCHEMA = cv.typed_schema(
    {
        CONF_OUTPUT: switch.switch_schema(CrowAlarmPanelOutputSwitch)
        .extend(
            {
                cv.GenerateID(CONF_CROW_ALARM_PANEL_ID): cv.use_id(CrowAlarmPanel),
                cv.Required(CONF_OUTPUT): cv.int_range(min=1, max=8),
            }
        )
        .extend(cv.COMPONENT_SCHEMA),
    }
)


async def to_code(config):
    paren = await cg.get_variable(config[CONF_CROW_ALARM_PANEL_ID])
    var = await switch.new_switch(config)
    await cg.register_component(var, config)
    cg.add(var.set_crow_alarm_panel_parent(paren))
    if config[CONF_TYPE] == CONF_OUTPUT:
        cg.add(var.set_output_number(config[CONF_OUTPUT]))
        cg.add(paren.register_output_switch(var, config[CONF_OUTPUT]))
