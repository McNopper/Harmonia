// Unit tests — the machine profile resolver (core/FrameThrottle.hpp): the profile x
// variable matrix. The resolver is pure over the raw variable texts, so every cell is
// tested without an environment; the process accessors are read once with nothing set.
// Pure CPU: nothing here touches Vulkan.

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>
#include <string>

#include "harmonia/core/FrameThrottle.hpp"
#include "harmonia/core/HostMemoryBudget.hpp"
#include "harmonia/core/HostThreads.hpp"
#include "harmonia/core/MemoryBudget.hpp"

namespace {

namespace core = harmonia::core;
using core::BudgetGuardScope;
using core::GpuThrottleProfile;
using core::MachineProfileInputs;
using core::ProfileField;
using core::ProfileSource;

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
constexpr unsigned kCpus = 20U; // the machine the receipts come from

[[nodiscard]] std::optional<std::string> text(const char* raw) {
    return raw == nullptr ? std::nullopt : std::optional<std::string>{raw};
}

[[nodiscard]] core::MachineProfile resolve(GpuThrottleProfile profile,
                                           std::optional<std::string> lowGpuPriority = std::nullopt,
                                           std::optional<std::string> dutyPercent = std::nullopt,
                                           std::optional<std::string> budgetGuardScope = std::nullopt,
                                           std::optional<std::string> foreignPressureWarnMiB = std::nullopt,
                                           std::optional<std::string> cpuThreads = std::nullopt,
                                           std::optional<std::string> hostBudgetMiB = std::nullopt) {
    MachineProfileInputs inputs;
    inputs.profile = profile;
    inputs.lowGpuPriority = std::move(lowGpuPriority);
    inputs.dutyPercent = std::move(dutyPercent);
    inputs.budgetGuardScope = std::move(budgetGuardScope);
    inputs.foreignPressureWarnMiB = std::move(foreignPressureWarnMiB);
    inputs.cpuThreads = std::move(cpuThreads);
    inputs.hostBudgetMiB = std::move(hostBudgetMiB);
    inputs.hardwareConcurrency = kCpus;
    return core::resolveMachineProfile(inputs);
}

/// Every value of the resolver is the built-in default and came from nowhere, except the
/// duty cycle a profile sets.
void expectAllDefaults(const core::MachineProfile& resolved, bool lowGpuPriority, double dutyPercent) {
    EXPECT_EQ(resolved.lowGpuPriority, lowGpuPriority);
    EXPECT_FALSE(resolved.backgroundCpuClass);
    EXPECT_DOUBLE_EQ(resolved.dutyPercent, dutyPercent);
    EXPECT_EQ(resolved.budgetGuardScope, BudgetGuardScope::Capture);
    EXPECT_EQ(resolved.foreignPressureWarnBytes, 1536U * kMiB);
    EXPECT_EQ(resolved.cpuThreads, 8U);
    EXPECT_EQ(resolved.hostBudgetBytes, 12288U * kMiB);
    for (std::size_t i = 0; i < core::kProfileFieldCount; ++i) {
        EXPECT_FALSE(resolved.invalidVariable[i]) << "field " << i;
    }
}

} // namespace

TEST(GpuThrottleProfileParser, TheNamesAndTheDefault) {
    using core::parseGpuThrottleProfile;
    EXPECT_FALSE(parseGpuThrottleProfile(std::nullopt).valid);
    EXPECT_EQ(parseGpuThrottleProfile(std::nullopt).value, GpuThrottleProfile::Off);
    EXPECT_FALSE(parseGpuThrottleProfile(text("")).valid);
    for (const char* raw : {"server", "full"}) {
        EXPECT_TRUE(parseGpuThrottleProfile(text(raw)).valid) << raw;
        EXPECT_EQ(parseGpuThrottleProfile(text(raw)).value, GpuThrottleProfile::Off) << raw;
    }
    for (const char* raw : {"courteous", "desktop"}) {
        EXPECT_EQ(parseGpuThrottleProfile(text(raw)).value, GpuThrottleProfile::Courteous) << raw;
    }
    EXPECT_EQ(parseGpuThrottleProfile(text("shared")).value, GpuThrottleProfile::Shared);
    EXPECT_TRUE(parseGpuThrottleProfile(text("shared")).valid);
    // A typo is not a profile: the default stays and it is reported.
    for (const char* raw : {"Shared", "courteus", "1", "true", "server "}) {
        EXPECT_FALSE(parseGpuThrottleProfile(text(raw)).valid) << raw;
        EXPECT_EQ(parseGpuThrottleProfile(text(raw)).value, GpuThrottleProfile::Off) << raw;
    }
    EXPECT_EQ(core::gpuThrottleProfileName(GpuThrottleProfile::Off), "off");
    EXPECT_EQ(core::gpuThrottleProfileName(GpuThrottleProfile::Courteous), "courteous");
    EXPECT_EQ(core::gpuThrottleProfileName(GpuThrottleProfile::Shared), "shared");
}

