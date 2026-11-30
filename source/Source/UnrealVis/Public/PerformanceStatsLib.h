#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "PerformanceStatsLib.generated.h"

// Struct per passare tutti i dati in un colpo solo al Blueprint
USTRUCT(BlueprintType)
struct FSystemMetrics
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly)
    float FPS;

    UPROPERTY(BlueprintReadOnly)
    float FrameTime_ms;

    UPROPERTY(BlueprintReadOnly)
    float CPULoad_Percent;

    UPROPERTY(BlueprintReadOnly)
    float RAMUsage_MB;
};

UCLASS()
class UNREALVIS_API UPerformanceStatsLib : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    // Funzione da chiamare all'avvio del gioco
    UFUNCTION(BlueprintCallable, Category = "Performance")
    static void InitPDHQueries();

    // Funzione principale per CPU, RAM, FPS
    UFUNCTION(BlueprintCallable, Category = "Performance")
    static FSystemMetrics GetPerformanceMetrics(float DeltaTime);

    /** GPU time of the last frame, in ms (GGPUFrameTime). Before 30 Nov 2026 this returned the render thread. */
    UFUNCTION(BlueprintPure, Category = "Performance")
    static float GetGPUFrameTime();

    /** CPU time of the render thread in the last frame, in ms (GRenderThreadTime). */
    UFUNCTION(BlueprintPure, Category = "Performance")
    static float GetRenderThreadTime();

    /**
     * Cadence gate for the HUD chart: call every Tick, it answers true only once a full
     * IntervalSeconds of wall time has passed, and hands back the AVERAGE over that window.
     *
     * Two things it settles that a Blueprint gate does not. The cadence is wall time, not frames:
     * a gate that fires every N frames samples densely while the frame rate is high and sparsely
     * once it drops, thinning out precisely the stalls the chart exists to show. And the leftover
     * is carried (Acc -= Interval, never Acc = 0), so the marks stay on the second instead of
     * drifting by a fraction of a frame at every step.
     *
     * OutFPS is frames/elapsed across the window rather than the 1/DeltaTime of whichever frame
     * happened to cross the boundary: a single frame is a sample of size one, and its spread is
     * frame-to-frame jitter, not performance.
     *
     * Channel keeps independent callers independent. Accumulation happens once per frame per
     * channel, so two callers sharing one channel would see the second starve: the first consumes
     * the frame and the second is told "same frame" forever. Leave it at None while a single
     * sampler runs; give the second one a name the day it exists.
     */
    UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry", meta = (AdvancedDisplay = "Channel"))
    static bool PollChartSample(float IntervalSeconds, float& OutFPS, float& OutFrameTimeMs, float& OutSessionSeconds, FName Channel = NAME_None);

    /** Zero a channel's clock and window, so a new run starts its X axis at 0. */
    UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry", meta = (AdvancedDisplay = "Channel"))
    static void ResetChartSampler(FName Channel = NAME_None);

}; // <--- La classe finisce QUI. Niente UFUNCTION dopo questa riga!