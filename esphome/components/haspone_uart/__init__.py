import esphome.codegen as cg
from esphome.components import uart
from esphome.components.esp8266.const import enable_serial, enable_serial1
import esphome.config_validation as cv
from esphome.const import CONF_BAUD_RATE, CONF_ID, CONF_NUMBER, CONF_RX_PIN, CONF_TX_PIN
import esphome.final_validate as fv

AUTO_LOAD = ["uart"]
DEPENDENCIES = ["esp8266"]

HASPoneUART = cg.esphome_ns.namespace("haspone_uart").class_(
    "HASPoneUART", uart.UARTComponent, cg.Component
)

SUPPORTED_BAUD_RATES = (
    2400, 4800, 9600, 19200, 31250, 38400, 57600,
    115200, 230400, 250000, 256000, 512000, 921600,
)


def _validate_baud_rate(value):
    if isinstance(value, str) and value.lower() == "auto":
        return "auto"
    return cv.one_of(*SUPPORTED_BAUD_RATES, int=True)(value)


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(HASPoneUART),
        cv.Optional(CONF_BAUD_RATE, default="auto"): _validate_baud_rate,
    }
).extend(cv.COMPONENT_SCHEMA)


def _validate_serial_ownership(config):
    full_config = fv.full_config.get()
    logger_config = full_config.get("logger")
    if logger_config is not None and logger_config[CONF_BAUD_RATE] != 0:
        raise cv.Invalid("haspone_uart requires logger baud_rate: 0")

    for native_uart in full_config.get("uart", []):
        tx = native_uart.get(CONF_TX_PIN, {}).get(CONF_NUMBER)
        rx = native_uart.get(CONF_RX_PIN, {}).get(CONF_NUMBER)
        if (
            tx in (2, 13)
            or rx in (2, 13)
            or (tx in (None, 1) and rx in (None, 3))
            or (tx in (None, 15) and rx in (None, 13))
            or (tx in (None, 2) and rx in (None, 8))
        ):
            raise cv.Invalid("haspone_uart owns UART0, UART1, GPIO2, and GPIO13")

    return config


FINAL_VALIDATE_SCHEMA = _validate_serial_ownership


async def to_code(config):
    enable_serial()
    enable_serial1()
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    baud_rate = config[CONF_BAUD_RATE]
    if baud_rate == "auto":
        cg.add(var.set_auto_baud())
    else:
        cg.add(var.set_baud_rate(baud_rate))
