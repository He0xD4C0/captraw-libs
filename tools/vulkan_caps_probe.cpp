// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Framework-free Vulkan capability probe for the CaptRAW kernel GPU pilot.
// It does not include Vulkan SDK headers and does not link a Vulkan loader:
// it dynamically loads vulkan-1.dll / libvulkan.so.1 / MoltenVK at runtime and
// resolves only six core entry points. The small ABI declarations below were
// checked against Vulkan-Headers 1.4.341 layout (64-bit host):
//   VkApplicationInfo 48, VkInstanceCreateInfo 64, VkPhysicalDeviceProperties
//   824, VkQueueFamilyProperties 24, VkPhysicalDeviceMemoryProperties 520.
// This is a capability/enumeration tool only, not a renderer, compute
// pipeline or hardware performance claim.
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#  include <windows.h>
#elif defined(__APPLE__) || defined(__unix__)
#  include <dlfcn.h>
#endif

namespace {

static_assert(sizeof(void*) == 8u, "Vulkan probe supports 64-bit hosts");

constexpr std::uint32_t kVkSuccess = 0u;
constexpr std::uint32_t kVkStructureTypeApplicationInfo = 0u;
constexpr std::uint32_t kVkStructureTypeInstanceCreateInfo = 1u;
constexpr std::uint32_t kVkApiVersion11 =
    (1u << 22u) | (1u << 12u) | 0u;
constexpr std::uint32_t kVkQueueComputeBit = 0x2u;
constexpr std::uint32_t kVkMemoryHeapDeviceLocalBit = 0x1u;
constexpr std::uint32_t kVkMemoryPropertyDeviceLocalBit = 0x1u;
constexpr std::uint32_t kVkMemoryPropertyHostVisibleBit = 0x2u;
constexpr std::uint32_t kVkMemoryPropertyHostCoherentBit = 0x4u;
constexpr std::uint32_t kVkMemoryPropertyHostCachedBit = 0x8u;
constexpr std::uint32_t kVkPhysicalDeviceTypeCpu = 4u;

struct AppInfo {
    std::uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    std::uint32_t applicationVersion;
    const char* pEngineName;
    std::uint32_t engineVersion;
    std::uint32_t apiVersion;
};

struct InstanceCreateInfo {
    std::uint32_t sType;
    const void* pNext;
    std::uint32_t flags;
    const AppInfo* pApplicationInfo;
    std::uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    std::uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct QueueFamilyProperties {
    std::uint32_t queueFlags;
    std::uint32_t queueCount;
    std::uint32_t timestampValidBits;
    std::uint32_t minImageTransferGranularity[3];
};

struct MemoryType {
    std::uint32_t propertyFlags;
    std::uint32_t heapIndex;
};

struct MemoryHeap {
    std::uint64_t size;
    std::uint32_t flags;
    std::uint32_t reserved;
};

struct MemoryProperties {
    std::uint32_t memoryTypeCount;
    MemoryType memoryTypes[32];
    std::uint32_t memoryHeapCount;
    MemoryHeap memoryHeaps[16];
};

static_assert(sizeof(AppInfo) == 48u, "VkApplicationInfo ABI");
static_assert(sizeof(InstanceCreateInfo) == 64u, "VkInstanceCreateInfo ABI");
static_assert(sizeof(QueueFamilyProperties) == 24u,
              "VkQueueFamilyProperties ABI");
static_assert(sizeof(MemoryType) == 8u, "VkMemoryType ABI");
static_assert(sizeof(MemoryHeap) == 16u, "VkMemoryHeap ABI");
static_assert(sizeof(MemoryProperties) == 520u,
              "VkPhysicalDeviceMemoryProperties ABI");
static_assert(offsetof(MemoryProperties, memoryHeapCount) == 260u,
              "VkPhysicalDeviceMemoryProperties heap count");
static_assert(offsetof(MemoryProperties, memoryHeaps) == 264u,
              "VkPhysicalDeviceMemoryProperties heaps");

constexpr std::size_t kPhysicalDevicePropertiesBytes = 824u;

using CreateInstanceFn = std::uint32_t (*)(
    const InstanceCreateInfo*, const void*, void**);
using DestroyInstanceFn = void (*)(void*, const void*);
using EnumeratePhysicalDevicesFn = std::uint32_t (*)(
    void*, std::uint32_t*, void**);
using GetPhysicalDevicePropertiesFn = void (*)(void*, void*);
using GetQueueFamilyPropertiesFn = void (*)(
    void*, std::uint32_t*, QueueFamilyProperties*);
using GetMemoryPropertiesFn = void (*)(void*, MemoryProperties*);
using EnumerateInstanceVersionFn = std::uint32_t (*)(std::uint32_t*);

std::uint32_t readU32(const void* base, std::size_t offset) noexcept {
    std::uint32_t value = 0;
    std::memcpy(&value, static_cast<const std::uint8_t*>(base) + offset,
                sizeof(value));
    return value;
}

std::string formatVersion(std::uint32_t version) {
    std::ostringstream out;
    out << ((version >> 22u) & 0x7Fu) << '.'
        << ((version >> 12u) & 0x3FFu) << '.'
        << (version & 0xFFFu);
    return out.str();
}

std::string typeName(std::uint32_t type) {
    switch (type) {
        case 0u: return "Other";
        case 1u: return "IntegratedGpu";
        case 2u: return "DiscreteGpu";
        case 3u: return "VirtualGpu";
        case 4u: return "Cpu";
        default: return "Unknown";
    }
}

bool containsIgnoreCase(const std::string& text, const char* needle) {
    std::string lowered = text;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return lowered.find(needle) != std::string::npos;
}

void* openVulkanLoader(std::string& chosenName,
                       const std::string& explicitPath) {
#if defined(_WIN32)
    if (!explicitPath.empty()) {
        HMODULE explicitHandle = LoadLibraryExA(
            explicitPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (explicitHandle == nullptr) return nullptr;
        chosenName = explicitPath;
        return reinterpret_cast<void*>(explicitHandle);
    }
    HMODULE handle = LoadLibraryA("vulkan-1.dll");
    if (handle == nullptr) return nullptr;
    chosenName = "vulkan-1.dll";
    return reinterpret_cast<void*>(handle);
#elif defined(__APPLE__) || defined(__unix__)
    if (!explicitPath.empty()) {
        void* explicitHandle = dlopen(explicitPath.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (explicitHandle == nullptr) return nullptr;
        chosenName = explicitPath;
        return explicitHandle;
    }
    const char* names[] = {
        "libvulkan.so.1", "libvulkan.so", "libMoltenVK.dylib",
        "libvulkan.dylib"};
    for (const char* name : names) {
        void* handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            chosenName = name;
            return handle;
        }
    }
    return nullptr;
#else
    (void)chosenName;
    return nullptr;
#endif
}

void closeVulkanLoader(void* loader) {
    if (loader == nullptr) return;
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(loader));
#elif defined(__APPLE__) || defined(__unix__)
    dlclose(loader);
#endif
}

void* resolveSymbol(void* loader, const char* name) {
    if (loader == nullptr) return nullptr;
#if defined(_WIN32)
    FARPROC procedure = GetProcAddress(static_cast<HMODULE>(loader), name);
    void* raw = nullptr;
    static_assert(sizeof(procedure) == sizeof(raw), "pointer size");
    std::memcpy(&raw, &procedure, sizeof(raw));
    return raw;
#elif defined(__APPLE__) || defined(__unix__)
    return dlsym(loader, name);
#else
    (void)name;
    return nullptr;
#endif
}

template <typename Fn>
bool loadFunction(void* loader, const char* name, Fn& fn) {
    void* raw = resolveSymbol(loader, name);
    if (raw == nullptr) return false;
    static_assert(sizeof(fn) == sizeof(raw), "function pointer size");
    std::memcpy(&fn, &raw, sizeof(fn));
    return true;
}

struct QueueFamilySummary {
    std::uint32_t index = 0;
    std::uint32_t flags = 0;
    std::uint32_t queueCount = 0;
};

struct DeviceSummary {
    std::string name;
    std::uint32_t type = 0;
    std::uint32_t apiVersion = 0;
    std::uint32_t driverVersion = 0;
    std::uint32_t vendorId = 0;
    std::uint32_t deviceId = 0;
    bool software = false;
    bool hardwareEligible = false;
    std::vector<QueueFamilySummary> queues;
    std::vector<MemoryType> memoryTypes;
    std::vector<MemoryHeap> memoryHeaps;
};

std::string jsonEscape(const std::string& input) {
    std::ostringstream out;
    for (const unsigned char c : input) {
        switch (c) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20u) {
                    out << "\\u" << std::hex << std::setw(4)
                        << std::setfill('0') << static_cast<int>(c) << std::dec;
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    return out.str();
}

void printUsage(std::ostream& out) {
    out << "usage: captraw_vulkan_caps_probe [--json] [--require-hardware]\n"
           "       [--loader <explicit-loader-path>]\n"
           "       captraw_vulkan_caps_probe --help\n";
}

std::string formatBytes(std::uint64_t bytes) {
    std::ostringstream out;
    out << bytes;
    return out.str();
}

void printText(const std::string& loaderName, bool loaderVersionKnown,
               std::uint32_t loaderVersion, const std::vector<DeviceSummary>& devices) {
    std::cout << "loader: present (" << loaderName << ")\n";
    if (loaderVersionKnown) {
        std::cout << "loaderApiVersion: " << formatVersion(loaderVersion)
                  << " (0x" << std::hex << loaderVersion << std::dec << ")\n";
    } else {
        std::cout << "loaderApiVersion: unknown (vkEnumerateInstanceVersion unavailable)\n";
    }
    std::cout << "instanceApiVersion: 1.1.0\n";
    std::cout << "physicalDeviceCount: " << devices.size() << "\n";
    for (std::size_t index = 0u; index < devices.size(); ++index) {
        const DeviceSummary& device = devices[index];
        std::cout << "device[" << index << "]:\n";
        std::cout << "  name: " << device.name << "\n";
        std::cout << "  type: " << typeName(device.type) << "\n";
        std::cout << "  apiVersion: " << formatVersion(device.apiVersion)
                  << " driverVersion: " << formatVersion(device.driverVersion)
                  << "\n";
        std::cout << "  vendor: 0x" << std::hex << device.vendorId
                  << " device: 0x" << device.deviceId << std::dec << "\n";
        std::cout << "  software: " << (device.software ? "true" : "false")
                  << " hardwareEligible: "
                  << (device.hardwareEligible ? "true" : "false") << "\n";
        std::cout << "  queueFamilies: " << device.queues.size() << "\n";
        for (const QueueFamilySummary& queue : device.queues) {
            std::cout << "    queue[" << queue.index << "]: flags=0x"
                      << std::hex << queue.flags << std::dec
                      << " count=" << queue.queueCount
                      << " compute=" << ((queue.flags & kVkQueueComputeBit) != 0u
                                           ? "true" : "false")
                      << "\n";
        }
        std::cout << "  memoryTypes: " << device.memoryTypes.size()
                  << " memoryHeaps: " << device.memoryHeaps.size() << "\n";
        for (std::size_t heap = 0u; heap < device.memoryHeaps.size(); ++heap) {
            const MemoryHeap& info = device.memoryHeaps[heap];
            std::cout << "    heap[" << heap << "]: size="
                      << formatBytes(info.size) << " flags=0x" << std::hex
                      << info.flags << std::dec
                      << " deviceLocal="
                      << ((info.flags & kVkMemoryHeapDeviceLocalBit) != 0u
                              ? "true" : "false")
                      << "\n";
        }
        for (std::size_t type = 0u; type < device.memoryTypes.size(); ++type) {
            const MemoryType& info = device.memoryTypes[type];
            std::cout << "    type[" << type << "]: flags=0x" << std::hex
                      << info.propertyFlags << std::dec
                      << " heap=" << info.heapIndex
                      << " deviceLocal="
                      << ((info.propertyFlags &
                           kVkMemoryPropertyDeviceLocalBit) != 0u
                              ? "true" : "false")
                      << " hostVisible="
                      << ((info.propertyFlags &
                           kVkMemoryPropertyHostVisibleBit) != 0u
                              ? "true" : "false")
                      << " hostCoherent="
                      << ((info.propertyFlags &
                           kVkMemoryPropertyHostCoherentBit) != 0u
                              ? "true" : "false")
                      << " hostCached="
                      << ((info.propertyFlags &
                           kVkMemoryPropertyHostCachedBit) != 0u
                              ? "true" : "false")
                      << "\n";
        }
    }
}

void printJson(const std::string& loaderName, bool loaderVersionKnown,
               std::uint32_t loaderVersion,
               const std::vector<DeviceSummary>& devices) {
    std::cout << "{\"loader\":{\"present\":true,\"name\":\""
              << jsonEscape(loaderName) << "\",\"apiVersion\":";
    if (loaderVersionKnown) {
        std::cout << "\"" << formatVersion(loaderVersion) << "\"";
    } else {
        std::cout << "null";
    }
    std::cout << "},\"instanceApiVersion\":\"1.1.0\",\"physicalDeviceCount\":"
              << devices.size() << ",\"devices\":[";
    for (std::size_t index = 0u; index < devices.size(); ++index) {
        if (index != 0u) std::cout << ',';
        const DeviceSummary& device = devices[index];
        std::cout << "{\"name\":\"" << jsonEscape(device.name)
                  << "\",\"type\":\"" << typeName(device.type)
                  << "\",\"apiVersion\":\"" << formatVersion(device.apiVersion)
                  << "\",\"driverVersion\":\""
                  << formatVersion(device.driverVersion)
                  << "\",\"vendorId\":" << device.vendorId
                  << ",\"deviceId\":" << device.deviceId
                  << ",\"software\":" << (device.software ? "true" : "false")
                  << ",\"hardwareEligible\":"
                  << (device.hardwareEligible ? "true" : "false")
                  << ",\"queues\":[";
        for (std::size_t q = 0u; q < device.queues.size(); ++q) {
            if (q != 0u) std::cout << ',';
            std::cout << "{\"index\":" << device.queues[q].index
                      << ",\"flags\":" << device.queues[q].flags
                      << ",\"count\":" << device.queues[q].queueCount << "}";
        }
        std::cout << "],\"memoryTypes\":[";
        for (std::size_t t = 0u; t < device.memoryTypes.size(); ++t) {
            if (t != 0u) std::cout << ',';
            std::cout << "{\"flags\":" << device.memoryTypes[t].propertyFlags
                      << ",\"heap\":" << device.memoryTypes[t].heapIndex
                      << "}";
        }
        std::cout << "],\"memoryHeaps\":[";
        for (std::size_t h = 0u; h < device.memoryHeaps.size(); ++h) {
            if (h != 0u) std::cout << ',';
            std::cout << "{\"size\":" << device.memoryHeaps[h].size
                      << ",\"flags\":" << device.memoryHeaps[h].flags << "}";
        }
        std::cout << "]}";
    }
    std::cout << "]}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json = false;
    bool requireHardware = false;
    std::string explicitLoader;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout);
            return 0;
        }
        if (argument == "--json") {
            json = true;
            continue;
        }
        if (argument == "--require-hardware") {
            requireHardware = true;
            continue;
        }
        if (argument == "--loader") {
            if (index + 1 >= argc || argv[index + 1] == nullptr ||
                argv[index + 1][0] == '\0') {
                printUsage(std::cerr);
                return 2;
            }
            explicitLoader = argv[++index];
            continue;
        }
        printUsage(std::cerr);
        return 2;
    }

