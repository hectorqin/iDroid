// Would the runtime (metal2vulkan-runtime) take an AHardwareBuffer's dma-buf as a block on this
// driver? It imports a dma-buf only by its own rules (import.rs, floor.rs), which this repeats:
//   1. memory types as floor.rs `choose` picks them: Shared = the first type with HOST_VISIBLE |
//      HOST_CACHED, a host-coherent one first; the dma-buf is refused unless Shared is coherent;
//   2. `dma_buf_type`: the first type the fd's query offers, taken where the buffer (of the
//      runtime's BUFFER_USAGE) lists it and it is host-coherent, or else device-local ones in that
//      type's heap that are host-visible and coherent too;
//   3. the import itself, a buffer on it with the runtime's usage, and a mapped write through
//      the AHardwareBuffer's CPU lock seen by a GPU copy to a second buffer.
//
//   VK_DRIVER_FILES=/path/freedreno.json ahb-rt-rule-probe /path/libvulkan.so.1
#include <vulkan/vulkan.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

struct NativeHandle { int version, numFds, numInts, data[0]; };

#define STEP(...) do { printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { STEP("FAIL %s = %d", #call, r_); return 1; } } while (0)

static const VkBufferUsageFlags kUsage =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

static const VkMemoryPropertyFlags kShared = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: ahb-rt-rule-probe loader\n"); return 2; }
  using GetHandle = const NativeHandle* (*)(const AHardwareBuffer*);
  auto get_handle = reinterpret_cast<GetHandle>(dlsym(dlopen("libnativewindow.so", RTLD_NOW), "AHardwareBuffer_getNativeHandle"));
  if (!get_handle) { STEP("RESULT no: no native handle"); return 3; }

  // A buffer the size of a panel frame, linear, the CPU writes and reads it.
  const uint32_t width = 1170, height = 2532;
  AHardwareBuffer_Desc want = {};
  want.width = width, want.height = height, want.layers = 1, want.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  want.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
               AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
               AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
  AHardwareBuffer* ahb = nullptr;
  if (AHardwareBuffer_allocate(&want, &ahb) != 0) { STEP("FAIL allocate"); return 1; }
  AHardwareBuffer_Desc got = {};
  AHardwareBuffer_describe(ahb, &got);
  const NativeHandle* nh = get_handle(ahb);
  const int fd = nh->data[0];
  const size_t bytes = static_cast<size_t>(got.stride) * 4 * height;
  STEP("ahb %ux%u stride %u: %zu bytes, fd %d", got.width, got.height, got.stride, bytes, fd);

  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VkInstance instance;
  CHECK(reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"))(&ici, nullptr, &instance));
#define INST(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
  INST(vkEnumeratePhysicalDevices);
  INST(vkGetPhysicalDeviceMemoryProperties);
  INST(vkGetPhysicalDeviceQueueFamilyProperties);
  INST(vkCreateDevice);
  INST(vkGetDeviceProcAddr);
  uint32_t n = 1;
  VkPhysicalDevice phys;
  vkEnumeratePhysicalDevices(instance, &n, &phys);
  VkPhysicalDeviceMemoryProperties mem;
  vkGetPhysicalDeviceMemoryProperties(phys, &mem);
  for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
    STEP("type %u: flags %#x heap %u (%s)", i, mem.memoryTypes[i].propertyFlags, mem.memoryTypes[i].heapIndex,
         mem.memoryHeaps[mem.memoryTypes[i].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? "device-local" : "host");

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
  uint32_t family = 0;
  while (family < qn && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
  float prio = 1;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
  const char* exts[] = {"VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                        "VK_EXT_queue_family_foreign"};
  VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  f12.bufferDeviceAddress = VK_TRUE;
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12};
  dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 4, dci.ppEnabledExtensionNames = exts;
  VkDevice dev;
  CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
#define DEV(name) auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(dev, #name))
  DEV(vkGetMemoryFdPropertiesKHR);
  DEV(vkCreateBuffer);
  DEV(vkGetBufferMemoryRequirements);
  DEV(vkAllocateMemory);
  DEV(vkBindBufferMemory);
  DEV(vkMapMemory);
  DEV(vkGetDeviceQueue);
  DEV(vkCreateCommandPool);
  DEV(vkAllocateCommandBuffers);
  DEV(vkBeginCommandBuffer);
  DEV(vkEndCommandBuffer);
  DEV(vkCmdCopyBuffer);
  DEV(vkQueueSubmit);
  DEV(vkQueueWaitIdle);

  // 1. floor.rs `choose`, as the runtime reads it on a device with the floor's buffer usage.
  VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = 65536, bci.usage = kUsage, bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkBuffer probe;
  CHECK(vkCreateBuffer(dev, &bci, nullptr, &probe));
  VkMemoryRequirements preq;
  vkGetBufferMemoryRequirements(dev, probe, &preq);
  const uint32_t usable = preq.memoryTypeBits;
  auto first = [&](VkMemoryPropertyFlags flags) -> int {
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
      if ((usable & (1u << i)) && (mem.memoryTypes[i].propertyFlags & flags) == flags) return int(i);
    return -1;
  };
  int shared = first(kShared | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (shared < 0) shared = first(kShared);
  STEP("usable types %#x; Shared type %d", usable, shared);
  if (shared < 0) { STEP("RESULT no: the runtime finds no Shared type"); return 3; }
  const bool shared_coherent = mem.memoryTypes[shared].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  STEP("Shared type %d host-coherent: %s", shared, shared_coherent ? "yes" : "NO");
  if (!shared_coherent) { STEP("RESULT no: import.rs refuses a dma-buf where Shared is not host-coherent (ImportCoherence)"); return 3; }

  // 2. `dma_buf_type`.
  VkMemoryFdPropertiesKHR fdp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  CHECK(vkGetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp));
  VkExternalMemoryBufferCreateInfo ebi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  ebi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  VkBufferCreateInfo ibi = bci;
  ibi.pNext = &ebi, ibi.size = bytes;
  VkBuffer buf;
  CHECK(vkCreateBuffer(dev, &ibi, nullptr, &buf));
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(dev, buf, &req);
  const uint32_t offered = fdp.memoryTypeBits, listed = req.memoryTypeBits;
  STEP("fd offers types %#x; the buffer lists %#x; needs %llu bytes", offered, listed, (unsigned long long)req.size);
  uint32_t coherent = 0, device_local = 0;
  for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
    auto f = mem.memoryTypes[i].propertyFlags;
    if ((f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
        (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) coherent |= 1u << i;
    if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) device_local |= 1u << i;
  }
  if (!offered) { STEP("RESULT no: the fd's query offers no type"); return 3; }
  const uint32_t lead_bit = __builtin_ctz(offered), lead = 1u << lead_bit;
  int chosen = -1;
  if (listed & coherent & lead) chosen = lead_bit;
  else if (device_local & lead) {
    uint32_t heap = 0;
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
      if (mem.memoryTypes[i].heapIndex == mem.memoryTypes[lead_bit].heapIndex) heap |= 1u << i;
    uint32_t taken = offered & listed & coherent & device_local & heap;
    if (taken) chosen = __builtin_ctz(taken);
  }
  STEP("the dma-buf rule takes type %d", chosen);
  if (chosen < 0) { STEP("RESULT no: dma_buf_type refuses (ImportType)"); return 3; }

  // 3. The import, and a CPU write seen by the GPU.
  VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, imp.fd = dup(fd);
  VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &imp};
  flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
  mai.allocationSize = req.size, mai.memoryTypeIndex = chosen;
  VkDeviceMemory memory;
  CHECK(vkAllocateMemory(dev, &mai, nullptr, &memory));
  CHECK(vkBindBufferMemory(dev, buf, memory, 0));
  STEP("imported the dma-buf as a block and bound a buffer of the runtime's usage on it");

  // A source buffer the GPU copies from, written here; the AHB then reads what the GPU wrote.
  VkBuffer src;
  VkBufferCreateInfo sbi = bci;
  sbi.size = bytes;
  CHECK(vkCreateBuffer(dev, &sbi, nullptr, &src));
  VkMemoryRequirements sreq;
  vkGetBufferMemoryRequirements(dev, src, &sreq);
  uint32_t stype = 0;
  while (!((sreq.memoryTypeBits & (1u << shared)) && (stype = shared, true))) ++stype;
  VkMemoryAllocateFlagsInfo sflags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
  sflags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo smai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &sflags};
  smai.allocationSize = sreq.size, smai.memoryTypeIndex = stype;
  VkDeviceMemory smem;
  CHECK(vkAllocateMemory(dev, &smai, nullptr, &smem));
  CHECK(vkBindBufferMemory(dev, src, smem, 0));
  void* sp = nullptr;
  CHECK(vkMapMemory(dev, smem, 0, VK_WHOLE_SIZE, 0, &sp));
  memset(sp, 0x5a, bytes);

  VkQueue queue;
  vkGetDeviceQueue(dev, family, 0, &queue);
  VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.queueFamilyIndex = family;
  VkCommandPool pool;
  CHECK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
  VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
  VkCommandBuffer cb;
  CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
  VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  CHECK(vkBeginCommandBuffer(cb, &bi));
  VkBufferCopy region = {0, 0, bytes};
  vkCmdCopyBuffer(cb, src, buf, 1, &region);
  CHECK(vkEndCommandBuffer(cb));
  VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &cb;
  CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
  CHECK(vkQueueWaitIdle(queue));

  void* map = nullptr;
  if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &map) != 0 || !map) { STEP("FAIL lock"); return 1; }
  const uint8_t* px = static_cast<const uint8_t*>(map);
  size_t bad = 0;
  for (size_t i = 0; i < bytes; i += 4093) bad += px[i] != 0x5a;
  AHardwareBuffer_unlock(ahb, nullptr);
  STEP("%zu of %zu sampled bytes differ", bad, (bytes + 4092) / 4093);
  STEP(bad == 0 ? "RESULT yes: the runtime's rules take this AHardwareBuffer's dma-buf, and the GPU's writes reach it"
                : "RESULT no: the GPU's writes did not reach the buffer");
  return bad == 0 ? 0 : 4;
}
