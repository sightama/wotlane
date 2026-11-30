#!/usr/bin/env python3
# ABOUTME: Reads daily VM metrics (CPU, network sent/received bytes) from Cloud Monitoring, read-only.
# ABOUTME: Usage: GCP_PROJECT=<project> mon.py; needs gcloud logged in. Prints one row per UTC day for the last 30 days.
import json, os, subprocess, urllib.request, urllib.parse, urllib.error, datetime

project = os.environ['GCP_PROJECT']   # the project that holds the game server VM
vm = os.environ.get('GCP_VM', 'wotlane-server')
tok = subprocess.check_output(['gcloud', 'auth', 'print-access-token']).decode().strip()
end = datetime.datetime.now(datetime.timezone.utc).replace(hour=0, minute=0, second=0, microsecond=0) + datetime.timedelta(days=1)
start = end - datetime.timedelta(days=32)


def q(metric, aligner, extra=''):
    params = {
        'filter': f'metric.type="{metric}" resource.type="gce_instance" metric.labels.instance_name="{vm}"' + extra,
        'interval.startTime': start.strftime('%Y-%m-%dT%H:%M:%SZ'),
        'interval.endTime': end.strftime('%Y-%m-%dT%H:%M:%SZ'),
        'aggregation.alignmentPeriod': '86400s',
        'aggregation.perSeriesAligner': aligner,
        'aggregation.crossSeriesReducer': 'REDUCE_SUM',
    }
    url = f'https://monitoring.googleapis.com/v3/projects/{project}/timeSeries?' + urllib.parse.urlencode(params)
    req = urllib.request.Request(url, headers={'Authorization': 'Bearer ' + tok})
    try:
        d = json.load(urllib.request.urlopen(req))
    except urllib.error.HTTPError as e:
        print('ERR', metric, e.code, e.read()[:300])
        return {}
    out = {}
    for ts in d.get('timeSeries', []):
        for p in ts['points']:
            day = p['interval']['startTime'][:10]
            v = p['value']
            out[day] = out.get(day, 0) + float(v.get('doubleValue', v.get('int64Value', 0)))
    return out


cpu = q('compute.googleapis.com/instance/cpu/utilization', 'ALIGN_MEAN')
sent = q('compute.googleapis.com/instance/network/sent_bytes_count', 'ALIGN_DELTA')
recv = q('compute.googleapis.com/instance/network/received_bytes_count', 'ALIGN_DELTA')
print('day(UTC)  cpu_mean%  sent_MB  recv_MB')
for day in sorted(set(cpu) | set(sent) | set(recv)):
    print(day, round(cpu.get(day, 0) * 100, 2), round(sent.get(day, 0) / 1e6, 1), round(recv.get(day, 0) / 1e6, 1))
