// External converter for the ESP32-H2 door entry controller.
//
// Install: copy this file into zigbee2mqtt's data/external_converters/
// directory (create it if needed), copy door-opener-mini.jpg alongside it into
// data/device_icons/, and restart zigbee2mqtt.
//
// User-facing model:
//   open_door     = momentary command; runs the whole unlock sequence on-device
//   handset_hook  = latched switch; emulates the handset being picked up
//   ringing       = call/buzzer input; true while the entryphone is buzzing
//
// There is deliberately no standalone "release door" control: the release
// contact has no Zigbee endpoint at all, so the unlock sequence is the only
// route to it.
//
// Endpoints (must match firmware/main/door_entry.h):
//   2  = handset (On/Off Output, latched dry contact emulating off-hook)
//   3  = call    (Binary Input; presentValue true while the buzzer is active)
//   4  = open    (Door Lock; UnlockDoor runs the whole open sequence on-device)
//   5  = ota     (OTA Upgrade client)
//   6-10 = diagnostics (Analog Input: uptime, brownouts, boots, join fails, tx power)

const exposes = require('zigbee-herdsman-converters/lib/exposes');
const e = exposes.presets;
const ea = exposes.access;

const HANDSET_EP = 2;
const CALL_EP = 3;
const OPEN_EP = 4;
const OTA_CHECK_EP = 11;

// Diagnostics: one Analog Input endpoint per value. Must match the endpoint
// IDs and order in firmware/main/door_entry.h and diag_zb.c.
const DIAG_EPS = {
    6: {name: 'uptime', label: 'Uptime', unit: 'min', desc: 'Minutes since the board last restarted. Climbs steadily on a healthy board; a reset back to zero means it rebooted.'},
    7: {name: 'brownouts', label: 'Brownouts', unit: null, desc: 'Resets caused by the 3V3 rail collapsing. Should be 0 — anything else is a power supply problem, not an RF one.'},
    8: {name: 'boots', label: 'Boots', unit: null, desc: 'Total restarts of any kind, ever. Rising while uptime stays low means the board is unstable.'},
    9: {name: 'joins_failed', label: 'Join failures', unit: null, desc: 'Failed attempts to join the Zigbee network. Climbing means it is struggling to stay connected.'},
    10: {name: 'tx_power', label: 'TX power', unit: 'dBm', desc: 'Radio transmit power currently in use. Drops below 20 only if the firmware derated itself after a brownout.'},
};

const reporting = require('zigbee-herdsman-converters/lib/reporting');

// One command that runs the whole sequence on the device: off-hook, wait,
// release pulse, wait, back on-hook. Home Assistant used to orchestrate this
// over three separate round trips, and anything interrupting it midway (an HA
// restart, an MQTT drop) left the handset off-hook with the entryphone stuck
// reporting busy to the whole flat.
//
// The firmware also arms an independent 30 s off-hook guard whenever the
// handset contact closes by any route, so that failure is now bounded no
// matter what happens on this side.
// The bare 'open' key is kept defensively. z2m treats a trailing
// _<endpointName> as an endpoint suffix, so while the endpoint map still named
// endpoint 1 "door" it resolved `open_door` to property `open` on endpoint
// `door` and failed with "No converter available for 'open'". That endpoint is
// gone now, so `open_door` resolves directly -- but the alias costs nothing and
// stops the same trap if a "door" endpoint is ever reintroduced.
// The endpoint z2m picks is irrelevant here: convertSet targets OPEN_EP itself.
const openDoor = {
    key: ['open_door', 'open'],
    convertSet: async (entity, key, value, meta) => {
        if (value !== 'PRESS') {
            throw new Error('open_door only accepts PRESS');
        }

        // EP4 is a ZHA Door Lock, not an On/Off switch: without this project's
        // converter, any hub sees the release as a proper lock rather than as a
        // light bulb it might switch on with "turn on all the lights".
        // The expose is still called open_door, so the Home Assistant entity ID
        // (button.<device>_open_door) is unchanged and existing automations
        // keep working.
        const endpoint = meta.device.getEndpoint(OPEN_EP);
        await endpoint.command('closuresDoorLock', 'unlockDoor', {pincodevalue: ''}, {});
    },
};

const handsetHook = {
    key: ['handset_hook'],
    convertSet: async (entity, key, value, meta) => {
        if (!['ON', 'OFF'].includes(value)) {
            throw new Error('handset_hook must be ON or OFF');
        }

        const endpoint = meta.device.getEndpoint(HANDSET_EP);
        await endpoint.command('genOnOff', value.toLowerCase(), {}, {});
        return {state: {handset_hook: value}};
    },
    convertGet: async (entity, key, meta) => {
        await meta.device.getEndpoint(HANDSET_EP).read('genOnOff', ['onOff']);
    },
};

