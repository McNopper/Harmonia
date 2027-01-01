#ifndef HARMONIA_CORE_PIPELINEBINARYCACHE_HPP
#define HARMONIA_CORE_PIPELINEBINARYCACHE_HPP

#include <volk/volk.h>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "harmonia/DeviceContext.hpp"

namespace harmonia::core {

/// How one attempt to use a warm cache entry ended.
enum class EntryAttempt : std::uint8_t {
    Loaded,          ///< the driver built the binary handles from the entry
    Missing,         ///< there is no entry: a plain miss
    Corrupt,         ///< the entry does not parse; our own reader proves it invalid
    DriverRejected,  ///< vkCreatePipelineBinariesKHR failed on an entry that parses: unproven
    CompileRequired, ///< the driver refused the cached binary for the pipeline (proven invalid)
    Fatal,           ///< a creation that timed out, was poisoned or lost the device: the run ends
};

/// Session-managed explicit pipeline-binary cache (VK_KHR_pipeline_binary — VK5).
///
/// Replaces the opaque VkPipelineCache with driver-produced pipeline binaries the
/// app persists itself: a pipeline is created once with the capture flag, its
/// binaries are written to disk, and later runs create the same pipeline FROM
/// those binaries (no compilation). The win is cross-session — the measured
/// cold compile of one small compute pipeline is ~90 ms, ~0.1 ms from its
/// captured binary (PLAN §5.8 VK5 probe receipts).
///
/// Cache-validity contract (spec + Khronos blog; receipt-tested in
/// tests/component/test_pipeline_binary_cache.cpp): the driver's GLOBAL key
/// (vkGetPipelineKeyKHR with a null create-info) changes whenever binary
/// contents can change — a driver update, a feature/extension change, enabled
/// layers. On create() the stored global key is reconciled with the driver's;
/// on mismatch every cached entry is pruned (all pipelines re-capture on the
/// new driver's first run). THIS is why the cache never needs manual
/// invalidation logic of its own.
///
/// Failure policy: best-effort by design. Every cache-side failure (disk I/O,
/// decode, stale blob, binary-recreation failure) is logged and falls back to
/// from-scratch creation with re-capture — the only error that can reach the
/// caller is a genuine pipeline creation failure, reported as the same VkResult
/// an uncached path would produce. Nothing here biases the image: a pipeline
/// built from its own captured binary IS that pipeline (convergence-to-Hyperion
/// litmus passes by construction).
///
/// A warm entry is deleted only when it is proven invalid (`EntryRetry`): when
/// our own reader cannot parse it, or when the driver rejects it twice. One
/// transient `vkCreatePipelineBinariesKHR` failure costs one retry of the same
/// entry, never the cached blob and the minutes of driver JIT behind it.
/// Entries are written through `core::writeFileAtomically`, so two agents
/// sharing an executable directory never read a torn entry.
///
/// Identity: entries are keyed on the DRIVER's pipeline key
/// (vkGetPipelineKeyKHR over the caller's create-info) — the implementation
/// skips state that cannot affect the binary, so no application-side hashing
/// exists to drift. Identical create-infos may dedup onto one binary
/// (spec-legal; the Vk5 probe receipts log it).
///
/// Threading: init-time use, single-threaded (matches every current consumer).
///
/// Diagnosability: every creation runs under the core pipeline-creation
/// feedback (VkPipelineCreationFeedbackCreateInfo, core since Vulkan 1.3) and
/// logs the driver's own duration and flags — the start-up cost of a heavy
/// pipeline (Theia's GI kernel) is read from these lines, not from wall-clock
/// anecdotes (PLAN §5.8).
///
/// On by default: RenderSession::create() opens the cache at <exe-dir>/pipeline-cache
/// (HARMONIA_PIPELINE_BINARY_CACHE overrides the directory or disables it with `off`),
/// and DeviceContext::pipelineBinaryCache exposes it to the creation sites when the
/// extension is present and the cache could be opened.
class PipelineBinaryCache {
  public:
    /// Opens (or seeds) the cache directory: reconciles the stored global key
    /// with the driver's current one (mismatch → prune all entries), then
    /// writes the driver's key back so subsequent runs compare against it.
    [[nodiscard]] static std::expected<PipelineBinaryCache, std::string> create(const DeviceContext& ctx,
                                                                                std::filesystem::path directory);

