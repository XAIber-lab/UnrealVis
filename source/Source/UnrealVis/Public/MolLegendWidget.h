// UnrealVis -- the molecular colour key, built in C++.
//
// WHY IT IS NOT A UMG ASSET. A legend laid out in the designer has to be kept in step with the
// colouring code by hand: one more colouring mode, one structure whose subunit split lands
// differently, one element the file does not contain, and the key keeps asserting the old mapping
// next to a figure that shows a new one. Building it from FMolLegendEntry means the rows cannot
// describe a colouring that was not applied -- the same reason the entries carry their own atom
// counts.
//
// The practical consequence, and it is the point: showing the key costs no graph work at all.
// unrealvis.MolLegendShow 1 puts it on screen, unrealvis.MolColor refreshes it, and a panel that
// wants it as a button needs exactly one node (ShowLegend).

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MolLegendWidget.generated.h"

class UBorder;
class UTextBlock;
class UVerticalBox;

/**
 * Floating colour key for the molecular encoding currently applied.
 * Reads UAtomInstancer::ColourLegend; shows the note alone when the encoding admits no rows.
 */
UCLASS()
class UNREALVIS_API UMolLegendWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UMolLegendWidget(const FObjectInitializer& ObjectInitializer);

	/**
	 * Rebuild the rows from the key that is currently applied. Cheap; call it after every colouring
	 * change rather than caching, so the key on screen can never outlive the colours it describes.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Legend")
	void Refresh();

	/**
	 * Put the key on screen (or take it off), creating it on first use.
	 * @return the widget, so a graph can hold it; null when hidden or when there is no viewport.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Legend", meta = (WorldContext = "WorldContextObject"))
	static UMolLegendWidget* ShowLegend(UObject* WorldContextObject, bool bShow = true);

	/**
	 * Show the key if it is hidden, hide it if it is shown. Exists so a panel button is ONE node with
	 * no bool to store and no polarity to get backwards.
	 * @return true if the key is now on screen.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Legend", meta = (WorldContext = "WorldContextObject"))
	static bool ToggleLegend(UObject* WorldContextObject);

	/** Refresh the visible key, if there is one. No-op otherwise: never creates the widget. */
	static void RefreshIfVisible();

protected:
	virtual bool Initialize() override;

private:
	/** Builds the fixed skeleton once (border, title, row box, note). Rows are filled by Refresh. */
	void BuildSkeleton();

	UPROPERTY(Transient)
	TObjectPtr<UVerticalBox> RowBox;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> TitleText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> NoteText;

	/** The one on screen. Weak on purpose: a level change takes the widget with it. */
	static TWeakObjectPtr<UMolLegendWidget> Visible;
};
