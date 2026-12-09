import re

import esphome.codegen as cg
from esphome.components import binary_sensor, output, switch
from esphome.components.haspone_tft import HASPoneTFT
from esphome.components.haspone_uart import HASPoneUART
from esphome.components.nextion import Nextion
import esphome.config_validation as cv
from esphome.const import CONF_BIRTH_MESSAGE, CONF_ID, CONF_TOPIC
from esphome.core import CORE
import esphome.final_validate as fv

AUTO_LOAD = ["binary_sensor", "json", "output"]
DEPENDENCIES = ["display", "haspone_tft", "haspone_uart", "mqtt"]

HASPoneMQTT = cg.esphome_ns.namespace("haspone_mqtt").class_("HASPoneMQTT", cg.Component)


def topic_name(value):
    value = cv.string_strict(value)
    if re.fullmatch(r"[a-zA-Z0-9_-]{1,32}", value) is None:
        raise cv.Invalid("use 1–32 letters, numbers, hyphens, or underscores")
    return value


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(HASPoneMQTT),
        cv.Required("uart_id"): cv.use_id(HASPoneUART),
        cv.Required("nextion_id"): cv.use_id(Nextion),
        cv.Required("tft_id"): cv.use_id(HASPoneTFT),
        cv.Required("power_switch"): cv.use_id(switch.Switch),
        cv.Required("node"): topic_name,
        cv.Optional("group", default="plates"): topic_name,
        cv.Optional("discovery_prefix", default="homeassistant"): topic_name,
        cv.Optional("last_page", default=11): cv.int_range(min=1, max=255),
        cv.Optional("motion_sensor_id"): cv.use_id(binary_sensor.BinarySensor),
        cv.Optional("beeper_output_id"): cv.use_id(output.BinaryOutput),
        cv.Optional("keypress_beep", default=False): cv.boolean,
    }
).extend(cv.COMPONENT_SCHEMA)


def _validate_ownership(config):
    if config["keypress_beep"] and "beeper_output_id" not in config:
        raise cv.Invalid("keypress_beep requires a beeper_output_id")
    full = fv.full_config.get()
    displays = [
        display for display in full.get("display", [])
        if display.get("platform") == "nextion" and display.get("uart_id") == config["uart_id"]
    ]
    if len(displays) != 1 or displays[0]["id"] != config["nextion_id"]:
        raise cv.Invalid("haspone_mqtt requires exactly one Nextion display on its hardware UART")
    if "tft_url" in displays[0]:
        raise cv.Invalid("Use haspone_tft for updates on the shared UART")
    return config


FINAL_VALIDATE_SCHEMA = _validate_ownership


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_uart(await cg.get_variable(config["uart_id"])))
    cg.add(var.set_display(await cg.get_variable(config["nextion_id"])))
    cg.add(var.set_tft(await cg.get_variable(config["tft_id"])))
    cg.add(var.set_power(await cg.get_variable(config["power_switch"])))
    cg.add(var.set_names(config["node"], config["group"], config["discovery_prefix"]))
    cg.add(var.set_last_page(config["last_page"]))
    birth = CORE.config["mqtt"].get(CONF_BIRTH_MESSAGE)
    if birth is not None and birth[CONF_TOPIC] == f'hasp/{config["node"]}/status':
        cg.add(var.take_over_legacy_birth())
    if "motion_sensor_id" in config:
        cg.add(var.set_motion(await cg.get_variable(config["motion_sensor_id"])))
    if "beeper_output_id" in config:
        cg.add(var.set_beeper(await cg.get_variable(config["beeper_output_id"]), config["keypress_beep"]))
