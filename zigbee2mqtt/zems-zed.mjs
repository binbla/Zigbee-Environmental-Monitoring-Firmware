import * as fz from "zigbee-herdsman-converters/converters/fromZigbee";
import {presets as e} from "zigbee-herdsman-converters/lib/exposes";

const measurements = [
    {converter: fz.temperature, expose: e.temperature, min: -4000, max: 12500},
    {converter: fz.humidity, expose: e.humidity, min: 0, max: 10000},
];

function endpointName(endpoint) {
    return `ep${endpoint.ID}`;
}

function sensorEndpoints(device) {
    return (device?.endpoints ?? []).filter((endpoint) =>
        endpoint.ID >= 1 && endpoint.ID <= 224 &&
        measurements.some(({converter}) => endpoint.supportsInputCluster(converter.cluster))
    );
}

export default {
    fingerprint: [{modelID: "ZEMS-ZED", manufacturerName: "ZEMS"}],
    model: "ZEMS-ZED",
    vendor: "ZEMS",
    description: "Multi-endpoint environmental sensor",
    meta: {multiEndpoint: true},
    endpoint: (device) => Object.fromEntries(sensorEndpoints(device).map((ep) => [endpointName(ep), ep.ID])),
    exposes: (device) => sensorEndpoints(device).flatMap((ep) =>
        measurements
            .filter(({converter}) => ep.supportsInputCluster(converter.cluster))
            .map(({expose}) => expose().withEndpoint(endpointName(ep)))
    ),
    fromZigbee: measurements.map(({converter, min, max}) => ({
        ...converter,
        convert(model, message, publish, options, meta) {
            const value = message.data.measuredValue;
            // Decoders can return null for ZCL's unknown value.
            if (Number.isInteger(value) && value >= min && value <= max &&
                message.endpoint.supportsInputCluster(converter.cluster)) {
                return converter.convert(model, message, publish, options, meta);
            }
        },
    })),
    toZigbee: [],
    async configure(device, coordinatorEndpoint) {
        for (const endpoint of sensorEndpoints(device)) {
            for (const {converter} of measurements) {
                if (endpoint.supportsInputCluster(converter.cluster)) {
                    await endpoint.bind(converter.cluster, coordinatorEndpoint);
                    await endpoint.configureReporting(converter.cluster, [{
                        attribute: "measuredValue",
                        // 最短和最长间隔都设为 3 秒，保持固定上报周期。
                        minimumReportInterval: 3,
                        maximumReportInterval: 3,
                        reportableChange: 1,
                    }]);
                }
            }
        }
    },
};
