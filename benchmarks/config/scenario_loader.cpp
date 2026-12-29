// =============================================================================
// scenario_loader.cpp
// Parses a JSON scenario matrix → AllocBenchConfig[].
// =============================================================================

#include "scenario_loader.hpp"
#include "../experiments/external_allocator.hpp"
#include "../common/allocator_capabilities.hpp"
#include "../runner/experiment_registry.hpp"
#include "../runner/experiment_descriptor.hpp"
#include <nlohmann/json.hpp>
#include <fstream>
#include <stdexcept>
#include <string>
#include <cstdio>

namespace core::bench {

// ============================================================================
// Internal helpers
// ============================================================================

namespace {

bool ParseAllocatorType(const std::string& s, AllocatorType& out) noexcept {
    if (s == "external")        { out = AllocatorType::External;       return true; }
    if (s == "malloc")          { out = AllocatorType::Malloc;         return true; }
    if (s == "monotonic_arena") { out = AllocatorType::MonotonicArena; return true; }
    if (s == "pool_allocator")  { out = AllocatorType::Pool;           return true; }
    if (s == "segregated_list") { out = AllocatorType::SegregatedList; return true; }
    return false;
}

bool ParseLifetimeModel(const std::string& s, LifetimeModel& out) noexcept {
    if (s == "fifo")       { out = LifetimeModel::Fifo;      return true; }
    if (s == "lifo")       { out = LifetimeModel::Lifo;      return true; }
    if (s == "random")     { out = LifetimeModel::Random;    return true; }
    if (s == "long_lived") { out = LifetimeModel::LongLived; return true; }
    if (s == "bounded")    { out = LifetimeModel::Bounded;   return true; }
    return false;
}

bool ParseWorkloadProfile(const std::string& s, WorkloadProfile& out) noexcept {
    if (s == "fixed_small")        { out = WorkloadProfile::FixedSmall;        return true; }
    if (s == "variable_size")      { out = WorkloadProfile::VariableSize;      return true; }
    if (s == "churn")              { out = WorkloadProfile::Churn;             return true; }
    if (s == "fixed_small_large")  { out = WorkloadProfile::FixedSmallLarge;   return true; }
    if (s == "variable_size_large"){ out = WorkloadProfile::VariableSizeLarge;  return true; }
    if (s == "heavy_churn")        { out = WorkloadProfile::HeavyChurn;        return true; }
    if (s == "ideal_fit_32")       { out = WorkloadProfile::IdealFit32;        return true; }
    return false;
}

// Persistent storage for scenario name strings (loaded scenarios live until program exit).
// Simple bump allocator: enough for 256 scenarios × 128 chars each.
static constexpr usize kNameStorageSize = kMaxLoadedScenarios * 128;
static char   s_nameStorage[kNameStorageSize];
static usize  s_nameStorageUsed = 0;

// Allocate a copy of str in the persistent name storage.
// Returns nullptr if storage is exhausted.
const char* StoreName(const std::string& str) noexcept {
    const usize len = str.size() + 1; // +1 for null terminator
    if (s_nameStorageUsed + len > kNameStorageSize) {
        return nullptr;
    }
    char* dest = s_nameStorage + s_nameStorageUsed;
    for (usize i = 0; i < str.size(); ++i) {
        dest[i] = str[i];
    }
    dest[str.size()] = '\0';
    s_nameStorageUsed += len;
    return dest;
}

// Workloads referenced by loaded scenarios. Replaced by the next load.
constexpr usize kMaxProfiles = 16;
MixedLifetimeWorkload s_mixedWorkloads[kMaxProfiles];

const char* RequireName(const std::string& name) {
    const char* stored = StoreName(name);
    if (!stored) throw std::runtime_error("name storage exhausted");
    return stored;
}

// Reject missing, negative and oversized values instead of converting them.
u64 RequireUnsigned(const nlohmann::json& object, const char* key, u64 limit = 0xFFFFFFFFu) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_unsigned() || it->get<u64>() > limit)
        throw std::runtime_error(std::string("expected an unsigned integer '") + key + "'");
    return it->get<u64>();
}

