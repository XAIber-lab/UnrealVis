// UnrealVis — impostor instancer. Replaces the per-atom StaticMeshComponent /
// per-bond SplineMeshComponent spawning with two HierarchicalISMs (one draw each),
// feeding per-instance custom data consumed by M_AtomImpostor / M_BondImpostor.
//
// Custom-data layout:
//   Atoms (7 floats): [0]=radius, [1..3]=RGB, [4..6]=centre(world)
//   Bonds (10 floats): [0]=radius, [1..3]=RGB, [4..6]=P0(world), [7..9]=P1(world)
#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "AtomInstancer.generated.h"

class UHierarchicalInstancedStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;
class USplineMeshComponent;

/**
 * Which molecular representation to install. This is a REPRESENTATION choice, not an optimization:
 * it belongs in the separate column of the taxonomy and must never be reported as a speed-up.
 *
 * Why it matters for the figures: at assembly scale ball-and-stick is the wrong idiom and reads as a
 * hairball. The field renders large assemblies space-filling (cellVIEW, Mol*), because at 10^5-10^6
 * atoms the sticks carry no information and the merged van der Waals surface carries shape.
 */
UENUM(BlueprintType)
enum class EMolRepresentation : uint8
{
	/** Small radii + bonds. Correct for a single small structure, wrong for an assembly. */
	BallAndStick	UMETA(DisplayName = "Ball-and-stick (small structures)"),
	/** Full van der Waals radii, bonds hidden. The idiom for assemblies. */
	SpaceFilling	UMETA(DisplayName = "Space-filling / van der Waals (assemblies)")
};

/**
 * One row of the colour key that belongs next to a molecular figure.
 *
 * WHY IT IS DATA AND NOT A UMG PANEL SOMEONE TYPES. A legend authored by hand is a second source of
 * truth for the palette: the moment the encoding changes -- a different colouring mode, a structure
 * whose subunit split lands differently, an element the file does not contain -- the key keeps
 * asserting the old mapping and the figure carries a caption that contradicts its own pixels. Each
 * Colour* call therefore fills this from the colours it actually wrote and the atoms it wrote them
 * to, so the key cannot describe a colouring that was not applied.
 *
 * The counts are part of the row on purpose: "blue = large subunit" is a claim, "blue = large
 * subunit, 89,412 atoms, 62 %" is the same claim with its evidence attached, and it costs nothing
 * because the colouring pass has already counted.
 */
USTRUCT(BlueprintType)
struct FMolLegendEntry
{
	GENERATED_BODY()

	/** What the colour means: an element symbol, "Large subunit", ... */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	FString Label;

	/** Exactly the colour written into per-instance custom data [1..3] for these atoms. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	FLinearColor Colour = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	int32 AtomCount = 0;

	/** Share of the loaded atoms, 0..1. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	float Fraction = 0.f;
};

UCLASS(ClassGroup=(UnrealVis), meta=(BlueprintSpawnableComponent))
class UNREALVIS_API UAtomInstancer : public USceneComponent
{
	GENERATED_BODY()

public:
	UAtomInstancer();

	/** Unit quad billboarded by the impostor material (default: engine Plane). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	UStaticMesh* QuadMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	UMaterialInterface* AtomMaterial;

	/**
	 * BASELINE A/B (R1.1). When true, atoms render as solid sphere meshes (the naive static-mesh
	 * look) instead of impostor quads, through the SAME HISM — the only variable is the
	 * representation. Flip in Details, re-run, compare tris/GPU: that is the honest before/after.
	 * Sphere instances are scaled to the atom radius (from mesh bounds) so both modes match size.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	bool bBaselineSphereMode = false;

	/** Sphere mesh used when bBaselineSphereMode is true (default: engine EditorSphere, 3968 tris). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	UStaticMesh* SphereMesh;

	/** Material for the sphere baseline (default: M_Atom). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	UMaterialInterface* SphereMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "UnrealVis|Impostor")
	UMaterialInterface* BondMaterial;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "UnrealVis|Impostor")
	UHierarchicalInstancedStaticMeshComponent* AtomISM;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "UnrealVis|Impostor")
	UHierarchicalInstancedStaticMeshComponent* BondISM;

	/** Clears all atom and bond instances. Call before (re)building a molecule. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Impostor")
	void ResetInstances();

	/**
	 * Adds one atom. Returns the instance index. WorldPosition/Radius in world units.
	 *
	 * @param Scalar  Per-atom confidence scalar -- the B-factor. OPTIONAL, defaults to 0.
	 *   Pass it and the whisker band works with no further setup. The spawning Blueprint already
	 *   parses this value (it feeds it to the material as Custom Primitive Data 0, named
	 *   "Temperature"), so wiring it here is one extra pin, and the alignment is exact BY
	 *   CONSTRUCTION: scalar and instance are created in the same call.
	 *   Leave it at 0 and the band falls back to re-reading the .pdb, which has to guess which
	 *   records the Blueprint kept -- on 1EQU the spawner instances 1894 atoms out of 4488 records
	 *   and no standard record filter reproduces that number, so the fallback correctly refuses.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Impostor")
	int32 AddAtom(const FVector& WorldPosition, float Radius, const FLinearColor& Color, float Scalar = 0.f);

	/** Adds one bond between two atom centres (world space). Returns the instance index. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Impostor")
	int32 AddBond(const FVector& Start, const FVector& End, float Radius, const FLinearColor& Color);

	/** Sets per-instance distance culling on both ISMs. Start=End=0 disables it (ablation baseline). */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Impostor")
	void SetCullDistance(int32 StartCull, int32 EndCull);

