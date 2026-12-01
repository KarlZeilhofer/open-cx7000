#include <cstddef>
#include <cstdint>

namespace {

using Result = std::int32_t;
using Guid = std::uint32_t[4];
using Cycle = void (*)();

constexpr Guid cyclic_caller{0x0300001e, 0, 0xe0, 0x64000000};
constexpr Guid image_caller{0x0300001f, 0, 0xe0, 0x64000000};
constexpr Guid cyclic_interface{0x03000010, 0, 0xe0, 0x64000000};
constexpr Guid plc_instance_interface{0x08500100, 0, 0xe0, 0x64000000};
constexpr Guid unknown{1, 0, 0xe0, 0x64000000};
constexpr Guid state_interface{0x12, 0, 0xe0, 0x64000000};
constexpr std::uintptr_t clock_rva = 0x280efd, object_server_rva = 0x26fc85, current_app_rva = 0x1044fb;
constexpr std::uint32_t plc_instance_id = 0x08502000, plc_task_id = 0x08502001, cycle_task_id = 0x02010020;
constexpr std::uint32_t init = 1, op = 8;
constexpr std::uint32_t application_run = 1;
constexpr Result failure = -2147467259;
constexpr std::uint32_t task_address = 0x5f800;

struct NativeInterface {
    const std::uintptr_t* methods;
};

struct Task;
struct Module {
    const std::uintptr_t* methods;
    Task* task;
};

struct Registration {
    void* previous;
    void* next;
    void* owner;
    Module* module;
    std::uint32_t context;
    std::uint32_t sort;
};

struct ServerRequest {
    std::uint32_t object_id;
    NativeInterface** output;
    Result result;
};

struct Task {
    std::uint32_t magic;
    Result result;
    std::uint32_t observed_state;
    std::uint32_t enabled;
    std::uint32_t state;
    std::uint32_t references;
    NativeInterface* server;
    NativeInterface* caller;
    NativeInterface* image_task;
    NativeInterface* plc;
    std::uint32_t* data;
    Cycle cycle;
    Module module;
    std::uintptr_t methods[4];
    Module lifecycle;
    std::uintptr_t lifecycle_methods[12];
    Module images;
    std::uintptr_t image_methods[5];
    void* image_nodes[2];
    Registration registration;
};

static_assert(sizeof(Registration) == 24 && offsetof(Registration, owner) == 8);
static_assert(sizeof(ServerRequest) == 12);
static_assert(sizeof(Task) < 0x100);

template<typename Method, typename... Args>
auto call(NativeInterface* object, unsigned slot, Args... arguments)
{
    return reinterpret_cast<Method>(object->methods[slot])(object, arguments...);
}

void release(NativeInterface*& object)
{
    if (!object) return;
    call<std::uint32_t (*)(NativeInterface*)>(object, 2);
    object = nullptr;
}

Result query(NativeInterface* server, std::uint32_t id, const Guid& type, NativeInterface*& result)
{
    return call<Result (*)(NativeInterface*, std::uint32_t, const Guid*, NativeInterface**)>(server, 10, id, &type, &result);
}

std::uint32_t module_add_ref(Module* module)
{
    return __atomic_add_fetch(&module->task->references, 1U, __ATOMIC_RELAXED);
}

std::uint32_t module_release(Module* module)
{
    return __atomic_sub_fetch(&module->task->references, 1U, __ATOMIC_RELAXED);
}

bool same_type(const Guid& left, const Guid& right)
{
    for (unsigned i = 0; i != 4; ++i) {
        if (left[i] != right[i]) return false;
    }
    return true;
}

Result module_query(Module* module, const Guid& type, void** result)
{
    if (!result) return -2147467261; // E_POINTER.
    *result = nullptr;
    auto& task = *module->task;
    Module* interface = nullptr;
    if (same_type(type, unknown) || same_type(type, state_interface)) interface = &task.lifecycle;
    if (same_type(type, cyclic_interface)) interface = &task.module;
    if (same_type(type, image_caller) && task.image_task) interface = &task.images;
    if (!interface) return -2147467262; // E_NOINTERFACE.
    *result = interface;
    module_add_ref(interface);
    return 0;
}

Result add_image_callback(Module* module, void* node, void* callback, std::uint32_t context, std::uint32_t order)
{
    auto& task = *module->task;
    if (!node || !task.image_task) return failure;
    for (auto& stored : task.image_nodes) {
        if (stored) continue;
        const auto result = call<Result (*)(NativeInterface*, void*, void*, std::uint32_t, std::uint32_t)>(
            task.image_task, 3, node, callback, context, order);
        if (result >= 0) stored = node;
        return result;
    }
    return failure;
}

Result remove_image_callback(Module* module, void* node)
{
    auto& task = *module->task;
    if (!node || !task.image_task) return failure;
    for (auto& stored : task.image_nodes) {
        if (stored != node) continue;
        const auto result = call<Result (*)(NativeInterface*, void*)>(task.image_task, 4, node);
        if (result >= 0) stored = nullptr;
        return result;
    }
    return 0;
}

void clear_outputs(Task& task)
{
    volatile auto* output = task.data + 0x90000 / sizeof(std::uint32_t);
    for (unsigned i = 0; i != 0x10000 / sizeof(std::uint32_t); ++i) output[i] = 0;
}

Result cycle_update(Module* module, void*, void*, std::uint32_t)
{
    auto& task = *module->task;
    if (!__atomic_load_n(&task.enabled, __ATOMIC_ACQUIRE)) return 0;
    const auto* app = call<const volatile std::uint32_t* (*)(NativeInterface*)>(task.plc, 7);
    const auto state = app ? app[0x28 / sizeof(std::uint32_t)] : 0;
    if (state == application_run) task.cycle();
    else if (task.observed_state == application_run) clear_outputs(task);
    task.observed_state = state;
    return 0;
}

Result detach(Task& task)
{
    __atomic_store_n(&task.enabled, 0U, __ATOMIC_RELEASE);
    Result status = 0;
    // The caller holds its scheduler lock during removal. A failed
    // insertion can also leave a node attached, so check the node itself.
    for (unsigned attempt = 0; task.registration.owner && attempt != 3; ++attempt) {
        status = call<Result (*)(NativeInterface*, Registration*)>(task.caller, 4, &task.registration);
    }
    if (task.registration.owner) return status < 0 ? status : failure;
    release(task.caller);
    if (task.observed_state == application_run) clear_outputs(task);
    task.observed_state = 0;
    return status;
}

Result lifecycle_get(Module* module, std::uint32_t* state_out)
{
    if (!state_out) return -2147467261;
    *state_out = module->task->state;
    return 0;
}

Result lifecycle_get_id(Module*, std::uint32_t* id)
{
    if (!id) return -2147467261;
    *id = plc_task_id;
    return 0;
}

Result lifecycle_get_class(Module*, Guid* id)
{
    if (!id) return -2147467261;
    (*id)[0] = 0x08500004;
    (*id)[1] = 0;
    (*id)[2] = 0xf0;
    (*id)[3] = 0x64000000;
    return 0;
}

Result lifecycle_get_name(Module*, char* name, unsigned capacity)
{
    if (!name || !capacity) return -2147467261;
    constexpr char value[] = "OpenCX7000 PlcTask";
    unsigned size = capacity - 1;
    if (size >= sizeof(value)) size = sizeof(value) - 1;
    for (unsigned i = 0; i != size; ++i) name[i] = value[i];
    name[size] = 0;
    return 0;
}

Result lifecycle_set_id(Module*, std::uint32_t id)
{
    return id == plc_task_id ? 0 : failure;
}

Result lifecycle_set_name(Module*, const char*) { return 0; }

Result lifecycle_get_parameter(Module*, std::uint32_t, std::uint32_t*, void**, std::uint32_t)
{
    return -2147467263; // E_NOTIMPL.
}

Result lifecycle_set_parameter(Module*, std::uint32_t, std::uint32_t, const void*, std::uint32_t)
{
    return -2147467263;
}

Result lifecycle_set(Module* module, std::uint32_t state, void*, std::uint32_t)
{
    auto& task = *module->task;
    if (state == task.state) return 0;
    if (state != op) {
        task.result = detach(task);
        if (task.result >= 0) task.state = state;
        return task.result;
    }
    if (task.caller && detach(task) < 0) return failure;
    task.result = query(task.server, cycle_task_id, cyclic_caller, task.caller);
    if (task.result >= 0 && task.caller) {
        auto* bytes = reinterpret_cast<volatile unsigned char*>(&task.registration);
        for (std::size_t i = 0; i != sizeof(Registration); ++i) bytes[i] = 0;
        task.result = call<Result (*)(NativeInterface*, Registration*, Module*, std::uint32_t, std::uint32_t)>(
            task.caller, 3, &task.registration, &task.module, 0U, 0U);
        if (task.result >= 0 && task.registration.owner) {
            task.state = op;
            __atomic_store_n(&task.enabled, 1U, __ATOMIC_RELEASE);
            return 0;
        }
    }
    if (task.result >= 0) task.result = failure;
    detach(task);
    return task.result;
}

}

