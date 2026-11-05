// UnrealVis -- a slideshow of the three datasets on the main menu, so the app does not open on an empty world.
//
// WHY IT EXISTS. The right part of 1_MainMenu is transparent: it shows Level_1, which stays empty until a
// dataset is loaded, so the first thing a participant saw was a blank blue field. The previous filler was a
// Niagara emitter (NS_Oort_Cloud) spawned INTO that world: it sat in the scene every measurement rendered,
// and it mixed with the datasets once they were loaded. It was removed on 30 Jul.
//
// WHY AN OVERLAY. This is a UMG widget, never an actor: nothing of it is in the world, it is destroyed as soon
// as a dataset is resident or the run HUD is up, it is paused while a WB_* screen (Start Sim, Analyze
// Performance, ...) is open, and it never takes a click. A module ticker decides which of the three applies,
// so no Blueprint has to call it.
//
// WHY LOOSE FILES. The images are JPGs in <Project>/Data/Gallery, staged as NonUFS by UnrealVis.Build.cs and
// decoded at runtime. Changing them needs no editor: drop a file in, and its name, minus a leading number,
// is the caption ("03 Bacterial 70S ribosome - PDB 8B0X.jpg").

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "StartGallery.generated.h"

class UImage;
class UTextBlock;
class UTexture2D;

UCLASS()
class UNREALVIS_API UStartGallery : public UUserWidget
{
	GENERATED_BODY()

public:
	UStartGallery(const FObjectInitializer& ObjectInitializer);

	/** Show, pause or remove the gallery in every game world. Called by the module ticker. */
	static void Poll();

	/** What the last poll decided and why, for unrealvis.Gallery. */
	static FString DescribeState();

	/** unrealvis.Gallery 0 takes it off screen for figures and video; 1 lets the poll bring it back. */
	static bool bEnabled;

protected:
	virtual bool Initialize() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

private:
	void BuildSkeleton();

	/** Decode one more file. One per frame, so opening the menu never waits on all of them at once. */
	void LoadNextFile();

	void SetLayerImage(UImage* Layer, int32 ImageIndex);

	UPROPERTY(Transient)
	TObjectPtr<UImage> LayerA;

	UPROPERTY(Transient)
	TObjectPtr<UImage> LayerB;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CaptionText;

	/** Decoded images, in file-name order. Held here so the ones off screen survive garbage collection. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UTexture2D>> Textures;

	TArray<FString> Captions;

	/** Files still to decode, and how far the decoding has got. */
	TArray<FString> PendingFiles;
	int32 NextPending = 0;

	/** Slideshow state. Front is the layer fully visible between fades. */
	bool bFrontIsA = true;
	int32 Current = INDEX_NONE;
	int32 Next = INDEX_NONE;
	float HoldClock = 0.f;
	float FadeClock = 0.f;
	bool bFading = false;
};

/** Start and stop the poll that drives the gallery (StartGallery.cpp). Called from module startup. */
void UnrealVisRegisterStartGallery();
void UnrealVisUnregisterStartGallery();