	// -----------------------------------------------------------------------------------------
	// PER-ATOM SCALAR + BAND (the whisker on the molecular regime).
	//
	// The field-standard per-atom confidence scalar is the B-factor: crystallographic positional
	// disorder. It is NOT carried by AddAtom -- the molecule is built from a Blueprint that passes
	// position/radius/colour only -- and it appears nowhere else in this module. So it is read back
	// from the same .pdb the Blueprint spawned from and aligned BY INSTANCE INDEX.
	//
	// Alignment is VERIFIED, never assumed: the loader tries the standard record filters (ATOM only,
	// ATOM+HETATM, with and without hydrogens and waters) and accepts a file only when one of them
	// yields EXACTLY the instance count already in the HISM. A mismatch is refused with both counts
	// printed. Silently accepting a near-miss would colour the band by the wrong atoms and look
	// perfectly plausible on screen -- the SS 3.4 failure mode, in the one place it would be invisible.
	//
	// HIDING an atom sets its custom data [0] (radius) to zero: the impostor material builds the
	// billboard corners from that radius in WPO, so zero collapses the quad to a point and nothing
	// rasterises. The transform is untouched, so restoring is exact. In sphere-baseline mode the
	// instance scale is zeroed instead, because there the radius lives in the transform.
	// -----------------------------------------------------------------------------------------