TEST(MachineProfileResolver, NoProfileIsFullSpeedWithEveryValueTheDefault) {
    const core::MachineProfile resolved = resolve(GpuThrottleProfile::Off);
    expectAllDefaults(resolved, false, 100.0);
    for (std::size_t i = 0; i < core::kProfileFieldCount; ++i) {
        EXPECT_EQ(resolved.source[i], ProfileSource::Default) << "field " << i;
    }
}

TEST(MachineProfileResolver, CourteousLowersTheGpuPriorityAndThrottlesCaptures) {
    const core::MachineProfile resolved = resolve(GpuThrottleProfile::Courteous);
    expectAllDefaults(resolved, true, 80.0);
    EXPECT_EQ(resolved.sourceOf(ProfileField::LowGpuPriority), ProfileSource::Profile);
    EXPECT_EQ(resolved.sourceOf(ProfileField::DutyPercent), ProfileSource::Profile);
    // The window keeps its normal CPU class, the guard stays in captures, and the three
    // warnings and caps are the defaults they always were.
    EXPECT_EQ(resolved.sourceOf(ProfileField::BackgroundCpuClass), ProfileSource::Default);
    EXPECT_EQ(resolved.sourceOf(ProfileField::BudgetGuardScope), ProfileSource::Default);
    EXPECT_EQ(resolved.sourceOf(ProfileField::ForeignPressureWarn), ProfileSource::Default);
    EXPECT_EQ(resolved.sourceOf(ProfileField::CpuThreads), ProfileSource::Default);
    EXPECT_EQ(resolved.sourceOf(ProfileField::HostBudget), ProfileSource::Default);
}

TEST(MachineProfileResolver, SharedBundlesTheCourteousValuesTheWindowClassAndTheGuard) {
    const core::MachineProfile resolved = resolve(GpuThrottleProfile::Shared);
    EXPECT_TRUE(resolved.lowGpuPriority);
    EXPECT_TRUE(resolved.backgroundCpuClass) << "the interactive window runs at the below-normal CPU class";
    EXPECT_DOUBLE_EQ(resolved.dutyPercent, 80.0);
    EXPECT_EQ(resolved.budgetGuardScope, BudgetGuardScope::Always);
    EXPECT_EQ(resolved.foreignPressureWarnBytes, 1536U * kMiB) << "the foreign-pressure warning is on";
    EXPECT_EQ(resolved.cpuThreads, 8U) << "the thread cap";
    EXPECT_EQ(resolved.hostBudgetBytes, 12288U * kMiB) << "the host-commit warning is on";
    for (const ProfileField field : {ProfileField::LowGpuPriority,
                                     ProfileField::BackgroundCpuClass,
                                     ProfileField::DutyPercent,
                                     ProfileField::BudgetGuardScope}) {
        EXPECT_EQ(resolved.sourceOf(field), ProfileSource::Profile) << static_cast<int>(field);
    }
    for (const ProfileField field :
         {ProfileField::ForeignPressureWarn, ProfileField::CpuThreads, ProfileField::HostBudget}) {
        EXPECT_EQ(resolved.sourceOf(field), ProfileSource::Default) << static_cast<int>(field);
    }
}

TEST(MachineProfileResolver, EveryExplicitVariableWinsOverShared) {
    const core::MachineProfile resolved = resolve(GpuThrottleProfile::Shared,
                                                  text("0"),       // HARMONIA_GPU_LOW_PRIORITY
                                                  text("50"),      // HARMONIA_THROTTLE_DUTY_PCT
                                                  text("capture"), // HARMONIA_BUDGET_GUARD_SCOPE
                                                  text("0"),       // HARMONIA_FOREIGN_PRESSURE_WARN_MIB
                                                  text("3"),       // HARMONIA_CPU_THREADS
                                                  text("4096"));   // HARMONIA_HOST_BUDGET_MIB
    EXPECT_FALSE(resolved.lowGpuPriority) << "0 turns the profile's low GPU priority off";
    EXPECT_DOUBLE_EQ(resolved.dutyPercent, 50.0);
    EXPECT_EQ(resolved.budgetGuardScope, BudgetGuardScope::Capture) << "the explicit scope keeps capture";
    EXPECT_EQ(resolved.foreignPressureWarnBytes, 0U) << "0 switches the warning off";
    EXPECT_EQ(resolved.cpuThreads, 3U);
    EXPECT_EQ(resolved.hostBudgetBytes, 4096U * kMiB);
    // The window's CPU class has no variable of its own: the profile alone decides it.
    EXPECT_TRUE(resolved.backgroundCpuClass);
    for (std::size_t i = 0; i < core::kProfileFieldCount; ++i) {
        EXPECT_FALSE(resolved.invalidVariable[i]) << "field " << i;
    }
    for (const ProfileField field : {ProfileField::LowGpuPriority,
                                     ProfileField::DutyPercent,
                                     ProfileField::BudgetGuardScope,
                                     ProfileField::ForeignPressureWarn,
                                     ProfileField::CpuThreads,
                                     ProfileField::HostBudget}) {
        EXPECT_EQ(resolved.sourceOf(field), ProfileSource::Variable) << static_cast<int>(field);
    }
}

