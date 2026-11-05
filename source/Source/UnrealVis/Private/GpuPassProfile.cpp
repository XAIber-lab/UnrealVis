// UnrealVis -- per-pass GPU capture, on the scene the rest of the paper measures.
//
// WHY THIS EXISTS. The claim that the molecular regime is lighting-bound rests on one decomposition:
// of an 86.37 ms GPU frame, deferred lighting and Lumen take 71.1 ms while the base pass -- the whole
// rasterisation and shading cost of every atom -- takes 0.15 ms. It is the number that kills the
// "geometry is the bottleneck" hypothesis, and it is the only per-pass measurement in the project.
//
// It was taken on 20 Jul, in PLAY-IN-EDITOR, on a scene that rendered 55,604 atoms. Everything else
// in the evaluation is standalone on 140,046. The mechanism does not depend on that difference -- the
// ratio has since been reproduced twice at 18.6x and 19.58x on the current scene -- but the paper
// currently has to DECLARE the mismatch in a sentence, and a declared mismatch is one a reviewer gets
// to weigh. Removing it costs one capture, which is what this command is.
//
// HOW IT GETS THE NUMBERS. UE routes per-pass GPU timings into the CSV profiler when
// r.GPUCsvStatsEnabled is on -- it defaults to OFF, which is the whole reason a "just run stat GPU"
// recipe does not produce a file. Each pass becomes a GPU/<name> column in milliseconds, plus
// GPU/[TOTAL]. The parsing and the report are scripts/gpu_pass_report.py, so the statistics live with
// the project's other statistics rather than in engine code.
//
// WHAT IT REFUSES TO DO QUIETLY. Four things are checked and stated rather than assumed, because each
// of them has already cost this project a run: whether the module binary is the one that was built
// (a stale DLL is invisible from inside the editor), whether the CVar actually took, whether the world
// is PIE -- which is the defect this capture exists to remove, and reproducing it silently would be
// absurd -- and whether the file that came out has rows in it.

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UnrealClient.h"

#include "MeasurementProtocol.h"

// The window every molecular number in the paper was taken through (Data_Numbers SS A.3, A.4). A
// lighting-bound frame scales with pixels, so a capture taken through a different window decomposes a
// different frame: 2572x1488 is 3.03x the pixels and lands at ~177 ms against 90.57 ms. Stated at arm
// time, because that run cost a session and the mismatch was invisible until the log was read after.
static constexpr int32 GPaperResX = 1423;
static constexpr int32 GPaperResY = 889;

// NAMED, not anonymous. In a unity build the anonymous namespaces of every file in the bucket merge
// into one, so a helper called Median or Tick collides with the identically-named helper in another
// runner -- which is exactly the failure MeasurementProtocol.h was created to stop, one level up.
namespace UnrealVisGpuPass
{
	enum class EGpuPhase : uint8 { Idle, Settle, Capture, Draining, Finished };

	struct FGpuPassState
	{
		EGpuPhase Phase = EGpuPhase::Idle;
		TWeakObjectPtr<UWorld> World;
		FTSTicker::FDelegateHandle Ticker;

		FString Label;
		int32 CaptureFrames = 300;
		int32 FramesLeft = 0;

		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;
		bool bSettled = false;

		int32 SavedMaxFPS = -1;
		bool bSavedMaxFPSValid = false;
		int32 SavedCsvGpuStats = 0;
		bool bSavedCsvGpuStatsValid = false;

		int32 DrainFrames = 0;

		// Read while the capture is still open. GetOutputFilename() is cleared once the write finishes,
		// so asking for it afterwards returned "" on a capture that had just written 571 KB -- the command
		// reported "nothing was written" about a file that was on disk. A false negative on a successful
		// measurement costs exactly what a false positive costs: the next run redoes work already done.
		FString PendingFilename;

		bool bWasPIE = false;
	};

	FGpuPassState& State()
	{
		// Function-local: a file-scope instance is constructed at static-init, which Live Coding does
		// not re-run, so the state would survive a patch as whatever it was before it.
		static FGpuPassState S;
		return S;
	}