	/** True when a per-atom scalar is present, aligned with the instances, and not degenerate. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band")
	bool HasPerAtomScalar() const;

	/** Where the scalar came from: "spawner" (passed to AddAtom) or the .pdb filename. For the readout. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band")
	FString GetScalarSource() const;

	/**
	 * Load the per-atom scalar from a specific .pdb.
	 * @param bOccupancy  false = B-factor (cols 61-66), true = occupancy (cols 55-60).
	 * @return false if no record filter reproduced the instance count; OutInfo says which counts were seen.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band")
	bool LoadPerAtomScalarFromPdb(const FString& PdbPath, bool bOccupancy, FString& OutInfo);

	/**
	 * Find the .pdb that matches the loaded molecule by atom count, under <Project>/Data/Molecular.
	 * Exists so the band works with no Blueprint change: the spawn path never told us which file it read.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band")
	bool AutoLoadPerAtomScalar(bool bOccupancy, FString& OutInfo);

	/**
	 * Keep atoms whose scalar falls inside the band, hide the rest. Bonds follow their endpoints:
	 * a bond survives only if BOTH the atoms it connects did, otherwise the isolated region would
	 * be drawn hanging off sticks that lead into hidden data.
	 *
	 * @param bPercentile  Handles are percentiles of the empirical distribution (default) rather than
	 *        fractions of the range. Same reason as the point cloud: B-factor distributions are
	 *        skewed, so a linear map wastes most of the handle travel on a few outlying atoms.
	 * @return atoms left visible.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band")
	int32 ApplyScalarBand(float NormMin, float NormMax, bool bPercentile, bool bInvert,
		float& OutAbsMin, float& OutAbsMax);

	/** Restore every atom and bond to its authored radius. The benchmark baseline. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band")
	void ClearScalarBand();

	/** Measured range and sample count of the loaded scalar. Zero count = nothing loaded. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band")
	void GetScalarStats(float& OutMin, float& OutMax, int32& OutCount) const;

	/** Atoms currently visible (radius not zeroed) and atoms in total. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band")
	void GetAtomCounts(int32& OutVisible, int32& OutTotal) const;

	// -----------------------------------------------------------------------------------------
	// ELEMENT RECOVERY (the R1.3 / R1.16 fix). Measured 27 Jul: the spawning Blueprint passes
	// CONSTANTS to AddAtom -- radius 0.320 for all 1894 atoms, colour (1,1,1) for all 1894. So the
	// molecule has no van der Waals scale and no CPK colouring, in any figure. The element is not
	// lost, though: it is in the .pdb, and the per-instance scalar the Blueprint DOES pass (the
	// B-factor) is an order-preserving SUBSEQUENCE of that file's records. Aligning the two recovers
	// the element per instance without touching the Blueprint -- and, as a by-product, identifies
	// exactly which records the spawner skipped, the question left open when no standard record
	// filter reproduced 1894 out of 4488.
	// -----------------------------------------------------------------------------------------

	/**
	 * Recovers the element of every atom from a .pdb by subsequence alignment on the per-instance
	 * scalar, then writes the CPK colour into custom data [1..3] and the van der Waals radius into
	 * [0]. Requires the scalar to have come from the spawner (exact); refuses otherwise.
	 * @param RadiusScale  world units per Angstrom. Default 0 = keep carbon at its current on-screen
	 *        size (0.320 / 1.70 A), so only the RELATIVE sizes change and nothing jumps.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool ApplyElementsFromPdb(const FString& PdbPath, float RadiusScale, FString& OutInfo);

	/** Same, searching <Project>/Data/Molecular for a file whose records contain this molecule. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool AutoApplyElements(float RadiusScale, FString& OutInfo);

	/**
	 * World units per Angstrom, MEASURED from the alignment, not assumed.
	 *
	 * Until now the only scale available was "keep carbon at whatever size it has now"
	 * (RadiusScale = 0 anchors to AtomRadii[0] / 1.70), which reproduces the authored ball-and-stick
	 * size and says nothing about the molecule's true size in the world. Space-filling needs the real
	 * factor, and guessing it would put the van der Waals surface at an arbitrary scale while looking
	 * entirely plausible on screen -- the SS 3.4 failure mode again.
	 *
	 * ApplyElementsFromPdb now fits it by least squares over consecutive matched atom pairs
	 * (world distance vs .pdb distance in Angstrom) and records the relative residual. A transform
	 * that is not a uniform scale shows up as a large residual and is REPORTED, not smoothed over.
	 *
	 * @return 0 before any successful element recovery.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Representation")
	float GetUuPerAngstrom() const { return MeasuredUuPerAngstrom; }

	/** Relative RMS residual of that fit, 0..1. Above ~0.05 the mapping is not a uniform scale. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Representation")
	float GetScaleFitResidual() const { return MeasuredScaleResidual; }

	/**
	 * Install a representation. Requires the elements to have been recovered first (the van der Waals
	 * radius and the measured scale both come from there); returns false with a reason otherwise.
	 *
	 * @param VdwFraction  Multiplier on the van der Waals radius. 1.0 = true space-filling (spheres
	 *        touch and merge, which is the point); ~0.3 is the conventional ball-and-stick ball.
	 *        Pass 0 to take the idiom's default.
	 *
	 * WARNING -- SpaceFilling HIDES THE BONDS, and on this project the bonds are 2460 loose
	 * SplineMeshComponents, i.e. 2460 draw calls (Findings SS A2-bis). So this call changes the
	 * geometry submitted, and any series measured with the bonds present is no longer comparable.
	 * That is a real saving, but it belongs to the representation column: report it as a consequence
	 * of choosing an idiom, never as an optimization the system applied.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool SetRepresentation(EMolRepresentation Representation, float VdwFraction, FString& OutInfo);

	/**
	 * Colour every atom by its .pdb chain identifier instead of by element.
	 *
	 * At assembly scale CPK is the wrong encoding: 93 k atoms of mostly C/N/O average out to a grey
	 * mass and the quaternary structure -- which is what the biologist is looking at -- disappears.
	 * Chain colouring is what makes subunit organisation legible, and it is the convention in every
	 * assembly figure in the field. Element colouring stays correct for close-ups.
	 *
	 * Palette is Okabe-Ito extended, cycled: chosen because it stays distinguishable for the common
	 * forms of colour-vision deficiency, which a hue ramp does not.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool ColourByChain(FString& OutInfo);

	/**
	 * Colour by SUBUNIT: two colours, derived from the geometry rather than from an annotation.
	 *
	 * Why it exists: chain colouring cannot carry a legend on this structure. 53 chains against an
	 * 8-colour palette means every colour returns six or seven times, so a "colour -> chain" key would be
	 * false. Two values are enumerable, and the two-value split is the one a structural biologist reads
	 * on a ribosome anyway -- small subunit, large subunit, and the interface between them.
	 *
	 * The split comes from a 2-means over the chain centroids, atom-weighted, seeded deterministically
	 * with the most distant pair. Not from chain names: a multi-file pdb bundle relabels chains per file,
	 * which is why MolLoad prefixes them. Deriving it also makes it CHECKABLE -- the lobe separation is
	 * measured against the within-lobe spread and reported, and a structure that does not separate is
	 * refused instead of being painted in two arbitrary colours.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool ColourBySubunit(FString& OutInfo);

	/** Restore CPK element colours after ColourByChain, without re-reading the file. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation")
	bool ColourByElement(FString& OutInfo);

	// -----------------------------------------------------------------------------------------
	// COLOUR KEY. Written by the Colour* calls above, read by the panel.
	// -----------------------------------------------------------------------------------------

	/**
	 * The key for the encoding that is currently on screen. EMPTY IS A RESULT, not a failure: chain
	 * colouring on this assembly cycles an 8-colour palette over 53 chains, so every colour returns
	 * six or seven times and a colour->chain key would be false. The note says so, and a panel that
	 * shows the note instead of inventing rows is reporting the limit of the encoding.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	TArray<FMolLegendEntry> ColourLegend;

	/** What the key is keyed on: "Element (CPK)", "Subunit (geometry-derived)", "Chain". */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	FString ColourLegendTitle;

