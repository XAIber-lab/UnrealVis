#include "UIFixCommandlet.h"

#if WITH_EDITOR
#include "Blueprint/WidgetTree.h"
#include "Components/TextBlock.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "WidgetBlueprint.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogUIFix, Log, All);

UUIFixCommandlet::UUIFixCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

#if WITH_EDITOR
namespace UIFixCommandlet
{
	UBlueprint* LoadBlueprint(const FString& AssetPath)
	{
		const FString ObjectPath = AssetPath.Contains(TEXT("."))
			? AssetPath
			: AssetPath + TEXT(".") + FPackageName::GetShortName(AssetPath);
		return LoadObject<UBlueprint>(nullptr, *ObjectPath);
	}

	FString PinLine(const UEdGraphPin* Pin)
	{
		FString Line = FString::Printf(TEXT("    %s %-28s [%s]"),
			Pin->Direction == EGPD_Input ? TEXT("in ") : TEXT("out"),
			*Pin->PinName.ToString(), *Pin->PinType.PinCategory.ToString());
		if (Pin->PinType.PinSubCategoryObject.IsValid())
		{
			Line += FString::Printf(TEXT("<%s>"), *Pin->PinType.PinSubCategoryObject->GetName());
		}
		if (!Pin->DefaultValue.IsEmpty())
		{
			Line += FString::Printf(TEXT(" default=\"%s\""), *Pin->DefaultValue);
		}
		if (!Pin->DefaultTextValue.IsEmpty())
		{
			Line += FString::Printf(TEXT(" text=\"%s\""), *Pin->DefaultTextValue.ToString());
		}
		if (Pin->DefaultObject)
		{
			Line += FString::Printf(TEXT(" object=%s"), *Pin->DefaultObject->GetName());
		}
		for (const UEdGraphPin* Linked : Pin->LinkedTo)
		{
			if (Linked && Linked->GetOwningNodeUnchecked())
			{
				Line += FString::Printf(TEXT(" -> %s.%s"), *Linked->GetOwningNode()->GetName(), *Linked->PinName.ToString());
			}
		}
		return Line;
	}

