#include "FrameTelemetryComponent.h"

#include "RenderCore.h"        // GGameThreadTime, GRenderThreadTime, GRHIThreadTime, GGPUFrameTime
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/DateTime.h"

UFrameTelemetryComponent::UFrameTelemetryComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	// Read the frame's thread/GPU timers as late as possible so the values are
	// this frame's, not a stale mix. TG_LastDemotable runs at the tail of the tick.
	PrimaryComponentTick.TickGroup = TG_LastDemotable;
}

void UFrameTelemetryComponent::BeginPlay()
{
	Super::BeginPlay();
	BeginPlaySeconds = FPlatformTime::Seconds();
	bAutoStarted = false;
	bAutoFinished = false;
	if (bAutoCapture)
	{
		UE_LOG(LogTemp, Display, TEXT("[Telemetry] Auto mode: '%s' starts in %.1fs, records %.1fs"),
			*CaptureLabel, AutoStartDelaySeconds, AutoDurationSeconds);
	}
}

void UFrameTelemetryComponent::StartCapture(const FString& Label)
{
	CaptureLabel = Label.IsEmpty() ? CaptureLabel : Label;

	// Remove the frame-rate cap so we measure real per-frame cost, not a 60fps ceiling.
	// Runs here (not BeginPlay) so it overrides any cap the app applies during its own load.
	if (bUncapFrameRate && GEngine)
	{
		UWorld* World = GetWorld();
		GEngine->Exec(World, TEXT("t.MaxFPS 0"));
		GEngine->Exec(World, TEXT("r.VSync 0"));
		// The real ceiling here is UE's default frame-rate SMOOTHING (max ~62fps), which
		// clamps DeltaTime regardless of t.MaxFPS/VSync — that is why FPS read a flat 60
		// while GPU had headroom. Disable both smoothing and any fixed-rate lock so the
		// reported frame time is the true render cost.
		GEngine->bSmoothFrameRate = false;
		GEngine->bUseFixedFrameRate = false;
		UE_LOG(LogTemp, Display, TEXT("[Telemetry] Frame-rate cap disabled (MaxFPS 0, VSync 0, smoothing off, fixed-rate off)"));
	}

	Samples.Reset();
	Samples.Reserve(FMath::Max(1024, MaxSamples)); // pre-reserve: telemetry must not itself cause alloc stutter
	CaptureStartSeconds = FPlatformTime::Seconds();
	bCapturing = true;
	UE_LOG(LogTemp, Display, TEXT("[Telemetry] StartCapture '%s'"), *CaptureLabel);
}

void UFrameTelemetryComponent::StopCapture()
{
	if (bCapturing)
	{
		bCapturing = false;
		UE_LOG(LogTemp, Display, TEXT("[Telemetry] StopCapture '%s' — %d frames"), *CaptureLabel, Samples.Num());
	}
}

void UFrameTelemetryComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	// Auto-capture state machine: start after the settle delay, stop+export after the duration.
	if (bAutoCapture && !bAutoFinished)
	{
		const double Elapsed = FPlatformTime::Seconds() - BeginPlaySeconds;
		if (!bAutoStarted && Elapsed >= AutoStartDelaySeconds)
		{
			StartCapture(CaptureLabel);
			bAutoStarted = true;
		}
		else if (bAutoStarted && bCapturing && AutoDurationSeconds > 0.f
			&& (FPlatformTime::Seconds() - CaptureStartSeconds) >= AutoDurationSeconds)
		{
			StopCapture();
			const FString Path = ExportCSV();
			UE_LOG(LogTemp, Display, TEXT("[Telemetry] Auto capture done -> %s"), *Path);
			UE_LOG(LogTemp, Display, TEXT("%s"), *GetSummary());
			bAutoFinished = true;
		}
	}

	if (!bCapturing || Samples.Num() >= MaxSamples)
	{
		return;
	}

	FFrameTelemetrySample S;
	S.TimeSeconds   = static_cast<float>(FPlatformTime::Seconds() - CaptureStartSeconds);
	S.FrameTimeMs   = DeltaTime * 1000.f;
	S.FPS           = (DeltaTime > 0.f) ? (1.f / DeltaTime) : 0.f;
	// Engine global thread/GPU timers are cycle counts; convert to ms.
	S.GameThreadMs   = FPlatformTime::ToMilliseconds(GGameThreadTime);
	S.RenderThreadMs = FPlatformTime::ToMilliseconds(GRenderThreadTime);
	S.RHIThreadMs    = FPlatformTime::ToMilliseconds(GRHIThreadTime);
	S.GPUMs          = FPlatformTime::ToMilliseconds(GGPUFrameTime); // REAL gpu time, distinct from render-thread

	Samples.Add(S);
}

