// ---------------------------------------------------------------------------------------------
// unrealvis.UIProbe -- read the state of the live UI instead of hunting it with the mouse.
//
// WHY THIS EXISTS. A rail entry rendered greyer than its neighbours while the Designer showed an
// identical colour. That question has exactly three candidate answers -- the widget is disabled, a
// PARENT is disabled and Slate is propagating it down, or the colour really is different at runtime
// -- and the Widget Reflector can answer all three, if the pointer can be held still over a moving
// screen long enough to pick the right row. It could not.
//
// So the state is printed instead. The distinction the Reflector makes hard to see is the one this
// prints in two adjacent columns: `own` is the flag set on the widget itself, `eff` is what Slate
// actually resolved after inheritance. own=1 eff=0 IS the parent-disabled case, named, with no
// clicking involved.
//
// Reading only: nothing here sets anything.
// ---------------------------------------------------------------------------------------------

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Components/Widget.h"
#include "HAL/IConsoleManager.h"
#include "UObject/UObjectIterator.h"

namespace
{
	const TCHAR* VisibilityName(ESlateVisibility V)
	{
		switch (V)
		{
		case ESlateVisibility::Visible:					return TEXT("Visible");
		case ESlateVisibility::Collapsed:				return TEXT("Collapsed");
		case ESlateVisibility::Hidden:					return TEXT("Hidden");
		case ESlateVisibility::HitTestInvisible:		return TEXT("HitTestInvisible");
		case ESlateVisibility::SelfHitTestInvisible:	return TEXT("SelfHitTestInvisible");
		default:										return TEXT("?");
		}
	}

	FString DescribeWidget(UWidget* Widget)
	{
		const TSharedPtr<SWidget> Slate = Widget->GetCachedWidget();

		// own  = the flag on the UMG widget.
		// eff  = what Slate resolved, which is own AND every ancestor's. They disagree exactly when
		//        something above this widget is switched off, and that difference is the whole point.
		const bool bOwn = Widget->GetIsEnabled();
		const bool bEff = Slate.IsValid() ? Slate->IsEnabled() : bOwn;

		FString Line = FString::Printf(TEXT("    %-28s %-14s own=%d eff=%d  vis=%-20s opacity=%.2f"),
			*Widget->GetName(),
			*Widget->GetClass()->GetName(),
			bOwn ? 1 : 0, bEff ? 1 : 0,
			VisibilityName(Widget->GetVisibility()),
			Widget->GetRenderOpacity());

		if (const UTextBlock* Text = Cast<UTextBlock>(Widget))
		{
			// The colour as authored on this instance. If two rail entries print the same RGBA and only
			// one looks grey, the colour is not the cause and the enabled columns are.
			const FLinearColor C = Text->GetColorAndOpacity().GetSpecifiedColor();
			Line += FString::Printf(TEXT("  colour=(%.2f %.2f %.2f %.2f)  text=\"%s\""),
				C.R, C.G, C.B, C.A, *Text->GetText().ToString().Left(40));
		}

		return Line;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GUIProbeCommand(
	TEXT("unrealvis.UIProbe"),
	TEXT("unrealvis.UIProbe [filter] -- every live UMG widget whose name, class or owning widget "
		 "contains <filter>, with its enabled state (own vs effective after inheritance), visibility, "
		 "opacity, and for text blocks the colour and the string. Reads, never writes."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			const FString Filter = Args.Num() > 0 ? Args[0] : FString();

			int32 Screens = 0;
			int32 Printed = 0;

			for (TObjectIterator<UUserWidget> It; It; ++It)
			{
				UUserWidget* Screen = *It;

				// Only what is on a screen right now: a widget object outlives the panel it belonged to,
				// and a probe that reports dead widgets answers about a UI nobody is looking at.
				if (!IsValid(Screen) || Screen->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
					|| Screen->GetWorld() != World || !Screen->GetCachedWidget().IsValid()
					|| !Screen->WidgetTree)
				{
					continue;
				}

				const FString ScreenName = Screen->GetClass()->GetName();
				TArray<FString> Lines;

				Screen->WidgetTree->ForEachWidget([&](UWidget* Widget)
				{
					if (!Widget)
					{
						return;
					}

					const bool bInteresting = Widget->IsA<UButton>() || Widget->IsA<UTextBlock>();
					const bool bMatches = Filter.IsEmpty()
						|| Widget->GetName().Contains(Filter)
						|| Widget->GetClass()->GetName().Contains(Filter)
						|| ScreenName.Contains(Filter);

					if (bInteresting && bMatches)
					{
						Lines.Add(DescribeWidget(Widget));
					}
				});

				if (Lines.Num() > 0)
				{
					++Screens;
					Ar.Logf(TEXT("[UnrealVis][ui] %s"), *ScreenName);
					for (const FString& Line : Lines)
					{
						Ar.Logf(TEXT("%s"), *Line);
						++Printed;
					}
				}
			}

			Ar.Logf(TEXT("[UnrealVis][ui] %d widget(s) on %d live screen(s)%s."),
				Printed, Screens,
				Filter.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" matching '%s'"), *Filter));
			if (Printed == 0)
			{
				Ar.Logf(TEXT("[UnrealVis][ui] nothing matched -- run it while the screen is open, and "
					"remember the filter also matches the owning widget's class name."));
			}
		}));
