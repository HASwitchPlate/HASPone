import esphome.codegen as cg
from esphome.components import http_request, switch
from esphome.components.haspone_uart import HASPoneUART
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["haspone_uart", "http_request", "ota", "web_server"]

CONF_UART_ID = "uart_id"
CONF_HTTP_REQUEST_ID = "http_request_id"
CONF_POWER_SWITCH = "power_switch"
CONF_PANEL_MODEL = "panel_model"

HASPoneTFT = cg.esphome_ns.namespace("haspone_tft").class_(
    "HASPoneTFT", cg.Component
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(HASPoneTFT),
        cv.Required(CONF_UART_ID): cv.use_id(HASPoneUART),
        cv.Required(CONF_HTTP_REQUEST_ID): cv.use_id(http_request.HttpRequestComponent),
        cv.Required(CONF_POWER_SWITCH): cv.use_id(switch.Switch),
        cv.Optional(CONF_PANEL_MODEL, default="AUTO"): cv.one_of(
            "AUTO", "NX3224T024", "NX3224F024", "NX3224K024", upper=True
        ),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_uart(await cg.get_variable(config[CONF_UART_ID])))
    cg.add(var.set_http(await cg.get_variable(config[CONF_HTTP_REQUEST_ID])))
    cg.add(var.set_power_switch(await cg.get_variable(config[CONF_POWER_SWITCH])))
    model = config[CONF_PANEL_MODEL]
    if model != "AUTO":
        cg.add(var.set_model(model))