FString UFrameTelemetryComponent::ExportCSV()
{
	if (Samples.Num() == 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Telemetry] ExportCSV: no samples"));
		return FString();
	}

	FString Csv = TEXT("time_s,frame_ms,fps,game_ms,render_ms,rhi_ms,gpu_ms\n");
	Csv.Reserve(Samples.Num() * 48);
	for (const FFrameTelemetrySample& S : Samples)
	{
		Csv += FString::Printf(TEXT("%.4f,%.4f,%.2f,%.4f,%.4f,%.4f,%.4f\n"),
			S.TimeSeconds, S.FrameTimeMs, S.FPS, S.GameThreadMs, S.RenderThreadMs, S.RHIThreadMs, S.GPUMs);
	}

	const FString Stamp = FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"));
	const FString Dir   = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Telemetry"));
	const FString Path  = FPaths::Combine(Dir, FString::Printf(TEXT("%s_%s.csv"), *CaptureLabel, *Stamp));

	if (FFileHelper::SaveStringToFile(Csv, *Path))
	{
		UE_LOG(LogTemp, Display, TEXT("[Telemetry] Wrote %d frames -> %s"), Samples.Num(), *Path);
		return Path;
	}
	UE_LOG(LogTemp, Error, TEXT("[Telemetry] Failed to write %s"), *Path);
	return FString();
}

static void MeanMedianP95(TArray<float> V, float& OutMean, float& OutMedian, float& OutP95, float& OutMin, float& OutMax)
{
	OutMean = OutMedian = OutP95 = OutMin = OutMax = 0.f;
	if (V.Num() == 0) return;
	double Sum = 0.0;
	for (float x : V) Sum += x;
	OutMean = static_cast<float>(Sum / V.Num());
	V.Sort();
	OutMin = V[0];
	OutMax = V.Last();
	OutMedian = V[V.Num() / 2];
	OutP95 = V[FMath::Clamp(int32(V.Num() * 0.95f), 0, V.Num() - 1)];
}

FString UFrameTelemetryComponent::GetSummary() const
{
	if (Samples.Num() == 0) return TEXT("[Telemetry] no samples");

	TArray<float> Fps, Frame, Render, Gpu;
	Fps.Reserve(Samples.Num()); Frame.Reserve(Samples.Num());
	Render.Reserve(Samples.Num()); Gpu.Reserve(Samples.Num());
	for (const FFrameTelemetrySample& S : Samples)
	{
		Fps.Add(S.FPS); Frame.Add(S.FrameTimeMs); Render.Add(S.RenderThreadMs); Gpu.Add(S.GPUMs);
	}

	float fMean, fMed, fP95, fMin, fMax;
	float rMean, rMed, rP95, rMin, rMax;
	float gMean, gMed, gP95, gMin, gMax;
	float tMean, tMed, tP95, tMin, tMax;
	MeanMedianP95(Fps,    fMean, fMed, fP95, fMin, fMax);
	MeanMedianP95(Render, rMean, rMed, rP95, rMin, rMax);
	MeanMedianP95(Gpu,    gMean, gMed, gP95, gMin, gMax);
	MeanMedianP95(Frame,  tMean, tMed, tP95, tMin, tMax);

	return FString::Printf(
		TEXT("[Telemetry] '%s'  N=%d\n")
		TEXT("  FPS       mean %.1f  median %.1f  min %.1f  max %.1f\n")
		TEXT("  frame ms  mean %.2f  median %.2f  p95 %.2f  max %.2f\n")
		TEXT("  render ms mean %.2f  median %.2f  p95 %.2f  max %.2f\n")
		TEXT("  gpu ms    mean %.2f  median %.2f  p95 %.2f  max %.2f"),
		*CaptureLabel, Samples.Num(),
		fMean, fMed, fMin, fMax,
		tMean, tMed, tP95, tMax,
		rMean, rMed, rP95, rMax,
		gMean, gMed, gP95, gMax);
}