// A misspelled or unsupported parameter must not silently change the experiment.
void RequireOnlyKeys(const nlohmann::json& object, std::initializer_list<const char*> allowed) {
    if (!object.is_object()) throw std::runtime_error("expected an object");
    for (const auto& [key, value] : object.items()) {
        bool known = false;
        for (const char* name : allowed) known = known || key == name;
        if (!known) throw std::runtime_error("unknown key '" + key + "'");
    }
}

LifetimeDistribution ParseLifetimeDistribution(const nlohmann::json& value) {
    LifetimeDistribution result;
    const auto type = value.at("type").get<std::string>();
    if (type == "exponential") {
        RequireOnlyKeys(value, {"type", "mean"});
        result.type = LifetimeDistributionType::Exponential;
        result.mean = static_cast<u32>(RequireUnsigned(value, "mean"));
    } else if (type == "uniform") {
        RequireOnlyKeys(value, {"type", "min", "max"});
        result.type = LifetimeDistributionType::Uniform;
        result.min = static_cast<u32>(RequireUnsigned(value, "min"));
        result.max = static_cast<u32>(RequireUnsigned(value, "max"));
    } else if (type == "permanent") {
        RequireOnlyKeys(value, {"type"});
        result.type = LifetimeDistributionType::Permanent;
    } else {
        throw std::runtime_error("unknown lifetime type '" + type + "'");
    }
    return result;
}

// Throws std::runtime_error or a JSON exception for malformed profiles.
void ParseMixedLifetimeWorkload(const std::string& name, const nlohmann::json& profile,
                                MixedLifetimeWorkload& out) {
    out = MixedLifetimeWorkload{};
    out.name = RequireName(name);
    RequireOnlyKeys(profile, {"lifetime_classes", "stages"});

    const auto& classes = profile.at("lifetime_classes");
    const auto& stages = profile.at("stages");
    if (!classes.is_array() || classes.size() > MixedLifetimeWorkload::kMaxClasses ||
        !stages.is_array() || stages.size() > MixedLifetimeWorkload::kMaxStages)
        throw std::runtime_error("expected at most 8 lifetime_classes and 8 stages");

    for (const auto& item : classes) {
        RequireOnlyKeys(item, {"name", "size_min", "size_max", "lifetime"});
        auto& cls = out.classes[out.classCount++];
        cls.name = RequireName(item.at("name").get<std::string>());
        cls.size.minSize = static_cast<u32>(RequireUnsigned(item, "size_min"));
        cls.size.maxSize = static_cast<u32>(RequireUnsigned(item, "size_max"));
        cls.lifetime = ParseLifetimeDistribution(item.at("lifetime"));
    }
    for (const auto& item : stages) {
        RequireOnlyKeys(item, {"name", "allocations", "weights"});
        auto& stage = out.stages[out.stageCount++];
        stage.name = RequireName(item.at("name").get<std::string>());
        stage.allocations = RequireUnsigned(item, "allocations", MixedLifetimeWorkload::kMaxAllocations);
        const auto& weights = item.at("weights");
        if (!weights.is_object()) throw std::runtime_error("expected 'weights' by class name");
        for (const auto& [className, weight] : weights.items()) {
            u32 c = 0;
            while (c < out.classCount && className != out.classes[c].name) ++c;
            if (c == out.classCount)
                throw std::runtime_error("unknown lifetime class '" + className + "' in stage weights");
            stage.weights[c] = static_cast<u32>(RequireUnsigned(weights, className.c_str()));
        }
    }
    for (u32 a = 0; a < out.classCount; ++a)
        for (u32 b = a + 1; b < out.classCount; ++b)
            if (std::string(out.classes[a].name) == out.classes[b].name)
                throw std::runtime_error("duplicate lifetime class name");

    if (const char* error = ValidateMixedLifetimeWorkload(out)) throw std::runtime_error(error);
}