    PipelineBinaryCache(PipelineBinaryCache&&) noexcept;
    PipelineBinaryCache& operator=(PipelineBinaryCache&&) noexcept;
    ~PipelineBinaryCache() noexcept = default;

    PipelineBinaryCache(const PipelineBinaryCache&) = delete;
    PipelineBinaryCache& operator=(const PipelineBinaryCache&) = delete;

    /// Compute pipeline via the cache: create-from-binary on a key hit, create
    /// with capture + store on a miss (falling back to plain creation on any
    /// cache-side failure). `info` is taken by value — the cache may append
    /// nodes to its pNext chain (binary info on a hit, capture flags on a miss)
    /// and always restores the chain before returning or falling back.
    [[nodiscard]] static std::expected<VkPipeline, VkResult>
    computePipeline(const DeviceContext& ctx, VkComputePipelineCreateInfo info, const char* debugName);

    /// Graphics variant (same contract; appended nodes go to the pNext tail).
    [[nodiscard]] static std::expected<VkPipeline, VkResult>
    graphicsPipeline(const DeviceContext& ctx, VkGraphicsPipelineCreateInfo info, const char* debugName);

    /// Ray-tracing pipeline variant (same contract; deferred operation unused —
    /// capture and consume are plain device commands; the SBT group handles of a
    /// from-binary pipeline are the driver's own compiled groups).
    [[nodiscard]] static std::expected<VkPipeline, VkResult>
    rayTracingPipeline(const DeviceContext& ctx, VkRayTracingPipelineCreateInfoKHR info, const char* debugName);

    /// Receipt counters for tests/diagnostics: cache hits, misses (captured),
    /// entries pruned by global-key changes, warm-entry attempts retried after a driver
    /// failure (`EntryRetry`) and entries deleted.
    struct Receipts {
        std::uint32_t hits = 0;
        std::uint32_t misses = 0;
        std::uint32_t pruned = 0;
        std::uint32_t retries = 0;
        std::uint32_t deletions = 0;
    };

    [[nodiscard]] const Receipts& receipts() const noexcept { return m_receipts; }

  private:
    PipelineBinaryCache(std::filesystem::path directory);

    /// Serialized blob (binary key + bytes) as persisted per cached pipeline.
    struct EntryBlob {
        VkPipelineBinaryKeyKHR key{};
        std::vector<std::uint8_t> data;
    };

    /// Why one attempt to use a warm entry failed.
    struct EntryFailure {
        EntryAttempt kind = EntryAttempt::Missing;
        VkResult result = VK_SUCCESS; ///< of a creation from the entry that did not succeed
        std::string detail;           ///< the cache-side failure, for the log
    };

    [[nodiscard]] std::expected<VkPipeline, VkResult>
    computePipelineImpl(const DeviceContext& ctx, VkComputePipelineCreateInfo info, const char* debugName) const;
    [[nodiscard]] std::expected<VkPipeline, VkResult>
    graphicsPipelineImpl(const DeviceContext& ctx, VkGraphicsPipelineCreateInfo info, const char* debugName) const;
    [[nodiscard]] std::expected<VkPipeline, VkResult> rayTracingPipelineImpl(const DeviceContext& ctx,
                                                                             VkRayTracingPipelineCreateInfoKHR info,
                                                                             const char* debugName) const;

    /// Rebuilds VkPipelineBinaryKHR handles from the on-disk entry for the given
    /// pipeline key. A missing entry is a plain miss; a corrupt one is proven invalid by
    /// our own parser; a vkCreatePipelineBinariesKHR failure is `DriverRejected`: the
    /// caller tries the same entry once more before anything is deleted (`EntryRetry`).
    [[nodiscard]] std::expected<std::vector<VkPipelineBinaryKHR>, EntryFailure>
    createBinaryHandlesFromEntry(const DeviceContext& ctx,
                                 const VkPipelineBinaryKeyKHR& pipelineKey,
                                 const char* debugName) const;

