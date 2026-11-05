// UnrealVis -- presentation presets: the rendering configuration is DECLARED, not remembered.
//
// WHY THIS EXISTS. The same scene needs two configurations and they are NOT interchangeable:
//
//   MEASURE -- what the benchmarks ran with. Every point-cloud number in Data_Numbers (SS C-G)
//              is only valid for this configuration: PointSize 1.0, Square sprites, no normals,
//              no gap filling. Stated in Checklist SS1-quater.
//   HERO    -- what a figure needs. A still has no frame budget, so everything that costs frame
//              time and buys image quality is turned on (Implementation_Protocol SS6.0).
//
// Hand-tuning the Details panel of nine actors is neither reproducible nor reportable, and the
// levers sit in three different categories. This file makes each configuration ONE console
// command and -- the part that matters for the paper -- makes it PRINTABLE: unrealvis.LidarShow
// dumps the exact state that has to be declared next to the numbers.
//
// /!\ MEASURED CONSEQUENCE, not cosmetics: PointShape = Circle switches the component onto the
// MASKED base material (LidarPointCloudComponent.cpp:73) -- a different shader, with a discard.
// Changing the point shape therefore changes what the frame costs. A hero still and a
// measurement run are different scenes: never read a benchmark number off a hero configuration.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "VisualPreset.generated.h"

class UWorld;

/** Which of the two declared configurations to install. */
UENUM(BlueprintType)
enum class EUnrealVisRenderPreset : uint8
{
	/** The configuration the benchmarks were measured in. Restores it exactly. */
	Measure		UMETA(DisplayName = "Measure (benchmark configuration)"),
	/** The configuration figures are captured in. Costs frame time on purpose. */
	Hero		UMETA(DisplayName = "Hero (figure/still configuration)")
};

/**
 * Point-cloud appearance and still-capture configuration, applied and reported as a unit.
 * Everything here touches presentation only -- no optimization lever lives in this file.
 */