nlohmann::ordered_json DescribeMixedLifetimeScenario(const AllocBenchConfig& cfg) {
    const auto& workload = *cfg.mixedLifetimes;
    nlohmann::ordered_json result;
    result["scenario"] = cfg.scenarioName;
    result["workload"] = workload.name;
    auto& classes = result["lifetime_classes"] = nlohmann::ordered_json::array();
    for (u32 c = 0; c < workload.classCount; ++c) {
        const auto& cls = workload.classes[c];
        nlohmann::ordered_json lifetime;
        switch (cls.lifetime.type) {
            case LifetimeDistributionType::Exponential:
                lifetime["type"] = "exponential";
                lifetime["mean"] = cls.lifetime.mean;
                break;
            case LifetimeDistributionType::Uniform:
                lifetime["type"] = "uniform";
                lifetime["min"] = cls.lifetime.min;
                lifetime["max"] = cls.lifetime.max;
                break;
            case LifetimeDistributionType::Permanent:
                lifetime["type"] = "permanent";
                break;
        }
        classes.push_back({{"name", cls.name}, {"size_min", cls.size.minSize},
                           {"size_max", cls.size.maxSize}, {"lifetime", lifetime}});
    }
    auto& stages = result["stages"] = nlohmann::ordered_json::array();
    for (u32 s = 0; s < workload.stageCount; ++s) {
        const auto& stage = workload.stages[s];
        nlohmann::ordered_json shares;
        for (u32 c = 0; c < workload.classCount; ++c) shares[workload.classes[c].name] = workload.Share(s, c);
        stages.push_back({{"name", stage.name}, {"phase", s ? "Steady" : "RampUp"},
                          {"allocations", stage.allocations}, {"shares", shares}});
    }
    return result;
}

} // anonymous namespace

// Forward declaration — full definition after the second anonymous namespace
void ResetLoaderState() noexcept;

// ============================================================================
// LoadScenariosFromJson
// ============================================================================