	/** The caption sentence: how the split was obtained, or why there are no rows. Never empty. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Legend")
	FString ColourLegendNote;

	/**
	 * The key of the molecule loaded in this world, as one call, so a widget needs no reference to
	 * the component and no per-mode branch: bind a list to OutEntries and a text block to OutNote.
	 * @return false when no molecule is loaded, or when the encoding admits no key (OutNote says which).
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Legend", meta = (WorldContext = "WorldContextObject"))
	static bool GetColourLegend(UObject* WorldContextObject, TArray<FMolLegendEntry>& OutEntries,
		FString& OutTitle, FString& OutNote);

	/**
	 * Build the molecule from a .pdb DIRECTLY, replacing whatever the spawning Blueprint produced.
	 *
	 * WHY THIS EXISTS -- measured 28 Jul 2026, with a position match verified at 100 % and 0 duplicates,
	 * so this is a fact and not an inference: the Blueprint instances 55,604 atoms of
	 * 8b0x-pdb-bundle2.pdb, which is ONE CHAIN OUT OF 26, and keeps 1 phosphorus atom out of 2,867 --
	 * the RNA backbone of a ribosome is absent, along with 25 of its chains. The subset matches no
	 * chemical criterion, so it cannot be reproduced or justified; it can only be replaced.
	 *
	 * Everything this needs already existed for the recovery path: the fixed-column parser, the van der
	 * Waals table, the CPK table, and the world scale measured at exactly 1 uu per Angstrom. Loading the
	 * file ourselves is both simpler than deducing what the Blueprint kept and strictly better, because
	 * element, chain and B-factor are known at spawn time instead of being recovered afterwards.
	 *
	 * @param VdwFraction   Radius as a fraction of the van der Waals radius. 1.0 = space-filling,
	 *        ~0.3 = ball-and-stick. The authored value was 0.1882, i.e. 18.8 %, which is why the
	 *        molecule read as a haze of dots.
	 * @param UuPerAngstrom World units per Angstrom. 0 = use 1.0, which is what the spawner's own
	 *        placement measures at (instance[i] equals record[i] to four decimals).
	 * @param bIncludeWater  HOH/WAT records. Off by default: waters are not structure, and on this
	 *        bundle they are 8,092 records of pure occlusion.
	 * @param bIncludeHetatm HETATM records (ions, ligands, modified residues). ON by default: on a
	 *        ribosome the Mg2+ and K+ ions are structural, not decoration.
	 * @param bAppend       Add to what is already loaded instead of clearing. This is how a multi-file
	 *        pdb-bundle entry is assembled into one structure.
	 *
	 * Alternate conformations (altLoc) are collapsed to the first: keeping them would draw two atoms in
	 * one place, which is invisible on screen and doubles the local density.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Representation",
		meta = (AdvancedDisplay = "UuPerAngstrom,bIncludeWater,bIncludeHetatm,bAppend"))
	bool LoadFromPdb(const FString& PdbPath, FString& OutInfo, float VdwFraction = 1.f,
		float UuPerAngstrom = 0.f, bool bIncludeWater = false, bool bIncludeHetatm = true,
		bool bAppend = false);

	// -----------------------------------------------------------------------------------------
	// DIAGNOSTICS. The band hid 1798 of 1894 atoms and every bond, the log confirmed it, and the
	// viewport did not change -- so either the dots on screen are not these instances, or the
	// impostor material does not read the per-instance radius the band zeroes. These two calls
	// separate the cases by acting on a channel the material cannot be involved in (component
	// visibility) and on the channel it should be reading (custom data 0), instead of counting
	// dots in a screenshot.
	// -----------------------------------------------------------------------------------------

	/** Hides the whole atom ISM. If the dots survive this, they are not the instances. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Diagnostics")
	void SetAtomsVisible(bool bShow);

	/** Hides the bond ISM and every legacy spline-mesh bond. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Diagnostics")
	void SetBondsVisible(bool bShow);

	/**
	 * Multiplies every atom's custom data [0] by Multiplier. If the impostors do not change size,
	 * the material is not building its billboard from that channel -- which would also mean every
	 * atom is drawn at one constant radius, not at its van der Waals radius.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Diagnostics")
	void ScaleAtomRadii(float Multiplier);

	/**
	 * Everything about the molecular scene that a screenshot cannot tell you, in one print.
	 *
	 * Written because "the atoms look too small" has four causes that are identical on screen: the radius
	 * cached on the CPU, the radius the GPU actually reads from custom data [0], which mesh and material
	 * the instances carry, and the camera simply being far away. Each is one line here; guessing between
	 * them costs one build per hypothesis.
	 *
	 * The packing line is the one that decides whether a figure is space-filling at all: the idiom is
	 * DEFINED by bonded neighbours interpenetrating (carbon vdW 1.70 A against a 1.5 A C-C bond), so
	 * 2r/d >= 1 is the criterion -- not whether the spheres look large.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Diagnostics")
	FString DescribeState() const;

	/**
	 * The molecule's TRUE extent: the box over the atom centres, grown by the largest atom radius.
	 *
	 * Not the same thing as the instanced component's bounds, and the difference is not small. In the
	 * impostor path every instance carries the engine Plane, whose own half-extent is 50 uu against a
	 * ~1.6 uu atom, so the component's bounds are inflated by ~50 uu on two axes -- and anything that
	 * frames a camera on them leaves a margin of empty screen. On this regime that margin is expensive:
	 * an atom is 0.8 % of the structure's radius, so how much of the screen the structure fills is the
	 * ONLY lever (besides resolution) on how many pixels an atom gets.
	 *
	 * @return false if no atoms are loaded.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Diagnostics")
	bool GetMolecularBounds(FVector& OutOrigin, FVector& OutExtent) const;

	/**
	 * The molecule's bounding SPHERE, measured: largest centre-to-atom distance plus one atom radius.
	 *
	 * Not derivable from the box above, and the difference is not cosmetic. `Extent.Size()` is the radius
	 * of the sphere CIRCUMSCRIBING the box, which for a globular structure is about sqrt(3) too large --
	 * and everything computed from it (what fraction of the frame the structure fills, how many pixels an
	 * atom covers) carries that factor. It is the same mistake FBoxSphereBounds::SphereRadius makes under
	 * bounds extension, and it is fixed the same way the engine's mesh builder fixes it: take the largest
	 * distance to an actual point, never the box corner.
	 *
	 * Use the BOX for framing calls that must guarantee the whole extent fits; use the SPHERE for
	 * anything that reasons about apparent size.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Diagnostics")
	bool GetMolecularSphere(FVector& OutCentre, float& OutRadius) const;

	/** Which file the scalar came from, and which record filter matched. For the readout and the log. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	FString ScalarSourceInfo;

protected:
	/** Applies the current representation (impostor quad vs baseline sphere) to the atom HISM. */
	virtual void OnRegister() override;
	void ApplyRepresentation();

private:
	/** Cached each ApplyRepresentation(): is the sphere baseline active (via CVar or the bool). */
	bool bSphereActive = false;