	float Median(TArray<float>& Values)
	{
		if (Values.Num() == 0) { return 0.f; }
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	/** Quiet CONTINUOUSLY, not on average: an average is what a slow monotonic climb can fake. */
	bool TickSettle(float DeltaSeconds)
	{
		using namespace UnrealVisMeasure;
		FGpuPassState& S = State();

		S.SettleWindow.Add(DeltaSeconds * 1000.f);
		++S.SettleFramesSpent;

		if (S.SettleFramesSpent >= SettleMaxFrames)
		{
			return true;	// gives up, and the report says it did
		}
		if (S.SettleWindow.Num() < 2 * SettleHalfWindow)
		{
			return false;
		}

		TArray<float> First(S.SettleWindow.GetData(), SettleHalfWindow);
		TArray<float> Second(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		const float A = Median(First);
		const float B = Median(Second);

		if (A > KINDA_SMALL_NUMBER && 100.f * FMath::Abs(B - A) / A < SettleTolerancePct)
		{
			if (++S.SettleAgreements >= SettleConsecutiveAgreements)
			{
				S.bSettled = true;
				return true;
			}
		}
		else
		{
			S.SettleAgreements = 0;
		}

		TArray<float> Recent(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		S.SettleWindow = MoveTemp(Recent);
		return false;
	}

	void RestoreEnvironment()
	{
		FGpuPassState& S = State();

		if (S.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(S.SavedMaxFPS, ECVF_SetByConsole);
			}
			S.bSavedMaxFPSValid = false;
		}
		if (S.bSavedCsvGpuStatsValid)
		{
			if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GPUCsvStatsEnabled")))
			{
				Var->Set(S.SavedCsvGpuStats, ECVF_SetByConsole);
			}
			S.bSavedCsvGpuStatsValid = false;
		}
	}

	void Finish(const TCHAR* Why)
	{
		FGpuPassState& S = State();

		if (S.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(S.Ticker);
			S.Ticker.Reset();
		}
		RestoreEnvironment();
		S.Phase = EGpuPhase::Finished;

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: %s"), Why);
	}

	bool Tick(float DeltaSeconds)
	{
		FGpuPassState& S = State();

		if (!S.World.IsValid())
		{
			Finish(TEXT("world went away -- aborted"));
			return false;
		}

		switch (S.Phase)
		{
		case EGpuPhase::Settle:
		{
			if (!TickSettle(DeltaSeconds))
			{
				return true;
			}

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: %s after %d frames, capturing %d"),
				S.bSettled ? TEXT("settled") : TEXT("**GAVE UP settling**"),
				S.SettleFramesSpent, S.CaptureFrames);

#if CSV_PROFILER
			// -1 frames: we end the capture ourselves so the future carries the filename back. Letting
			// BeginCapture auto-end after N would leave us guessing which file on disk was ours.
			FCsvProfiler::Get()->BeginCapture(-1,
				FPaths::ProjectSavedDir() / TEXT("Profiling") / TEXT("UnrealVis"),
				FString::Printf(TEXT("gpupasses_%s_%s"), *S.Label,
					*FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));
#endif
			S.FramesLeft = S.CaptureFrames;
			S.Phase = EGpuPhase::Capture;
			return true;
		}

		case EGpuPhase::Capture:
		{
			if (--S.FramesLeft > 0)
			{
				// A progress line every 60 frames: at 5 FPS the capture is a silent minute, and a silent
				// minute is what the operator reads as "it hung" right before closing the window.
				if (S.FramesLeft % 60 == 0)
				{
					UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: %d frames left (~%.0f s)"),
						S.FramesLeft, S.FramesLeft * DeltaSeconds);
				}
				return true;
			}

#if CSV_PROFILER
			S.PendingFilename = FCsvProfiler::Get()->GetOutputFilename();
			FCsvProfiler::Get()->EndCapture();
#endif
			S.DrainFrames = 0;
			S.Phase = EGpuPhase::Draining;
			return true;
		}

		case EGpuPhase::Draining:
		{
			// The CSV is written asynchronously. Ticking until the profiler reports it is done means the
			// path we print is a file that exists, rather than one that is about to.
#if CSV_PROFILER
			const bool bDone = !FCsvProfiler::Get()->IsCapturing() && !FCsvProfiler::Get()->IsEndCapturePending();
#else
			const bool bDone = true;
#endif
			if (!bDone && ++S.DrainFrames < 600)
			{
				return true;
			}

			FString Filename = S.PendingFilename;
#if CSV_PROFILER
			if (Filename.IsEmpty())
			{
				Filename = FCsvProfiler::Get()->GetOutputFilename();
			}
#endif
			if (Filename.IsEmpty())
			{
				Finish(TEXT("the profiler returned no filename -- nothing was written"));
				return false;
			}

			// A path is not a measurement. Two runs have already been lost in this project to an
			// instrument that reported success and produced nothing, so the size is checked here and the
			// verdict is part of the same line as the path.
			const int64 Size = FPlatformFileManager::Get().GetPlatformFile().FileSize(*Filename);
			if (Size <= 0)
			{
				UE_LOG(LogTemp, Error, TEXT("[UnrealVis] GpuPasses: '%s' is empty or missing. The most "
					"likely cause is that r.GPUCsvStatsEnabled did not take -- check the arming line above."),
					*Filename);
				Finish(TEXT("capture produced no data"));
				return false;
			}

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: wrote %.1f KB -> %s"),
				Size / 1024.f, *Filename);
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: parse it with "
				"python scripts/gpu_pass_report.py \"%s\""), *Filename);