ScenarioLoadResult LoadScenariosFromJson(const char* path) noexcept {
    ScenarioLoadResult result{};

    // Reset global loader state to avoid accumulation across repeated loads.
    ResetLoaderState();

    if (path == nullptr) {
        snprintf(result.errorMessage, sizeof(result.errorMessage),
                 "LoadScenariosFromJson: path is null");
        return result;
    }

    try {
        std::ifstream f(path);
        if (!f.is_open()) {
            snprintf(result.errorMessage, sizeof(result.errorMessage),
                     "Cannot open file: %s", path);
            return result;
        }

        const nlohmann::json root = nlohmann::json::parse(f, /*cb=*/nullptr,
                                                           /*throw_exceptions=*/true,
                                                           /*ignore_comments=*/true);

        // ----------------------------------------------------------------
        // 1. Parse workload_profiles → lookup table
        // ----------------------------------------------------------------

        struct ProfileParams {
            u32  sizeMin        = 32;
            u32  sizeMax        = 32;
            u64  operationCount = 100000;
            u32  maxLiveObjects = 1000;
            f32  allocFreeRatio = 0.5f;
            const MixedLifetimeWorkload* mixed = nullptr;
        };

        struct ProfileEntry { std::string name; ProfileParams params; };
        ProfileEntry profiles[kMaxProfiles];
        usize profileCount = 0;

        if (root.contains("workload_profiles") && root["workload_profiles"].is_object()) {
            for (auto& [key, val] : root["workload_profiles"].items()) {
                if (profileCount >= kMaxProfiles) break;
                ProfileParams& p = profiles[profileCount].params;
                profiles[profileCount].name = key;
                if (val.contains("lifetime_classes")) {
                    try {
                        ParseMixedLifetimeWorkload(key, val, s_mixedWorkloads[profileCount]);
                    } catch (const std::exception& ex) {
                        snprintf(result.errorMessage, sizeof(result.errorMessage),
                                 "Workload '%s': %s", key.c_str(), ex.what());
                        return result;
                    }
                    p.mixed = &s_mixedWorkloads[profileCount++];
                    continue;
                }
                if (val.contains("size_min"))         p.sizeMin        = val["size_min"].get<u32>();
                if (val.contains("size_max"))         p.sizeMax        = val["size_max"].get<u32>();
                if (val.contains("operation_count"))  p.operationCount = val["operation_count"].get<u64>();
                if (val.contains("max_live_objects")) p.maxLiveObjects = val["max_live_objects"].get<u32>();
                if (val.contains("alloc_free_ratio")) p.allocFreeRatio = val["alloc_free_ratio"].get<f32>();
                ++profileCount;
            }
        }

        auto findProfile = [&](const std::string& name) -> const ProfileParams* {
            for (usize i = 0; i < profileCount; ++i) {
                if (profiles[i].name == name) return &profiles[i].params;
            }
            return nullptr;
        };

        // ----------------------------------------------------------------
        // 2a. Parse run_prefix (used for output dirs and category)
        // ----------------------------------------------------------------
        {
            std::string runPrefixStr;
            if (root.contains("run_prefix") && root["run_prefix"].is_string()) {
                runPrefixStr = root["run_prefix"].get<std::string>();
            } else {
                // Derive from filename: "config/article1_matrix.json" -> "article1_matrix"
                runPrefixStr = path;
                auto lastSlash = runPrefixStr.find_last_of("/\\");
                if (lastSlash != std::string::npos) runPrefixStr = runPrefixStr.substr(lastSlash + 1);
                auto dot = runPrefixStr.find_last_of('.');
                if (dot != std::string::npos) runPrefixStr = runPrefixStr.substr(0, dot);
            }
            snprintf(result.runPrefix, sizeof(result.runPrefix), "%s", runPrefixStr.c_str());
            snprintf(result.category, sizeof(result.category), "%s", runPrefixStr.c_str());
        }

        // ----------------------------------------------------------------
        // 2b. Parse top-level defaults (seed, repetitions)
        // ----------------------------------------------------------------
        // NOTE: seed=0 is treated as "not set" throughout the loader.
        // A JSON value of "default_seed": 0 (or per-scenario "seed": 0) will be
        // ignored and the runner's built-in default (or CLI --seed) will be used.
        // Use any non-zero seed value (e.g. 1, 42, 0xDEAD) to pin reproducibility.

        u64 defaultSeed        = 0;
        u32 defaultRepetitions = 0;
        u32 defaultWarmup      = 0;

        if (root.contains("default_seed") && root["default_seed"].is_number_unsigned()) {
            defaultSeed = root["default_seed"].get<u64>();
        }
        if (root.contains("default_repetitions") && root["default_repetitions"].is_number_unsigned()) {
            defaultRepetitions = root["default_repetitions"].get<u32>();
        }
        if (root.contains("default_warmup") && root["default_warmup"].is_number_unsigned()) {
            defaultWarmup = root["default_warmup"].get<u32>();
        }

        // ----------------------------------------------------------------
        // 3. Parse scenarios array
        // ----------------------------------------------------------------

        if (!root.contains("scenarios") || !root["scenarios"].is_array()) {
            snprintf(result.errorMessage, sizeof(result.errorMessage),
                     "JSON missing 'scenarios' array: %s", path);
            return result;
        }

        for (const auto& item : root["scenarios"]) {
            if (result.count >= kMaxLoadedScenarios) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Exceeded kMaxLoadedScenarios (%u)", kMaxLoadedScenarios);
                return result;
            }

            AllocBenchConfig& cfg = result.scenarios[result.count];

            // --- name ---
            if (!item.contains("name") || !item["name"].is_string()) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario %u missing 'name'", result.count);
                return result;
            }
            const std::string nameStr = item["name"].get<std::string>();
            cfg.scenarioName = StoreName(nameStr);
            if (cfg.scenarioName == nullptr) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Name storage exhausted at scenario %u", result.count);
                return result;
            }

            // --- allocator ---
            if (!item.contains("allocator") || !item["allocator"].is_string()) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s' missing 'allocator'", cfg.scenarioName);
                return result;
            }
            if (!ParseAllocatorType(item["allocator"].get<std::string>(), cfg.allocatorType)) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': unknown allocator '%s'",
                         cfg.scenarioName, item["allocator"].get<std::string>().c_str());
                return result;
            }

            // --- lifetime ---
            if (!item.contains("lifetime") || !item["lifetime"].is_string()) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s' missing 'lifetime'", cfg.scenarioName);
                return result;
            }
            const std::string lifetimeName = item["lifetime"].get<std::string>();
            const bool isMixed = lifetimeName == "mixed";
            if (isMixed) {
                cfg.lifetime = LifetimeModel::Random; // Closest single model for allocator adapters
            } else if (!ParseLifetimeModel(lifetimeName, cfg.lifetime)) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': unknown lifetime '%s'",
                         cfg.scenarioName, lifetimeName.c_str());
                return result;
            }

            // --- workload profile ---
            if (!item.contains("workload") || !item["workload"].is_string()) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s' missing 'workload'", cfg.scenarioName);
                return result;
            }
            const std::string workloadName = item["workload"].get<std::string>();
            const ProfileParams* prof = findProfile(workloadName);
            if (prof == nullptr) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': unknown workload profile '%s'",
                         cfg.scenarioName, workloadName.c_str());
                return result;
            }
            if (isMixed != (prof->mixed != nullptr)) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': lifetime 'mixed' and a workload with lifetime_classes "
                         "must be used together", cfg.scenarioName);
                return result;
            }
            cfg.sizeMin        = prof->sizeMin;
            cfg.sizeMax        = prof->sizeMax;
            cfg.operationCount = prof->operationCount;
            cfg.maxLiveObjects = prof->maxLiveObjects;
            cfg.allocFreeRatio = prof->allocFreeRatio;
            if (isMixed) {
                cfg.mixedLifetimes = prof->mixed;
                cfg.workload       = WorkloadProfile::MixedLifetime;
                cfg.sizeMin        = prof->mixed->MinSize();
                cfg.sizeMax        = prof->mixed->MaxSize();
                cfg.operationCount = prof->mixed->TotalAllocations();
                // Upper bound. The experiment uses the exact peak of the generated plan.
                cfg.maxLiveObjects = static_cast<u32>(cfg.operationCount);
            }

            // --- numeric sanity validation ---
            if (cfg.sizeMin < 1) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': sizeMin must be >= 1 (got %u)",
                         cfg.scenarioName, cfg.sizeMin);
                return result;
            }
            if (cfg.sizeMax < cfg.sizeMin) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': sizeMax (%u) must be >= sizeMin (%u)",
                         cfg.scenarioName, cfg.sizeMax, cfg.sizeMin);
                return result;
            }
            if (cfg.operationCount == 0) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': operation_count must be > 0",
                         cfg.scenarioName);
                return result;
            }
            if (cfg.maxLiveObjects == 0) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': max_live_objects must be > 0",
                         cfg.scenarioName);
                return result;
            }
            if (!(cfg.allocFreeRatio >= 0.0f && cfg.allocFreeRatio <= 1.0f)) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': alloc_free_ratio must be in [0.0, 1.0]",
                         cfg.scenarioName);
                return result;
            }
            if (!isMixed && !ParseWorkloadProfile(workloadName, cfg.workload)) {
                // findProfile succeeded but ParseWorkloadProfile didn't — should never happen
                // if both tables are in sync; treat as internal error
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': workload profile '%s' has no enum mapping",
                         cfg.scenarioName, workloadName.c_str());
                return result;
            }

            if (item.contains("retention_groups") || item.contains("survivors_per_group")) {
                const auto groups = item.value("retention_groups", u64{0});
                const auto survivors = item.value("survivors_per_group", u64{0});
                constexpr u64 maxGroupCount = 0xFFFFFFFFu;
                if (!item.contains("retention_groups") || !item["retention_groups"].is_number_unsigned() ||
                    !item.contains("survivors_per_group") || !item["survivors_per_group"].is_number_unsigned() ||
                    !groups || groups > maxGroupCount || survivors > maxGroupCount || survivors >= cfg.operationCount ||
                    cfg.sizeMin != cfg.sizeMax || cfg.lifetime != LifetimeModel::LongLived ||
                    cfg.operationCount > kU64Max / groups / cfg.sizeMax ||
                    (cfg.allocatorType != AllocatorType::Malloc && cfg.allocatorType != AllocatorType::External)) {
                    snprintf(result.errorMessage, sizeof(result.errorMessage),
                             "Scenario '%s': group retention requires malloc or an external adapter, "
                             "fixed-size long_lived requests and fewer survivors than objects per group",
                             cfg.scenarioName);
                    return result;
                }
                cfg.retentionGroups = static_cast<u32>(groups);
                cfg.survivorsPerGroup = static_cast<u32>(survivors);
            }

            if (cfg.allocatorType == AllocatorType::External) {
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
                auto adapterConfig = cfg;
                if (cfg.retentionGroups) adapterConfig.maxLiveObjects = 0;
                const char* error = nullptr;
                if (ExternalAllocatorUsesReset() && cfg.retentionGroups)
                    error = "group retention requires per-object deallocation";
                else if (ExternalAllocatorUsesReset() && cfg.lifetime != LifetimeModel::LongLived)
                    error = "reset-only adapters require long_lived";
                else
                    error = ValidateExternalAllocator(adapterConfig);
#else
                const char* error = "configure with COREAPP_ALLOCATOR_ADAPTER pointing to an adapter directory";
#endif
                if (error) {
                    snprintf(result.errorMessage, sizeof(result.errorMessage),
                             "Scenario '%s': %s", cfg.scenarioName, error);
                    return result;
                }
            }
            // --- capability-based compatibility validation ---
            const char* compatError = ValidateScenarioCompatibility(
                cfg.allocatorType, cfg.workload, cfg.lifetime);
            if (compatError != nullptr) {
                snprintf(result.errorMessage, sizeof(result.errorMessage),
                         "Scenario '%s': %s", cfg.scenarioName, compatError);
                return result;
            }

            // --- optional overrides ---
            // NOTE: seed=0 is treated as "not set" — a per-scenario "seed": 0 falls back
            // to default_seed (if non-zero), then to the runner's global default/CLI value.
            if (item.contains("seed") && item["seed"].is_number_unsigned()) {
                cfg.seed = item["seed"].get<u64>();
            } else if (defaultSeed != 0) {
                cfg.seed = defaultSeed;
            }
            if (item.contains("repetitions") && item["repetitions"].is_number_unsigned()) {
                cfg.repetitions = item["repetitions"].get<u32>();
            } else if (defaultRepetitions != 0) {
                cfg.repetitions = defaultRepetitions;
            }
            if (item.contains("warmup") && item["warmup"].is_number_unsigned()) {
                cfg.warmup = item["warmup"].get<u32>();
            } else if (defaultWarmup != 0) {
                cfg.warmup = defaultWarmup;
            }
            if (item.contains("pool_block_size") && item["pool_block_size"].is_number_unsigned()) {
                cfg.poolBlockSize = item["pool_block_size"].get<u32>();
            }
            if (item.contains("pool_block_count") && item["pool_block_count"].is_number_unsigned()) {
                cfg.poolBlockCount = item["pool_block_count"].get<u32>();
            }

            ++result.count;
        }

        result.ok = true;

    } catch (const std::exception& ex) {
        snprintf(result.errorMessage, sizeof(result.errorMessage),
                 "JSON parse error in '%s': %s", path, ex.what());
    } catch (...) {
        snprintf(result.errorMessage, sizeof(result.errorMessage),
                 "Unknown error while loading '%s'", path);
    }

    return result;
}

