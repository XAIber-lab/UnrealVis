// UnrealVis -- the CT surface's shading: why a Default Lit material renders like an unlit one, and
// which parameter value gives the specimen back its volume.
//
// THE QUESTION IT ANSWERS. Measured 3 Aug: with ZERO lights in the world the specimen sits at 224.82
// of 255, brighter than under the full four-lamp rig (220.86), and scaling the rig 4x moves it by 0.02
// of a luma level. The reading recorded at the time was "M_XCT_Lit is not lit". The asset says
// otherwise: its shading model field is MSM_DefaultLit and BOTH BaseColor and EmissiveColor are
// connected. So the surface is lit and also emits, and the emissive term -- viridis multiplied by the
// ScalarParameter EmissiveStrength -- is large enough to swamp 16 lux of directional light. The
// symptom is identical to unlit; the cause is a parameter, and a parameter is reachable from a dynamic
// material instance at runtime.
//
// That distinction is the whole point, because the two causes have opposite consequences:
//
//   UNLIT MATERIAL      the shading family is empty for this regime by construction, the figure can
//                       never have relief, and the only fix is to rebuild the material graph in the
//                       editor (a binary asset).
//   EMISSIVE DOMINANCE  the lit path is live and merely outvoted. Lowering EmissiveStrength hands the
//                       surface back to the lamps, and the taxonomy cell is not empty -- it is empty
//                       AT THE AUTHORED PARAMETER VALUE, which is a different claim and a measurable one.
//
// WHAT THE SWEEP DOES. EmissiveStrength x studio rig scale at one fixed pose, one image and one frame
// time per cell, plus the thing the 3 Aug session had to leave the engine to obtain: the luma of the
// specimen, read back from the viewport in-engine, under a mask taken from the reference cell so the
// same pixels are compared in every cell -- including the cells that come out black.
//
// THE PREDICTION, REGISTERED BEFORE THE RUN. If the lit path is live, then at EmissiveStrength 0 with
// the rig on the specimen renders SHADED: mean luma well below the emissive cells, spatial standard
// deviation ABOVE them (relief is variance -- a flat emissive surface only varies where the colormap
// does), and a visible response to the 1x -> 4x rig column. If instead every cell at EmissiveStrength 0
// renders black and the rig column changes nothing, the lit path is dead for a reason the parameter
// cannot reach (vertex normals, or BaseColor feeding something that is not the colormap), and the
// editor work stands.
//
// WHY LUMA IS READ IN-ENGINE. The 3 Aug numbers were produced by capturing PNGs and measuring them
// outside the engine, which is a second tool, a second file format and a step that has to be repeated
// by hand for every cell. Here the number rides with the cell that produced it, in the same table as
// its frame time and its image filename, so a cell can never be described by a measurement taken from
// a different configuration.

// -------------------------------------------------------------------------------------------------
// WHAT THE FIRST RUN TAUGHT (4 Aug, ctshade_hero_20260804_102802.md). Two corrections live below.
//
// 1. THE INSTRUMENT LIED, and it lied in the most dangerous direction: it printed a clean, consistent
//    null result. Every cell reported subject luma 0.00 over 0 masked pixels -- backdrop included --
//    while the PNGs written in those same frames weigh 5 MB each. A black frame does not compress to
//    5 MB. FViewport::ReadPixels called from a ticker does not see what the screenshot path sees, so
//    the luma column was measuring a buffer nobody rendered into, and the verdict it computed from it
//    ("the lit path is dead") was false. The fix is to take the pixels from the screenshot itself, via
//    UGameViewportClient::OnScreenshotCaptured -- the same bytes that land in the file, so the number
//    and the image can no longer describe different frames.
//
// 2. THE MATRIX WAS SWEEPING THE WRONG FACTOR. Measured from the images offline
//    (scripts/ct_shade_audit.py): EmissiveStrength does arrive and does move the picture (222.43 at
//    0.50 -> 213.05 at 0.00 on the specimen), but at emissive ZERO the specimen still reads 213/255,
//    and scaling the rig x1 -> x4 moves it by 0.00. So the emissive was never what was lighting it,
//    and 64 lux of directional light is inaudible against whatever is. The hero pose runs with
//    'unrealvis.Studio off', i.e. the SKY RESTORED: a sky dome is uniform ambient light, which is
//    exactly the illumination that produces no modelling. A surface lit from every direction at once
//    has no dark side, and no pose or exposure can give it one.
//    So the factors that can produce relief are: whether the sky is suppressed, and whether the key
//    light is loud enough to be the dominant source. Those are what this sweep now varies.
// -------------------------------------------------------------------------------------------------

#include "MeasurementProtocol.h"

#include "Camera/PlayerCameraManager.h"
#include "Containers/Ticker.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/LightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Light.h"
#include "Engine/SkyLight.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "StaticMeshResources.h"
#include "Materials/MaterialInterface.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "DatasetLoader.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ImageUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/Paths.h"
#include "RenderCore.h"
#include "UnrealClient.h"

namespace
{
	// Every name in this file is prefixed Ct*. Not style: UBT buckets .cpp files into unity translation
	// units, so two anonymous namespaces that both declare `Median` or `NoiseThresholdPct` become a
	// redefinition the moment the bucketing changes. That is exactly what adding SplatSweep.cpp did on
	// 3 Aug, and the compile error was the lucky half of that outcome.

	/** Ceiling on the wait between requesting a capture and touching the configuration again. A
	 *  screenshot is serviced at the end of a frame, so changing a parameter before it has been
	 *  captured AND scored would put the next cell's configuration inside this cell's image. */
	constexpr int32 CtFramesAfterCapture = 30;

	/**
	 * A pixel this bright in the REFERENCE cell is specimen; everything else is backdrop.
	 *
	 * 150, and the first value was measured wrong. At 32 the mask took 100.0 % of the frame: the studio
	 * backdrop is a lavender gradient sitting at luma 73, not the black the threshold assumed. A mask
	 * that swallows the backdrop reports the average of the whole picture and calls it the specimen,
	 * which is how a 9.4-level change in the subject hides inside a 2.9-level change in the frame. The
	 * specimen sits above 210, so 150 separates the two with margin on both sides.
	 */
	constexpr float CtSubjectLumaThreshold = 150.f;

	/** Byte level at or above which a pixel has no headroom left. */
	constexpr uint8 CtSaturatedLevel = 250;

	// -----------------------------------------------------------------------------------------------
	// Finding the surface, and its parameters
	// -----------------------------------------------------------------------------------------------

	/**
	 * Every Nanite static mesh component in the world, which on this regime is the CT isosurface.
	 *
	 * Same predicate as BandDispatch's collector, deliberately: the band, the clip plane and the
	 * shading have to act on the SAME set of components, or a figure can be shaded through one path
	 * and banded through another and nothing in either report would say so.
	 */
	void CtCollectSurfaceComponents(UWorld* World, TArray<UStaticMeshComponent*>& Out)
	{
		if (!World)
		{
			return;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<UStaticMeshComponent*> Components;
			It->GetComponents<UStaticMeshComponent>(Components);
			for (UStaticMeshComponent* Component : Components)
			{
				// See BandDispatch.cpp: IsNaniteEnabled is editor-only and reports configuration,
				// HasValidNaniteData is runtime-safe and reports built resources.
				const UStaticMesh* Mesh = Component ? Component->GetStaticMesh() : nullptr;
				if (Mesh && Mesh->HasValidNaniteData())
				{
					Out.Add(Component);
				}
			}
		}
	}

	/** The dynamic instances that own the live parameter values, one per material slot. */
	void CtCollectSurfaceMIDs(UWorld* World, TArray<UMaterialInstanceDynamic*>& Out)
	{
		TArray<UStaticMeshComponent*> Components;
		CtCollectSurfaceComponents(World, Components);

		for (UStaticMeshComponent* Component : Components)
		{
			const int32 Slots = Component->GetNumMaterials();
			for (int32 Slot = 0; Slot < Slots; ++Slot)
			{
				// Returns the existing MID when the slot already holds one, so calling this repeatedly
				// does not stack a new instance per call.
				if (UMaterialInstanceDynamic* MID = Component->CreateAndSetMaterialInstanceDynamic(Slot))
				{
					Out.Add(MID);
				}
			}
		}
	}

	/**
	 * EmissiveStrength as the material shipped it, captured before the first change so `reset` is exact.
	 *
	 * Function-local static rather than file-scope: a non-trivial file-scope value is built at
	 * static-init, which a Live Coding patch does not re-run.
	 */
	struct FCtShadeBaseline
	{
		bool  bValid = false;
		float Emissive = 1.f;
	};

	FCtShadeBaseline& CtBaseline()
	{
		static FCtShadeBaseline B;
		return B;
	}

	bool CtReadScalar(UMaterialInstanceDynamic* MID, const TCHAR* Name, float& OutValue)
	{
		if (!MID)
		{
			return false;
		}
		return MID->GetScalarParameterValue(FMaterialParameterInfo(FName(Name)), OutValue);
	}

	bool CtReadVector(UMaterialInstanceDynamic* MID, const TCHAR* Name, FLinearColor& OutValue)
	{
		if (!MID)
		{
			return false;
		}
		return MID->GetVectorParameterValue(FMaterialParameterInfo(FName(Name)), OutValue);
	}

	/** The X range the isosurface actually occupies, which is what a plane position means anything against. */
	bool CtSurfaceBounds(UWorld* World, FBox& Out)
	{
		TArray<UStaticMeshComponent*> Components;
		CtCollectSurfaceComponents(World, Components);
		if (Components.Num() == 0)
		{
			return false;
		}

		Out = FBox(ForceInit);
		for (const UStaticMeshComponent* Component : Components)
		{
			Out += Component->Bounds.GetBox();
		}
		return Out.IsValid != 0;
	}

	/** Beyond this the plane is parked (BandDispatch sets -1e7) and discards nothing. */
	constexpr float CtPlaneParkedBelow = -1.0e6f;

	/**
	 * WHERE THE CLIP PLANE STANDS, IN THE REPORT.
	 *
	 * Twelve reports were written on 4 Aug without this line and none of them can be read back: this file
	 * never calls `unrealvis.CtPlane`, so every one of those sweeps ran with the plane wherever the
	 * session had left it, and the report records the lighting, the exposure and the pose but not whether
	 * the specimen was sectioned. A figure of a cut surface and a figure of an intact one are different
	 * pictures of different claims, and the file could not tell them apart.
	 *
	 * The same defect was found and fixed one command over on 31 Jul (BandDispatch: "a measurement of a
	 * section has to carry the section") and was not propagated here.
	 */
	FString CtDescribePlane(UWorld* World)
	{
		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			return TEXT("  clip plane: no surface material -- unknown\n");
		}

		FLinearColor Centre = FLinearColor::Black;
		if (!CtReadVector(MIDs[0], TEXT("PlaneCenter"), Centre))
		{
			return TEXT("  clip plane: the material does not declare 'PlaneCenter' -- nothing is being clipped\n");
		}

		if (Centre.R <= CtPlaneParkedBelow)
		{
			return FString::Printf(TEXT("  clip plane: **PARKED** at x %.0f -- nothing discarded, the specimen ")
				TEXT("is intact and the frame shows only its outer wall\n"), Centre.R);
		}

		FBox Bounds(ForceInit);
		if (!CtSurfaceBounds(World, Bounds))
		{
			return FString::Printf(TEXT("  clip plane: **CUTTING** at x %.1f (specimen bounds unavailable)\n"), Centre.R);
		}

		// The kept side is x > PlaneCenter.x: the parked value is a large NEGATIVE x precisely so that
		// s = WP.x - PlaneCenter.x stays positive everywhere. So the fraction below is what the plane REMOVES.
		const float MinX = (float)Bounds.Min.X, MaxX = (float)Bounds.Max.X;
		const float Fraction = (MaxX > MinX) ? FMath::Clamp((Centre.R - MinX) / (MaxX - MinX), 0.f, 1.f) : 0.f;

