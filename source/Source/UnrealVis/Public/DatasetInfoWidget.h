// UnrealVis -- "what am I looking at", built in C++.
//
// A participant who loads a dataset sees points, a surface or spheres, and nothing on screen says what
// they are, how many there are, or which part of the frame cost the system is about. This card says it,
// bottom-right, for as long as the dataset is resident.
//
// Built in C++ for the same reason as the colour key (MolLegendWidget.h): the loader shows it and the
// unload hides it, so the card cannot describe a dataset that is no longer in the world, and showing it
// costs no graph work. Counts that the load measures (atoms) come from the load; the rest come from
// UnrealVis_Data_Numbers.md and are the numbers the paper prints.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "DatasetLoader.h"
#include "DatasetInfoWidget.generated.h"

class UTextBlock;
class UVerticalBox;

UCLASS()
class UNREALVIS_API UDatasetInfoWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UDatasetInfoWidget(const FObjectInitializer& ObjectInitializer);

	/**
	 * Show the card for what a load just made resident. Called by the loader; a dataset that did not
	 * load hides the card instead of describing it.
	 * @param Structure  molecular only: the file or wildcard that was parsed. Ignored otherwise.
	 */
	static void ShowForLoad(UObject* WorldContextObject, const FDatasetLoadResult& Result, const FString& Structure = FString());

	/** Take the card off screen. Called on every unload, so it never outlives its data. */
	static void Hide();

	/** Bring the card back for the dataset still loaded. @return false when nothing it described is resident. */
	static bool ShowCurrent(UObject* WorldContextObject);

	/**
	 * Hide the card while a dataset stays loaded (figures, video), or bring it back. Does nothing when
	 * nothing is loaded. @return true if the card is now on screen.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static bool ToggleDatasetInfo(UObject* WorldContextObject);

protected:
	virtual bool Initialize() override;

private:
	void BuildSkeleton();
	void SetContent(const FString& Title, const TArray<FString>& Lines);
	void ApplyCollapsed();

	/** The -/+ in the title row: folds the card to its title and back. */
	UFUNCTION()
	void OnCollapseClicked();

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> TitleText;

	UPROPERTY(Transient)
	TObjectPtr<UVerticalBox> LineBox;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CollapseGlyph;

	/** Static so a folded card stays folded across loads: the user said they had read it. */
	static bool bCollapsed;

	/** The one on screen. Weak on purpose: a level change takes the widget with it. */
	static TWeakObjectPtr<UDatasetInfoWidget> Visible;

	/** The last load described, so a toggle can bring the card back without reloading. */
	static FDatasetLoadResult LastResult;
	static FString LastStructure;
};