TEST(MachineProfileResolver, ExplicitVariablesAlsoWinWithoutAProfile) {
    // HARMONIA_GPU_LOW_PRIORITY=1 alone lowers the GPU priority, as before the profile.
    const core::MachineProfile low = resolve(GpuThrottleProfile::Off, text("1"));
    EXPECT_TRUE(low.lowGpuPriority);
    EXPECT_EQ(low.sourceOf(ProfileField::LowGpuPriority), ProfileSource::Variable);
    EXPECT_DOUBLE_EQ(low.dutyPercent, 100.0) << "and does not throttle";
    // `0` under courteous turns both the queue priority and the WDDM class off (A9: one
    // resolved value drives both).
    const core::MachineProfile off = resolve(GpuThrottleProfile::Courteous, text("0"));
    EXPECT_FALSE(off.lowGpuPriority);
    EXPECT_EQ(off.sourceOf(ProfileField::LowGpuPriority), ProfileSource::Variable);
    EXPECT_DOUBLE_EQ(off.dutyPercent, 80.0) << "the rest of the profile stays";
    // The scope alone, the duty alone.
    EXPECT_EQ(resolve(GpuThrottleProfile::Off, std::nullopt, std::nullopt, text("always")).budgetGuardScope,
              BudgetGuardScope::Always);
    EXPECT_EQ(resolve(GpuThrottleProfile::Off, std::nullopt, std::nullopt, text("off")).budgetGuardScope,
              BudgetGuardScope::Off);
    EXPECT_DOUBLE_EQ(resolve(GpuThrottleProfile::Off, std::nullopt, text("25")).dutyPercent, 25.0);
    // A duty above 100 is clamped to no sleep; below 1 to 1.
    EXPECT_DOUBLE_EQ(resolve(GpuThrottleProfile::Shared, std::nullopt, text("150")).dutyPercent, 100.0);
    EXPECT_DOUBLE_EQ(resolve(GpuThrottleProfile::Shared, std::nullopt, text("0.5")).dutyPercent, 1.0);
}

TEST(MachineProfileResolver, AnInvalidVariableKeepsTheProfileValueAndIsRecorded) {
    const core::MachineProfile shared = resolve(GpuThrottleProfile::Shared,
                                                text("true"), // neither 0 nor 1
                                                std::nullopt, // the duty is documented as ignored
                                                text("sometimes"),
                                                text("1.5"),
                                                text("abc"),
                                                text("-5"));
    EXPECT_TRUE(shared.lowGpuPriority) << "the profile's value stays";
    EXPECT_EQ(shared.budgetGuardScope, BudgetGuardScope::Always) << "the profile's value stays";
    EXPECT_EQ(shared.foreignPressureWarnBytes, 1536U * kMiB);
    EXPECT_EQ(shared.cpuThreads, 8U);
    EXPECT_EQ(shared.hostBudgetBytes, 12288U * kMiB);
    EXPECT_TRUE(shared.invalidVariable[core::fieldIndex(ProfileField::LowGpuPriority)]);
    EXPECT_TRUE(shared.invalidVariable[core::fieldIndex(ProfileField::BudgetGuardScope)]);
    EXPECT_TRUE(shared.invalidVariable[core::fieldIndex(ProfileField::ForeignPressureWarn)]);
    EXPECT_TRUE(shared.invalidVariable[core::fieldIndex(ProfileField::CpuThreads)]);
    EXPECT_TRUE(shared.invalidVariable[core::fieldIndex(ProfileField::HostBudget)]);
    EXPECT_FALSE(shared.invalidVariable[core::fieldIndex(ProfileField::DutyPercent)]);
    // The kept values are the profile's, so that is where they come from.
    EXPECT_EQ(shared.sourceOf(ProfileField::LowGpuPriority), ProfileSource::Profile);
    EXPECT_EQ(shared.sourceOf(ProfileField::BudgetGuardScope), ProfileSource::Profile);
    EXPECT_EQ(shared.sourceOf(ProfileField::ForeignPressureWarn), ProfileSource::Default);

    // Without a profile the kept values are the defaults.
    const core::MachineProfile plain = resolve(GpuThrottleProfile::Off, text("yes"), std::nullopt, text("sometimes"));
    EXPECT_FALSE(plain.lowGpuPriority);
    EXPECT_EQ(plain.budgetGuardScope, BudgetGuardScope::Capture);
    EXPECT_TRUE(plain.invalidVariable[core::fieldIndex(ProfileField::LowGpuPriority)]);
    EXPECT_TRUE(plain.invalidVariable[core::fieldIndex(ProfileField::BudgetGuardScope)]);

    // A duty that does not parse is ignored: the profile's value, not recorded.
    const core::MachineProfile duty = resolve(GpuThrottleProfile::Shared, std::nullopt, text("half"));
    EXPECT_DOUBLE_EQ(duty.dutyPercent, 80.0);
    EXPECT_EQ(duty.sourceOf(ProfileField::DutyPercent), ProfileSource::Profile);
}