		return FString::Printf(TEXT("  clip plane: **CUTTING** at x %.1f -- removes the %.0f %% of the specimen ")
			TEXT("below it (x range %.0f .. %.0f)\n"), Centre.R, Fraction * 100.f, MinX, MaxX);
	}

	/**
	 * WHAT THE COLOURS MEAN, IN THE REPORT.
	 *
	 * The same defect as the clip plane, one parameter over, and it surfaced writing the caption of the
	 * hero figure on 5 Aug: the frame is a viridis colormap over a scalar, and NO report in
	 * data/numbers records WHICH scalar. `.R` is |I - iso| and `.G` is |grad I| -- uncertainty and
	 * salience, two different claims -- and a caption that names the wrong one is an error a reviewer
	 * finds. CtDescribeSurface already reads these values; it printed them to a console nobody archives.
	 *
	 * The isovalue is also what B2 has to show ("isovalore leggibile"), so it has to be recorded at the
	 * moment the picture is taken and not reconstructed afterwards.
	 */
	FString CtDescribeBand(UWorld* World)
	{
		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			return TEXT("  band: no surface material -- unknown\n");
		}

		float Iso = 0.f, Width = 0.f, Channel = 0.f, Highlight = 0.f, Isolate = 0.f, Invert = 0.f;
		const bool bIso = CtReadScalar(MIDs[0], TEXT("IsoValue"), Iso);
		const bool bWidth = CtReadScalar(MIDs[0], TEXT("BandWidth"), Width);
		const bool bChannel = CtReadScalar(MIDs[0], TEXT("ScalarChannel"), Channel);
		CtReadScalar(MIDs[0], TEXT("HighlightStrength"), Highlight);
		CtReadScalar(MIDs[0], TEXT("IsolateOutside"), Isolate);
		CtReadScalar(MIDs[0], TEXT("InvertBand"), Invert);

		if (!bIso || !bWidth)
		{
			return TEXT("  band: the material declares no IsoValue/BandWidth -- no band is being applied\n");
		}

		// Reported as the INTERVAL, not as centre and half-width: the console command takes <min> <max>,
		// the findings are written in those terms (0.00-0.30 is the low band of §P), and a reader should
		// not have to do the arithmetic to check that a caption matches the run.
		const FString Scalar = !bChannel
			? FString(TEXT("<channel not declared>"))
			: (Channel > 0.5f
				? FString(TEXT("**.G = |grad I|** (salience)"))
				: FString(TEXT("**.R = |I - iso|** (uncertainty -- degenerate on this mesh, see §A13)")));

		return FString::Printf(TEXT("  band: %.4f .. %.4f on %s | highlight %.2f | isolate %s | invert %s\n"),
			Iso - Width, Iso + Width, *Scalar, Highlight,
			Isolate > 0.5f ? TEXT("ON (masked: discards outside)") : TEXT("off"),
			Invert > 0.5f ? TEXT("ON") : TEXT("off"));
	}

	/**
	 * Aim at a point given as a FRACTION of the specimen's bounding box, and frame a region around it.
	 *
	 * WHY FRACTIONS. scripts/ct_pore_targets.py knows where the pores are, in voxels. The mesh was
	 * centred on its vertex mean and scaled to a 300 uu longest axis (ct_export_mesh), and the actor
	 * carries a level scale on top of that -- the specimen measures 30,000 uu across in this level. A
	 * bounding-box fraction is the one description that survives all three transforms, so neither side
	 * has to know what the other did.
	 *
	 * WHY THE FLIP ARGUMENT. glTF is right-handed, UE is left-handed, and the import may mirror an
	 * axis; nothing in the repo records which. Guessing would put the camera in the wrong place and
	 * produce a picture of ordinary material that looks exactly like a picture of a missed target. The
	 * flip is a parameter so the four candidates can be shot once and the convention settled by an
	 * image -- then written down and never asked again.
	 */
	bool CtAimAtFraction(UWorld* World, const FBox& Bounds, FVector Fraction, int32 Flip,
		float RegionFraction, float Pitch, float Yaw, FVector& OutTarget)
	{
		if (!Bounds.IsValid)
		{
			return false;
		}

		// Flip is a 3-bit mask: 1 = mirror x, 2 = mirror y, 4 = mirror z.
		if (Flip & 1) { Fraction.X = 1.f - Fraction.X; }
		if (Flip & 2) { Fraction.Y = 1.f - Fraction.Y; }
		if (Flip & 4) { Fraction.Z = 1.f - Fraction.Z; }

		const FVector Size = Bounds.GetSize();
		OutTarget = Bounds.Min + FVector(Fraction.X * Size.X, Fraction.Y * Size.Y, Fraction.Z * Size.Z);

		// The region is a CUBE of the longest axis, not a scaled copy of the bounds: a box shaped like
		// the specimen would frame a tall thin sliver when the specimen is tall and thin, which is not
		// what "show me a 5 % neighbourhood of this point" means to anybody asking for it.
		const float Half = FMath::Max(RegionFraction * (float)Size.GetMax() * 0.5f, 1.f);
		return UDatasetLoaderLib::FrameBounds(World, OutTarget, FVector(Half), /*Fill=*/1.f, Pitch, Yaw);
	}

	/**
	 * Where the dataset lands on screen, PROJECTED rather than thresholded.
	 *
	 * The pose sweep of 5 Aug measured composition from the luma-150 mask, and the repeat cell caught
	 * what that costs: identical framing, fill 1.0 % -> 3.8 %, because a dark frame drops below the
	 * threshold and takes the mask with it (§Q.4). Fill and centre are GEOMETRY, so they have to come
	 * from geometry -- the eight corners of the dataset bounds through the same projection the renderer
	 * used. Brightness cannot move these numbers, which is the whole point.
	 *
	 * It is a BOUNDING BOX, so it over-states a round or elongated subject; the value is that it
	 * over-states it by the same factor in every cell.
	 */
	struct FCtProjected
	{
		bool  bValid = false;
		float CentreX = 0.5f, CentreY = 0.5f;
		float WidthFrac = 0.f, HeightFrac = 0.f;
		int32 CornersOnScreen = 0;
	};

	FCtProjected CtProjectedFraming(UWorld* World, const FBox& Bounds)
	{
		FCtProjected Out;
		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		if (!Controller || !Bounds.IsValid)
		{
			return Out;
		}

		FVector2D ViewportSize(0.f, 0.f);
		if (GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->GetViewportSize(ViewportSize);
		}
		if (ViewportSize.X < 1.f || ViewportSize.Y < 1.f)
		{
			return Out;
		}

		FVector2D Min(TNumericLimits<float>::Max(), TNumericLimits<float>::Max());
		FVector2D Max(-TNumericLimits<float>::Max(), -TNumericLimits<float>::Max());
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector World3D(
				(Corner & 1) ? Bounds.Max.X : Bounds.Min.X,
				(Corner & 2) ? Bounds.Max.Y : Bounds.Min.Y,
				(Corner & 4) ? Bounds.Max.Z : Bounds.Min.Z);

			FVector2D Screen;
			if (Controller->ProjectWorldLocationToScreen(World3D, Screen, /*bPlayerViewportRelative=*/false))
			{
				Min.X = FMath::Min(Min.X, Screen.X); Max.X = FMath::Max(Max.X, Screen.X);
				Min.Y = FMath::Min(Min.Y, Screen.Y); Max.Y = FMath::Max(Max.Y, Screen.Y);
				++Out.CornersOnScreen;
			}
		}

		if (Out.CornersOnScreen == 0)
		{
			return Out;
		}

		Out.CentreX = (float)((Min.X + Max.X) * 0.5 / ViewportSize.X);
		Out.CentreY = (float)((Min.Y + Max.Y) * 0.5 / ViewportSize.Y);
		Out.WidthFrac = (float)((Max.X - Min.X) / ViewportSize.X);
		Out.HeightFrac = (float)((Max.Y - Min.Y) / ViewportSize.Y);
		Out.bValid = true;
		return Out;
	}

	/** Applies EmissiveStrength to every slot and returns how many took it. */
	int32 CtApplyEmissive(UWorld* World, float Value)
	{
		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);

		if (MIDs.Num() > 0 && !CtBaseline().bValid)
		{
			float Shipped = 1.f;
			if (CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), Shipped))
			{
				CtBaseline().Emissive = Shipped;
				CtBaseline().bValid = true;
			}
		}

		for (UMaterialInstanceDynamic* MID : MIDs)
		{
			// A parameter the material does not declare is a silent no-op in UE. The report below is what
			// tells the operator whether the name landed, because this call cannot.
			MID->SetScalarParameterValue(TEXT("EmissiveStrength"), Value);
		}
		return MIDs.Num();
	}

	/**
	 * Scales the studio rig through the command that owns it, so one lever keeps one owner.
	 *
	 * The captured output is RETURNED AND LOGGED, not swallowed. Discarding it is how the run of 11:03
	 * missed that every call was refusing to touch a single lamp: the command said so, into an output
	 * device nobody read, and the sweep went on to attribute the resulting non-effect to the surface.
	 */
	FString CtSetLightScale(UWorld* World, float Scale)
	{
		if (!GEngine || !World)
		{
			return TEXT("no world");
		}
		FStringOutputDevice Captured;
		GEngine->Exec(World, *FString::Printf(TEXT("unrealvis.Lights %.3f"), Scale), Captured);

		const FString Trimmed = Captured.TrimStartAndEnd();
		if (Trimmed.Contains(TEXT("left alone")) || Trimmed.Contains(TEXT("no studio rig")))
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ctshade]   the rig REFUSED the scale: %s"), *Trimmed);
		}
		return Trimmed;
	}

	/** Total lux of the rig, and how many lights the world holds at all. Zero is a diagnosis. */
	float CtSurveyLights(UWorld* World, int32& OutCount)
	{
		OutCount = 0;
		float Total = 0.f;
		if (!World)
		{
			return 0.f;
		}
		for (TActorIterator<ALight> It(World); It; ++It)
		{
			++OutCount;
			if (const ULightComponent* Comp = It->GetLightComponent())
			{
				Total += Comp->Intensity;
			}
		}
		return Total;
	}

	/**
	 * Every light, named, with the two flags that decide whether it can model a surface.
	 *
	 * A count was not enough and the first run proved it: 5 lights / 26 lux is compatible with "four
	 * lamps plus one more" and equally with "four lamps plus a sky dome", and those two worlds shade a
	 * specimen completely differently -- a dome lights every facing at once and produces no dark side
	 * at any intensity, which is the one failure that no amount of scaling can be swept out of.
	 */
	FString CtEnumerateLights(UWorld* World)
	{
		if (!World)
		{
			return TEXT("  lights: no world\n");
		}

		FString Out;
		int32 Count = 0;
		for (TActorIterator<ALight> It(World); It; ++It)
		{
			const ULightComponent* Comp = It->GetLightComponent();
			const UDirectionalLightComponent* Directional = Cast<UDirectionalLightComponent>(Comp);
			const bool bSky = It->IsA<ASkyLight>();

			Out += FString::Printf(TEXT("    %-28s %-22s %8.2f  %s%s%s\n"),
				*It->GetName(), *It->GetClass()->GetName(),
				Comp ? Comp->Intensity : 0.f,
				(Comp && Comp->CastShadows) ? TEXT("shadowed") : TEXT("no shadow"),
				(Directional && Directional->bAtmosphereSunLight) ? TEXT(", atmosphere sun") : TEXT(""),
				bSky ? TEXT(", AMBIENT DOME -- lights every facing, cannot model") : TEXT(""));
			++Count;
		}

		if (Count == 0)
		{
			Out += TEXT("    (none)\n");
		}
		return Out;
	}

	/**
	 * Keeps ONE lamp of the rig and points it where asked; the other three go dark.
	 *
	 * Acts on the role tags installed at spawn, so it is the same identification the scale command uses
	 * and there is one way to name a lamp in this codebase rather than two.
	 */
	FString CtKeyOnly(UWorld* World, float Pitch, float Yaw, float Lux)
	{
		if (!World)
		{
			return TEXT("no world");
		}

		int32 Keyed = 0, Silenced = 0;
		for (TActorIterator<ADirectionalLight> It(World); It; ++It)
		{
			UDirectionalLightComponent* Comp = Cast<UDirectionalLightComponent>(It->GetLightComponent());
			if (!Comp)
			{
				continue;
			}

			if (It->Tags.Contains(FName(TEXT("Key"))))
			{
				It->SetActorRotation(FRotator(Pitch, Yaw, 0.f));
				Comp->SetIntensity(Lux);
				Comp->SetCastShadows(true);		// the shadow is half of what makes a surface read as one
				Comp->MarkRenderStateDirty();
				++Keyed;
			}
			else if (It->Tags.Contains(FName(TEXT("Fill"))) || It->Tags.Contains(FName(TEXT("Rim")))
				|| It->Tags.Contains(FName(TEXT("Bounce"))))
			{
				// Silenced, not destroyed: 'unrealvis.Preset hero' restores the whole rig in one call, and
				// a sweep that deleted actors would leave the operator without one.
				Comp->SetIntensity(0.f);
				Comp->MarkRenderStateDirty();
				++Silenced;
			}
		}

		return FString::Printf(TEXT("key only: %d key at pitch %.0f / yaw %.0f, %.1f lux; %d other lamp(s) silenced"),
			Keyed, Pitch, Yaw, Lux, Silenced);
	}

	/** Whether a sky dome is currently rendering. The hero pose runs with the sky RESTORED. */
	bool CtSkyVisible(UWorld* World)
	{
		if (!World)
		{
			return false;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<USkyAtmosphereComponent*> Atmospheres;
			It->GetComponents<USkyAtmosphereComponent>(Atmospheres);
			for (const USkyAtmosphereComponent* Component : Atmospheres)
			{
				if (Component && Component->IsVisible())
				{
					return true;
				}
			}
		}
		return false;
	}

	FName CtProbeTag()
	{
		// Returned by a function, not held in a file-scope constant: a non-trivial static is built at
		// static-init, which Live Coding does not re-run, and the removal pass would then match nothing.
		return FName(TEXT("UnrealVis.CtProbe"));
	}

	/**
	 * A known-good lit sphere beside the specimen: the control that lives inside the frame.
	 *
	 * WHY. The sweep of 10:44 measured the rig scale at x1, x20 and x200 -- 26 lux to 3,200 lux, 7.6
	 * stops -- and the subject moved by 0.06 of a luma level in every row, with the sky up and with the
	 * sky down. A tonemapper curve cannot swallow 7.6 stops into 0.06 of a level. So either the lamps
	 * are not being scaled, or they are not reaching this surface, and no further measurement OF THE
	 * SPECIMEN can tell those apart: both produce an image that does not change.
	 *
	 * A default-lit sphere in the same frame, under the same lamps, separates them in one look:
	 *   probe shades, specimen does not  -> the lamps work; the specimen is what refuses them (normals,
	 *                                       or what BaseColor is fed). Asset-side.
	 *   neither shades                   -> the lamps never arrived. The lever is the bug, not the mesh.
	 * It is the same discipline as reading the noise floor off the empty background of the LiDAR frame,
	 * one object further out: put the reference in the picture instead of trusting a number about it.
	 */
	FString CtSetProbe(UWorld* World, bool bEnable)
	{
		if (!World)
		{
			return TEXT("  probe: no world\n");
		}

		const FName Tag = CtProbeTag();
		int32 Removed = 0;
		TArray<AActor*> Doomed;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->Tags.Contains(Tag))
			{
				Doomed.Add(*It);
			}
		}
		for (AActor* Actor : Doomed)
		{
			Actor->Destroy();
			++Removed;
		}

		if (!bEnable)
		{
			return FString::Printf(TEXT("  probe: %d removed\n"), Removed);
		}

		// Placed from the specimen's own bounds, so it lands beside the subject at a sane size whatever
		// the dataset's scale is -- a probe parked at the origin of a 30,000 uu specimen is off-screen.
		TArray<UStaticMeshComponent*> Components;
		CtCollectSurfaceComponents(World, Components);
		if (Components.Num() == 0)
		{
			return TEXT("  probe: no surface to sit beside\n");
		}

		const FBoxSphereBounds Bounds = Components[0]->Bounds;
		const float Radius = (float)Bounds.SphereRadius;

		UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
		UMaterialInterface* Grey = LoadObject<UMaterialInterface>(nullptr,
			TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
		if (!Sphere)
		{
			return TEXT("  probe: /Engine/BasicShapes/Sphere not available in this build\n");
		}

		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;		// never written into the .umap
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

		const FVector Location = Bounds.Origin + FVector(0.f, Radius * 1.15f, 0.f);
		AActor* Probe = World->SpawnActor<AActor>(AActor::StaticClass(), Location, FRotator::ZeroRotator, Params);
		if (!Probe)
		{
			return TEXT("  probe: spawn failed\n");
		}

		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(Probe);
		Probe->SetRootComponent(Component);
		Component->RegisterComponent();
		Component->SetStaticMesh(Sphere);
		if (Grey)
		{
			Component->SetMaterial(0, Grey);
		}
		// The engine sphere is 100 uu across; scale it to a quarter of the specimen so both fit one frame.
		Component->SetWorldScale3D(FVector(FMath::Max(0.01f, Radius * 0.5f / 50.f)));
		Component->SetMobility(EComponentMobility::Movable);
		Probe->Tags.Add(Tag);

		return FString::Printf(TEXT("  probe: default-lit sphere at %s, radius ~%.0f uu. If it shades and the "
			"specimen does not, the lamps work and the SPECIMEN is refusing them.\n"),
			*Location.ToCompactString(), Radius * 0.5f);
	}

	/** Sky/fog/clouds through the command that owns them, so one lever keeps one owner. */
	void CtSetSkySuppressed(UWorld* World, bool bSuppress)
	{
		if (!GEngine || !World)
		{
			return;
		}
		FOutputDeviceNull Null;
		// 'on' is the studio (object) shot: fog, atmosphere and clouds suppressed. 'off' restores them.
		GEngine->Exec(World, bSuppress ? TEXT("unrealvis.Studio on") : TEXT("unrealvis.Studio off"), Null);
	}

	// -----------------------------------------------------------------------------------------------
	// What the frame actually looks like, measured instead of described
	// -----------------------------------------------------------------------------------------------

	struct FCtFrameStats
	{
		bool  bValid = false;
		int32 Width = 0, Height = 0;
		float SubjectMean = 0.f;		// mean luma over the reference mask
		float SubjectStdDev = 0.f;		// relief lives here: a flat emissive surface has little
		float BackdropMean = 0.f;		// the control that sits inside the same image
		float SaturatedPct = 0.f;		// share of masked pixels with no headroom left
		int32 MaskedPixels = 0;

		/**
		 * The silhouette rectangle, and why the bright mask alone is not enough for a POSE.
		 *
		 * The mask keeps pixels above luma 150, which is the specimen against a lavender backdrop -- fine
		 * while the subject is a uniformly pale wall. A cut face is the opposite case: measured 12:31, at
		 * 10 lux "the cut face is black and the cylinder wall is uniform pale", and a black face falls
		 * BELOW the threshold. Scoring relief on the bright mask alone would therefore drop the one
		 * surface a sectioned figure exists to show, and report the wall's flatness as the whole verdict.
		 *
		 * So the mask's bounding rectangle is scored too, filled: whatever sits inside the silhouette is
		 * counted at any brightness. Box spread far above mask spread is the signature of a dark face
		 * inside a pale outline -- the thing to look for, not an artefact to remove.
		 */
		float FillPct = 0.f;			// masked pixels as a share of the frame
		float CentreX = 0.5f, CentreY = 0.5f;	// centroid of the mask, in normalised frame coordinates
		float BoxMean = 0.f;
		float BoxStdDev = 0.f;
		int32 BoxPixels = 0;

		/**
		 * How much darker the darkest NEIGHBOURHOOD is than the typical one, in luma levels.
		 *
		 * A pore in a cut face is a hole: a localised dark disc tens of pixels across, sitting in
		 * material that is otherwise uniform. No per-pixel statistic sees that -- this surface is a
		 * dense stack of slice edges and its per-pixel speckle is larger than the feature -- so the
		 * frame is reduced to a grid of block means first, and the question is asked of the blocks.
		 * Median block minus darkest block: large means there is a hole in view, small means there is
		 * not, and the same speckle that swamps a per-pixel test averages away inside a block.
		 */
		float BlockDarkDelta = 0.f;
		float BlockDarkX = 0.5f, BlockDarkY = 0.5f;	// where the darkest block sits, normalised
	};

	/** Rec.709 luma on the displayed bytes, which is the quantity the 3 Aug numbers are in. */
	FORCEINLINE float CtLuma(const FColor& C)
	{
		return 0.2126f * C.R + 0.7152f * C.G + 0.0722f * C.B;
	}

	/**
	 * Scores one captured frame against a mask.
	 *
	 * The bitmap arrives from OnScreenshotCaptured, i.e. it is literally the bytes written to the PNG.
	 * The previous version called FViewport::ReadPixels from the ticker and got black frames back, which
	 * produced a column of zeros that looked like a measurement and was not.
	 *
	 * The mask comes from the FIRST cell and is reused unchanged. Deriving "the specimen" per cell from
	 * that cell's own brightness would make the measurement circular: a cell that renders black would
	 * report an empty specimen and a perfectly respectable mean, instead of reporting that the specimen
	 * went dark. Same pixels, every cell, or the column compares nothing.
	 */
	bool CtScoreBitmap(const TArray<FColor>& Bitmap, int32 Width, int32 Height,
		TArray<bool>& Mask, bool bBuildMask, FCtFrameStats& Out,
		float SubjectLuma = CtSubjectLumaThreshold)
	{
		if (Bitmap.Num() == 0)
		{
			return false;
		}

		Out.Width = Width;
		Out.Height = Height;

		if (bBuildMask || Mask.Num() != Bitmap.Num())
		{
			Mask.SetNum(Bitmap.Num());
			for (int32 i = 0; i < Bitmap.Num(); ++i)
			{
				Mask[i] = CtLuma(Bitmap[i]) > SubjectLuma;
			}
		}

		double SumIn = 0.0, SumInSq = 0.0, SumOut = 0.0;
		int32 CountIn = 0, CountOut = 0, Saturated = 0;

		for (int32 i = 0; i < Bitmap.Num(); ++i)
		{
			const float L = CtLuma(Bitmap[i]);
			if (Mask[i])
			{
				SumIn += L;
				SumInSq += (double)L * (double)L;
				++CountIn;
				if (Bitmap[i].R >= CtSaturatedLevel && Bitmap[i].G >= CtSaturatedLevel && Bitmap[i].B >= CtSaturatedLevel)
				{
					++Saturated;
				}
			}
			else
			{
				SumOut += L;
				++CountOut;
			}
		}

		Out.MaskedPixels = CountIn;
		Out.SubjectMean = CountIn > 0 ? (float)(SumIn / CountIn) : 0.f;
		Out.BackdropMean = CountOut > 0 ? (float)(SumOut / CountOut) : 0.f;
		Out.SaturatedPct = CountIn > 0 ? 100.f * (float)Saturated / (float)CountIn : 0.f;

		if (CountIn > 1)
		{
			const double Mean = SumIn / CountIn;
			const double Var = FMath::Max(0.0, SumInSq / CountIn - Mean * Mean);
			Out.SubjectStdDev = (float)FMath::Sqrt(Var);
		}

		// WHERE the subject is and how much of the frame it takes, which is what a pose is judged on and
		// what no column of this report carried until now. Both are read off the same mask, so a cell
		// cannot report a fill from one frame and a luma from another.
		Out.FillPct = Bitmap.Num() > 0 ? 100.f * (float)CountIn / (float)Bitmap.Num() : 0.f;

		int32 MinX = Width, MinY = Height, MaxX = -1, MaxY = -1;
		double SumPx = 0.0, SumPy = 0.0;
		if (Width > 0 && Height > 0 && Mask.Num() == Bitmap.Num())
		{
			for (int32 y = 0; y < Height; ++y)
			{
				for (int32 x = 0; x < Width; ++x)
				{
					if (!Mask[y * Width + x]) { continue; }
					MinX = FMath::Min(MinX, x); MaxX = FMath::Max(MaxX, x);
					MinY = FMath::Min(MinY, y); MaxY = FMath::Max(MaxY, y);
					SumPx += x; SumPy += y;
				}
			}
		}

		if (CountIn > 0 && Width > 0 && Height > 0)
		{
			Out.CentreX = (float)(SumPx / CountIn) / (float)Width;
			Out.CentreY = (float)(SumPy / CountIn) / (float)Height;
		}

		// The silhouette rectangle, scored FILLED: a dark cut face lives inside it and outside the mask.
		if (MaxX >= MinX && MaxY >= MinY)
		{
			double SumBox = 0.0, SumBoxSq = 0.0;
			int32 CountBox = 0;
			for (int32 y = MinY; y <= MaxY; ++y)
			{
				for (int32 x = MinX; x <= MaxX; ++x)
				{
					const float L = CtLuma(Bitmap[y * Width + x]);
					SumBox += L;
					SumBoxSq += (double)L * (double)L;
					++CountBox;
				}
			}
			Out.BoxPixels = CountBox;
			if (CountBox > 1)
			{
				const double Mean = SumBox / CountBox;
				Out.BoxMean = (float)Mean;
				Out.BoxStdDev = (float)FMath::Sqrt(FMath::Max(0.0, SumBoxSq / CountBox - Mean * Mean));
			}
		}

		// The block pass, over the silhouette rectangle only: blocks of pure backdrop would otherwise
		// be the darkest ones in every frame and the answer would always be "yes, there is a hole".
		if (MaxX >= MinX && MaxY >= MinY)
		{
			constexpr int32 Block = 24;		// ~the equivalent diameter of the largest pore at 1 px/voxel
			TArray<float> BlockMeans;
			TArray<FIntPoint> BlockAt;
			for (int32 by = MinY; by + Block <= MaxY; by += Block)
			{
				for (int32 bx = MinX; bx + Block <= MaxX; bx += Block)
				{
					double Sum = 0.0;
					int32 Count = 0;
					for (int32 y = by; y < by + Block; ++y)
					{
						for (int32 x = bx; x < bx + Block; ++x)
						{
							const int32 i = y * Width + x;
							// Blocks must be material, not silhouette-rectangle corners full of backdrop.
							if (!Mask[i]) { continue; }
							Sum += CtLuma(Bitmap[i]);
							++Count;
						}
					}
					// Mostly-backdrop blocks are not evidence about the material.
					if (Count < (Block * Block) / 2) { continue; }
					BlockMeans.Add((float)(Sum / Count));
					BlockAt.Add(FIntPoint(bx + Block / 2, by + Block / 2));
				}
			}

			if (BlockMeans.Num() >= 8)
			{
				int32 DarkestIndex = 0;
				for (int32 i = 1; i < BlockMeans.Num(); ++i)
				{
					if (BlockMeans[i] < BlockMeans[DarkestIndex]) { DarkestIndex = i; }
				}
				TArray<float> Sorted = BlockMeans;
				Sorted.Sort();
				const float MedianBlock = Sorted[Sorted.Num() / 2];

				Out.BlockDarkDelta = MedianBlock - BlockMeans[DarkestIndex];
				Out.BlockDarkX = (float)BlockAt[DarkestIndex].X / (float)Width;
				Out.BlockDarkY = (float)BlockAt[DarkestIndex].Y / (float)Height;
			}
		}

		Out.bValid = true;
		return true;
	}

	// -----------------------------------------------------------------------------------------------
	// The sweep
	// -----------------------------------------------------------------------------------------------

	enum class ECtPhase : uint8 { Idle, Apply, Settle, Sample, Capture, Finished };

	struct FCtCell
	{
		FString Label;
		float Emissive = 1.f;
		float LightScale = 1.f;
		bool  bSuppressSky = false;		// 'unrealvis.Studio on': the sky dome is the suspect, not the lamps
		bool  bDriftControl = false;

		/**
		 * A single key at a chosen direction, instead of the four-lamp rig.
		 *
		 * THE REASON THIS AXIS EXISTS. Measured 11:27: turning the rig OFF entirely (10 lux left, from the
		 * level's own sun) quadrupled the subject's spread, 28.2 -> 107.1. The rig was not lighting the
		 * specimen, it was FLATTENING it -- key, fill, rim and bounce arrive from four sides at once,
		 * which is a dome built out of directional lights.
		 * And the image says the remaining problem is not intensity: at 10 lux the cut face is black and
		 * the cylinder wall is uniform pale. That is binary lighting, not modelling. A wall only shows its
		 * curvature under a key that GRAZES it, so the axis that is left to sweep is the key's direction.
		 */
		bool  bKeyOnly = false;
		float KeyPitch = -15.f;
		float KeyYaw = 0.f;
		float KeyLux = 12.f;

		/** Physical-camera ISO for this cell, or <= 0 to leave the exposure alone. 100 is neutral. */
		float CameraISO = -1.f;

		/**
		 * Console commands to run for this cell, '|' separated, applied after the lighting.
		 *
		 * Exists so a cell can BE a candidate lever rather than a value of one. Four levers have now been
		 * believed and then measured dead (rig scale, emissive, ISO, exposure bias), each costing a run,
		 * and the cheapest way to stop paying that is to put the candidates side by side in one sweep and
		 * let the luma column say which one moves the image.
		 */
		FString ExtraCommands;

		/** Left as-is for cells that carry their own lighting: see the flattening trap below. */
		bool bLeaveLightsAlone = false;

		/**
		 * Put the key back where the sweep found it before measuring this cell.
		 *
		 * THE DRIFT ROW OF A KEY SWEEP IS OTHERWISE NOT A REPEAT. The scale command restores every lamp's
		 * INTENSITY by role tag and does not touch where they point, so the closing cell re-measured the
		 * opening configuration lit by a key still aimed wherever the last swept angle left it. Measured
		 * 15:48: the repeat read 178.08 against 204.43, a 26-luma gap that the report was calling drift.
		 */
		bool bRestoreKeyRotation = false;

		/**
		 * Explicit filename tag, for cells whose identity is not in their lighting numbers.
		 *
		 * The exposure probe is exactly that: its cells differ ONLY in the command they run, so the
		 * derived tag (emissive / scale / sky) would be the same string in every one of them and each
		 * capture would overwrite the one before it. The run of 11:27 already lost a row to a tag
		 * collision caused by rounding; here the collision would have been total.
		 */
		FString Tag;

		/**
		 * The POSE axis, and the SECTION axis, which no cell could vary until now.
		 *
		 * Every CT sweep so far inherited whatever camera the operator had left and never touched the clip
		 * plane, so both were constants of the run: correct while the question was about the lamps, and
		 * useless the moment the question became which view to publish. These two are the whole content
		 * of the hero sweep -- the lighting is held fixed there and the pose is what varies.
		 */
		bool  bSetPose = false;
		float Fill = 0.9f;
		float PosePitch = 20.f;
		float PoseYaw = 0.f;

		bool  bSetPlane = false;
		bool  bPlaneOff = false;			// park it: the intact specimen, the control for the section
		float PlaneFraction = 0.5f;			// where along the specimen's own X extent the cut falls
		float PlaneX = 0.f;					// resolved from the fraction at apply time, and reported

		/**
		 * The BAND axis, driven through `unrealvis.Band` so the figure and the panel apply it identically.
		 *
		 * Held as numbers rather than as a command string because the interval is what the caption has to
		 * carry: §P's result lives on 0.00-0.30 of |grad I|, and a report that only records "some band was
		 * on" cannot be checked against it.
		 */
		bool  bSetBand = false;
		bool  bBandClear = false;			// the control: no band at all
		float BandLo = 0.f, BandHi = 0.3f;
		bool  bBandIsolate = false;			// masked material: discards outside the band
		float BandHighlight = 1.f;

		/**
		 * Aim at a pore instead of at the bounding box, as a fraction of the specimen's own extent.
		 *
		 * `unrealvis.FrameDataset` frames the WHOLE dataset, which is the right default and useless
		 * here: the largest enclosed pore in this specimen is 2,209 voxels, an equivalent diameter of
		 * 16.2 against a specimen 957 voxels across -- 1.688 % of the width (ct_pore_targets). A defect
		 * is not a thing you frame by framing everything.
		 */
		bool  bAimAtFraction = false;
		FVector AimFraction = FVector(0.5f, 0.5f, 0.5f);
		int32 AimFlip = 0;					// 3-bit mirror mask, until handedness is settled by an image
		float RegionFraction = 0.1f;		// side of the cube framed around the target, in specimen extents
		FVector AimWorld = FVector::ZeroVector;

		/** Composition from geometry, immune to how bright the frame is. See CtProjectedFraming. */
		FCtProjected Proj;

		/**
		 * Share of subject pixels that differ from the reference cell by more than a visible step.
		 *
		 * The question a defect figure asks is "what did the band DO to the picture", and neither luma
		 * nor spread answers it: a band that highlights 85 % of the surface and one that highlights 5 %
		 * can land on the same mean. Negative means not computed (the reference cell itself).
		 */
		float ChangedPct = -1.f;

		/**
		 * Rendered and thrown away, so that the cell after it is measured on a warm mesh.
		 *
		 * Measured 5 Aug on the b2b run's drift cell, at a silhouette IoU of 0.9936 against its own
		 * reference -- same camera, same plane, same band: 21,398 pixels went from dark to bright and
		 * ZERO went the other way, and the silhouette's fill above luma 40 rose 67.3 % -> 78.2 %. A
		 * one-directional change of that size is not exposure (rescaling by the mean ratio leaves the
		 * spread untouched) and not grain. It is surface ARRIVING: 63.2 M Nanite triangles are still
		 * becoming resident while cell 1 is being captured. Whichever cell is first is therefore
		 * measured on less geometry than every cell after it -- and the first cell is the one every
		 * other is differenced against.
		 */
		bool bWarmUp = false;

		float Frame = 0.f, GPU = 0.f;
		int32 FramesSampled = 0;
		bool  bSettled = false;

		FCtFrameStats Stats;
		int32 SlotsTouched = 0;

		/**
		 * Lux actually in the world when this cell was captured, surveyed after the scale was applied.
		 *
		 * Not bookkeeping: the run of 10:44 could not tell "the lamps do not reach this surface" from
		 * "the scale never arrived", because both leave the image unchanged and the requested scale was
		 * the only number in the table. A measured lux column makes the treatment visible in the same
		 * row as its effect.
		 */
		float LuxApplied = 0.f;
		int32 LightCount = 0;

		FString ShotFile;
	};

	struct FCtSweepState
	{
		ECtPhase Phase = ECtPhase::Idle;
		TWeakObjectPtr<UWorld> World;
		FTSTicker::FDelegateHandle Ticker;

		FString RunLabel;
		/**
		 * Which run this is, in its own words -- the string the command passes as its Mode.
		 *
		 * It was going into the LOG and not into the state, so the report had no way to know whether it
		 * was writing up a probe or a bracket and titled every run "exposure probe". Two runs of 6 Aug
		 * shipped that way: a bracket whose header told the reader to go run the bracket.
		 */
		FString RunMode;
		FString PoseName = TEXT("unknown");
		int32 SampleFrames = 30;

		TArray<FCtCell> Cells;
		int32 Cursor = 0;

		TArray<bool> Mask;
		bool bMaskBuilt = false;

		/**
		 * Rebuild the mask on every cell instead of inheriting cell 1's.
		 *
		 * A LIGHTING sweep must NOT do this -- same pixels every cell or the column compares nothing, and a
		 * cell that renders black would report an empty specimen and a respectable mean. A POSE sweep is
		 * the exact opposite: the subject moves, so cell 1's mask lands on backdrop by cell 2 and every
		 * number after the first would be scored on the wrong pixels. Same reasoning, opposite conclusion,
		 * which is why this is a flag and not a change of behaviour.
		 */
		bool bPerCellMask = false;

		/** Pose sweep: the report reads different columns and the file gets a different prefix. */
		bool bHeroSweep = false;

		/** Defect sweep: plane depth x band, and the reference frame every other cell is differenced against. */
		bool bDefectSweep = false;
		TArray<FColor> ReferenceBitmap;

		/**
		 * Band zoom: one aimed, magnified, sectioned view, and the band as the only thing that varies.
		 *
		 * The defect sweep varied the CUT and the band together at whole-specimen framing, and at that
		 * framing 33,575,752 Nanite vertices land in 353,002 subject pixels -- 95 vertices per pixel. A
		 * per-vertex selection cannot draw a shape there: the band holds 4.1 % of the surface at 2.45x
		 * pore enrichment (§P), so a pixel averages ~4 banded vertices of which ~0.4 is pore wall, and
		 * the result measured as an image is dust -- 18,825 blobs, median 1 px, 52 % singletons. Zooming
		 * ~10x linearly puts the mesh back at about one vertex per pixel, and this run is the test of
		 * whether the band becomes contiguous there. Everything else is held.
		 */
		bool bBandZoom = false;

		/** Pore sweep: aimed cells, supersampled, scored on whether a hole is in view. */
		bool bPoreSweep = false;
		float SavedScreenPercentage = 100.f;
		bool  bSavedScreenPercentageValid = false;

		/**
		 * Where the subject stops and the backdrop starts, PER RUN, and the constant it replaces was
		 * right for exactly one kind of frame.
		 *
		 * `CtSubjectLumaThreshold` = 150 was tuned against the lit studio, whose backdrop is a lavender
		 * gradient at luma 73 while the specimen sits above 210. Every interior view breaks that: the sky
		 * is suppressed, the backdrop is BLACK, and the specimen's own mean over its silhouette is 64.9.
		 * A 150 threshold then keeps the brightest third of the specimen and calls it the subject, so
		 * `fill`, `luma`, `sd` and `changed %` are all measured on a population that moves with the
		 * picture. Measured, 5 Aug: the b2b run reported the band repainting 4.9 % of the subject; over
		 * the actual silhouette it is 18.0 %, and §Q's drift cell read fill 1.0 % against 3.8 % at
		 * identical framing for the same reason.
		 *
		 * The threshold exists to separate specimen from backdrop, so it is set from the backdrop that is
		 * actually there: sky visible -> 150, sky suppressed -> 8, which is above the black backdrop's
		 * noise floor (max channel <= 2 measured) and below everything the specimen draws.
		 */
		float SubjectLuma = CtSubjectLumaThreshold;

		/** What the band was doing when the run started -- the line that was missing from every report. */
		FString BandAtStart = TEXT("(not read)");

		/** What the clip plane was doing when the run started, printed in every report from now on. */
		FString PlaneAtStart = TEXT("(not read)");
		FBox SurfaceBounds = FBox(ForceInit);
		bool bSurfaceBoundsValid = false;

		/** Set by the OnScreenshotCaptured handler once the cell's own frame has been scored. */
		FDelegateHandle ScreenshotHandle;
		bool bShotScored = false;

		/** The emissive every non-reference cell runs at, so the other two factors vary alone. */
		float SweepEmissive = 0.f;

		/** Whether the sky was up when the sweep started, so the end can put it back the way it was. */
		bool bEntrySkyVisible = true;

		/**
		 * Where the key lamp was pointing before the sweep turned it.
		 *
		 * The drift control is the reason this exists. In the key sweep of 12:13 the repeated first cell
		 * read 202.96 / sd 59.29 against 224.74 / 28.22 at the start, and that was not drift: the sweep
		 * restored the lamps' INTENSITY and left the key's ROTATION wherever the last cell had put it. A
		 * drift row that silently measures a different configuration is worse than no drift row.
		 */
		FRotator EntryKeyRotation = FRotator::ZeroRotator;
		bool bEntryKeyValid = false;

		int32 FramesLeft = 0;
		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;

		/**
		 * THE SETTLE CAP IS A PROPERTY OF THE SCENE, NOT OF THE PROTOCOL, so it is per-run.
		 *
		 * The criterion (two 30-frame medians within 1.5 %, three times running) is a statement about how
		 * quiet a scene can get. On the molecular regime it cannot get that quiet: the frame's own
		 * interquartile range is 21.7 % (§A.6.3), so the condition never fires and the run spends the
		 * whole 7200-frame parachute per cell -- 11 minutes each at 11 FPS, which is how `MeasureAB` was
		 * left in settle for ~2100 frames on 5 Aug. An exposure cell does not need a frame-time plateau
		 * anyway: what has to converge is the eye-adaptation pass, which is a matter of a second, and the
		 * deliverable is the image. So a slow regime gets a short cap and every cell that hits it is
		 * REPORTED as unsettled instead of silently averaged.
		 */
		int32 SettleCap = UnrealVisMeasure::SettleMaxFrames;
		TArray<float> AccFrame, AccGPU;

		float EntryEmissive = 1.f;
		bool  bEntryValid = false;

		/**
		 * This run varies the EXPOSURE, not the light, so the report must not read the lux column as
		 * the treatment. Without this the probe's own design -- every cell at identical lux, on purpose
		 * -- trips the "the lever never fired" verdict, and a report that shouts red at a correct run
		 * is worse than one that says nothing.
		 */
		bool bExposureProbe = false;

		int32 LightsAtStart = 0;
		float LuxAtStart = 0.f;
		bool  bInstalledRig = false;		// this run turned hero on because the world had no light

		int32 SavedMaxFPS = -1;
		bool  bSavedMaxFPSValid = false;
	};

	FCtSweepState& CtSweep()
	{
		static FCtSweepState S;
		return S;
	}

	float CtMedian(TArray<float>& Values)
	{
		if (Values.Num() == 0) { return 0.f; }
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	FString CtShotDirectory();

	FString CtCellTag(const FCtCell& Cell)
	{
		// The scale is in hundredths, and that is not cosmetic: the run of 11:27 asked for 0.50 and 1.00,
		// both rounded to the same integer, and the two cells wrote the SAME filename -- the second
		// silently overwrote the first. The table listed nine rows and the folder held eight, which is
		// the kind of discrepancy nobody counts.
		if (!Cell.Tag.IsEmpty())
		{
			return Cell.Tag;
		}

		// The defect cells: cut depth and band mode. Both, because a run varies both and a file named
		// after one of them collides the moment the other moves -- the lesson of 11:27 and 15:48, twice
		// paid for in lost images.
		if (Cell.bSetBand)
		{
			const FString BandTag = Cell.bBandClear
				? FString(TEXT("noband"))
				: FString::Printf(TEXT("b%02d%02d%s"),
					FMath::RoundToInt(Cell.BandLo * 100.f), FMath::RoundToInt(Cell.BandHi * 100.f),
					Cell.bBandIsolate ? TEXT("iso") : TEXT("hi"));

			return FString::Printf(TEXT("d%02d_%s%s"),
				FMath::RoundToInt(Cell.PlaneFraction * 100.f), *BandTag,
				Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
		}

		// The pose cells: yaw, pitch and the section, all three in the name. The section especially --
		// the same yaw with and without a cut is two different pictures, and a folder that files them
		// under one name is the defect this whole run exists to stop repeating.
		if (Cell.bSetPose)
		{
			const FString Section = Cell.bPlaneOff
				? FString(TEXT("intact"))
				: FString::Printf(TEXT("cut%02d"), FMath::RoundToInt(Cell.PlaneFraction * 100.f));

			return FString::Printf(TEXT("y%03d_p%03d_%s%s"),
				FMath::RoundToInt(Cell.PoseYaw < 0.f ? Cell.PoseYaw + 360.f : Cell.PoseYaw),
				FMath::RoundToInt(FMath::Abs(Cell.PosePitch)), *Section,
				Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
		}

		if (Cell.CameraISO > 0.f)
		{
			return FString::Printf(TEXT("iso%04d%s"), FMath::RoundToInt(Cell.CameraISO),
				Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
		}

		if (Cell.bKeyOnly)
		{
			// THE SIGN OF THE PITCH IS PART OF THE NAME. It was dropped by an FMath::Abs while the pitch
			// was a fixed argument and only the yaw varied; the moment the pitch became the swept axis
			// (15:48) the cells at -15 and +15 wrote the same file, and so did -30 and +30. Two of eight
			// images were lost, and the table still listed eight rows. Same defect as the run of 11:27,
			// one axis over.
			return FString::Printf(TEXT("key_p%s%03d_y%03d_%04dlx%s"),
				Cell.KeyPitch < 0.f ? TEXT("n") : TEXT("p"),
				FMath::RoundToInt(FMath::Abs(Cell.KeyPitch)), FMath::RoundToInt(Cell.KeyYaw),
				FMath::RoundToInt(Cell.KeyLux), Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
		}

		return FString::Printf(TEXT("e%03d_l%05d_sky%d%s"),
			FMath::RoundToInt(Cell.Emissive * 100.f), FMath::RoundToInt(Cell.LightScale * 100.f),
			Cell.bSuppressSky ? 0 : 1,
			Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
	}

	/**
	 * Scores the frame that was just written to disk.
	 *
	 * Bound to OnScreenshotCaptured for the duration of the sweep: this is the only hook that hands over
	 * the actual captured pixels on the game thread. Reading the viewport directly returned black frames
	 * and turned the entire luma column into zeros -- a null result so tidy that it produced a confident
	 * wrong verdict.
	 */
	void CtOnScreenshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Bitmap)
	{
		FCtSweepState& S = CtSweep();
		if (S.Phase == ECtPhase::Idle || !S.Cells.IsValidIndex(S.Cursor))
		{
			return;
		}

		FCtCell& Cell = S.Cells[S.Cursor];
		const bool bBuildMask = S.bPerCellMask || !S.bMaskBuilt;
		if (CtScoreBitmap(Bitmap, Width, Height, S.Mask, bBuildMask, Cell.Stats, S.SubjectLuma))
		{
			S.bMaskBuilt = true;
			S.bShotScored = true;

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   subject %.2f (sd %.2f) | backdrop %.2f | %.2f %% saturated"),
				Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev, Cell.Stats.BackdropMean, Cell.Stats.SaturatedPct);

			if (S.bHeroSweep || S.bDefectSweep)
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   mask fill %.1f %% | PROJECTED %.0f x %.0f %% of frame at (%.2f, %.2f)%s"),
					Cell.Stats.FillPct,
					Cell.Proj.WidthFrac * 100.f, Cell.Proj.HeightFrac * 100.f,
					Cell.Proj.CentreX, Cell.Proj.CentreY,
					Cell.Proj.bValid ? TEXT("") : TEXT("  -- NOT PROJECTED"));
			}

			// THE DIFFERENCE AGAINST THE REFERENCE FRAME, which is the only column that answers "what did
			// the band do to the picture". Cell 1 supplies the reference and reports nothing itself.
			if (S.bDefectSweep || S.bBandZoom)
			{
				// The warm-up frame is rendered so that the NEXT one is measured on a resident mesh; it
				// must not become the reference, or the very cold frame this cell exists to absorb is
				// exactly what every later cell gets differenced against. See FCtCell::bWarmUp.
				if (Cell.bWarmUp)
				{
				}
				else if (S.ReferenceBitmap.Num() == 0)
				{
					S.ReferenceBitmap = Bitmap;
				}
				else if (S.ReferenceBitmap.Num() == Bitmap.Num())
				{
					// PER CHANNEL, NOT ON LUMA, and the run of 14:23 is why. That version differenced
					// Rec.709 luma; the band's highlight is (1.0, 0.15, 0.05), which weighs 0.2126 in
					// that formula, so painting a dark purple surface pure red moves the luma barely at
					// all. The cell whose image is a cut face UNIFORMLY RED was reported as "10.2 %
					// changed". The band changes HUE, so the difference has to be taken where hue lives.
					constexpr uint8 VisibleStep = 8;
					int32 Changed = 0, Counted = 0;
					for (int32 i = 0; i < Bitmap.Num(); ++i)
					{
						// Scored over the union of the two frames' subjects: a band that HIDES surface
						// changes pixels that are subject in the reference and backdrop here, and scoring
						// only the current frame's mask would score exactly those out of existence.
						const FColor& Now = Bitmap[i];
						const FColor& Ref = S.ReferenceBitmap[i];
						if (CtLuma(Now) <= S.SubjectLuma && CtLuma(Ref) <= S.SubjectLuma)
						{
							continue;
						}
						++Counted;

						const int32 dR = FMath::Abs((int32)Now.R - (int32)Ref.R);
						const int32 dG = FMath::Abs((int32)Now.G - (int32)Ref.G);
						const int32 dB = FMath::Abs((int32)Now.B - (int32)Ref.B);
						if (FMath::Max3(dR, dG, dB) > (int32)VisibleStep) { ++Changed; }
					}
					Cell.ChangedPct = Counted > 0 ? 100.f * (float)Changed / (float)Counted : 0.f;
					UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %.1f %% of the subject changed vs the reference frame"),
						Cell.ChangedPct);
				}
			}
		}

		// WRITING THE FILE IS NOW THIS FUNCTION'S JOB, and finding that out cost three runs of images.
		// UGameViewportClient::ProcessScreenshots hands the frame to this delegate INSTEAD of saving it
		// ("pass the shot to the delegate and don't save it"), so binding a handler to measure the pixels
		// silently turns the capture into a measurement that leaves nothing behind. The runs of 10:44,
		// 11:03 and 11:14 all report filenames that were never written -- the tables are real, the
		// `image` column pointed at nothing.
		TArray<FColor> Opaque(Bitmap);
		for (FColor& Pixel : Opaque)
		{
			// The captured buffer carries scene alpha, which a PNG viewer reads as transparency: the
			// contact sheet would come out see-through for no reason anybody could diagnose later.
			Pixel.A = 255;
		}

		TArray64<uint8> Png;
		FImageView Image(Opaque.GetData(), Width, Height, ERawImageFormat::BGRA8);
		if (FImageUtils::CompressImage(Png, TEXT("png"), Image, /*Quality=*/0))
		{
			const FString Path = FPaths::ConvertRelativePathToFull(CtShotDirectory() / Cell.ShotFile);
			if (!FFileHelper::SaveArrayToFile(Png, *Path))
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ctshade]   could not write %s"), *Path);
			}
		}
	}

	FString CtShotDirectory()
	{
		return FPaths::ProjectSavedDir() / TEXT("Screenshots") / TEXT("UnrealVis");
	}

	void CtBeginSettle()
	{
		FCtSweepState& S = CtSweep();
		S.SettleWindow.Reset();
		S.SettleFramesSpent = 0;
		S.SettleAgreements = 0;
	}

	/** Quiet continuously, not on average -- the shared protocol, cited by number in §C.2. */
	bool CtTickSettle(float DeltaSeconds)
	{
		using namespace UnrealVisMeasure;

		FCtSweepState& S = CtSweep();
		S.SettleWindow.Add(DeltaSeconds * 1000.f);
		++S.SettleFramesSpent;

		if (S.SettleFramesSpent >= S.SettleCap)
		{
			return true;
		}
		if (S.SettleWindow.Num() < 2 * SettleHalfWindow)
		{
			return false;
		}

		TArray<float> First(S.SettleWindow.GetData(), SettleHalfWindow);
		TArray<float> Second(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		const float A = CtMedian(First);
		const float B = CtMedian(Second);

		if (A > KINDA_SMALL_NUMBER && 100.f * FMath::Abs(B - A) / A < SettleTolerancePct)
		{
			if (++S.SettleAgreements >= SettleConsecutiveAgreements) { return true; }
		}
		else
		{
			S.SettleAgreements = 0;
		}

		TArray<float> Recent(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		S.SettleWindow = MoveTemp(Recent);
		return false;
	}

	/** The one-line state of the material, which is what the whole question turned on. */
	FString CtDescribeSurface(UWorld* World)
	{
		TArray<UStaticMeshComponent*> Components;
		CtCollectSurfaceComponents(World, Components);

		if (Components.Num() == 0)
		{
			return TEXT("  surface: no Nanite mesh in this world -- the CT sublevel is not loaded.\n");
		}

		FString Out;
		for (UStaticMeshComponent* Component : Components)
		{
			const UStaticMesh* Mesh = Component->GetStaticMesh();
			Out += FString::Printf(TEXT("  mesh '%s' on actor '%s', %d material slot(s)\n"),
				Mesh ? *Mesh->GetName() : TEXT("none"),
				Component->GetOwner() ? *Component->GetOwner()->GetName() : TEXT("none"),
				Component->GetNumMaterials());

			const int32 Slots = Component->GetNumMaterials();
			for (int32 Slot = 0; Slot < Slots; ++Slot)
			{
				UMaterialInstanceDynamic* MID = Component->CreateAndSetMaterialInstanceDynamic(Slot);
				if (!MID)
				{
					Out += FString::Printf(TEXT("    slot %d: no material\n"), Slot);
					continue;
				}

				const UMaterial* Base = MID->GetMaterial();
				const FMaterialShadingModelField Models = MID->GetShadingModels();

				// The distinction this file exists for, printed rather than inferred: DefaultLit here means
				// the lit path is compiled and live, so a flat-looking surface is a parameter regime and not
				// a property of the material.
				Out += FString::Printf(TEXT("    slot %d: %s (parent chain -> %s)\n"), Slot,
					*MID->GetName(), Base ? *Base->GetName() : TEXT("unknown"));
				Out += FString::Printf(TEXT("      shading model: %s | blend: %d | two-sided: %s\n"),
					Models.HasShadingModel(MSM_Unlit) ? TEXT("UNLIT") :
						(Models.HasShadingModel(MSM_DefaultLit) ? TEXT("DefaultLit") : TEXT("other")),
					(int32)MID->GetBlendMode(),
					MID->IsTwoSided() ? TEXT("yes") : TEXT("no"));

				static const TCHAR* Names[] = { TEXT("EmissiveStrength"), TEXT("IsoValue"), TEXT("BandWidth"),
					TEXT("HighlightStrength"), TEXT("ScalarChannel"), TEXT("InvertBand"), TEXT("IsolateOutside") };

				FString Params;
				for (const TCHAR* Name : Names)
				{
					float Value = 0.f;
					Params += CtReadScalar(MID, Name, Value)
						? FString::Printf(TEXT("%s=%.3f  "), Name, Value)
						: FString::Printf(TEXT("%s=<not declared>  "), Name);
				}
				Out += FString::Printf(TEXT("      %s\n"), *Params);
			}
		}

		int32 LightCount = 0;
		const float Lux = CtSurveyLights(World, LightCount);
		Out += FString::Printf(TEXT("  lights: %d in the world, %.1f lux total%s\n"), LightCount, Lux,
			LightCount == 0
				? TEXT(" -- with none, EmissiveStrength is the ONLY thing making the specimen visible")
				: TEXT(""));
		Out += CtEnumerateLights(World);
		Out += FString::Printf(TEXT("  sky dome: %s -- %s\n"),
			CtSkyVisible(World) ? TEXT("RENDERING") : TEXT("suppressed"),
			CtSkyVisible(World)
				? TEXT("uniform ambient from every direction: no dark side, so no relief at any lamp intensity")
				: TEXT("the lamps are the only source, so their direction is what models the surface"));

		return Out;
	}

	/**
	 * The state the still preset installs, re-applied before every candidate in the exposure probe.
	 *
	 * ONE KNOB PER CELL MEANS THE PREVIOUS ONE HAS TO COME OFF FIRST. Without this the cells are
	 * cumulative -- the ISO cell would run with the bias cell's bias still installed, and the last
	 * candidate would carry all four before it -- so a probe built to tell the candidates apart would
	 * instead measure their sum.
	 */
	const TCHAR* const CtExposureNeutral =
		TEXT("unrealvis.Exposure on 0|unrealvis.ExposureISO 100|unrealvis.ExposureLevel 1|r.EyeAdaptationQuality 0");

	/**
	 * The exposure probe's report, which asks a different question and therefore reads a different
	 * column.
	 *
	 * The lighting report treats LUX as the treatment and luma as the response. Here the lamps are
	 * deliberately untouched in every cell, so lux is constant by design and the shared verdict would
	 * fire "the lever never fired" at a run that is behaving exactly as specified. The treatment is
	 * the COMMAND column; the response is still luma.
	 */
	FString CtBuildExposureReport(FCtSweepState& S)
	{
		FString Out;
		// TWO RUNS SHARE THIS WRITER AND THEY ASK DIFFERENT QUESTIONS. The probe asks WHETHER a knob
		// reaches the renderer; the bracket already knows one does and asks WHICH VALUE. Titling both
		// "probe" put the probe's prose -- five levers measured dead -- on top of a bracket, and the
		// verdict then told the reader to go run the very command that had produced the file.
		const bool bBracket = S.RunMode.Contains(TEXT("bracket"));
		Out += FString::Printf(TEXT("# Exposure %s: %s -- %s\n\n"),
			bBracket ? TEXT("bracket") : TEXT("probe"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		if (bBracket)
		{
			Out += TEXT("**Where does this frame sit, in stops?** The pass that APPLIES exposure was ")
				   TEXT("measured off (`r.EyeAdaptationQuality 0`, what the still preset installs), so ")
				   TEXT("every figure shot so far was shot on an unexposed frame. That frame is the ")
				   TEXT("reference row here, and every other row turns the pass on and differs only in ")
				   TEXT("how many stops of bias it opens. The question is not whether the lever works -- ")
				   TEXT("it does -- but whether any value of it beats the frame the figures already ")
				   TEXT("carry.\n\n");
		}
		else
		{
			Out += TEXT("**Which exposure knob reaches the renderer?** Five levers have been believed and then ")
				   TEXT("measured dead, one run each: the rig scale, the emissive as a source, the sky as the ")
				   TEXT("cause, the camera ISO, and the exposure bias. This run puts the surviving candidates ")
				   TEXT("side by side on the same frame instead of spending a run per hypothesis.\n\n");
		}
		Out += TEXT("**The lamps are not touched in any cell, first one included.** The lighting is whatever ")
			   TEXT("the operator installed before starting; the only thing that varies between rows is the ")
			   TEXT("command. Every cell is preceded by a reset to the neutral state the still preset ")
			   TEXT("installs (manual method, bias 0, adapted luminance 1.0, ISO 100 / 1-60 / f-4, eye ")
			   TEXT("adaptation off), so a row measures ITS OWN knob and not the sum of the ones above it.\n\n");
		Out += FString::Printf(TEXT("**Pose: %s.** %d frames per cell after settle, settle cap **%d frames**. ")
			TEXT("The world held **%d light(s), %.1f lux** throughout.\n\n"),
			*S.PoseName, S.SampleFrames, S.SettleCap, S.LightsAtStart, S.LuxAtStart);
		Out += FString::Printf(TEXT("Surface: **%s**. %s\n\n"),
			S.bEntryValid ? TEXT("Nanite isosurface present") : TEXT("none (molecular or point-cloud regime)"),
			S.bEntryValid
				? TEXT("Emissive baseline and projected framing are scored.")
				: TEXT("Emissive and projected framing are NOT scored here -- exposure is a post-process "
					   "lever and belongs to the frame, so the axis is measured and the two surface "
					   "columns are absent rather than filled with a stand-in."));
		Out += FString::Printf(TEXT("State when this run started (this file moves neither):\n\n```\n%s%s```\n\n"),
			*S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("| knob | command | frame ms | subject luma | delta | std dev | saturated | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- |\n");

		const float BaseLuma = S.Cells.Num() > 0 ? S.Cells[0].Stats.SubjectMean : 0.f;
		const float BaseSpread = S.Cells.Num() > 0 ? S.Cells[0].Stats.SubjectStdDev : 0.f;
		for (const FCtCell& Cell : S.Cells)
		{
			// The reset prefix is the same in every row and says nothing; the row's identity is what
			// follows it. Chopped by the constant rather than by the last separator, so a candidate
			// made of two commands still shows both.
			FString Shown = Cell.ExtraCommands;
			if (Shown.StartsWith(CtExposureNeutral))
			{
				Shown = Shown.RightChop(FCString::Strlen(CtExposureNeutral));
				Shown.RemoveFromStart(TEXT("|"));
			}
			if (Shown.IsEmpty())
			{
				Shown = TEXT("(neutral only)");
			}

			Out += FString::Printf(TEXT("| %s%s%s | `%s` | %.2f | **%.2f** | %+.2f | %.2f | %.2f %% | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				// A cell that never plateaued still yields an IMAGE that is worth the same; its frame time
				// is the one to distrust. Marked in the row rather than left to the log.
				Cell.bSettled ? TEXT("") : TEXT(" **(no plateau: frame ms provisional)**"),
				*Shown, Cell.Frame,
				Cell.Stats.SubjectMean, Cell.Stats.SubjectMean - BaseLuma, Cell.Stats.SubjectStdDev,
				Cell.Stats.SaturatedPct, *Cell.ShotFile);
		}

		Out += FString::Printf(TEXT("\n*(luma out of 255 over %d masked pixels of a %d x %d frame, scored on the ")
			TEXT("bytes written to the PNG. Images in Saved/Screenshots/UnrealVis.)*\n\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.MaskedPixels : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0);

		// THE VERDICT, AND WHAT IT IS ALLOWED TO CALL A WIN. The first version of this ranked candidates
		// by how far DOWN they took the luma, and on the run of 14:58 that made it declare a lever out of
		// a cell that had gone to luma 0.00 with spread 0.00 -- a frame that is not darker, it is BLACK.
		// A collapsed cell carries no image, so it cannot be the answer to a question about the image; it
		// is a bracket endpoint, and the report has to say which of the two it found.
		Out += TEXT("## Verdict\n\n");

		auto IsCollapsed = [](const FCtCell& Cell)
		{
			// Black, or blown, or flat: three ways to have no picture left to read relief off.
			return Cell.Stats.SubjectMean < 2.f || Cell.Stats.SubjectMean > 253.f || Cell.Stats.SubjectStdDev < 0.5f;
		};

		const FCtCell* Best = nullptr;		// most relief among the cells that still have a picture
		const FCtCell* Collapsed = nullptr;	// the first cell that moved all the way off the curve
		float BestMove = 0.f;
		float LargestMove = 0.f;
		float Drift = 0.f;
		float DriftSpread = BaseSpread;
		int32 Movers = 0;

		for (int32 i = 1; i < S.Cells.Num(); ++i)
		{
			const FCtCell& Cell = S.Cells[i];
			if (Cell.bDriftControl)
			{
				Drift = Cell.Stats.SubjectMean - BaseLuma;
				DriftSpread = Cell.Stats.SubjectStdDev;
				continue;
			}

			const float Move = FMath::Abs(Cell.Stats.SubjectMean - BaseLuma);
			LargestMove = FMath::Max(LargestMove, Move);

			if (IsCollapsed(Cell))
			{
				if (!Collapsed) { Collapsed = &Cell; }
				continue;
			}
			if (Move > 1.f)
			{
				++Movers;
				// RANKED AMONG THE USABLE CELLS, AND COMPARED TO THE REFERENCE AFTERWARDS. Ranking with
				// the baseline as the opening bid looks equivalent and is not: on a run where the
				// REFERENCE is the best exposure, no cell ever beat it, Best stayed null, and the report
				// fell through to the "every setting overshoots" branch -- which described the black cell
				// and never mentioned the cell that still held a picture. That is what the LiDAR bracket
				// of 6 Aug printed. Rank first, judge second.
				if (!Best || Cell.Stats.SubjectStdDev > Best->Stats.SubjectStdDev)
				{
					Best = &Cell;
					BestMove = Cell.Stats.SubjectMean - BaseLuma;
				}
			}
		}

		// A candidate has to beat the run's own repeatability before it counts as a lever. The drift
		// control is the same cell as the baseline, so whatever separates them is noise, and 1.0 luma
		// level is the floor below which no reading of a knob is safe.
		const float NoiseFloor = FMath::Max(1.f, FMath::Abs(Drift) * 2.f);

		// THE SPREAD NEEDS ITS OWN FLOOR, because it is the column a figure is actually chosen on and it
		// is not the column the luma floor was built for. The run supplies it free: the drift control is
		// the reference shot a second time, so the distance between their spreads IS this run's
		// repeatability there. Doubled, and never under 1 %.
		const float SpreadDriftPct = BaseSpread > KINDA_SMALL_NUMBER
			? FMath::Abs(DriftSpread - BaseSpread) / BaseSpread * 100.f : 0.f;
		const float SpreadFloorPct = FMath::Max(1.f, SpreadDriftPct * 2.f);
		const float BestGainPct = (Best && BaseSpread > KINDA_SMALL_NUMBER)
			? (Best->Stats.SubjectStdDev - BaseSpread) / BaseSpread * 100.f : 0.f;

		// WHERE THE UNEXPOSED REFERENCE SITS, IN STOPS. The bracket is a ruler and the reference is the
		// thing being measured, so the two cells whose luma straddles it say what bias would reproduce
		// the frame every figure was shot on. Interpolated in log(luma) on the bracket's OWN local
		// slope: the luma is read off sRGB bytes, not linear light, and these cells double it every two
		// stops -- reading a doubling as one stop misplaces the reference by a factor of two.
		auto CellEV = [](const FCtCell& Cell, float& OutEV) -> bool
		{
			int32 At = INDEX_NONE;
			if (!Cell.Tag.FindLastChar(TEXT('_'), At)) { return false; }
			FString Suffix = Cell.Tag.RightChop(At + 1);
			if (!Suffix.StartsWith(TEXT("ev"))) { return false; }
			Suffix = Suffix.RightChop(2);
			if (!Suffix.IsNumeric()) { return false; }
			OutEV = FCString::Atof(*Suffix);
			return true;
		};

		const FCtCell* Below = nullptr; float BelowEV = 0.f;
		const FCtCell* Above = nullptr; float AboveEV = 0.f;
		for (int32 i = 1; i < S.Cells.Num(); ++i)
		{
			const FCtCell& Cell = S.Cells[i];
			float EV = 0.f;
			if (Cell.bDriftControl || IsCollapsed(Cell) || !CellEV(Cell, EV)) { continue; }
			if (Cell.Stats.SubjectMean < BaseLuma && (!Below || EV > BelowEV)) { Below = &Cell; BelowEV = EV; }
			if (Cell.Stats.SubjectMean > BaseLuma && (!Above || EV < AboveEV)) { Above = &Cell; AboveEV = EV; }
		}

		FString RefEVLine;
		if (Below && Above && AboveEV > BelowEV && Below->Stats.SubjectMean > KINDA_SMALL_NUMBER)
		{
			const float Span = FMath::Loge(Above->Stats.SubjectMean / Below->Stats.SubjectMean);
			if (Span > KINDA_SMALL_NUMBER)
			{
				const float RefEV = BelowEV + (AboveEV - BelowEV)
					* FMath::Loge(BaseLuma / Below->Stats.SubjectMean) / Span;
				RefEVLine = FString::Printf(TEXT("**The reference is not an unexposed-looking frame: on ")
					TEXT("this bracket's own scale it sits at ~ +%.1f EV**, interpolated between the ")
					TEXT("+%.0f EV cell (%.2f) and the +%.0f EV cell (%.2f). The pass being off does not ")
					TEXT("mean the frame is dark -- it means nothing metered it, and where it landed is ")
					TEXT("a measurement, not an assumption.\n\n"),
					RefEV, BelowEV, Below->Stats.SubjectMean, AboveEV, Above->Stats.SubjectMean);
			}
		}

		if (Best && BestGainPct > SpreadFloorPct)
		{
			Out += FString::Printf(TEXT("🟢 **`%s` is the exposure to shoot at.** It moves the specimen to ")
				TEXT("%.2f (%+.2f from the reference) and raises the spread from %.2f to **%.2f (%+.1f %%)**, ")
				TEXT("against a control that repeated the reference to within %.1f %% on that same column: ")
				TEXT("the gain is %.1f x the run's own repeatability. %.2f %% of the subject is saturated ")
				TEXT("there, and the frame costs %.2f ms against the reference's %.2f. %d of the candidates ")
				TEXT("moved the image at all.\n\n"),
				*Best->Label, Best->Stats.SubjectMean, BestMove, BaseSpread, Best->Stats.SubjectStdDev,
				BestGainPct, SpreadDriftPct, SpreadFloorPct > KINDA_SMALL_NUMBER ? BestGainPct / SpreadFloorPct : 0.f,
				Best->Stats.SaturatedPct, Best->Frame, S.Cells.Num() > 0 ? S.Cells[0].Frame : 0.f, Movers);
		}
		else if (Best)
		{
			Out += FString::Printf(TEXT("🟡 **No bias in the swept range beats the reference: the frame the ")
				TEXT("figures already carry stays.** The best cell that still holds a picture is `%s` ")
				TEXT("(luma %.2f, spread %.2f, **%+.1f %%** against the reference's %.2f), and that is ")
				TEXT("inside -- or below -- the %.1f %% this run repeats itself to on the spread column. ")
				TEXT("%d of the candidates moved the image; none of them bought relief with it.\n\n"),
				*Best->Label, Best->Stats.SubjectMean, Best->Stats.SubjectStdDev, BestGainPct, BaseSpread,
				SpreadFloorPct, Movers);
		}
		else if (Collapsed)
		{
			Out += FString::Printf(TEXT("🟡 **The exposure lever works, and every setting tried overshoots.** ")
				TEXT("`%s` took the specimen from %.2f to %.2f with spread %.2f -- not a darker frame but an ")
				TEXT("empty one -- while no candidate landed anywhere usable in between. The pass is applying ")
				TEXT("the exposure; the value is wrong, and what is missing is %s\n\n"),
				*Collapsed->Label, BaseLuma, Collapsed->Stats.SubjectMean, Collapsed->Stats.SubjectStdDev,
				// A bracket cannot prescribe itself. If THIS was the bracket and every cell in it
				// collapsed, the usable value is outside the range that was swept, and saying so is the
				// only advice left.
				bBracket
					? TEXT("a wider range: the usable value is outside the 0 to +11 EV swept here.")
					: TEXT("the bracket. `unrealvis.CtExposureBracket` sweeps it."));
		}
		else
		{
			// With the ranking above, "moved but held no picture and did not collapse" cannot occur:
			// every mover past 1 luma level is either collapsed or a Best candidate. What is left is a
			// run where nothing moved at all.
			Out += FString::Printf(TEXT("🔴 **No exposure knob reaches the renderer.** The largest move is %.2f ")
				TEXT("luma levels against a drift of %+.2f, so every candidate is inside the noise. The ")
				TEXT("remaining explanation is upstream of the post-process settings: with ")
				TEXT("`r.EyeAdaptationQuality 0` the pass that APPLIES exposure does not run, and a manual ")
				TEXT("exposure that is never applied is indistinguishable from one that is neutral. If the ")
				TEXT("eye-adaptation row also failed to move, the frame is not being exposed at all and the ")
				TEXT("brightness is coming from the material, not from the camera.\n\n"), LargestMove, Drift);
		}

		Out += RefEVLine;

		Out += FString::Printf(TEXT("Drift control: the last cell repeats the first exactly, and read %+.2f ")
			TEXT("luma (%.1f %% on the spread) against it. Rows at luma 0 or spread 0 are **collapsed**, ")
			TEXT("not dark: there is no picture left in them to read.\n"), Drift, SpreadDriftPct);

		return Out;
	}

	/**
	 * The pose sweep's report: yaw x section, one image per cell, and the columns a FIGURE is chosen on.
	 *
	 * It reads different columns from the lighting report on purpose. There the treatment is lux and the
	 * response is luma; here the treatment is where the camera stands and whether the specimen is cut,
	 * and the response is composition -- how much of the frame the specimen takes, where its centre
	 * lands, and how much spread there is inside its silhouette. Reusing the lighting verdict would
	 * grade a pose on a quantity nobody framing a figure cares about.
	 *
	 * THE PREDICTION, WRITTEN BEFORE THE RUN so the run can refuse it. The clip plane keeps x >
	 * PlaneCenter.x (BandDispatch parks it at a large negative x precisely so that s = WP.x -
	 * PlaneCenter.x stays positive everywhere), so the cut face looks toward -X and a camera has to be
	 * on the -X side to see it. In UE yaw 0 points along +X. So the cut face should be widest around
	 * yaw 0, edge-on near +/-90, and hidden at 180 -- where a cut cell and its intact control should
	 * become indistinguishable. If the numbers say otherwise, the sign convention above is wrong and
	 * everything written about the section this month is reading a mirror.
	 */
	FString CtBuildHeroReport(FCtSweepState& S)
	{
		FString Out;
		Out += FString::Printf(TEXT("# CT hero pose sweep: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		Out += TEXT("Camera yaw x clip plane at fixed lighting. The lighting sweeps of 4 Aug settled what the ")
			   TEXT("lamps are worth and left the other half of the figure untouched: every one of them ran from ")
			   TEXT("whatever pose the operator had, and none of them moved -- or recorded -- the section. This ")
			   TEXT("run varies exactly those two and holds the rig fixed.\n\n");

		Out += TEXT("**Why the section is the axis and not a detail.** The 16 key directions of §N.14-15 moved ")
			   TEXT("the CUT FACE and left the cylinder wall flat: the wall is a dense stack of slice edges and ")
			   TEXT("the sub-pixel average sweeps the hemisphere, so it takes no directional shading at any ")
			   TEXT("angle. A frame with the plane parked therefore contains no surface that can be modelled by ")
			   TEXT("light. The intact cells below are in as the control that says so, not as candidates.\n\n");

		Out += FString::Printf(TEXT("**%d frames per cell after settle; fill %.2f, pitch %.0f deg held across the run.** ")
			TEXT("The world held %d light(s), %.1f lux at the start.\n\n"),
			S.SampleFrames, S.Cells.Num() > 0 ? S.Cells[0].Fill : 0.f,
			S.Cells.Num() > 0 ? S.Cells[0].PosePitch : 0.f, S.LightsAtStart, S.LuxAtStart);

		Out += FString::Printf(TEXT("State when this run started:\n\n```\n%s%s```\n\n"), *S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("**The mask is rebuilt per cell here**, unlike every other sweep in this file: the subject ")
			   TEXT("moves, so cell 1's mask would land on backdrop by cell 2. `fill` and `centre` come from ")
			   TEXT("that mask. `silhouette sd` is scored over the mask's bounding rectangle FILLED, which is ")
			   TEXT("the only column that can see a dark cut face -- a black face falls below the luma-150 ")
			   TEXT("threshold and is invisible to `subject sd` by construction.\n\n");

		Out += TEXT("| cell | yaw | section | plane x | fill % | centre | subject luma | subject sd | ")
			   TEXT("**silhouette sd** | saturated | frame ms | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FCtCell& Cell : S.Cells)
		{
			Out += FString::Printf(TEXT("| %s%s | %.0f | %s | %s | %.1f | (%.2f, %.2f) | %.2f | %.2f | **%.2f** | %.2f %% | %.2f | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.PoseYaw,
				Cell.bPlaneOff ? TEXT("intact") : TEXT("cut"),
				Cell.bPlaneOff ? TEXT("--") : *FString::Printf(TEXT("%.0f"), Cell.PlaneX),
				Cell.Stats.FillPct, Cell.Stats.CentreX, Cell.Stats.CentreY,
				Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev, Cell.Stats.BoxStdDev,
				Cell.Stats.SaturatedPct, Cell.Frame, *Cell.ShotFile);
		}

		// THE VERDICT, computed. Two questions, and the second is the one that decides whether the axis
		// was worth sweeping at all: does cutting change the picture, and where is the change largest.
		const FCtCell* BestCut = nullptr;
		const FCtCell* BestIntact = nullptr;
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl || !Cell.Stats.bValid) { continue; }
			const FCtCell*& Best = Cell.bPlaneOff ? BestIntact : BestCut;
			if (!Best || Cell.Stats.BoxStdDev > Best->Stats.BoxStdDev) { Best = &Cell; }
		}

		Out += TEXT("\n**Verdict.** ");
		if (BestCut && BestIntact)
		{
			const float Delta = BestIntact->Stats.BoxStdDev > KINDA_SMALL_NUMBER
				? BestCut->Stats.BoxStdDev / BestIntact->Stats.BoxStdDev : 0.f;
			Out += FString::Printf(TEXT("The widest silhouette spread is **%s at yaw %.0f, sd %.2f**; the best ")
				TEXT("intact cell reads %.2f (%s at yaw %.0f). Ratio **%.2fx**. "),
				*BestCut->Label, BestCut->PoseYaw, BestCut->Stats.BoxStdDev,
				BestIntact->Stats.BoxStdDev, *BestIntact->Label, BestIntact->PoseYaw, Delta);
			Out += Delta > 1.2f
				? TEXT("The section earns its place in the figure: the cut frame carries variation the intact ")
				  TEXT("one does not, which is the modelling the wall alone cannot provide.\n")
				: TEXT("**The section does not change the picture at this pose.** Either the plane is not ")
				  TEXT("cutting where the camera can see it, or the cut face is being lit as flatly as the ")
				  TEXT("wall. Read the images before reading anything else into this table.\n");
		}
		else
		{
			Out += TEXT("Not enough scored cells to compare a cut against an intact frame.\n");
		}

		Out += TEXT("\n**A pose is not chosen from this table alone.** The columns rule OUT the frames that ")
			   TEXT("cannot work -- a fill far from the requested fraction, a centre off (0.50, 0.50), a ")
			   TEXT("saturated subject, a silhouette as flat as the intact control. Among what survives, the ")
			   TEXT("choice is the operator's and belongs in the caption.\n\n");

		Out += TEXT("**To reproduce any row**, with the CT dataset loaded and `unrealvis.Preset hero` applied:\n\n```\n");
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl) { continue; }
			Out += Cell.bPlaneOff
				? FString(TEXT("unrealvis.CtPlane off\n"))
				: FString::Printf(TEXT("unrealvis.CtPlane %.1f\n"), Cell.PlaneX);
			Out += FString::Printf(TEXT("unrealvis.FrameDataset %.3f %.1f %.1f    ; %s\n"),
				Cell.Fill, Cell.PosePitch, Cell.PoseYaw, *Cell.Label);
		}
		Out += TEXT("```\n\n");

		Out += FString::Printf(TEXT("*(luma out of 255 on a %d x %d frame. Images in Saved/Screenshots/UnrealVis, ")
			TEXT("which is gitignored: a keeper has to be copied into `paper/new/figs/` to survive.)*\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0);

		return Out;
	}

	/**
	 * The defect case's report: cut depth x band, and the column that says what the band did.
	 *
	 * THE CONSTRAINT THIS RUN HAS TO FACE RATHER THAN HIDE. §P measured the band enriched in pores by
	 * 2.49x -- against the outer wall. It also measured that the low band holds **85.7 % of all
	 * surface**. Those two are both true and they pull opposite ways for a FIGURE: an enrichment is a
	 * statement about a ratio, and a picture shows absolutes. Turning the low band on and expecting the
	 * defects to light up alone is the reading the numbers do not support, and the `changed %` column
	 * exists to make that visible instead of arguable -- a band that repaints most of the surface will
	 * say so in that column, in the same table as the image it produced.
	 *
	 * Which is why the cut depth is the other axis. Pores are interior; the plane is what puts them in
	 * frame at all. The band's job in this figure is to say WHICH of the holes on the cut face are the
	 * ones §P is about -- not to find them.
	 */
	FString CtBuildDefectReport(FCtSweepState& S)
	{
		FString Out;
		Out += FString::Printf(TEXT("# CT defect case: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		Out += TEXT("Cut depth x band, at one pose, lighting untouched. The first cell is the reference: ")
			   TEXT("cut, no band. Every other cell is differenced against it pixel by pixel, and that ")
			   TEXT("difference is the only column that answers what the band did to the picture -- luma and ")
			   TEXT("spread cannot, because a band that repaints 85 % of the surface and one that repaints ")
			   TEXT("5 % can land on the same mean.\n\n");

		Out += TEXT("**What the numbers already say, before this run.** §P: the low band is enriched in pore ")
			   TEXT("surface **2.49x** against the outer wall, and it holds **85.7 % of all surface**. Both ")
			   TEXT("are true. An enrichment is a ratio; a figure shows absolutes. So the honest claim this ")
			   TEXT("figure can carry is *which* holes on the cut face are the ones the band is about -- not ")
			   TEXT("that the band finds them.\n\n");

		Out += FString::Printf(TEXT("**%d frames per cell after settle; fill %.2f, pitch %.0f, yaw %.0f held ")
			TEXT("across the run.** The world held %d light(s), %.1f lux.\n\n"),
			S.SampleFrames, S.Cells.Num() > 0 ? S.Cells[0].Fill : 0.f,
			S.Cells.Num() > 0 ? S.Cells[0].PosePitch : 0.f, S.Cells.Num() > 0 ? S.Cells[0].PoseYaw : 0.f,
			S.LightsAtStart, S.LuxAtStart);

		Out += FString::Printf(TEXT("State at the start:\n\n```\n%s%s```\n\n"), *S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("`projected` is the dataset bounds through the render's own projection, **not** a ")
			   TEXT("brightness threshold: the pose sweep of 5 Aug measured composition from the luma-150 ")
			   TEXT("mask and its repeat cell read 1.0 % against 3.8 % at identical framing (§Q.4). An ")
			   TEXT("interior view is dark by construction, so that mask would have failed here worst of all.\n\n");

		Out += TEXT("| cell | cut | plane x | band | isolate | **changed %** | projected w x h | centre | ")
			   TEXT("subject luma | subject sd | frame ms | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FCtCell& Cell : S.Cells)
		{
			const FString BandText = Cell.bBandClear
				? FString(TEXT("--"))
				: FString::Printf(TEXT("%.2f-%.2f"), Cell.BandLo, Cell.BandHi);

			Out += FString::Printf(TEXT("| %s%s | %.0f %% | %s | %s | %s | %s | %.0f x %.0f %% | (%.2f, %.2f) | %.2f | %.2f | %.2f | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.PlaneFraction * 100.f,
				Cell.bPlaneOff ? TEXT("--") : *FString::Printf(TEXT("%.0f"), Cell.PlaneX),
				*BandText,
				Cell.bBandClear ? TEXT("--") : (Cell.bBandIsolate ? TEXT("**on**") : TEXT("off")),
				Cell.ChangedPct < 0.f ? TEXT("*reference*") : *FString::Printf(TEXT("**%.1f**"), Cell.ChangedPct),
				Cell.Proj.WidthFrac * 100.f, Cell.Proj.HeightFrac * 100.f,
				Cell.Proj.CentreX, Cell.Proj.CentreY,
				Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev, Cell.Frame, *Cell.ShotFile);
		}

		// THE VERDICT: how much of the picture the band claims, said in the units the constraint is in.
		const FCtCell* Highlight = nullptr;
		const FCtCell* Isolate = nullptr;
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl || Cell.bBandClear || Cell.ChangedPct < 0.f) { continue; }
			const FCtCell*& Slot = Cell.bBandIsolate ? Isolate : Highlight;
			if (!Slot) { Slot = &Cell; }
		}

		Out += TEXT("\n**Verdict.** ");
		if (Highlight)
		{
			Out += FString::Printf(TEXT("Highlighting the low band repaints **%.1f %%** of the subject. "),
				Highlight->ChangedPct);
			Out += Highlight->ChangedPct > 60.f
				? TEXT("That is most of the picture, which is §P's 85.7 % arriving as pixels: the caption ")
				  TEXT("must say the band is an enrichment, not a selection, or the figure claims something ")
				  TEXT("the measurement does not support. ")
				: TEXT("Well under the 85.7 % of surface the band holds, so on THIS cut face the band is ")
				  TEXT("more selective than the volume-wide figure suggests -- worth saying, with the cut ")
				  TEXT("named, because it is a property of this section and not of the band. ");
		}
		if (Isolate)
		{
			Out += FString::Printf(TEXT("Isolating changes **%.1f %%**. "), Isolate->ChangedPct);
		}
		if (!Highlight && !Isolate)
		{
			Out += TEXT("No band cell was scored against the reference.");
		}
		Out += TEXT("\n\n");

		Out += TEXT("⚠️ **The caption of this figure does not cite the -4.99 % frame-time delta.** Isolating ")
			   TEXT("costs 0.37 ms on 7.0 and is reported in §A5.1 as a side effect, not a lever; putting a ")
			   TEXT("saving in the caption of an expert view is the species of claim the paper criticises ")
			   TEXT("elsewhere.\n\n");

		Out += TEXT("**To reproduce any row**, with the CT dataset loaded and `unrealvis.Preset hero` applied:\n\n```\n");
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl) { continue; }
			Out += Cell.bPlaneOff
				? FString(TEXT("unrealvis.CtPlane off\n"))
				: FString::Printf(TEXT("unrealvis.CtPlane %.1f\n"), Cell.PlaneX);
			Out += Cell.bBandClear
				? FString(TEXT("unrealvis.BandClear\n"))
				: FString::Printf(TEXT("unrealvis.Band %.4f %.4f 0 %d 0 grad %.2f\n"),
					Cell.BandLo, Cell.BandHi, Cell.bBandIsolate ? 1 : 0, Cell.BandHighlight);
			Out += FString::Printf(TEXT("unrealvis.FrameDataset %.3f %.1f %.1f    ; %s\n"),
				Cell.Fill, Cell.PosePitch, Cell.PoseYaw, *Cell.Label);
		}
		Out += TEXT("```\n\n");

		Out += FString::Printf(TEXT("*(luma out of 255 on a %d x %d frame; `changed %%` counts subject pixels ")
			TEXT("differing from the reference by more than 8 luma levels, over the UNION of the two frames' ")
			TEXT("subjects so that hidden surface counts as changed. Images in Saved/Screenshots/UnrealVis, ")
			TEXT("which is gitignored: a keeper has to be copied into `paper/new/figs/`.)*\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0);

		return Out;
	}

	/**
	 * The pore sweep's report: which mirror combination put the target in frame, if any did.
	 *
	 * The whole run is a disambiguation, so the report is written to be readable as one: eight
	 * candidates, one control, and a column that separates them. `dark delta` is the median block
	 * minus the darkest block, in luma levels -- a hole in view raises it, ordinary material does not,
	 * and the centre control says what "does not" reads as on this specimen.
	 *
	 * A NULL RESULT HERE IS A RESULT. If no flip beats the control, either the mesh is not mirrored in
	 * any of the eight ways (the fractions are simply wrong, e.g. the crop offset), or a 16-voxel hole
	 * does not survive this render at this magnification. Those are different problems and the table
	 * cannot tell them apart on its own -- which is why the images are the deliverable and this is the
	 * index to them.
	 */
	FString CtBuildPoreReport(FCtSweepState& S)
	{
		FString Out;
		Out += FString::Printf(TEXT("# CT pore aim: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		Out += TEXT("Eight mirror combinations of one target, plus a control aimed at the centre of the ")
			   TEXT("specimen, all at the same magnification and supersampled to 200 %.\n\n");

		Out += TEXT("**Why a disambiguation run exists at all.** The defect figure cannot be made by ")
			   TEXT("colouring -- the low band holds 85.7 % of the surface and paints the whole cut face ")
			   TEXT("(§P, and the run of 14:23 as an image) -- so it has to be aimed at a defect. The ")
			   TEXT("volume knows where they are; the engine knows where the mesh is; nothing in the repo ")
			   TEXT("records whether the glTF import mirrored an axis. A wrong guess frames ordinary ")
			   TEXT("material, which looks exactly like a correct guess that found nothing.\n\n");

		Out += TEXT("**Why supersampled.** This surface is a dense stack of slice edges (§N) and its ")
			   TEXT("per-pixel speckle is larger than the feature: the 1x captures of 14:23 are a wall of ")
			   TEXT("grain while the HighResShot 2 of the hero figure is clean. A sweep whose images do ")
			   TEXT("not look like the figure cannot be used to choose one.\n\n");

		if (S.Cells.Num() > 0)
		{
			Out += FString::Printf(TEXT("**Target (%.4f, %.4f, %.4f)** of the bounding box in mesh order, ")
				TEXT("region %.1f %% of the longest axis, %d frames per cell.\n\n"),
				S.Cells[0].AimFraction.X, S.Cells[0].AimFraction.Y, S.Cells[0].AimFraction.Z,
				S.Cells[0].RegionFraction * 100.f, S.SampleFrames);
		}

		Out += FString::Printf(TEXT("State when this run started:\n\n```\n%s%s```\n\n"),
			*S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("| cell | aimed at (world) | **dark delta** | darkest block | fill % | ")
			   TEXT("subject luma | subject sd | frame ms | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FCtCell& Cell : S.Cells)
		{
			Out += FString::Printf(TEXT("| %s%s | (%.0f, %.0f, %.0f) | **%.2f** | (%.2f, %.2f) | %.1f | %.2f | %.2f | %.2f | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.AimWorld.X, Cell.AimWorld.Y, Cell.AimWorld.Z,
				Cell.Stats.BlockDarkDelta, Cell.Stats.BlockDarkX, Cell.Stats.BlockDarkY,
				Cell.Stats.FillPct, Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev,
				Cell.Frame, *Cell.ShotFile);
		}

		// The verdict compares every aimed cell against the control, which is the only cell known to
		// contain no target.
		const FCtCell* Control = nullptr;
		const FCtCell* Best = nullptr;
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl) { continue; }
			if (Cell.Tag == TEXT("centre_control")) { Control = &Cell; continue; }
			if (!Best || Cell.Stats.BlockDarkDelta > Best->Stats.BlockDarkDelta) { Best = &Cell; }
		}

		Out += TEXT("\n**Verdict.** ");
		if (Best && Control)
		{
			const float Margin = Best->Stats.BlockDarkDelta - Control->Stats.BlockDarkDelta;
			Out += FString::Printf(TEXT("The strongest candidate is **%s**, dark delta %.2f against the ")
				TEXT("control's %.2f -- a margin of **%.2f** luma levels. "),
				*Best->Label, Best->Stats.BlockDarkDelta, Control->Stats.BlockDarkDelta, Margin);

			Out += Margin > 10.f
				? TEXT("That is a localised dark neighbourhood the control does not have, so the mirror "
					   "convention is settled by this row and the target is in frame. **Record the flip "
					   "and stop asking.**\n")
				: TEXT("**No candidate stands clear of the control**, so this run has not found the "
					   "target. Two different causes, which this table cannot separate: the fractions may "
					   "be wrong (a crop offset, not a mirror), or a 16-voxel hole may not survive this "
					   "render at this magnification. Read the images: material with no hole and a hole "
					   "too small to resolve look different to an eye even when they score the same.\n");
		}
		else
		{
			Out += TEXT("Not enough scored cells to compare against the control.\n");
		}

		Out += TEXT("\n**To reproduce any row:**\n\n```\n");
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl) { continue; }
			Out += FString::Printf(TEXT("unrealvis.CtPoreSweep once 30 %.4f %.4f %.4f %.3f %.1f %.1f    ; %s\n"),
				Cell.AimFraction.X, Cell.AimFraction.Y, Cell.AimFraction.Z,
				Cell.RegionFraction, Cell.PosePitch, Cell.PoseYaw, *Cell.Label);
		}
		Out += TEXT("```\n\n");

		Out += FString::Printf(TEXT("*(luma out of 255 on a %d x %d frame, rendered at 200 %% screen ")
			TEXT("percentage. `dark delta` is the median 24-px block minus the darkest, over material ")
			TEXT("blocks only. Images in Saved/Screenshots/UnrealVis, which is gitignored.)*\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0);

		return Out;
	}

	FString CtBuildBandZoomReport(FCtSweepState& S)
	{
		FString Out;
		Out += FString::Printf(TEXT("# CT band at magnification: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));

		Out += TEXT("One aimed, sectioned, supersampled view. The camera, the cut and the lamps are held; ")
			   TEXT("the band is the only thing that varies. Every cell is differenced against the ")
			   TEXT("unbanded frame, per channel.\n\n");

		Out += TEXT("**Why the magnification is the experiment and not a preference.** At whole-specimen ")
			   TEXT("framing this mesh puts **33,575,752 Nanite vertices into 353,002 subject pixels -- 95 ")
			   TEXT("vertices per pixel** (measured 5 Aug on the b2b run). A per-vertex selection cannot ")
			   TEXT("draw a shape at that density: the low band holds 4.1 % of the surface at 2.45x pore ")
			   TEXT("enrichment (§P), so an average pixel carries ~4 banded vertices of which ~0.4 is pore ")
			   TEXT("wall, and the isolated frame measured as an image is dust -- 18,825 blobs, median 1 px, ")
			   TEXT("52 % singletons. About 10x linear zoom returns the mesh to ~1 vertex per pixel. ")
			   TEXT("Whether the band becomes contiguous there is what this run tests, and contiguity is ")
			   TEXT("counted offline by `scripts/ct_figure_forensics.py` -- the engine reports how much ")
			   TEXT("changed, not what shape it changed into.\n\n");

		Out += TEXT("**Both ends of the whisker are in this table on purpose.** §P: the low band is 2.45x ")
			   TEXT("enriched in pore wall and holds 4.1 % of the surface; the high band holds 3.4 % and is ")
			   TEXT("**0.0 %** pore wall. Same budget, opposite content -- which is the two-way claim ")
			   TEXT("stated as two pictures instead of as a sentence.\n\n");

		if (S.Cells.Num() > 0)
		{
			Out += FString::Printf(TEXT("**Aim (%.4f, %.4f, %.4f)** of the bounding box in mesh order, mirror ")
				TEXT("flip %d, region %.1f %% of the longest axis, pitch %.0f, yaw %.0f, %d frames per cell.\n\n"),
				S.Cells[0].AimFraction.X, S.Cells[0].AimFraction.Y, S.Cells[0].AimFraction.Z,
				S.Cells[0].AimFlip, S.Cells[0].RegionFraction * 100.f,
				S.Cells[0].PosePitch, S.Cells[0].PoseYaw, S.SampleFrames);
		}

		Out += FString::Printf(TEXT("State when this run started:\n\n```\n%s%s```\n\n"),
			*S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("The first cell is a **warm-up and is not in this table**: on the b2b run, a cell ")
			   TEXT("repeated at identical config gained 21,398 pixels from dark to bright and lost none, ")
			   TEXT("silhouette IoU 0.9936. Nanite geometry is still arriving while the first frame is ")
			   TEXT("captured, so whichever cell goes first is measured on less mesh than the rest -- and ")
			   TEXT("the first cell is the one every other is differenced against.\n\n");

		Out += TEXT("| cell | band | isolate | **changed %** | fill % | subject luma | subject sd | ")
			   TEXT("frame ms | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bWarmUp) { continue; }
			Out += FString::Printf(TEXT("| %s%s | %s | %s | %s | %.1f | %.2f | %.2f | %.2f | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.bBandClear ? TEXT("--") : *FString::Printf(TEXT("%.2f-%.2f"), Cell.BandLo, Cell.BandHi),
				Cell.bBandClear ? TEXT("--") : (Cell.bBandIsolate ? TEXT("**on**") : TEXT("off")),
				Cell.ChangedPct < 0.f ? TEXT("*reference*") : *FString::Printf(TEXT("**%.1f**"), Cell.ChangedPct),
				Cell.Stats.FillPct, Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev,
				Cell.Frame, *Cell.ShotFile);
		}

		// The two ends against each other, which is the only comparison this run exists to make.
		const FCtCell* Low = nullptr;
		const FCtCell* High = nullptr;
		const FCtCell* Drift = nullptr;
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl) { Drift = &Cell; continue; }
			if (Cell.bWarmUp || Cell.bBandClear || Cell.bBandIsolate) { continue; }
			if (Cell.BandLo < 0.5f && !Low) { Low = &Cell; }
			if (Cell.BandLo >= 0.5f && !High) { High = &Cell; }
		}

		Out += TEXT("\n**Verdict.** ");
		if (Low && High)
		{
			Out += FString::Printf(TEXT("Highlighting repaints **%.1f %%** of the subject on the low band ")
				TEXT("(%.2f-%.2f) and **%.1f %%** on the high one (%.2f-%.2f). "),
				Low->ChangedPct, Low->BandLo, Low->BandHi,
				High->ChangedPct, High->BandLo, High->BandHi);

			Out += TEXT("Those two shares are the budget; **what the budget bought is in the images and in ")
				   TEXT("the contiguity count, not here.** A share alone cannot distinguish a band that ")
				   TEXT("paints one region from a band that paints the same number of pixels one at a ")
				   TEXT("time, and that distinction is the entire question at this magnification.\n");
		}
		else
		{
			Out += TEXT("Both band ends were not scored, so there is nothing to compare.\n");
		}

		if (Drift && Drift->ChangedPct >= 0.f)
		{
			Out += FString::Printf(TEXT("\n**Drift control:** the unbanded frame, repeated last, differs from ")
				TEXT("its own first take by **%.1f %%**. Every number above is only readable against that ")
				TEXT("floor.%s\n"), Drift->ChangedPct,
				Drift->ChangedPct > 10.f
					? TEXT(" **It is not small**, so the warm-up cell did not absorb the whole of it and the "
						   "band shares in this table are upper bounds.")
					: TEXT(""));
		}

		Out += TEXT("\n**To reproduce any row**, with the CT dataset loaded, `unrealvis.Preset hero` applied ")
			   TEXT("and the clip plane where the header says:\n\n```\n");
		for (const FCtCell& Cell : S.Cells)
		{
			if (Cell.bDriftControl || Cell.bWarmUp) { continue; }
			Out += Cell.bBandClear
				? FString::Printf(TEXT("unrealvis.BandClear\n"))
				: FString::Printf(TEXT("unrealvis.Band %.4f %.4f 0 %d 0 grad %.2f\n"),
					Cell.BandLo, Cell.BandHi, Cell.bBandIsolate ? 1 : 0, Cell.BandHighlight);
			Out += FString::Printf(TEXT("unrealvis.CtBandZoom once 30 %.4f %.4f %.4f %d %.3f %.1f %.1f    ; %s\n"),
				Cell.AimFraction.X, Cell.AimFraction.Y, Cell.AimFraction.Z, Cell.AimFlip,
				Cell.RegionFraction, Cell.PosePitch, Cell.PoseYaw, *Cell.Label);
		}
		Out += TEXT("```\n\n");

		Out += FString::Printf(TEXT("*(luma out of 255 on a %d x %d frame, rendered at 200 %% screen ")
			TEXT("percentage. The subject is every pixel above luma %.0f -- set from the backdrop this run ")
			TEXT("actually has, not from the studio's 150, because an interior view is dark by construction ")
			TEXT("and a 150 threshold keeps only its brightest third. `changed %%` is a per-channel ")
			TEXT("difference over the union of the two frames' subjects. Images in Saved/Screenshots/")
			TEXT("UnrealVis, which is gitignored: a keeper has to be copied into `paper/new/figs/`.)*\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0, S.SubjectLuma);

		return Out;
	}

	FString CtBuildReport()
	{
		FCtSweepState& S = CtSweep();

		if (S.bBandZoom)
		{
			return CtBuildBandZoomReport(S);
		}

		if (S.bPoreSweep)
		{
			return CtBuildPoreReport(S);
		}

		if (S.bDefectSweep)
		{
			return CtBuildDefectReport(S);
		}

		if (S.bHeroSweep)
		{
			return CtBuildHeroReport(S);
		}

		if (S.bExposureProbe)
		{
			return CtBuildExposureReport(S);
		}

		FString Out;
		Out += FString::Printf(TEXT("# CT shading sweep: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
		Out += FString::Printf(TEXT("Sky dome x key-light scale on the micro-CT isosurface at one fixed pose, ")
			TEXT("with `EmissiveStrength` pinned at **%.2f** in every cell but the first.\n\n"), S.SweepEmissive);
		Out += TEXT("The question, after the run of 4 Aug 10:28 answered the previous one. The specimen is **not** ")
			   TEXT("unlit and the emissive is **not** what lights it: measured from that run's own images, at ")
			   TEXT("EmissiveStrength 0 the specimen still reads 213.05/255, and scaling the rig x1 -> x4 moved it ")
			   TEXT("by 0.00. Something four orders of magnitude louder than 64 lux is doing the lighting, and the ")
			   TEXT("hero pose runs with the sky RESTORED. A sky dome lights every facing at once: it has no ")
			   TEXT("direction, so it produces no dark side and no relief, at any intensity.\n\n");
		Out += TEXT("So the two factors below are the ones that can put volume back into the figure: whether the ")
			   TEXT("dome is suppressed, and whether the key light is loud enough to be the dominant source.\n\n");
		Out += FString::Printf(TEXT("**Pose: %s.** %d frames per cell after settle; the frame cap is removed for ")
			TEXT("the duration and the entry value of EmissiveStrength (%.3f) is restored at the end.\n\n"),
			*S.PoseName, S.SampleFrames, S.EntryEmissive);
		Out += FString::Printf(TEXT("At the start the world held **%d light(s), %.1f lux total**%s.\n\n"),
			S.LightsAtStart, S.LuxAtStart,
			S.bInstalledRig ? TEXT(", so this run installed the hero rig itself before sweeping") : TEXT(""));
		Out += FString::Printf(TEXT("State when this run started (this sweep moves neither, so both held ")
			TEXT("for every cell):\n\n```\n%s%s```\n\n"), *S.PlaneAtStart, *S.BandAtStart);

		Out += TEXT("Luma is Rec.709 on the displayed bytes, scored from **the same pixels that were written to ")
			   TEXT("the PNG** (`OnScreenshotCaptured`). The previous version read the viewport directly and got ")
			   TEXT("black frames: a whole column of zeros that looked like a measurement. The **mask is taken ")
			   TEXT("from the first cell and reused unchanged**, so every cell is scored on the same pixels -- ")
			   TEXT("including a cell that renders black, which a per-cell mask would have flattered.\n\n");

		Out += TEXT("| cell | emissive | rig | **lux in world** | sky | frame ms | subject luma | std dev | backdrop | saturated | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FCtCell& Cell : S.Cells)
		{
			Out += FString::Printf(TEXT("| %s%s | %.2f | x%.0f | **%.1f** | %s | %.2f | **%.2f** | %.2f | %.2f | %.2f %% | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.Emissive, Cell.LightScale, Cell.LuxApplied,
				Cell.bSuppressSky ? TEXT("off") : TEXT("up"), Cell.Frame,
				Cell.Stats.SubjectMean, Cell.Stats.SubjectStdDev, Cell.Stats.BackdropMean,
				Cell.Stats.SaturatedPct, *Cell.ShotFile);
		}
		Out += TEXT("\n**The lux column is the treatment, measured after it was applied.** A row whose lux ")
			   TEXT("rose while its luma did not is a surface refusing light; a row whose lux did not rise is ")
			   TEXT("a lever that never arrived, and the two are indistinguishable from the image alone.\n");
		Out += FString::Printf(TEXT("\n*(luma out of 255 over %d masked pixels of a %d x %d frame. Images in ")
			TEXT("Saved/Screenshots/UnrealVis.)*\n\n"),
			S.Cells.Num() > 0 ? S.Cells[0].Stats.MaskedPixels : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Width : 0,
			S.Cells.Num() > 0 ? S.Cells[0].Stats.Height : 0);

		// THE VERDICT, computed rather than left to the reader. Relief is READ OFF THE STANDARD DEVIATION:
		// a directional key light darkens the facings that turn away from it, which raises the spread of
		// the subject's luma. A dome cannot do that at any intensity, so the sky-off column is where the
		// number has to move if the diagnosis is right.
		const FCtCell* Reference = S.Cells.Num() > 0 ? &S.Cells[0] : nullptr;
		auto FindCell = [&S](bool bSuppressSky, float Scale) -> const FCtCell*
		{
			for (const FCtCell& Cell : S.Cells)
			{
				if (!Cell.bDriftControl && Cell.bSuppressSky == bSuppressSky
					&& FMath::IsNearlyEqual(Cell.LightScale, Scale))
				{
					return &Cell;
				}
			}
			return nullptr;
		};

		const FCtCell* SkyUpLoud = FindCell(false, 200.f);
		const FCtCell* SkyOffQuiet = FindCell(true, 1.f);
		const FCtCell* SkyOffLoud = FindCell(true, 200.f);

		// THE LEVER, AND THE RESPONSE, BEFORE ANY TALK OF RELIEF. Three runs were spent attributing to the
		// surface what belonged to a command that never fired, so the report answers in this order:
		// did the treatment vary -> did the image respond -> and only then, is there any modelling.
		if (Reference)
		{
			float MinLux = MAX_flt, MaxLux = 0.f;
			for (const FCtCell& Cell : S.Cells)
			{
				MinLux = FMath::Min(MinLux, Cell.LuxApplied);
				MaxLux = FMath::Max(MaxLux, Cell.LuxApplied);
			}

			Out += TEXT("## Verdict\n\n");
			if (MaxLux <= MinLux * 1.01f)
			{
				Out += FString::Printf(TEXT("🔴 **The lever never fired.** Every cell ran at %.1f lux however ")
					TEXT("much was requested, so this run says nothing about light. Look in the log for ")
					TEXT("`LEFT ALONE` before looking at the images.\n\n"), MaxLux);
			}
			else
			{
				// The relief number is only readable where the image has headroom. A saturated cell has a
				// spread near zero because everything is at 255, and reading that as "no modelling" would
				// invert the meaning of the very measurement that proves the light arrived.
				const FCtCell* BestReadable = nullptr;
				for (const FCtCell& Cell : S.Cells)
				{
					if (Cell.bDriftControl || Cell.Stats.SaturatedPct > 1.f)
					{
						continue;
					}
					if (!BestReadable || Cell.Stats.SubjectStdDev > BestReadable->Stats.SubjectStdDev)
					{
						BestReadable = &Cell;
					}
				}

				Out += FString::Printf(TEXT("**The lever fired and the surface responded.** Lux ranged %.1f -> ")
					TEXT("%.1f across the cells. This settles the question three runs could not: the CT ")
					TEXT("isosurface **does** take directional light -- what was inert was the command.\n\n"),
					MinLux, MaxLux);

				if (BestReadable)
				{
					Out += FString::Printf(TEXT("**Best readable cell: `%s`** -- subject %.2f, spread **%.2f**, ")
						TEXT("%.2f %% saturated. Cells above it in lux are blown (a saturated subject has a ")
						TEXT("spread near zero because everything is at 255, which is not the same as flat).\n\n"),
						*BestReadable->Label, BestReadable->Stats.SubjectMean,
						BestReadable->Stats.SubjectStdDev, BestReadable->Stats.SaturatedPct);

					if (BestReadable->Stats.SubjectMean > 200.f)
					{
						Out += TEXT("⚠️ And it still sits above 200/255, i.e. in the shoulder of the curve where ")
							   TEXT("contrast is compressed. The remaining lever is downward exposure, not more ")
							   TEXT("light: the specimen has to land mid-curve before a key can model it ")
							   TEXT("visibly.\n\n");
					}
				}
			}
		}

		if (Reference && SkyOffLoud)
		{
			const float RefSd = Reference->Stats.SubjectStdDev;
			const float BestSd = SkyOffLoud->Stats.SubjectStdDev;
			const float SdGain = RefSd > KINDA_SMALL_NUMBER ? BestSd / RefSd : 0.f;

			Out += FString::Printf(TEXT("Shipped configuration: subject %.2f, spread **%.2f**. Sky suppressed at ")
				TEXT("rig x200: subject %.2f, spread **%.2f** (x%.2f).\n\n"),
				Reference->Stats.SubjectMean, RefSd, SkyOffLoud->Stats.SubjectMean, BestSd, SdGain);

			// THE GUARD THAT WAS MISSING, and it let this report claim shading it had not shown (10:44).
			// A rise in spread between "dome up" and "dome down" is not evidence of modelling by itself:
			// suppressing the sky also removes the fog in FRONT of the specimen, and removing haze raises
			// contrast without a single photon landing differently on the surface. The claim only holds if
			// the KEY LIGHT is doing something, and that is a different comparison: within the dome-down
			// row, from x1 to x200. If the image does not move across 7.6 stops of key, whatever raised the
			// spread was not the key.
			const float RigResponse = (SkyOffQuiet && SkyOffQuiet->Stats.SubjectStdDev > KINDA_SMALL_NUMBER)
				? FMath::Abs(BestSd - SkyOffQuiet->Stats.SubjectStdDev) / SkyOffQuiet->Stats.SubjectStdDev
				: 0.f;
			const bool bLuxRose = SkyOffQuiet && SkyOffLoud->LuxApplied > SkyOffQuiet->LuxApplied * 1.5f;

			if (SdGain > 1.25f && RigResponse > 0.05f)
			{
				Out += TEXT("**The dome was the reason the specimen had no volume.** With it suppressed and a key ")
					   TEXT("light loud enough to be the dominant source, the subject's luma spreads out AND ")
					   TEXT("responds to the key: the facings that turn away from it are darker than the ones ")
					   TEXT("facing it, which is what shading *is*. The figure is unblocked from C++.\n\n");
				Out += TEXT("The taxonomy claim changes shape with it: the shading family is not empty by ")
					   TEXT("construction on this regime, it was empty **in the configuration the hero pose ")
					   TEXT("installed** -- a sky-lit object shot. That is a statement about the instantiation, ")
					   TEXT("and it has to be written as one.\n\n");
			}
			else if (SdGain > 1.25f)
			{
				Out += FString::Printf(TEXT("**The image changed, but not because of the lamps.** Suppressing the ")
					TEXT("dome raised the spread to %.2f (x%.2f), and yet across the whole key range the spread ")
					TEXT("moves by %.1f %% -- with the lux in the world going %.1f -> %.1f. Contrast that appears ")
					TEXT("when the sky goes away and then ignores 7.6 stops of key is **haze leaving the frame**, ")
					TEXT("not shading arriving on the surface.\n\n"),
					BestSd, SdGain, 100.f * RigResponse,
					SkyOffQuiet ? SkyOffQuiet->LuxApplied : 0.f, SkyOffLoud->LuxApplied);
				Out += bLuxRose
					? TEXT("The lux column rose, so the treatment did arrive and the surface is refusing it. Put ")
					  TEXT("the control in the frame -- `unrealvis.CtProbe on` -- and re-run: a default-lit sphere ")
					  TEXT("under the same lamps either shades (and the specimen is the problem: normals, or what ")
					  TEXT("BaseColor is fed) or stays flat (and the lighting path is).\n\n")
					: TEXT("⚠️ And the lux column did NOT rise, so the scale never reached the lamps: this run ")
					  TEXT("cannot say anything about what the key light does, because the key light was never ")
					  TEXT("turned up. Fix the lever before reading the images.\n\n");
			}
			else if (SkyOffLoud->Stats.SubjectMean < 2.f)
			{
				Out += TEXT("**Nothing lights it but the dome.** With the sky suppressed the specimen goes black ")
					   TEXT("even at rig x200, so the lamps reach it not at all -- which points at the mesh's ")
					   TEXT("normals or at what BaseColor is fed, both asset-side.\n\n");
			}
			else
			{
				Out += FString::Printf(TEXT("**The surface takes light but does not model.** It is neither black ")
					TEXT("nor more contrasted (%.2f vs %.2f of spread): the lamps land on it without producing a ")
					TEXT("dark side. The next suspect is the mesh's vertex normals -- a marching-cubes surface ")
					TEXT("exported without them, or imported with them recomputed flat, lights uniformly and looks ")
					TEXT("exactly like this.\n\n"), BestSd, RefSd);
			}

			if (SkyUpLoud && SkyOffQuiet)
			{
				Out += FString::Printf(TEXT("The two factors, separated: at rig x200 with the dome still up the ")
					TEXT("spread is %.2f, and with the dome down at rig x1 it is %.2f. Whichever of the two is ")
					TEXT("near the shipped %.2f is the factor that was NOT the problem.\n\n"),
					SkyUpLoud->Stats.SubjectStdDev, SkyOffQuiet->Stats.SubjectStdDev, RefSd);
			}
		}

		// DRIFT. Without it, a difference between the first and last cell is indistinguishable from the
		// scene warming up underneath the sweep.
		if (S.Cells.Num() > 1 && S.Cells.Last().bDriftControl && Reference && Reference->Frame > KINDA_SMALL_NUMBER)
		{
			const FCtCell& Repeat = S.Cells.Last();
			const float DriftPct = 100.f * FMath::Abs(Repeat.Frame - Reference->Frame) / Reference->Frame;
			const float LumaDrift = FMath::Abs(Repeat.Stats.SubjectMean - Reference->Stats.SubjectMean);

			Out += FString::Printf(TEXT("**Drift.** The first cell re-measured at the end: %.2f -> %.2f ms ")
				TEXT("(%.1f %%), subject luma %.2f -> %.2f (%.2f levels). "),
				Reference->Frame, Repeat.Frame, DriftPct,
				Reference->Stats.SubjectMean, Repeat.Stats.SubjectMean, LumaDrift);
			Out += (DriftPct > UnrealVisMeasure::NoiseThresholdPct)
				? FString::Printf(TEXT("Above the %.1f %% run-to-run threshold of §C.2: read the frame column as ")
					TEXT("indicative and re-measure anything that matters with `unrealvis.MeasureAB`.\n\n"),
					UnrealVisMeasure::NoiseThresholdPct)
				: FString::Printf(TEXT("Below the %.1f %% threshold, so the frame column separates what it ")
					TEXT("appears to.\n\n"), UnrealVisMeasure::NoiseThresholdPct);

			// THE LUMA DRIFT NEEDS ITS OWN VERDICT, and its absence let a broken repeat pass. The ms
			// threshold said "below" while the repeat's luma sat 26 levels off the opening cell (15:48):
			// the sweep restores lamp INTENSITY by role tag and not where the key POINTS, so the closing
			// cell was lit from the last swept angle. Two different sentences, because they are two
			// different questions: one asks whether the machine was steady, the other whether the repeat
			// measured the same world at all.
			if (LumaDrift > 5.f)
			{
				Out += FString::Printf(TEXT("🔴 **The repeat is %.2f luma levels off the opening cell**, which is ")
					TEXT("too much to be drift: at this scale it means the closing cell did not measure the ")
					TEXT("same configuration. On a key sweep the usual cause is the lamp's ROTATION -- ")
					TEXT("restoring intensities by role tag does not put the key back where it pointed. ")
					TEXT("Treat the luma column as comparable WITHIN the sweep and not against anything ")
					TEXT("outside it.\n\n"), LumaDrift);
			}
			else
			{
				Out += FString::Printf(TEXT("The repeat lands %.2f luma levels from the opening cell, so the luma ")
					TEXT("column is comparable end to end.\n\n"), LumaDrift);
			}
		}

		Out += TEXT("## How to read the images\n\n");
		Out += TEXT("- **Across a sky row** (same dome, rising rig): where the lamps stop being inaudible. If ")
			   TEXT("nothing changes from x1 to x200 with the dome up, the dome is louder than 3,200 lux and the ")
			   TEXT("rig was never a lever in that configuration.\n");
		Out += TEXT("- **Down a rig column** (same lamps, dome on then off): whether the dome was the flattener. ")
			   TEXT("This is the pair the diagnosis turns on.\n");
		Out += TEXT("- The backdrop column is the control that lives inside the same frame: suppressing the sky ")
			   TEXT("takes the gradient away, so a backdrop that does NOT change is a cell whose treatment never ")
			   TEXT("arrived.\n");
		Out += TEXT("- ⚠️ A cell that reads well and shows a black backdrop is a trade, not a win: the studio shot ")
			   TEXT("has relief and no sky, the sky shot has a gradient and no relief. Which one the figure wants ")
			   TEXT("is a caption decision, and the honest version says which was used.\n\n");
		Out += TEXT("⚠️ Shading modulates the luminance of a colormap that encodes measured intensity. Viridis ")
			   TEXT("carries its scalar in luminance, so a shaded figure is read by hue and the caption has to ")
			   TEXT("say the shading term is present. That is a statement about the figure, not a defect.\n");

		return Out;
	}

	void CtEndSweep(const TCHAR* Reason)
	{
		FCtSweepState& S = CtSweep();
		UWorld* World = S.World.Get();

		if (S.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(S.Ticker);
			S.Ticker.Reset();
		}

		// Unbound on every exit path, aborts included: a handler left bound would score the operator's
		// next manual screenshot into a sweep that is no longer running.
		if (S.ScreenshotHandle.IsValid() && GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->OnScreenshotCaptured().Remove(S.ScreenshotHandle);
			S.ScreenshotHandle.Reset();
		}

		if (S.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(S.SavedMaxFPS, ECVF_SetByConsole);
			}
			S.bSavedMaxFPSValid = false;
		}

		// Screen percentage back before anything else can inherit it. A viewport left at 200 % makes
		// every later frame-time in the session ~4x the pixels, and nothing on screen would say why.
		if (S.bSavedScreenPercentageValid)
		{
			if (IConsoleVariable* Percent = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
			{
				Percent->Set(S.SavedScreenPercentage, ECVF_SetByConsole);
			}
			S.bSavedScreenPercentageValid = false;
		}

		// Restore what the operator was looking at. A sweep that ends on its last cell silently redefines
		// what "the current look" is, and the next figure inherits it without anybody deciding.
		if (S.bEntryValid && World)
		{
			CtApplyEmissive(World, S.EntryEmissive);

			// Rotation BEFORE intensity: the scale command identifies lamps by role tag and does not care
			// where they point, so putting the key back has to be done here or not at all.
			if (S.bEntryKeyValid)
			{
				for (TActorIterator<ADirectionalLight> It(World); It; ++It)
				{
					if (It->Tags.Contains(FName(TEXT("Key"))))
					{
						It->SetActorRotation(S.EntryKeyRotation);
						if (UDirectionalLightComponent* Comp = Cast<UDirectionalLightComponent>(It->GetLightComponent()))
						{
							Comp->MarkRenderStateDirty();
						}
					}
				}
			}

			// NOT AFTER A POSE SWEEP. That run never touches a lamp, and the scale command restores every
			// tagged lamp from the AUTHORED table -- so "restoring" it would overwrite a key the operator
			// had aimed by hand with unrealvis.CtKeyOnly, exactly the way the run of 12:31 was destroyed
			// by a cell that was supposed to leave the lighting alone. Undoing something you did not do
			// is not a restore.
			// NOR AFTER A BAND ZOOM, for the same reason and it was missed when that sweep was added: every
			// one of its cells carries bLeaveLightsAlone, so ending it by restoring the authored table
			// undoes lighting the run never touched -- the exact contradiction this guard exists to stop.
			if (!S.bHeroSweep && !S.bDefectSweep && !S.bBandZoom)
			{
				CtSetLightScale(World, 1.f);
				CtSetSkySuppressed(World, !S.bEntrySkyVisible);
			}
		}

		// The camera, the section and the band are left where the last cell put them -- which is cell 1's
		// configuration, because the last cell IS the repeat of cell 1. Said out loud because a sweep
		// that silently redefines "the current view" is how the next figure inherits a pose nobody chose.
		if ((S.bHeroSweep || S.bDefectSweep) && World)
		{
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade] the view%s is left on the repeat cell (%s). "
				"The report lists the commands that reproduce any other row."),
				S.bDefectSweep ? TEXT(", the section and the band are") : TEXT(" and the section are"),
				S.Cells.Num() > 0 ? *S.Cells[0].Label : TEXT("unknown"));
		}

		if (S.Cells.Num() > 0 && S.Cells[0].FramesSampled > 0)
		{
			const FString Report = CtBuildReport();
			const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("../data/numbers"));
			const FString Path = FPaths::Combine(Dir, FString::Printf(TEXT("%s_%s_%s.md"),
				S.bBandZoom ? TEXT("ctzoom") : (S.bPoreSweep ? TEXT("ctpore") : (S.bDefectSweep ? TEXT("ctdefect") : (S.bHeroSweep ? TEXT("cthero") : TEXT("ctshade")))),
				*S.RunLabel, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));

			if (FFileHelper::SaveStringToFile(Report, *Path, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade] report written: %s"), *Path);
			}
			UE_LOG(LogTemp, Display, TEXT("\n%s"), *Report);
		}

		S.Phase = ECtPhase::Idle;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade] %s"), Reason);
	}

	bool CtTickSweep(float DeltaSeconds)
	{
		FCtSweepState& S = CtSweep();
		UWorld* World = S.World.Get();

		if (!World || S.Phase == ECtPhase::Idle)
		{
			CtEndSweep(TEXT("aborted: the world went away."));
			return false;
		}

		switch (S.Phase)
		{
		case ECtPhase::Apply:
		{
			if (!S.Cells.IsValidIndex(S.Cursor))
			{
				CtEndSweep(TEXT("done."));
				return false;
			}

			FCtCell& Cell = S.Cells[S.Cursor];
			Cell.SlotsTouched = CtApplyEmissive(World, Cell.Emissive);

			// Before the lamps are touched, so the scale command can then set intensities on a key that
			// is already aimed where the opening cell had it.
			if (Cell.bRestoreKeyRotation && S.bEntryKeyValid)
			{
				for (TActorIterator<ADirectionalLight> It(World); It; ++It)
				{
					if (It->Tags.Contains(FName(TEXT("Key"))))
					{
						It->SetActorRotation(S.EntryKeyRotation);
						if (UDirectionalLightComponent* Comp = Cast<UDirectionalLightComponent>(It->GetLightComponent()))
						{
							Comp->MarkRenderStateDirty();
						}
					}
				}
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   key put back to the entry rotation "
					"(%.0f, %.0f, %.0f) so this repeat measures the same world as cell 1"),
					S.EntryKeyRotation.Pitch, S.EntryKeyRotation.Yaw, S.EntryKeyRotation.Roll);
			}

			if (Cell.bKeyOnly)
			{
				const FString KeyReport = CtKeyOnly(World, Cell.KeyPitch, Cell.KeyYaw, Cell.KeyLux);
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %s"), *KeyReport);
			}
			else if (Cell.CameraISO <= 0.f && !Cell.bLeaveLightsAlone)
			{
				// NOT in an ISO cell, and the run of 12:31 is why. That sweep set the key by hand with
				// unrealvis.CtKeyOnly -- one lamp, three silenced -- and the first cell called the scale
				// command, which restores every tagged lamp from the authored table and put all four back.
				// The lighting under test was destroyed by the cell that was supposed to leave it alone.
				CtSetLightScale(World, Cell.LightScale);
			}
			if (Cell.CameraISO > 0.f && GEngine)
			{
				FOutputDeviceNull Null;
				GEngine->Exec(World, *FString::Printf(TEXT("unrealvis.ExposureISO %.0f"), Cell.CameraISO), Null);
			}
			if (!Cell.ExtraCommands.IsEmpty() && GEngine)
			{
				TArray<FString> Commands;
				Cell.ExtraCommands.ParseIntoArray(Commands, TEXT("|"), /*CullEmpty=*/true);
				for (const FString& Command : Commands)
				{
					FStringOutputDevice Captured;
					GEngine->Exec(World, *Command.TrimStartAndEnd(), Captured);
					UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %s -> %s"),
						*Command.TrimStartAndEnd(), *Captured.TrimStartAndEnd().Left(160));
				}
			}
			CtSetSkySuppressed(World, Cell.bSuppressSky);

			// THE SECTION, THEN THE POSE, and both through the commands that own them rather than by
			// reaching into the material and the pawn from here. One lever, one owner: the plane already
			// has `unrealvis.CtPlane` (which captures its own baseline for `reset`), the framing already
			// has `unrealvis.FrameDataset`. A second writer for either is how the two disagree later.
			if (Cell.bSetPlane && GEngine)
			{
				FString Command = TEXT("unrealvis.CtPlane off");
				if (!Cell.bPlaneOff)
				{
					// The fraction is resolved against the specimen's own X extent, so a run is written in
					// units of the object and not of the level: "half way through" survives a moved actor,
					// an x in world units does not.
					const float MinX = S.bSurfaceBoundsValid ? (float)S.SurfaceBounds.Min.X : 0.f;
					const float MaxX = S.bSurfaceBoundsValid ? (float)S.SurfaceBounds.Max.X : 0.f;
					Cell.PlaneX = MinX + Cell.PlaneFraction * (MaxX - MinX);
					Command = FString::Printf(TEXT("unrealvis.CtPlane %.1f"), Cell.PlaneX);
				}

				FStringOutputDevice Captured;
				GEngine->Exec(World, *Command, Captured);
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %s -> %s"),
					*Command, *Captured.TrimStartAndEnd().Left(160));
			}

			// The band goes through its own command for the same reason the plane does: the panel drives
			// `unrealvis.Band`, so a figure driven any other way would stop exercising the code path the
			// paper describes -- the defect §A3 exists to remove.
			if (Cell.bSetBand && GEngine)
			{
				const FString Command = Cell.bBandClear
					? FString(TEXT("unrealvis.BandClear"))
					: FString::Printf(TEXT("unrealvis.Band %.4f %.4f 0 %d 0 grad %.2f"),
						Cell.BandLo, Cell.BandHi, Cell.bBandIsolate ? 1 : 0, Cell.BandHighlight);

				FStringOutputDevice Captured;
				GEngine->Exec(World, *Command, Captured);
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %s -> %s"),
					*Command, *Captured.TrimStartAndEnd().Left(200));
			}

			// Aiming REPLACES framing the whole dataset: they are two answers to the same question and
			// running both would leave the camera wherever the second one put it, silently.
			if (Cell.bAimAtFraction)
			{
				const bool bAimed = CtAimAtFraction(World, S.SurfaceBounds, Cell.AimFraction, Cell.AimFlip,
					Cell.RegionFraction, Cell.PosePitch, Cell.PoseYaw, Cell.AimWorld);

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   aim (%.4f, %.4f, %.4f) flip %d -> "
					"world (%.0f, %.0f, %.0f), region %.1f %% %s"),
					Cell.AimFraction.X, Cell.AimFraction.Y, Cell.AimFraction.Z, Cell.AimFlip,
					Cell.AimWorld.X, Cell.AimWorld.Y, Cell.AimWorld.Z, Cell.RegionFraction * 100.f,
					bAimed ? TEXT("") : TEXT("-- FAILED, the camera did not move"));
			}
			else if (Cell.bSetPose && GEngine)
			{
				const FString Command = FString::Printf(TEXT("unrealvis.FrameDataset %.3f %.1f %.1f"),
					Cell.Fill, Cell.PosePitch, Cell.PoseYaw);
				FStringOutputDevice Captured;
				GEngine->Exec(World, *Command, Captured);
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   %s -> %s"),
					*Command, *Captured.TrimStartAndEnd().Left(160));
			}

			// Surveyed AFTER applying, so the row carries what the world holds and not what was asked for.
			Cell.LuxApplied = CtSurveyLights(World, Cell.LightCount);

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade] cell %d/%d %s: emissive %.2f, rig x%.0f -> %.1f lux "
				"on %d light(s), sky %s, %d slot(s)"),
				S.Cursor + 1, S.Cells.Num(), *Cell.Label, Cell.Emissive, Cell.LightScale,
				Cell.LuxApplied, Cell.LightCount,
				Cell.bSuppressSky ? TEXT("suppressed") : TEXT("up"), Cell.SlotsTouched);

			CtBeginSettle();
			S.Phase = ECtPhase::Settle;
			break;
		}

		case ECtPhase::Settle:
			if (CtTickSettle(DeltaSeconds))
			{
				S.Cells[S.Cursor].bSettled = S.SettleFramesSpent < S.SettleCap;
				if (!S.Cells[S.Cursor].bSettled)
				{
					UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ctshade]   cell %d hit the settle cap "
						"(%d frames) without a plateau: sampling anyway, and the report says so."),
						S.Cursor + 1, S.SettleCap);
				}
				S.AccFrame.Reset(); S.AccGPU.Reset();
				S.FramesLeft = S.SampleFrames;
				S.Phase = ECtPhase::Sample;
			}
			break;

		case ECtPhase::Sample:
			S.AccFrame.Add(DeltaSeconds * 1000.f);
			S.AccGPU.Add(FPlatformTime::ToMilliseconds(GGPUFrameTime));

			if (--S.FramesLeft <= 0)
			{
				FCtCell& Cell = S.Cells[S.Cursor];
				Cell.FramesSampled = S.AccFrame.Num();
				Cell.Frame = CtMedian(S.AccFrame);
				Cell.GPU = CtMedian(S.AccGPU);

				// Projected framing is read HERE, one step before the capture is requested, so it
				// describes the same camera the image was taken from.
				if (S.bSurfaceBoundsValid)
				{
					Cell.Proj = CtProjectedFraming(World, S.SurfaceBounds);
				}

				// The capture is both the deliverable and the measurement: the handler scores the same
				// bytes that land in the PNG, so a cell's number and a cell's image cannot come from
				// different frames.
				const FString File = FString::Printf(TEXT("%s_%s_%s.png"),
					S.bBandZoom ? TEXT("ctzoom") : (S.bPoreSweep ? TEXT("ctpore") : (S.bDefectSweep ? TEXT("ctdefect") : (S.bHeroSweep ? TEXT("cthero") : TEXT("ctshade")))),
					*S.RunLabel, *CtCellTag(Cell));
				Cell.ShotFile = File;
				S.bShotScored = false;
				FScreenshotRequest::RequestScreenshot(
					FPaths::ConvertRelativePathToFull(CtShotDirectory() / File),
					/*bShowUI=*/false, /*bAddFilenameSuffix=*/false);

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ctshade]   frame %.2f ms -> %s"), Cell.Frame, *File);

				S.FramesLeft = CtFramesAfterCapture;
				S.Phase = ECtPhase::Capture;
			}
			break;

		case ECtPhase::Capture:
			// Waits for the capture to be SCORED, not merely requested. The frame budget is a ceiling,
			// not a schedule: if it runs out without a score the cell says so in the table rather than
			// carrying the previous cell's numbers forward under a new label.
			if (--S.FramesLeft <= 0 || S.bShotScored)
			{
				if (!S.bShotScored)
				{
					UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ctshade]   capture not scored within %d frames -- "
						"the luma columns of this cell are empty."), CtFramesAfterCapture);
				}
				++S.Cursor;
				S.Phase = ECtPhase::Apply;
			}
			break;

		default:
			CtEndSweep(TEXT("done."));
			return false;
		}

		return true;
	}

	/** One candidate: the tag its capture is filed under, the name it goes into the table under, and
	 *  the command(s) that ARE the candidate. Empty commands means the neutral state alone. */
	struct FCtKnob { const TCHAR* Tag; const TCHAR* Label; const TCHAR* Commands; };

	/**
	 * Start an exposure run: N cells on one frame, lamps untouched, one candidate per cell.
	 *
	 * Shared by the probe (which knobs reach the renderer at all) and the bracket (having found the
	 * one that does, where is its usable window). Both ask the same question of the same machinery and
	 * differ only in the table, and duplicating the setup is how the two would drift apart.
	 */
	void CtStartExposureRun(UWorld* World, FOutputDevice& Ar, const TArray<FString>& Args,
		const TCHAR* Mode, const TCHAR* DefaultLabel, const FCtKnob* Knobs, int32 NumKnobs)
	{
		FCtSweepState& S = CtSweep();
		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}

		// THE GATE WAS A REGIME GATE, AND IT IS THE DEFECT A3 NAMES. Exposure is a post-process lever: it
		// belongs to the frame, not to the isosurface. Refusing to start without a Nanite surface meant the
		// bracket could be swept on CT alone, while the pass was found OFF in EVERY regime (§N.13) -- so the
		// two figures shot without it, molecular and LiDAR, had no instrument that would run on them.
		// The surface is still used where it says something (emissive baseline, projected framing); where it
		// is absent the run declares it and measures the frame it is given.
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		const bool bHasSurface = MIDs.Num() > 0;

		S.RunLabel = Args.Num() > 0 ? Args[0] : DefaultLabel;
		S.RunMode = Mode;
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;
		// CT keeps the shared parachute, so the brackets of §N.13 stay reproducible cell for cell. A regime
		// without the surface is the slow one, and there the cap is what ends the cell: 150 frames is ~13 s
		// at 11 FPS, well past the eye-adaptation transient and short enough that ten cells are minutes.
		S.SettleCap = (Args.Num() > 2 && Args[2].IsNumeric())
			? FMath::Max(30, FCString::Atoi(*Args[2]))
			: (bHasSurface ? UnrealVisMeasure::SettleMaxFrames : 150);
		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bPerCellMask = false;		// this run holds the pose, so one mask serves every cell
		S.bHeroSweep = false;
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);
		S.bDefectSweep = false;
		S.bPoreSweep = false;
		S.ReferenceBitmap.Reset();
		S.bShotScored = false;
		S.SweepEmissive = 0.f;
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryValid = bHasSurface && CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		if (!bHasSurface)
		{
			// Not the material's shipped value but the identity for CtApplyEmissive, which touches zero
			// slots here: a cell must not carry a number that looks like it was read off a surface.
			S.EntryEmissive = 0.f;
		}
		S.bEntryKeyValid = false;
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);

		// EVERY CELL LEAVES THE LAMPS ALONE, including the first. That is the difference from the ISO run
		// of 13:20, whose reference cell called the scale command and put back the three lamps that
		// CtKeyOnly had just silenced -- so the whole sweep measured the flattening four-lamp rig while
		// its own log said the key was set.
		// Every cell is prefixed with CtExposureNeutral, so a row measures its own candidate and not the
		// sum of the ones above it. See the constant for why.
		for (int32 i = 0; i < NumKnobs; ++i)
		{
			const FCtKnob& Knob = Knobs[i];
			FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
			Cell.Emissive = S.EntryEmissive;
			Cell.bLeaveLightsAlone = true;
			Cell.bSuppressSky = !S.bEntrySkyVisible;
			Cell.ExtraCommands = FString(CtExposureNeutral);
			if (*Knob.Commands)
			{
				Cell.ExtraCommands += TEXT("|");
				Cell.ExtraCommands += Knob.Commands;
			}
			Cell.Label = Knob.Label;
			Cell.Tag = Knob.Tag;
		}
		// The last cell repeats the first exactly, which makes it a real drift control rather than a cell
		// called "back to baseline" that nothing compares against.
		if (S.Cells.Num() > 1)
		{
			S.Cells.Last().bDriftControl = true;
		}
		S.bExposureProbe = true;

		S.PoseName = TEXT("unknown");
		if (const APlayerController* Controller = World->GetFirstPlayerController())
		{
			if (const AActor* ViewTarget = Controller->GetViewTarget())
			{
				S.PoseName = ViewTarget->GetName();
			}
		}

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] exposure run '%s' [%s, lamps untouched] from pose '%s': %d cells x %d "
			"frames, settle cap %d frames, %.1f lux in the world, subject/backdrop split at luma %.0f, %s. "
			"Module built %s. LEAVE THE CAMERA ALONE."),
			*S.RunLabel, Mode, *S.PoseName, S.Cells.Num(), S.SampleFrames, S.SettleCap, S.LuxAtStart, S.SubjectLuma,
			bHasSurface
				? TEXT("Nanite surface present: emissive baseline read, projected framing scored")
				: TEXT("NO Nanite surface (molecular or point-cloud regime): emissive and projected "
					   "framing are not scored, the exposure axis is"),
			*BuildStamp);
	}
}

