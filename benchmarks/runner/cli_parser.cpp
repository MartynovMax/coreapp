#include "cli_parser.hpp"
#include "../common/string_utils.hpp"
#include <stdio.h>

namespace core {
namespace bench {

namespace {

// Parse OutputFormat from string
bool ParseOutputFormat(const char* str, OutputFormat& outFormat) noexcept {
    if (str == nullptr) {
        return false;
    }
    if (StringsEqual(str, "none")) {
        outFormat = OutputFormat::None;
        return true;
    }
    if (StringsEqual(str, "text")) {
        outFormat = OutputFormat::Text;
        return true;
    }
    if (StringsEqual(str, "jsonl")) {
        outFormat = OutputFormat::Jsonl;
        return true;
    }
    if (StringsEqual(str, "summary")) {
        outFormat = OutputFormat::Summary;
        return true;
    }
    if (StringsEqual(str, "all")) {
        outFormat = OutputFormat::All;
        return true;
    }
    return false;
}

void ApplyOutputFormat(RunConfig& config) noexcept {
    switch (config.format) {
        case OutputFormat::None:
            config.enableTextOutput = false;
            config.enableTimeSeriesOutput = false;
            config.enableSummaryOutput = false;
            break;
        case OutputFormat::Text:
            config.enableTextOutput = true;
            config.enableTimeSeriesOutput = false;
            config.enableSummaryOutput = false;
            break;
        case OutputFormat::Jsonl:
            config.enableTextOutput = false;
            config.enableTimeSeriesOutput = true;
            config.enableSummaryOutput = false;
            break;
        case OutputFormat::Summary:
            config.enableTextOutput = false;
            config.enableTimeSeriesOutput = false;
            config.enableSummaryOutput = true;
            break;
        case OutputFormat::All:
            config.enableTextOutput = true;
            config.enableTimeSeriesOutput = true;
            config.enableSummaryOutput = true;
            break;
    }
}

} // anonymous namespace

bool CLIParser::Parse(int argc, char** argv, RunConfig& outConfig) noexcept {
    _errorMessage = nullptr;

    outConfig = RunConfig();

    // Skip program name (argv[0])
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];

        if (arg == nullptr) {
            continue;
        }

        // --list
        if (StringsEqual(arg, "--list")) {
            outConfig.showList = true;
            continue;
        }

        // --filter=<pattern>
        const char* filterValue = ExtractValue(arg, "--filter");
        if (filterValue != nullptr) {
            if (*filterValue == '\0') {
                _errorMessage = "--filter requires a pattern value";
                return false;
            }
            outConfig.filter = filterValue;
            continue;
        }

        // --seed=<u64>
        const char* seedValue = ExtractValue(arg, "--seed");
        if (seedValue != nullptr) {
            if (*seedValue == '\0') {
                _errorMessage = "--seed requires a numeric value";
                return false;
            }
            if (!ParseU64(seedValue, outConfig.seed)) {
                _errorMessage = "--seed: invalid numeric value";
                return false;
            }
            outConfig.hasExplicitSeed = true;
            continue;
        }

        // --warmup=<n>
        const char* warmupValue = ExtractValue(arg, "--warmup");
        if (warmupValue != nullptr) {
            if (*warmupValue == '\0') {
                _errorMessage = "--warmup requires a numeric value";
                return false;
            }
            if (!ParseU32(warmupValue, outConfig.warmupIterations)) {
                _errorMessage = "--warmup: invalid numeric value";
                return false;
            }
            outConfig.hasExplicitWarmup = true;
            continue;
        }

        // --repetitions=<n>
        const char* repetitionsValue = ExtractValue(arg, "--repetitions");
        if (repetitionsValue != nullptr) {
            if (*repetitionsValue == '\0') {
                _errorMessage = "--repetitions requires a numeric value";
                return false;
            }
            if (!ParseU32(repetitionsValue, outConfig.measuredRepetitions)) {
                _errorMessage = "--repetitions: invalid numeric value";
                return false;
            }
            outConfig.hasExplicitRepetitions = true;
            continue;
        }

        // --min-repetitions=<n>
        const char* minRepsValue = ExtractValue(arg, "--min-repetitions");
        if (minRepsValue != nullptr) {
            if (*minRepsValue == '\0') {
                _errorMessage = "--min-repetitions requires a numeric value";
                return false;
            }
            if (!ParseU32(minRepsValue, outConfig.minRepetitions)) {
                _errorMessage = "--min-repetitions: invalid numeric value";
                return false;
            }
            continue;
        }

