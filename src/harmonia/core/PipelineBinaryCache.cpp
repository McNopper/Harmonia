#include "harmonia/core/PipelineBinaryCache.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "harmonia/core/Logger.hpp"
#include "harmonia/core/OneShot.hpp"

namespace harmonia::core {
namespace {

// Entry-file container: [u32 magic][u32 version][u32 blobCount] then per blob
// [u32 keySize][key bytes][u64 dataSize][data bytes]. Named after the DRIVER's
// pipeline key (hex) so lookups need no index file. A torn/partial write fails
// parsing, gets deleted, and re-captures — the format self-heals by design.
constexpr std::uint32_t kEntryMagic = 0x43425048U; // 'HPBC' little-endian
constexpr std::uint32_t kEntryVersion = 1U;
constexpr const char* kEntryExtension = ".pbinc";
constexpr const char* kGlobalKeyFileName = "globalkey";

[[nodiscard]] VkPipelineBinaryKeyKHR makeKey() {
    VkPipelineBinaryKeyKHR key{};
    key.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR;
    key.pNext = nullptr;
    key.keySize = 0;
    return key;
}

[[nodiscard]] bool usableKey(const VkPipelineBinaryKeyKHR& key) {
    // Degenerate-key guard: some pipeline types (observed: ray tracing on driver
    // 621.14 — VK5 spike) get an all-zero key back from vkGetPipelineKeyKHR.
    // Such keys cannot address entries; the pipeline type bypasses the cache
    // entirely (plain creation) until the driver produces usable keys.
    if (key.keySize == 0) {
        return false;
    }
    for (std::uint32_t i = 0; i < key.keySize && i < VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR; ++i) {
        if (key.key[i] != 0U) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string keyHex(const VkPipelineBinaryKeyKHR& key) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(static_cast<size_t>(key.keySize) * 2U);
    for (std::uint32_t i = 0; i < key.keySize && i < VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR; ++i) {
        out.push_back(kDigits[key.key[i] >> 4U]);
        out.push_back(kDigits[key.key[i] & 0x0FU]);
    }
    return out;
}

/// Bounds-checked little-endian reader over an in-memory blob.
class BlobReader {
  public:
    explicit BlobReader(std::vector<std::uint8_t> bytes) : m_bytes(std::move(bytes)) {}

    [[nodiscard]] bool readU32(std::uint32_t& out) { return readWord(out); }
    [[nodiscard]] bool readU64(std::uint64_t& out) { return readWord(out); }
    [[nodiscard]] bool readBytes(std::vector<std::uint8_t>& out, size_t count) {
        if (m_offset + count > m_bytes.size()) {
            return false;
        }
        out.assign(m_bytes.begin() + static_cast<ptrdiff_t>(m_offset),
                   m_bytes.begin() + static_cast<ptrdiff_t>(m_offset + count));
        m_offset += count;
        return true;
    }

  private:
    template <typename T> [[nodiscard]] bool readWord(T& out) {
        if (m_offset + sizeof(T) > m_bytes.size()) {
            return false;
        }
        std::memcpy(&out, m_bytes.data() + m_offset, sizeof(T));
        m_offset += sizeof(T);
        return true;
    }

    std::vector<std::uint8_t> m_bytes;
    size_t m_offset = 0;
};

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.insert(out.end(),
               reinterpret_cast<const std::uint8_t*>(&value),
               reinterpret_cast<const std::uint8_t*>(&value) + sizeof(value));
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    out.insert(out.end(),
               reinterpret_cast<const std::uint8_t*>(&value),
               reinterpret_cast<const std::uint8_t*>(&value) + sizeof(value));
}

void writeFile(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        Logger::error("PipelineBinaryCache: cannot write '{}' (the cache stays capture-only)", path.string());
        return;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

/// Appends `node` at the tail of the pNext chain whose first slot is `headSlot`;
/// returns the previous tail node (null when the chain was empty).
[[nodiscard]] const void* appendNode(const void*& headSlot, void* node) {
    if (headSlot == nullptr) {
        headSlot = node;
        return nullptr;
    }
    auto* tail = static_cast<VkBaseOutStructure*>(const_cast<void*>(headSlot));
    while (tail->pNext != nullptr) {
        tail = tail->pNext;
    }
    tail->pNext = static_cast<VkBaseOutStructure*>(node);
    return tail;
}

/// Inverse of appendNode — restores the chain so a fallback creation sees the
/// caller's original pNext.
void detachNode(const void*& headSlot, void* node, const void* prevTail) {
    if (prevTail != nullptr) {
        static_cast<VkBaseOutStructure*>(const_cast<void*>(prevTail))->pNext = nullptr;
    } else if (headSlot == node) {
        headSlot = nullptr;
    }
}

/// Chains VkPipelineCreationFeedbackCreateInfo (core since Vulkan 1.3) around
/// one create call and detaches it on scope exit — the caller's pNext must
/// survive untouched. Diagnosability only: the creation itself is unchanged.
/// Stage feedback is omitted (count 0); the pipeline-level duration is the
/// measurement.
template <typename CreateInfo> class CreationFeedbackChain {
  public:
    explicit CreationFeedbackChain(CreateInfo& info) noexcept
        : m_info(info), m_prevTail(appendNode(info.pNext, &m_feedbackInfo)) {}
    CreationFeedbackChain(const CreationFeedbackChain&) = delete;
    CreationFeedbackChain& operator=(const CreationFeedbackChain&) = delete;
    ~CreationFeedbackChain() { detachNode(m_info.pNext, &m_feedbackInfo, m_prevTail); }

    [[nodiscard]] const VkPipelineCreationFeedback& feedback() const noexcept { return m_feedback; }

  private:
    CreateInfo& m_info;
    VkPipelineCreationFeedback m_feedback{};
    VkPipelineCreationFeedbackCreateInfo m_feedbackInfo{.sType =
                                                            VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO,
                                                        .pNext = nullptr,
                                                        .pPipelineCreationFeedback = &m_feedback,
                                                        .pipelineStageCreationFeedbackCount = 0,
                                                        .pPipelineStageCreationFeedbacks = nullptr};
    const void* m_prevTail;
};

/// The driver's report of one creation, one log line: duration and flags when
/// valid, an explicit notice when the implementation reported nothing.
void logCreationFeedback(const char* debugName, const VkPipelineCreationFeedback& feedback) {
    if ((feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0U) {
        Logger::info("PipelineBinaryCache: '{}' created in {:.3f} ms ({})",
                     debugName,
                     static_cast<double>(feedback.duration) * 1e-6,
                     creationFeedbackLabel(feedback.flags));
    } else {
        Logger::info("PipelineBinaryCache: '{}' created (driver reported no feedback)", debugName);
    }
}

/// One vkCreate*Pipelines call with the feedback chain around it: identical
/// creation, the driver's report logged afterwards.
/// Bounded pipeline creation (fail closed, never hang). `vkCreate*Pipelines` is a
/// synchronous driver-JIT call without a timeout, and pathological SPIR-V codegen can make
/// it never return (the GI-kernel codegen cliff - Theia/PLAN.md codegen-cliff entry: one
/// core spinning inside the driver, the GPU idle, no validation message). Creations run on
/// ONE persistent worker thread (the driver's JIT misbehaves when successive creations
/// arrive on fresh threads - measured 2026-12-18), and each waits at most
/// pipelineCreateTimeoutNs() (HARMONIA_PIPELINE_CREATE_TIMEOUT_S). On timeout the worker is
/// poisoned (it is stuck inside the driver forever): that creation and every later one report
/// an immediate error instead of waiting again, and nothing the stuck call references may be
/// freed or reused - the caller treats this as fatal and exits the process.
class CreationWorker {
  public:
    [[nodiscard]] static VkResult run(std::function<VkResult()> job) {
        static CreationWorker worker;
        if (worker.m_poisoned.load(std::memory_order_acquire)) {
            return VK_ERROR_UNKNOWN;
        }
        std::packaged_task<VkResult()> task(std::move(job));
        auto done = task.get_future();
        {
            const std::lock_guard<std::mutex> lock(worker.m_mutex);
            worker.m_jobs.push(std::move(task));
        }
        worker.m_ready.notify_one();
        if (done.wait_for(std::chrono::nanoseconds(pipelineCreateTimeoutNs())) != std::future_status::ready) {
            worker.m_poisoned.store(true, std::memory_order_release);
            return VK_TIMEOUT;
        }
        return done.get();
    }

  private:
    CreationWorker() : m_thread([this] { loop(); }) {
        // Detached for the process lifetime: the worker is a deliberate leak (it outlives
        // every call, and on poison it is stuck inside the driver forever), so its thread
        // must never be joinable at static destruction - that would std::terminate at exit.
        m_thread.detach();
    }
    ~CreationWorker() = default; // the worker outlives every call (leaked on poison)

    void loop() {
        for (;;) {
            std::packaged_task<VkResult()> job;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_ready.wait(lock, [this] { return !m_jobs.empty(); });
                job = std::move(m_jobs.front());
                m_jobs.pop();
            }
            job();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::queue<std::packaged_task<VkResult()>> m_jobs;
    std::thread m_thread;
    std::atomic<bool> m_poisoned{false};
};

template <typename CreateInfo, typename CreateFn> struct BoundedCreate {
    VkDevice device;
    CreateInfo info;
    const char* debugName = nullptr;
    CreateFn create;
    VkPipeline result = VK_NULL_HANDLE;

    VkResult run() {
        CreationFeedbackChain<CreateInfo> chain{info};
        const VkResult created = create(device, info, result);
        logCreationFeedback(debugName, chain.feedback());
        return created;
    }
};

template <typename CreateInfo, typename CreateFn>
[[nodiscard]] VkResult createPipelineBounded(const DeviceContext& ctx,
                                             const CreateInfo& info,
                                             const char* debugName,
                                             VkPipeline& pipeline,
                                             CreateFn&& create) {
    using Call = BoundedCreate<CreateInfo, std::decay_t<CreateFn>>;
    auto call = std::make_shared<Call>(Call{ctx.device, info, debugName, std::forward<CreateFn>(create), {}});
    const VkResult created = CreationWorker::run([call] { return call->run(); });
    if (created == VK_TIMEOUT) {
        const std::uint64_t boundNs = pipelineCreateTimeoutNs();
        Logger::error("PipelineBinaryCache: '{}' creation exceeded {} s - a driver JIT hang on this SPIR-V "
                      "(Theia/PLAN.md codegen-cliff entry)? failing closed; the creation is abandoned in flight "
                      "and every later creation fails fast (HARMONIA_PIPELINE_CREATE_TIMEOUT_S raises the bound)",
                      debugName,
                      boundNs / 1000000000ULL);
        return VK_TIMEOUT;
    }
    if (created == VK_ERROR_UNKNOWN) {
        Logger::error("PipelineBinaryCache: '{}' skipped - pipeline creation is poisoned by an earlier "
                      "abandoned creation",
                      debugName);
        return VK_ERROR_UNKNOWN;
    }
    if (created == VK_SUCCESS) {
        pipeline = call->result;
    }
    return created;
}

[[nodiscard]] VkResult createComputePipeline(const DeviceContext& ctx,
                                             VkComputePipelineCreateInfo& info,
                                             const char* debugName,
                                             VkPipeline& pipeline) {
    return createPipelineBounded(ctx,
                                 info,
                                 debugName,
                                 pipeline,
                                 [](VkDevice device, const VkComputePipelineCreateInfo& createInfo, VkPipeline& out) {
                                     return vkCreateComputePipelines(
                                         device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &out);
                                 });
}

[[nodiscard]] VkResult createGraphicsPipeline(const DeviceContext& ctx,
                                              VkGraphicsPipelineCreateInfo& info,
                                              const char* debugName,
                                              VkPipeline& pipeline) {
    return createPipelineBounded(ctx,
                                 info,
                                 debugName,
                                 pipeline,
                                 [](VkDevice device, const VkGraphicsPipelineCreateInfo& createInfo, VkPipeline& out) {
                                     return vkCreateGraphicsPipelines(
                                         device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &out);
                                 });
}

[[nodiscard]] VkResult createRayTracingPipeline(const DeviceContext& ctx,
                                                VkRayTracingPipelineCreateInfoKHR& info,
                                                const char* debugName,
                                                VkPipeline& pipeline) {
    return createPipelineBounded(
        ctx,
        info,
        debugName,
        pipeline,
        [](VkDevice device, const VkRayTracingPipelineCreateInfoKHR& createInfo, VkPipeline& out) {
            return vkCreateRayTracingPipelinesKHR(
                device, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &createInfo, nullptr, &out);
        });
}

[[nodiscard]] std::uint64_t debugNameHash(const char* debugName) {
    // FNV-1a 64-bit: stable across processes and independent of std::hash.
    constexpr std::uint64_t kOffset = 1469598103934665603ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    std::uint64_t hash = kOffset;
    if (debugName != nullptr) {
        for (const unsigned char* byte = reinterpret_cast<const unsigned char*>(debugName); *byte != 0U; ++byte) {
            hash ^= *byte;
            hash *= kPrime;
        }
    }
    return hash;
}

[[nodiscard]] std::filesystem::path
entryPath(const std::filesystem::path& directory, const VkPipelineBinaryKeyKHR& pipelineKey, const char* debugName) {
    // The driver pipeline key is the primary identity, but it is a comparison
    // key: an implementation may return the same key for pipelines whose
    // differing state does not contribute to the binary. Some drivers still
    // reject the other pipeline's binary (VK_PIPELINE_COMPILE_REQUIRED), so the
    // stable debug name namespaces the entry and prevents cross-pipeline
    // overwrite. This only loses deduplication between distinct creation sites.
    std::string name = keyHex(pipelineKey);
    name += '-';
    name += std::to_string(debugNameHash(debugName));
    return directory / (name + kEntryExtension);
}

} // namespace

std::string creationFeedbackLabel(VkPipelineCreationFeedbackFlags flags) {
    std::string label;
    const auto append = [&label](const char* name) {
        if (!label.empty()) {
            label += "|";
        }
        label += name;
    };
    if ((flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0U) {
        append("valid");
    }
    if ((flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0U) {
        append("app-cache-hit");
    }
    if ((flags & VK_PIPELINE_CREATION_FEEDBACK_BASE_PIPELINE_ACCELERATION_BIT) != 0U) {
        append("base-acceleration");
    }
    return label.empty() ? std::string{"no-feedback"} : label;
}

PipelineBinaryCache::PipelineBinaryCache(std::filesystem::path directory) : m_directory(std::move(directory)) {}

PipelineBinaryCache::PipelineBinaryCache(PipelineBinaryCache&&) noexcept = default;
PipelineBinaryCache& PipelineBinaryCache::operator=(PipelineBinaryCache&&) noexcept = default;

std::expected<PipelineBinaryCache, std::string> PipelineBinaryCache::create(const DeviceContext& ctx,
                                                                            std::filesystem::path directory) {
    if (!ctx.pipelineBinarySupported || vkGetPipelineKeyKHR == nullptr) {
        return std::unexpected("VK_KHR_pipeline_binary is not enabled on this device");
    }

    std::error_code fsError;
    std::filesystem::create_directories(directory, fsError);
    if (fsError) {
        return std::unexpected("cannot create cache directory '" + directory.string() + "': " + fsError.message());
    }

    // The driver's CURRENT global key — the validity anchor for the whole cache.
    VkPipelineBinaryKeyKHR globalKey = makeKey();
    if (vkGetPipelineKeyKHR(ctx.device, nullptr, &globalKey) != VK_SUCCESS) {
        return std::unexpected("vkGetPipelineKeyKHR (global key) failed");
    }

    // Reconcile with the stored key: a driver/feature/layer change invalidates
    // every cached blob → prune (all pipelines re-capture on this first run).
    std::uint32_t pruned = 0;
    std::ifstream globalFile(directory / kGlobalKeyFileName, std::ios::binary);
    bool storedValid = false;
    if (globalFile) {
        std::uint32_t storedSize = 0;
        globalFile.read(reinterpret_cast<char*>(&storedSize), sizeof(storedSize));
        if (globalFile && storedSize > 0 && storedSize <= VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR) {
            std::vector<std::uint8_t> stored(storedSize);
            globalFile.read(reinterpret_cast<char*>(stored.data()), static_cast<std::streamsize>(stored.size()));
            storedValid = static_cast<bool>(globalFile) && storedSize == globalKey.keySize &&
                          std::memcmp(stored.data(), globalKey.key, globalKey.keySize) == 0;
        }
    }
    if (!storedValid) {
        for (const auto& item : std::filesystem::directory_iterator(directory, fsError)) {
            if (item.is_regular_file() && item.path().extension() == kEntryExtension) {
                std::filesystem::remove(item.path(), fsError);
                ++pruned;
            }
        }
        fsError.clear();
    }

    std::vector<std::uint8_t> globalBytes;
    appendU32(globalBytes, globalKey.keySize);
    globalBytes.insert(globalBytes.end(), globalKey.key, globalKey.key + globalKey.keySize);
    writeFile(directory / kGlobalKeyFileName, globalBytes);

    PipelineBinaryCache cache{std::move(directory)};
    cache.m_receipts.pruned = pruned;
    if (pruned != 0U) {
        Logger::info("PipelineBinaryCache: pruned {} stale entrie(s) (global key changed)", pruned);
    }
    return cache;
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::computePipeline(const DeviceContext& ctx,
                                                                         VkComputePipelineCreateInfo info,
                                                                         const char* debugName) {
    if (ctx.pipelineBinaryCache == nullptr) {
        VkPipeline pipeline{};
        const VkResult result = createComputePipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }
    return ctx.pipelineBinaryCache->computePipelineImpl(ctx, info, debugName);
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::graphicsPipeline(const DeviceContext& ctx,
                                                                          VkGraphicsPipelineCreateInfo info,
                                                                          const char* debugName) {
    if (ctx.pipelineBinaryCache == nullptr) {
        VkPipeline pipeline{};
        const VkResult result = createGraphicsPipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }
    return ctx.pipelineBinaryCache->graphicsPipelineImpl(ctx, info, debugName);
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::rayTracingPipeline(const DeviceContext& ctx,
                                                                            VkRayTracingPipelineCreateInfoKHR info,
                                                                            const char* debugName) {
    if (ctx.pipelineBinaryCache == nullptr) {
        VkPipeline pipeline{};
        const VkResult result = createRayTracingPipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }
    return ctx.pipelineBinaryCache->rayTracingPipelineImpl(ctx, info, debugName);
}

std::expected<std::vector<VkPipelineBinaryKHR>, std::string>
PipelineBinaryCache::createBinaryHandlesFromEntry(const DeviceContext& ctx,
                                                  const VkPipelineBinaryKeyKHR& pipelineKey,
                                                  const char* debugName) const {
    std::ifstream file(entryPath(m_directory, pipelineKey, debugName), std::ios::binary);
    if (!file) {
        return std::unexpected("no cached entry");
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    BlobReader reader(std::move(bytes));

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t blobCount = 0;
    if (!reader.readU32(magic) || magic != kEntryMagic || !reader.readU32(version) || version != kEntryVersion ||
        !reader.readU32(blobCount) || blobCount == 0) {
        return std::unexpected("entry header invalid");
    }

    std::vector<EntryBlob> blobs;
    blobs.reserve(blobCount);
    for (std::uint32_t i = 0; i < blobCount; ++i) {
        EntryBlob blob;
        std::uint32_t keySize = 0;
        std::uint64_t dataSize = 0;
        if (!reader.readU32(keySize) || keySize == 0 || keySize > VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR ||
            !reader.readBytes(blob.data, keySize) || !reader.readU64(dataSize) || dataSize == 0 ||
            dataSize > (std::uint64_t{1} << 31U)) {
            return std::unexpected("entry record invalid");
        }
        blob.key = makeKey();
        blob.key.keySize = keySize;
        std::memcpy(blob.key.key, blob.data.data(), keySize);
        blob.data.clear();
        if (!reader.readBytes(blob.data, static_cast<size_t>(dataSize))) {
            return std::unexpected("entry data truncated");
        }
        blobs.push_back(std::move(blob));
    }

    std::vector<VkPipelineBinaryKeyKHR> keys;
    std::vector<VkPipelineBinaryDataKHR> datas;
    keys.reserve(blobs.size());
    datas.reserve(blobs.size());
    for (EntryBlob& blob : blobs) {
        keys.push_back(blob.key);
        datas.push_back(VkPipelineBinaryDataKHR{.dataSize = blob.data.size(), .pData = blob.data.data()});
    }
    const VkPipelineBinaryKeysAndDataKHR keysAndData{.binaryCount = static_cast<std::uint32_t>(keys.size()),
                                                     .pPipelineBinaryKeys = keys.data(),
                                                     .pPipelineBinaryData = datas.data()};
    const VkPipelineBinaryCreateInfoKHR createInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR,
                                                   .pNext = nullptr,
                                                   .pKeysAndDataInfo = &keysAndData,
                                                   .pipeline = VK_NULL_HANDLE,
                                                   .pPipelineCreateInfo = nullptr};
    VkPipelineBinaryHandlesInfoKHR handles{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR,
                                           .pNext = nullptr,
                                           .pipelineBinaryCount = 0,
                                           .pPipelineBinaries = nullptr};
    if (vkCreatePipelineBinariesKHR(ctx.device, &createInfo, nullptr, &handles) != VK_SUCCESS) {
        return std::unexpected("vkCreatePipelineBinariesKHR (count query from data)");
    }
    std::vector<VkPipelineBinaryKHR> binaries(handles.pipelineBinaryCount);
    handles.pPipelineBinaries = binaries.data();
    if (handles.pipelineBinaryCount == 0 ||
        vkCreatePipelineBinariesKHR(ctx.device, &createInfo, nullptr, &handles) != VK_SUCCESS) {
        return std::unexpected("vkCreatePipelineBinariesKHR (handles from data)");
    }
    return binaries;
}

void PipelineBinaryCache::storeFromPipeline(const DeviceContext& ctx,
                                            VkPipeline pipeline,
                                            const VkPipelineBinaryKeyKHR& pipelineKey,
                                            const char* debugName) const {
    const VkPipelineBinaryCreateInfoKHR createInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR,
                                                   .pNext = nullptr,
                                                   .pKeysAndDataInfo = nullptr,
                                                   .pipeline = pipeline,
                                                   .pPipelineCreateInfo = nullptr};
    VkPipelineBinaryHandlesInfoKHR handles{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR,
                                           .pNext = nullptr,
                                           .pipelineBinaryCount = 0,
                                           .pPipelineBinaries = nullptr};
    if (vkCreatePipelineBinariesKHR(ctx.device, &createInfo, nullptr, &handles) != VK_SUCCESS) {
        Logger::error("PipelineBinaryCache: '{}' capture count query failed (cache stays cold)", debugName);
        return;
    }
    std::vector<VkPipelineBinaryKHR> binaries(handles.pipelineBinaryCount);
    handles.pPipelineBinaries = binaries.data();
    if (handles.pipelineBinaryCount == 0 ||
        vkCreatePipelineBinariesKHR(ctx.device, &createInfo, nullptr, &handles) != VK_SUCCESS) {
        Logger::error("PipelineBinaryCache: '{}' capture failed (cache stays cold)", debugName);
        return;
    }

    std::vector<EntryBlob> blobs;
    blobs.reserve(binaries.size());
    bool complete = true;
    std::vector<std::uint8_t> fileBytes;
    appendU32(fileBytes, kEntryMagic);
    appendU32(fileBytes, kEntryVersion);
    appendU32(fileBytes, static_cast<std::uint32_t>(binaries.size()));
    for (const VkPipelineBinaryKHR binary : binaries) {
        const VkPipelineBinaryDataInfoKHR dataInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_DATA_INFO_KHR, .pNext = nullptr, .pipelineBinary = binary};
        VkPipelineBinaryKeyKHR key = makeKey();
        size_t dataSize = 0;
        // Two-call pattern; a valid key pointer is required on BOTH calls (the
        // official Khronos sample contract).
        if (vkGetPipelineBinaryDataKHR(ctx.device, &dataInfo, &key, &dataSize, nullptr) != VK_SUCCESS ||
            dataSize == 0) {
            complete = false;
            break;
        }
        EntryBlob blob;
        blob.key = key;
        blob.data.resize(dataSize);
        if (vkGetPipelineBinaryDataKHR(ctx.device, &dataInfo, &key, &dataSize, blob.data.data()) != VK_SUCCESS) {
            complete = false;
            break;
        }
        appendU32(fileBytes, key.keySize);
        fileBytes.insert(fileBytes.end(), key.key, key.key + key.keySize);
        appendU64(fileBytes, blob.data.size());
        fileBytes.insert(fileBytes.end(), blob.data.begin(), blob.data.end());
        blobs.push_back(std::move(blob));
    }
    for (const VkPipelineBinaryKHR binary : binaries) {
        vkDestroyPipelineBinaryKHR(ctx.device, binary, nullptr);
    }
    const VkReleaseCapturedPipelineDataInfoKHR releaseInfo{
        .sType = VK_STRUCTURE_TYPE_RELEASE_CAPTURED_PIPELINE_DATA_INFO_KHR, .pNext = nullptr, .pipeline = pipeline};
    vkReleaseCapturedPipelineDataKHR(ctx.device, &releaseInfo, nullptr);

    if (!complete) {
        Logger::error("PipelineBinaryCache: '{}' capture incomplete (cache stays cold)", debugName);
        return;
    }
    writeFile(entryPath(m_directory, pipelineKey, debugName), fileBytes);
    Logger::info("PipelineBinaryCache: '{}' captured {} blob(s), {} bytes (key {})",
                 debugName,
                 blobs.size(),
                 fileBytes.size(),
                 keyHex(pipelineKey));
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::computePipelineImpl(const DeviceContext& ctx,
                                                                             VkComputePipelineCreateInfo info,
                                                                             const char* debugName) const {
    // Driver pipeline key for this create-info (the implementation skips state
    // that cannot affect the binary — no application-side hashing to drift).
    const VkPipelineCreateInfoKHR keyQuery{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_INFO_KHR, .pNext = &info};
    VkPipelineBinaryKeyKHR pipelineKey = makeKey();
    const VkResult keyResult = vkGetPipelineKeyKHR(ctx.device, &keyQuery, &pipelineKey);
    if (keyResult != VK_SUCCESS) {
        Logger::error("PipelineBinaryCache: key query failed for '{}' (creating uncached)", debugName);
    } else if (!usableKey(pipelineKey)) {
        // Expected bypass for pipeline types the driver gives no key for
        // (ray tracing on driver 621.14 — VK5 spike receipt).
        Logger::info("PipelineBinaryCache: '{}' bypassed (no usable driver key for this pipeline type)", debugName);
    }
    if (keyResult != VK_SUCCESS || !usableKey(pipelineKey)) {
        VkPipeline pipeline{};
        const VkResult result = createComputePipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }

    // HIT arm: binary handles from the cached entry, creation from them.
    auto binaries = createBinaryHandlesFromEntry(ctx, pipelineKey, debugName);
    if (binaries.has_value()) {
        VkPipelineBinaryInfoKHR binaryInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR,
                                           .pNext = nullptr,
                                           .binaryCount = static_cast<std::uint32_t>(binaries->size()),
                                           .pPipelineBinaries = binaries->data()};
        const void* prevTail = appendNode(info.pNext, &binaryInfo);
        VkPipeline pipeline{};
        const VkResult result = createComputePipeline(ctx, info, debugName, pipeline);
        detachNode(info.pNext, &binaryInfo, prevTail);
        for (const VkPipelineBinaryKHR binary : *binaries) {
            vkDestroyPipelineBinaryKHR(ctx.device, binary, nullptr);
        }
        if (result == VK_SUCCESS) {
            ++m_receipts.hits;
            Logger::info("PipelineBinaryCache: '{}' created from {} cached blob(s)", debugName, binaries->size());
            return pipeline;
        }
        if (result == VK_PIPELINE_COMPILE_REQUIRED) {
            Logger::info("PipelineBinaryCache: '{}' cached binary requires a fresh compile — re-capturing", debugName);
        } else {
            Logger::error("PipelineBinaryCache: '{}' failed from cached binary (VkResult {}) — re-capturing",
                          debugName,
                          static_cast<int>(result));
        }
        std::error_code removeError;
        std::filesystem::remove(entryPath(m_directory, pipelineKey, debugName), removeError);
    } else {
        // Entry missing or corrupt — a corrupt entry is removed (self-heal).
        std::error_code removeError;
        std::filesystem::remove(entryPath(m_directory, pipelineKey, debugName), removeError);
        if (binaries.error() != "no cached entry") {
            Logger::error(
                "PipelineBinaryCache: entry for '{}' unreadable ({}) — re-capturing", debugName, binaries.error());
        }
    }

    // MISS arm (and the hit-arm fallback): capture + store. The flags2 chain
    // replaces the legacy 32-bit flags (maintenance5), so the caller's base
    // flags ride inside it.
    VkPipelineCreateFlags2CreateInfoKHR flags2{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR,
                                               .pNext = nullptr,
                                               .flags = static_cast<VkPipelineCreateFlags2KHR>(info.flags) |
                                                        VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR};
    const VkPipelineCreateFlags originalFlags = info.flags;
    info.flags = 0;
    const void* prevTail = appendNode(info.pNext, &flags2);
    VkPipeline pipeline{};
    const VkResult result = createComputePipeline(ctx, info, debugName, pipeline);
    info.flags = originalFlags;
    detachNode(info.pNext, &flags2, prevTail);
    if (result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    ++m_receipts.misses;
    storeFromPipeline(ctx, pipeline, pipelineKey, debugName);
    return pipeline;
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::graphicsPipelineImpl(const DeviceContext& ctx,
                                                                              VkGraphicsPipelineCreateInfo info,
                                                                              const char* debugName) const {
    const VkPipelineCreateInfoKHR keyQuery{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_INFO_KHR, .pNext = &info};
    VkPipelineBinaryKeyKHR pipelineKey = makeKey();
    const VkResult keyResult = vkGetPipelineKeyKHR(ctx.device, &keyQuery, &pipelineKey);
    if (keyResult != VK_SUCCESS) {
        Logger::error("PipelineBinaryCache: key query failed for '{}' (creating uncached)", debugName);
    } else if (!usableKey(pipelineKey)) {
        // Expected bypass for pipeline types the driver gives no key for
        // (ray tracing on driver 621.14 — VK5 spike receipt).
        Logger::info("PipelineBinaryCache: '{}' bypassed (no usable driver key for this pipeline type)", debugName);
    }
    if (keyResult != VK_SUCCESS || !usableKey(pipelineKey)) {
        VkPipeline pipeline{};
        const VkResult result = createGraphicsPipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }

    auto binaries = createBinaryHandlesFromEntry(ctx, pipelineKey, debugName);
    if (binaries.has_value()) {
        VkPipelineBinaryInfoKHR binaryInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR,
                                           .pNext = nullptr,
                                           .binaryCount = static_cast<std::uint32_t>(binaries->size()),
                                           .pPipelineBinaries = binaries->data()};
        const void* prevTail = appendNode(info.pNext, &binaryInfo);
        VkPipeline pipeline{};
        const VkResult result = createGraphicsPipeline(ctx, info, debugName, pipeline);
        detachNode(info.pNext, &binaryInfo, prevTail);
        for (const VkPipelineBinaryKHR binary : *binaries) {
            vkDestroyPipelineBinaryKHR(ctx.device, binary, nullptr);
        }
        if (result == VK_SUCCESS) {
            ++m_receipts.hits;
            Logger::info("PipelineBinaryCache: '{}' created from {} cached blob(s)", debugName, binaries->size());
            return pipeline;
        }
        if (result == VK_PIPELINE_COMPILE_REQUIRED) {
            Logger::info("PipelineBinaryCache: '{}' cached binary requires a fresh compile — re-capturing", debugName);
        } else {
            Logger::error("PipelineBinaryCache: '{}' failed from cached binary (VkResult {}) — re-capturing",
                          debugName,
                          static_cast<int>(result));
        }
        std::error_code removeError;
        std::filesystem::remove(entryPath(m_directory, pipelineKey, debugName), removeError);
    }

    VkPipelineCreateFlags2CreateInfoKHR flags2{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR,
                                               .pNext = nullptr,
                                               .flags = static_cast<VkPipelineCreateFlags2KHR>(info.flags) |
                                                        VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR};
    const VkPipelineCreateFlags originalFlags = info.flags;
    info.flags = 0;
    const void* prevTail = appendNode(info.pNext, &flags2);
    VkPipeline pipeline{};
    const VkResult result = createGraphicsPipeline(ctx, info, debugName, pipeline);
    info.flags = originalFlags;
    detachNode(info.pNext, &flags2, prevTail);
    if (result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    ++m_receipts.misses;
    storeFromPipeline(ctx, pipeline, pipelineKey, debugName);
    return pipeline;
}

std::expected<VkPipeline, VkResult> PipelineBinaryCache::rayTracingPipelineImpl(const DeviceContext& ctx,
                                                                                VkRayTracingPipelineCreateInfoKHR info,
                                                                                const char* debugName) const {
    const VkPipelineCreateInfoKHR keyQuery{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_INFO_KHR, .pNext = &info};
    VkPipelineBinaryKeyKHR pipelineKey = makeKey();
    const VkResult keyResult = vkGetPipelineKeyKHR(ctx.device, &keyQuery, &pipelineKey);
    if (keyResult != VK_SUCCESS) {
        Logger::error("PipelineBinaryCache: key query failed for '{}' (creating uncached)", debugName);
    } else if (!usableKey(pipelineKey)) {
        // Expected bypass for pipeline types the driver gives no key for
        // (ray tracing on driver 621.14 — VK5 spike receipt).
        Logger::info("PipelineBinaryCache: '{}' bypassed (no usable driver key for this pipeline type)", debugName);
    }
    if (keyResult != VK_SUCCESS || !usableKey(pipelineKey)) {
        VkPipeline pipeline{};
        const VkResult result = createRayTracingPipeline(ctx, info, debugName, pipeline);
        if (result != VK_SUCCESS) {
            return std::unexpected(result);
        }
        return pipeline;
    }

    auto binaries = createBinaryHandlesFromEntry(ctx, pipelineKey, debugName);
    if (binaries.has_value()) {
        VkPipelineBinaryInfoKHR binaryInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR,
                                           .pNext = nullptr,
                                           .binaryCount = static_cast<std::uint32_t>(binaries->size()),
                                           .pPipelineBinaries = binaries->data()};
        const void* prevTail = appendNode(info.pNext, &binaryInfo);
        VkPipeline pipeline{};
        const VkResult result = createRayTracingPipeline(ctx, info, debugName, pipeline);
        detachNode(info.pNext, &binaryInfo, prevTail);
        for (const VkPipelineBinaryKHR binary : *binaries) {
            vkDestroyPipelineBinaryKHR(ctx.device, binary, nullptr);
        }
        if (result == VK_SUCCESS) {
            ++m_receipts.hits;
            Logger::info("PipelineBinaryCache: '{}' created from {} cached blob(s)", debugName, binaries->size());
            return pipeline;
        }
        if (result == VK_PIPELINE_COMPILE_REQUIRED) {
            Logger::info("PipelineBinaryCache: '{}' cached binary requires a fresh compile — re-capturing", debugName);
        } else {
            Logger::error("PipelineBinaryCache: '{}' failed from cached binary (VkResult {}) — re-capturing",
                          debugName,
                          static_cast<int>(result));
        }
        std::error_code removeError;
        std::filesystem::remove(entryPath(m_directory, pipelineKey, debugName), removeError);
    }

    VkPipelineCreateFlags2CreateInfoKHR flags2{.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR,
                                               .pNext = nullptr,
                                               .flags = static_cast<VkPipelineCreateFlags2KHR>(info.flags) |
                                                        VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR};
    const VkPipelineCreateFlags originalFlags = info.flags;
    info.flags = 0;
    const void* prevTail = appendNode(info.pNext, &flags2);
    VkPipeline pipeline{};
    const VkResult result = createRayTracingPipeline(ctx, info, debugName, pipeline);
    info.flags = originalFlags;
    detachNode(info.pNext, &flags2, prevTail);
    if (result != VK_SUCCESS) {
        return std::unexpected(result);
    }
    ++m_receipts.misses;
    storeFromPipeline(ctx, pipeline, pipelineKey, debugName);
    return pipeline;
}

} // namespace harmonia::core
