import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import ble_client, sensor, text_sensor
from esphome.const import (
    CONF_ID,
    CONF_UPDATE_INTERVAL,
    DEVICE_CLASS_CURRENT,
    DEVICE_CLASS_ENERGY,
    DEVICE_CLASS_POWER,
    DEVICE_CLASS_TEMPERATURE,
    DEVICE_CLASS_VOLTAGE,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
    UNIT_AMPERE,
    UNIT_CELSIUS,
    UNIT_KILOWATT,
    UNIT_KILOWATT_HOURS,
    UNIT_SECOND,
    UNIT_VOLT,
)
from esphome.core import Lambda

DEPENDENCIES = ["ble_client"]
AUTO_LOAD = ["sensor", "text_sensor"]

CONF_VOLTAGE = "voltage"
CONF_CURRENT = "current"
CONF_POWER = "power"
CONF_ENERGY = "energy"
CONF_CHARGING_TIME = "charging_time"
CONF_MB_TEMP = "mb_temperature"
CONF_SLOT_TEMP = "slot_temperature"
CONF_GUN_TEMP = "gun_temperature"
CONF_STATUS = "status"
CONF_CIPHER = "cipher"
CONF_PROBE = "probe"
CONF_SUPPLY_CURRENT = "supply_current"
CONF_CP_STATUS = "cp_status"

bull_charger_ns = cg.esphome_ns.namespace("bull_charger")
BullCharger = bull_charger_ns.class_(
    "BullCharger", cg.Component, ble_client.BLEClientNode
)


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ID): cv.declare_id(BullCharger),
        cv.Optional(CONF_UPDATE_INTERVAL, default="30s"): cv.positive_time_period_milliseconds,
        cv.Optional(CONF_VOLTAGE): sensor.sensor_schema(
            unit_of_measurement=UNIT_VOLT,
            device_class=DEVICE_CLASS_VOLTAGE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=2,
        ),
        cv.Optional(CONF_CURRENT): sensor.sensor_schema(
            unit_of_measurement=UNIT_AMPERE,
            device_class=DEVICE_CLASS_CURRENT,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=3,
        ),
        cv.Optional(CONF_POWER): sensor.sensor_schema(
            unit_of_measurement=UNIT_KILOWATT,
            device_class=DEVICE_CLASS_POWER,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=3,
        ),
        cv.Optional(CONF_ENERGY): sensor.sensor_schema(
            unit_of_measurement=UNIT_KILOWATT_HOURS,
            device_class=DEVICE_CLASS_ENERGY,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            accuracy_decimals=3,
        ),
        cv.Optional(CONF_CHARGING_TIME): sensor.sensor_schema(
            unit_of_measurement=UNIT_SECOND,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=0,
        ),
        cv.Optional(CONF_MB_TEMP): sensor.sensor_schema(
            unit_of_measurement=UNIT_CELSIUS,
            device_class=DEVICE_CLASS_TEMPERATURE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
        cv.Optional(CONF_SLOT_TEMP): sensor.sensor_schema(
            unit_of_measurement=UNIT_CELSIUS,
            device_class=DEVICE_CLASS_TEMPERATURE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
        cv.Optional(CONF_GUN_TEMP): sensor.sensor_schema(
            unit_of_measurement=UNIT_CELSIUS,
            device_class=DEVICE_CLASS_TEMPERATURE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(),
        cv.Optional(CONF_CIPHER): text_sensor.text_sensor_schema(),
        cv.Optional(CONF_PROBE): text_sensor.text_sensor_schema(),
        cv.Optional(CONF_SUPPLY_CURRENT): sensor.sensor_schema(
            unit_of_measurement=UNIT_AMPERE,
            device_class=DEVICE_CLASS_CURRENT,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
        cv.Optional(CONF_CP_STATUS): text_sensor.text_sensor_schema(),
    }
).extend(ble_client.BLE_CLIENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await ble_client.register_ble_node(var, config)

    cg.add(var.set_update_interval(config[CONF_UPDATE_INTERVAL]))

    sensors = [
        (CONF_VOLTAGE, var.set_voltage_sensor),
        (CONF_CURRENT, var.set_current_sensor),
        (CONF_POWER, var.set_power_sensor),
        (CONF_ENERGY, var.set_energy_sensor),
        (CONF_CHARGING_TIME, var.set_charging_time_sensor),
        (CONF_MB_TEMP, var.set_mb_temp_sensor),
        (CONF_SLOT_TEMP, var.set_slot_temp_sensor),
        (CONF_GUN_TEMP, var.set_gun_temp_sensor),
        (CONF_SUPPLY_CURRENT, var.set_supply_current_sensor),
    ]
    for key, setter in sensors:
        if key in config:
            s = await sensor.new_sensor(config[key])
            cg.add(setter(s))

    if CONF_STATUS in config:
        s = await text_sensor.new_text_sensor(config[CONF_STATUS])
        cg.add(var.set_status_text_sensor(s))

    if CONF_CIPHER in config:
        s = await text_sensor.new_text_sensor(config[CONF_CIPHER])
        cg.add(var.set_cipher_text_sensor(s))

    if CONF_PROBE in config:
        s = await text_sensor.new_text_sensor(config[CONF_PROBE])
        cg.add(var.set_probe_text_sensor(s))

    if CONF_CP_STATUS in config:
        s = await text_sensor.new_text_sensor(config[CONF_CP_STATUS])
        cg.add(var.set_cp_status_text_sensor(s))