        // --format=<mode>
        const char* formatValue = ExtractValue(arg, "--format");
        if (formatValue != nullptr) {
            if (*formatValue == '\0') {
                _errorMessage = "--format requires a mode value";
                return false;
            }
            if (!ParseOutputFormat(formatValue, outConfig.format)) {
                _errorMessage = "--format: invalid mode (use: none, text, jsonl, summary, all)";
                return false;
            }
            continue;
        }

        // --out=<path>
        const char* outValue = ExtractValue(arg, "--out");
        if (outValue != nullptr) {
            if (*outValue == '\0') {
                _errorMessage = "--out requires a path value";
                return false;
            }
            outConfig.outputPath = outValue;
            continue;
        }

        // --measurements=<list>
        const char* measurementsValue = ExtractValue(arg, "--measurements");
        if (measurementsValue != nullptr) {
            if (*measurementsValue == '\0') {
                _errorMessage = "--measurements requires a comma-separated list (e.g., timer,counter,snapshot)";
                return false;
            }
            outConfig.measurements = measurementsValue;
            continue;
        }

        // --config=<path>
        const char* configValue = ExtractValue(arg, "--config");
        if (configValue != nullptr) {
            if (*configValue == '\0') {
                _errorMessage = "--config requires a file path";
                return false;
            }
            outConfig.scenarioConfigPath = configValue;
            outConfig.hasExplicitConfig  = true;
            continue;
        }

        // --help or -h
        if (StringsEqual(arg, "--help") || StringsEqual(arg, "-h")) {
            outConfig.showHelp = true;
            continue;
        }

        // --run-prefix=<name>
        const char* runPrefixValue = ExtractValue(arg, "--run-prefix");
        if (runPrefixValue != nullptr) {
            if (*runPrefixValue == '\0') {
                _errorMessage = "--run-prefix requires a name value";
                return false;
            }
            outConfig.runPrefix = runPrefixValue;
            outConfig.hasExplicitRunPrefix = true;
            continue;
        }

        // --batch
        if (StringsEqual(arg, "--batch")) {
            outConfig.batchMode = true;
            continue;
        }

        // --dry-run
        if (StringsEqual(arg, "--dry-run")) {
            outConfig.dryRun = true;
            continue;
        }

        // --verbose or -v
        if (StringsEqual(arg, "--verbose") || StringsEqual(arg, "-v")) {
            outConfig.verbose = true;
            continue;
        }

        // Unknown flag
        _errorMessage = "Unknown flag";
        return false;
    }

    // Validate configuration
    if (outConfig.measuredRepetitions == 0) {
        _errorMessage = "--repetitions must be at least 1";
        return false;
    }

    // Apply output format to independent toggles
    ApplyOutputFormat(outConfig);

    // --dry-run implies --batch
    if (outConfig.dryRun) {
        outConfig.batchMode = true;
    }

    if ((outConfig.enableTimeSeriesOutput || outConfig.enableSummaryOutput)
         && outConfig.outputPath == nullptr && !outConfig.batchMode) {
        _errorMessage = "Structured outputs (jsonl/summary) require --out=<path> or --batch";
        return false;
    }

    return true;
}

void CLIParser::PrintHelp() noexcept {
    printf("Usage: coreapp_benchmarks [options]\n");
    printf("\n");
    printf("Options:\n");
    printf("  --list                    List all available experiments\n");
    printf("  --filter=<pattern>        Run experiments matching pattern (wildcards: *, ?)\n");
    printf("  --seed=<u64>              Set deterministic seed (default: 0)\n");
    printf("  --warmup=<n>              Number of warmup iterations (default: 3)\n");
    printf("  --repetitions=<n>         Number of measured repetitions (default: 30)\n");
    printf("  --min-repetitions=<n>     Minimum repetitions for valid run (default: 5)\n");
    printf("  --format=<mode>           Output format: none, text, jsonl, summary, all (default: text)\n");
    printf("  --out=<path>              Output file path\n");
    printf("  --measurements=<list>     Measurement systems: timer,counter,snapshot (default: none)\n");
    printf("  --config=<path>           Load scenario matrix from JSON file\n");
    printf("  --batch                   Batch mode: run all scenarios, auto-generate output dirs\n");
    printf("  --run-prefix=<name>       Subdirectory name under runs/ (default: from JSON run_prefix)\n");
    printf("  --dry-run                 Show planned batch scenarios without executing them\n");
    printf("  --help, -h                Show this help message\n");
    printf("  --verbose, -v             Enable verbose output\n");
}

} // namespace bench
} // namespace core
