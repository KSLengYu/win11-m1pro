#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify saved boot117 evidence only. No live request or source mutation."""
import argparse,base64,gzip,hashlib,json
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--baseline',type=Path,required=True);p.add_argument('--output',type=Path,required=True);a=p.parse_args();root=a.baseline.resolve()
def digest(b):return hashlib.sha256(b).hexdigest()
files={}
def read(n):
 f=root/n;b=f.read_bytes();files[n]={'bytes':len(b),'sha256':digest(b)};return b
def record(n):
 receipt=json.loads(read(n+'/receipt.json'));b=read(n+'/response.txt')
 assert receipt['passed'] and receipt['response_transport_verified'] and receipt['response_complete'] and not receipt['cleanup_errors'],n
 assert receipt['response_bytes']==len(b) and receipt['response_sha256']==digest(b),n
 return json.loads(b)
v=json.loads(read('verdict.json'));assert v['boot']==117 and v['outcome']=='PASS' and not v['gaps']
rawhash='3e28eade37c140867ff10dbda3fb3f92387aa4f0e048573b868412cfbaa8a4bd';rgbahash='2890db363b6c9c6c4c6f842c079b61922163ab53d8c245f123b085fc6ceeeef3'
images={}
for n in ['step-cube1','step-copy','step-after']:
 j=record(n);assert j['ok'] and j['exited'] and not j['killed'] and j['capture_complete'] and j['wtrun_exit']==0
 raw=gzip.decompress(base64.b64decode(j['dump_gz_b64']));assert len(raw)==j['dump_length']==262144 and digest(raw)==j['dump_sha256']==rawhash
 images[n]={'raw_sha256':digest(raw),'bytes':len(raw),'natural_exit':True}
 if n=='step-copy':
  rgba=gzip.decompress(base64.b64decode(j['rgba_gz_b64']));assert len(rgba)==j['rgba_length']==262144 and digest(rgba)==j['rgba_sha256']==rgbahash
  images[n]['rgba_sha256']=digest(rgba)
journals=[]
for suffix,notified in [('00',0),('cube1',1),('copy',3),('after',4)]:
 j=record('collect-'+suffix);assert j['after']['props']['DEVPKEY_Device_DriverVersion']=='0.19.20.1'
 raw=base64.b64decode(j['after']['journal_b64']);saved=json.loads(read('journal-'+suffix+'.json'));h=saved['header']
 assert h['notified']==notified and not h['faults'] and not h['inflight'] and not h['lost'] and not h['sync_fail']
 # Header is fixed uint32 LE; compare decoded counters directly to raw record.
 import struct
 w=struct.unpack_from('<20I',raw);assert w[12]==notified and w[13]==0 and w[14]==0
 journals.append({'stage':suffix,'notified':notified,'raw_sha256':digest(raw),'decoded_header':h})
for n in ['png-copy/copy-check.json','png-copy/cube-raw-tiled-windows.bin','png-copy/cube-copy-windows.rgba']:read(n)
out={'schema':1,'status':'PASS_SAVED_BASELINE_BINDING','boot':117,'driver_version':'0.19.20.1','baseline':str(root),'files':files,'images':images,'journals':journals,'cold_hardware_qualified':False,'limitations':['render-first hardware reference only','successful CDM payload, USC/UMA owner bytes and queue12 snapshots were not captured by this baseline','new candidate cold startup remains an explicit firmware-model hypothesis']}
a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_text(json.dumps(out,indent=2)+'\n');print(out['status'],digest(a.output.read_bytes()))