			if (S.bWasPIE)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] GpuPasses: this capture is PLAY-IN-EDITOR. "
					"It reproduces the configuration mismatch the capture exists to remove -- rerun it "
					"standalone before quoting the numbers."));
			}
			if (!S.bSettled)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] GpuPasses: the frame never settled, so the "
					"window contains a scene that was still changing."));
			}

			Finish(TEXT("done"));
			return false;
		}

		default:
			Finish(TEXT("unexpected phase -- aborted"));
			return false;
		}
	}

	void StartGpuPasses(const TArray<FString>& Args, UWorld* World)
	{
		FGpuPassState& S = State();

		if (S.Phase == EGpuPhase::Settle || S.Phase == EGpuPhase::Capture || S.Phase == EGpuPhase::Draining)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] GpuPasses: already running."));
			return;
		}
		if (!World)
		{
			UE_LOG(LogTemp, Error, TEXT("[UnrealVis] GpuPasses: no world."));
			return;
		}

#if !CSV_PROFILER
		UE_LOG(LogTemp, Error, TEXT("[UnrealVis] GpuPasses: this build has CSV_PROFILER off, so there is "
			"nothing to capture into. Nothing was run."));
		return;
#else
		S = FGpuPassState();
		S.World = World;
		S.CaptureFrames = (Args.Num() > 0) ? FMath::Max(30, FCString::Atoi(*Args[0])) : 300;
		S.Label = (Args.Num() > 1) ? Args[1] : TEXT("run");
		S.bWasPIE = (World->WorldType == EWorldType::PIE);

		// THE STALENESS LINE. Inside the editor there is no way to see which build of the module is
		// executing, and this project has already spent a full session diagnosing a symptom that only
		// existed in a binary compiled before the fix. Printed first, every time.
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses [module built %hs %hs] label='%s' frames=%d world=%s"),
			__DATE__, __TIME__, *S.Label, S.CaptureFrames,
			S.bWasPIE ? TEXT("PIE (NOT the measurement configuration)") : TEXT("standalone/other"));

		// THE RESOLUTION LINE, and the one that would have saved the first run. Reported next to the
		// window the paper used, so a mismatch is a sentence in the log rather than a discovery made
		// afterwards from a frame time that looked merely disappointing.
		FIntPoint ViewportSize(0, 0);
		if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
		{
			ViewportSize = GEngine->GameViewport->Viewport->GetSizeXY();
		}
		if (ViewportSize.X > 0)
		{
			const double PixelRatio = double(ViewportSize.X) * ViewportSize.Y / (double(GPaperResX) * GPaperResY);
			if (ViewportSize.X == GPaperResX && ViewportSize.Y == GPaperResY)
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: viewport %dx%d -- the window every "
					"molecular number was taken through."), ViewportSize.X, ViewportSize.Y);
			}
			else
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] GpuPasses: viewport %dx%d is %.2fx the pixels of "
					"the %dx%d the paper measures through. A lighting-bound frame scales with pixels, so "
					"these passes will not be comparable. Set it with: r.SetRes %dx%dw"),
					ViewportSize.X, ViewportSize.Y, PixelRatio, GPaperResX, GPaperResY, GPaperResX, GPaperResY);
			}
		}

		// THE DURATION LINE. The first attempt was closed 15 s in, while the command was still settling,
		// because nothing on screen said the capture needed a minute. An estimate is not a promise, but a
		// wrong estimate is still better than no idea at all.
		const float NowMs = FApp::GetDeltaTime() * 1000.f;
		if (NowMs > KINDA_SMALL_NUMBER)
		{
			const float SettleSec = 2.f * UnrealVisMeasure::SettleHalfWindow * NowMs / 1000.f;
			const float CaptureSec = S.CaptureFrames * NowMs / 1000.f;
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: at %.1f ms/frame this needs about %.0f s "
				"(>= %.0f s settling, then %.0f s capturing). LEAVE THE WINDOW OPEN until the 'wrote ... KB' "
				"line appears, or nothing is written."), NowMs, SettleSec + CaptureSec, SettleSec, CaptureSec);
		}

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}

		// r.GPUCsvStatsEnabled defaults to 0. Set it, then READ IT BACK: a CVar refused by a higher
		// priority setter fails silently, and the failure looks exactly like a scene with no GPU cost.
		int32 ArmedCsv = -1;
		if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GPUCsvStatsEnabled")))
		{
			S.SavedCsvGpuStats = Var->GetInt();
			S.bSavedCsvGpuStatsValid = true;
			Var->Set(1, ECVF_SetByConsole);
			ArmedCsv = Var->GetInt();
		}
		int32 GpuStats = -1;
		if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GPUStatsEnabled")))
		{
			GpuStats = Var->GetInt();
		}

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] GpuPasses: armed r.GPUCsvStatsEnabled=%d (was %d), "
			"r.GPUStatsEnabled=%d, frame cap removed"), ArmedCsv, S.SavedCsvGpuStats, GpuStats);

		if (ArmedCsv != 1)
		{
			UE_LOG(LogTemp, Error, TEXT("[UnrealVis] GpuPasses: r.GPUCsvStatsEnabled would not take. "
				"The capture would contain frame times and no GPU columns. Aborted."));
			RestoreEnvironment();
			return;
		}

		S.Phase = EGpuPhase::Settle;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&Tick), 0.f);
#endif
	}
}

static FAutoConsoleCommandWithWorldAndArgs GGpuPassesCommand(
	TEXT("unrealvis.GpuPasses"),
	TEXT("Capture per-pass GPU timings on the current scene: unrealvis.GpuPasses [frames=300] [label]. "
		 "Settles first, removes the frame cap, writes a CSV under Saved/Profiling/UnrealVis, and warns "
		 "if the world is PIE. Parse with scripts/gpu_pass_report.py."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&UnrealVisGpuPass::StartGpuPasses));

static FAutoConsoleCommandWithWorld GGpuPassesStopCommand(
	TEXT("unrealvis.GpuPassesStop"),
	TEXT("Abort a running GPU pass capture and restore the frame cap and CVars."),
	FConsoleCommandWithWorldDelegate::CreateStatic([](UWorld*)
	{
#if CSV_PROFILER
		if (FCsvProfiler::Get()->IsCapturing())
		{
			FCsvProfiler::Get()->EndCapture();
		}
#endif
		UnrealVisGpuPass::Finish(TEXT("aborted by unrealvis.GpuPassesStop"));
	}));