    std::string loaderName;
    void* const loader = openVulkanLoader(loaderName, explicitLoader);
    if (loader == nullptr) {
        std::cerr << "vulkan_caps_probe: Vulkan loader not found "
                     "(vulkan-1.dll / libvulkan.so.1 / MoltenVK)\n";
        return 3;
    }

    CreateInstanceFn createInstance = nullptr;
    DestroyInstanceFn destroyInstance = nullptr;
    EnumeratePhysicalDevicesFn enumerateDevices = nullptr;
    GetPhysicalDevicePropertiesFn getProperties = nullptr;
    GetQueueFamilyPropertiesFn getQueueFamilies = nullptr;
    GetMemoryPropertiesFn getMemoryProperties = nullptr;
    if (!loadFunction(loader, "vkCreateInstance", createInstance) ||
        !loadFunction(loader, "vkDestroyInstance", destroyInstance) ||
        !loadFunction(loader, "vkEnumeratePhysicalDevices", enumerateDevices) ||
        !loadFunction(loader, "vkGetPhysicalDeviceProperties", getProperties) ||
        !loadFunction(loader, "vkGetPhysicalDeviceQueueFamilyProperties",
                      getQueueFamilies) ||
        !loadFunction(loader, "vkGetPhysicalDeviceMemoryProperties",
                      getMemoryProperties)) {
        std::cerr << "vulkan_caps_probe: required Vulkan 1.0 entry points missing\n";
        closeVulkanLoader(loader);
        return 3;
    }
    EnumerateInstanceVersionFn enumerateVersion = nullptr;
    bool loaderVersionKnown = false;
    std::uint32_t loaderVersion = 0u;
    if (loadFunction(loader, "vkEnumerateInstanceVersion", enumerateVersion) &&
        enumerateVersion(&loaderVersion) == kVkSuccess) {
        loaderVersionKnown = true;
    }

