// UnrealVis — per-frame telemetry (R1.15 / R1.19 fix).
//
// Why this exists: the old path (UPerformanceStatsLib::GetPerformanceMetrics)
// reports SYSTEM CPU%/RAM (not process) and a single "GPU frame time" that is
// actually the render-thread time — this is exactly the "frame-accurate vs
// approximate" contradiction of an earlier version. This component records
// ONE sample PER FRAME with the honest engine split:
//   - GameThread / RenderThread / RHIThread CPU times (ms)
//   - real GPU frame time (GGPUFrameTime, ms) — separate from render-thread
//   - frame time (ms) and instantaneous FPS
// and exports the full per-frame series to CSV for ablation + microstutter plots.
//
// Draw-call / primitive counts are intentionally NOT captured here — read those
// from the `stat RHI` overlay during the A/B (see code/profiling/). This keeps
// the module dependency-light and guaranteed to compile on 5.3.
//
// USAGE (auto mode, no Blueprint wiring needed):
//   1. Drop this component on any actor in the level.
//   2. In Details, set "Capture Label" for this run (e.g. "8b0x_baseline").
//   3. Press Play, position the camera, hold still.
//   -> after "Auto Start Delay" seconds it captures for "Auto Duration" seconds,
//      then writes Saved/Telemetry/<label>_<timestamp>.csv automatically.
//
// Requires "RenderCore" in UnrealVis.Build.cs PublicDependencyModuleNames
// (already present in a rendering project; verify if the include fails to resolve).
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "FrameTelemetryComponent.generated.h"

USTRUCT(BlueprintType)
struct FFrameTelemetrySample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly) float TimeSeconds = 0.f;   // seconds since capture start
	UPROPERTY(BlueprintReadOnly) float FrameTimeMs = 0.f;   // real delta frame time
	UPROPERTY(BlueprintReadOnly) float FPS = 0.f;
	UPROPERTY(BlueprintReadOnly) float GameThreadMs = 0.f;
	UPROPERTY(BlueprintReadOnly) float RenderThreadMs = 0.f;
	UPROPERTY(BlueprintReadOnly) float RHIThreadMs = 0.f;
	UPROPERTY(BlueprintReadOnly) float GPUMs = 0.f;         // real GPU frame time (GGPUFrameTime)
};

UCLASS(ClassGroup=(UnrealVis), meta=(BlueprintSpawnableComponent))
class UNREALVIS_API UFrameTelemetryComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UFrameTelemetryComponent();

	/** Label used in the CSV filename (e.g. "8b0x_baseline", "8b0x_impostor"). Change it per run. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry")
	FString CaptureLabel = TEXT("run");

	// --- Auto capture: press Play and the CSV writes itself, no Blueprint needed. ---

	/** If true, capture starts/stops/exports automatically after BeginPlay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry|Auto")
	bool bAutoCapture = true;

	/** Seconds to wait after Play before recording (lets streaming/shaders settle). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry|Auto")
	float AutoStartDelaySeconds = 5.f;

	/**
	 * If true, disables the frame-rate cap and vsync at capture start so we measure the
	 * TRUE per-frame cost, not a 60fps cap. Essential for the A/B and ablation — a capped
	 * baseline hides the whole optimization delta. Leave true for all measurement runs.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry|Auto")
	bool bUncapFrameRate = true;

	/** Seconds to record. 0 = record until StopCapture() is called manually. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry|Auto")
	float AutoDurationSeconds = 20.f;

	/** Safety cap; array is pre-reserved to this to avoid alloc stutter mid-capture. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Telemetry")
	int32 MaxSamples = 120000;

	/** Begins per-frame recording. Clears any previous samples. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry")
	void StartCapture(const FString& Label);

	/** Stops recording (samples are kept in memory until ExportCSV). */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry")
	void StopCapture();

	UFUNCTION(BlueprintPure, Category = "UnrealVis|Telemetry")
	bool IsCapturing() const { return bCapturing; }

	UFUNCTION(BlueprintPure, Category = "UnrealVis|Telemetry")
	int32 NumSamples() const { return Samples.Num(); }

	/** Writes <ProjectSavedDir>/Telemetry/<Label>_<timestamp>.csv. Returns full path ("" on failure). */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry")
	FString ExportCSV();

	/** Human-readable mean / median / p95 / min / max block for quick paste into the diary. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Telemetry")
	FString GetSummary() const;

	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

private:
	bool bCapturing = false;
	double CaptureStartSeconds = 0.0;
	TArray<FFrameTelemetrySample> Samples;

	// Auto-capture state
	double BeginPlaySeconds = 0.0;
	bool bAutoStarted = false;
	bool bAutoFinished = false;
};