TEST(MachineProfileResolver, TheThreadCapFollowsTheMachineAndTheVariable) {
    MachineProfileInputs inputs;
    inputs.hardwareConcurrency = 4U;
    EXPECT_EQ(core::resolveMachineProfile(inputs).cpuThreads, 2U);
    inputs.cpuThreads = text("16");
    EXPECT_EQ(core::resolveMachineProfile(inputs).cpuThreads, 16U);
    inputs.cpuThreads = text("0");
    EXPECT_EQ(core::resolveMachineProfile(inputs).cpuThreads, 2U) << "an invalid value keeps the default";
}

TEST(MachineProfileLine, NamesTheProfileAndTheSourceOfEveryValue) {
    const core::MachineProfile shared = resolve(GpuThrottleProfile::Shared);
    EXPECT_EQ(core::describeMachineProfile(shared),
              "Machine profile 'shared' (HARMONIA_GPU_THROTTLE_PROFILE): gpu_low_priority=true (profile), "
              "cpu_background_class=true (profile), capture_duty_pct=80 (profile), budget_guard_scope=always "
              "(profile), foreign_pressure_warn_mib=1536 (default), cpu_threads=8 (default), "
              "host_budget_mib=12288 (default)");
    // An explicit variable is named where it won.
    const core::MachineProfile explicitScope =
        resolve(GpuThrottleProfile::Shared, std::nullopt, std::nullopt, text("capture"));
    EXPECT_NE(
        core::describeMachineProfile(explicitScope).find("budget_guard_scope=capture (HARMONIA_BUDGET_GUARD_SCOPE)"),
        std::string::npos);
    EXPECT_NE(core::describeMachineProfile(explicitScope).find("gpu_low_priority=true (profile)"), std::string::npos);
    // The courteous profile leaves the window's class and the guard alone.
    const core::MachineProfile courteous = resolve(GpuThrottleProfile::Courteous);
    EXPECT_NE(core::describeMachineProfile(courteous).find("cpu_background_class=false (default)"), std::string::npos);
    EXPECT_NE(core::describeMachineProfile(courteous).find("budget_guard_scope=capture (default)"), std::string::npos);
    // A fraction in a duty value is not truncated.
    EXPECT_NE(core::describeMachineProfile(resolve(GpuThrottleProfile::Off, std::nullopt, text("80.5")))
                  .find("capture_duty_pct=80.5 (HARMONIA_THROTTLE_DUTY_PCT)"),
              std::string::npos);
}

TEST(MachineProfileAccessors, NothingSetIsTheDefaultProfile) {
    // The variables are unset in a test environment: every accessor sees the defaults,
    // and they all read the one resolved profile.
    const core::MachineProfile& resolved = core::machineProfile();
    EXPECT_EQ(resolved.profile, GpuThrottleProfile::Off);
    EXPECT_FALSE(resolved.lowGpuPriority);
    EXPECT_FALSE(resolved.backgroundCpuClass);
    EXPECT_EQ(core::budgetGuardScope(), BudgetGuardScope::Capture);
    EXPECT_EQ(core::foreignPressureWarnBytes(), 1536U * kMiB);
    EXPECT_EQ(core::hostBudgetPolicy().budgetBytes, core::kDefaultHostBudgetMiB * kMiB);
    EXPECT_EQ(&core::machineProfile(), &resolved) << "one resolved profile per process";
    EXPECT_EQ(core::budgetGuardScopeName(BudgetGuardScope::Off), "off");
    EXPECT_EQ(core::budgetGuardScopeName(BudgetGuardScope::Capture), "capture");
    EXPECT_EQ(core::budgetGuardScopeName(BudgetGuardScope::Always), "always");
    EXPECT_EQ(core::kDefaultHostCommitFloorMiB, 2048U);
}