    AppInfo appInfo{};
    appInfo.sType = kVkStructureTypeApplicationInfo;
    appInfo.pApplicationName = "captraw-vulkan-caps-probe";
    appInfo.applicationVersion = 1u;
    appInfo.pEngineName = "CaptRAW";
    appInfo.engineVersion = 1u;
    appInfo.apiVersion = kVkApiVersion11;
    InstanceCreateInfo createInfo{};
    createInfo.sType = kVkStructureTypeInstanceCreateInfo;
    createInfo.pApplicationInfo = &appInfo;
    void* instance = nullptr;
    const std::uint32_t createResult = createInstance(&createInfo, nullptr, &instance);
    if (createResult != kVkSuccess || instance == nullptr) {
        std::cerr << "vulkan_caps_probe: vkCreateInstance failed (VkResult="
                  << createResult << ")\n";
        closeVulkanLoader(loader);
        return 4;
    }

    std::uint32_t deviceCount = 0u;
    std::uint32_t enumerateResult =
        enumerateDevices(instance, &deviceCount, nullptr);
    if (enumerateResult != kVkSuccess) {
        std::cerr << "vulkan_caps_probe: device count query failed (VkResult="
                  << enumerateResult << ")\n";
        destroyInstance(instance, nullptr);
        closeVulkanLoader(loader);
        return 4;
    }
    std::vector<void*> physicalDevices(deviceCount);
    if (deviceCount != 0u) {
        enumerateResult =
            enumerateDevices(instance, &deviceCount, physicalDevices.data());
        if (enumerateResult != kVkSuccess) {
            std::cerr << "vulkan_caps_probe: device list query failed (VkResult="
                      << enumerateResult << ")\n";
            destroyInstance(instance, nullptr);
            closeVulkanLoader(loader);
            return 4;
        }
        physicalDevices.resize(deviceCount);
    }