extern "C" void cx7000_seed_attach_task(std::uint32_t* data, Cycle cycle)
{
    auto& task = *reinterpret_cast<Task*>(data + task_address / sizeof(std::uint32_t));
    task.magic = 0x4358544b;
    task.result = failure;

    const auto clock = data[0x5efdc / sizeof(std::uint32_t)];
    const auto server_import = data[0x5f14c / sizeof(std::uint32_t)];
    if (clock < clock_rva || !cycle) return;
    const auto firmware = clock - clock_rva;
    if (firmware < 0x70000000 || firmware > 0x71b00000 || (firmware & 0xffff)
        || server_import != firmware + object_server_rva) return;

    if (task.server) return;
    ServerRequest request{0, &task.server, failure};
    reinterpret_cast<void (*)(ServerRequest*)>(server_import)(&request);
    task.result = request.result;
    if (request.result < 0 || !task.server) {
        release(task.server);
        return;
    }

    task.result = query(task.server, plc_instance_id, plc_instance_interface, task.plc);
    if (task.result < 0 || !task.plc || task.plc->methods[7] != firmware + current_app_rva) {
        task.result = failure;
        release(task.plc);
        release(task.server);
        return;
    }
    task.result = query(task.server, cycle_task_id, image_caller, task.image_task);
    if (task.result < 0 || !task.image_task) {
        release(task.image_task);
        release(task.plc);
        release(task.server);
        return;
    }

    task.cycle = cycle;
    task.data = data;
    task.state = init;
    task.references = 1;
    task.methods[0] = reinterpret_cast<std::uintptr_t>(module_add_ref);
    task.methods[1] = reinterpret_cast<std::uintptr_t>(module_query);
    task.methods[2] = reinterpret_cast<std::uintptr_t>(module_release);
    task.methods[3] = reinterpret_cast<std::uintptr_t>(cycle_update);
    task.module = {task.methods, &task};
    for (unsigned i = 0; i != 3; ++i) task.lifecycle_methods[i] = task.methods[i];
    task.lifecycle_methods[3] = reinterpret_cast<std::uintptr_t>(lifecycle_get_class);
    task.lifecycle_methods[4] = reinterpret_cast<std::uintptr_t>(lifecycle_get_id);
    task.lifecycle_methods[5] = reinterpret_cast<std::uintptr_t>(lifecycle_get_name);
    task.lifecycle_methods[6] = reinterpret_cast<std::uintptr_t>(lifecycle_set_id);
    task.lifecycle_methods[7] = reinterpret_cast<std::uintptr_t>(lifecycle_set_name);
    task.lifecycle_methods[8] = reinterpret_cast<std::uintptr_t>(lifecycle_set);
    task.lifecycle_methods[9] = reinterpret_cast<std::uintptr_t>(lifecycle_get);
    task.lifecycle_methods[10] = reinterpret_cast<std::uintptr_t>(lifecycle_get_parameter);
    task.lifecycle_methods[11] = reinterpret_cast<std::uintptr_t>(lifecycle_set_parameter);
    task.lifecycle = {task.lifecycle_methods, &task};
    for (unsigned i = 0; i != 3; ++i) task.image_methods[i] = task.methods[i];
    task.image_methods[3] = reinterpret_cast<std::uintptr_t>(add_image_callback);
    task.image_methods[4] = reinterpret_cast<std::uintptr_t>(remove_image_callback);
    task.images = {task.image_methods, &task};
    task.result = call<Result (*)(NativeInterface*, std::uint32_t, Module*)>(task.server, 6, plc_task_id, &task.lifecycle);
    if (task.result < 0) {
        release(task.image_task);
        release(task.plc);
        release(task.server);
    }
}

extern "C" void cx7000_seed_detach_task(std::uint32_t* data)
{
    auto& task = *reinterpret_cast<Task*>(data + task_address / sizeof(std::uint32_t));
    if (!task.server) return;
    task.result = detach(task);
    if (task.result < 0) return;
    for (const auto node : task.image_nodes) {
        if (!node) continue;
        task.result = remove_image_callback(&task.images, node);
        if (task.result < 0) return;
    }
    task.result = call<Result (*)(NativeInterface*, std::uint32_t)>(task.server, 14, plc_task_id);
    if (task.result < 0) return;
    release(task.image_task);
    release(task.plc);
    release(task.server);
}
