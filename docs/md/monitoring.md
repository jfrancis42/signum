# Monitoring with LibreNMS

Signum can be watched by a monitoring system through its **read-only
Prometheus metrics endpoint**. Turn it on with `--metrics [ADDR:]PORT` — it
answers `GET /metrics` in the Prometheus text format and can do nothing else
(it cannot key the radio or change a setting), so it is safe to bind to the
LAN. It is **off by default**. The full list of metrics is in
[The metrics endpoint](connections.md#the-metrics-endpoint-prometheus---metrics-addrport).

```
signum --metrics 0.0.0.0:9839 ...       # on the LAN, for a poller to reach
signum --metrics 9839 ...               # 127.0.0.1 only
```

or in the [settings file](options.md#the-settings-file): `metrics = 0.0.0.0:9839`.

## Prometheus / Grafana

Point Prometheus at the endpoint — nothing else is needed:

```yaml
scrape_configs:
  - job_name: signum
    static_configs:
      - targets: ['10.1.1.5:9839']
```

A scrape is cheap and never touches the audio loop's timing. Counters
(`*_total`) are monotonic across links; the rest are gauges.

## LibreNMS

LibreNMS polls over SNMP, so there are two parts: monitor the Signum **host**
(its CPU, memory, disk, interfaces) as a normal SNMP device, and feed
Signum's **own** metrics in through an SNMP `extend`.

### 1. The host as an SNMP device

Give the host `snmpd` (SNMPv3, the same credentials the rest of the estate
uses) and add it to LibreNMS as usual. On the estate this is the
`librenms_devices` list in skynet `ansible/librenms.yml`; elsewhere, add the
device in the LibreNMS web UI or API. That alone gives host health.

### 2. Signum's metrics through an SNMP extend

Signum ships **`signum-snmp-extend`** (installed by the package), a small
script that reads the `/metrics` endpoint and prints one value, for Net-SNMP's
`extend`. Add a line per value you want to graph to `/etc/snmp/snmpd.conf`:

```
extend signum_up         /usr/bin/signum-snmp-extend signum_up
extend signum_link_state /usr/bin/signum-snmp-extend signum_link_state
extend signum_tx_bytes   /usr/bin/signum-snmp-extend signum_tx_bytes_total
extend signum_rx_bytes   /usr/bin/signum-snmp-extend signum_rx_bytes_total
extend signum_cpu_state  /usr/bin/signum-snmp-extend signum_cpu_health_state
extend signum_underruns  /usr/bin/signum-snmp-extend 'signum_cpu_events_total{kind="underrun"}'
```

(If `--metrics` is not on `127.0.0.1:9839`, set `SIGNUM_METRICS_URL` in the
snmpd environment, or pass `--url http://HOST:PORT/metrics`.) Then
`systemctl restart snmpd`. Each value is now at
`NET-SNMP-EXTEND-MIB::nsExtendOutputLine."<name>"`:

```
$ snmpget -v3 ... localhost 'NET-SNMP-EXTEND-MIB::nsExtendOutputLine."signum_link_state"'
NET-SNMP-EXTEND-MIB::nsExtendOutputLine."signum_link_state" = STRING: 2
```

### 3. Graph them

In LibreNMS, **Device → Graphs → Custom OID** adds a graph for each extend's
OID (the `nsExtendOutputLine` above). On the estate these live beside the
other custom-OID graphs in `ansible/librenms.yml`. A value like
`signum_up` (1/0) or `signum_link_state` (0/1/2) also makes a good alert rule.

For a single application page instead of per-value graphs, run
`signum-snmp-extend` with no argument — it prints every metric as `name value`
— behind one `extend signum`, and build a LibreNMS application around it
([LibreNMS: custom SNMP extend applications](https://docs.librenms.org/Developing/Application-Notes/)).

## A plain scrape

No monitoring system required — any of these shows the state:

```
curl -s http://10.1.1.5:9839/metrics
curl -s http://10.1.1.5:9839/metrics | grep -E 'signum_(up|link_state|link_connected|cpu_health_state)'
```