// -------------------------------------------------------------------------------------------------
// Console access
// -------------------------------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtShadeCommand(
	TEXT("unrealvis.CtShade"),
	TEXT("The CT surface's emissive term, which is what makes a Default Lit material render flat. "
		 "Args: (none) = report the material, its parameters and the world's lights | <emissive> "
		 "[rig scale] = set it | reset = back to the value the material shipped. "
		 "EmissiveStrength is a ScalarParameter, so this needs no editor and no rebuild."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] CtShade: no world."));
			return;
		}

		if (Args.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] CtShade -- surface state\n%s"), *CtDescribeSurface(World));
			return;
		}

		float Target = 0.f;
		if (Args[0].Equals(TEXT("reset"), ESearchCase::IgnoreCase))
		{
			if (!CtBaseline().bValid)
			{
				Ar.Logf(TEXT("[UnrealVis] CtShade: no baseline captured yet -- nothing to reset to."));
				return;
			}
			Target = CtBaseline().Emissive;
		}
		else
		{
			Target = FMath::Max(0.f, FCString::Atof(*Args[0]));
		}

		const int32 Slots = CtApplyEmissive(World, Target);
		if (Slots == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] CtShade: no Nanite surface in this world -- the CT sublevel is not loaded."));
			return;
		}

		FString RigLine;
		if (Args.Num() > 1)
		{
			RigLine = FString::Printf(TEXT(" rig -> x%.2f."), FCString::Atof(*Args[1]));
			CtSetLightScale(World, FCString::Atof(*Args[1]));
		}

		int32 LightCount = 0;
		const float Lux = CtSurveyLights(World, LightCount);

		Ar.Logf(TEXT("[UnrealVis] CtShade: EmissiveStrength -> %.3f on %d slot(s) (shipped %.3f).%s "
			"World holds %d light(s), %.1f lux.%s"),
			Target, Slots, CtBaseline().bValid ? CtBaseline().Emissive : -1.f, *RigLine, LightCount, Lux,
			LightCount == 0
				? TEXT(" WITH NO LIGHTS, lowering the emissive only makes the specimen darker -- run "
					   "'unrealvis.Preset hero 0' first.")
				: TEXT(""));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtProbeCommand(
	TEXT("unrealvis.CtProbe"),
	TEXT("Put a known-good default-lit sphere beside the specimen, or take it away. Args: <on|off>. "
		 "It is the control that lives inside the frame: if the probe shades and the specimen does not, "
		 "the lamps work and the specimen is what refuses them; if neither shades, the lamps never "
		 "arrived. Transient -- never saved into the level."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bOn = Args.Num() < 1 || (!Args[0].Equals(TEXT("off"), ESearchCase::IgnoreCase) && Args[0] != TEXT("0"));
		Ar.Logf(TEXT("[UnrealVis] CtProbe\n%s"), *CtSetProbe(World, bOn));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtNormalsCommand(
	TEXT("unrealvis.CtNormals"),
	TEXT("Audit the isosurface's vertex normals. A marching-cubes surface whose normals were dropped or "
		 "flattened on import lights uniformly no matter how loud the key is, and looks exactly like a "
		 "material that ignores light -- so this is the suspect that has to be measured, not assumed."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		TArray<UStaticMeshComponent*> Components;
		CtCollectSurfaceComponents(World, Components);
		if (Components.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] CtNormals: no Nanite surface in this world."));
			return;
		}

		for (UStaticMeshComponent* Component : Components)
		{
			UStaticMesh* Mesh = Component->GetStaticMesh();
			const FStaticMeshRenderData* RenderData = Mesh ? Mesh->GetRenderData() : nullptr;
			if (!RenderData || RenderData->LODResources.Num() == 0)
			{
				Ar.Logf(TEXT("[UnrealVis] CtNormals: '%s' has no render data on the CPU."),
					Mesh ? *Mesh->GetName() : TEXT("none"));
				continue;
			}

			const FStaticMeshLODResources& LOD = RenderData->LODResources[0];
			const FStaticMeshVertexBuffer& VB = LOD.VertexBuffers.StaticMeshVertexBuffer;
			const uint32 NumVertices = VB.GetNumVertices();

			if (NumVertices == 0 || VB.GetTangentData() == nullptr)
			{
				// Says WHICH of the two it is. On a Nanite asset LOD 0 is the fallback mesh, and a build
				// that stripped its CPU copy is a limit of the audit, not a verdict about the normals.
				Ar.Logf(TEXT("[UnrealVis] CtNormals: '%s' keeps no CPU-side tangent data (%u vertices) -- "
					"this build cannot audit them from here."), *Mesh->GetName(), NumVertices);
				continue;
			}

			// Sampled, not walked: the fallback mesh of this asset is ~100k vertices and the question is
			// distributional, so an even stride answers it without a full pass.
			const uint32 Stride = FMath::Max(1u, NumVertices / 20000u);
			int32 Sampled = 0, Degenerate = 0;
			FVector3f Sum(0.f);
			TArray<FVector3f> Normals;
			Normals.Reserve(20001);

			for (uint32 Index = 0; Index < NumVertices; Index += Stride)
			{
				const FVector3f N = VB.VertexTangentZ(Index);
				const float Length = N.Size();
				if (Length < 0.5f)
				{
					++Degenerate;
				}
				else
				{
					const FVector3f Unit = N / Length;
					Normals.Add(Unit);
					Sum += Unit;
				}
				++Sampled;
			}

			if (Normals.Num() == 0)
			{
				Ar.Logf(TEXT("[UnrealVis] CtNormals: '%s' -- every sampled normal is degenerate. That is the "
					"whole explanation: a surface with no normals cannot be shaded by any light."),
					*Mesh->GetName());
				continue;
			}

			// The number that matters is the SPREAD, not the count. Normals that all exist but all point
			// the same way light like a flat card: uniform, and immune to where the key is.
			const FVector3f Mean = Sum.GetSafeNormal();
			double DotSum = 0.0;
			for (const FVector3f& N : Normals)
			{
				DotSum += FMath::Abs(FVector3f::DotProduct(N, Mean));
			}
			const float MeanAlignment = (float)(DotSum / Normals.Num());

			Ar.Logf(TEXT("[UnrealVis] CtNormals: '%s' -- %u vertices, %d sampled, %d degenerate (%.2f %%). "
				"Mean direction (%.2f, %.2f, %.2f); mean |dot| with it = %.3f."),
				*Mesh->GetName(), NumVertices, Sampled, Degenerate,
				Sampled > 0 ? 100.f * (float)Degenerate / (float)Sampled : 0.f,
				Mean.X, Mean.Y, Mean.Z, MeanAlignment);

			Ar.Logf(TEXT("               %s"), MeanAlignment > 0.9f
				? TEXT("ALIGNED: the normals barely vary, so every facing takes the same light and no key "
					   "direction can model this surface.")
				: TEXT("VARIED: the normals span directions, so the surface CAN be modelled -- if it stays "
					   "flat under a moving key, the cause is downstream of the mesh."));

			// PER-AXIS, BECAUSE "VARIED" IS NOT ENOUGH. Measured 15:19: eight key yaws at +8 EV, and the
			// cylinder wall stays uniformly bright in all of them -- which a radially-normalled wall
			// cannot do. The hypothesis a global spread cannot test: a surface extracted from a stack of
			// slices is a staircase, and the ledge faces point along the SLICE AXIS. Such a surface has
			// plenty of normal spread (so it reads VARIED) and still cannot be shaded by azimuth, because
			// every yaw finds a facing. The split below says which axis the normals actually crowd around.
			int32 NearX = 0, NearY = 0, NearZ = 0;
			const float Cone = FMath::Cos(FMath::DegreesToRadians(20.f));
			for (const FVector3f& N : Normals)
			{
				if (FMath::Abs(N.X) >= Cone) { ++NearX; }
				if (FMath::Abs(N.Y) >= Cone) { ++NearY; }
				if (FMath::Abs(N.Z) >= Cone) { ++NearZ; }
			}
			const float Total = (float)Normals.Num();
			const float PctX = 100.f * NearX / Total;
			const float PctY = 100.f * NearY / Total;
			const float PctZ = 100.f * NearZ / Total;

			Ar.Logf(TEXT("               within 20 deg of an axis (local space): X %.1f %%, Y %.1f %%, "
				"Z %.1f %% -- an isotropic surface gives about 6 %% each."), PctX, PctY, PctZ);

			const float MaxPct = FMath::Max3(PctX, PctY, PctZ);
			Ar.Logf(TEXT("               %s"), MaxPct > 25.f
				? TEXT("SLICE-DOMINATED: one axis holds most of the normals, so the surface is a staircase "
					   "of ledges. Sweeping the key's AZIMUTH cannot shade it -- every yaw finds a facing; "
					   "only the key's ELEVATION relative to that axis can ('unrealvis.CtKeySweep ... pitch').")
				: TEXT("SPREAD: no axis dominates, so if the wall stays uniform under a moving key the "
					   "cause is not the normals."));
		}
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtShadeSweepCommand(
	TEXT("unrealvis.CtShadeSweep"),
	TEXT("Sky dome x key-light scale at one pose: one image, one frame time and one measured subject luma "
		 "per cell, written as a markdown table. Decides by itself whether the specimen has no volume "
		 "because a sky dome is lighting it from every direction, or because the surface does not take "
		 "directional light at all. "
		 "Usage: unrealvis.CtShadeSweep <label> [frames per cell, default 30] [emissive, default 0] "
		 "[rig scale ...] | iso <iso ...>. With `iso` it sweeps the physical-camera ISO and touches no "
		 "lamp, which is how the subject is brought DOWN the tonemapping curve (AutoExposureBias only "
		 "goes up). With scales named, it sweeps those with the sky suppressed -- 0 is allowed and "
		 "is the control that says whether anything OTHER than the lamps lights the specimen. Without "
		 "them it runs the coarse sky x {1,20,200} grid. Installs the hero rig if the world has no light. "
		 "LEAVE THE CAMERA ALONE until it reports done."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();

		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT shading sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("sky");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;
		// Pinned across the varying cells, because the run of 10:28 measured what it is worth: 0.50 -> 0.00
		// moves the subject by 9.4 luma levels and cannot account for a specimen sitting at 213/255.
		S.SweepEmissive = (Args.Num() > 2 && Args[2].IsNumeric()) ? FMath::Max(0.f, FCString::Atof(*Args[2])) : 0.f;

		// Everything after the emissive is a rig scale, in order. Zero is allowed and is the control the
		// run of 11:14 could not perform: with the lever finally working, 'no lamps at all' is the cell
		// that says whether anything ELSE is lighting this surface.
		//
		// Unless the list is introduced by the token `iso`, in which case the numbers are physical-camera
		// ISO values and the LIGHTING IS LEFT EXACTLY AS THE OPERATOR SET IT. That axis exists because the
		// key sweep of 12:13 showed the cylinder wall staying uniform at every direction: it sits at the
		// top of the curve, where no light can shape it, and the only way down is exposure.
		TArray<float> RequestedScales;
		TArray<float> RequestedISOs;
		bool bIsoMode = false;
		for (int32 Index = 3; Index < Args.Num(); ++Index)
		{
			if (Args[Index].Equals(TEXT("iso"), ESearchCase::IgnoreCase))
			{
				bIsoMode = true;
				continue;
			}
			if (!Args[Index].IsNumeric())
			{
				continue;
			}
			if (bIsoMode)
			{
				RequestedISOs.Add(FMath::Max(1.f, FCString::Atof(*Args[Index])));
			}
			else
			{
				RequestedScales.Add(FMath::Max(0.f, FCString::Atof(*Args[Index])));
			}
		}
		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bPerCellMask = false;		// this run holds the pose, so one mask serves every cell
		S.bHeroSweep = false;
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);
		S.bDefectSweep = false;
		S.bPoreSweep = false;
		S.ReferenceBitmap.Reset();
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma

		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		if (!S.bEntryValid)
		{
			// Refused rather than swept: if the name is not declared, every cell would apply nothing and
			// the run would report a beautifully consistent null result about a treatment that never arrived.
			Ar.Logf(TEXT("[UnrealVis] the surface material does not declare 'EmissiveStrength' -- "
				"nothing to sweep. 'unrealvis.CtShade' prints the parameters it does declare."));
			return;
		}
		if (!CtBaseline().bValid)
		{
			CtBaseline().Emissive = S.EntryEmissive;
			CtBaseline().bValid = true;
		}

		// LIGHTS FIRST. The whole sweep is about what the lamps are worth, so a world without any would
		// produce a column of black cells and a confident wrong verdict.
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		if (S.LightsAtStart == 0 && GEngine)
		{
			FOutputDeviceNull Null;
			GEngine->Exec(World, TEXT("unrealvis.Preset hero 0"), Null);
			S.bInstalledRig = true;
			S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
			Ar.Logf(TEXT("[UnrealVis] the world had no light: hero preset installed first (%d lamp(s), %.1f lux)."),
				S.LightsAtStart, S.LuxAtStart);
		}

		// THE MATRIX, rebuilt after the first run. Cell 0 is the shipped configuration exactly as the
		// hero pose renders it: it is the thing under suspicion and it supplies the mask. Every other
		// cell then runs at ONE emissive value, so the two factors that can actually produce relief vary
		// alone -- whether the sky dome is up, and how loud the key light is against it.
		//
		// The scales go to x200 (3,200 lux) and not to x4 because x4 was measured and did nothing: 64 lux
		// of directional light is inaudible next to a rendered sky, and a sweep that only ever whispers
		// cannot tell "the lamps do not matter" from "the lamps were never heard".
		FCtCell& Shipped = S.Cells.AddDefaulted_GetRef();
		Shipped.Emissive = S.EntryEmissive;
		Shipped.LightScale = 1.f;
		Shipped.bSuppressSky = !S.bEntrySkyVisible;
		Shipped.Label = FString::Printf(TEXT("shipped (e %.2f, sky %s)"), S.EntryEmissive,
			S.bEntrySkyVisible ? TEXT("up") : TEXT("off"));

		if (RequestedISOs.Num() > 0)
		{
			// EXPOSURE ONLY. The lamps are not touched: whatever key the operator installed with
			// unrealvis.CtKeyOnly is the lighting under test, and this sweep asks the one remaining
			// question -- does the wall come off the top of the curve, and does shading appear when it does.
			for (float Iso : RequestedISOs)
			{
				FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
				Cell.Emissive = S.SweepEmissive;
				Cell.LightScale = 1.f;
				Cell.bSuppressSky = !S.bEntrySkyVisible;
				Cell.CameraISO = Iso;
				Cell.Label = FString::Printf(TEXT("ISO %.0f (%+.0f stops)"), Iso, FMath::Log2(Iso / 100.f));
			}
		}
		else if (RequestedScales.Num() > 0)
		{
			// SCALES GIVEN: a fine sweep of the key alone, sky suppressed, to find the working range.
			// The coarse x1/x20/x200 grid answered its question and then some -- 26 lux reads 220 and
			// 330 lux is 87 % saturated -- so the interesting interval is narrower than the grid's step,
			// and hard-coding a third grid would just move the problem. The caller names the scales.
			for (float Scale : RequestedScales)
			{
				FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
				Cell.Emissive = S.SweepEmissive;
				Cell.LightScale = Scale;
				Cell.bSuppressSky = true;
				Cell.Label = FString::Printf(TEXT("rig x%.2f"), Scale);
			}
		}
		else
		{
			const bool SkySuppressed[] = { false, true };
			const float Scales[] = { 1.f, 20.f, 200.f };
			for (bool bSuppress : SkySuppressed)
			{
				for (float Scale : Scales)
				{
					FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
					Cell.Emissive = S.SweepEmissive;
					Cell.LightScale = Scale;
					Cell.bSuppressSky = bSuppress;
					Cell.Label = FString::Printf(TEXT("sky %s, rig x%.0f"),
						bSuppress ? TEXT("off") : TEXT("up"), Scale);
				}
			}
		}
		FCtCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		Repeat.bRestoreKeyRotation = true;
		S.Cells.Add(Repeat);

		S.PoseName = TEXT("unknown");
		if (const APlayerController* Controller = World->GetFirstPlayerController())
		{
			if (const AActor* ViewTarget = Controller->GetViewTarget())
			{
				S.PoseName = ViewTarget->GetName();
			}
		}

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		// The measurement rides on the capture from here on. Without this binding the luma columns stay
		// empty -- which is strictly better than the previous behaviour, where they were filled with zeros.
		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] no game viewport: the images will be written but not scored."));
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		// THE MODE AND THE BUILD STAMP, both printed. The run of 12:31 asked for `iso` and got the sky grid
		// because the editor was running a DLL compiled eight minutes before that mode existed -- and
		// nothing on screen said so: the sweep started, measured, and wrote a perfectly valid report of a
		// question nobody asked. A binary that announces what it is makes that visible in one line.
		const TCHAR* Mode = RequestedISOs.Num() > 0 ? TEXT("ISO (lamps untouched)")
			: (RequestedScales.Num() > 0 ? TEXT("rig scales, sky suppressed") : TEXT("sky x {1,20,200} grid"));

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);

		Ar.Logf(TEXT("[UnrealVis] CT shading sweep '%s' [%s] from pose '%s': %d cells x %d frames, shipped "
			"emissive %.3f. Module built %s. "
			"LEAVE THE CAMERA ALONE -- the images and the luma column are only comparable while the pose holds."),
			*S.RunLabel, Mode, *S.PoseName, S.Cells.Num(), S.SampleFrames, S.EntryEmissive, *BuildStamp);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtKeySweepCommand(
	TEXT("unrealvis.CtKeySweep"),
	TEXT("Sweep the KEY LIGHT'S DIRECTION around the specimen -- one lamp, the other three silenced, sky "
		 "suppressed, emissive 0. This is the axis the intensity sweeps could not reach: a cylinder wall "
		 "only shows its curvature under a key that grazes it, and four lamps from four sides are a dome "
		 "made of directional lights. "
		 "Usage: unrealvis.CtKeySweep <label> [frames, default 30] [fixed angle] [lux, default 12] "
		 "[angle ...] [ev<N>] [pitch] -- by default it walks the YAW 0..315 in steps of 45 at the fixed "
		 "pitch; the token 'pitch' sweeps the ELEVATION -75..30 at the fixed yaw instead, which is the "
		 "axis that separates a slice-normalled surface from a radially-normalled one. 'ev8' turns the "
		 "exposure pass ON at +8 EV in every cell, which is what takes the specimen off the tonemapper's "
		 "shoulder; without it the sweep runs at whatever the preset installed. LEAVE THE CAMERA ALONE."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();
		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("key");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;
		const float Lux = (Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 12.f;

		// WHY THERE IS A SECOND AXIS. Measured 15:19: eight yaws at +8 EV, and the cylinder WALL stays
		// uniformly bright in every one of them -- what the yaw moves is which of the two REGIONS is dark
		// (cut face vs wall), not any gradient across the wall's curvature. A radially-normalled cylinder
		// cannot do that: some part of the wall has to turn away from a key 225 degrees round. It can
		// happen if the surface is a stack of slice ledges whose normals point along the SLICE AXIS, in
		// which case every yaw finds a facing and only the ELEVATION of the key can shade it.
		// So: 'pitch' sweeps elevation at a fixed yaw. If the wall responds here and not to yaw, the
		// normals are slice-dominated and that is a property of the extracted surface, not of the light.
		const bool bSweepPitch = Args.Contains(TEXT("pitch"));
		const float Fixed = (Args.Num() > 2 && Args[2].IsNumeric()) ? FCString::Atof(*Args[2])
			: (bSweepPitch ? 110.f : -15.f);

		// THE EXPOSURE HAS TO TRAVEL WITH THE SWEEP, not be set by hand before it. Measured 15:09: with
		// the eye-adaptation pass off -- which is what 'unrealvis.Preset hero' installs -- the specimen
		// renders at luma 224 on the tonemapper's shoulder, and the yaw sweep of 12:13 read the wall's
		// curvature THERE. A key cannot model a surface whose contrast is already compressed, so that
		// run's conclusion ("the direction moves the cut face, not the wall") describes the shoulder as
		// much as it describes the light. Passing 'ev<N>' puts the pass on and the bias at N in every
		// cell, so the treatment is in the table instead of in the operator's memory.
		float ExposureEv = 0.f;
		bool bExposureRequested = false;
		TArray<float> Angles;
		for (int32 Index = 4; Index < Args.Num(); ++Index)
		{
			if (Args[Index].StartsWith(TEXT("ev")))
			{
				ExposureEv = FCString::Atof(*Args[Index].RightChop(2));
				bExposureRequested = true;
			}
			else if (Args[Index].IsNumeric()) { Angles.Add(FCString::Atof(*Args[Index])); }
		}
		if (Angles.Num() == 0)
		{
			if (bSweepPitch)
			{
				// From below the specimen to above it: the elevations a studio key can actually occupy.
				for (int32 Step = 0; Step < 8; ++Step) { Angles.Add(-75.f + Step * 15.f); }
			}
			else
			{
				for (int32 Step = 0; Step < 8; ++Step) { Angles.Add(Step * 45.f); }
			}
		}
		const FString ExposureCommands = bExposureRequested
			? FString::Printf(TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on %g"), ExposureEv)
			: FString();

		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bPerCellMask = false;		// this run holds the pose, so one mask serves every cell
		S.bHeroSweep = false;
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);
		S.bDefectSweep = false;
		S.bPoreSweep = false;
		S.ReferenceBitmap.Reset();
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.SweepEmissive = 0.f;
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);

		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		if (S.LightsAtStart == 0 && GEngine)
		{
			FOutputDeviceNull Null;
			GEngine->Exec(World, TEXT("unrealvis.Preset hero 0"), Null);
			S.bInstalledRig = true;
			S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		}

		// Captured before the first cell turns it: this is what makes the closing drift row comparable
		// with the opening one.
		S.bEntryKeyValid = false;
		for (TActorIterator<ADirectionalLight> It(World); It; ++It)
		{
			if (It->Tags.Contains(FName(TEXT("Key"))))
			{
				S.EntryKeyRotation = It->GetActorRotation();
				S.bEntryKeyValid = true;
				break;
			}
		}

		// Cell 0 is the shipped look, as always: it is the comparison AND it supplies the mask.
		FCtCell& Shipped = S.Cells.AddDefaulted_GetRef();
		Shipped.Emissive = S.EntryEmissive;
		Shipped.LightScale = 1.f;
		Shipped.bSuppressSky = !S.bEntrySkyVisible;
		Shipped.Label = FString::Printf(TEXT("shipped (e %.2f, full rig)"), S.EntryEmissive);
		Shipped.ExtraCommands = ExposureCommands;

		for (float Angle : Angles)
		{
			FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
			Cell.Emissive = 0.f;
			Cell.bSuppressSky = true;
			Cell.bKeyOnly = true;
			Cell.KeyPitch = bSweepPitch ? Angle : Fixed;
			Cell.KeyYaw = bSweepPitch ? Fixed : Angle;
			Cell.KeyLux = Lux;
			Cell.ExtraCommands = ExposureCommands;
			Cell.Label = FString::Printf(TEXT("key %s %.0f%s"),
				bSweepPitch ? TEXT("pitch") : TEXT("yaw"), Angle,
				bExposureRequested ? *FString::Printf(TEXT(" @ %+g EV"), ExposureEv) : TEXT(""));
		}

		FCtCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		Repeat.bRestoreKeyRotation = true;
		S.Cells.Add(Repeat);

		S.PoseName = TEXT("unknown");
		if (const APlayerController* Controller = World->GetFirstPlayerController())
		{
			if (const AActor* ViewTarget = Controller->GetViewTarget())
			{
				S.PoseName = ViewTarget->GetName();
			}
		}

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] CT key sweep '%s' from pose '%s': %d cells, sweeping %s at fixed %s %.0f, "
			"%.1f lux, %s. The rig is left with ONE lamp; 'unrealvis.Preset hero 0' puts the other three "
			"back. Module built %s. LEAVE THE CAMERA ALONE."),
			*S.RunLabel, *S.PoseName, S.Cells.Num(),
			bSweepPitch ? TEXT("PITCH (elevation)") : TEXT("YAW (azimuth)"),
			bSweepPitch ? TEXT("yaw") : TEXT("pitch"), Fixed, Lux,
			bExposureRequested
				? *FString::Printf(TEXT("exposure pass ON at %+g EV in every cell"), ExposureEv)
				: TEXT("EXPOSURE LEFT AS INSTALLED -- if the preset put the pass off, this sweep reads the "
					   "tonemapper's shoulder, not the light (pass 'ev8')"),
			*BuildStamp);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtExposureProbeCommand(
	TEXT("unrealvis.CtExposureProbe"),
	TEXT("Which exposure knob actually reaches the renderer? One candidate per cell, measured on the same "
		 "frame, with the LIGHTING LEFT EXACTLY AS IT IS. Four levers have already been believed and then "
		 "found dead; this puts them side by side instead of testing them one run at a time. "
		 "Usage: unrealvis.CtExposureProbe <label> [frames, default 30]."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		static const FCtKnob Knobs[] =
		{
			{ TEXT("k0_baseline"),    TEXT("baseline (neutral)"),           TEXT("") },
			{ TEXT("k1_bias-2"),      TEXT("bias -2 EV"),                   TEXT("unrealvis.Exposure on -2") },
			{ TEXT("k2_iso25"),       TEXT("camera ISO 25 (-2 stops)"),     TEXT("unrealvis.ExposureISO 25") },
			{ TEXT("k3_level4"),      TEXT("level 4 (-2 stops)"),           TEXT("unrealvis.ExposureLevel 4") },
			{ TEXT("k4_level16"),     TEXT("level 16 (-4 stops)"),          TEXT("unrealvis.ExposureLevel 16") },
			{ TEXT("k5_eyeadapt"),    TEXT("eye adaptation on, bias -2"),   TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on -2") },
			{ TEXT("k6_baseline_repeat"), TEXT("baseline again (drift control)"), TEXT("") },
		};
		CtStartExposureRun(World, Ar, Args, TEXT("one knob per cell"), TEXT("expo"), Knobs, UE_ARRAY_COUNT(Knobs));
	}));

// THE ANSWER THE PROBE GAVE, AND THE QUESTION IT LEFT. Measured 4 Aug 14:58: with r.EyeAdaptationQuality
// at 0 -- what the still preset installs -- bias, camera ISO and the brightness clamp move the specimen
// by at most 0.07 of a luma level, all four inside the run's own drift. Turning the pass ON moved it by
// 224.42, to a frame that is not dark but BLACK (luma 0.00, spread 0.00).
//
// So the still preset's "locked exposure" was locked in the sense that nothing was applying it, and the
// knobs were not dead -- they were writing settings that no pass ever read. And the black frame is what
// a correctly-applied manual exposure looks like here: EV100 = log2(f^2 / t * 100 / ISO) is about 9.9
// stops at ISO 100, 1/60, f/4, while a specimen lit at 22 lux sits nearer EV100 5. Metering seven stops
// above the scene renders black, exactly as a real camera would.
//
// That is a bracket, not a defect: the exposure is now a working lever in BOTH directions, and what is
// missing is the value. This sweeps it with the pass left ON.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtExposureBracketCommand(
	TEXT("unrealvis.CtExposureBracket"),
	TEXT("Find the usable exposure, with the eye-adaptation pass ON in every cell but the reference. "
		 "Sweeps the EV bias from 0 to +11 against the current lighting; the row that lands the specimen "
		 "off the top of the curve without crushing it is the exposure to shoot at. Runs on ANY regime: "
		 "without a Nanite surface the two surface columns are dropped and the run says so. "
		 "Usage: unrealvis.CtExposureBracket <label> [frames, default 30] [settle cap in frames, default "
		 "7200 with a surface and 150 without -- the molecular frame never plateaus, see the field note]."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		// The reference is the frame every previous CT figure was shot on: pass off, exposure never
		// applied. Every other row has the pass on and differs only in how many stops of bias it opens
		// up, so the bracket reads as one axis and the reference says what it is being compared to.
		static const FCtKnob Knobs[] =
		{
			{ TEXT("b0_passoff"),  TEXT("reference: pass OFF (every figure so far)"), TEXT("") },
			{ TEXT("b1_ev0"),      TEXT("pass on, bias +0 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 0") },
			{ TEXT("b2_ev3"),      TEXT("pass on, bias +3 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 3") },
			{ TEXT("b3_ev5"),      TEXT("pass on, bias +5 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 5") },
			{ TEXT("b4_ev6"),      TEXT("pass on, bias +6 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 6") },
			{ TEXT("b5_ev7"),      TEXT("pass on, bias +7 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 7") },
			{ TEXT("b6_ev8"),      TEXT("pass on, bias +8 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 8") },
			{ TEXT("b7_ev9"),      TEXT("pass on, bias +9 EV"),  TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 9") },
			{ TEXT("b8_ev11"),     TEXT("pass on, bias +11 EV"), TEXT("r.EyeAdaptationQuality 2|unrealvis.Exposure on 11") },
			{ TEXT("b9_passoff_repeat"), TEXT("reference again (drift control)"), TEXT("") },
		};
		CtStartExposureRun(World, Ar, Args, TEXT("EV bracket, pass ON"), TEXT("bracket"), Knobs, UE_ARRAY_COUNT(Knobs));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtKeyOnlyCommand(
	TEXT("unrealvis.CtKeyOnly"),
	TEXT("Point the rig's key lamp and silence the other three. Args: <pitch> <yaw> [lux, default 12]. "
		 "'unrealvis.Preset hero 0' restores the full rig."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 2)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.CtKeyOnly <pitch> <yaw> [lux]"));
			return;
		}
		const float Lux = Args.Num() > 2 ? FCString::Atof(*Args[2]) : 12.f;
		Ar.Logf(TEXT("[UnrealVis] %s"), *CtKeyOnly(World, FCString::Atof(*Args[0]), FCString::Atof(*Args[1]), Lux));
	}));

