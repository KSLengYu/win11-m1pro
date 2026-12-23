#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Production lifetime boundary with modeled COM/Vulkan/Win32 E2E transport."""
import argparse,hashlib,importlib.util,json,pathlib,re,subprocess
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1]
spec=importlib.util.spec_from_file_location('extract',ROOT/'integration/agx-wddm-query-allocation/run.py');x=importlib.util.module_from_spec(spec);spec.loader.exec_module(x)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def structure(s,name):
 start=s.index('  struct '+name+' ');end=s.index('\n  };',start)+len('\n  };');return s[start:end]
def function(s,name):
 result=x.function(s,name)
 if '::' not in name and result.lstrip().startswith(name+'('):result=s[:s.index(result)].splitlines()[-1]+'\n'+result
 return result
def main():
 p=argparse.ArgumentParser();p.add_argument('--dxvk',required=True);p.add_argument('--output',required=True);a=p.parse_args();d=pathlib.Path(a.dxvk).resolve();out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
 selected=['src/util/util_device_completion.h','src/util/rc/util_rc.h','src/util/rc/util_rc_ptr.h','src/vulkan/vulkan_loader.h','src/vulkan/vulkan_loader.cpp','src/dxvk/dxvk_instance.h','src/dxvk/dxvk_instance.cpp','src/dxvk/dxvk_adapter.cpp','src/dxgi/dxgi_factory.h','src/dxgi/dxgi_factory.cpp','src/dxgi/dxgi_main.cpp','src/d3d11/d3d11_main.cpp']
 files=[d/f for f in selected]+[HERE/f for f in ['run-completion.py','completion-host.cpp','completion-model.cpp','completion-e2e.cpp']]+[ROOT/'umd/compat/aurora_d3d11_factory.c',ROOT/'gpu/dxvk-port/patches/0017-umd-private-instance-completion.patch']
 receipt={'hardware_accessed':False,'scope':'actual private exports, completion owner, production Rc, Instance/Device loader constructors/destructors, Vulkan wrapping-failure blocks and UMD wait; modeled COM/Vulkan discovery/Win32 event transport','source_sha256':{str(f):sha(f) for f in files},'commands':[]}
 try:
  src=(HERE/'completion-host.cpp').read_text()
  completion=(d/'src/util/util_device_completion.h').read_text();src+='\n'+'\n'.join(l for l in completion.splitlines() if not l.startswith('#'))
  header=(d/'src/vulkan/vulkan_loader.h').read_text();loader=(d/'src/vulkan/vulkan_loader.cpp').read_text()
  src+='\nnamespace dxvk::vk {\n'+structure(header,'InstanceLoader')+'\n'+structure(header,'DeviceLoader')+'\n'
  for cls,param,fn in [('InstanceFn','const Rc<LibraryLoader>& library, bool owned, VkInstance instance, std::shared_ptr<DxvkDeviceCompletion> completion = {}','Instance'),('DeviceFn','const Rc<InstanceLoader>& library, bool owned, VkDevice device','Device')]:
   base='InstanceLoader' if cls=='InstanceFn' else 'DeviceLoader'
   src+=f'struct {cls}:{base} {{ {cls}({param}); ~{cls}(); PFN_vkDestroy{fn} vkDestroy{fn}=reinterpret_cast<PFN_vkDestroy{fn}>(sym("vkDestroy{fn}")); }};\n'
  for name in ['InstanceLoader::InstanceLoader','InstanceLoader::sym','DeviceLoader::DeviceLoader','DeviceLoader::sym','InstanceFn::InstanceFn','InstanceFn::~InstanceFn','DeviceFn::DeviceFn','DeviceFn::~DeviceFn']:
   src+=function(loader,name)+'\n'
  src+='}\nusing namespace dxvk;\n'
  instance=(d/'src/dxvk/dxvk_instance.cpp').read_text();adapter=(d/'src/dxvk/dxvk_adapter.cpp').read_text()
  # Copy complete production try/catch blocks, with only imported-instance
  # input modeled as the private owning creation path.
  start=instance.index('    try {\n      m_vki = new vk::InstanceFn');end=instance.index('\n    if (m_debugFlags',start);instance_block=instance[start:end]
  start=adapter.index('    try {\n      vkd = new vk::DeviceFn');end=adapter.index('\n',adapter.index('      throw;\n    }',start)+len('      throw;\n    }'));device_block=adapter[start:end]
  model=(HERE/'completion-model.cpp').read_text().replace('/* INSTANCE_WRAP */','struct {bool instance=false;} args;\n'+instance_block).replace('/* DEVICE_WRAP */',device_block)
  src+=model+'\nextern "C" {\n'
  src+=function((d/'src/dxgi/dxgi_main.cpp').read_text(),'AuroraCreateDXGIFactoryForDeviceV1')+'\n'
  src+=function((d/'src/d3d11/d3d11_main.cpp').read_text(),'AuroraD3D11CreateDeviceV1')+'\n}\n'
  src+='static auto g_pfnCreateDevice = AuroraD3D11CreateDeviceV1;\n'
  umd=(ROOT/'umd/compat/aurora_d3d11_factory.c').read_text()
  src+=function(umd,'npt_d3d11_create_device_internal')+'\n'+function(umd,'npt_d3d11_wait_backend_completion')+'\n'
  src+=(HERE/'completion-e2e.cpp').read_text();(out/'production-completion.cpp').write_text(src)
  # Static owning-source checks supplement the deliberately limited runtime
  # model: first-member order and singleton acquire/release remain essential.
  ih=(d/'src/dxvk/dxvk_instance.h').read_text();private=ih[ih.index('  private:'):];assert private.index('m_completion')<private.index('m_config')
  il=structure(header,'InstanceLoader');fields=il[il.index('protected:'):];assert fields.index('m_completion')<fields.index('m_library');assert 'virtual ~InstanceLoader() = default;' in il
  fc=(d/'src/dxgi/dxgi_factory.cpp').read_text();assert '? Rc<DxvkInstance>(new DxvkInstance(0, completion))' in fc;assert 'if (!m_isolatedInstance)\n      g_dxvkInstance.release();' in fc
  cmd=['clang++','-std=c++17','-pthread','-g','-O1','-fsanitize=address,undefined','-I',str(d),str(out/'production-completion.cpp'),'-o',str(out/'replay')]
  for name,argv in [('build',cmd),('run',[str(out/'replay')])]:
   r=subprocess.run(argv,capture_output=True,text=True,timeout=30);(out/(name+'.log')).write_text(r.stdout+r.stderr);receipt['commands'].append({'argv':argv,'returncode':r.returncode})
   if r.returncode:raise RuntimeError(name+' failed')
  mutants={
   'missing-loader-completion-owner':src.replace(': m_completion(std::move(completion)), m_library(library)',': m_library(library)'),
   'nonvirtual-instance-loader':src.replace('virtual ~InstanceLoader() = default;','~InstanceLoader() = default;'),
   'missing-device-wrap-cleanup':src.replace('      destroy(device, nullptr);','      /* omitted owned VkDevice cleanup */')}
  receipt['regression_mutations']=[]
  for name,mutated in mutants.items():
   assert mutated!=src;source=out/(name+'.cpp');binary=out/name;source.write_text(mutated)
   argv=[str(source) if v==str(out/'production-completion.cpp') else str(binary) if v==str(out/'replay') else v for v in cmd]
   r=subprocess.run(argv,capture_output=True,text=True,timeout=30);(out/(name+'-build.log')).write_text(r.stdout+r.stderr)
   if r.returncode:raise RuntimeError('mutant did not compile '+name)
   r=subprocess.run([str(binary)],capture_output=True,text=True,timeout=5);(out/(name+'-run.log')).write_text(r.stdout+r.stderr)
   if not r.returncode:raise RuntimeError('mutation escaped '+name)
   receipt['regression_mutations'].append({'name':name,'rejected':True,'returncode':r.returncode,'source_sha256':sha(source)})
  receipt['checks']=sum(l.startswith('PASS ') for l in (out/'run.log').read_text().splitlines());receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt.get('checks'),'error':receipt.get('error'),'result':str(out/'result.json')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
