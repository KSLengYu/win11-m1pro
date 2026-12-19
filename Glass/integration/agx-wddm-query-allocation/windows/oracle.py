#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Independent fail-closed oracle for the exact package and captured run."""
import argparse,hashlib,json,pathlib,re,sys
NAMES=['owned','invalid_zero','invalid_allones','foreign_device','owned_after_refusals','stale']
CALLS=['open_adapter','query_identity','create_a','create_b','create_allocation','destroy_allocation','destroy_b','destroy_a','close_adapter']
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def require(ok,why):
    if not ok:raise ValueError(why)
def integer(v):return type(v) is int
def eq_int(v,w):return integer(v) and v==w
def check_probe(p,run_id,luid):
    require(type(p) is dict,'probe object')
    require(eq_int(p.get('schema'),1) and p.get('mode')=='execute','probe schema/mode')
    for key in ['completed','pass','cleanup_complete','identity_ok']:require(p.get(key) is True,key)
    require(p.get('ownership_uncertain') is False and p.get('failure')=='none','probe ownership/failure')
    require(p.get('run_id')==run_id and p.get('luid')==luid.lower(),'probe binding')
    expected={'magic':0x57584741,'version':1,'struct_size':48,'chip_id':0x8142,'gpu_generation':17,'gpu_variant':0x47,'contract_version':3,'params_blob_size':616}
    require(type(p.get('identity')) is dict and all(eq_int(p['identity'].get(k),v) for k,v in expected.items()),'adapter identity')
    h=p.get('handles');require(type(h) is dict,'handles')
    require(all(integer(h.get(k)) and 0<h[k]<0xffffffff for k in ['adapter','device_a','device_b','allocation']),'handle ranges')
    require(h['device_a']!=h['device_b'],'distinct devices')
    calls=p.get('calls');require(type(calls) is dict and set(calls)==set(CALLS),'call inventory')
    for n in CALLS:require(type(calls[n]) is dict and calls[n].get('attempted') is True and eq_int(calls[n].get('status'),0),'call '+n)
    cases=p.get('cases');require(type(cases) is list and len(cases)==len(NAMES),'case count')
    for n,c in zip(NAMES,cases):
        require(type(c) is dict and c.get('name')==n,'case order')
        success=n in ['owned','owned_after_refusals'];allocation=0 if n=='invalid_zero' else 0xffffffff if n=='invalid_allones' else h['allocation']
        require(c.get('expected_success') is success and c.get('pass') is True,n+' declarations')
        require(eq_int(c.get('device'),h['device_b'] if n=='foreign_device' else h['device_a']),n+' device')
        require(type(c.get('header')) is dict and all(eq_int(c['header'].get(k),v) for k,v in {'magic':0x45584741,'version':1,'op':4,'payload_size':32,'reserved':0}.items()),n+' header')
        info=c.get('info');require(type(info) is dict,'info')
        vals={'version':1,'struct_size':32,'allocation':allocation,'flags':3 if success else 0,'requested_size':65537 if success else 0,'allocation_size':131072 if success else 0}
        require(all(eq_int(info.get(k),v) for k,v in vals.items()),n+' metadata')
        require(integer(c.get('ntstatus')) and integer(c.get('escape_status')),n+' status type')
        if success:require(c['ntstatus']==0 and c['escape_status']==0,n+' success status')
        else:require(c['ntstatus'] in [-1073741811,-1073741816] and c['escape_status'] in [0,-22],n+' expected refusal')
    return True
def check_capture(receipt,package,run_id,luid,kmd_sha):
    r=json.loads(receipt.read_text());m=json.loads(package.read_text());require(type(r) is dict and type(m) is dict,'receipt/package')
    require(eq_int(m.get('schema'),1) and m.get('scope')=='raw D3DKMT op4 metadata only','package schema/scope')
    require(eq_int(r.get('schema'),1) and r.get('kind')=='op4-probe-capture','capture schema')
    require(r.get('run_id')==run_id and r.get('luid')==luid.lower(),'capture binding')
    require(r.get('package_sha256')==sha(package),'package identity')
    require(r.get('probe_sha256_before')==m['files']['op4-probe-arm64.exe'] and r.get('probe_sha256_after')==m['files']['op4-probe-arm64.exe'],'probe identity')
    require(r.get('runner_sha256')==m['files']['invoke.ps1'],'runner identity')
    require(r.get('kmd_sha256_before')==kmd_sha.lower() and r.get('kmd_sha256_after')==kmd_sha.lower(),'driver file identity')
    for k in ['started','natural_exit','process_terminated','capture_complete','execution_ok']:require(r.get(k) is True,k)
    require(r.get('timed_out') is False and r.get('killed') is False and eq_int(r.get('exit_code'),0),'natural success')
    require(integer(r.get('elapsed_ms')) and 0<=r['elapsed_ms']<30000,'elapsed bound')
    require(r.get('errors')==[],'runner errors')
    for key,name in [('stdout','stdout.json'),('stderr','stderr.txt')]:
        require(r.get(key+'_file')==name and r.get(key+'_sha256')==sha(receipt.parent/name),key+' capture')
    return check_probe(json.loads((receipt.parent/'stdout.json').read_text()),run_id,luid)
def main():
    a=argparse.ArgumentParser();a.add_argument('receipt',type=pathlib.Path);a.add_argument('--package',required=True,type=pathlib.Path);a.add_argument('--run-id',required=True);a.add_argument('--luid',required=True);a.add_argument('--kmd-sha256',required=True);v=a.parse_args()
    try:
        require(re.fullmatch(r'[0-9a-fA-F]{8}:[0-9a-fA-F]{8}',v.luid) is not None,'LUID syntax')
        require(re.fullmatch(r'[0-9a-fA-F]{64}',v.kmd_sha256) is not None,'driver SHA syntax')
        check_capture(v.receipt,v.package,v.run_id,v.luid,v.kmd_sha256)
        result={'verdict':'PASS','scope':'raw D3DKMT op4 metadata only','run_id':v.run_id,'receipt_sha256':sha(v.receipt)};rc=0
    except Exception as e:result={'verdict':'FAIL','reason':str(e)};rc=1
    print(json.dumps(result));return rc
if __name__=='__main__':sys.exit(main())