const handsetHookReport = {
    cluster: 'genOnOff',
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg) => {
        if (msg.endpoint.ID !== HANDSET_EP || msg.data.onOff === undefined) {
            return;
        }

        return {handset_hook: msg.data.onOff === 1 ? 'ON' : 'OFF'};
    },
};

// Remote unjoin. This device refuses Mgmt_Leave_req (z2m's normal "remove"
// reports Status 'NOT_SUPPORTED'), so a plain remove only deletes it from
// zigbee2mqtt and leaves the device still holding its credentials — after which
// it never steers again and permit-join can never reach it. Recovering from
// that state means opening the handset and erasing its NVS over USB.
// The firmware therefore treats the Basic cluster's ResetToFactoryDefaults
// as a full unjoin, which gives a remote path back.
//
// Correct order: send factory_reset FIRST, wait for the device to drop off the
// network, then remove it in zigbee2mqtt.
// The device can only ever PULL an update: z2m's own OTA button sends Image
// Notify, which esp-zigbee-lib 2.0.1 answers with UNSUP_COMMAND. So this asks
// the firmware to send a Query Next Image itself, which is the request the
// server does answer. Momentary -- the firmware reports it straight back off.
const checkForUpdate = {
    key: ['check_for_update'],
    convertSet: async (entity, key, value, meta) => {
        const endpoint = meta.device.getEndpoint(OTA_CHECK_EP);
        await endpoint.command('genOnOff', 'on', {}, {});
        // Deliberately no state returned. This is a momentary action like
        // open_door and factory_reset, and returning one left the device stuck
        // reading "CHECKING" for ever -- a value that is not even in the enum,
        // and which claimed something was happening long after it had finished.

    },
};

const factoryReset = {
    key: ['factory_reset'],
    convertSet: async (entity, key, value, meta) => {
        if (value !== 'RESET') {
            throw new Error('factory_reset only accepts RESET');
        }

        // Any endpoint with a Basic cluster works -- the firmware handles
        // ResetToFactoryDefaults globally, not per endpoint.
        const endpoint = meta.device.getEndpoint(OPEN_EP);
        await endpoint.command('genBasic', 'resetFactDefault', {}, {});
    },
};

// The firmware pushes these unbound, straight to the coordinator, every 15
// minutes. The uptime one doubles as a liveness signal: if it stops updating,
// the board has gone away — which is the whole point of having these.
const diagReport = {
    cluster: 'genAnalogInput',
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg) => {
        const meta = DIAG_EPS[msg.endpoint.ID];
        if (!meta || msg.data.presentValue === undefined) {
            return;
        }

        return {[meta.name]: Math.round(msg.data.presentValue)};
    },
};

// EP3 is a Binary Input, not an On/Off server. It used to be On/Off, which
// advertised a read-only input as a writable switch -- any hub without this
// converter offered "turn on ringing". The expose is still called `ringing`,
// so binary_sensor.<device>_ringing is unchanged and the notify automation
// keeps triggering on it.
const callReport = {
    cluster: 'genBinaryInput',
    type: ['attributeReport', 'readResponse'],
    convert: (model, msg) => {
        if (msg.endpoint.ID !== CALL_EP || msg.data.presentValue === undefined) {
            return;
        }

        return {ringing: Boolean(msg.data.presentValue)};
    },
};