	/** Per-atom scalar, indexed by atom instance index. Empty until a .pdb is matched and loaded. */
	TArray<float> AtomScalars;

	/** Sorted copy of AtomScalars, for percentile lookup. Rebuilt lazily when AtomScalars changes. */
	mutable TArray<float> SortedScalars;

	/** Set when AtomScalars changed and SortedScalars has to be rebuilt before the next lookup. */
	mutable bool bSortedScalarsDirty = true;

	/** True when the scalars arrived through AddAtom (exact) rather than from a re-read .pdb. */
	bool bScalarFromSpawner = false;

	/** Rebuilds SortedScalars if dirty. Cheap no-op otherwise. */
	void EnsureSortedScalars() const;

	/** Authored radius per atom instance, so hiding is exactly reversible. Filled by AddAtom. */
	TArray<float> AtomRadii;

	/** Chemical element per atom instance, recovered from the .pdb. Empty until ApplyElementsFromPdb. */
	TArray<FString> AtomElements;

	/** Chain identifier per atom instance (.pdb column 22), recovered by the same alignment. */
	TArray<FString> AtomChains;

	/** World units per Angstrom, fitted from the alignment. 0 until elements are recovered. */
	float MeasuredUuPerAngstrom = 0.f;

	/** Relative RMS residual of that fit. Large => the spawner's transform is not a uniform scale. */
	float MeasuredScaleResidual = 0.f;