// -------------------------------------------------------------------------------------------------
// THE POSE, WHICH TWELVE RUNS NEVER VARIED.
//
// Every CT sweep in this file inherits the camera and never touches the clip plane. That was right
// while the question was the lighting -- a pose that moves makes the luma column meaningless -- and it
// left the figure itself unexamined: the CT hero was shot from `unrealvis.FrameDataset 0.9 20 35`, the
// framing the SHADING PROBE used, chosen because it was already there. The LiDAR regime learned this
// one earlier and wrote it down: the pose that measures a lever is not the pose that shows the data
// (CAM_Street measures culling, CAM_Hero shows the city). The lesson was not carried over.
//
// So: yaw x section, lighting held fixed, one image and one composition score per cell. What it does
// NOT do is pick the figure -- it rules out the frames that cannot work and hands the rest back.
// -------------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtHeroSweepCommand(
	TEXT("unrealvis.CtHeroSweep"),
	TEXT("Camera yaw x clip plane at fixed lighting: one image, one fill fraction, one centre and one "
		 "silhouette spread per cell, written as a markdown table with the two commands that reproduce "
		 "each row. Each yaw is shot twice, cut and intact, so the section has its own control. "
		 "Usage: unrealvis.CtHeroSweep <label> [frames per cell, default 30] [fill, default 0.90] "
		 "[pitch, default 20] [cut fraction 0..1, default 0.55] [yaw ...]. Default yaws 0 30 60 90 180; "
		 "180 is the control where the cut face is behind the specimen and cut and intact should agree. "
		 "Apply 'unrealvis.Preset hero' first -- this command does not touch the lamps or the exposure."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();

		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		// REFUSED RATHER THAN SWEPT, for the same reason the shading sweep refuses a missing
		// EmissiveStrength: without PlaneCenter every cut cell would apply nothing, and the run would
		// produce a tidy table saying the section changes nothing about a section that never happened.
		FLinearColor PlaneProbe = FLinearColor::Black;
		if (!CtReadVector(MIDs[0], TEXT("PlaneCenter"), PlaneProbe))
		{
			Ar.Logf(TEXT("[UnrealVis] the surface material does not declare 'PlaneCenter' -- half of this "
				"sweep would be a no-op. 'unrealvis.CtShade' prints what it does declare."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("pose");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;
		const float Fill = (Args.Num() > 2 && Args[2].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[2]), 0.05f, 4.f) : 0.90f;
		const float Pitch = (Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 20.f;
		const float CutFraction = (Args.Num() > 4 && Args[4].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[4]), 0.f, 1.f) : 0.55f;

		TArray<float> Yaws;
		for (int32 Index = 5; Index < Args.Num(); ++Index)
		{
			if (Args[Index].IsNumeric()) { Yaws.Add(FCString::Atof(*Args[Index])); }
		}
		if (Yaws.Num() == 0)
		{
			// 0 faces the cut, 90 takes it edge-on, 180 hides it behind the specimen. The grid is coarse
			// on purpose: it is here to find which quadrant works, and a finer one is a second run with
			// the yaws named.
			Yaws = { 0.f, 30.f, 60.f, 90.f, 180.f };
		}

		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.bHeroSweep = true;
		S.bPerCellMask = true;			// the subject MOVES here: see FCtSweepState::bPerCellMask
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryKeyValid = false;
		S.SweepEmissive = 0.f;
		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);

		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);
		S.bDefectSweep = false;
		S.bPoreSweep = false;
		S.ReferenceBitmap.Reset();
		if (!S.bSurfaceBoundsValid)
		{
			Ar.Logf(TEXT("[UnrealVis] the surface has no valid bounds -- the cut fraction has nothing to "
				"resolve against."));
			return;
		}

		// TWO CELLS PER YAW, cut and intact, adjacent. The pair is the measurement: a silhouette spread
		// means nothing on its own, and the wall was measured flat under 16 key directions, so the only
		// question a single cut cell can answer is whether the frame differs from the same frame uncut.
		for (float Yaw : Yaws)
		{
			for (int32 Pass = 0; Pass < 2; ++Pass)
			{
				const bool bIntact = (Pass == 1);
				FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
				Cell.Emissive = S.EntryEmissive;
				Cell.bLeaveLightsAlone = true;			// the rig is the operator's, installed by Preset hero
				Cell.bSuppressSky = !S.bEntrySkyVisible;
				Cell.bSetPose = true;
				Cell.Fill = Fill;
				Cell.PosePitch = Pitch;
				Cell.PoseYaw = Yaw;
				Cell.bSetPlane = true;
				Cell.bPlaneOff = bIntact;
				Cell.PlaneFraction = CutFraction;
				Cell.Label = FString::Printf(TEXT("yaw %.0f, %s"), Yaw, bIntact ? TEXT("intact") : TEXT("cut"));
			}
		}

		// The repeat re-runs cell 1 at the END, after the camera has been moved nine times: it is the
		// control that says whether the framing is REPEATABLE, which a sweep that moves the camera needs
		// and a sweep that holds it does not.
		FCtCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		S.Cells.Add(Repeat);

		S.PoseName = TEXT("swept by this run");

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] no game viewport: the images will be written but not scored."));
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] CT hero pose sweep '%s': %d cells (%d yaw x cut/intact + repeat) x %d frames, "
			"fill %.2f, pitch %.0f, cut at %.0f %% of the specimen's x extent (%.0f .. %.0f). "
			"Lighting untouched: %d light(s), %.1f lux. Module built %s. "
			"THIS ONE MOVES THE CAMERA -- leave the mouse alone until it reports done."),
			*S.RunLabel, S.Cells.Num(), Yaws.Num(), S.SampleFrames, Fill, Pitch, CutFraction * 100.f,
			(float)S.SurfaceBounds.Min.X, (float)S.SurfaceBounds.Max.X,
			S.LightsAtStart, S.LuxAtStart, *BuildStamp);
	}));