module.exports = [
    {
        zigbeeModel: ['door-entry'],
        model: 'door-entry',
        vendor: 'Creamer',
        description: 'Entryphone door controller (ESP32-H2 carrier board)',
        // Board photo. Declared on the definition rather than per-device so it
        // survives removing and re-pairing the device: z2m resolves the icon as
        // `device.options.icon ?? definition.icon`, and options are keyed by IEEE
        // address while this is keyed by model. Requires door-opener-mini.jpg to
        // be copied into z2m's data/device_icons/ (see the install note above).
        icon: 'device_icons/door-opener-mini.jpg',
        fromZigbee: [handsetHookReport, callReport, diagReport],
        toZigbee: [openDoor, handsetHook, checkForUpdate, factoryReset],
        endpoint: () => ({handset: HANDSET_EP, call: CALL_EP, open: OPEN_EP}),
        // Zigbee OTA Upgrade cluster, served from a local index file. The
        // ESP32-H2 has no Wi-Fi, so this is the only remote firmware path;
        // without it every change means opening the handset and using USB.
        // Requires in zigbee2mqtt configuration.yaml:
        //   ota:
        //     zigbee_ota_override_index_location: /app/data/door-entry-ota-index.json
        ota: true,
        configure: async (device, coordinatorEndpoint) => {
            // Bind and configure reporting rather than relying on the firmware
            // pushing unbound frames at the coordinator.
            //
            // Unbound reports are fire-and-forget: there is no APS
            // acknowledgement and no retry, so a report that meets a busy
            // radio is simply gone. In practice three of the five diagnostic
            // values routinely vanished from each burst, which is how the
            // device came to be showing a six-hour-old uptime of 0 while
            // running perfectly well. Bound reporting is acknowledged and
            // retried by the stack.
            //
            // Each is attempted independently: a device on older firmware may
            // refuse configureReporting on some clusters, and that must not
            // abandon the rest of the configure.
            const tryConfigure = async (label, fn) => {
                try {
                    await fn();
                } catch (e) {
                    // console rather than the herdsman logger: this file is an
                    // external converter and must not depend on internals that
                    // move between z2m versions.
                    console.warn(`door-entry: ${label} reporting setup failed: ${e.message}`);
                }
            };

            // Ringing: report the instant it changes -- this is the doorbell,
            // and latency here is the whole point of the device.
            const callEndpoint = device.getEndpoint(CALL_EP);
            await tryConfigure('ringing', async () => {
                await callEndpoint.bind('genBinaryInput', coordinatorEndpoint);
                await callEndpoint.configureReporting('genBinaryInput', [
                    {attribute: 'presentValue', minimumReportInterval: 0, maximumReportInterval: 3600, reportableChange: 0},
                ]);
            });
            await callEndpoint.read('genBinaryInput', ['presentValue']);

            // Handset hook: also change-driven. The off-hook failsafe
            // automation depends on seeing this promptly.
            const handsetEndpoint = device.getEndpoint(HANDSET_EP);
            await tryConfigure('handset_hook', async () => {
                await handsetEndpoint.bind('genOnOff', coordinatorEndpoint);
                await handsetEndpoint.configureReporting('genOnOff', [
                    {attribute: 'onOff', minimumReportInterval: 0, maximumReportInterval: 3600, reportableChange: 0},
                ]);
            });

            // Diagnostics: no faster than every 10 min, at least every 15, so
            // the cadence matches what the firmware already pushes rather than
            // adding traffic to a link that may be marginal.
            for (const ep of Object.keys(DIAG_EPS)) {
                const endpoint = device.getEndpoint(Number(ep));
                if (!endpoint) continue;
                await tryConfigure(`diagnostic ep${ep}`, async () => {
                    await endpoint.bind('genAnalogInput', coordinatorEndpoint);
                    await endpoint.configureReporting('genAnalogInput', [
                        {attribute: 'presentValue', minimumReportInterval: 600, maximumReportInterval: 900, reportableChange: 1},
                    ]);
                });
            }
        },
        exposes: [
            e.enum('open_door', ea.SET, ['PRESS'])
                .withLabel('Open door')
                .withDescription('Runs the unlock sequence on the device: off-hook, 2 s, door release, 3 s, back on-hook.'),
            e.binary('handset_hook', ea.ALL, 'ON', 'OFF')
                .withLabel('Handset hook')
                .withDescription(
                    'ON makes the entryphone think the handset has been picked up; OFF lets it ' +
                    'think the handset is back down. Normally left alone — "Open door" does this ' +
                    'for you as part of the unlock sequence.',
                ),
            e.binary('ringing', ea.STATE, true, false)
                .withLabel('Entryphone ringing')
                .withDescription('True while the entryphone buzzer/call signal is active'),
            // withCategory('diagnostic') keeps these out of the way: Home
            // Assistant files them under the device's Diagnostic section
            // rather than alongside the door controls.
            ...Object.values(DIAG_EPS).map((d) => {
                let x = e.numeric(d.name, ea.STATE).withLabel(d.label).withDescription(d.desc).withCategory('diagnostic');
                return d.unit ? x.withUnit(d.unit) : x;
            }),
            // NOT .withCategory('diagnostic'): z2m asserts "Diagnostic expose
            // must not be settable" and renames the whole converter to
            // .invalid, which silently drops the device back to an
            // auto-generated definition and changes every entity ID.
            e.enum('check_for_update', ea.SET, ['CHECK'])
                .withLabel('Check for firmware update')
                .withDescription(
                    'Asks the device to look for a new firmware image right now, instead of ' +
                    'waiting up to six hours for its next scheduled check. If an update is ' +
                    'available the download starts immediately and takes a few minutes; the ' +
                    'door keeps working throughout, and the device restarts on its own when ' +
                    'it finishes.',
                ),
            e.enum('factory_reset', ea.SET, ['RESET'])
                .withLabel('Factory reset (unjoin)')
                .withDescription(
                    'Makes the device forget this Zigbee network so it can be paired again. ' +
                    'Press this FIRST, wait for it to drop off, then remove the device in ' +
                    'Zigbee2MQTT. Doing it the other way round leaves the device stuck — ' +
                    'recovering it then means opening the handset and holding the board\'s ' +
                    'BOOT button for 5 seconds.',
                ),
        ],
    },
];
