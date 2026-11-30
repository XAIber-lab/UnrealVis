#include "PerformanceStatsLib.h"
#include "GenericPlatform/GenericPlatformMemory.h"
#include "Misc/App.h"
#include "RenderCore.h"   // GGPUFrameTime, GRenderThreadTime

// BLOCCO IMPORTANTE PER WINDOWS
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h" // Abilita i tipi Windows
#include <Pdh.h>
#include "Windows/HideWindowsPlatformTypes.h"  // Nasconde i tipi Windows per evitare conflitti con UE

// Non serve pi� #pragma comment(lib, "pdh.lib") perch� lo abbiamo messo nel Build.cs
#endif

// Variabili statiche
#if PLATFORM_WINDOWS
static PDH_HQUERY CpuQuery;
static PDH_HCOUNTER CpuTotal;
#endif
static bool bPdhInitialized = false;

void UPerformanceStatsLib::InitPDHQueries()
{
#if PLATFORM_WINDOWS
    if (!bPdhInitialized)
    {
        // Apre la query
        if (PdhOpenQuery(NULL, 0, &CpuQuery) == ERROR_SUCCESS)
        {
            // Aggiunge il contatore per il tempo totale del processore
            // Nota: Usiamo PdhAddEnglishCounter per evitare problemi di lingua del sistema operativo
            PdhAddEnglishCounter(CpuQuery, TEXT("\\Processor(_Total)\\% Processor Time"), 0, &CpuTotal);
            PdhCollectQueryData(CpuQuery);
            bPdhInitialized = true;
        }
    }
#endif
}

float UPerformanceStatsLib::GetGPUFrameTime()
{
    // THE GPU FRAME TIME, AS THE NAME SAYS (30 Nov 2026). Until this date the function returned
    // GRenderThreadTime, the CPU time of the render thread, and every chart and export labelled
    // "GPU Frame Time" plotted the render thread. The build used in the formative study (Oct-Nov 2026)
    // has that behaviour, and the paper says so. GGPUFrameTime is the engine's GPU timing of the last
    // frame, the value `stat unit` prints as GPU; FrameTelemetryComponent and the measurement runners
    // already read it. The render thread keeps its own accessor below.
    return FPlatformTime::ToMilliseconds(GGPUFrameTime);
}

float UPerformanceStatsLib::GetRenderThreadTime()
{
    return FPlatformTime::ToMilliseconds(GRenderThreadTime);
}

// --- Chart sampler ----------------------------------------------------------------
// One gate per channel. The state is process-wide rather than per-caller because the thing being
// divided up is the frame stream, which is process-wide too: a channel owns a frame, and whoever
// asks for that channel second in the same frame is told to wait.
struct FChartSamplerChannel
{
    uint64 LastFrame     = 0;
    double Accumulator   = 0.0;   // time owed toward the next sample
    double WindowSeconds = 0.0;   // wall time the frames in the open window cover
    int32  WindowFrames  = 0;
    double SessionSecs   = 0.0;
};
static TMap<FName, FChartSamplerChannel> GChartSamplers;

void UPerformanceStatsLib::ResetChartSampler(FName Channel)
{
    GChartSamplers.Remove(Channel);
}

bool UPerformanceStatsLib::PollChartSample(float IntervalSeconds, float& OutFPS, float& OutFrameTimeMs, float& OutSessionSeconds, FName Channel)
{
    FChartSamplerChannel& S = GChartSamplers.FindOrAdd(Channel);

    OutFPS = 0.f;
    OutFrameTimeMs = 0.f;
    OutSessionSeconds = (float)S.SessionSecs;

    // Accumulate once per frame: a second call on this channel inside the same frame would count
    // that frame's time twice and drag the average with it.
    if (GFrameCounter == S.LastFrame)
    {
        return false;
    }
    S.LastFrame = GFrameCounter;

    const double Delta = FApp::GetDeltaTime();
    S.SessionSecs   += Delta;
    S.Accumulator   += Delta;
    S.WindowSeconds += Delta;
    ++S.WindowFrames;
    OutSessionSeconds = (float)S.SessionSecs;

    const double Interval = FMath::Max(0.05, (double)IntervalSeconds);
    if (S.Accumulator < Interval)
    {
        return false;
    }

    if (S.WindowFrames > 0 && S.WindowSeconds > 0.0)
    {
        OutFPS         = (float)((double)S.WindowFrames / S.WindowSeconds);
        OutFrameTimeMs = (float)(1000.0 * S.WindowSeconds / (double)S.WindowFrames);
    }

    // Carry the remainder so the marks stay on the second. A stall longer than the interval is
    // the exception: report it as the one slow sample it was, instead of paying the debt back as
    // a burst of samples one frame apart, which would draw a recovery spike that never happened.
    S.Accumulator -= Interval;
    if (S.Accumulator > Interval)
    {
        S.Accumulator = 0.0;
    }

    S.WindowSeconds = 0.0;
    S.WindowFrames  = 0;
    return true;
}

FSystemMetrics UPerformanceStatsLib::GetPerformanceMetrics(float DeltaTime)
{
    FSystemMetrics Metrics;

    // 1. FPS
    Metrics.FPS = (DeltaTime > 0.0f) ? (1.0f / DeltaTime) : 0.0f;

    // 2. Frame Time
    Metrics.FrameTime_ms = DeltaTime * 1000.0f;

    // 3. RAM (MB)
    FPlatformMemoryStats MemStats = FPlatformMemory::GetStats();
    Metrics.RAMUsage_MB = (float)MemStats.UsedPhysical / (1024.0f * 1024.0f);

    // 4. CPU Load %
    Metrics.CPULoad_Percent = 0.0f;

#if PLATFORM_WINDOWS
    if (bPdhInitialized)
    {
        PDH_FMT_COUNTERVALUE CounterVal;
        PdhCollectQueryData(CpuQuery);
        // Legge il valore formattato come double
        PDH_STATUS Status = PdhGetFormattedCounterValue(CpuTotal, PDH_FMT_DOUBLE, NULL, &CounterVal);

        if (Status == ERROR_SUCCESS)
        {
            Metrics.CPULoad_Percent = (float)CounterVal.doubleValue;
        }
    }
#endif

    return Metrics;
}