// -------------------------------------------------------------------------------------------------
// AIMING AT A PORE, and settling the handedness that makes aiming possible at all.
//
// The defect figure cannot be made by colouring: the low band holds 85.7 % of the surface and the run
// of 14:23 shows what that looks like -- a cut face painted uniformly red. It has to be made by
// looking at a defect, and this specimen's defects are small: 2,209 voxels for the largest enclosed
// pore, an equivalent diameter of 16.2 against a specimen 957 voxels across, i.e. 1.688 % of the
// width (ct_pore_targets). At full-specimen framing that is roughly 24 pixels, which is present but
// not a figure; the frame has to be a neighbourhood, not the object.
//
// Two things then have to be true before any of that can be checked, and this command establishes
// both in one run:
//
//   1. WHICH WAY ROUND THE MESH WENT IN. glTF is right-handed, UE is left-handed, and nothing in the
//      repo records whether the import mirrored an axis. A wrong guess frames ordinary material, which
//      looks exactly like a correct guess that found nothing. So all eight mirror combinations are
//      shot, plus a control aimed at the specimen centre at the same magnification.
//   2. THE FRAME HAS TO BE SUPERSAMPLED OR THE FEATURE IS INVISIBLE. This surface is a dense stack of
//      slice edges (§N) and its per-pixel speckle is larger than a 16-voxel hole: the 1x captures of
//      14:23 are a wall of grain, while the HighResShot 2 of the hero figure is clean. The sweep
//      therefore renders at 200 % screen percentage -- the same supersampling the final figure gets --
//      because a sweep whose images do not look like the figure cannot be used to choose one.
// -------------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtPoreSweepCommand(
	TEXT("unrealvis.CtPoreSweep"),
	TEXT("Aim at a pore given as a fraction of the specimen's bounding box and shoot all eight mirror "
		 "combinations plus a centre control, supersampled. Settles which way the mesh was imported and "
		 "whether the target is visible at that magnification. Coordinates come from "
		 "scripts/ct_pore_targets.py. "
		 "Usage: unrealvis.CtPoreSweep <label> [frames, default 30] [fx] [fy] [fz] [region, default 0.08] "
		 "[pitch, default 0] [yaw, default 0]. Defaults to the largest pore of XCT_H."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();

		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("aim");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;

		// The largest enclosed pore of XCT_H, from ct_pore_targets 5 Aug: 2,209 voxels at
		// (0.2976, 0.1282, 0.4435) of the bounding box in mesh order.
		const FVector Fraction(
			(Args.Num() > 2 && Args[2].IsNumeric()) ? FCString::Atof(*Args[2]) : 0.2976f,
			(Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 0.1282f,
			(Args.Num() > 4 && Args[4].IsNumeric()) ? FCString::Atof(*Args[4]) : 0.4435f);

		// 8 % of the longest axis puts a 1.7 %-wide pore at about a fifth of the frame: large enough to
		// read as an object, small enough that surrounding material is still in shot.
		const float Region = (Args.Num() > 5 && Args[5].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[5]), 0.005f, 1.f) : 0.08f;
		const float Pitch = (Args.Num() > 6 && Args[6].IsNumeric()) ? FCString::Atof(*Args[6]) : 0.f;
		const float Yaw = (Args.Num() > 7 && Args[7].IsNumeric()) ? FCString::Atof(*Args[7]) : 0.f;

		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.bHeroSweep = false;
		S.bDefectSweep = false;
		S.bPoreSweep = true;
		S.bPerCellMask = true;
		S.ReferenceBitmap.Reset();
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryKeyValid = false;
		S.SweepEmissive = 0.f;
		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);

		if (!S.bSurfaceBoundsValid)
		{
			Ar.Logf(TEXT("[UnrealVis] the surface has no valid bounds -- a fraction of them means nothing."));
			return;
		}

		for (int32 Flip = 0; Flip < 8; ++Flip)
		{
			FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
			Cell.Emissive = S.EntryEmissive;
			Cell.bLeaveLightsAlone = true;
			Cell.bSuppressSky = !S.bEntrySkyVisible;
			Cell.bAimAtFraction = true;
			Cell.AimFraction = Fraction;
			Cell.AimFlip = Flip;
			Cell.RegionFraction = Region;
			Cell.PosePitch = Pitch;
			Cell.PoseYaw = Yaw;
			Cell.Tag = FString::Printf(TEXT("flip%d"), Flip);
			Cell.Label = FString::Printf(TEXT("flip %d (%s%s%s)"), Flip,
				(Flip & 1) ? TEXT("x") : TEXT("-"), (Flip & 2) ? TEXT("y") : TEXT("-"),
				(Flip & 4) ? TEXT("z") : TEXT("-"));
		}

		// THE CONTROL, and it is the cell that makes the other eight readable. At this magnification a
		// frame of ordinary material and a frame of a missed target are the same picture; a frame of
		// KNOWN ordinary material, taken at the same scale, is what says how dark a neighbourhood gets
		// when there is nothing there.
		{
			FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
			Cell.Emissive = S.EntryEmissive;
			Cell.bLeaveLightsAlone = true;
			Cell.bSuppressSky = !S.bEntrySkyVisible;
			Cell.bAimAtFraction = true;
			Cell.AimFraction = FVector(0.5f, 0.5f, 0.5f);
			Cell.AimFlip = 0;
			Cell.RegionFraction = Region;
			Cell.PosePitch = Pitch;
			Cell.PoseYaw = Yaw;
			Cell.Tag = TEXT("centre_control");
			Cell.Label = TEXT("centre of the specimen (control)");
		}

		FCtCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		Repeat.Tag = TEXT("flip0_repeat");
		S.Cells.Add(Repeat);

		S.PoseName = FString::Printf(TEXT("aimed, region %.1f %% of the longest axis"), Region * 100.f);

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		// Supersample for the duration. Restored in CtEndSweep on every exit path, aborts included:
		// leaving the viewport at 200 % would make every later measurement in the session slower for a
		// reason nobody would find.
		if (IConsoleVariable* Percent = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
		{
			S.SavedScreenPercentage = Percent->GetFloat();
			S.bSavedScreenPercentageValid = true;
			Percent->Set(200.f, ECVF_SetByConsole);
		}

		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] no game viewport: the images will be written but not scored."));
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] CT pore sweep '%s': target (%.4f, %.4f, %.4f), region %.1f %% of the "
			"longest axis, 8 mirror combinations + centre control + repeat = %d cells x %d frames, "
			"supersampled to 200 %%. Bounds %.0f..%.0f x %.0f..%.0f x %.0f..%.0f. Module built %s. "
			"LEAVE THE CAMERA ALONE."),
			*S.RunLabel, Fraction.X, Fraction.Y, Fraction.Z, Region * 100.f, S.Cells.Num(), S.SampleFrames,
			S.SurfaceBounds.Min.X, S.SurfaceBounds.Max.X, S.SurfaceBounds.Min.Y, S.SurfaceBounds.Max.Y,
			S.SurfaceBounds.Min.Z, S.SurfaceBounds.Max.Z, *BuildStamp);
	}));