// -------------------------------------------------------------------------------------------------
// Console access.
//
// The component was designed to be dropped into a level, which means every measurement run needed a
// binary asset edit -- and a run configured in an asset is a run nobody else can reproduce from the
// paper. These commands spawn a transient host on demand instead, so an A/B pair is two identical
// console lines over the same camera path, and the CSV is the only artefact left behind.
//
//   unrealvis.TelemetryStart <label>   begin per-frame capture (uncaps the frame rate)
//   unrealvis.TelemetryStop            stop, write the CSV, print the summary
//   unrealvis.TelemetryStatus          capturing? how many frames so far?
// -------------------------------------------------------------------------------------------------

namespace
{
	UFrameTelemetryComponent* FindTelemetry(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (UFrameTelemetryComponent* Found = It->FindComponentByClass<UFrameTelemetryComponent>())
			{
				return Found;
			}
		}

		return nullptr;
	}

	/**
	 * Reuses a component already placed in the level if there is one -- otherwise two capture
	 * paths would exist with different settings, and the CSVs would silently disagree.
	 */
	UFrameTelemetryComponent* FindOrSpawnTelemetry(UWorld* World, FOutputDevice& Ar)
	{
		if (UFrameTelemetryComponent* Existing = FindTelemetry(World))
		{
			return Existing;
		}

		if (!World)
		{
			Ar.Logf(TEXT("[Telemetry] no world."));
			return nullptr;
		}

		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		AActor* Host = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
		if (!Host)
		{
			Ar.Logf(TEXT("[Telemetry] could not spawn a host actor."));
			return nullptr;
		}

		UFrameTelemetryComponent* Component = NewObject<UFrameTelemetryComponent>(Host, TEXT("Telemetry"));
		// Auto capture is for the drop-in-a-level workflow; driven from the console the operator
		// decides when the camera is where it needs to be.
		Component->bAutoCapture = false;
		Component->RegisterComponent();

		Ar.Logf(TEXT("[Telemetry] spawned a transient capture host (no component was placed in the level)."));
		return Component;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GTelemetryStartCommand(
	TEXT("unrealvis.TelemetryStart"),
	TEXT("Begin per-frame telemetry capture. Args: <label>, e.g. lidar_street_baseline"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		UFrameTelemetryComponent* Telemetry = FindOrSpawnTelemetry(World, Ar);
		if (!Telemetry)
		{
			return;
		}

		if (Telemetry->IsCapturing())
		{
			Ar.Logf(TEXT("[Telemetry] already capturing (%d frames). Stop it first."), Telemetry->NumSamples());
			return;
		}

		const FString Label = Args.Num() > 0 ? Args[0] : FString(TEXT("run"));
		Telemetry->StartCapture(Label);
		Ar.Logf(TEXT("[Telemetry] capturing '%s' -- one sample per frame. Stop with unrealvis.TelemetryStop"), *Label);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GTelemetryStopCommand(
	TEXT("unrealvis.TelemetryStop"),
	TEXT("Stop capture, write the CSV and print mean/median/p95."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		UFrameTelemetryComponent* Telemetry = FindTelemetry(World);
		if (!Telemetry)
		{
			Ar.Logf(TEXT("[Telemetry] nothing is capturing."));
			return;
		}

		Telemetry->StopCapture();
		const FString Path = Telemetry->ExportCSV();
		Ar.Logf(TEXT("%s"), *Telemetry->GetSummary());
		Ar.Logf(TEXT("[Telemetry] CSV: %s"), Path.IsEmpty() ? TEXT("<write failed>") : *Path);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GTelemetryStatusCommand(
	TEXT("unrealvis.TelemetryStatus"),
	TEXT("Print whether a capture is running and how many frames it holds."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		UFrameTelemetryComponent* Telemetry = FindTelemetry(World);
		if (!Telemetry)
		{
			Ar.Logf(TEXT("[Telemetry] no capture component in this world."));
			return;
		}

		Ar.Logf(TEXT("[Telemetry] capturing: %s | frames held: %d"),
			Telemetry->IsCapturing() ? TEXT("yes") : TEXT("no"), Telemetry->NumSamples());

		if (Telemetry->NumSamples() > 0)
		{
			Ar.Logf(TEXT("%s"), *Telemetry->GetSummary());
		}
	}));