	/** Authored world centre per atom, used to resolve bond endpoints back to atom indices. */
	TArray<FVector> AtomCentres;

	/** Authored radius per bond instance. */
	TArray<float> BondRadii;

	/** Atom index of each bond's two endpoints; INDEX_NONE when the endpoint matched no atom. */
	TArray<int32> BondEndpointA;
	TArray<int32> BondEndpointB;

	/** True once the bond -> atom endpoint map has been resolved for the current molecule. */
	bool bBondMapBuilt = false;

	// LEGACY BONDS. The spawning Blueprint may still create bonds the old way, as one
	// USplineMeshComponent each, without ever calling AddBond -- on 1EQU: BondISM 0 instances,
	// 2460 loose spline meshes. The renderer draws those exactly like instanced ones, so a band that
	// only reaches the ISMs computes a correct selection and changes nothing on screen. That is how
	// this was found, and it is why the band has to drive both paths until the Blueprint migrates.
	TArray<TWeakObjectPtr<USplineMeshComponent>> LegacyBonds;
	TArray<int32> LegacyBondA;
	TArray<int32> LegacyBondB;
	bool bLegacyBondMapBuilt = false;

	/** Last hidden-bond count written to the log, so a dragged slider does not spam one line per apply. */
	int32 LastLegacyAskedLogged = -1;

	/** Resolves loose SplineMeshComponents on the owner to atom indices by nearest endpoint. Idempotent. */
	void BuildLegacyBondMap();

	bool bBandActive = false;

	/** Resolves each bond's endpoints to atom indices by exact position lookup. Idempotent. */
	void BuildBondEndpointMap();

	/** Scalar value at percentile Q (0..1) of the loaded distribution. */
	float ScalarQuantile(float Q) const;
};
