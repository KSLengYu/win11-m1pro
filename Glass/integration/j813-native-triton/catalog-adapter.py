#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare/check exact SHA256 catalog membership; never signs or contacts Windows."""
import argparse, hashlib, json, subprocess
from pathlib import Path
def need(v,s):
 if not v:raise ValueError(s)
def sha(b):return hashlib.sha256(b).hexdigest()
def node(b,at=0):
 need(at+2<=len(b),'DER bounds');tag=b[at];n=b[at+1];p=at+2
 if n&128:
  k=n&127;need(0<k<=4 and p+k<=len(b),'DER length');n=int.from_bytes(b[p:p+k],'big');p+=k
 end=p+n;need(end<=len(b),'DER value bounds');children=[]
 if tag&32:
  q=p
  while q<end:x,q=node(b,q);children.append(x)
  need(q==end,'DER children')
 return {'tag':tag,'value':b[p:end],'children':children},end
def oid(n,h):return n['tag']==6 and n['value'].hex()==h
def content(blob,want):
 need(0<len(blob)<=1048576,'bounded DER');root,end=node(blob);need(end==len(blob) and root['tag']==48,'catalog envelope')
 top=root['children'];need(len(top)==2 and oid(top[0],'2a864886f70d010702') and top[1]['tag']==160 and len(top[1]['children'])==1,'PKCS7 signedData')
 sd=top[1]['children'][0]['children'];need(len(sd)>=4,'signedData fields');ci=sd[2]['children']
 need(len(ci)==2 and oid(ci[0],want) and len(ci[1]['children'])==1,'content type');return ci[1]['children'][0]
def indirect(n):
 parts=n['children'];need(n['tag']==48 and len(parts)==2,'indirect shape')
 kind=parts[0]['children'][0];key='pe' if oid(kind,'2b06010401823702010f') else 'raw' if oid(kind,'2b060104018237020119') else None
 need(key is not None,'known SIP kind');dg=parts[1]['children'];alg=dg[0]['children']
 need(len(dg)==2 and oid(alg[0],'608648016503040201') and dg[1]['tag']==4 and len(dg[1]['value'])==32,'SHA256 digest')
 return key,dg[1]['value'].hex()
def check(blob,plan):
 ctl=content(blob,'2b0601040182370a01')['children'];need(len(ctl)==6 and ctl[4]['tag']==48,'CTL structure')
 wanted={(r['kind'],r['catalog_digest']) for r in plan['members'].values()};need(len(wanted)==len(plan['members'])==8,'eight unique expected contents')
 rows=ctl[4]['children'];need(len(rows)==2*len(wanted),'eight SHA256 plus eight compatibility tags');found=set();compat=set()
 for row in rows:
  fields=row['children'];need(len(fields)==2 and fields[0]['tag']==4 and fields[1]['tag']==49,'CTL member');subject=fields[0]['value'];values=[]
  for attr in fields[1]['children']:
   vals=attr['children'];need(len(vals)==2 and vals[1]['tag']==49,'member attr')
   if oid(vals[0],'2b060104018237020104'):values+=vals[1]['children']
   else:need(oid(vals[0],'2b0601040182370c0203'),'known member attribute')
  if not values:
   need(len(subject)==20 and subject not in compat,'unique compatibility member');compat.add(subject);continue
  need(len(values)==1,'one indirect digest');v=indirect(values[0]);need(len(subject)==32 and subject.hex()==v[1] and v not in found,'unique member digest');found.add(v)
 need(found==wanted and len(compat)==len(wanted),'exact candidate membership')
 return {'members':len(found),'sha256':sha(blob),'scope':'exact content membership only; signature and Windows trust are separate'}
def main():
 ap=argparse.ArgumentParser();g=ap.add_mutually_exclusive_group(required=True);g.add_argument('--prepare',type=Path);g.add_argument('--check',type=Path);ap.add_argument('--plan',type=Path);ap.add_argument('--plan-sha256');ap.add_argument('--out',type=Path,required=True);a=ap.parse_args();a.out.mkdir(parents=True,exist_ok=False)
 if a.check:
  need(a.plan is not None and a.plan_sha256 is not None and sha(a.plan.read_bytes())==a.plan_sha256,'explicit reviewed plan hash required');r=check(a.check.read_bytes(),json.loads(a.plan.read_text()));(a.out/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r));return
 import package_adapter as package
 m=package.validate(a.prepare);rows={};commands=[];tool=Path('/opt/homebrew/bin/osslsigncode');tool_before=sha(tool.read_bytes())
 for name in m['catalog_members']:
  p=a.prepare/'driver'/name;b=p.read_bytes()
  if name.endswith(('.dll','.sys')):
   out=a.out/(name+'.spc');cmd=[str(tool),'extract-data','-h','sha256','-in',str(p),'-out',str(out)];r=subprocess.run(cmd,capture_output=True,text=True);(a.out/(name+'.log')).write_text(r.stdout+r.stderr);need(r.returncode==0,'extract PE SIP '+name);kind,digest=indirect(content(out.read_bytes(),'2b060104018237020104'));need(kind=='pe','PE SIP')
   commands.append({'argv':cmd,'returncode':r.returncode,'indirect_data_sha256':sha(out.read_bytes())})
  else:kind,digest='raw',sha(b)
  rows[name]={'length':len(b),'file_sha256':sha(b),'kind':kind,'catalog_digest':digest}
 need(tool_before==sha(tool.read_bytes()),'digest tool changed')
 plan={'schema':'j813-native-triton-catalog-plan-v1','package_manifest_sha256':sha((a.prepare/'package-manifest.json').read_bytes()),'cdf_sha256':sha((a.prepare/'AppleAgxNativeTriton.cdf').read_bytes()),'members':rows,'digest_tool':{'path':str(tool),'sha256':tool_before},'commands':commands,'catalog_generated':False,'signed':False,'Windows_trusted':False}
 (a.out/'catalog-plan.json').write_text(json.dumps(plan,indent=2,sort_keys=True)+'\n');print(json.dumps({'result':'PASS_CATALOG_INPUTS','members':len(rows),'plan_sha256':sha((a.out/'catalog-plan.json').read_bytes())}))
if __name__=='__main__':main()