// ============================================================================
// RegisterLoadedScenario
// ============================================================================

namespace {

// Dynamic factory table for loaded scenarios.
// Stores AllocBenchConfig by value so factories remain valid after LoadScenariosFromJson returns.
static constexpr u32 kMaxDynamicFactories = kMaxLoadedScenarios;
static_assert(kMaxLoadedScenarios <= 256,
              "kMaxLoadedScenarios exceeds the factory shim table size (256). "
              "Expand kDynamicFactories or lower kMaxLoadedScenarios.");
static AllocBenchConfig s_dynamicConfigs[kMaxDynamicFactories];
static std::string      s_dynamicWorkloads[kMaxDynamicFactories];
static u32              s_dynamicCount = 0;

template<u32 N>
IExperiment* DynamicFactory() noexcept {
    return AllocBenchExperiment::Create(s_dynamicConfigs[N]);
}

// Hand-written table of 256 factory shims (same pattern as static_matrix_registry.cpp).
// Only entries [0 .. s_dynamicCount) are ever called.
#define F(n) DynamicFactory<n>
static const ExperimentFactory kDynamicFactories[kMaxDynamicFactories] = {
    F(  0),F(  1),F(  2),F(  3),F(  4),F(  5),F(  6),F(  7),
    F(  8),F(  9),F( 10),F( 11),F( 12),F( 13),F( 14),F( 15),
    F( 16),F( 17),F( 18),F( 19),F( 20),F( 21),F( 22),F( 23),
    F( 24),F( 25),F( 26),F( 27),F( 28),F( 29),F( 30),F( 31),
    F( 32),F( 33),F( 34),F( 35),F( 36),F( 37),F( 38),F( 39),
    F( 40),F( 41),F( 42),F( 43),F( 44),F( 45),F( 46),F( 47),
    F( 48),F( 49),F( 50),F( 51),F( 52),F( 53),F( 54),F( 55),
    F( 56),F( 57),F( 58),F( 59),F( 60),F( 61),F( 62),F( 63),
    F( 64),F( 65),F( 66),F( 67),F( 68),F( 69),F( 70),F( 71),
    F( 72),F( 73),F( 74),F( 75),F( 76),F( 77),F( 78),F( 79),
    F( 80),F( 81),F( 82),F( 83),F( 84),F( 85),F( 86),F( 87),
    F( 88),F( 89),F( 90),F( 91),F( 92),F( 93),F( 94),F( 95),
    F( 96),F( 97),F( 98),F( 99),F(100),F(101),F(102),F(103),
    F(104),F(105),F(106),F(107),F(108),F(109),F(110),F(111),
    F(112),F(113),F(114),F(115),F(116),F(117),F(118),F(119),
    F(120),F(121),F(122),F(123),F(124),F(125),F(126),F(127),
    F(128),F(129),F(130),F(131),F(132),F(133),F(134),F(135),
    F(136),F(137),F(138),F(139),F(140),F(141),F(142),F(143),
    F(144),F(145),F(146),F(147),F(148),F(149),F(150),F(151),
    F(152),F(153),F(154),F(155),F(156),F(157),F(158),F(159),
    F(160),F(161),F(162),F(163),F(164),F(165),F(166),F(167),
    F(168),F(169),F(170),F(171),F(172),F(173),F(174),F(175),
    F(176),F(177),F(178),F(179),F(180),F(181),F(182),F(183),
    F(184),F(185),F(186),F(187),F(188),F(189),F(190),F(191),
    F(192),F(193),F(194),F(195),F(196),F(197),F(198),F(199),
    F(200),F(201),F(202),F(203),F(204),F(205),F(206),F(207),
    F(208),F(209),F(210),F(211),F(212),F(213),F(214),F(215),
    F(216),F(217),F(218),F(219),F(220),F(221),F(222),F(223),
    F(224),F(225),F(226),F(227),F(228),F(229),F(230),F(231),
    F(232),F(233),F(234),F(235),F(236),F(237),F(238),F(239),
    F(240),F(241),F(242),F(243),F(244),F(245),F(246),F(247),
    F(248),F(249),F(250),F(251),F(252),F(253),F(254),F(255),
};
#undef F

} // anonymous namespace