// -------------------------------------------------------------------------------------------------
// THE BAND, AT A MAGNIFICATION WHERE IT CAN BE SEEN AT ALL.
//
// The defect sweep asked whether the band picks out defects and got an answer that was not about the
// band: at whole-specimen framing this mesh puts 33,575,752 Nanite vertices into 353,002 subject
// pixels -- 95 vertices per pixel -- so a per-vertex selection is averaged away before it reaches the
// eye. Isolating the low band there produced 18,825 blobs of median 1 pixel, 52 % of them single
// pixels: dust, at every band width tried. That is a sampling result, not a result about |grad I|.
//
// So this run holds everything the defect sweep varied -- camera, cut, lamps -- and varies only the
// band, at ~10x linear zoom, where the mesh is back at about one vertex per pixel. It shoots BOTH
// ends, because §P measured both and they are the whisker's claim: the low band holds 4.1 % of the
// surface at 2.45x pore enrichment, the high band holds 3.4 % and 0.0 % pore wall. Same budget,
// opposite content. Contiguity is counted offline (scripts/ct_figure_forensics.py) because the
// engine can say how much of the picture changed but not what shape the change had, and shape is
// the entire question here.
// -------------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtBandZoomCommand(
	TEXT("unrealvis.CtBandZoom"),
	TEXT("One aimed, sectioned, supersampled view with the band as the only variable: no band, low band "
		 "highlighted, low band isolated, high band highlighted, high band isolated, plus a warm-up "
		 "frame and a drift repeat. "
		 "Usage: unrealvis.CtBandZoom <label> [frames, default 30] [fx] [fy] [fz] [flip, default 1] "
		 "[region, default 0.08] [pitch, default 15] [yaw, default 25] [low band high edge, default "
		 "0.05] [high band low edge, default 0.70]. Set the clip plane and 'unrealvis.Preset hero' "
		 "first -- this command touches neither."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();

		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("zoom");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;

		const FVector Fraction(
			(Args.Num() > 2 && Args[2].IsNumeric()) ? FCString::Atof(*Args[2]) : 0.2976f,
			(Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 0.1282f,
			(Args.Num() > 4 && Args[4].IsNumeric()) ? FCString::Atof(*Args[4]) : 0.4435f);

		// Default flip 1 (x mirrored), which is NOT the row the pB report named. That report scores on
		// `dark delta` and its winner, flip 2, filled 10.8 % of the frame: a frame that is mostly empty
		// has a dark neighbourhood because it has a specimen EDGE in it, and the metric cannot tell that
		// from a hole. Flip 1 filled 36.6 % and its image resolves individual fibre tows and the ply
		// crossing. Chosen by reading the images, which is what the pore report says to do when the
		// margin is built out of fill.
		const int32 Flip = (Args.Num() > 5 && Args[5].IsNumeric()) ? FMath::Clamp(FCString::Atoi(*Args[5]), 0, 7) : 1;
		const float Region = (Args.Num() > 6 && Args[6].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[6]), 0.005f, 1.f) : 0.08f;
		const float Pitch = (Args.Num() > 7 && Args[7].IsNumeric()) ? FCString::Atof(*Args[7]) : 15.f;
		const float Yaw = (Args.Num() > 8 && Args[8].IsNumeric()) ? FCString::Atof(*Args[8]) : 25.f;

		// 0.05 and 0.70 are not round numbers chosen for looks: ct_pore_band walked the low band down
		// and the enrichment held at ~2.5x from 0.30 to 0.05 while the surface kept collapsed 85.7 % ->
		// 4.1 %, then broke at 0.02 (1.87x, 0.3 %). 0.05 is the narrowest width that still selects.
		const float LowHi = (Args.Num() > 9 && Args[9].IsNumeric()) ? FCString::Atof(*Args[9]) : 0.05f;
		const float HighLo = (Args.Num() > 10 && Args[10].IsNumeric()) ? FCString::Atof(*Args[10]) : 0.70f;

		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.bHeroSweep = false;
		S.bDefectSweep = false;
		S.bPoreSweep = false;
		S.bBandZoom = true;
		S.bPerCellMask = true;			// the band hides surface, so the subject is not the same pixels twice
		S.ReferenceBitmap.Reset();
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryKeyValid = false;
		S.SweepEmissive = 0.f;
		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);

		if (!S.bSurfaceBoundsValid)
		{
			Ar.Logf(TEXT("[UnrealVis] the surface has no valid bounds -- a fraction of them means nothing."));
			return;
		}

		struct FBandCell { const TCHAR* Tag; const TCHAR* Label; bool bClear; float Lo, Hi; bool bIsolate; };
		const FBandCell Plan[] = {
			{ TEXT("noband"),   TEXT("no band"),                 true,  0.f,    0.f,    false },
			{ TEXT("lowhi"),    TEXT("low band highlighted"),    false, 0.f,    LowHi,  false },
			{ TEXT("lowiso"),   TEXT("low band isolated"),       false, 0.f,    LowHi,  true  },
			{ TEXT("highhi"),   TEXT("high band highlighted"),   false, HighLo, 1.f,    false },
			{ TEXT("highiso"),  TEXT("high band isolated"),      false, HighLo, 1.f,    true  },
		};

		auto MakeCell = [&](const FBandCell& Spec) -> FCtCell
		{
			FCtCell Cell;
			Cell.Emissive = S.EntryEmissive;
			Cell.bLeaveLightsAlone = true;			// the rig is the operator's, installed by Preset hero
			Cell.bSuppressSky = !S.bEntrySkyVisible;
			Cell.bAimAtFraction = true;
			Cell.AimFraction = Fraction;
			Cell.AimFlip = Flip;
			Cell.RegionFraction = Region;
			Cell.PosePitch = Pitch;
			Cell.PoseYaw = Yaw;
			Cell.bSetBand = true;
			Cell.bBandClear = Spec.bClear;
			Cell.BandLo = Spec.Lo;
			Cell.BandHi = Spec.Hi;
			Cell.bBandIsolate = Spec.bIsolate;
			Cell.BandHighlight = 1.f;
			Cell.Tag = Spec.Tag;
			Cell.Label = Spec.Label;
			return Cell;
		};

		// The warm-up, and it is the reason the reference is worth referencing. See FCtCell::bWarmUp.
		{
			FCtCell Warm = MakeCell(Plan[0]);
			Warm.bWarmUp = true;
			Warm.Tag = TEXT("warmup");
			Warm.Label = TEXT("warm-up (discarded)");
			S.Cells.Add(Warm);
		}

		for (const FBandCell& Spec : Plan)
		{
			S.Cells.Add(MakeCell(Spec));
		}

		{
			FCtCell Repeat = MakeCell(Plan[0]);
			Repeat.bDriftControl = true;
			Repeat.Tag = TEXT("noband_repeat");
			S.Cells.Add(Repeat);
		}

		S.PoseName = FString::Printf(TEXT("aimed, region %.1f %% of the longest axis"), Region * 100.f);

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		// Supersampled for the duration, restored in CtEndSweep on every exit path including aborts: a
		// sweep whose images do not look like the figure cannot be used to choose one.
		if (IConsoleVariable* Percent = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
		{
			S.SavedScreenPercentage = Percent->GetFloat();
			S.bSavedScreenPercentageValid = true;
			Percent->Set(200.f, ECVF_SetByConsole);
		}

		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] no game viewport: the images will be written but not scored."));
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] CT band zoom '%s': aim (%.4f, %.4f, %.4f) flip %d, region %.1f %% of the "
			"longest axis, bands 0.00-%.2f and %.2f-1.00, %d cells (1 warm-up + 5 + repeat) x %d frames, "
			"supersampled to 200 %%. Subject threshold luma %.0f (%s). %s Module built %s. "
			"LEAVE THE CAMERA ALONE."),
			*S.RunLabel, Fraction.X, Fraction.Y, Fraction.Z, Flip, Region * 100.f, LowHi, HighLo,
			S.Cells.Num(), S.SampleFrames, S.SubjectLuma,
			S.bEntrySkyVisible ? TEXT("sky up") : TEXT("sky suppressed, black backdrop"),
			*S.PlaneAtStart.TrimStartAndEnd().Left(120), *BuildStamp);
	}));