	/** Every graph, node and pin as text. With a filter, only nodes whose dump contains it. */
	int32 Dump(const FString& AssetPath, const FString& Filter)
	{
		UBlueprint* Blueprint = LoadBlueprint(AssetPath);
		if (!Blueprint)
		{
			UE_LOG(LogUIFix, Error, TEXT("cannot load %s"), *AssetPath);
			return 1;
		}

		FString Out = FString::Printf(TEXT("# %s (filter: '%s')\n"), *AssetPath, *Filter);
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (!Graph)
			{
				continue;
			}
			FString GraphText;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node)
				{
					continue;
				}
				FString NodeText = FString::Printf(TEXT("  NODE %s  (%s)  \"%s\"\n"), *Node->GetName(),
					*Node->GetClass()->GetName(), *Node->GetNodeTitle(ENodeTitleType::ListView).ToString());
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					NodeText += PinLine(Pin) + TEXT("\n");
				}
				if (Filter.IsEmpty() || NodeText.Contains(Filter))
				{
					GraphText += NodeText;
				}
			}
			if (!GraphText.IsEmpty())
			{
				Out += FString::Printf(TEXT("\nGRAPH %s\n"), *Graph->GetName()) + GraphText;
			}
		}

		if (UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(Blueprint))
		{
			Out += TEXT("\nWIDGET TREE\n");
			WidgetBlueprint->WidgetTree->ForEachWidget([&Out](UWidget* Widget)
			{
				FString Line = FString::Printf(TEXT("  %s (%s)"), *Widget->GetName(), *Widget->GetClass()->GetName());
				if (const UTextBlock* Text = Cast<UTextBlock>(Widget))
				{
					Line += FString::Printf(TEXT(" text=\"%s\""), *Text->GetText().ToString());
				}
				Out += Line + TEXT("\n");
			});
		}

		const FString File = FPaths::ProjectSavedDir() / TEXT("UIFix") / (FPackageName::GetShortName(AssetPath) + TEXT(".txt"));
		FFileHelper::SaveStringToFile(Out, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		UE_LOG(LogUIFix, Display, TEXT("dump written: %s (%d chars)"), *File, Out.Len());
		return 0;
	}

	bool SaveBlueprint(UBlueprint* Blueprint)
	{
		FKismetEditorUtilities::CompileBlueprint(Blueprint);
		if (Blueprint->Status == BS_Error)
		{
			UE_LOG(LogUIFix, Error, TEXT("%s does not compile after the fix -- NOT saved"), *Blueprint->GetName());
			return false;
		}
		UPackage* Package = Blueprint->GetOutermost();
		Package->MarkPackageDirty();
		const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.SaveFlags = SAVE_NoError;
		const bool bSaved = UPackage::SavePackage(Package, Blueprint, *File, Args);
		UE_LOG(LogUIFix, Display, TEXT("%s %s"), bSaved ? TEXT("saved") : TEXT("SAVE FAILED"), *File);
		return bSaved;
	}

	/** Replace a substring in every pin default (string and text) of every graph. Returns places touched. */
	int32 ReplaceInPinDefaults(UBlueprint* Blueprint, const FString& From, const FString& To, bool bDryRun)
	{
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		int32 Count = 0;
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			for (UEdGraphNode* Node : Graph ? Graph->Nodes : TArray<UEdGraphNode*>())
			{
				for (UEdGraphPin* Pin : Node ? Node->Pins : TArray<UEdGraphPin*>())
				{
					if (Pin->DefaultValue.Contains(From, ESearchCase::CaseSensitive))
					{
						UE_LOG(LogUIFix, Display, TEXT("  %s.%s: \"%s\""), *Node->GetName(), *Pin->PinName.ToString(), *Pin->DefaultValue);
						if (!bDryRun)
						{
							Schema->TrySetDefaultValue(*Pin, Pin->DefaultValue.Replace(*From, *To, ESearchCase::CaseSensitive));
						}
						++Count;
					}
					const FString Text = Pin->DefaultTextValue.ToString();
					if (Text.Contains(From, ESearchCase::CaseSensitive))
					{
						UE_LOG(LogUIFix, Display, TEXT("  %s.%s: text \"%s\""), *Node->GetName(), *Pin->PinName.ToString(), *Text);
						if (!bDryRun)
						{
							Schema->TrySetDefaultText(*Pin, FText::AsCultureInvariant(Text.Replace(*From, *To, ESearchCase::CaseSensitive)));
						}
						++Count;
					}
				}
			}
		}
		return Count;
	}

	/** Replace the text of every UTextBlock in the designer tree whose text contains `From`. */
	int32 ReplaceInTextBlocks(UBlueprint* Blueprint, const FString& From, const FString& To, bool bDryRun)
	{
		int32 Count = 0;
		if (UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(Blueprint))
		{
			WidgetBlueprint->WidgetTree->ForEachWidget([&](UWidget* Widget)
			{
				if (UTextBlock* Text = Cast<UTextBlock>(Widget))
				{
					const FString Old = Text->GetText().ToString();
					if (Old.Contains(From, ESearchCase::CaseSensitive))
					{
						UE_LOG(LogUIFix, Display, TEXT("  %s: \"%s\""), *Text->GetName(), *Old);
						if (!bDryRun)
						{
							Text->Modify();
							Text->SetText(FText::AsCultureInvariant(Old.Replace(*From, *To, ESearchCase::CaseSensitive)));
						}
						++Count;
					}
				}
			});
		}
		return Count;
	}

	UEdGraphNode* FindNode(UBlueprint* Blueprint, const TCHAR* GraphName, const TCHAR* NodeName)
	{
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (Graph && Graph->GetName() == GraphName)
			{
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					if (Node && Node->GetName() == NodeName)
					{
						return Node;
					}
				}
			}
		}
		return nullptr;
	}

	/**
	 * Defect 3 of 20 Oct 2026, WB_CompareChart. In the loop over a run's optimizations, the two string
	 * accumulators were fed the wrong way round: "Opt. used" collected the FAMILY of each card (from
	 * RetrieveInfoOptimization.NewCategory) and "Fam. Type" got the card's NAME (Enum to String of the
	 * pin confusingly called Family), and without its A input, so only the last one survived. ClearString
	 * resets both, so both were meant to accumulate. Same wiring in both graphs (left and right panel).
	 */
	bool RewireCompareFields(UBlueprint* Blueprint, bool bDryRun)
	{
		struct FSide { const TCHAR* Graph; const TCHAR* AppendOpt; const TCHAR* AppendFam; const TCHAR* EnumToString; const TCHAR* CategoryToString; const TCHAR* GetFamily; };
		const FSide Sides[] =
		{
			{ TEXT("SpawnChartHUD"), TEXT("K2Node_CommutativeAssociativeBinaryOperator_6"), TEXT("K2Node_CommutativeAssociativeBinaryOperator_7"),
			  TEXT("K2Node_GetEnumeratorNameAsString_3"), TEXT("K2Node_CallFunction_51"), TEXT("K2Node_VariableGet_45") },
			{ TEXT("EventGraph"), TEXT("K2Node_CommutativeAssociativeBinaryOperator_3"), TEXT("K2Node_CommutativeAssociativeBinaryOperator_4"),
			  TEXT("K2Node_GetEnumeratorNameAsString_2"), TEXT("K2Node_CallFunction_21"), TEXT("K2Node_VariableGet_39") },
		};
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();

		for (const FSide& S : Sides)
		{
			UEdGraphNode* AppendOpt = FindNode(Blueprint, S.Graph, S.AppendOpt);
			UEdGraphNode* AppendFam = FindNode(Blueprint, S.Graph, S.AppendFam);
			UEdGraphNode* EnumNode = FindNode(Blueprint, S.Graph, S.EnumToString);
			UEdGraphNode* CategoryNode = FindNode(Blueprint, S.Graph, S.CategoryToString);
			UEdGraphNode* GetFamily = FindNode(Blueprint, S.Graph, S.GetFamily);
			if (!AppendOpt || !AppendFam || !EnumNode || !CategoryNode || !GetFamily)
			{
				UE_LOG(LogUIFix, Error, TEXT("  %s: a node is missing -- graph changed since the dump"), S.Graph);
				return false;
			}
			UEdGraphPin* OptB = AppendOpt->FindPin(TEXT("B"));
			UEdGraphPin* FamA = AppendFam->FindPin(TEXT("A"));
			UEdGraphPin* FamB = AppendFam->FindPin(TEXT("B"));
			UEdGraphPin* EnumOut = EnumNode->FindPin(TEXT("ReturnValue"));
			UEdGraphPin* CategoryOut = CategoryNode->FindPin(TEXT("ReturnValue"));
			UEdGraphPin* FamilyOut = GetFamily->FindPin(TEXT("Family"));
			if (!OptB || !FamA || !FamB || !EnumOut || !CategoryOut || !FamilyOut)
			{
				UE_LOG(LogUIFix, Error, TEXT("  %s: a pin is missing"), S.Graph);
				return false;
			}

			// The wiring has to be exactly the defective one, or this is not the graph that was read.
			const bool bAsDumped = OptB->LinkedTo.Num() == 1 && OptB->LinkedTo[0] == CategoryOut
				&& FamB->LinkedTo.Num() == 1 && FamB->LinkedTo[0] == EnumOut
				&& FamA->LinkedTo.Num() == 0;
			if (!bAsDumped)
			{
				UE_LOG(LogUIFix, Error, TEXT("  %s: wiring is not the one dumped on 20 Oct (already fixed?) -- untouched"), S.Graph);
				return false;
			}
			UE_LOG(LogUIFix, Display, TEXT("  %s: Opt.used <- card name, Fam.Type <- family, Fam.Type accumulates%s"),
				S.Graph, bDryRun ? TEXT(" (dry run)") : TEXT(""));
			if (bDryRun)
			{
				continue;
			}
			Schema->BreakPinLinks(*OptB, true);
			Schema->BreakPinLinks(*FamB, true);
			const bool bOk = Schema->TryCreateConnection(EnumOut, OptB)
				&& Schema->TryCreateConnection(CategoryOut, FamB)
				&& Schema->TryCreateConnection(FamilyOut, FamA);
			if (!bOk)
			{
				UE_LOG(LogUIFix, Error, TEXT("  %s: a connection was refused by the schema"), S.Graph);
				return false;
			}
		}
		return true;
	}

	struct FTextFix
	{
		const TCHAR* Asset;
		const TCHAR* From;
		const TCHAR* To;
		bool bTextBlocks;     // designer text, else graph pin defaults
		int32 Expected;
	};

	int32 Fix(bool bDryRun)
	{
		// 20 Oct 2026, defects 1 and 2 of the figure review.
		const FTextFix Fixes[] =
		{
			{ TEXT("/Game/UI/CoreMainMenu/Charts/Container_Chart"), TEXT(" su TimeStamp"), TEXT(" vs TimeStamp"), false, 1 },
			{ TEXT("/Game/UI/CoreMainMenu/Charts/WB_AnalysePerformance"), TEXT("PERFOMANCE"), TEXT("PERFORMANCE"), true, 1 },
		};

		bool bAllOk = true;
		for (const FTextFix& F : Fixes)
		{
			UBlueprint* Blueprint = LoadBlueprint(F.Asset);
			if (!Blueprint)
			{
				UE_LOG(LogUIFix, Error, TEXT("cannot load %s"), F.Asset);
				bAllOk = false;
				continue;
			}
			UE_LOG(LogUIFix, Display, TEXT("%s: '%s' -> '%s'"), F.Asset, F.From, F.To);
			const int32 N = F.bTextBlocks
				? ReplaceInTextBlocks(Blueprint, F.From, F.To, bDryRun)
				: ReplaceInPinDefaults(Blueprint, F.From, F.To, bDryRun);
			UE_LOG(LogUIFix, Display, TEXT("  %d place(s)%s"), N, bDryRun ? TEXT(" (dry run, nothing changed)") : TEXT(""));

			if (N == 0 || (F.Expected >= 0 && N != F.Expected))
			{
				UE_LOG(LogUIFix, Error, TEXT("  unexpected count -- %s left untouched"), F.Asset);
				bAllOk = false;
				continue;
			}
			if (!bDryRun)
			{
				bAllOk &= SaveBlueprint(Blueprint);
			}
		}

		const TCHAR* CompareAsset = TEXT("/Game/UI/CoreMainMenu/Charts/WB_CompareChart");
		if (UBlueprint* Compare = LoadBlueprint(CompareAsset))
		{
			UE_LOG(LogUIFix, Display, TEXT("%s: Opt. used / Fam. Type wiring"), CompareAsset);
			if (RewireCompareFields(Compare, bDryRun))
			{
				if (!bDryRun)
				{
					bAllOk &= SaveBlueprint(Compare);
				}
			}
			else
			{
				bAllOk = false;
			}
		}
		else
		{
			UE_LOG(LogUIFix, Error, TEXT("cannot load %s"), CompareAsset);
			bAllOk = false;
		}
		return bAllOk ? 0 : 1;
	}
}
#endif

int32 UUIFixCommandlet::Main(const FString& Params)
{
#if WITH_EDITOR
	FString Mode;
	FParse::Value(*Params, TEXT("mode="), Mode);
	const bool bDryRun = FParse::Param(*Params, TEXT("dryrun"));

	if (Mode == TEXT("dump"))
	{
		FString Asset, Filter;
		FParse::Value(*Params, TEXT("asset="), Asset);
		FParse::Value(*Params, TEXT("filter="), Filter);
		return UIFixCommandlet::Dump(Asset, Filter);
	}
	if (Mode == TEXT("fix"))
	{
		return UIFixCommandlet::Fix(bDryRun);
	}
	UE_LOG(LogUIFix, Error, TEXT("usage: -run=UIFix -mode=dump -asset=/Game/... [-filter=x] | -mode=fix [-dryrun]"));
	return 1;
#else
	return 1;
#endif
}