// ============================================================================
// ResetLoaderState
// ============================================================================

void ResetLoaderState() noexcept {
    s_nameStorageUsed = 0;
    for (auto& workload : s_mixedWorkloads) workload = MixedLifetimeWorkload{};
    s_dynamicCount = 0;
}

// ============================================================================
// RegisterLoadedScenario
// ============================================================================

void RegisterLoadedScenario(ExperimentRegistry& registry,
                             const AllocBenchConfig& cfg,
                             const char* category) noexcept {
    if (s_dynamicCount >= kMaxDynamicFactories) {
        return; // silently ignore overflow; caller should check result.count
    }

    const u32 idx = s_dynamicCount;
    s_dynamicConfigs[idx] = cfg;
    ++s_dynamicCount;

    ExperimentDescriptor desc{};
    desc.name            = cfg.scenarioName;
    desc.category        = (category != nullptr) ? category : "experiment";
    desc.allocatorName   = AllocatorTypeName(cfg.allocatorType);
    desc.description     = "Loaded from JSON scenario matrix";
    desc.factory         = kDynamicFactories[idx];
    desc.scenarioSeed        = cfg.seed;
    desc.scenarioRepetitions = cfg.repetitions;
    desc.scenarioWarmup      = cfg.warmup;
    desc.paramsHash          = ComputeAllocBenchParamsHash(cfg);
    if (cfg.mixedLifetimes) {
        s_dynamicWorkloads[idx] = DescribeMixedLifetimeScenario(cfg).dump();
        desc.workloadJson = s_dynamicWorkloads[idx].c_str();
    }

    registry.Register(desc);
}

} // namespace core::bench