// -------------------------------------------------------------------------------------------------
// THE POSE ON ITS OWN, because a sweep cannot take the keeper shot.
//
// CtBandZoom renders at 1423x889; the figure wants HighResShot. That means the operator has to put the
// camera back on the aimed pose by hand between the sweep and the capture -- and the three shots taken
// that way on 5 Aug came back framing the WHOLE specimen against a lit backdrop, which is the studio
// pose, not this one. Three usable-looking images of the wrong thing.
//
// So this command does the aiming, and then says out loud what the render is about to be: which camera
// the engine will photograph, whether the backdrop is up, where the section is, what the band holds,
// and at what screen percentage. Every one of those silently decides the picture, and the failure mode
// is not an error message -- it is a plausible image. `unrealvis.CtAim` with no arguments reports the
// state without moving anything.
// -------------------------------------------------------------------------------------------------
/**
 * Everything that silently decides the picture, in one report.
 *
 * `Ar` is optional: a console command passes its own output device, a deferred read has none left and
 * gets the log. Same lines either way, so the two paths cannot drift apart.
 */
static void CtReportPose(UWorld* World, const FBox& Bounds, FOutputDevice* Ar)
{
	FString ViewTargetName = TEXT("none (is the game running?)");
	FVector CamLocation(ForceInit);
	FRotator CamRotation(ForceInit);
	if (const APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr)
	{
		if (const AActor* ViewTarget = Controller->GetViewTarget())
		{
			ViewTargetName = ViewTarget->GetName();
		}
		Controller->GetPlayerViewPoint(CamLocation, CamRotation);
	}

	float ScreenPercentage = -1.f;
	if (const IConsoleVariable* Percent = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
	{
		ScreenPercentage = Percent->GetFloat();
	}

	FVector2D ViewportSize(0.f, 0.f);
	if (GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->GetViewportSize(ViewportSize);
	}

	const FCtProjected Framing = CtProjectedFraming(World, Bounds);

	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("[UnrealVis] view target '%s' at (%.0f, %.0f, %.0f) looking (%.1f, %.1f), "
		"viewport %.0fx%.0f at %.0f %% screen percentage."),
		*ViewTargetName, CamLocation.X, CamLocation.Y, CamLocation.Z, CamRotation.Pitch,
		CamRotation.Yaw, ViewportSize.X, ViewportSize.Y, ScreenPercentage));
	Lines.Add(FString::Printf(TEXT("[UnrealVis] backdrop: %s. %s"),
		CtSkyVisible(World) ? TEXT("SKY UP -- a lit backdrop, which is the studio look and not the "
			"sectioned one") : TEXT("sky suppressed, black"),
		*CtDescribePlane(World).TrimStartAndEnd()));
	Lines.Add(FString::Printf(TEXT("[UnrealVis] %s"), *CtDescribeBand(World).TrimStartAndEnd()));
	if (Framing.bValid)
	{
		Lines.Add(FString::Printf(TEXT("[UnrealVis] the whole specimen would project %.0f %% x %.0f %% of the "
			"frame with %d/8 corners on screen -- an aimed view has FEWER than 8 and a box wider than the frame."),
			Framing.WidthFrac * 100.f, Framing.HeightFrac * 100.f, Framing.CornersOnScreen));
	}

	for (const FString& Line : Lines)
	{
		if (Ar) { Ar->Logf(TEXT("%s"), *Line); }
		else     { UE_LOG(LogTemp, Display, TEXT("%s"), *Line); }
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtAimCommand(
	TEXT("unrealvis.CtAim"),
	TEXT("Put the camera on the CtBandZoom pose and report what the next capture will contain. "
		 "Usage: unrealvis.CtAim [fx] [fy] [fz] [flip, default 1] [region, default 0.08] "
		 "[pitch, default 15] [yaw, default 25]. With no arguments it reports and does not move."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		FBox Bounds(ForceInit);
		if (!CtSurfaceBounds(World, Bounds))
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		bool bMoved = false;
		if (Args.Num() >= 3)
		{
			bMoved = true;
			const FVector Fraction(FCString::Atof(*Args[0]), FCString::Atof(*Args[1]), FCString::Atof(*Args[2]));
			const int32 Flip = (Args.Num() > 3 && Args[3].IsNumeric()) ? FMath::Clamp(FCString::Atoi(*Args[3]), 0, 7) : 1;
			const float Region = (Args.Num() > 4 && Args[4].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[4]), 0.005f, 1.f) : 0.08f;
			const float Pitch = (Args.Num() > 5 && Args[5].IsNumeric()) ? FCString::Atof(*Args[5]) : 15.f;
			const float Yaw = (Args.Num() > 6 && Args[6].IsNumeric()) ? FCString::Atof(*Args[6]) : 25.f;

			FVector Target(ForceInit);
			const bool bAimed = CtAimAtFraction(World, Bounds, Fraction, Flip, Region, Pitch, Yaw, Target);
			Ar.Logf(TEXT("[UnrealVis] aim (%.4f, %.4f, %.4f) flip %d -> world (%.0f, %.0f, %.0f), region "
				"%.1f %% of the longest axis, pitch %.0f, yaw %.0f%s"),
				Fraction.X, Fraction.Y, Fraction.Z, Flip, Target.X, Target.Y, Target.Z, Region * 100.f,
				Pitch, Yaw, bAimed ? TEXT("") : TEXT(" -- FAILED, the camera did not move"));
		}

		// What the picture will be made of. Reported whether or not the camera moved, because the pose
		// is only one of the five things that decide it.
		//
		// WHEN THE CAMERA MOVED, THE REPORT WAITS A FRAME, and that is not a nicety. Two attempts stand
		// behind this line. Reading in the same call returns the PREVIOUS frame's camera outright
		// (5 Aug, `UnrealVis.log:1340,1354`): the first call reported the studio pose it had just left,
		// 8/8 corners on screen, and an identical second call reported the aimed one at 4/8 -- the
		// self-check that exists to catch a wrong pose was raising the alarm on a correct one.
		// `PlayerCameraManager->UpdateCamera(0)` fixed the LOCATION and not the ROTATION, because the
		// control rotation reaches the camera through the pawn's own tick: the same run then reported
		// the right place with last frame's angles, hence 231 % x 457 % where a settled read says
		// 111 % x 375 %. A check that cries wolf is worse than no check, and a check that cries the
		// wrong NUMBER is the same defect wearing a plausible face. So the report is taken from a frame
		// that has actually been through the engine, which is the only state a capture will ever see.
		if (bMoved)
		{
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
				[WeakWorld = TWeakObjectPtr<UWorld>(World)](float) -> bool
				{
					if (UWorld* W = WeakWorld.Get())
					{
						FBox B(ForceInit);
						if (CtSurfaceBounds(W, B))
						{
							CtReportPose(W, B, nullptr);
						}
					}
					return false; // one shot
				}), 0.f);
			Ar.Logf(TEXT("[UnrealVis] the camera moved -- the state below is read on the NEXT frame."));
		}
		else
		{
			CtReportPose(World, Bounds, &Ar);
		}
	}));