    std::vector<DeviceSummary> devices;
    devices.reserve(physicalDevices.size());
    for (void* const physicalDevice : physicalDevices) {
        alignas(8) std::uint8_t properties[kPhysicalDevicePropertiesBytes] = {};
        getProperties(physicalDevice, properties);
        DeviceSummary summary;
        summary.apiVersion = readU32(properties, 0u);
        summary.driverVersion = readU32(properties, 4u);
        summary.vendorId = readU32(properties, 8u);
        summary.deviceId = readU32(properties, 12u);
        summary.type = readU32(properties, 16u);
        const char* name = reinterpret_cast<const char*>(properties + 20u);
        std::size_t nameLength = 0u;
        while (nameLength < 256u && name[nameLength] != '\0') {
            ++nameLength;
        }
        summary.name.assign(name, nameLength);
        summary.software =
            summary.type == kVkPhysicalDeviceTypeCpu ||
            containsIgnoreCase(summary.name, "llvmpipe") ||
            containsIgnoreCase(summary.name, "lavapipe") ||
            containsIgnoreCase(summary.name, "swiftshader");
        summary.hardwareEligible = !summary.software;

        std::uint32_t familyCount = 0u;
        getQueueFamilies(physicalDevice, &familyCount, nullptr);
        std::vector<QueueFamilyProperties> families(familyCount);
        if (familyCount != 0u) {
            getQueueFamilies(physicalDevice, &familyCount, families.data());
            families.resize(familyCount);
        }
        for (std::uint32_t index = 0u; index < familyCount; ++index) {
            QueueFamilySummary queue;
            queue.index = index;
            queue.flags = families[index].queueFlags;
            queue.queueCount = families[index].queueCount;
            summary.queues.push_back(queue);
        }

        MemoryProperties memory{};
        getMemoryProperties(physicalDevice, &memory);
        const std::uint32_t typeCount =
            (std::min)(memory.memoryTypeCount, 32u);
        const std::uint32_t heapCount =
            (std::min)(memory.memoryHeapCount, 16u);
        summary.memoryTypes.assign(memory.memoryTypes,
                                   memory.memoryTypes + typeCount);
        summary.memoryHeaps.assign(memory.memoryHeaps,
                                   memory.memoryHeaps + heapCount);
        devices.push_back(std::move(summary));
    }

    destroyInstance(instance, nullptr);
    closeVulkanLoader(loader);
    if (json) {
        printJson(loaderName, loaderVersionKnown, loaderVersion, devices);
    } else {
        printText(loaderName, loaderVersionKnown, loaderVersion, devices);
    }
    if (requireHardware) {
        const bool anyHardware =
            std::any_of(devices.begin(), devices.end(),
                        [](const DeviceSummary& device) {
                            return device.hardwareEligible;
                        });
        if (!anyHardware) {
            std::cerr << "vulkan_caps_probe: no hardware-eligible Vulkan device\n";
            return 5;
        }
    }
    return 0;
}
