/* SPDX-License-Identifier: MIT */
namespace dxvk {
// Members carrying ownership preserve the production declaration order. Other
// Vulkan discovery/configuration/backend work is represented by fault stages.
struct ModelInstance:RcObject {
 std::shared_ptr<DxvkDeviceCompletion> m_completion;
 Rc<vk::LibraryLoader> m_vkl;
 Rc<vk::InstanceFn> m_vki;
 ModelInstance(std::shared_ptr<DxvkDeviceCompletion> c):m_completion(c),m_vkl(new vk::LibraryLoader()){
  auto instance=new VulkanInstance{owner_id};physical[owner_id]++;
  if(fault==InstanceWrap)fail_next_allocation=true;
  /* INSTANCE_WRAP */
 }
};
struct DxgiFactory {
 unsigned refs=1;
 bool m_isolatedInstance;
 Rc<ModelInstance> m_instance;
 DxgiFactory(UINT,std::shared_ptr<DxvkDeviceCompletion> completion)
   :m_isolatedInstance(bool(completion)),m_instance(new ModelInstance(completion)) {
  if(fault==FactoryConstructor)throw std::runtime_error("factory constructor injected failure");
 }
 HRESULT QueryInterface(REFIID,void **out){if(fault==FactoryQuery)return E_FAIL;*out=this;refs++;return S_OK;}
 void Release(){if(!--refs)delete this;}
};
}
struct FakeDevice {
 unsigned refs=2;
 dxvk::Rc<dxvk::ModelInstance> instance;
 dxvk::Rc<dxvk::vk::DeviceFn> fn;
 FakeDevice(dxvk::Rc<dxvk::ModelInstance> i,dxvk::Rc<dxvk::vk::DeviceFn> f):instance(i),fn(f){}
 void Release(){if(!--refs)delete this;}
};
extern "C" HRESULT AuroraCreateDXGIFactoryForDeviceV1(HANDLE,BOOL*,REFIID,void**);
static HRESULT D3D11InternalCreateDeviceAndSwapChain(IDXGIAdapter*,D3D_DRIVER_TYPE,HMODULE,UINT,const D3D_FEATURE_LEVEL*,UINT,UINT,void*,void*,ID3D11Device **out,D3D_FEATURE_LEVEL*,ID3D11DeviceContext **context,HANDLE event,BOOL *accepted){
 dxvk::Com<dxvk::DxgiFactory> factory;
 HRESULT hr=AuroraCreateDXGIFactoryForDeviceV1(event,accepted,0,reinterpret_cast<void**>(&factory.p));
 if(hr<0)return hr;
 assert(factory->m_isolatedInstance);
 if(fault==Enumeration)return E_FAIL;
 auto vk=factory->m_instance->m_vki;
 auto device=new VulkanDevice{owner_id};logical[owner_id]++;
 dxvk::Rc<dxvk::vk::DeviceFn> vkd;
 if(fault==DeviceWrap)fail_next_allocation=true;
 /* DEVICE_WRAP */
 if(fault==DeviceConstructor)throw std::runtime_error("logical device constructor injected failure");
 if(fault==DeviceQuery)return E_FAIL;
 *out=new FakeDevice(factory->m_instance,vkd);*context=*out;return S_OK;
}