// -------------------------------------------------------------------------------------------------
// THE SCALE BAR, computed from the pose instead of drawn by eye.
//
// A materials figure without a scale bar says nothing a materials scientist can use, and a scale bar
// placed by eye is a fabricated measurement. Both ends of the conversion are known exactly:
//
//   - the PHYSICAL end. The isosurface bounding box is (981, 957, 629) voxels at 1.0376 um/voxel
//     (measured 5 Aug from the volume; the ratios agree with the exported mesh's own bounds --
//     1 : 0.9755 : 0.6412 against 1 : 0.9757 : 0.6404 -- to 0.13 %, so the mesh carries the specimen
//     undistorted). Longest axis = 1017.9 um.
//   - the SCREEN end. Project two points a known world distance apart at the depth being looked at,
//     and count the pixels between them.
//
// Nothing here is inferred from the actor's scale or from a level constant: the world span is read
// from the surface bounds the engine actually has, and the pixels are counted through the same
// projection the renderer used. Run it AFTER unrealvis.CtAim -- the answer is a property of the pose.
// -------------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtScaleCommand(
	TEXT("unrealvis.CtScale"),
	TEXT("Micrometres per screen pixel for the current view, and the scale bar lengths that follow "
		 "from it. Usage: unrealvis.CtScale [physical longest span in um, default 1017.9] "
		 "[fx] [fy] [fz] [flip, default 1] -- the fraction is the point being looked at, defaulting "
		 "to the B2 aim. Run it after unrealvis.CtAim."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		if (!Controller)
		{
			Ar.Logf(TEXT("[UnrealVis] no player controller -- is the game running?"));
			return;
		}

		FBox Bounds(ForceInit);
		if (!CtSurfaceBounds(World, Bounds))
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world."));
			return;
		}

		const float PhysicalSpanMicrons = (Args.Num() > 0 && Args[0].IsNumeric()) ? FCString::Atof(*Args[0]) : 1017.9f;
		FVector Fraction(
			(Args.Num() > 3 && Args[1].IsNumeric()) ? FCString::Atof(*Args[1]) : 0.2976f,
			(Args.Num() > 3 && Args[2].IsNumeric()) ? FCString::Atof(*Args[2]) : 0.1282f,
			(Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 0.4435f);
		const int32 Flip = (Args.Num() > 4 && Args[4].IsNumeric()) ? FMath::Clamp(FCString::Atoi(*Args[4]), 0, 7) : 1;
		if (Flip & 1) { Fraction.X = 1.f - Fraction.X; }
		if (Flip & 2) { Fraction.Y = 1.f - Fraction.Y; }
		if (Flip & 4) { Fraction.Z = 1.f - Fraction.Z; }

		const FVector Size = Bounds.GetSize();
		const double WorldSpanUU = Size.GetMax();
		const double MicronsPerUU = PhysicalSpanMicrons / FMath::Max(WorldSpanUU, 1.0);

		FVector2D ViewportSize(0.f, 0.f);
		if (GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->GetViewportSize(ViewportSize);
		}
		if (ViewportSize.X < 1.f)
		{
			Ar.Logf(TEXT("[UnrealVis] no viewport size."));
			return;
		}

		// The scale is only constant across the frame under an orthographic projection; under
		// perspective it is a property of a DEPTH. The depth that matters is the one being looked at,
		// so the probe sits on the aimed point and is measured across the screen, not into it.
		FVector CamLocation(ForceInit);
		FRotator CamRotation(ForceInit);
		// A scale measured through last frame's camera is a scale for a picture nobody took. This only
		// settles the LOCATION -- the rotation arrives through the pawn's tick, which is why CtAim defers
		// its whole report by a frame instead. Here it is enough: the scale is a function of the DISTANCE
		// to the aimed point, and the command is documented to run after the aim, hence a frame later.
		if (Controller->PlayerCameraManager)
		{
			Controller->PlayerCameraManager->UpdateCamera(0.f);
		}
		Controller->GetPlayerViewPoint(CamLocation, CamRotation);

		const FVector Target = Bounds.Min + FVector(Fraction.X * Size.X, Fraction.Y * Size.Y, Fraction.Z * Size.Z);
		const FVector Right = FRotationMatrix(CamRotation).GetUnitAxis(EAxis::Y);
		const double ProbeUU = FMath::Max(WorldSpanUU * 0.01, 1.0);

		FVector2D ScreenA, ScreenB;
		if (!Controller->ProjectWorldLocationToScreen(Target - Right * ProbeUU, ScreenA)
			|| !Controller->ProjectWorldLocationToScreen(Target + Right * ProbeUU, ScreenB))
		{
			Ar.Logf(TEXT("[UnrealVis] the probe did not project -- is the aimed point behind the camera?"));
			return;
		}

		const double ProbePixels = FVector2D::Distance(ScreenA, ScreenB);
		if (ProbePixels < 1.0)
		{
			Ar.Logf(TEXT("[UnrealVis] the probe collapsed to %.2f px -- too far to measure."), ProbePixels);
			return;
		}

		const double MicronsPerPixel = (2.0 * ProbeUU * MicronsPerUU) / ProbePixels;
		const double FrameMicrons = MicronsPerPixel * ViewportSize.X;

		Ar.Logf(TEXT("[UnrealVis] surface spans %.0f uu <-> %.1f um => %.4f um/uu. Viewport %.0fx%.0f."),
			WorldSpanUU, PhysicalSpanMicrons, MicronsPerUU, ViewportSize.X, ViewportSize.Y);
		Ar.Logf(TEXT("[UnrealVis] at the aimed depth: **%.4f um/px**, frame is **%.1f um** wide "
			"(%.1f um tall)."), MicronsPerPixel, FrameMicrons, MicronsPerPixel * ViewportSize.Y);

		// HighResShot multiplies the pixels, so a bar quoted in pixels has to say at which capture.
		Ar.Logf(TEXT("[UnrealVis] HighResShot 2 doubles the pixels: %.4f um/px on a %.0fx%.0f image, "
			"same %.1f um of specimen."), MicronsPerPixel * 0.5, ViewportSize.X * 2.f, ViewportSize.Y * 2.f,
			FrameMicrons);

		// Whichever round bar lands nearest 15 % of the frame is the one to draw.
		const double Candidates[] = { 5.0, 10.0, 20.0, 25.0, 50.0, 100.0, 200.0, 500.0 };
		double Best = 0.0, BestError = TNumericLimits<double>::Max();
		for (double Bar : Candidates)
		{
			const double Share = Bar / FMath::Max(FrameMicrons, 1e-6);
			Ar.Logf(TEXT("[UnrealVis]   %6.0f um = %7.1f px at 1x, %7.1f px at HighResShot 2 (%.1f %% of width)"),
				Bar, Bar / MicronsPerPixel, Bar / (MicronsPerPixel * 0.5), Share * 100.0);
			if (FMath::Abs(Share - 0.15) < BestError) { BestError = FMath::Abs(Share - 0.15); Best = Bar; }
		}
		Ar.Logf(TEXT("[UnrealVis] draw the **%.0f um** bar: nearest to 15 %% of the frame width."), Best);
	}));

// -------------------------------------------------------------------------------------------------
// THE DEFECT CASE (B2), and the one constraint it is not allowed to walk past.
//
// §P measured two things about the low band and both are true: it is enriched in pore surface by 2.49x
// against the outer wall, AND it holds 85.7 % of all surface. An enrichment is a statement about a
// ratio; a figure shows absolutes. "Turn the low band on and the defects light up" is therefore a
// reading the measurement does not support, and it is the reading a caption falls into by default.
//
// So this sweep varies cut depth x band and reports, per cell, HOW MUCH OF THE PICTURE THE BAND
// REPAINTS -- differenced against a reference frame that is cut but unbanded. If that number comes
// back at 85 %, the figure has to say enrichment; if it comes back small on this section, that is a
// property of the section and the caption has to name the cut. Either way it is measured, in the same
// table as the image, and not argued.
// -------------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtDefectSweepCommand(
	TEXT("unrealvis.CtDefectSweep"),
	TEXT("Cut depth x band at one pose, for the defect figure. Reports per cell how much of the subject "
		 "the band repaints against a cut-but-unbanded reference -- the only column that says what the "
		 "band did to the picture. "
		 "Usage: unrealvis.CtDefectSweep <label> [frames, default 30] [fill, default 0.55] "
		 "[pitch, default 10] [yaw, default 0] [band hi, default 0.30] [cut fraction ...]. "
		 "Default cuts 0.35 0.50 0.65. Each cut is shot three ways: no band, low band highlighted, low "
		 "band isolated. Apply 'unrealvis.Preset hero' first -- this command does not touch the lamps."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FCtSweepState& S = CtSweep();

		if (S.Phase != ECtPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a CT sweep is already running (unrealvis.CtShadeSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		TArray<UMaterialInstanceDynamic*> MIDs;
		CtCollectSurfaceMIDs(World, MIDs);
		if (MIDs.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no Nanite surface in this world -- load the CT dataset first "
				"('unrealvis.LoadDataset ct')."));
			return;
		}

		// BOTH LEVERS ARE CHECKED BEFORE THE FIRST CELL. A parameter the material does not declare is a
		// silent no-op in UE, so without this the run would produce a table of identical rows and a
		// verdict about a band that was never applied -- the exact shape of the failures of 4 Aug.
		FLinearColor PlaneProbe = FLinearColor::Black;
		float IsoProbe = 0.f;
		if (!CtReadVector(MIDs[0], TEXT("PlaneCenter"), PlaneProbe))
		{
			Ar.Logf(TEXT("[UnrealVis] the surface material does not declare 'PlaneCenter' -- there is no "
				"section to cut, and an interior view is the whole point of this figure."));
			return;
		}
		if (!CtReadScalar(MIDs[0], TEXT("IsoValue"), IsoProbe))
		{
			Ar.Logf(TEXT("[UnrealVis] the surface material does not declare 'IsoValue' -- the band would "
				"apply nothing and every cell would be the reference."));
			return;
		}

		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("b2");
		S.SampleFrames = (Args.Num() > 1 && Args[1].IsNumeric()) ? FMath::Max(5, FCString::Atoi(*Args[1])) : 30;
		// Closer than the hero by default: this figure is about what is INSIDE the material, so the
		// specimen is meant to overflow the frame rather than sit in it.
		const float Fill = (Args.Num() > 2 && Args[2].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[2]), 0.05f, 4.f) : 0.55f;
		const float Pitch = (Args.Num() > 3 && Args[3].IsNumeric()) ? FCString::Atof(*Args[3]) : 10.f;
		const float Yaw = (Args.Num() > 4 && Args[4].IsNumeric()) ? FCString::Atof(*Args[4]) : 0.f;
		const float BandHi = (Args.Num() > 5 && Args[5].IsNumeric()) ? FMath::Clamp(FCString::Atof(*Args[5]), 0.01f, 1.f) : 0.30f;

		TArray<float> Cuts;
		for (int32 Index = 6; Index < Args.Num(); ++Index)
		{
			if (Args[Index].IsNumeric()) { Cuts.Add(FMath::Clamp(FCString::Atof(*Args[Index]), 0.f, 1.f)); }
		}
		if (Cuts.Num() == 0)
		{
			Cuts = { 0.35f, 0.50f, 0.65f };
		}

		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();
		S.Mask.Reset();
		S.bMaskBuilt = false;
		S.bShotScored = false;
		S.bExposureProbe = false;
		S.bHeroSweep = false;
		S.bDefectSweep = true;
		S.bPerCellMask = true;			// the cut moves the subject between cells
		S.ReferenceBitmap.Reset();
		S.bEntrySkyVisible = CtSkyVisible(World);
		S.SubjectLuma = S.bEntrySkyVisible ? CtSubjectLumaThreshold : 8.f;	// see FCtSweepState::SubjectLuma
		S.bEntryKeyValid = false;
		S.SweepEmissive = 0.f;
		S.bEntryValid = CtReadScalar(MIDs[0], TEXT("EmissiveStrength"), S.EntryEmissive);
		S.LuxAtStart = CtSurveyLights(World, S.LightsAtStart);
		S.bSurfaceBoundsValid = CtSurfaceBounds(World, S.SurfaceBounds);
		S.PlaneAtStart = CtDescribePlane(World);
		S.BandAtStart = CtDescribeBand(World);

		if (!S.bSurfaceBoundsValid)
		{
			Ar.Logf(TEXT("[UnrealVis] the surface has no valid bounds -- the cut fraction has nothing to "
				"resolve against."));
			return;
		}

		// THREE CELLS PER CUT, and the first of the first cut is the reference every difference is taken
		// against. It is cut and unbanded: differencing against an INTACT frame would fold the section's
		// effect into the band's, and the section is not what this figure is asking about.
		for (float Cut : Cuts)
		{
			for (int32 Mode = 0; Mode < 3; ++Mode)
			{
				FCtCell& Cell = S.Cells.AddDefaulted_GetRef();
				Cell.Emissive = S.EntryEmissive;
				Cell.bLeaveLightsAlone = true;
				Cell.bSuppressSky = !S.bEntrySkyVisible;
				Cell.bSetPose = true;
				Cell.Fill = Fill;
				Cell.PosePitch = Pitch;
				Cell.PoseYaw = Yaw;
				Cell.bSetPlane = true;
				Cell.bPlaneOff = false;
				Cell.PlaneFraction = Cut;
				Cell.bSetBand = true;
				Cell.bBandClear = (Mode == 0);
				Cell.BandLo = 0.f;
				Cell.BandHi = BandHi;
				Cell.bBandIsolate = (Mode == 2);
				Cell.BandHighlight = 1.f;

				Cell.Label = FString::Printf(TEXT("cut %.0f %%, %s"), Cut * 100.f,
					Mode == 0 ? TEXT("no band") : (Mode == 1 ? TEXT("band highlighted") : TEXT("band isolated")));
			}
		}

		FCtCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		S.Cells.Add(Repeat);

		S.PoseName = FString::Printf(TEXT("interior, yaw %.0f pitch %.0f fill %.2f"), Yaw, Pitch, Fill);

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		if (GEngine && GEngine->GameViewport)
		{
			S.ScreenshotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddStatic(&CtOnScreenshotCaptured);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] no game viewport: the images will be written but not scored."));
		}

		S.Phase = ECtPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CtTickSweep), 0.f);

		const FString BuildStamp = FString::Printf(TEXT("%hs %hs"), __DATE__, __TIME__);
		Ar.Logf(TEXT("[UnrealVis] CT defect sweep '%s': %d cells (%d cut x 3 band modes + repeat) x %d frames, "
			"band 0.00-%.2f on |grad I|, fill %.2f, pitch %.0f, yaw %.0f, x range %.0f .. %.0f. "
			"Lighting untouched: %d light(s), %.1f lux. Module built %s. "
			"THIS ONE MOVES THE CAMERA AND THE BAND -- leave both alone until it reports done."),
			*S.RunLabel, S.Cells.Num(), Cuts.Num(), S.SampleFrames, BandHi, Fill, Pitch, Yaw,
			(float)S.SurfaceBounds.Min.X, (float)S.SurfaceBounds.Max.X,
			S.LightsAtStart, S.LuxAtStart, *BuildStamp);
	}));

static FAutoConsoleCommandWithWorldAndArgs GCtShadeSweepStopCommand(
	TEXT("unrealvis.CtShadeSweepStop"),
	TEXT("Abort a running CT shading sweep. The entry emissive, the rig scale and the frame cap are "
		 "restored; whatever completed is written out."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld*)
	{
		if (CtSweep().Phase != ECtPhase::Idle) { CtEndSweep(TEXT("stopped by request.")); }
	}));