    /// The cache path of every pipeline kind, once: the driver key, the warm entry under
    /// the `EntryRetry` policy, and the capture with its store on a miss. @p create is the
    /// bounded creation of the kind (`createComputePipeline` and siblings); @p info rides
    /// along by reference because the hit and the miss append a node to its pNext chain.
    template <typename CreateInfo, typename CreateFn>
    [[nodiscard]] std::expected<VkPipeline, VkResult>
    createCached(const DeviceContext& ctx, CreateInfo& info, const char* debugName, CreateFn&& create) const;

    /// Captures the driver binaries of a CAPTURE_DATA-created pipeline into the
    /// entry file. Best-effort: failures are logged and leave the pipeline valid.
    void storeFromPipeline(const DeviceContext& ctx,
                           VkPipeline pipeline,
                           const VkPipelineBinaryKeyKHR& pipelineKey,
                           const char* debugName) const;

    std::filesystem::path m_directory;
    mutable Receipts m_receipts{};
};

/// What follows one attempt on a warm entry.
enum class EntryDecision : std::uint8_t {
    UseEntry,       ///< create the pipeline from the loaded binaries
    Recapture,      ///< delete the entry (when there is one) and create with capture instead
    RetrySameEntry, ///< read the same entry once more: nothing proves it invalid yet
    Stop,           ///< fail the creation and keep the entry: the run is ending anyway
};

/// The retry policy of a warm entry. A missing entry is a plain miss and a corrupt one is
/// deleted at once (our own parser proves it invalid, and a torn write cannot happen any
/// more since entries are written atomically). A driver failure on an entry that parses
/// proves nothing: the same entry is tried once more, and only a second failure deletes it
/// (`DriverRejected` twice). The timeout and poison results of the bounded creation are
/// `Fatal`: the entry stays and the error reaches the caller as before.
class EntryRetry {
  public:
    [[nodiscard]] constexpr EntryDecision decide(EntryAttempt outcome) noexcept {
        switch (outcome) {
        case EntryAttempt::Loaded:
            return EntryDecision::UseEntry;
        case EntryAttempt::Missing:
        case EntryAttempt::Corrupt:
        case EntryAttempt::CompileRequired:
            return EntryDecision::Recapture;
        case EntryAttempt::Fatal:
            return EntryDecision::Stop;
        case EntryAttempt::DriverRejected:
            if (m_retried) {
                return EntryDecision::Recapture;
            }
            m_retried = true;
            return EntryDecision::RetrySameEntry;
        }
        return EntryDecision::Recapture;
    }

    /// True once the same entry was tried a second time.
    [[nodiscard]] constexpr bool retried() const noexcept { return m_retried; }

  private:
    bool m_retried = false;
};

/// Runs @p attempt under @p retry until it succeeds or the policy stops retrying: @p attempt
/// uses the same warm entry (it loads it and creates the pipeline from it) and returns the
/// loaded value or its failure, an `EntryAttempt` or a structure that carries one (@p kindOf
/// reads it out). `RetrySameEntry` calls @p attempt again; every other decision returns its
/// result unchanged. The failure is injected through @p attempt, so the policy is tested
/// without a device.
template <typename Attempt, typename KindOf>
[[nodiscard]] decltype(auto) useEntryWithRetry(EntryRetry& retry, Attempt&& attempt, KindOf&& kindOf) {
    for (;;) {
        auto result = attempt();
        if (result.has_value()) {
            return result;
        }
        if (retry.decide(std::forward<KindOf>(kindOf)(result.error())) != EntryDecision::RetrySameEntry) {
            return result;
        }
    }
}

template <typename Attempt> [[nodiscard]] decltype(auto) useEntryWithRetry(EntryRetry& retry, Attempt&& attempt) {
    return useEntryWithRetry(retry, std::forward<Attempt>(attempt), [](const EntryAttempt& kind) { return kind; });
}

/// One pipeline-creation feedback's flags decoded for the diagnostics log
/// (pipeline creation feedback is core since Vulkan 1.3). The label strings are
/// the output contract of the per-creation "created in … ms" lines and are
/// covered by unit tests (tests/unit/test_pipeline_creation_feedback.cpp).
[[nodiscard]] std::string creationFeedbackLabel(VkPipelineCreationFeedbackFlags flags);

} // namespace harmonia::core

#endif // HARMONIA_CORE_PIPELINEBINARYCACHE_HPP
