import ctypes
import sys

import bpy

WINDOWS = sys.platform == "win32"
RUNTIMES = {
    "CUDA": (("nvcuda.dll",) if WINDOWS else ("libcuda.so.1",),
             "cuInit", "cuDeviceGetCount", "cuDeviceGet", "cuDeviceGetPCIBusId", "cuDeviceTotalMem_v2"),
    "HIP": (("amdhip64_7.dll", "amdhip64_6.dll") if WINDOWS else ("libamdhip64.so.7", "libamdhip64.so.6"),
            "hipInit", "hipGetDeviceCount", "hipDeviceGet", "hipDeviceGetPCIBusId", "hipDeviceTotalMem"),
}
VULKAN_CPU = 4
VULKAN_DEVICE_LOCAL = 1


class ApplicationInfo(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("pApplicationName", ctypes.c_char_p),
                ("applicationVersion", ctypes.c_uint32), ("pEngineName", ctypes.c_char_p), ("engineVersion", ctypes.c_uint32),
                ("apiVersion", ctypes.c_uint32)]


class InstanceCreateInfo(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("flags", ctypes.c_uint32),
                ("pApplicationInfo", ctypes.POINTER(ApplicationInfo)), ("enabledLayerCount", ctypes.c_uint32),
                ("ppEnabledLayerNames", ctypes.c_void_p), ("enabledExtensionCount", ctypes.c_uint32),
                ("ppEnabledExtensionNames", ctypes.c_void_p)]


class ExtensionProperties(ctypes.Structure):
    _fields_ = [("extensionName", ctypes.c_char * 256), ("specVersion", ctypes.c_uint32)]


class PciBusInfo(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("pciDomain", ctypes.c_uint32), ("pciBus", ctypes.c_uint32),
                ("pciDevice", ctypes.c_uint32), ("pciFunction", ctypes.c_uint32)]


class Properties2(ctypes.Structure):
    _fields_ = [("sType", ctypes.c_int), ("pNext", ctypes.c_void_p), ("apiVersion", ctypes.c_uint32), ("driverVersion", ctypes.c_uint32),
                ("vendorID", ctypes.c_uint32), ("deviceID", ctypes.c_uint32), ("deviceType", ctypes.c_int),
                ("deviceName", ctypes.c_char * 256), ("rest", ctypes.c_uint8 * 4096)]


class MemoryHeap(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint64), ("flags", ctypes.c_uint32)]


class MemoryProperties(ctypes.Structure):
    _fields_ = [("memoryTypeCount", ctypes.c_uint32), ("memoryTypes", ctypes.c_uint32 * 64), ("memoryHeapCount", ctypes.c_uint32),
                ("memoryHeaps", MemoryHeap * 16)]


def load(names):
    for name in names:
        try:
            return ctypes.CDLL(name)
        except OSError:
            pass
    return None


def runtime_gpus(kind):
    names, init, count_of, get, bus_of, memory_of = RUNTIMES[kind]
    runtime = load(names)
    found = {}
    count = ctypes.c_int()
    if runtime is None or getattr(runtime, init)(0) or getattr(runtime, count_of)(ctypes.byref(count)):
        return found
    for ordinal in range(count.value):
        device = ctypes.c_int()
        bus = ctypes.create_string_buffer(32)
        memory = ctypes.c_size_t()
        if getattr(runtime, get)(ctypes.byref(device), ordinal) or getattr(runtime, bus_of)(bus, 32, device) \
                or getattr(runtime, memory_of)(ctypes.byref(memory), device):
            continue
        found[bus.value.decode().lower().rsplit(".", 1)[0]] = (ordinal, memory.value)
    return found


def has_pci_bus_info(vulkan, device):
    count = ctypes.c_uint32()
    vulkan.vkEnumerateDeviceExtensionProperties(device, None, ctypes.byref(count), None)
    extensions = (ExtensionProperties * count.value)()
    vulkan.vkEnumerateDeviceExtensionProperties(device, None, ctypes.byref(count), extensions)
    return any(extension.extensionName == b"VK_EXT_pci_bus_info" for extension in extensions[:count.value])


def vulkan_gpus():
    vulkan = load(("vulkan-1.dll",) if WINDOWS else ("libvulkan.so.1",))
    found = {}
    if vulkan is None:
        return found
    application = ApplicationInfo(sType=0, pApplicationName=b"Rendavia", apiVersion=(1 << 22) | (1 << 12))
    create = InstanceCreateInfo(sType=1, pApplicationInfo=ctypes.pointer(application))
    instance = ctypes.c_void_p()
    if vulkan.vkCreateInstance(ctypes.byref(create), None, ctypes.byref(instance)):
        return found
    count = ctypes.c_uint32()
    vulkan.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), None)
    devices = (ctypes.c_void_p * count.value)()
    vulkan.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), devices)
    for handle in devices[:count.value]:
        device = ctypes.c_void_p(handle)
        if not has_pci_bus_info(vulkan, device):
            continue
        pci = PciBusInfo(sType=1000212000)
        properties = Properties2(sType=1000059001, pNext=ctypes.cast(ctypes.pointer(pci), ctypes.c_void_p))
        vulkan.vkGetPhysicalDeviceProperties2(device, ctypes.byref(properties))
        if properties.deviceType == VULKAN_CPU:
            continue
        memory = MemoryProperties()
        vulkan.vkGetPhysicalDeviceMemoryProperties(device, ctypes.byref(memory))
        local = sum(heap.size for heap in memory.memoryHeaps[:memory.memoryHeapCount] if heap.flags & VULKAN_DEVICE_LOCAL)
        location = f"{pci.pciDomain:04x}:{pci.pciBus:02x}:{pci.pciDevice:02x}"
        found.setdefault(location, ["CPU", 0, local, properties.deviceName.decode(errors="replace")])
    vulkan.vkDestroyInstance(instance, None)
    return found


#! Cycles names a device <kind>_<name>_<PCI location> and an OptiX device the same with _OptiX after it.
def location(device):
    return device.id.removesuffix("_OptiX").rsplit("_", 1)[1].lower()


#! Eevee and NoorRay render on every Vulkan GPU; Cycles renders on a GPU only with OptiX, CUDA or HIP, and else on the CPU.
gpus = vulkan_gpus()
preferences = bpy.context.preferences.addons["cycles"].preferences
optix = {location(device) for device in preferences.get_devices_for_type("OPTIX") if device.type == "OPTIX"}
for kind in ("CUDA", "HIP"):
    runtime = runtime_gpus(kind)
    cycles = [device for device in preferences.get_devices_for_type(kind) if device.type == kind]
    for position, device in enumerate(cycles):
        place = location(device)
        known = gpus.get(place, ["CPU", 0, 0, device.name])
        ordinal, memory = runtime.get(place, (position, known[2]))
        gpus[place] = ["OPTIX" if place in optix else kind, ordinal, memory, device.name]
for place, (backend, ordinal, memory, name) in sorted(gpus.items()):
    print(f"Rendavia device: {backend} {ordinal} {memory} {place} {name}", flush=True)