UCLASS()
class UNREALVIS_API UVisualPresetLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * "Let the regime choose the exposure." A sentinel rather than an overload because the right bias
	 * is a MEASURED property of what is loaded, not a preference: on micro-CT it is +8 EV and the
	 * bracket that found it also found that anything above +9 loses contrast again. A caller that
	 * passes a real number still wins -- this only decides what happens when nobody said.
	 *
	 * The value is outside the usable range on purpose: a bias of -1000 stops is not a figure anyone
	 * is trying to capture, so it cannot collide with an explicit request.
	 */
	static constexpr float EvRegimeDefault = -1000.f;

	/**
	 * Install one of the declared configurations on every LiDAR component in the world.
	 * @return number of components touched (0 = no point cloud in this world).
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static int32 ApplyLidarPreset(UObject* WorldContextObject, EUnrealVisRenderPreset Preset);

	/**
	 * Current appearance state of every LiDAR component, one line each, as text.
	 * This is the string that goes next to a figure or a table -- not a remembered claim.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString DescribeLidarComponents(UObject* WorldContextObject);

	/**
	 * What the frame actually costs on the data side: points the LOD selected, effective point budget,
	 * resident nodes, draw calls, and the asset totals they are a fraction of.
	 *
	 * WHY IT IS SEPARATE FROM APPEARANCE. Splat size, sprite shape and colour grading are properties of
	 * the configuration; how many points reach the renderer is a property of the configuration AND the
	 * camera. The same hero preset selects two million points from street level and a fraction of that
	 * from above, so a load figure quoted without the pose it was taken in is not a measurement.
	 *
	 * The verdict line is the point of the whole function: it says whether the point budget was the
	 * binding constraint on this frame. On a view that never fills it, raising r.LidarPointBudget is a
	 * no-op -- and a no-op that lands in a table looking like an optimization is exactly the kind of
	 * number this project has already had to retract once.
	 *
	 * Selected / nodes / draw calls come from the plugin's stat counters, which have no API and must be
	 * armed (`stat lidarpointcloud`, or unrealvis.LidarCounters which does it for one read). Unarmed,
	 * this reports them as NOT MEASURED -- never as zero.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString DescribeLidarLoad(UObject* WorldContextObject);

	/**
	 * How many points actually carry a baked normal. The guard that makes a normals figure checkable.
	 *
	 * PreferFacingNormal on a cloud whose normals are unset falls back to camera-facing, so "the bake was
	 * lost" and "the bake changes nothing visible" render the SAME image -- the exact ambiguity that made
	 * a clean gap-filling sweep produce eight photographs of one configuration. A normal that was never
	 * written is 127/127/127 (the struct's Reset value), which `IsValid()` tests for, so the question has
	 * a definite answer instead of an impression.
	 *
	 * Loads every node and walks all points: seconds on a 29 M cloud, and it dirties render data. A
	 * diagnostic, not something to call per frame.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString DescribeLidarNormalsCoverage(UObject* WorldContextObject);

	/**
	 * Where to put the camera, as a number instead of a taste.
	 *
	 * The point cloud looks like discs at street level and like a surface from above, and that is not a
	 * setting anyone chose: PointSize multiplies the LOCAL SAMPLE SPACING (the sprite's half-extent is
	 * PointSize * the served LOD's cell size, LidarPointCloudVertexFactory.ush:274), so a splat covers
	 * one sample by construction. What changes with the camera is how many pixels one sample covers.
	 *
	 * This projects the acquisition's spacing through the current FOV and resolution and returns the
	 * distance at which a sample falls under two pixels -- the point where the lattice stops being
	 * resolvable and the cloud reads as a closed surface. Placing the hero camera is then a measurement:
	 * keep the nearest surface beyond that distance.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString DescribeLidarSpacing(UObject* WorldContextObject);

	/**
	 * The same counters as numbers instead of prose, for anything that tabulates them per cell.
	 *
	 * @return false when the plugin's stat group is not armed -- which must be propagated as "not
	 *         measured" and never rendered as 0. See DescribeLidarLoad.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static bool GetLidarSelection(UObject* WorldContextObject, int64& OutSelectedPoints,
		int64& OutEffectiveBudget, int64& OutDrawCalls, int64& OutLoadedNodes);

	/**
	 * Arm the plugin's stat counters if they are not already armed.
	 * @return true if THIS call armed them, i.e. the caller now owns switching them off again.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static bool ArmLidarCounters(UObject* WorldContextObject);

	/** Switch the plugin's stat counters off. Only call it if ArmLidarCounters returned true. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static void DisarmLidarCounters(UObject* WorldContextObject);

	/**
	 * Set a single appearance lever on every LiDAR component, live. Exists so the hero look can
	 * be converged inside ONE Standalone session instead of one editor relaunch per value.
	 * Levers: pointsize, bias, gapfill, shape, coloration, orientation, saturation, contrast,
	 *         gamma, gain, intensity, scaling, castshadow.
	 * @return false if the lever name is unknown (reported, never silently ignored).
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static bool SetLidarLever(UObject* WorldContextObject, FName Lever, float Value);

	/**
	 * Still-capture CVar group: supersampling, locked exposure, no motion blur, full lighting.
	 * Every CVar is looked up by name and its absence is REPORTED -- the trap in
	 * Implementation_Protocol SS3.5 was a command that ran and did nothing.
	 * @param bEnable false restores the values captured when the preset was installed.
	 * @return human-readable report, one line per CVar.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation")
	static FString ApplyStillCVars(bool bEnable, int32 ScreenPercentage = 150);

	/**
	 * Bake per-point normals on the first cloud and switch sprites to PreferFacingNormal, so
	 * points are lit as surfaces instead of flat discs (Checklist SS1-quater, the main visual
	 * lever for the LiDAR figure).
	 *
	 * Asynchronous. MEASURED 3 Aug: **33 s** for 29,219,684 points -- this comment previously said
	 * "minutes", which was an estimate and was wrong by an order of magnitude. Quality/noise tolerance come from
	 * Project Settings -> Lidar Point Cloud. Normals live in the ASSET: to keep them, save the
	 * cloud in the editor afterwards. Baking changes the shading of every point, so measurement
	 * runs taken before the bake are no longer comparable.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static bool BakeLidarNormals(UObject* WorldContextObject);

	/**
	 * Install a declared configuration on WHATEVER dataset is loaded. Same dispatch shape as
	 * UBandDispatchLib::ApplyBand: detect the regime, route to what "presentation" means there.
	 *
	 * ApplyLidarPreset above is point-cloud only, so the CT and molecular figures had no declared
	 * configuration at all -- which is the gap that let the CT specimen be captured with the defect
	 * highlighter on and the exposure drifting, and nobody could say afterwards what settings the
	 * capture used.
	 *
	 * Everything routed here is PRESENTATION: it may cost frame time (Hero does, deliberately), but it
	 * is never an optimization and never enters the optimization matrix. The report string is what goes
	 * in the figure caption.
	 */
	/**
	 * @param Ev100  Manual exposure bias in EV STOPS the hero preset locks to. It has to be settable
	 *               because the right value is a property of the SCENE, not of the preset: the same
	 *               point cloud needs one exposure from above and another from street level.
	 *
	 *               Leave it at EvRegimeDefault to get the value MEASURED for the regime that is
	 *               loaded. On micro-CT that is +8 EV with the exposure pass on, the maximum of a
	 *               bracket of ten (Data_Numbers SS N.13): standard deviation 24.09 -> 41.41, no
	 *               saturated pixels, and 19.86 ms against 19.83 -- the readability is free. It is a
	 *               default rather than something the operator has to remember, because a figure
	 *               captured two stops into the shoulder is what this project already shipped once.
	 */
	// The default is written as a literal because UnrealHeaderTool cannot parse a named constant in a
	// UFUNCTION default ("C++ Default parameter not parsed"). The static_assert below is what keeps the
	// literal and EvRegimeDefault from drifting apart, since nothing else would notice if they did.
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "Ev100"))
	static FString ApplyPreset(UObject* WorldContextObject, EUnrealVisRenderPreset Preset, float Ev100 = -1000.f);

	/**
	 * Flip between the two declared configurations and return the label of the one now installed.
	 *
	 * It exists so the panel can carry this switch as ONE node: a button that stores its own bool,
	 * branches on it and formats its own caption is four nodes and three chances to get the polarity
	 * backwards, and the state would then live in the widget -- where a console call to
	 * unrealvis.Preset could not see it and the two would drift apart. The active preset is held
	 * here, next to the code that installs it, so button and console agree by construction.
	 *
	 * The caption names the configuration that IS installed, not the one a click would install:
	 * a figure has to be able to quote what it was captured in.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FText TogglePreset(UObject* WorldContextObject, EUnrealVisRenderPreset& OutNowActive);

	/** The configuration currently installed. Measure until something installs otherwise. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Presentation")
	static EUnrealVisRenderPreset GetCurrentPreset();

	/** Caption for a preset, so a button initialised at construction reads the same as after a click. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Presentation")
	static FText GetPresetLabel(EUnrealVisRenderPreset Preset);

	/**
	 * Screen-space ambient occlusion, applied to the world's post-process and REPORTED.
	 *
	 * Why it deserves a call of its own: contact shading is what separates a field of spheres from a
	 * legible molecular surface, and it is the single largest visual return on the molecular regime.
	 *
	 * THE CONSTRAINT THAT MATTERS, AND IT IS NOT A BUG: when Lumen owns dynamic global illumination
	 * the SSAO pass does not run -- Lumen supplies its own occlusion through screen traces. So SSAO
	 * requires r.DynamicGlobalIlluminationMethod 0. On the molecular regime that costs nothing to
	 * satisfy, because Lumen is already the thing being switched OFF there (it is the 14.6x lever, and
	 * the base pass is 0.15 ms). The cheap lighting configuration and the good-looking one coincide.
	 * This function CHECKS that CVar and says so rather than installing settings that never run.
	 *
	 * @param RadiusUU  Occlusion radius in world units. 0 = derive it from the molecule's own measured
	 *        scale (about one van der Waals radius), which is the size contact shading has to resolve.
	 *        A radius picked by eye is the difference between shading that reads as geometry and
	 *        shading that reads as dirt.
	 * @param bEnable   false restores the settings captured when it was installed.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString ApplyAmbientOcclusion(UObject* WorldContextObject, bool bEnable,
		float Intensity = 0.7f, float RadiusUU = 0.f);

	/**
	 * Pin the exposure to a fixed value instead of letting the eye adaptation chase the scene.
	 *
	 * This is a REPRODUCIBILITY lever before it is a look. With auto-exposure on, two stills of the same
	 * dataset taken from two camera positions are graded differently, so brightness stops being a
	 * property of the render and becomes a property of where the camera happened to be -- and no caption
	 * can repair that afterwards. r.EyeAdaptationQuality 0 in the still group does the same thing by
	 * CVar; this writes it into the post-process as well, so it holds even when the still group is off
	 * and it is visible in the settings a reader could inspect.
	 *
	 * @param Ev100  Exposure BIAS in EV stops. The scale is logarithmic and signed, and the sign is the
	 *               opposite of what this comment used to claim: higher is BRIGHTER, +1 doubles the
	 *               light and -1 halves it. The mistake is worth naming because for eleven rounds the
	 *               CT figure was pushed the wrong way looking for shading that a brighter frame would
	 *               have shown.
	 * @param bEnable false restores the post-process snapshot taken when the hero block was installed.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString LockExposure(UObject* WorldContextObject, bool bEnable, float Ev100 = 1.f);

	/**
	 * Studio backdrop: suppress the atmosphere for an OBJECT shot, restore it for a LANDSCAPE one.
	 *
	 * Measured consequence, not taste. The micro-CT specimen was captured through the level's
	 * ExponentialHeightFog and SkyAtmosphere, which washed a viridis surface into flat lavender and
	 * destroyed the contrast the defect band exists to show. A specimen is an object on a table: fog is
	 * distance haze, and there is no distance in the shot. The point cloud is the opposite case -- an
	 * AHN tile IS a landscape -- so this is never applied there.
	 *
	 * Only actors this call actually hid are restored, so an actor the level author had already hidden
	 * does not come back switched on.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString SetStudioBackdrop(UObject* WorldContextObject, bool bStudio);

	/**
	 * Capture the SAME pose twice: once clean for the figure, once with the overlay for the measurement.
	 *
	 * Implementation_Protocol §3.9 is the reason this is one command and not two: the stat overlay covers
	 * the image, so a figure and its measurement cannot be the same capture -- and if they are taken as
	 * two separate manual actions they drift, because nothing stops the camera moving between them. Here
	 * the second shot is scheduled from the first, so the pair is identical by construction.
	 *
	 * Files land in <Project>/Saved/Screenshots/UnrealVis as <label>_NO-OVERLAY.png and <label>_STATS.png.
	 * Resolution is the live render target, i.e. the window multiplied by r.ScreenPercentage -- reported,
	 * never assumed, because that factor is exactly what a reader needs to interpret pixel counts.
	 *
	 * Does NOT switch the stat overlay on: which counters a measurement shows is a measurement decision,
	 * not a capture one. Turn them on first.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Presentation", meta = (WorldContext = "WorldContextObject"))
	static FString CaptureFigurePair(UObject* WorldContextObject, const FString& Label);
};
